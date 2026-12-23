import { execFile } from 'node:child_process';
import { randomBytes } from 'node:crypto';
import { readFile, readdir, rename, unlink, writeFile } from 'node:fs/promises';
import { dirname, join, resolve } from 'node:path';
import { createInterface } from 'node:readline';
import { setTimeout as delay } from 'node:timers/promises';
import { fileURLToPath } from 'node:url';
import { promisify } from 'node:util';

const launchedFrom = dirname(fileURLToPath(import.meta.url));
const options = process.argv.slice(2);
if (options.length && (options.length !== 2 || options[0] !== '--session' || !options[1])) {
  throw new Error('Usage: node server.mjs [--session <directory>]');
}
const session = resolve(options[1] || process.env.CREO2_BRIDGE_SESSION || join(launchedFrom, 'session'));
const queue = join(session, 'queue');
const models = join(session, 'models');
const bridgeProtocol = 9;
const version = '1.7.2';
const reader = join(launchedFrom, 'bin', 'creo2_reader.exe');
const desktopCommands = ['status', 'assembly_inspect', 'assembly_bom'];
const runFile = promisify(execFile);
const mmLimit = 100_000;
const idLimit = 2_147_483_647;
const modelPattern = '^[A-Za-z][A-Za-z0-9_-]{0,29}(?![\\s\\S])';
const reservedName = /^(con|prn|aux|nul|com[0-9]|lpt[0-9]|mmns_part_solid|mmns_part_sheetmetal)$/i;
const nameField = { type: 'string', pattern: modelPattern, description: 'Creo model name without an extension.' };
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
  tool('creo_status', 'status', 'Check the local Creo 2.0 M250 connection. Desktop read-only mode supports status, assembly inspection and BOM only.'),
  tool('creo_new_part', 'new', 'Create a millimeter Creo solid or sheet-metal part in the bridge session.',
    { name: nameField, part_type: { type: 'string', enum: ['solid', 'sheet_metal'], default: 'solid' } }, ['name']),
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
  tool('creo_extrude_surface', 'extrude_surface', 'Extrude an existing closed XY sketch in +Z as an uncapped native quilt linked to the sketch.',
    { model: nameField, sketch_id: positiveId, depth_mm: sizeField }),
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
  tool('creo_inspect', 'inspect', 'Read native feature IDs, parent feature IDs, sketch section frames, dimension symbols, mass properties and model bounds.', { model: nameField }),
  tool('creo_assembly_inspect', 'assembly_inspect', 'Read native assembly components, placement transforms, placed state and under-constrained state.', { assembly: nameField }),
  tool('creo_assembly_geometry', 'assembly_geometry', 'List assembly or component face and reference geometry in the selected model’s local coordinates. Obtain nested paths from creo_assembly_bom.',
    { assembly: nameField, component_path: { ...componentPath, default: [] },
      include_edges: { type: 'boolean', default: false }, include_references: { type: 'boolean', default: true },
      include_quilts: { type: 'boolean', default: false }, surface_id: positiveId }, ['assembly']),
  tool('creo_assembly_set_constraints', 'assembly_set_constraints',
    'Replace the full set of native placement constraints on a direct component. Use local reference geometry from creo_assembly_geometry. Mate, offset and orient use planes, Align also accepts two axes, Insert uses coaxial surfaces, and CSYS uses coordinate systems.',
    { assembly: nameField, component_id: positiveId,
      constraints: { type: 'array', items: constraintField, minItems: 1, maxItems: 16 } }),
  tool('creo_assembly_get_constraints', 'assembly_get_constraints', 'Read native component constraints, reference paths and geometry IDs, sides, offsets and placement state.',
    { assembly: nameField, component_id: positiveId }),
  tool('creo_assembly_bom', 'assembly_bom', 'Read grouped part and subassembly quantities and the recursive component occurrence tree. Suppressed occurrences are listed with their status.',
    { assembly: nameField }),
  tool('creo_assembly_interference', 'assembly_interference', 'Check exact solid interference in the assembled master representation. Returns colliding part paths and overlap volumes in cubic millimeters. Touching faces do not count.',
    { assembly: nameField }),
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
    { model: nameField, include_edges: { type: 'boolean', default: false },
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
    return value.map((item, index) => checkedValue(schema.items, item, `${key}[${index}]`));
  }
  if (schema.enum) {
    if (!schema.enum.includes(value)) throw new Error(`${key} must be one of ${schema.enum.join(', ')}.`);
  } else if (schema === nameField) {
    if (typeof value !== 'string' || !new RegExp(schema.pattern).test(value) || reservedName.test(value)) {
      throw new Error(`${key} must be a non-reserved Creo name of 1 to 30 ASCII letters, digits, hyphens or underscores, starting with a letter.`);
    }
    return value.toLowerCase();
  } else if (schema.type === 'string') {
    if (typeof value !== 'string' || !new RegExp(schema.pattern).test(value)) {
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

function argumentsFor(definition, rawArgs) {
  const args = checkedObject(definition.inputSchema, rawArgs);
  const { name, inputSchema } = definition;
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
  if (stage === 'find_loaded_desktop_assembly' && code === -4) return 'Open this assembly in the Creo desktop before reading it.';
  if (code === -10002) return 'The assembly must use millimeters.';
  return `Creo desktop read failed at ${stage} (TOOLKIT ${code}).`;
}

async function runDesktopRead(command, args, bridgeMessage) {
  const comm = process.env.PRO_COMM_MSG_EXE || join(process.env.ProgramFiles || 'C:\\Program Files',
    'PTC', 'Creo 2.0', 'Common Files', 'M250', 'x86e_win64', 'obj', 'pro_comm_msg.exe');
  let stdout;
  try {
    ({ stdout } = await runFile(reader, [command, ...args], {
      windowsHide: true, cwd: dirname(reader), timeout: 45_000,
      env: { ...process.env, PRO_COMM_MSG_EXE: comm },
    }));
  } catch (error) {
    if (error.code === 'ENOENT') throw new Error(`${bridgeMessage} Build bin/creo2_reader.exe with build.ps1 for desktop reads.`);
    throw new Error(`${bridgeMessage} Creo desktop reader ${error.killed ? 'timed out' : `failed (${error.code})`}.`);
  }
  const prefix = 'CREO_MCP_RESULT ';
  const records = stdout.split(/\r?\n/).filter(line => line.startsWith(prefix));
  const response = records.length === 1 && JSON.parse(records[0].slice(prefix.length));
  if (!isObject(response) || typeof response.ok !== 'boolean') throw new Error('Invalid Creo desktop reader response.');
  if (!response.ok) response.message = desktopFailure(response);
  if (command === 'status') {
    response.bridge_message = bridgeMessage;
    if (response.ok) response.available_tools = desktopCommands.map(name => `creo_${name}`);
  }
  return { ...response, mode: 'desktop_read_only', read_only: true };
}

async function dispatch(command, args) {
  let ready;
  try {
    ready = await readyRuntime();
  } catch (error) {
    if (!(error instanceof BridgeUnavailable) || process.env.CREO2_DESKTOP_READ === '0') throw error;
    if (!desktopCommands.includes(command)) {
      throw new Error(`${error.message} This tool requires a dedicated Creo session started with start-creo.ps1.`);
    }
    return runDesktopRead(command, args, error.message);
  }
  if (ready.bridge_version !== version && (args[0]?.includes('-') ||
      (command === 'assembly_add_component' && args[1].includes('-')))) {
    throw new Error(`Hyphenated model names require the ${version} Creo bridge. Rebuild and restart the dedicated session.`);
  }
  const response = await runNative(ready, command, args, command === 'status' ? 3_000 : 45_000);
  if (command === 'status' && response.ok) {
    if (response.pid !== ready.pid || response.protocol !== ready.protocol) {
      throw new Error('The Creo bridge restarted while checking the connection.');
    }
    return { ...response, mode: 'dedicated', read_only: false };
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

function toolResult(data, isError = false) {
  return { content: [{ type: 'text', text: JSON.stringify(data) }], ...(isError ? { isError: true } : {}) };
}

async function callTool(params) {
  try {
    if (!isObject(params) || typeof params.name !== 'string') throw new Error('A tool name is required.');
    const entry = tools.find(candidate => candidate.definition.name === params.name);
    if (!entry) throw new Error(`Unknown tool: ${params.name}.`);
    const args = argumentsFor(entry.definition, Object.hasOwn(params, 'arguments') ? params.arguments : {});
    const response = await dispatch(entry.command, args).catch(error => {
      if (entry.command !== 'status') throw error;
      return { ok: false, message: error.message };
    });
    if (entry.command === 'status') return toolResult({ ...response, connected: response.ok });
    if (response.ok && entry.command === 'save') response.path = await savedPartPath(args[0]);
    if (response.ok && entry.command === 'save_assembly') response.path = await savedAssemblyPath(args[0]);
    return toolResult(response, !response.ok);
  } catch (error) {
    return toolResult({ ok: false, message: error.message }, true);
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
