import { execFile } from 'node:child_process';
import { randomBytes } from 'node:crypto';
import { readFile, readdir, rename, unlink, writeFile } from 'node:fs/promises';
import { basename, dirname, join, resolve } from 'node:path';
import { createInterface } from 'node:readline';
import { setTimeout as delay } from 'node:timers/promises';
import { fileURLToPath } from 'node:url';
import { isDeepStrictEqual, promisify } from 'node:util';

const launchedFrom = dirname(fileURLToPath(import.meta.url));
const options = process.argv.slice(2);
if (options.length && (options.length !== 2 || options[0] !== '--session' || !options[1])) {
  throw new Error('Usage: node server.mjs [--session <directory>]');
}
const session = resolve(options[1] || process.env.CREO2_BRIDGE_SESSION || join(launchedFrom, 'session'));
const queue = join(session, 'queue');
const models = join(session, 'models');
const bridgeProtocol = 9;
const version = '2.2.0';
const reader = join(launchedFrom, 'bin', version, 'creo2_reader.exe');
const desktopCommands = ['status', 'inspect', 'geometry', 'assembly_inspect', 'assembly_bom',
  'assembly_geometry', 'assembly_get_constraints', 'assembly_interference', 'model_parameters',
  'assembly_tree', 'component_search', 'component_transform', 'component_coordinates',
  'component_bounds', 'component_mass_properties', 'assembly_mass_properties', 'part_mass_properties',
  'minimum_distance', 'assembly_clearance', 'keepout_check', 'sketch_constraints', 'sheet_metal_info'];
const publicationReads = ['export_bom', 'model_snapshot', 'compare_snapshots'];
const commands220 = new Set(['export_model', 'create_drawing', 'release_package', 'deliver']);
const commands210 = new Set(['redefine_features', 'sketch_constraints', 'feature_state', 'sheet_metal_info',
  'linear_pattern', 'mirror_quilt', 'thicken', 'ring_sketch', 'flip_extrusion', 'copy_part', 'set_sketch_ratio']);
const commands190 = new Set(['model_parameters', 'assembly_tree', 'component_search', 'component_transform',
  'component_coordinates', 'component_bounds', 'component_mass_properties', 'assembly_mass_properties',
  'part_mass_properties', 'view_focus']);
const clearanceCommands = new Set(['minimum_distance', 'assembly_clearance', 'keepout_check', 'focus_pair']);
const runFile = promisify(execFile);
const mmLimit = 100_000;
const idLimit = 2_147_483_647;
const modelPattern = '^[A-Za-z][A-Za-z0-9_-]{0,29}(?![\\s\\S])';
const reservedName = /^(con|prn|aux|nul|com[0-9]|lpt[0-9]|mmns_part_solid|mmns_part_sheetmetal)$/i;
const nameField = { type: 'string', pattern: modelPattern, description: 'Creo model name without an extension.' };
const readName = { type: 'string', pattern: '^[A-Za-z0-9\u3400-\u4dbf\u4e00-\u9fff][A-Za-z0-9_\u3400-\u4dbf\u4e00-\u9fff-]{0,30}(?![\\s\\S])',
  description: 'Loaded model name, including Chinese or digit-leading names. No folder, extension or version.' };
const modelType = { type: 'string', enum: ['part', 'assembly'], default: 'part' };
const page = { offset: { type: 'integer', minimum: 0, maximum: idLimit, default: 0 },
  limit: { type: 'integer', minimum: 1, maximum: 100, default: 50 } };
const sizeField = { type: 'number', exclusiveMinimum: 0, maximum: mmLimit };
const offsetField = { type: 'number', minimum: -mmLimit, maximum: mmLimit };
const centerField = { ...offsetField, default: 0 };
const rotationField = { type: 'number', minimum: -360, maximum: 360, default: 0 };
const angleField = { type: 'number', exclusiveMinimum: 0, maximum: 360 };
const cutDepthField = { type: 'number', minimum: 0, maximum: mmLimit, default: 0,
  description: 'Zero creates a through-all cut. A positive value is the blind depth in millimeters.' };
const patternCountField = { type: 'integer', minimum: 2, maximum: 100,
  description: 'Total instances, including the seed feature.' };
const outputField = { type: 'string', enum: ['solid', 'surface'], default: 'solid' };
const positiveId = { type: 'integer', minimum: 1, maximum: idLimit };
const componentPath = { type: 'array', items: positiveId, minItems: 0, maxItems: 25,
  description: 'Ordered component feature IDs from the root assembly. An empty path selects the root assembly.' };
const instancePath = { ...componentPath, minItems: 1 };
const instanceFields = { assembly: readName, component_path: instancePath };
const pairFields = { first_path: instancePath, second_path: instancePath };
const threshold = { type: 'number', minimum: 0, maximum: mmLimit,
  description: 'Minimum allowed gap in mm. Zero still checks penetration and possible contact.' };
const clearanceOutput = {
  screenshot: { type: 'boolean', default: false,
    description: 'Explicitly focus and highlight the closest measured pair and save a JPEG. Requires a dedicated, managed assembly.' },
  report: { type: 'boolean', default: false,
    description: 'Write a Chinese HTML report and JSON to the session reports directory. Does not change the view on its own.' },
};
const singlePair = { ...pairFields, threshold_mm: { ...threshold, default: 0 }, ...clearanceOutput };
const scanFields = { threshold_mm: threshold, ...clearanceOutput,
  exclude_pairs: { type: 'array', minItems: 0, maxItems: 16, default: [],
    description: 'Explicitly exclude entire pairs of leaf part instances, in either order. Each must be in scope.',
    items: { type: 'object', properties: pairFields, required: Object.keys(pairFields), additionalProperties: false } } };
const scanScope = { ...componentPath, default: [] };
const treeFields = { assembly: readName, ...page,
  include_bounds: { type: 'boolean', default: false, description: 'Include conservative bounds in the root frame.' },
  include_mass: { type: 'boolean', default: false, description: 'Include Creo mass properties in the root frame. Prefer small pages.' } };
const geometryReference = {
  kind: { type: 'string', enum: ['surface', 'datum_plane', 'axis', 'coordinate_system'] },
  id: { ...positiveId, description: 'Geometry ID from creo_assembly_geometry, not the feature ID.' },
  side: { type: 'string', enum: ['none', 'yellow', 'red'],
    description: 'Datum plane side. Defaults to yellow for datum_plane and none for the other kinds.' },
};
const componentReference = { type: 'object', properties: geometryReference,
  required: ['kind', 'id'], additionalProperties: false };
const assemblyReference = { ...componentReference,
  properties: { path: { ...componentPath, default: [] }, ...geometryReference } };
const explodeNameField = { type: 'string', pattern: '^[A-Za-z][A-Za-z0-9_]{0,29}(?![\\s\\S])',
  description: 'Native exploded view name, 1 to 30 ASCII letters, digits or underscores, starting with a letter.' };
const constraintField = { type: 'object', properties: {
  type: { type: 'string', enum: ['mate', 'mate_offset', 'align', 'align_offset', 'insert', 'orient', 'csys'] },
  assembly_reference: assemblyReference,
  component_reference: componentReference,
  offset_mm: { ...offsetField, default: 0, description: 'Signed Creo offset for mate_offset and align_offset.' },
}, required: ['type', 'assembly_reference', 'component_reference'], additionalProperties: false };
const explodeMoveField = { type: 'object', properties: {
  path: instancePath, x_mm: centerField, y_mm: centerField, z_mm: centerField,
}, required: ['path'], additionalProperties: false };
const extrudeDirection = { type: 'string', enum: ['auto', '+normal', '-normal', '+z', '-z'], default: 'auto',
  description: 'Use the sketch section_frame.normal for +normal and -normal. +z and -z require an XY-parallel sketch. Auto uses +Z on XY-parallel sketches and +normal elsewhere.' };
const dimensionField = { type: 'integer', minimum: 0, maximum: idLimit };
const symbolField = { type: 'string', pattern: '^[A-Za-z_][A-Za-z0-9_]{0,30}(?![\\s\\S])',
  description: 'Exact dimension symbol from creo_inspect, such as RECT_WIDTH_5. Case-insensitive.' };
const changeField = { type: 'object', properties: {
  feature_id: positiveId, dimension_id: dimensionField, dimension_symbol: symbolField,
  value_mm: sizeField, value_deg: angleField,
  expected_value: { ...offsetField, description: 'Reject edits if the current value in the same unit differs.' },
}, required: ['feature_id'], allOf: [['dimension_id', 'dimension_symbol'], ['value_mm', 'value_deg']]
  .map(keys => ({ oneOf: keys.map(key => ({ required: [key] })) })), additionalProperties: false };
const previewField = { type: 'boolean', default: true, description: 'Validate without changing Creo. Set false to apply.' };
const snapshotId = { type: 'string', pattern: '^[0-9a-f]{24}(?![\\s\\S])' };
const releaseLabel = { type: 'string', pattern: '^[^\\u0000-\\u001f\\u007f]{1,80}(?![\\s\\S])' };
const formats = ['step', 'iges', 'stl', 'native'];
const massOption = { type: 'boolean', default: false,
  description: 'Request native mass properties. First calculation in M250 can mark models modified and initialize an unset density to 1. Verify material before use.' };
const protocols = ['2025-11-25', '2025-06-18', '2025-03-26', '2024-11-05'];

function tool(name, command, description, properties = {}, required = Object.keys(properties), alternatives) {
  return { command, definition: { name, description, inputSchema: {
    type: 'object', properties, required, additionalProperties: false,
    ...(alternatives && { allOf: alternatives.map(keys => ({ oneOf: keys.map(key => ({ required: [key] })) })) }),
  } } };
}

function sketchTool(name, command, description, properties, required = Object.keys(properties)) {
  const entry = tool(name, command, `${description} With a plane reference, use its local U/V coordinates from creo_geometry. Otherwise use model XY.`, {
    ...properties,
    surface_id: { ...positiveId, description: 'Planar solid face ID from creo_geometry.' },
    datum_plane_id: { ...positiveId, description: 'Geometry ID from creo_geometry datum_planes, not the datum feature ID.' },
  }, required);
  entry.definition.inputSchema.not = { required: ['surface_id', 'datum_plane_id'] };
  return entry;
}

const tools = [
  tool('creo_status', 'status', 'Identify the active Creo model, connection mode, version and available tools. A desktop connection is read-only.'),
  tool('creo_export_bom', 'export_bom', 'Export a loaded assembly BOM and all occurrence paths, locations and optional mass data to XLSX, CSV and JSON.',
    { assembly: readName, include_mass: massOption }, ['assembly']),
  tool('creo_model_snapshot', 'model_snapshot', 'Capture the current part features and dimensions or the full assembly tree and placements. Returns a session-local snapshot ID.',
    { model: readName, model_type: modelType, label: releaseLabel, include_mass: massOption }, ['model']),
  tool('creo_compare_snapshots', 'compare_snapshots', 'Compare two stored snapshots of the same model. Writes HTML and JSON change reports without connecting to Creo.',
    { before_id: snapshotId, after_id: snapshotId }),
  tool('creo_export_model', 'export_model', 'Export a managed model as STEP, IGES, binary STL or a native Creo backup with dependencies to a new session release directory.',
    { model: nameField, model_type: modelType, format: { type: 'string', enum: formats, default: 'step' } }, ['model']),
  tool('creo_create_drawing', 'create_drawing', 'Generate an A3 three-view Creo drawing and back up its references. Attempts PDF and overall part dimensions where possible. Check dimension_count and pdf_error.',
    { model: nameField, model_type: modelType }, ['model']),
  tool('creo_release_package', 'release_package', 'Package a managed model, snapshot, assembly BOM if applicable, selected formats, logs and a SHA-256 manifest in a ZIP. Drawing includes native references.',
    { model: nameField, model_type: modelType, label: releaseLabel, include_mass: massOption,
      formats: { type: 'array', minItems: 1, maxItems: 5, uniqueItems: true, items: { type: 'string', enum: [...formats, 'drawing'] },
        default: ['native', 'step', 'iges', 'drawing'] } }, ['model']),
  tool('creo_view_focus', 'view_focus', 'In the dedicated session fit a model, focus on a feature or direct component ID, or refresh without zooming. Follow controls subsequent modeling steps for this session.',
    { model: nameField, model_type: modelType, mode: { type: 'string', enum: ['fit', 'feature', 'refresh'], default: 'fit' },
      feature_id: positiveId, follow: { type: 'string', enum: ['keep', 'auto', 'fit', 'off'], default: 'keep' } }, ['model']),
  tool('creo_new_part', 'new', 'Create a millimeter Creo solid or sheet-metal part in the bridge session.',
    { name: nameField, part_type: { type: 'string', enum: ['solid', 'sheet_metal'], default: 'solid' } }, ['name']),
  tool('creo_copy_part', 'copy_part', 'Copy a managed part with native features to a new name. Creo writes an initial file in the models folder. Save subsequent edits explicitly.',
    { model: nameField, new_name: nameField }),
  tool('creo_flip_extrusion', 'flip_extrusion', 'Preview or reverse the direction of an independent solid or surface extrusion in place. Rejects downstream references.',
    { model: nameField, feature_id: positiveId, preview: previewField }, ['model', 'feature_id']),
  tool('creo_set_sketch_ratio', 'set_sketch_ratio', 'Link a bridge rectangle height to its width via a native relation. A zero ratio removes the link while preserving the current height. Only original centering relations are accepted.',
    { model: nameField, sketch_id: positiveId, height_per_width: { type: 'number', minimum: 0, maximum: 1000 }, preview: previewField },
    ['model', 'sketch_id', 'height_per_width']),
  tool('creo_new_assembly', 'new_assembly', 'Create a native metric Creo design assembly in the bridge session.',
    { name: nameField }, ['name']),
  tool('creo_assembly_add_component', 'assembly_add_component',
    'Insert an existing part or subassembly into a native assembly with an initial XYZ translation and XYZ Euler rotation. The first component can be fixed.',
    { assembly: nameField, component: nameField,
      translation_x_mm: { ...offsetField, default: 0 }, translation_y_mm: { ...offsetField, default: 0 },
      translation_z_mm: { ...offsetField, default: 0 }, rotation_x_deg: rotationField,
      rotation_y_deg: rotationField, rotation_z_deg: rotationField,
      fixed: { type: 'boolean', default: false } }, ['assembly', 'component']),
  sketchTool('creo_rectangle_sketch', 'sketch', 'Create a native rectangle that stays centered at the requested point as its width and height change.',
    { model: nameField, width_mm: sizeField, height_mm: sizeField, center_x_mm: centerField, center_y_mm: centerField },
    ['model', 'width_mm', 'height_mm']),
  sketchTool('creo_line_sketch', 'line', 'Create an editable straight sketch from two endpoints. Returns its curve_id for a sweep.',
    { model: nameField, start_x_mm: offsetField, start_y_mm: offsetField, end_x_mm: offsetField, end_y_mm: offsetField }),
  sketchTool('creo_circle_sketch', 'circle', 'Create an editable native circle sketch. Returns its sketch feature ID and curve_id.',
    { model: nameField, center_x_mm: centerField, center_y_mm: centerField, diameter_mm: sizeField }, ['model', 'diameter_mm']),
  sketchTool('creo_ring_sketch', 'ring_sketch', 'Create two concentric closed circles with separate editable diameter dimensions in a single native sketch.',
    { model: nameField, center_x_mm: centerField, center_y_mm: centerField, outer_diameter_mm: sizeField, inner_diameter_mm: sizeField },
    ['model', 'outer_diameter_mm', 'inner_diameter_mm']),
  sketchTool('creo_arc_sketch', 'arc', 'Create an editable native open circular arc. Angles run from +X to +Y or from +U to +V. Returns its sketch feature ID and curve_id.',
    { model: nameField, center_x_mm: centerField, center_y_mm: centerField, radius_mm: sizeField,
      start_angle_deg: { type: 'number', minimum: -360, maximum: 360 },
      sweep_angle_deg: { type: 'number', exclusiveMinimum: 0, exclusiveMaximum: 360 } },
    ['model', 'radius_mm', 'start_angle_deg', 'sweep_angle_deg']),
  tool('creo_datum_axis', 'axis', 'Create a native datum axis and return its axis_id. Offset an X-parallel axis along Y or a Y-parallel axis along X. Z axes pass through the origin.',
    { model: nameField, direction: { type: 'string', enum: ['x', 'y', 'z'] }, offset_mm: { ...offsetField, default: 0 } },
    ['model', 'direction']),
  tool('creo_extrude', 'extrude', 'Create a linked native solid extrusion from a closed planar sketch, along either side of its normal.',
    { model: nameField, sketch_id: positiveId, depth_mm: sizeField, direction: extrudeDirection }, ['model', 'sketch_id', 'depth_mm']),
  tool('creo_extrude_cut', 'extrude_cut', 'Cut existing solid material from a closed planar sketch as a linked native extrusion. The sketch plane is the start of the cut.',
    { model: nameField, sketch_id: positiveId, depth_mm: cutDepthField, direction: extrudeDirection }, ['model', 'sketch_id']),
  tool('creo_revolve', 'revolve', 'Revolve an existing closed XY sketch around a coplanar datum axis as a native solid or surface. Use axis_id from creo_datum_axis or creo_geometry and keep the profile on one side of the axis.',
    { model: nameField, sketch_id: positiveId, axis_id: positiveId, angle_deg: angleField, output: outputField },
    ['model', 'sketch_id', 'axis_id', 'angle_deg']),
  tool('creo_sweep', 'sweep', 'Sweep a constant circular section along one straight sketch curve, one open single-segment circular sketch arc, or one solid straight edge as a native solid or surface. Supply one curve_id or edge_id from creo_geometry.',
    { model: nameField, curve_id: positiveId, edge_id: positiveId, diameter_mm: sizeField, output: outputField },
    ['model', 'diameter_mm'], [['curve_id', 'edge_id']]),
  tool('creo_fill_surface', 'fill_surface', 'Fill an existing closed planar sketch with a native planar quilt linked to the sketch.',
    { model: nameField, sketch_id: positiveId }),
  tool('creo_extrude_surface', 'extrude_surface', 'Extrude a linked planar sketch as an uncapped quilt. Open profiles and closed loops are supported. Specify the normal side or a Z direction on XY.',
    { model: nameField, sketch_id: positiveId, depth_mm: sizeField, direction: extrudeDirection }, ['model', 'sketch_id', 'depth_mm']),
  tool('creo_thicken', 'thicken', 'Thicken a quilt into native solid material. Get quilt_id from creo_geometry with include_quilts. Side uses Creo quilt orientation.',
    { model: nameField, quilt_id: positiveId, thickness_mm: sizeField,
      side: { type: 'string', enum: ['one', 'two', 'both'], default: 'both' } }, ['model', 'quilt_id', 'thickness_mm']),
  tool('creo_sketch_constraints', 'sketch_constraints', 'Read native geometric constraints, entity references, dimension IDs and feature relations for a standalone sketch.',
    { model: readName, sketch_id: positiveId }),
  tool('creo_sheet_metal_info', 'sheet_metal_info', 'Read thickness, current outline, material, walls, bends and available developed lengths without changing the bend state.',
    { model: readName }),
  tool('creo_redefine_features', 'redefine_features', 'Preview or jointly edit up to 24 driving dimensions in a part. Resolves IDs or symbols from creo_inspect. Regenerates, verifies and attempts to restore all previous values on failure.',
    { model: nameField, changes: { type: 'array', minItems: 1, maxItems: 24, items: changeField }, preview: previewField }, ['model', 'changes']),
  tool('creo_feature_state', 'feature_state', 'Preview or suppress/resume one independent part feature. Returns blocking references in preview. Does not cascade. Also toggles native flat pattern features.',
    { model: nameField, feature_id: positiveId, action: { type: 'string', enum: ['suppress', 'resume'] }, preview: previewField },
    ['model', 'feature_id', 'action']),
  tool('creo_through_hole', 'hole', 'Create an editable through-all hole on the extrusion top face at model XY coordinates. Use datum_xy on circular faces.',
    { model: nameField, extrude_id: positiveId, x_mm: offsetField, y_mm: offsetField, diameter_mm: sizeField,
      placement: { type: 'string', enum: ['edge_offset', 'datum_xy'], default: 'edge_offset',
        description: 'Use datum_xy to retain the absolute XY center after plate resizing. The default retains offsets from the lower plate edges.' } },
    ['model', 'extrude_id', 'x_mm', 'y_mm', 'diameter_mm']),
  tool('creo_hole', 'face_hole', 'Create an editable straight Creo Hole normal into a planar solid face. Use the face U/V coordinates from creo_geometry.',
    { model: nameField, surface_id: { ...positiveId, description: 'Planar solid face ID from creo_geometry.' },
      center_u_mm: offsetField, center_v_mm: offsetField, diameter_mm: sizeField,
      depth_mm: { type: 'number', minimum: 0, maximum: mmLimit, default: 0,
        description: 'Zero creates a through-all hole. A positive value creates a blind hole with that depth in millimeters.' } },
    ['model', 'surface_id', 'center_u_mm', 'center_v_mm', 'diameter_mm']),
  tool('creo_slot_cut', 'slot', 'Cut a native straight slot with semicircular ends. Use creo_geometry to find a planar solid face and its coordinate frame.',
    { model: nameField, surface_id: positiveId, center_u_mm: offsetField, center_v_mm: offsetField,
      length_mm: { ...sizeField, description: 'Overall end-to-end length, strictly greater than width_mm.' },
      width_mm: sizeField, angle_deg: { type: 'number', minimum: -360, maximum: 360, default: 0,
        description: 'Rotation from the face U axis toward its V axis in degrees.' },
      depth_mm: cutDepthField },
    ['model', 'surface_id', 'center_u_mm', 'center_v_mm', 'length_mm', 'width_mm']),
  tool('creo_chamfer', 'chamfer', 'Create a native equal-distance (D × D) chamfer on one solid edge. Get the edge ID from creo_geometry with include_edges enabled.',
    { model: nameField, edge_id: positiveId, distance_mm: sizeField }),
  tool('creo_round', 'round', 'Create a native constant-radius round on a solid edge. Get the edge ID from creo_geometry with include_edges enabled.',
    { model: nameField, edge_id: positiveId, radius_mm: sizeField }),
  tool('creo_circular_pattern', 'circular_pattern', 'Create a native full-circle, equally spaced pattern of a hole about a datum axis. Use the hole feature ID as the seed. Returns the pattern header feature ID.',
    { model: nameField, seed_feature_id: positiveId, axis_id: positiveId, count: patternCountField }),
  tool('creo_linear_pattern', 'linear_pattern', 'Pattern a hole along one or two datum plane normals. Spacing is signed. Counts include the seed, with at most 100 holes in total. Supply all three second direction values or none.',
    { model: nameField, seed_feature_id: positiveId, datum_plane_id: positiveId, spacing_mm: offsetField, count: patternCountField,
      second_datum_plane_id: positiveId, second_spacing_mm: offsetField, second_count: patternCountField },
    ['model', 'seed_feature_id', 'datum_plane_id', 'spacing_mm', 'count']),
  tool('creo_mirror_quilt', 'mirror_quilt', 'Mirror a quilt about a datum plane with an associative native feature. Supply geometry IDs from creo_geometry with include_quilts and include_references.',
    { model: nameField, quilt_id: positiveId, datum_plane_id: positiveId }),
  tool('creo_set_pattern_count', 'pattern_count', 'Change the number of instances in an existing full-circle pattern in place, preserving its header and seed IDs.',
    { model: nameField, seed_feature_id: positiveId, count: patternCountField }),
  tool('creo_sheet_metal_base_wall', 'sheet_base', 'Create the first flat wall of a sheet-metal part from its existing XY rectangle sketch.',
    { model: nameField, sketch_id: positiveId, thickness_mm: sizeField }),
  tool('creo_sheet_metal_flange', 'sheet_flange', 'Create a native full-length straight-edge flange with one bend. Get a free outer edge from the planar sheet face marked sheet_role: driving in creo_geometry.',
    { model: nameField, edge_id: positiveId, height_mm: sizeField,
      angle_deg: { type: 'number', exclusiveMinimum: 0, exclusiveMaximum: 180 },
      radius_mm: { ...sizeField, description: 'Inside bend radius in millimeters.' } }),
  tool('creo_sheet_metal_flat_pattern', 'sheet_flat', 'Create the native flat pattern after forming. Use creo_geometry to pick the broad planar base wall face to hold fixed.',
    { model: nameField, fixed_surface_id: positiveId }),
  tool('creo_inspect', 'inspect', 'Read features, sketch frames, dimensions and bounds. By default computes volume and centroid, which may mark the model modified in M250. Set include_mass=false to skip the calculation on 2.2 or later.',
    { model: readName, include_mass: { type: 'boolean', description: massOption.description } }, ['model']),
  tool('creo_model_parameters', 'model_parameters', 'Read typed model parameters and their units. Set model_type to assembly for an assembly or a nested component path.',
    { model: readName, model_type: modelType, component_path: { ...componentPath, default: [] }, ...page }, ['model']),
  tool('creo_assembly_tree', 'assembly_tree', 'Page through all occurrence paths, states and transforms to the root assembly. Suppressed instances have null positions. Repeated subassemblies retain distinct paths.', treeFields, ['assembly']),
  tool('creo_component_search', 'component_search', 'Search occurrences by name substring, model type, state, branch or model parameter. Offsets apply after filtering. A parameter filter requires a loaded component.',
    { ...treeFields, query: { type: 'string', pattern: '^[A-Za-z0-9_\u3400-\u4dbf\u4e00-\u9fff-]{1,31}(?![\\s\\S])' },
      model_type: { type: 'string', enum: ['all', 'part', 'assembly'], default: 'all' },
      status: { type: 'string', enum: ['all', 'active', 'suppressed', 'unavailable'], default: 'all' },
      under_path: { ...componentPath, default: [] },
      parameter_name: { type: 'string', pattern: '^[A-Za-z0-9_\u3400-\u4dbf\u4e00-\u9fff]{1,31}(?![\\s\\S])' },
      parameter_value: { type: 'string', pattern: '^[^\\x00-\\x1f\\x7f\\ud800-\\udfff]{0,80}(?![\\s\\S])',
        description: 'Optional exact text, true/false, or a number in the native parameter unit. Requires parameter_name.' } }, ['assembly']),
  tool('creo_component_transform', 'component_transform', 'Read the 4x4 component-to-root transform for an occurrence. Row vectors, translation in row 4 in mm.', instanceFields),
  tool('creo_component_coordinates', 'component_coordinates', 'Read the component origin in mm and local X/Y/Z unit vectors expressed in the root frame.', instanceFields),
  tool('creo_component_bounds', 'component_bounds', 'Return local and root-frame conservative axis-aligned bounding boxes in mm. Empty component_path selects the root.',
    { assembly: readName, component_path: { ...componentPath, default: [] } }, ['assembly']),
  tool('creo_component_mass_properties', 'component_mass_properties', 'Read native instance mass, centroid and inertia in the root assembly frame. Verify density_status and materials before engineering use.', instanceFields),
  tool('creo_assembly_mass_properties', 'assembly_mass_properties', 'Read Creo assembly mass in kg, centroid in mm and inertia tensors in kg mm^2. Verify component densities before engineering use.', { assembly: readName }),
  tool('creo_part_mass_properties', 'part_mass_properties', 'Read part mass, density status, centroid, inertia tensors and principal moments in the model frame. Never treat possible_default as a verified density.', { model: readName }),
  tool('creo_assembly_inspect', 'assembly_inspect', 'Read direct assembly components, placement transforms, placed state and under-constrained state.', { assembly: readName }),
  tool('creo_assembly_geometry', 'assembly_geometry', 'List assembly or component face and reference geometry in the selected model’s local coordinates. Obtain nested paths from creo_assembly_bom.',
    { assembly: readName, component_path: { ...componentPath, default: [] },
      include_edges: { type: 'boolean', default: false }, include_references: { type: 'boolean', default: true },
      include_quilts: { type: 'boolean', default: false }, surface_id: positiveId }, ['assembly']),
  tool('creo_assembly_set_constraints', 'assembly_set_constraints',
    'Replace the full set of native placement constraints on a direct component. Use local reference geometry from creo_assembly_geometry. Mate, offset and orient use planes, Align also accepts two axes, Insert uses coaxial surfaces, and CSYS uses coordinate systems.',
    { assembly: nameField, component_id: positiveId,
      constraints: { type: 'array', items: constraintField, minItems: 1, maxItems: 16 } }),
  tool('creo_assembly_get_constraints', 'assembly_get_constraints', 'Read native component constraints, reference paths and geometry IDs, sides, offsets and placement state.',
    { assembly: readName, component_id: positiveId }),
  tool('creo_assembly_bom', 'assembly_bom', 'Read grouped part and subassembly quantities and the recursive component occurrence tree. Suppressed occurrences are listed with their status.',
    { assembly: readName }),
  tool('creo_assembly_interference', 'assembly_interference', 'Check exact solid interference in the assembled master representation. Returns colliding part paths and overlap volumes in cubic millimeters. Touching faces do not count.',
    { assembly: readName }),
  tool('creo_minimum_distance', 'minimum_distance', 'Measure the exact solid clearance of two distinct leaf part paths. Returns closest points in root assembly mm, or penetration volume. Get paths from creo_assembly_tree.',
    { assembly: readName, ...singlePair }, ['assembly', 'first_path', 'second_path']),
  tool('creo_assembly_clearance', 'assembly_clearance', 'Check pairs of solid parts between two assembly branches or within the whole assembly. Returns sorted measured pairs and counts safely screened passes. Check complete and counts.failed before using results.',
    { assembly: readName, first_path: scanScope, second_path: scanScope, ...scanFields }, ['assembly', 'threshold_mm']),
  tool('creo_keepout_check', 'keepout_check', 'Check one existing solid keepout part against other leaf parts under a branch or the entire assembly. The keepout is always the first part. Static geometry only.',
    { assembly: readName, keepout_path: instancePath, under_path: scanScope, ...scanFields }, ['assembly', 'keepout_path', 'threshold_mm']),
  tool('creo_focus_pair', 'focus_pair', 'In a dedicated session measure and highlight two leaf part instances. Frame their closest points or both components. Penetrating parts use the component view.',
    { assembly: nameField, ...singlePair, mode: { type: 'string', enum: ['nearest', 'pair'], default: 'nearest' } },
    ['assembly', 'first_path', 'second_path']),
  tool('creo_assembly_create_exploded_view', 'assembly_explode_create', 'Create a named Creo exploded view from ordered XYZ translations in the root assembly frame. Set replace to edit an existing view and activate to display it.',
    { assembly: nameField, name: explodeNameField,
      moves: { type: 'array', items: explodeMoveField, minItems: 1, maxItems: 32 },
      replace: { type: 'boolean', default: false }, activate: { type: 'boolean', default: true } },
    ['assembly', 'name', 'moves']),
  tool('creo_assembly_show_exploded_view', 'assembly_explode_show', 'Display a named native exploded view.',
    { assembly: nameField, name: explodeNameField }),
  tool('creo_assembly_unexplode', 'assembly_unexplode', 'Restore the normal assembly display while keeping its saved exploded views.',
    { assembly: nameField }),
  tool('creo_assembly_exploded_views', 'assembly_explode_views', 'Read the current explode state and native named views, including their move order, vectors, and component paths.',
    { assembly: nameField }),
  tool('creo_geometry', 'geometry', 'List solid face IDs and geometry. Optionally include contour edges, datum planes and axes, sketch curves, or quilt surfaces.',
    { model: readName, include_edges: { type: 'boolean', default: false },
      include_references: { type: 'boolean', default: false }, include_quilts: { type: 'boolean', default: false },
      surface_id: { ...positiveId, description: 'Filter to this face ID. Enable include_quilts to find quilt faces.' } }, ['model']),
  tool('creo_set_dimension', 'dimension', 'Set a driving dimension on the feature by ID or exact symbol and regenerate. Use value_mm for lengths, radii and diameters or value_deg for angular dimensions.',
    { model: nameField, feature_id: positiveId, dimension_id: dimensionField, dimension_symbol: symbolField,
      value_mm: sizeField, value_deg: angleField },
    ['model', 'feature_id'], [['dimension_id', 'dimension_symbol'], ['value_mm', 'value_deg']]),
  tool('creo_save_part', 'save', 'Save the part in the bridge models directory and return the saved file path.', { model: nameField }),
  tool('creo_open_part', 'open', 'Open a saved bridge part. With reload enabled, reopen the saved version from disk.',
    { name: nameField, reload: { type: 'boolean', default: false } }, ['name']),
  tool('creo_save_assembly', 'save_assembly', 'Save the native assembly and its component references in the bridge models directory.', { assembly: nameField }),
  tool('creo_open_assembly', 'open_assembly', 'Open a saved bridge assembly. With reload enabled, reopen the saved version from disk.',
    { assembly: nameField, reload: { type: 'boolean', default: false } }, ['assembly']),
];

function isObject(value) {
  return value !== null && typeof value === 'object' && !Array.isArray(value);
}

function checkedObject(schema, args, prefix = '') {
  if (!isObject(args)) throw new Error(`${prefix ? prefix.slice(0, -1) : 'Tool arguments'} must be an object.`);
  const { properties, required, allOf = [], not } = schema;
  for (const key of Object.keys(args)) {
    if (!Object.hasOwn(properties, key)) throw new Error(`Unexpected argument: ${prefix}${key}.`);
  }
  for (const { oneOf } of allOf) {
    const keys = oneOf.map(choice => choice.required[0]);
    if (keys.filter(key => Object.hasOwn(args, key)).length !== 1) {
      throw new Error(`Provide exactly one of ${keys.join(' or ')}.`);
    }
  }
  if (not?.required.every(key => Object.hasOwn(args, key))) {
    throw new Error(`Provide at most one of ${not.required.join(' or ')}.`);
  }
  const result = {};
  for (const [key, field] of Object.entries(properties)) {
    if (!Object.hasOwn(args, key)) {
      if (required.includes(key)) throw new Error(`Missing argument: ${prefix}${key}.`);
      if (!Object.hasOwn(field, 'default')) continue;
    }
    result[key] = checkedValue(field, Object.hasOwn(args, key) ? args[key] : field.default, `${prefix}${key}`);
  }
  return result;
}

function checkedValue(schema, value, key) {
  if (schema.type === 'object') return checkedObject(schema, value, `${key}.`);
  if (schema.type === 'array') {
    if (!Array.isArray(value) || value.length < schema.minItems || value.length > schema.maxItems) {
      throw new Error(`${key} must be an array of ${schema.minItems} to ${schema.maxItems} items.`);
    }
    if (schema.uniqueItems && new Set(value).size !== value.length) throw new Error(`${key} must contain unique items.`);
    return value.map((item, index) => checkedValue(schema.items, item, `${key}[${index}]`));
  }
  if (schema.enum) {
    if (!schema.enum.includes(value)) throw new Error(`${key} must be one of ${schema.enum.join(', ')}.`);
  } else if (schema === nameField || schema === readName) {
    if (typeof value !== 'string' || !new RegExp(schema.pattern).test(value) || reservedName.test(value)) {
      if (schema === readName) throw new Error(`${key} must be a non-reserved loaded Creo name of 1 to 31 letters, digits, Han characters, hyphens or underscores, starting with a letter, digit or Han character.`);
      throw new Error(`${key} must be a non-reserved Creo name of 1 to 30 ASCII letters, digits, hyphens or underscores, starting with a letter.`);
    }
    return value.toLowerCase();
  } else if (schema.type === 'string') {
    if (typeof value !== 'string' || !new RegExp(schema.pattern).test(value)) {
      if (schema === snapshotId) throw new Error(`${key} must contain 24 lowercase hexadecimal characters.`);
      if (schema === releaseLabel) throw new Error(`${key} must contain 1 to 80 characters without control characters.`);
      throw new Error(`${key} must match the Creo name or symbol pattern.`);
    }
    if (schema === explodeNameField) return value.toLowerCase();
  } else if (schema.type === 'boolean') {
    if (typeof value !== 'boolean') throw new Error(`${key} must be a boolean.`);
  } else if (!Number.isFinite(value) || (schema.type === 'integer' && !Number.isInteger(value)) ||
      value < schema.minimum || value <= schema.exclusiveMinimum ||
      value > schema.maximum || value >= schema.exclusiveMaximum) {
    const minimum = schema.minimum ?? `greater than ${schema.exclusiveMinimum}`;
    const maximum = schema.maximum ?? `less than ${schema.exclusiveMaximum}`;
    throw new Error(`${key} must be a ${schema.type} from ${minimum} to ${maximum}.`);
  }
  return value;
}

function wireScalar(value) {
  return typeof value === 'boolean' ? (value ? '1' : '0') : String(value);
}

function wirePath(path) {
  return path.length ? path.join('/') : '-';
}

function wireReference(reference) {
  return [reference.kind, reference.id, reference.side ?? (reference.kind === 'datum_plane' ? 'yellow' : 'none')];
}

function argumentsFor(definition, args) {
  const { name, inputSchema } = definition;
  if (name === 'creo_linear_pattern') {
    const provided = ['second_datum_plane_id', 'second_spacing_mm', 'second_count'].filter(key => Object.hasOwn(args, key));
    if (provided.length === 1 || provided.length === 2) throw new Error('The second pattern direction needs a plane, spacing and count.');
    if (args.datum_plane_id === args.second_datum_plane_id) throw new Error('The second datum plane must be different.');
    if (Math.abs(args.spacing_mm) < 1e-6 || Math.abs(args.second_spacing_mm ?? 1) < 1e-6) throw new Error('Absolute spacing must be at least 0.000001 mm.');
    if (args.count * (args.second_count ?? 1) > 100) throw new Error('The pattern must contain at most 100 holes.');
  }
  if (name === 'creo_copy_part' && args.model === args.new_name) throw new Error('Use a different name for the copy.');
  if (name === 'creo_redefine_features') {
    const seen = new Set();
    const updates = args.changes.flatMap(change => {
      const selector = change.dimension_id ?? change.dimension_symbol;
      const key = change.feature_id + ':' + String(selector).toLowerCase();
      if (seen.has(key)) throw new Error('Duplicate dimension in changes.');
      seen.add(key);
      return [change.feature_id, selector, change.value_mm !== undefined ? 'mm' : 'deg',
        change.value_mm ?? change.value_deg, change.expected_value ?? '-'];
    });
    return [args.model, args.preview, ...updates].map(wireScalar);
  }
  if (name === 'creo_extrude_surface' && args.direction === 'auto') return [args.model, args.sketch_id, args.depth_mm].map(wireScalar);
  if (name === 'creo_view_focus') {
    if ((args.mode === 'feature') !== Object.hasOwn(args, 'feature_id')) {
      throw new Error('Supply feature_id exactly when mode is feature.');
    }
    return [args.model, args.model_type, args.mode, args.feature_id ?? 0, args.follow].map(wireScalar);
  }
  if (name === 'creo_model_parameters') {
    if (args.component_path.length && args.model_type !== 'assembly') throw new Error('component_path requires model_type assembly.');
    return [args.model, args.model_type, wirePath(args.component_path), args.offset, args.limit].map(wireScalar);
  }
  if (name === 'creo_component_search' || name === 'creo_assembly_tree') {
    const fields = [args.assembly, args.offset, args.limit, args.include_bounds, args.include_mass];
    if (name === 'creo_component_search') {
      fields.push(args.query ?? '*', args.model_type, args.status, wirePath(args.under_path));
      if (args.parameter_name) fields.push(args.parameter_name);
      if (args.parameter_value !== undefined) {
        if (!args.parameter_name) throw new Error('parameter_value requires parameter_name.');
        fields.push(`~${Buffer.from(args.parameter_value, 'utf8').toString('hex')}`);
      }
    }
    return fields.map(wireScalar);
  }
  if (name.startsWith('creo_component_')) return [args.assembly, wirePath(args.component_path)];
  if (name === 'creo_assembly_set_constraints') {
    const constraints = args.constraints.flatMap(({ type, assembly_reference, component_reference, offset_mm }, index) => {
      if (!type.endsWith('_offset') && offset_mm !== 0) {
        throw new Error(`constraints[${index}].offset_mm requires mate_offset or align_offset.`);
      }
      if (assembly_reference.path[0] === args.component_id) {
        throw new Error(`constraints[${index}].assembly_reference.path cannot reference the component being constrained or its children.`);
      }
      return [type, wirePath(assembly_reference.path), ...wireReference(assembly_reference),
        ...wireReference(component_reference), offset_mm];
    });
    return [args.assembly, args.component_id, ...constraints].map(wireScalar);
  }
  if (name === 'creo_assembly_create_exploded_view') {
    const moves = args.moves.flatMap(({ path, x_mm, y_mm, z_mm }, index) => {
      if (x_mm === 0 && y_mm === 0 && z_mm === 0) throw new Error(`moves[${index}] needs a nonzero translation.`);
      return [wirePath(path), x_mm, y_mm, z_mm];
    });
    return [args.assembly, args.name, args.replace, args.activate, ...moves].map(wireScalar);
  }
  if (name === 'creo_assembly_geometry') {
    return [args.assembly, wirePath(args.component_path), args.include_edges, args.include_references, args.include_quilts,
      ...(args.surface_id === undefined ? [] : [args.surface_id])].map(wireScalar);
  }
  const fields = Object.values(args).map(wireScalar);
  if (name === 'creo_ring_sketch' && args.inner_diameter_mm >= args.outer_diameter_mm) {
    throw new Error('inner_diameter_mm must be smaller than outer_diameter_mm.');
  }
  if (name === 'creo_slot_cut' && args.length_mm <= args.width_mm) {
    throw new Error('length_mm must be greater than width_mm.');
  }
  if (name === 'creo_line_sketch' &&
      Math.hypot(args.end_x_mm - args.start_x_mm, args.end_y_mm - args.start_y_mm) <= 1e-6) {
    throw new Error('The start and end points must be more than 0.000001 mm apart.');
  }
  if (name === 'creo_datum_axis' && args.direction === 'z' && args.offset_mm !== 0) {
    throw new Error('offset_mm must be zero for a Z axis.');
  }
  if (name === 'creo_sweep') {
    fields.splice(1, 0, Object.hasOwn(args, 'edge_id') ? 'edge' : 'curve');
  }
  if (inputSchema.not && (Object.hasOwn(args, 'surface_id') || Object.hasOwn(args, 'datum_plane_id'))) {
    fields.splice(fields.length - 1, 0, Object.hasOwn(args, 'surface_id') ? 'surface' : 'datum');
  }
  if (name === 'creo_set_dimension') {
    const model = String(args.model).toLowerCase();
    const selector = Object.hasOwn(args, 'dimension_id') ? String(args.dimension_id) : args.dimension_symbol;
    const unit = Object.hasOwn(args, 'value_mm') ? 'mm' : 'deg';
    return [model, String(args.feature_id), selector, unit, String(args.value_mm ?? args.value_deg)];
  }
  return fields;
}

class BridgeUnavailable extends Error {}

async function readyRuntime() {
  let ready;
  try {
    ready = JSON.parse(await readFile(join(session, 'ready.json'), 'utf8'));
  } catch (error) {
    if (error.code === 'ENOENT') throw new BridgeUnavailable('The Creo bridge is not running in this session.');
    if (error instanceof SyntaxError) throw new Error('The Creo bridge ready file is not valid JSON.');
    throw error;
  }
  if (!isObject(ready) || !Number.isInteger(ready.protocol) || ready.protocol <= 0 ||
      !Number.isInteger(ready.pid) || ready.pid <= 0 || ready.pid > idLimit ||
      typeof ready.epoch !== 'string' || ready.epoch.length !== 32 || /[^a-f0-9]/.test(ready.epoch)) {
    throw new Error('Incompatible Creo bridge session. Start Creo using the current MCP launcher.');
  }
  try {
    process.kill(ready.pid, 0);
  } catch (error) {
    if (error.code === 'ESRCH') throw new BridgeUnavailable(`The Creo bridge PID ${ready.pid} is unavailable.`);
    throw error;
  }
  if (ready.protocol !== bridgeProtocol) {
    throw new Error('Incompatible Creo bridge session. Start Creo using the current MCP launcher.');
  }
  return ready;
}

function desktopFailure({ stage, code }) {
  if (stage === 'connect_desktop_creo') {
    if (code === -36) return 'Multiple Creo sessions matched. No desktop session was selected.';
    if (code === -48) return 'Check PRO_COMM_MSG_EXE for the Creo 2.0 M250 installation.';
    return `Cannot connect to the local Creo desktop (TOOLKIT ${code}). Check that Creo is running and ready.`;
  }
  if (stage === 'verify_creo_2_m250') return 'The desktop reader requires Creo Parametric 2.0 M250.';
  if (stage === 'find_loaded_assembly' || stage === 'find_loaded_part') return 'Open the requested model in Creo before reading it. Check its name and type.';
  if (stage === 'resolve_assembly_component_path') return 'Check that every ID in component_path is an active component of its parent assembly.';
  if (code === -10002) return 'Spatial queries require millimeter models.';
  if (code === -10003) return 'The response is too large. Request a smaller page or fewer geometry details.';
  return `Creo desktop read failed at ${stage} (TOOLKIT ${code}).`;
}

async function runDesktopRead(command, args, bridgeMessage) {
  const comm = process.env.PRO_COMM_MSG_EXE || join(process.env.ProgramFiles || 'C:\\Program Files',
    'PTC', 'Creo 2.0', 'Common Files', 'M250', 'x86e_win64', 'obj', 'pro_comm_msg.exe');
  let stdout;
  try {
    ({ stdout } = await runFile(reader, [command, ...args], {
      windowsHide: true, cwd: dirname(reader), timeout: 45_000, maxBuffer: 4 * 1024 * 1024,
      env: { ...process.env, PRO_COMM_MSG_EXE: comm },
    }));
  } catch (error) {
    if (error.code === 'ENOENT') throw new Error(`${bridgeMessage} Build bin/${version}/creo2_reader.exe with build.ps1 for desktop reads.`);
    throw new Error(`${bridgeMessage} Creo desktop reader ${error.killed ? 'timed out' : `failed (${error.code})`}.`);
  }
  const prefix = 'CREO_MCP_RESULT ';
  const records = stdout.split(/\r?\n/).filter(line => line.startsWith(prefix));
  const response = records.length === 1 && JSON.parse(records[0].slice(prefix.length));
  if (!isObject(response) || typeof response.ok !== 'boolean') throw new Error('Invalid Creo desktop reader response.');
  if (!response.ok) response.message = desktopFailure(response);
  if (command === 'status') {
    response.bridge_message = bridgeMessage;
    if (response.ok) response.available_tools = [...desktopCommands, ...publicationReads].map(name => `creo_${name}`);
  }
  return { ...response, mode: 'desktop_read_only', read_only: true };
}

function wireText(value) {
  return /[^\x00-\x7f]/.test(value) ? `~${Buffer.from(value, 'utf8').toString('hex')}` : value;
}

function requiresVersion(command, args = []) {
  if (commands220.has(command) || (command === 'inspect' && args.length > 1)) return '2.2.0';
  if (commands210.has(command) || (command === 'extrude_surface' && args.length > 3)) return '2.1.0';
  if (clearanceCommands.has(command)) return '2.0.0';
  return '1.9.0';
}

function supportsCommand(bridgeVersion, command, args = []) {
  const supported = ['1.9.0', '2.0.0', '2.1.0', version];
  const required = requiresVersion(command, args);
  if (required === '1.9.0' && !commands190.has(command) && !['model_snapshot', 'export_bom'].includes(command)) return true;
  return supported.indexOf(bridgeVersion) >= supported.indexOf(required);
}

async function dispatch(command, args, requiresView = false, connection) {
  let ready;
  try {
    ready = await readyRuntime();
  } catch (error) {
    if (!(error instanceof BridgeUnavailable) || process.env.CREO2_DESKTOP_READ === '0' || connection?.epoch) throw error;
    if (requiresView || !desktopCommands.includes(command)) {
      throw new Error(`${error.message} This tool requires a dedicated Creo session started with start-creo.ps1.`);
    }
    if (connection) connection.desktop = true;
    return runDesktopRead(command, args.map(wireText), error.message);
  }
  if (connection) {
    if (connection.desktop || (connection.epoch && connection.epoch !== ready.epoch)) throw new Error('Creo session changed during export. Retry.');
    connection.epoch = ready.epoch;
  }
  const legacy = ![version, '2.1.0', '2.0.0', '1.9.0'].includes(ready.bridge_version);
  if (connection && command === 'inspect' && args[1] === '1' && ready.bridge_version !== version) args = args.slice(0, 1);
  if (!supportsCommand(ready.bridge_version, command, args) ||
      (legacy && desktopCommands.includes(command) && args.length && !new RegExp(modelPattern).test(args[0]))) {
    const required = requiresVersion(command, args);
    throw new Error(`This request requires the ${required} Creo bridge or later. Save your work and restart the dedicated session with the new launcher.`);
  }
  if (legacy && ready.bridge_version !== '1.7.2' && (args[0]?.includes('-') ||
      (command === 'assembly_add_component' && args[1].includes('-')))) {
    throw new Error('Hyphenated model names require the 1.7.2 Creo bridge or later. Rebuild and restart the dedicated session.');
  }
  const response = await runNative(ready, command, args.map(wireText), command === 'status' ? 3_000 : 45_000);
  if (command === 'status' && response.ok) {
    if (response.pid !== ready.pid || response.protocol !== ready.protocol) {
      throw new Error('The Creo bridge restarted while checking the connection.');
    }
    const upgrade = response.bridge_version !== version;
    const available = tools.filter(entry => supportsCommand(response.bridge_version, entry.command));
    return { ...response, mode: 'dedicated', read_only: false, upgrade_required: upgrade,
      available_tools: available.map(entry => entry.definition.name) };
  }
  return response;
}

async function readResponse(filePath) {
  let responseText;
  try {
    responseText = await readFile(filePath, 'utf8');
  } catch (error) {
    if (error.code === 'ENOENT') return undefined;
    throw error;
  }
  await unlink(filePath).catch(() => {});
  const response = JSON.parse(responseText);
  if (!isObject(response) || typeof response.ok !== 'boolean') {
    throw new Error('The Creo bridge returned a malformed response.');
  }
  return response;
}

async function runNative(runtime, command, args, timeoutMs) {
  const requestId = randomBytes(16).toString('hex');
  const request = join(queue, `${requestId}.req`);
  const temporary = join(queue, `${requestId}.tmp`);
  const response = join(queue, `${requestId}.res`);
  const deadline = Date.now() + timeoutMs;
  await writeFile(temporary, `${[runtime.epoch, deadline, command, ...args].join('\t')}\n`, { encoding: 'ascii', flag: 'wx' });
  try {
    await rename(temporary, request);
  } catch (error) {
    await unlink(temporary).catch(() => {});
    throw error;
  }

  while (Date.now() < deadline) {
    const result = await readResponse(response);
    if (result) return result;
    await delay(75);
  }
  const removed = await unlink(request).then(() => true, () => false);
  const finalResult = await readResponse(response);
  if (finalResult) return finalResult;
  if (removed) throw new Error('The Creo bridge timed out before accepting the request.');
  throw new Error('The Creo bridge timed out after the request may have been accepted. Inspect the model before retrying.');
}

async function savedPartPath(model) {
  return savedModelPath(model, 'prt', 'part');
}

async function savedAssemblyPath(model) {
  return savedModelPath(model, 'asm', 'assembly');
}

async function savedModelPath(model, extension, kind) {
  const pattern = new RegExp(`^${model}\\.${extension}(?:\\.(\\d+))?$`, 'i');
  let fileName;
  let newestVersion = -2n;
  for (const entry of await readdir(models, { withFileTypes: true })) {
    if (!entry.isFile()) continue;
    const match = pattern.exec(entry.name);
    if (!match) continue;
    const version = match[1] ? BigInt(match[1]) : -1n;
    if (version > newestVersion) {
      fileName = entry.name;
      newestVersion = version;
    }
  }
  if (!fileName) throw new Error(`Creo reported saving ${model}, but the saved ${kind} could not be found in the session models directory.`);
  return join(models, fileName);
}

function publicationSource(model, connection) {
  let initialStamp, initialized = false;
  return async (command, ...args) => {
    const result = await dispatch(command, [model, ...args], false, connection);
    if (!result.ok) {
      const detail = result.message || `${result.stage} (TOOLKIT ${result.code})`;
      throw new Error(`${command} failed: ${detail}`, { cause: result });
    }
    if (result.model?.toLowerCase() !== model) throw new Error('Unexpected model returned during export. Retry.');
    if (!initialized) {
      initialStamp = result.version_stamp;
      initialized = true;
    }
    if (initialStamp !== result.version_stamp) throw new Error('The model version changed during export. Retry.');
    const { ok, mode, read_only, ...data } = result;
    return data;
  };
}

async function assemblyData(read, includeMass, withBom) {
  const paths = new Map();
  let total, complete;
  const inconsistent = () => new Error('Assembly changed or inconsistent paths found between pages. Retry.');
  do {
    const page = await read('assembly_tree', String(paths.size), '100', '1', includeMass ? '1' : '0');
    total ??= page.total;
    complete ??= page.complete;
    if (!Number.isSafeInteger(total) || total < 0 || page.total !== total || page.complete !== complete ||
        !Array.isArray(page.occurrences) || (paths.size < total && !page.occurrences.length)) throw inconsistent();
    for (const item of page.occurrences) {
      const key = item.path.join('/');
      if (!key || paths.has(key)) throw inconsistent();
      paths.set(key, item);
    }
    if (paths.size > total || page.next_offset !== (paths.size < total ? paths.size : null)) throw inconsistent();
  } while (paths.size < total);
  const tree = { complete, occurrences: [...paths.values()], total, next_offset: null };
  if (!withBom) return { tree };
  const bom = await read('assembly_bom');
  if (bom.occurrences.length !== total || bom.complete !== complete) throw inconsistent();
  bom.occurrences = bom.occurrences.map(entry => {
    const key = entry.path.join('/');
    const item = paths.get(key);
    if (!item || entry.model !== item.model || entry.model_type !== item.model_type ||
        entry.status !== item.feature_status || entry.available !== item.available) throw inconsistent();
    paths.delete(key);
    return item;
  });
  return { tree, bom };
}

async function snapshotData(read, args, withBom) {
  const assembly = args.model_type === 'assembly';
  const { tree, bom } = assembly ? await assemblyData(read, args.include_mass, withBom) : {};
  const info = assembly ? await read('assembly_inspect') : await read('inspect', wireScalar(args.include_mass));
  const snapshot = { ...info, ...tree, model_type: args.model_type, include_mass: args.include_mass, label: args.label };
  return { snapshot, bom };
}

async function exportFiles(read, batch, args, requested, bom) {
  const operations = [], files = new Set(), exports = [];
  const drawing = requested.includes('drawing');
  const sequence = drawing ? [...requested.filter(name => !['native', 'drawing'].includes(name)), 'drawing'] : requested;
  for (const format of sequence) {
    const result = await read('deliver', args.model_type, format, batch.release_id);
    if (result.format !== format || !result.path) throw new Error(`Missing ${format} export.`);
    const { path, pdf_path, ...details } = result;
    for (const file of [path, pdf_path].filter(Boolean)) {
      if (dirname(resolve(file)).toLowerCase() !== batch.directory.toLowerCase()) throw new Error('Unexpected export directory.');
      files.add(basename(file).toLowerCase());
    }
    operations.push({ ...details, file: basename(path), pdf: pdf_path && basename(pdf_path), created_at: new Date().toISOString() });
    exports.push(result);
  }
  const entries = await readdir(batch.directory, { withFileTypes: true });
  const actual = new Map(entries.filter(entry => entry.isFile()).map(entry => [entry.name.toLowerCase(), entry.name]));
  if (drawing || requested.includes('native')) {
    const native = new Set();
    for (const name of actual.keys()) {
      const match = /^(.+\.(?:prt|asm))(?:\.\d+)?$/.exec(name);
      if (!match) continue;
      files.add(name);
      native.add(match[1]);
    }
    const dependencies = bom?.occurrences.filter(item => item.available) ?? [];
    for (const { model, model_type } of [args, ...dependencies]) {
      const file = model.toLowerCase() + (model_type === 'part' ? '.prt' : '.asm');
      if (!native.has(file)) throw new Error(`Missing native reference in backup: ${file}.`);
    }
  }
  const paths = [...files].map(name => {
    if (!actual.has(name)) throw new Error(`Missing export file: ${name}.`);
    return join(batch.directory, actual.get(name));
  });
  return { operations, exports, files: paths };
}

async function publish(command, args) {
  const connection = {};
  if (commands220.has(command)) {
    const ready = await readyRuntime().catch(error => {
      if (!(error instanceof BridgeUnavailable)) throw error;
      throw new Error(`${error.message} This tool requires a dedicated Creo session started with start-creo.ps1.`);
    });
    if (!supportsCommand(ready.bridge_version, command)) throw new Error('This request requires the 2.2.0 Creo bridge or later.');
    connection.epoch = ready.epoch;
  }
  const { compareSnapshots, createRelease, writeBom, writeRelease, writeSnapshot } = await import('./release-files.mjs');
  if (command === 'compare_snapshots') return { ok: true, ...await compareSnapshots(session, args.before_id, args.after_id) };
  const read = publicationSource(args.model ?? args.assembly, connection);
  const source = () => connection.desktop ? { mode: 'desktop_read_only', read_only: true } : { mode: 'dedicated' };
  if (command === 'export_bom') {
    const { bom } = await assemblyData(read, args.include_mass, true);
    return { ok: true, ...source(), model: bom.model, version_stamp: bom.version_stamp, ...await writeBom(session, bom) };
  }
  if (command === 'model_snapshot') {
    const { snapshot } = await snapshotData(read, args, false);
    return { ok: true, ...source(), version_stamp: snapshot.version_stamp, ...await writeSnapshot(session, snapshot) };
  }
  const packageRequested = command === 'release_package';
  const requested = packageRequested ? args.formats : [command === 'create_drawing' ? 'drawing' : args.format];
  const { snapshot, bom } = packageRequested ? await snapshotData(read, args, true) : {};
  const batch = await createRelease(session);
  const { operations, exports, files } = await exportFiles(read, batch, args, requested, bom);
  if (!packageRequested) return { ok: true, ...batch, ...exports[0], files };
  const final = await snapshotData(read, args, false);
  if (!isDeepStrictEqual(snapshot, final.snapshot)) throw new Error('Model changed during export. No package was published. Retry.');
  const result = await writeRelease(session, { ...batch, snapshot, bom, files, operations, version });
  return { ok: true, ...result, version_stamp: snapshot.version_stamp, operations };
}

async function runClearance(command, args) {
  const first = args.first_path ?? args.keepout_path;
  const second = args.second_path ?? args.under_path;
  const excluded = args.exclude_pairs ?? [];
  const used = new Set();
  const exclusions = excluded.map(({ first_path, second_path }) => {
    const paths = [wirePath(first_path), wirePath(second_path)].sort();
    const key = paths.join(',');
    if (paths[0] === paths[1] || used.has(key)) throw new Error('exclude_pairs requires unique pairs of distinct part paths.');
    used.add(key);
    return key;
  });
  if ((command === 'focus_pair' || command === 'minimum_distance') && wirePath(first) === wirePath(second)) {
    throw new Error('first_path and second_path must identify distinct part instances.');
  }
  const mode = args.mode ?? (args.screenshot ? 'nearest' : 'none');
  if (mode !== 'none') checkedValue(nameField, args.assembly, 'assembly');
  const fields = [args.assembly, wirePath(first), wirePath(second), String(args.threshold_mm),
    exclusions.join(';') || '-', mode, args.screenshot ? randomBytes(12).toString('hex') : '-'];
  const result = await dispatch(command, fields, mode !== 'none');
  if (!result.ok) return toolResult(result, true);
  result.check = command;
  result.scope = { first_path: first, second_path: second, exclude_pairs: excluded };
  if (args.report) {
    try {
      const { writeClearanceReport } = await import('./clearance-report.mjs');
      result.report = await writeClearanceReport(session, result);
    } catch (error) {
      result.report_error = error.message;
    }
  }
  return toolResult(result);
}

function toolResult(data, isError = false) {
  return { content: [{ type: 'text', text: JSON.stringify(data) }], ...(isError ? { isError: true } : {}) };
}

async function callTool(params) {
  try {
    if (!isObject(params) || typeof params.name !== 'string') throw new Error('A tool name is required.');
    const entry = tools.find(candidate => candidate.definition.name === params.name);
    if (!entry) throw new Error(`Unknown tool: ${params.name}.`);
    const checked = checkedObject(entry.definition.inputSchema, Object.hasOwn(params, 'arguments') ? params.arguments : {});
    if (clearanceCommands.has(entry.command)) return await runClearance(entry.command, checked);
    if (publicationReads.includes(entry.command) || commands220.has(entry.command)) return toolResult(await publish(entry.command, checked));
    const args = argumentsFor(entry.definition, checked);
    const response = await dispatch(entry.command, args).catch(error => {
      if (entry.command !== 'status') throw error;
      return { ok: false, message: error.message };
    });
    if (entry.command === 'status') return toolResult({ ...response, server_version: version, connected: response.ok });
    if (response.ok && entry.command === 'save') response.path = await savedPartPath(args[0]);
    if (response.ok && entry.command === 'save_assembly') response.path = await savedAssemblyPath(args[0]);
    return toolResult(response, !response.ok);
  } catch (error) {
    const detail = error.cause?.ok === false ? error.cause : {};
    return toolResult({ ...detail, ok: false, message: error.message }, true);
  }
}

function rpcError(id, code, message) {
  return { jsonrpc: '2.0', id, error: { code, message } };
}

async function respond(message) {
  if (!isObject(message) || message.jsonrpc !== '2.0' || typeof message.method !== 'string') {
    return rpcError(null, -32600, 'Invalid Request');
  }
  if (!Object.hasOwn(message, 'id')) return undefined;
  const { id, method, params } = message;
  if (typeof id !== 'string' && !Number.isInteger(id)) return rpcError(null, -32600, 'Invalid Request ID');
  let result;
  switch (method) {
    case 'initialize':
      if (!isObject(params) || typeof params.protocolVersion !== 'string') {
        return rpcError(id, -32602, 'A requested protocol version is required.');
      }
      result = {
        protocolVersion: protocols.includes(params.protocolVersion) ? params.protocolVersion : protocols[0],
        capabilities: { tools: {} },
        serverInfo: { name: 'creo2-m250', version },
      };
      break;
    case 'ping':
      result = {};
      break;
    case 'tools/list':
      result = { tools: tools.map(entry => entry.definition) };
      break;
    case 'tools/call':
      result = await callTool(params);
      break;
    default:
      return rpcError(id, -32601, 'Method not found');
  }
  return { jsonrpc: '2.0', id, result };
}

const input = createInterface({ input: process.stdin, crlfDelay: Infinity, terminal: false });
for await (const line of input) {
  if (!line.trim()) continue;
  let message;
  try {
    message = JSON.parse(line);
  } catch {
    process.stdout.write(`${JSON.stringify(rpcError(null, -32700, 'Parse error'))}\n`);
    continue;
  }
  const response = await respond(message);
  if (response) process.stdout.write(`${JSON.stringify(response)}\n`);
}
