import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { createHash } from 'node:crypto';
import { readFile } from 'node:fs/promises';
import { createInterface } from 'node:readline';
import { dirname, isAbsolute, join } from 'node:path';
import { fileURLToPath } from 'node:url';

const base = dirname(fileURLToPath(import.meta.url));
const server = spawn(process.execPath, [join(base, 'server.mjs'), ...process.argv.slice(2)], {
  stdio: ['pipe', 'pipe', 'inherit'], windowsHide: true,
  env: { ...process.env, CREO2_DESKTOP_READ: '0' },
});
const lines = createInterface({ input: server.stdout });
const pending = new Map();
let nextId = 0;
lines.on('line', line => {
  const message = JSON.parse(line);
  const request = pending.get(message.id);
  if (!request) return;
  pending.delete(message.id);
  clearTimeout(request.timer);
  if (message.error) request.reject(new Error(JSON.stringify(message.error)));
  else request.resolve(message.result);
});
server.on('exit', (code, signal) => {
  for (const request of pending.values()) {
    clearTimeout(request.timer);
    request.reject(new Error(`MCP exited before replying (${code ?? signal})`));
  }
  pending.clear();
});
function rpc(method, params = {}) {
  const id = ++nextId;
  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => { pending.delete(id); reject(new Error(`MCP timeout in ${method}`)); }, 70000);
    pending.set(id, { resolve, reject, timer });
    server.stdin.write(`${JSON.stringify({ jsonrpc: '2.0', id, method, params })}\n`);
  });
}
async function call(name, args = {}) {
  const result = await rpc('tools/call', { name, arguments: args });
  assert.equal(Boolean(result.isError), false, result.content?.[0]?.text);
  return JSON.parse(result.content[0].text);
}
async function expectError(name, args, pattern) {
  const result = await rpc('tools/call', { name, arguments: args });
  assert.equal(result.isError, true, JSON.stringify(result));
  assert.match(result.content[0].text, pattern);
}
function near(actual, expected) {
  assert.ok(Number.isFinite(actual) && Math.abs(actual - expected) < Math.max(1e-6, Math.abs(expected) * 0.0005),
    `${actual} vs ${expected}`);
}
function feature(inspection, id, type) {
  const item = inspection.features.find(entry => entry.id === id);
  assert.equal(item?.type, type, JSON.stringify(item));
  assert.equal(item.status, 0, JSON.stringify(item));
  return item;
}
function dimension(item, prefix, unit = 'mm') {
  const result = item?.dimensions.find(entry => entry.symbol.startsWith(prefix));
  assert.ok(result, `${prefix}: ${JSON.stringify(item)}`);
  assert.equal(result.driving, true, JSON.stringify(result));
  assert.equal(result.unit, unit, JSON.stringify(result));
  assert.equal(result.length_mm, unit === 'mm', JSON.stringify(result));
  return result;
}

function editDimension(model, item, size, value) {
  return call('creo_set_dimension', { model, feature_id: item.id, dimension_symbol: size.symbol,
    [size.unit === 'deg' ? 'value_deg' : 'value_mm']: value });
}

function assertParents(item, ...ids) {
  assert.ok(ids.every(id => item.parent_ids?.includes(id)), JSON.stringify(item));
}

function dot(first, second) {
  return first.reduce((sum, coordinate, index) => sum + coordinate * second[index], 0);
}

function project(point, origin, axis) {
  return dot(point.map((coordinate, index) => coordinate - origin[index]), axis);
}

function pointInFrame(frame, u, v) {
  return frame.origin_mm.map((coordinate, index) => coordinate + u * frame.u_axis[index] + v * frame.v_axis[index]);
}

function centerOnPlane(frame, point) {
  return { center_x_mm: project(point, frame.origin_mm, frame.u_axis),
    center_y_mm: project(point, frame.origin_mm, frame.v_axis) };
}

function directionToward(sketch, target) {
  const normalDot = dot(sketch.section_frame.normal, target);
  near(Math.abs(normalDot), 1);
  return normalDot > 0 ? '+normal' : '-normal';
}

function quiltFaces(geometry, featureId) {
  const quilt = geometry.quilts.find(item => item.surfaces.some(face => face.feature_id === featureId));
  assert.ok(quilt, `No quilt for ${featureId}.`);
  assert.ok(quilt.surfaces.every(face => face.feature_id === featureId), JSON.stringify(quilt));
  return quilt.surfaces;
}

function totalArea(faces) {
  return faces.reduce((area, face) => {
    assert.ok(Number.isFinite(face.area_mm2), JSON.stringify(face));
    return area + face.area_mm2;
  }, 0);
}

async function verifyRevolve() {
  const model = `agent_revolve_${Date.now().toString(36)}`;
  await call('creo_new_part', { name: model });
  const sketch = await call('creo_rectangle_sketch', { model, width_mm: 20, height_mm: 10 });
  const axis = await call('creo_datum_axis', { model, direction: 'y', offset_mm: -20 });
  const throughOrigin = await call('creo_datum_axis', { model, direction: 'x' });
  const positiveOffset = await call('creo_datum_axis', { model, direction: 'x', offset_mm: 22 });
  const { axes } = await call('creo_geometry', { model, include_references: true });
  for (const [datum, fixedCoordinate, parallelComponent, offset] of
    [[axis, 0, 1, -20], [throughOrigin, 1, 0, 0], [positiveOffset, 1, 0, 22]]) {
    const reference = axes.find(item => item.id === datum.axis_id);
    assert.equal(reference?.feature_id, datum.feature_id);
    near(reference.origin_mm[fixedCoordinate], offset);
    near(reference.origin_mm[2], 0);
    near(Math.abs(reference.direction[parallelComponent]), 1);
  }
  const initial = await call('creo_inspect', { model });
  feature(initial, axis.feature_id, 'datum_axis');
  await expectError('creo_revolve', { model, sketch_id: sketch.feature_id, axis_id: throughOrigin.axis_id, angle_deg: 120 }, /stage/i);
  assert.deepEqual((await call('creo_inspect', { model })).features, initial.features);

  const revolved = await call('creo_revolve', { model, sketch_id: sketch.feature_id, axis_id: axis.axis_id, angle_deg: 120 });
  const surface = await call('creo_revolve', { model, sketch_id: sketch.feature_id, axis_id: axis.axis_id,
    angle_deg: 180, output: 'surface' });
  async function verify(solidAngle, surfaceAngle) {
    const inspection = await call('creo_inspect', { model });
    const solidItem = feature(inspection, revolved.feature_id, 'revolve');
    const surfaceItem = feature(inspection, surface.feature_id, 'revolved_surface');
    assertParents(solidItem, sketch.feature_id, axis.feature_id);
    assertParents(surfaceItem, sketch.feature_id, axis.feature_id);
    near(dimension(solidItem, 'REVOLVE_ANGLE_', 'deg').value, solidAngle);
    near(dimension(surfaceItem, 'REVOLVE_ANGLE_', 'deg').value, surfaceAngle);
    near(inspection.volume_mm3, 20 * 10 * 20 * solidAngle * Math.PI / 180);
    const geometry = await call('creo_geometry', { model, include_quilts: true });
    const faces = quiltFaces(geometry, surface.feature_id);
    assert.equal(faces.length, 4);
    near(totalArea(faces), 1200 * surfaceAngle * Math.PI / 180);
    return { solidItem, surfaceItem };
  }
  const { solidItem, surfaceItem } = await verify(120, 180);
  await editDimension(model, solidItem, dimension(solidItem, 'REVOLVE_ANGLE_', 'deg'), 180);
  await verify(180, 180);
  await call('creo_save_part', { model });
  await call('creo_open_part', { name: model, reload: true });
  await verify(180, 180);
  await editDimension(model, solidItem, dimension(solidItem, 'REVOLVE_ANGLE_', 'deg'), 360);
  await editDimension(model, surfaceItem, dimension(surfaceItem, 'REVOLVE_ANGLE_', 'deg'), 90);
  await verify(360, 90);
  const saved = await call('creo_save_part', { model });
  console.log(JSON.stringify({ model, path: saved.path, features: [sketch, axis, revolved, surface] }));
  return model;
}

async function verifySweep() {
  const model = `agent_sweep_${Date.now().toString(36)}`;
  await call('creo_new_part', { name: model });
  const line = await call('creo_line_sketch', { model, start_x_mm: -7, start_y_mm: 3, end_x_mm: 25, end_y_mm: 27 });
  const swept = await call('creo_sweep', { model, curve_id: line.curve_id, diameter_mm: 8 });
  const surface = await call('creo_sweep', { model, curve_id: line.curve_id, diameter_mm: 12, output: 'surface' });
  async function verify(length, diameter, surfaceDiameter) {
    const inspection = await call('creo_inspect', { model });
    const sketch = feature(inspection, line.feature_id, 'sketch');
    const solidItem = feature(inspection, swept.feature_id, 'sweep');
    const surfaceItem = feature(inspection, surface.feature_id, 'swept_surface');
    assertParents(solidItem, line.feature_id);
    assertParents(surfaceItem, line.feature_id);
    near(dimension(sketch, 'LINE_LENGTH_').value, length);
    near(dimension(solidItem, 'SWEEP_DIAMETER_').value, diameter);
    near(dimension(surfaceItem, 'SWEEP_DIAMETER_').value, surfaceDiameter);
    near(inspection.volume_mm3, Math.PI * (diameter / 2) ** 2 * length);
    const geometry = await call('creo_geometry', { model, include_references: true, include_quilts: true });
    const trajectory = geometry.curves.find(item => item.id === line.curve_id);
    assert.equal(trajectory?.feature_id, line.feature_id);
    near(trajectory.length_mm, length);
    const endpoints = [trajectory.start_mm, trajectory.end_mm].sort((first, second) => first[0] - second[0]);
    const expected = [-7, 3, 0, -7 + 0.8 * length, 3 + 0.6 * length, 0];
    endpoints.flat().forEach((component, index) => near(component, expected[index]));
    const cylinders = geometry.surfaces.filter(face => face.feature_id === swept.feature_id && face.type === 'cylinder');
    assert.ok(cylinders.length, JSON.stringify(geometry.surfaces));
    for (const face of cylinders) near(face.radius_mm, diameter / 2);
    near(totalArea(quiltFaces(geometry, surface.feature_id)), Math.PI * surfaceDiameter * length);
    return { sketch, solidItem, surfaceItem };
  }
  const { sketch, solidItem, surfaceItem } = await verify(40, 8, 12);
  await editDimension(model, solidItem, dimension(solidItem, 'SWEEP_DIAMETER_'), 10);
  await verify(40, 10, 12);
  await call('creo_save_part', { model });
  await call('creo_open_part', { name: model, reload: true });
  await verify(40, 10, 12);
  await editDimension(model, sketch, dimension(sketch, 'LINE_LENGTH_'), 45);
  await editDimension(model, surfaceItem, dimension(surfaceItem, 'SWEEP_DIAMETER_'), 14);
  await verify(45, 10, 14);
  const saved = await call('creo_save_part', { model });
  console.log(JSON.stringify({ model, path: saved.path, features: [line, swept, surface] }));
}

async function verifyArcSweep() {
  const model = `agent_arc_sweep_${Date.now().toString(36)}`;
  const initialRadius = 32;
  const initialSweep = 120;
  const initialDiameter = 6;
  const arcLength = (radius, sweep) => radius * sweep * Math.PI / 180;
  const expectedVolume = (radius, sweep, diameter) =>
    Math.PI * (diameter / 2) ** 2 * arcLength(radius, sweep);
  await call('creo_new_part', { name: model });
  const path = await call('creo_arc_sketch', { model, radius_mm: initialRadius,
    start_angle_deg: 210, sweep_angle_deg: initialSweep });
  const solid = await call('creo_sweep', { model, curve_id: path.curve_id,
    diameter_mm: initialDiameter });
  const surface = await call('creo_sweep', { model, curve_id: path.curve_id,
    diameter_mm: 4, output: 'surface' });

  async function verify(radius, sweep, solidDiameter, surfaceDiameter) {
    const inspection = await call('creo_inspect', { model });
    const trajectory = feature(inspection, path.feature_id, 'sketch');
    const solidSweep = feature(inspection, solid.feature_id, 'sweep');
    const surfaceSweep = feature(inspection, surface.feature_id, 'swept_surface');
    assertParents(solidSweep, trajectory.id);
    assertParents(surfaceSweep, trajectory.id);
    near(dimension(trajectory, 'ARC_RADIUS_').value, radius);
    near(dimension(trajectory, 'ARC_SWEEP_', 'deg').value, sweep);
    near(dimension(solidSweep, 'SWEEP_DIAMETER_').value, solidDiameter);
    near(dimension(surfaceSweep, 'SWEEP_DIAMETER_').value, surfaceDiameter);
    near(inspection.volume_mm3, expectedVolume(radius, sweep, solidDiameter));
    const geometry = await call('creo_geometry', { model, include_quilts: true });
    const quilt = quiltFaces(geometry, surface.feature_id);
    assert.ok(quilt.length > 0, JSON.stringify(geometry.quilts));
    near(totalArea(quilt), Math.PI * surfaceDiameter * arcLength(radius, sweep));
    return { trajectory, solidSweep, surfaceSweep, volume: inspection.volume_mm3 };
  }

  await verify(initialRadius, initialSweep, initialDiameter, 4);
  await call('creo_save_part', { model });
  await call('creo_open_part', { name: model, reload: true });
  const reopened = await verify(initialRadius, initialSweep, initialDiameter, 4);
  await editDimension(model, reopened.trajectory, dimension(reopened.trajectory, 'ARC_RADIUS_'), 35);
  await editDimension(model, reopened.trajectory, dimension(reopened.trajectory, 'ARC_SWEEP_', 'deg'), 90);
  await editDimension(model, reopened.solidSweep, dimension(reopened.solidSweep, 'SWEEP_DIAMETER_'), 8);
  await editDimension(model, reopened.surfaceSweep, dimension(reopened.surfaceSweep, 'SWEEP_DIAMETER_'), 5);
  const saved = await call('creo_save_part', { model });
  await call('creo_open_part', { name: model, reload: true });
  await verify(35, 90, 8, 5);
  console.log(JSON.stringify({ model, path: saved.path, features: [path, solid, surface] }));

  const center = [8, -6];
  const surfaceDiameter = 4;
  for (const [start, sweep] of [[320, 220], [25, 180]]) {
    const boundaryModel = `${model}_${sweep}`;
    await call('creo_new_part', { name: boundaryModel });
    const arc = await call('creo_arc_sketch', { model: boundaryModel, radius_mm: initialRadius,
      center_x_mm: center[0], center_y_mm: center[1], start_angle_deg: start, sweep_angle_deg: sweep });
    const arcSolid = await call('creo_sweep', { model: boundaryModel, curve_id: arc.curve_id,
      diameter_mm: initialDiameter });
    const arcSurface = await call('creo_sweep', { model: boundaryModel, curve_id: arc.curve_id,
      diameter_mm: surfaceDiameter, output: 'surface' });
    const inspection = await call('creo_inspect', { model: boundaryModel });
    assertParents(feature(inspection, arcSolid.feature_id, 'sweep'), arc.feature_id);
    assertParents(feature(inspection, arcSurface.feature_id, 'swept_surface'), arc.feature_id);
    near(inspection.volume_mm3, expectedVolume(initialRadius, sweep, initialDiameter));

    const geometry = await call('creo_geometry', { model: boundaryModel, include_references: true,
      include_edges: true, include_quilts: true });
    verifyArc(geometry, arc, center, initialRadius, sweep, start);
    near(totalArea(quiltFaces(geometry, arcSurface.feature_id)), Math.PI * surfaceDiameter * arcLength(initialRadius, sweep));
    const caps = geometry.surfaces.filter(face => face.feature_id === arcSolid.feature_id && face.type === 'plane');
    assert.equal(caps.length, 2, JSON.stringify(caps));
    for (const angle of [start, start + sweep]) {
      const radians = angle * Math.PI / 180;
      const endpoint = [center[0] + initialRadius * Math.cos(radians), center[1] + initialRadius * Math.sin(radians), 0];
      const cap = caps.find(face => face.contours.some(contour => contour.edges.some(edge => samePoint(edge.center_mm, endpoint))));
      assert.ok(cap, `No sweep cap at ${endpoint.join(', ')}: ${JSON.stringify(caps)}`);
      near(cap.area_mm2, Math.PI * (initialDiameter / 2) ** 2);
      near(Math.abs(-Math.sin(radians) * cap.normal[0] + Math.cos(radians) * cap.normal[1]), 1);
    }
  }

  const closedModel = `${model}_full`;
  await call('creo_new_part', { name: closedModel });
  const circle = await call('creo_circle_sketch', { model: closedModel, diameter_mm: 30 });
  const before = await call('creo_inspect', { model: closedModel });
  await expectError('creo_sweep', { model: closedModel, curve_id: circle.curve_id, diameter_mm: initialDiameter },
    /"code"\s*:\s*-18\b/);
  const after = await call('creo_inspect', { model: closedModel });
  assert.deepEqual(after.features, before.features);
  assert.equal(after.volume_mm3, before.volume_mm3);
}

async function verifyEdgeSweep() {
  const model = `agent_edge_${Date.now().toString(36)}`;
  await call('creo_new_part', { name: model });
  const sketch = await call('creo_rectangle_sketch', { model, width_mm: 30, height_mm: 20 });
  const base = await call('creo_extrude', { model, sketch_id: sketch.feature_id, depth_mm: 10 });
  const geometry = await call('creo_geometry', { model, include_edges: true });
  const top = geometry.surfaces.find(face => face.type === 'plane' && Math.abs(face.origin_mm[2] - 10) < 1e-6 && Math.abs(face.normal[2]) > 0.99);
  assert.ok(top, JSON.stringify(geometry.surfaces));
  const edge = straightEdge(top, point => Math.abs(point[1] - 10) < 1e-6);
  const surface = await call('creo_sweep', { model, edge_id: edge.id, diameter_mm: 4, output: 'surface' });
  const solid = await call('creo_sweep', { model, edge_id: edge.id, diameter_mm: 5 });
  const inspection = await call('creo_inspect', { model });
  assertParents(feature(inspection, surface.feature_id, 'swept_surface'), base.feature_id);
  assertParents(feature(inspection, solid.feature_id, 'sweep'), base.feature_id);
  near(totalArea(quiltFaces(await call('creo_geometry', { model, include_quilts: true }), surface.feature_id)), 30 * 4 * Math.PI);
  near(inspection.volume_mm3, 6000 + 0.75 * Math.PI * 2.5 ** 2 * 30);
  await call('creo_save_part', { model });
  return { model, solidId: solid.feature_id, volume: inspection.volume_mm3 };
}

async function verifySurfaces() {
  const model = `agent_surfaces_${Date.now().toString(36)}`;
  await call('creo_new_part', { name: model });
  const sketch = await call('creo_rectangle_sketch', { model, width_mm: 30, height_mm: 15 });
  const fill = await call('creo_fill_surface', { model, sketch_id: sketch.feature_id });
  const extrusion = await call('creo_extrude_surface', { model, sketch_id: sketch.feature_id, depth_mm: 12 });
  async function verify(width, height, depth) {
    const inspection = await call('creo_inspect', { model });
    const outline = feature(inspection, sketch.feature_id, 'sketch');
    const extruded = feature(inspection, extrusion.feature_id, 'extruded_surface');
    assertParents(feature(inspection, fill.feature_id, 'fill_surface'), sketch.feature_id);
    assertParents(extruded, sketch.feature_id);
    near(inspection.volume_mm3, 0);
    const geometry = await call('creo_geometry', { model, include_quilts: true, include_edges: true });
    assert.equal(geometry.surfaces.length, 0);
    const filled = quiltFaces(geometry, fill.feature_id);
    assert.equal(filled.length, 1);
    near(totalArea(filled), width * height);
    near(Math.abs(filled[0].normal[2]), 1);
    const sides = quiltFaces(geometry, extrusion.feature_id);
    assert.equal(sides.length, 4);
    near(totalArea(sides), 2 * (width + height) * depth);
    near(dimension(extruded, 'SURFACE_DEPTH_').value, depth);
    const z = sides.flatMap(face => face.contours.flatMap(contour => contour.edges.flatMap(edge => [edge.start_mm[2], edge.end_mm[2]])));
    near(Math.min(...z), 0);
    near(Math.max(...z), depth);
    const selected = await call('creo_geometry', { model, include_quilts: true, surface_id: filled[0].id });
    assert.equal(selected.quilts.length, 1);
    assert.deepEqual(selected.quilts[0].surfaces.map(face => face.id), [filled[0].id]);
    return { outline, extruded };
  }
  const { outline, extruded } = await verify(30, 15, 12);
  await editDimension(model, outline, dimension(outline, 'RECT_WIDTH_'), 36);
  await verify(36, 15, 12);
  await call('creo_save_part', { model });
  await call('creo_open_part', { name: model, reload: true });
  await verify(36, 15, 12);
  await editDimension(model, outline, dimension(outline, 'RECT_HEIGHT_'), 18);
  await editDimension(model, extruded, dimension(extruded, 'SURFACE_DEPTH_'), 16);
  await verify(36, 18, 16);
  const saved = await call('creo_save_part', { model });
  console.log(JSON.stringify({ model, path: saved.path, features: [sketch, fill, extrusion] }));
}

function samePoint(actual, expected) {
  return actual?.length === expected.length && actual.every((value, coordinate) =>
    Math.abs(value - expected[coordinate]) < 1e-5);
}

function verifyCircularGeometry(curve, center, radius) {
  near(curve.radius_mm, radius);
  assert.ok(samePoint(curve.center_mm, [...center, 0]), JSON.stringify(curve));
}

function verifyCircle(geometry, sketch, center, diameter) {
  const curves = geometry.curves.filter(curve => curve.feature_id === sketch.feature_id);
  const primary = curves.find(curve => curve.id === sketch.curve_id);
  assert.ok(primary, JSON.stringify(curves));
  const profile = primary.type === 'circle' ? [primary] : curves;
  for (const curve of profile) {
    assert.ok(['arc', 'circle'].includes(curve.type), JSON.stringify(curve));
    verifyCircularGeometry(curve, center, diameter / 2);
  }
  near(profile.reduce((sum, curve) => sum + curve.length_mm, 0), Math.PI * diameter);
}

function verifyArc(geometry, sketch, center, radius, sweep, start) {
  const curve = geometry.curves.find(entry => entry.id === sketch.curve_id);
  assert.equal(curve?.feature_id, sketch.feature_id, JSON.stringify(curve));
  assert.equal(curve.type, 'arc');
  verifyCircularGeometry(curve, center, radius);
  near(curve.length_mm, radius * sweep * Math.PI / 180);
  if (start !== undefined) {
    const [first, last] = [start, start + sweep].map(angle => {
      const radians = angle * Math.PI / 180;
      return [center[0] + radius * Math.cos(radians), center[1] + radius * Math.sin(radians), 0];
    });
    assert.ok((samePoint(curve.start_mm, first) && samePoint(curve.end_mm, last)) ||
      (samePoint(curve.start_mm, last) && samePoint(curve.end_mm, first)), JSON.stringify(curve));
  }
}

async function verifyCircularSketchAndCut() {
  const model = `agent_circular_${Date.now().toString(36)}`;
  await call('creo_new_part', { name: model });
  const stockSketch = await call('creo_rectangle_sketch', { model, width_mm: 60, height_mm: 48 });
  const stock = await call('creo_extrude', { model, sketch_id: stockSketch.feature_id, depth_mm: 12 });
  const blindProfile = await call('creo_circle_sketch', { model, center_x_mm: -15, center_y_mm: 9, diameter_mm: 10 });
  const throughProfile = await call('creo_circle_sketch', { model, center_x_mm: 17, center_y_mm: 10, diameter_mm: 8 });
  const arc = await call('creo_arc_sketch', { model, center_x_mm: 8, center_y_mm: -6, radius_mm: 7,
    start_angle_deg: 320, sweep_angle_deg: 220 });
  const quarterArc = await call('creo_arc_sketch', { model, radius_mm: 5, start_angle_deg: -360, sweep_angle_deg: 90 });

  const before = await call('creo_inspect', { model });
  await expectError('creo_extrude_cut', { model, sketch_id: blindProfile.feature_id, depth_mm: 4, direction: '-z' }, /stage/i);
  const afterRejection = await call('creo_inspect', { model });
  assert.deepEqual(afterRejection.features, before.features);
  near(afterRejection.volume_mm3, before.volume_mm3);
  const blind = await call('creo_extrude_cut', { model, sketch_id: blindProfile.feature_id, depth_mm: 4, direction: '+z' });
  const through = await call('creo_extrude_cut', { model, sketch_id: throughProfile.feature_id });

  async function verify(diameter, radius, sweep, depth, start) {
    const inspection = await call('creo_inspect', { model });
    const outline = feature(inspection, blindProfile.feature_id, 'sketch');
    const trajectory = feature(inspection, arc.feature_id, 'sketch');
    const blindCut = feature(inspection, blind.feature_id, 'cut');
    const throughCut = feature(inspection, through.feature_id, 'cut');
    assertParents(feature(inspection, stock.feature_id, 'extrusion'), stockSketch.feature_id);
    assertParents(blindCut, blindProfile.feature_id);
    assertParents(throughCut, throughProfile.feature_id);
    near(dimension(outline, 'CIRCLE_DIAMETER_').value, diameter);
    near(dimension(feature(inspection, throughProfile.feature_id, 'sketch'), 'CIRCLE_DIAMETER_').value, 8);
    near(dimension(trajectory, 'ARC_RADIUS_').value, radius);
    near(dimension(trajectory, 'ARC_SWEEP_', 'deg').value, sweep);
    near(dimension(blindCut, 'CUT_DEPTH_').value, depth);
    near(before.volume_mm3 - inspection.volume_mm3, Math.PI * ((diameter / 2) ** 2 * depth + 4 ** 2 * 12));

    const geometry = await call('creo_geometry', { model, include_references: true });
    verifyCircle(geometry, blindProfile, [-15, 9], diameter);
    verifyCircle(geometry, throughProfile, [17, 10], 8);
    verifyArc(geometry, arc, [8, -6], radius, sweep, start);
    verifyArc(geometry, quarterArc, [0, 0], 5, 90, 0);
    for (const [cut, center, wallRadius, wallDepth] of [[blindCut, [-15, 9], diameter / 2, depth], [throughCut, [17, 10], 4, 12]]) {
      const walls = geometry.surfaces.filter(face => face.feature_id === cut.id && face.type === 'cylinder');
      assert.ok(walls.length, JSON.stringify(geometry.surfaces));
      for (const wall of walls) {
        near(wall.radius_mm, wallRadius);
        near(Math.abs(wall.axis[2]), 1);
        assert.ok(samePoint(wall.axis_origin_mm.slice(0, 2), center), JSON.stringify(wall));
      }
      near(totalArea(walls), 2 * Math.PI * wallRadius * wallDepth);
    }
    return { outline, trajectory, blindCut };
  }

  const initial = await verify(10, 7, 220, 4, 320);
  await editDimension(model, initial.outline, dimension(initial.outline, 'CIRCLE_DIAMETER_'), 12);
  await editDimension(model, initial.trajectory, dimension(initial.trajectory, 'ARC_RADIUS_'), 9);
  await verify(12, 9, 220, 4);
  await call('creo_save_part', { model });
  await call('creo_open_part', { name: model, reload: true });
  const reopened = await verify(12, 9, 220, 4);
  await editDimension(model, reopened.trajectory, dimension(reopened.trajectory, 'ARC_SWEEP_', 'deg'), 155);
  await editDimension(model, reopened.blindCut, dimension(reopened.blindCut, 'CUT_DEPTH_'), 6);
  await verify(12, 9, 155, 6);
  const saved = await call('creo_save_part', { model });
  await call('creo_open_part', { name: model, reload: true });
  await verify(12, 9, 155, 6);
  console.log(JSON.stringify({ model, path: saved.path, features: [stockSketch, stock, blindProfile, throughProfile, arc, quarterArc, blind, through] }));
}

async function verifyFlange() {
  const model = process.env.CREO2_SMOKE_FLANGE_MODEL || `agent_flange_${Date.now().toString(36)}`;
  const outerRadius = 45;
  const thickness = 12;
  const holeRadius = 3;
  const roundRadius = 2;
  const holeVolume = Math.PI * holeRadius ** 2 * thickness;
  await call('creo_new_part', { name: model });
  const profile = await call('creo_circle_sketch', { model, diameter_mm: 2 * outerRadius });
  const stock = await call('creo_extrude', { model, sketch_id: profile.feature_id, depth_mm: thickness });
  const axis = await call('creo_datum_axis', { model, direction: 'z' });
  const seed = await call('creo_through_hole', { model, extrude_id: stock.feature_id,
    x_mm: 27, y_mm: 0, diameter_mm: 2 * holeRadius, placement: 'datum_xy' });
  const pattern = await call('creo_circular_pattern', { model, seed_feature_id: seed.feature_id, axis_id: axis.axis_id, count: 4 });
  assert.equal(pattern.seed_feature_id, seed.feature_id);
  assert.equal(pattern.pattern_count, 4);

  async function verify(count, offset, rounded) {
    const inspection = await call('creo_inspect', { model });
    near(dimension(feature(inspection, profile.feature_id, 'sketch'), 'CIRCLE_DIAMETER_').value, 2 * outerRadius);
    const extrusion = feature(inspection, stock.feature_id, 'extrusion');
    assertParents(extrusion, profile.feature_id);
    near(dimension(extrusion, 'EXTRUDE_DEPTH_').value, thickness);
    feature(inspection, axis.feature_id, 'datum_axis');
    const original = feature(inspection, seed.feature_id, 'hole');
    const header = feature(inspection, pattern.feature_id, 'pattern');
    assert.equal(header.pattern_role, 'header', JSON.stringify(header));
    assert.equal(header.pattern_id, pattern.feature_id);
    assert.equal(header.seed_feature_id, seed.feature_id);
    assert.equal(header.pattern_count, count);
    assert.equal(original.pattern_role, 'seed', JSON.stringify(original));
    assert.equal(original.pattern_id, header.id);
    assert.equal(original.seed_feature_id, original.id);
    near(dimension(original, 'HOLE_OFFSET_X_').value, offset);
    const members = inspection.features.filter(item => item.pattern_id === header.id && item.pattern_role === 'member');
    assert.equal(members.length, count - 1, JSON.stringify(members));
    for (const member of members) {
      assert.equal(member.type, 'hole', JSON.stringify(member));
      assert.equal(member.status, 0, JSON.stringify(member));
      assert.equal(member.seed_feature_id, seed.feature_id);
    }

    const geometry = await call('creo_geometry', { model, include_references: true });
    verifyCircle(geometry, profile, [0, 0], 2 * outerRadius);
    const centerAxis = geometry.axes.find(item => item.id === axis.axis_id);
    assert.equal(centerAxis?.feature_id, axis.feature_id);
    near(centerAxis.origin_mm[0], 0);
    near(centerAxis.origin_mm[1], 0);
    near(Math.abs(centerAxis.direction[2]), 1);
    const holes = new Set([original.id, ...members.map(member => member.id)]);
    assert.equal(holes.size, count);
    const walls = geometry.surfaces.filter(face => face.type === 'cylinder' && holes.has(face.feature_id));
    for (const wall of walls) {
      near(wall.radius_mm, holeRadius);
      near(Math.abs(wall.axis[2]), 1);
    }
    assert.equal(new Set(walls.map(wall => wall.feature_id)).size, count, JSON.stringify(walls));
    const centers = Array.from({ length: count }, (_, index) => {
      const angle = 2 * Math.PI * index / count;
      return [offset * Math.cos(angle), offset * Math.sin(angle)];
    });
    for (const center of centers) {
      assert.ok(walls.some(wall => samePoint(wall.axis_origin_mm.slice(0, 2), center)),
        `Missing hole at (${center.join(', ')}): ${JSON.stringify(walls)}`);
    }
    assert.ok(walls.every(wall => centers.some(center => samePoint(wall.axis_origin_mm.slice(0, 2), center))), JSON.stringify(walls));
    near(totalArea(walls), count * 2 * Math.PI * holeRadius * thickness);

    let roundArea;
    if (rounded) {
      const round = feature(inspection, rounded.feature_id, 'round');
      near(dimension(round, 'ROUND_RADIUS_').value, roundRadius);
      const faces = geometry.surfaces.filter(face => face.feature_id === round.id);
      assert.ok(faces.length, JSON.stringify(geometry.surfaces));
      roundArea = totalArea(faces);
      assert.ok(roundArea > 0, JSON.stringify(faces));
    }
    return { original, volume: inspection.volume_mm3, roundArea };
  }

  const beforeRound = await verify(4, 27);
  near(beforeRound.volume, Math.PI * outerRadius ** 2 * thickness - 4 * holeVolume);
  const outline = await call('creo_geometry', { model, include_edges: true });
  const top = outline.surfaces.find(face => face.type === 'plane' && Math.abs(face.normal[2]) > 0.99 &&
    Math.abs(face.origin_mm[2] - thickness) < 1e-6);
  assert.ok(top, JSON.stringify(outline.surfaces));
  const outer = top.contours.filter(contour => contour.outer).flatMap(contour => contour.edges).find(edge =>
    ['arc', 'circle'].includes(edge.type) && [edge.start_mm, edge.end_mm].every(point => point &&
      Math.abs(point[2] - thickness) < 1e-5 && Math.abs(Math.hypot(point[0], point[1]) - outerRadius) < 1e-5) &&
    (edge.radius_mm === undefined || Math.abs(edge.radius_mm - outerRadius) < 1e-5));
  assert.ok(outer, JSON.stringify(top));
  const rounded = await call('creo_round', { model, edge_id: outer.id, radius_mm: roundRadius });
  const afterRound = await verify(4, 27, rounded);
  assert.ok(beforeRound.volume > afterRound.volume);

  await call('creo_save_part', { model });
  await call('creo_open_part', { name: model, reload: true });
  const reopened = await verify(4, 27, rounded);
  near(reopened.volume, afterRound.volume);
  near(reopened.roundArea, afterRound.roundArea);

  const updated = await call('creo_set_pattern_count', { model, seed_feature_id: seed.feature_id, count: 6 });
  assert.equal(updated.feature_id, pattern.feature_id);
  assert.equal(updated.seed_feature_id, seed.feature_id);
  assert.equal(updated.pattern_count, 6);
  const enlarged = await verify(6, 27, rounded);
  near(afterRound.volume - enlarged.volume, 2 * holeVolume);
  near(enlarged.roundArea, afterRound.roundArea);
  await editDimension(model, enlarged.original, dimension(enlarged.original, 'HOLE_OFFSET_X_'), 31);
  const shifted = await verify(6, 31, rounded);
  near(shifted.volume, enlarged.volume);
  near(shifted.roundArea, afterRound.roundArea);

  const saved = await call('creo_save_part', { model });
  await call('creo_open_part', { name: model, reload: true });
  const final = await verify(6, 31, rounded);
  near(final.volume, shifted.volume);
  near(final.roundArea, afterRound.roundArea);
  console.log(JSON.stringify({ model, path: saved.path, features: [profile, stock, axis, seed, updated, rounded],
    pattern_count: 6, bolt_circle_mm: 62, volume: final.volume }));
}

function straightEdge(surface, acceptsPoint) {
  const edge = surface.contours.flatMap(contour => contour.edges).find(edge =>
    edge.type === 'line' && edge.start_mm && edge.end_mm &&
    acceptsPoint(edge.start_mm) && acceptsPoint(edge.end_mm));
  assert.ok(edge, JSON.stringify(surface));
  return edge;
}

async function verifyPlanarDatumSketches() {
  const model = `agent_plane_${Date.now().toString(36)}`;
  await call('creo_new_part', { name: model });
  const { datum_planes: planes } = await call('creo_geometry', { model, include_references: true });
  const datum = planes.find(plane => Math.abs(plane.normal[0]) > 0.99);
  assert.ok(datum, JSON.stringify(planes));
  const datumSketch = { model, datum_plane_id: datum.id };
  const line = await call('creo_line_sketch', { ...datumSketch, start_x_mm: -7, start_y_mm: 3, end_x_mm: 25, end_y_mm: 27 });
  const arc = await call('creo_arc_sketch', { ...datumSketch, center_x_mm: 5, center_y_mm: -8,
    radius_mm: 3, start_angle_deg: 0, sweep_angle_deg: 90 });
  const circle = await call('creo_circle_sketch', { ...datumSketch, center_x_mm: 8, center_y_mm: 7, diameter_mm: 10 });
  const { curves } = await call('creo_geometry', { model, include_references: true });
  const lineCurve = curves.find(curve => curve.id === line.curve_id);
  const lineStart = pointInFrame(datum, -7, 3);
  const lineEnd = pointInFrame(datum, 25, 27);
  assert.ok(lineCurve, JSON.stringify(curves));
  const endpoints = [lineCurve.start_mm, lineCurve.end_mm];
  for (const point of [lineStart, lineEnd]) {
    assert.ok(endpoints.some(endpoint => endpoint.every((value, axis) => Math.abs(value - point[axis]) < 1e-5)), JSON.stringify(lineCurve));
  }
  const arcCurve = curves.find(curve => curve.id === arc.curve_id);
  near(arcCurve.length_mm, 1.5 * Math.PI);
  pointInFrame(datum, 5, -8).forEach((value, index) => near(arcCurve.center_mm[index], value));
  const solid = await call('creo_extrude', { model, sketch_id: circle.feature_id, depth_mm: 8,
    direction: directionToward(circle, [-1, 0, 0]) });
  const inspection = await call('creo_inspect', { model });
  for (const sketch of [line, arc, circle]) assertParents(feature(inspection, sketch.feature_id, 'sketch'), datum.feature_id);
  assertParents(feature(inspection, solid.feature_id, 'extrusion'), circle.feature_id);
  near(inspection.bounds_mm.min[0], -8);
  near(inspection.bounds_mm.max[0], 0);
  near(inspection.volume_mm3, 200 * Math.PI);
  await call('creo_save_part', { model });
}

async function verifyPlanarBracket() {
  const model = `agent_bracket_${Date.now().toString(36)}`;
  await call('creo_new_part', { name: model });
  const baseProfile = await call('creo_rectangle_sketch', { model, width_mm: 60, height_mm: 48 });
  const stock = await call('creo_extrude', { model, sketch_id: baseProfile.feature_id, depth_mm: 24 });
  const { surfaces } = await call('creo_geometry', { model, include_edges: true });
  const top = surfaces.find(face => face.type === 'plane' && Math.abs(face.origin_mm[2] - 24) < 1e-6 && Math.abs(face.normal[2]) > 0.99);
  assert.ok(top, JSON.stringify(surfaces));
  const edge = straightEdge(top, point => Math.abs(point[1] - 24) < 1e-6);
  const chamfer = await call('creo_chamfer', { model, edge_id: edge.id, distance_mm: 8 });
  const shaped = await call('creo_geometry', { model });
  const side = shaped.surfaces.find(face => face.type === 'plane' && Math.abs(face.origin_mm[0] - 30) < 1e-6 && Math.abs(face.normal[0]) > 0.99);
  const incline = shaped.surfaces.find(face => face.type === 'plane' && face.feature_id === chamfer.feature_id);
  assert.ok(side && incline, JSON.stringify(shaped.surfaces));
  const bossCenter = [30, -7, 11];
  const cutCenter = [9, 20, 20];
  const inward = [0, -Math.SQRT1_2, -Math.SQRT1_2];
  near(dot(side.outward_normal, [1, 0, 0]), 1);
  near(dot(incline.outward_normal, inward), -1);
  near(project(cutCenter, incline.origin_mm, incline.normal), 0);
  const beforeInvalid = await call('creo_inspect', { model });
  await expectError('creo_circle_sketch', { model, diameter_mm: 5, surface_id: 2_147_483_647 }, /stage/i);
  assert.deepEqual((await call('creo_inspect', { model })).features, beforeInvalid.features);

  const bossProfile = await call('creo_rectangle_sketch', { model, surface_id: side.id, width_mm: 12, height_mm: 8,
    ...centerOnPlane(side, bossCenter) });
  const beforeWrongDirection = await call('creo_inspect', { model });
  await expectError('creo_extrude', { model, sketch_id: bossProfile.feature_id, depth_mm: 7, direction: '+z' }, /stage/i);
  assert.deepEqual((await call('creo_inspect', { model })).features, beforeWrongDirection.features);
  const boss = await call('creo_extrude', { model, sketch_id: bossProfile.feature_id, depth_mm: 7,
    direction: directionToward(bossProfile, [1, 0, 0]) });
  const withBoss = await call('creo_geometry', { model });
  assert.equal(withBoss.surfaces.find(face => face.id === incline.id)?.feature_id, chamfer.feature_id);
  const cutProfile = await call('creo_circle_sketch', { model, surface_id: incline.id, diameter_mm: 5,
    ...centerOnPlane(incline, cutCenter) });
  const cut = await call('creo_extrude_cut', { model, sketch_id: cutProfile.feature_id, depth_mm: 3,
    direction: directionToward(cutProfile, inward) });

  async function verify(width, depth) {
    const inspection = await call('creo_inspect', { model });
    const rectangle = feature(inspection, bossProfile.feature_id, 'sketch');
    const addition = feature(inspection, boss.feature_id, 'extrusion');
    const circle = feature(inspection, cutProfile.feature_id, 'sketch');
    const removal = feature(inspection, cut.feature_id, 'cut');
    assertParents(rectangle, side.feature_id);
    assertParents(addition, rectangle.id);
    assertParents(circle, chamfer.feature_id);
    assertParents(removal, circle.id);
    near(dimension(rectangle, 'RECT_WIDTH_').value, width);
    near(dimension(removal, 'CUT_DEPTH_').value, depth);
    near(inspection.bounds_mm.max[0], 37);
    near(inspection.volume_mm3, 67200 + width * 8 * 7 - Math.PI * 2.5 ** 2 * depth);

    const geometry = await call('creo_geometry', { model, include_references: true });
    const rectangleCurves = geometry.curves.filter(curve => curve.feature_id === rectangle.id);
    assert.equal(rectangleCurves.length, 4);
    for (const [axis, size] of [[side.u_axis, width], [side.v_axis, 8]]) {
      const offsets = rectangleCurves.flatMap(curve => [curve.start_mm, curve.end_mm]).map(point => project(point, bossCenter, axis));
      near(Math.min(...offsets), -size / 2);
      near(Math.max(...offsets), size / 2);
    }
    const cap = geometry.surfaces.find(face => face.type === 'plane' && face.feature_id === addition.id && Math.abs(face.normal[0]) > 0.99);
    assert.ok(cap, JSON.stringify(addition));
    near(cap.origin_mm[0], 37);
    near(cap.area_mm2, width * 8);
    const walls = geometry.surfaces.filter(face => face.feature_id === removal.id && face.type === 'cylinder');
    assert.ok(walls.length > 0, JSON.stringify(removal));
    for (const wall of walls) {
      near(wall.radius_mm, 2.5);
      near(Math.abs(dot(wall.axis, inward)), 1);
      const delta = cutCenter.map((coordinate, index) => coordinate - wall.axis_origin_mm[index]);
      const axial = dot(delta, wall.axis);
      near(Math.hypot(...delta.map((coordinate, index) => coordinate - axial * wall.axis[index])), 0);
    }
    const floor = geometry.surfaces.find(face => face.feature_id === removal.id && face.type === 'plane');
    assert.ok(floor, JSON.stringify(removal));
    near(project(floor.origin_mm, cutCenter, inward), depth);
    near(Math.abs(dot(floor.normal, inward)), 1);
    return { rectangle, removal, wall: walls[0], volume: inspection.volume_mm3 };
  }

  const initial = await verify(12, 3);
  const beforeCylinder = await call('creo_inspect', { model });
  await expectError('creo_circle_sketch', { model, diameter_mm: 5, surface_id: initial.wall.id }, /stage/i);
  assert.deepEqual((await call('creo_inspect', { model })).features, beforeCylinder.features);
  await call('creo_save_part', { model });
  await call('creo_open_part', { name: model, reload: true });
  const reopened = await verify(12, 3);
  await editDimension(model, reopened.rectangle, dimension(reopened.rectangle, 'RECT_WIDTH_'), 16);
  await editDimension(model, reopened.removal, dimension(reopened.removal, 'CUT_DEPTH_'), 5);
  await verify(16, 5);
  const saved = await call('creo_save_part', { model });
  await call('creo_open_part', { name: model, reload: true });
  const final = await verify(16, 5);
  console.log(JSON.stringify({ model, path: saved.path, features: [baseProfile.feature_id, stock.feature_id,
    chamfer.feature_id, bossProfile.feature_id, boss.feature_id, cutProfile.feature_id, cut.feature_id],
    boss_width_mm: 16, cut_depth_mm: 5, volume_mm3: final.volume }));
  return model;
}

async function verifyPlanarHoles(model) {
  const before = await call('creo_inspect', { model });
  const { surfaces } = await call('creo_geometry', { model });
  const side = surfaces.find(face => face.type === 'plane' && dot(face.outward_normal, [1, 0, 0]) > 0.99 &&
    Math.abs(face.origin_mm[0] - 30) < 1e-6);
  const chamfer = before.features.find(item => item.type === 'chamfer');
  const incline = surfaces.find(face => face.type === 'plane' && face.feature_id === chamfer?.id);
  const cylinder = surfaces.find(face => face.type === 'cylinder');
  assert.ok(side && incline && cylinder, JSON.stringify(surfaces));
  const sideCenter = [30, 12, 10];
  const inclineCenter = [-12, 20, 20];
  const throughDiameter = 4.125;
  function placement(face, center, diameter_mm) {
    const { center_x_mm, center_y_mm } = centerOnPlane(face, center);
    return { model, surface_id: face.id, center_u_mm: center_x_mm, center_v_mm: center_y_mm, diameter_mm };
  }
  const blindArgs = placement(side, sideCenter, 6);
  await expectError('creo_hole', { ...blindArgs, surface_id: cylinder.id }, /stage/i);
  await expectError('creo_hole', { ...blindArgs, diameter_mm: 40 }, /stage/i);
  await expectError('creo_hole', { ...blindArgs, depth_mm: 65 }, /stage/i);
  const unchanged = await call('creo_inspect', { model });
  assert.deepEqual(unchanged.features, before.features);
  near(unchanged.volume_mm3, before.volume_mm3);
  const blind = await call('creo_hole', { ...blindArgs, depth_mm: 8 });
  assert.equal(blind.type, 'hole');
  const through = await call('creo_hole', placement(incline, inclineCenter, throughDiameter));
  assert.equal(through.type, 'hole');

  async function verify(sideDiameter, depth, expectedCenter) {
    const inspection = await call('creo_inspect', { model });
    const geometry = await call('creo_geometry', { model });
    const blindHole = feature(inspection, blind.feature_id, 'hole');
    const throughHole = feature(inspection, through.feature_id, 'hole');
    assertParents(blindHole, side.feature_id);
    assertParents(throughHole, chamfer.id);
    near(dimension(blindHole, 'HOLE_DIAMETER_').value, sideDiameter);
    near(dimension(blindHole, 'HOLE_DEPTH_').value, depth);
    near(dimension(throughHole, 'HOLE_DIAMETER_').value, throughDiameter);
    for (const [hole, face, center, diameter] of [[blindHole, side, expectedCenter, sideDiameter],
      [throughHole, incline, inclineCenter, throughDiameter]]) {
      const walls = geometry.surfaces.filter(surface => surface.type === 'cylinder' && surface.feature_id === hole.id);
      assert.ok(walls.length, JSON.stringify(hole));
      for (const wall of walls) {
        near(wall.radius_mm, diameter / 2);
        near(Math.abs(dot(wall.axis, face.outward_normal)), 1);
        const delta = center.map((coordinate, index) => coordinate - wall.axis_origin_mm[index]);
        const axial = dot(delta, wall.axis);
        near(Math.hypot(...delta.map((coordinate, index) => coordinate - axial * wall.axis[index])), 0);
      }
    }
    const floor = geometry.surfaces.find(face => face.type === 'plane' && face.feature_id === blindHole.id);
    assert.ok(floor, JSON.stringify(blindHole));
    near(project(floor.origin_mm, expectedCenter, side.outward_normal), -depth);
    near(Math.abs(dot(floor.normal, side.outward_normal)), 1);
    near(totalArea(geometry.surfaces.filter(face => face.feature_id === blindHole.id && face.type === 'cylinder')),
      Math.PI * sideDiameter * depth);
    assert.ok(!geometry.surfaces.some(face => face.type === 'plane' && face.feature_id === throughHole.id));
    const removedVolume = Math.PI * ((sideDiameter / 2) ** 2 * depth + (throughDiameter / 2) ** 2 * 20 * Math.SQRT2);
    near(before.volume_mm3 - inspection.volume_mm3, removedVolume);
    return blindHole;
  }

  await verify(6, 8, sideCenter);
  await call('creo_save_part', { model });
  await call('creo_open_part', { name: model, reload: true });
  const edited = await verify(6, 8, sideCenter);
  await editDimension(model, edited, dimension(edited, 'HOLE_DIAMETER_'), 8);
  await editDimension(model, edited, dimension(edited, 'HOLE_DEPTH_'), 10);
  const offsetU = dimension(edited, 'HOLE_OFFSET_U_');
  const offsetV = dimension(edited, 'HOLE_OFFSET_V_');
  await editDimension(model, edited, offsetU, offsetU.value + 3);
  await editDimension(model, edited, offsetV, offsetV.value + 2);
  const updatedCenter = [30, 15, 12];
  await verify(8, 10, updatedCenter);
  const saved = await call('creo_save_part', { model });
  await call('creo_open_part', { name: model, reload: true });
  await verify(8, 10, updatedCenter);
  console.log(JSON.stringify({ model, path: saved.path, blind_hole_id: blind.feature_id, through_hole_id: through.feature_id,
    blind_diameter_mm: 8, blind_depth_mm: 10, blind_center_mm: updatedCenter, slope_through_diameter_mm: throughDiameter }));
}

async function verifyFaceHolePattern() {
  const model = `agent_hole_ring_${Date.now().toString(36)}`;
  await call('creo_new_part', { name: model });
  const profile = await call('creo_circle_sketch', { model, diameter_mm: 68 });
  const stock = await call('creo_extrude', { model, sketch_id: profile.feature_id, depth_mm: 12 });
  const axis = await call('creo_datum_axis', { model, direction: 'z' });
  const { surfaces } = await call('creo_geometry', { model });
  const top = surfaces.find(face => face.type === 'plane' && face.feature_id === stock.feature_id && face.outward_normal[2] > 0.99);
  assert.ok(top, JSON.stringify(surfaces));
  const { center_x_mm, center_y_mm } = centerOnPlane(top, [-22, 0, 12]);
  const seed = await call('creo_hole', { model, surface_id: top.id, center_u_mm: center_x_mm,
    center_v_mm: center_y_mm, diameter_mm: 5 });
  const pattern = await call('creo_circular_pattern', { model, seed_feature_id: seed.feature_id, axis_id: axis.axis_id, count: 4 });

  async function verify(radius, diameter) {
    const inspection = await call('creo_inspect', { model });
    const original = feature(inspection, seed.feature_id, 'hole');
    assert.equal(original.pattern_role, 'seed');
    assert.equal(feature(inspection, pattern.feature_id, 'pattern').pattern_count, 4);
    const members = inspection.features.filter(item => item.pattern_id === pattern.feature_id && item.type === 'hole');
    assert.equal(members.length, 4);
    const ids = members.map(item => item.id);
    const geometry = await call('creo_geometry', { model });
    const walls = geometry.surfaces.filter(face => face.type === 'cylinder' && ids.includes(face.feature_id));
    assert.equal(new Set(walls.map(wall => wall.feature_id)).size, 4);
    for (const wall of walls) near(wall.radius_mm, diameter / 2);
    const seedWall = walls.find(wall => wall.feature_id === seed.feature_id);
    near(seedWall.axis_origin_mm[0], -radius);
    near(seedWall.axis_origin_mm[1], 0);
    for (const center of [[-radius, 0], [radius, 0], [0, -radius], [0, radius]]) {
      assert.ok(walls.some(wall => samePoint(wall.axis_origin_mm.slice(0, 2), center)), JSON.stringify(walls));
    }
    near(Math.PI * 34 ** 2 * 12 - inspection.volume_mm3, 4 * Math.PI * (diameter / 2) ** 2 * 12);
    return { original, ids };
  }

  await verify(22, 5);
  await call('creo_save_part', { model });
  await call('creo_open_part', { name: model, reload: true });
  const initial = await verify(22, 5);
  const offset = dimension(initial.original, Math.abs(top.u_axis[0]) > 0.99 ? 'HOLE_OFFSET_U_' : 'HOLE_OFFSET_V_');
  await editDimension(model, initial.original, offset, 24);
  await editDimension(model, initial.original, dimension(initial.original, 'HOLE_DIAMETER_'), 7);
  await verify(24, 7);
  const saved = await call('creo_save_part', { model });
  await call('creo_open_part', { name: model, reload: true });
  assert.deepEqual((await verify(24, 7)).ids, initial.ids);
  console.log(JSON.stringify({ model, path: saved.path, seed_feature_id: seed.feature_id, pattern_feature_id: pattern.feature_id,
    hole_ids: initial.ids, bore_diameter_mm: 7, bolt_circle_mm: 48 }));
}

function drivingLength(item, expected) {
  const matching = item.dimensions.filter(entry =>
    entry.driving && entry.length_mm && Math.abs(entry.value - expected) < 1e-6);
  assert.equal(matching.length, 1, JSON.stringify(item));
  return matching[0];
}

function verifyBend(geometry, flangeId, innerRadius, sheetThickness, angle) {
  const surfaces = geometry.surfaces.filter(surface => surface.feature_id === flangeId);
  const bendSurfaces = surfaces.filter(surface => surface.type === 'cylinder' && Math.abs(surface.axis[0]) > 0.99);
  for (const radius of [innerRadius, innerRadius + sheetThickness]) {
    assert.ok(bendSurfaces.some(surface => Math.abs(surface.radius_mm - radius) < 1e-6), JSON.stringify(bendSurfaces));
  }
  const flangeFace = surfaces.find(surface => surface.type === 'plane' && surface.sheet_role === 'driving');
  assert.ok(flangeFace, JSON.stringify(surfaces));
  near(Math.abs(flangeFace.normal[2]), Math.abs(Math.cos(angle * Math.PI / 180)));
}

async function verifyEditing() {
  const tag = Date.now().toString(36);
  const model = `agent_edit_${tag}`;
  await call('creo_new_part', { name: model });
  const sketch = await call('creo_rectangle_sketch', { model, width_mm: 80, height_mm: 40 });
  const sketch_id = sketch.feature_id;
  const refs = await call('creo_sketch_constraints', { model, sketch_id });
  assert.ok(refs.constraints.some(item => item.enabled && item.type === 'coincident'));
  assert.equal(refs.relations.length, 2);
  const ratio = { model, sketch_id, height_per_width: 0.9 };
  assert.equal((await call('creo_set_sketch_ratio', ratio)).preview, true);
  await call('creo_set_sketch_ratio', { ...ratio, preview: false });
  const stock = await call('creo_extrude', { model, sketch_id, depth_mm: 6 });
  const blocker = { model, feature_id: sketch_id, action: 'suppress' };
  assert.ok((await call('creo_feature_state', blocker)).blocking_ids.includes(stock.feature_id));
  await expectError('creo_feature_state', { ...blocker, preview: false }, /children/);
  const change = { feature_id: sketch_id, dimension_symbol: `RECT_WIDTH_${sketch_id}`, value_mm: 100, expected_value: 80 };
  const edits = { model, changes: [change, { feature_id: stock.feature_id,
    dimension_symbol: `EXTRUDE_DEPTH_${stock.feature_id}`, value_mm: 10 }] };
  assert.equal((await call('creo_redefine_features', edits)).preview, true);
  near((await call('creo_inspect', { model })).volume_mm3, 80 * 72 * 6);
  await call('creo_redefine_features', { ...edits, preview: false });
  await expectError('creo_redefine_features', { ...edits, preview: false }, /expected_dimension/);
  await call('creo_set_sketch_ratio', { ...ratio, preview: false, height_per_width: 0 });
  await expectError('creo_redefine_features', { model, preview: false, changes: [
    { ...change, value_mm: 86, expected_value: 100 },
    { feature_id: sketch_id, dimension_symbol: `RECT_X_OFFSET_${sketch_id}`, value_mm: 7 },
  ] }, /dimension/);
  near((await call('creo_inspect', { model })).volume_mm3, 90000);
  const copy = `agent_copy_${tag}`;
  await call('creo_copy_part', { model, new_name: copy });
  const flip = { model: copy, feature_id: stock.feature_id };
  assert.equal((await call('creo_flip_extrusion', flip)).preview, true);
  await call('creo_flip_extrusion', { ...flip, preview: false });
  near((await call('creo_inspect', { model: copy })).bounds_mm.min[2], -10);
  near((await call('creo_inspect', { model })).bounds_mm.max[2], 10);
  await call('creo_save_part', { model: copy });
  const seed = await call('creo_through_hole', { model, extrude_id: stock.feature_id, x_mm: -5, y_mm: 9, diameter_mm: 4 });
  const toggle = { model, feature_id: seed.feature_id, preview: false };
  await call('creo_feature_state', { ...toggle, action: 'suppress' });
  near((await call('creo_inspect', { model })).volume_mm3, 90000);
  await call('creo_feature_state', { ...toggle, action: 'resume' });
  near((await call('creo_inspect', { model })).volume_mm3, 90000 - 40 * Math.PI);
  const { datum_planes: planes } = await call('creo_geometry', { model, include_references: true });
  const pattern = { model, seed_feature_id: seed.feature_id, datum_plane_id: planes.find(item => item.normal[0] > 0.99).id,
    spacing_mm: 10, count: 3, second_datum_plane_id: planes.find(item => item.normal[1] > 0.99).id,
    second_spacing_mm: -13, second_count: 2 };
  await expectError('creo_linear_pattern', { ...pattern, spacing_mm: 100 }, /stage/);
  const grid = await call('creo_linear_pattern', pattern);
  assert.equal(grid.pattern_count, 6);
  assert.equal(grid.view.applied, 'feature');
  await call('creo_save_part', { model });
  await call('creo_open_part', { name: model, reload: true });
  const plate = await call('creo_inspect', { model });
  near(plate.volume_mm3, 90000 - 240 * Math.PI);
  assert.equal(feature(plate, grid.feature_id, 'pattern').pattern_count, 6);
  assert.equal(plate.features.filter(item => item.pattern_role === 'member').length, 5);

  const ring = `agent_ring_${tag}`;
  await call('creo_new_part', { name: ring });
  const annulus = await call('creo_ring_sketch', { model: ring, center_x_mm: 2, center_y_mm: -3,
    outer_diameter_mm: 30, inner_diameter_mm: 14 });
  await call('creo_extrude', { model: ring, sketch_id: annulus.feature_id, depth_mm: 6 });
  const inside = dimension(feature(await call('creo_inspect', { model: ring }), annulus.feature_id, 'sketch'), 'INNER_DIAMETER_');
  await expectError('creo_redefine_features', { model: ring, preview: false, changes: [
    { feature_id: annulus.feature_id, dimension_id: inside.id, value_mm: 31 }] }, /ring_inner_diameter/);
  await call('creo_redefine_features', { model: ring, preview: false, changes: [
    { feature_id: annulus.feature_id, dimension_id: inside.id, value_mm: 10, expected_value: 14 }] });
  near((await call('creo_inspect', { model: ring })).volume_mm3, 1200 * Math.PI);
  await call('creo_save_part', { model: ring });
  const surface = `agent_mirror_${tag}`;
  await call('creo_new_part', { name: surface });
  const profile = await call('creo_rectangle_sketch', { model: surface, center_x_mm: 19, center_y_mm: 1, width_mm: 10, height_mm: 20 });
  const fill = await call('creo_fill_surface', { model: surface, sketch_id: profile.feature_id });
  const geometry = await call('creo_geometry', { model: surface, include_references: true, include_quilts: true });
  const quilt = { model: surface, quilt_id: geometry.quilts.find(item => item.surfaces[0].feature_id === fill.feature_id).id };
  const mirror = await call('creo_mirror_quilt', { ...quilt, datum_plane_id: geometry.datum_planes.find(item => item.normal[0] > 0.99).id });
  assert.equal(mirror.type, 'mirror');
  const result = await call('creo_thicken', { ...quilt, thickness_mm: 2 });
  near(result.volume_added_mm3, 400);
  const line = await call('creo_line_sketch', { model: surface, start_x_mm: -10, start_y_mm: 4, end_x_mm: 10, end_y_mm: 4 });
  const open = await call('creo_extrude_surface', { model: surface, sketch_id: line.feature_id, depth_mm: 8, direction: '-normal' });
  await call('creo_save_part', { model: surface });
  await call('creo_open_part', { name: surface, reload: true });
  const faces = await call('creo_geometry', { model: surface, include_quilts: true });
  near(totalArea(quiltFaces(faces, open.feature_id)), 160);
  near(totalArea(quiltFaces(faces, mirror.feature_id)), 200);
  near((await call('creo_inspect', { model: surface })).volume_mm3, 400);
  console.log(JSON.stringify({ model, ring, surface, grid, copy, volume_mm3: plate.volume_mm3 }));
}

async function verifySheetMetal() {
  const model = `agent_sheet_${Date.now().toString(36)}`;
  await call('creo_new_part', { name: model, part_type: 'sheet_metal' });
  const sketch = await call('creo_rectangle_sketch', { model, width_mm: 80, height_mm: 50 });
  const wall = await call('creo_sheet_metal_base_wall', { model, sketch_id: sketch.feature_id, thickness_mm: 2 });
  let inspection = await call('creo_inspect', { model });
  assert.equal(inspection.part_type, 'sheet_metal');
  near(inspection.thickness_mm, 2);
  near(inspection.volume_mm3, 8000);
  const wallInfo = feature(inspection, wall.feature_id, 'sheet_metal_wall');
  assert.ok(wallInfo.parent_ids.includes(sketch.feature_id));
  const thickness = drivingLength(wallInfo, 2);
  await call('creo_set_dimension', { model, feature_id: wall.feature_id, dimension_id: thickness.id, value_mm: 2.5 });
  inspection = await call('creo_inspect', { model });
  near(inspection.thickness_mm, 2.5);
  near(inspection.volume_mm3, 10000);
  near(inspection.bounds_mm.max[2] - inspection.bounds_mm.min[2], 2.5);
  await call('creo_set_dimension', { model, feature_id: wall.feature_id, dimension_id: thickness.id, value_mm: 2 });
  const sketchWidth = dimension(feature(inspection, sketch.feature_id, 'sketch'), 'RECT_WIDTH_');
  await call('creo_set_dimension', { model, feature_id: sketch.feature_id, dimension_id: sketchWidth.id, value_mm: 90 });
  near((await call('creo_inspect', { model })).volume_mm3, 9000);
  await call('creo_set_dimension', { model, feature_id: sketch.feature_id, dimension_id: sketchWidth.id, value_mm: 80 });

  const baseGeometry = await call('creo_geometry', { model, include_edges: true });
  const baseFace = baseGeometry.surfaces.find(surface => surface.type === 'plane' && surface.sheet_role === 'driving');
  assert.ok(baseFace, JSON.stringify(baseGeometry));
  const edge = straightEdge(baseFace, point => Math.abs(point[1] - 25) < 1e-6);
  const thicknessEdge = baseGeometry.surfaces.flatMap(surface => surface.contours.flatMap(contour => contour.edges)).find(edge =>
    edge.type === 'line' && edge.start_mm && edge.end_mm && Math.abs(edge.end_mm[2] - edge.start_mm[2]) > 1);
  assert.ok(thicknessEdge, JSON.stringify(baseGeometry));
  await expectError('creo_sheet_metal_flange', { model, edge_id: thicknessEdge.id, height_mm: 18, angle_deg: 75, radius_mm: 3 }, /stage/i);
  const flange = await call('creo_sheet_metal_flange', { model, edge_id: edge.id, height_mm: 18, angle_deg: 75, radius_mm: 3 });
  inspection = await call('creo_inspect', { model });
  const flangeInfo = feature(inspection, flange.feature_id, 'sheet_metal_wall');
  assert.ok(flangeInfo.parent_ids.includes(wall.feature_id));
  const height = dimension(flangeInfo, 'SHEET_FLANGE_HEIGHT_');
  const radius = dimension(flangeInfo, 'SHEET_BEND_RADIUS_');
  const angle = flangeInfo.dimensions.find(entry => entry.symbol.startsWith('SHEET_BEND_ANGLE_'));
  near(height.value, 18);
  near(radius.value, 3);
  assert.ok(angle?.driving && angle.unit === 'deg', JSON.stringify(flangeInfo));
  near(angle.value, 75);
  const flangedGeometry = await call('creo_geometry', { model, include_edges: true });
  verifyBend(flangedGeometry, flange.feature_id, 3, 2, 75);
  const flangeFace = flangedGeometry.surfaces.find(surface => surface.feature_id === flange.feature_id &&
    surface.type === 'plane' && surface.sheet_role === 'driving');
  const flangeXs = flangeFace.contours.flatMap(contour => contour.edges.flatMap(edge => [edge.start_mm[0], edge.end_mm[0]]));
  near(Math.min(...flangeXs), Math.min(edge.start_mm[0], edge.end_mm[0]));
  near(Math.max(...flangeXs), Math.max(edge.start_mm[0], edge.end_mm[0]));
  await expectError('creo_set_dimension', { model, feature_id: flange.feature_id, dimension_id: angle.id, value_mm: 90 }, /unit/i);
  await call('creo_set_dimension', { model, feature_id: flange.feature_id, dimension_symbol: angle.symbol, value_deg: 90 });
  await call('creo_set_dimension', { model, feature_id: flange.feature_id, dimension_symbol: radius.symbol, value_mm: 4.5 });
  verifyBend(await call('creo_geometry', { model }), flange.feature_id, 4.5, 2, 90);
  await call('creo_set_dimension', { model, feature_id: flange.feature_id, dimension_id: radius.id, value_mm: 3 });
  inspection = await call('creo_inspect', { model });
  const formedBounds = inspection.bounds_mm;
  await call('creo_set_dimension', { model, feature_id: flangeInfo.id, dimension_id: height.id, value_mm: 22 });
  inspection = await call('creo_inspect', { model });
  near((inspection.bounds_mm.max[2] - inspection.bounds_mm.min[2]) - (formedBounds.max[2] - formedBounds.min[2]), 4);
  const formed = await call('creo_save_part', { model });

  const fixedFace = (await call('creo_geometry', { model })).surfaces.find(surface => surface.id === baseFace.id);
  assert.ok(fixedFace, JSON.stringify(baseFace));
  const flat = await call('creo_sheet_metal_flat_pattern', { model, fixed_surface_id: fixedFace.id });
  const sheet = await call('creo_sheet_metal_info', { model });
  near(sheet.thickness_mm, 2);
  near(sheet.current_size_mm[2], 2);
  const bend = sheet.sheet_features.find(item => item.feature_id === flange.feature_id);
  assert.ok(bend.developed_lengths[0].value_mm > 0);
  const toggle = { model, feature_id: flat.feature_id, preview: false };
  await call('creo_feature_state', { ...toggle, action: 'suppress' });
  assert.ok((await call('creo_sheet_metal_info', { model })).current_size_mm[2] > 15);
  await call('creo_feature_state', { ...toggle, action: 'resume' });
  inspection = await call('creo_inspect', { model });
  feature(inspection, flat.feature_id, 'sheet_metal_flat_pattern');
  near(inspection.bounds_mm.max[2] - inspection.bounds_mm.min[2], 2);
  assert.ok(inspection.bounds_mm.max[1] - inspection.bounds_mm.min[1] > 60, JSON.stringify(inspection.bounds_mm));
  const flatGeometry = await call('creo_geometry', { model });
  assert.ok(flatGeometry.surfaces.every(surface => surface.type === 'plane'), JSON.stringify(flatGeometry));
  await call('creo_save_part', { model });
  await call('creo_open_part', { name: model, reload: true });
  inspection = await call('creo_inspect', { model });
  assert.equal(inspection.part_type, 'sheet_metal');
  near(inspection.thickness_mm, 2);
  feature(inspection, wall.feature_id, 'sheet_metal_wall');
  const reloadedFlange = feature(inspection, flange.feature_id, 'sheet_metal_wall');
  near(reloadedFlange.dimensions.find(entry => entry.id === angle.id)?.value, 90);
  near(dimension(reloadedFlange, 'SHEET_BEND_RADIUS_').value, 3);
  feature(inspection, flat.feature_id, 'sheet_metal_flat_pattern');
  near(inspection.bounds_mm.max[2] - inspection.bounds_mm.min[2], 2);
  const flatWidth = inspection.bounds_mm.max[1] - inspection.bounds_mm.min[1];
  await call('creo_set_dimension', { model, feature_id: flange.feature_id, dimension_id: height.id, value_mm: 24 });
  inspection = await call('creo_inspect', { model });
  near(inspection.bounds_mm.max[1] - inspection.bounds_mm.min[1], flatWidth + 2);
  const edited = await call('creo_save_part', { model });
  console.log(JSON.stringify({ model, path: edited.path, formed_path: formed.path, features: [sketch, wall, flange, flat],
    thickness_mm: inspection.thickness_mm, bounds: inspection.bounds_mm }));
}

function assemblyFeature(inspection, model) {
  const item = inspection.features.find(entry => entry.model?.toLowerCase() === model.toLowerCase());
  assert.ok(item, `${model}: ${JSON.stringify(inspection.features)}`);
  assert.equal(item.type, 'component', JSON.stringify(item));
  assert.equal(item.placed, true, JSON.stringify(item));
  assert.ok(Array.isArray(item.position) && item.position.length === 4,
    `Missing component position: ${JSON.stringify(item)}`);
  assert.ok(item.position.every(row => Array.isArray(row) && row.length === 4),
    `Invalid component position: ${JSON.stringify(item)}`);
  return item;
}

function assertAssemblyTranslation(component, expected) {
  const position = component.position;
  const translation = [position[3][0], position[3][1], position[3][2]];
  translation.forEach((value, index) => near(value, expected[index]));
}

function assertAssemblyRotationZ(component, angle_deg) {
  const angle = angle_deg * Math.PI / 180;
  const position = component.position;
  near(position[0][0], Math.cos(angle));
  near(position[0][1], Math.sin(angle));
  near(position[1][0], -Math.sin(angle));
  near(position[1][1], Math.cos(angle));
}

function assertVector(actual, expected) {
  assert.ok(Array.isArray(actual) && actual.length === expected.length, JSON.stringify(actual));
  expected.forEach((value, index) => near(actual[index], value));
}

function assertFocus({ view }, follow, modes, zoomLimit = 10) {
  assert.equal(view.code, 0, JSON.stringify(view));
  assert.equal(view.follow, follow, JSON.stringify(view));
  assert.ok(modes.includes(view.applied), JSON.stringify(view));
  assert.ok(Number.isInteger(view.window_id) && view.window_id >= 0, JSON.stringify(view));
  assert.ok(Number.isInteger(view.fallback_code) && Number.isInteger(view.activation_code), JSON.stringify(view));
  assert.ok(Number.isFinite(view.zoom) && view.zoom >= 0 && view.zoom <= zoomLimit + 1e-6, JSON.stringify(view));
}

async function placeAndFocusComponents(assembly, baseModel, movingModel) {
  const focus = options => call('creo_view_focus', { model: assembly, model_type: 'assembly', ...options });
  const initial = await focus({ mode: 'refresh' });
  assert.ok(['auto', 'fit', 'off'].includes(initial.view.follow), JSON.stringify(initial));
  try {
    assertFocus(await focus({ mode: 'refresh', follow: 'fit' }), 'fit', ['refresh']);
    const fixed = await call('creo_assembly_add_component', { assembly, component: baseModel, fixed: true });
    assertFocus(fixed, 'fit', ['fit']);
    assertFocus(await focus({ follow: 'auto' }), 'auto', ['fit']);
    const moved = await call('creo_assembly_add_component', {
      assembly, component: movingModel,
      translation_x_mm: 30, translation_y_mm: 40, translation_z_mm: 50,
      rotation_z_deg: 90,
    });
    assertFocus(moved, 'auto', ['fit', 'feature'], 4);
    assertFocus(await focus({ mode: 'feature', feature_id: moved.feature_id }), 'auto', ['fit', 'feature']);
    return { fixed, moved };
  } finally {
    await focus({ follow: initial.view.follow });
  }
}

function assertMass(result, volume, centroid) {
  near(result.volume_mm3, volume);
  near(result.mass_scale_to_kg, 1000);
  assertVector(result.centroid_mm, centroid);
  if (['unassigned', 'invalid'].includes(result.density_status)) {
    for (const field of ['mass_kg', 'density_kg_per_mm3', 'cg_inertia_kg_mm2', 'origin_inertia_kg_mm2',
      'principal_moments_kg_mm2', 'principal_axes']) assert.equal(result[field], null, field);
    return;
  }
  assert.ok(['assigned', 'possible_default', 'unverified', 'assembly_unverified'].includes(result.density_status));
  assert.ok(result.mass_kg > 0 && result.density_kg_per_mm3 > 0, JSON.stringify(result));
  near(result.mass_kg / result.density_kg_per_mm3, volume);
  assert.equal(result.principal_axes.length, 3);
  for (const [index, axis] of result.principal_axes.entries()) {
    near(dot(axis, axis), 1);
    const inertia = result.cg_inertia_kg_mm2.map(row => dot(row, axis) / result.mass_kg);
    assertVector(inertia, axis.map(value => value * result.principal_moments_kg_mm2[index] / result.mass_kg));
  }
}

async function verifyComponentProperties(assembly, movingModel, componentId) {
  const instance = { assembly, component_path: [componentId] };
  const transform = await call('creo_component_transform', instance);
  const coordinates = await call('creo_component_coordinates', instance);
  const bounds = await call('creo_component_bounds', instance);
  const component = await call('creo_component_mass_properties', instance);
  for (const result of [transform, coordinates, bounds, component]) {
    assert.deepEqual(result.component_path, instance.component_path);
    assert.equal(result.component_model.toLowerCase(), movingModel);
    assertAssemblyTranslation(result, [30, 40, 50]);
    assertAssemblyRotationZ(result, 90);
    assertVector(result.origin_mm, [30, 40, 50]);
    assertVector(result.x_axis, [0, 1, 0]);
    assertVector(result.y_axis, [-1, 0, 0]);
    assertVector(result.z_axis, [0, 0, 1]);
  }
  assertVector(bounds.local_bounds_mm.min, [-5, -4, 0]);
  assertVector(bounds.local_bounds_mm.max, [5, 4, 3]);
  assertVector(bounds.bounds_mm.min, [26, 35, 50]);
  assertVector(bounds.bounds_mm.max, [34, 45, 53]);
  assertVector(bounds.size_mm, [8, 10, 3]);
  const root = await call('creo_component_bounds', { assembly });
  assert.deepEqual(root.component_path, []);
  assert.equal(root.component_model.toLowerCase(), assembly);
  assertVector(root.origin_mm, [0, 0, 0]);
  for (const [axis, minimum] of [-10, -10, 0].entries()) {
    assert.ok(root.bounds_mm.min[axis] <= minimum + 1e-6, JSON.stringify(root));
    assert.ok(root.bounds_mm.max[axis] >= bounds.bounds_mm.max[axis] - 1e-6, JSON.stringify(root));
  }
  const part = await call('creo_part_mass_properties', { model: movingModel });
  assertMass(part, 240, [0, 0, 1.5]);
  assertMass(component, 240, [30, 40, 51.5]);
  assertVector(component.local_centroid_mm, part.centroid_mm);
  assert.equal(component.density_status, part.density_status);
  if (part.mass_kg !== null) {
    near(component.mass_kg / part.mass_kg, 1);
    const diagonal = component.cg_inertia_kg_mm2.map((row, index) => row[index] / component.mass_kg);
    assertVector(diagonal, [109 / 12, 73 / 12, 164 / 12]);
    near(component.origin_inertia_kg_mm2[0][1] / component.mass_kg, -1200);
  }
  const total = await call('creo_assembly_mass_properties', { assembly });
  assert.equal(total.density_status, 'assembly_unverified', JSON.stringify(total));
  assertMass(total, 2240, [30 * 240 / 2240, 40 * 240 / 2240, (2000 * 2.5 + 240 * 51.5) / 2240]);
}

async function verifyAssembly() {
  const baseModel = `agent-asm-base-${Date.now().toString(36)}`;
  const movingModel = `agent_asm_moving_${Date.now().toString(36)}`;
  const assembly = `agent-asm-${Date.now().toString(36)}`;

  await call('creo_new_part', { name: baseModel });
  const baseSketch = await call('creo_rectangle_sketch', { model: baseModel, width_mm: 20, height_mm: 20 });
  const baseExtrude = await call('creo_extrude', { model: baseModel, sketch_id: baseSketch.feature_id, depth_mm: 5 });
  await call('creo_save_part', { model: baseModel });

  await call('creo_new_part', { name: movingModel });
  const movingSketch = await call('creo_rectangle_sketch', { model: movingModel, width_mm: 10, height_mm: 8 });
  const movingExtrude = await call('creo_extrude', { model: movingModel, sketch_id: movingSketch.feature_id, depth_mm: 3 });
  await call('creo_save_part', { model: movingModel });
  const switchBack = await call('creo_view_focus', { model: baseModel, mode: 'fit', follow: 'auto' });
  assertFocus(switchBack, 'auto', ['fit']);
  assert.equal(switchBack.view.activation_code, 0);
  assert.equal((await call('creo_status')).active_model?.toLowerCase(), baseModel);

  await call('creo_new_assembly', { name: assembly });
  const { fixed, moved } = await placeAndFocusComponents(assembly, baseModel, movingModel);
  assert.equal(fixed.type, 'component', JSON.stringify(fixed));
  assert.equal(moved.type, 'component', JSON.stringify(moved));
  assert.ok(Number.isInteger(fixed.feature_id) && fixed.feature_id > 0, JSON.stringify(fixed));
  assert.ok(Number.isInteger(moved.feature_id) && moved.feature_id > 0, JSON.stringify(moved));
  assert.notEqual(fixed.feature_id, moved.feature_id);

  let inspection = await call('creo_assembly_inspect', { assembly });
  assert.equal(inspection.model, assembly, JSON.stringify(inspection));
  assert.equal(inspection.model_type, 'assembly', JSON.stringify(inspection));
  assert.equal(inspection.features.length, 2, JSON.stringify(inspection));
  const fixedInfo = assemblyFeature(inspection, baseModel);
  const movedInfo = assemblyFeature(inspection, movingModel);
  assertAssemblyTranslation(fixedInfo, [0, 0, 0]);
  const endpoints = { assembly, first_path: [fixed.feature_id], second_path: [moved.feature_id] };
  const rotated = await call('creo_minimum_distance', endpoints);
  const gap = assertMeasuredPair(rotated, endpoints, 'pass', Math.hypot(16, 25, 45));
  assertVector(gap.points_mm[0], [10, 10, 5]);
  assertVector(gap.points_mm[1], [26, 35, 50]);
  assertAssemblyTranslation(movedInfo, [30, 40, 50]);
  assert.equal(fixedInfo.fixed, true, JSON.stringify(fixedInfo));
  assertAssemblyRotationZ(movedInfo, 90);
  await verifyComponentProperties(assembly, movingModel, moved.feature_id);

  const saved = await call('creo_save_assembly', { assembly });
  assert.match(saved.path, new RegExp(`${assembly}\\.asm(?:\\.\\d+)?$`, 'i'));
  await call('creo_open_assembly', { assembly, reload: true });
  inspection = await call('creo_assembly_inspect', { assembly });
  assert.equal(inspection.features.length, 2, JSON.stringify(inspection));
  const reopenedFixed = assemblyFeature(inspection, baseModel);
  assert.equal(reopenedFixed.fixed, true, JSON.stringify(reopenedFixed));
  const reopenedMoved = assemblyFeature(inspection, movingModel);
  assertAssemblyTranslation(reopenedMoved, [30, 40, 50]);
  assertAssemblyRotationZ(reopenedMoved, 90);

  const baseInspection = await call('creo_inspect', { model: baseModel });
  feature(baseInspection, baseSketch.feature_id, 'sketch');
  feature(baseInspection, baseExtrude.feature_id, 'extrusion');
  const movingInspection = await call('creo_inspect', { model: movingModel });
  feature(movingInspection, movingSketch.feature_id, 'sketch');
  feature(movingInspection, movingExtrude.feature_id, 'extrusion');
  console.log(JSON.stringify({ assembly, path: saved.path, components: [fixed, moved] }));
}

function assemblyPlane(geometry, axis, coordinate) {
  const plane = geometry.surfaces.find(surface => surface.type === 'plane' &&
    Math.abs(surface.normal[axis]) > 0.99 && Math.abs(surface.origin_mm[axis] - coordinate) < 1e-6);
  assert.ok(plane, JSON.stringify(geometry));
  return plane;
}

function assemblyDatum(geometry, axis) {
  const plane = geometry.datum_planes.find(datum => Math.abs(datum.normal[axis]) > 0.99);
  assert.ok(plane, JSON.stringify(geometry));
  return { kind: 'datum_plane', id: plane.id, side: 'yellow' };
}

function assertNativeConstraints(actual, expected) {
  assert.equal(actual.length, expected.length, JSON.stringify(actual));
  for (const [index, request] of expected.entries()) {
    const stored = actual[index];
    assert.equal(stored.type, request.type, JSON.stringify(stored));
    for (const key of ['assembly_reference', 'component_reference']) {
      assert.equal(stored[key]?.kind, request[key].kind, JSON.stringify(stored));
      assert.equal(stored[key]?.id, request[key].id, JSON.stringify(stored));
      assert.deepEqual(stored[key].path ?? [], request[key].path ?? []);
      if (request[key].side && request[key].side !== 'none') assert.equal(stored[key].side, request[key].side);
    }
    assert.ok(Array.isArray(stored.assembly_reference.path), JSON.stringify(stored));
    if (Object.hasOwn(request, 'offset_mm')) near(stored.offset_mm, request.offset_mm);
    else assert.equal(stored.offset_mm, null, JSON.stringify(stored));
  }
}

function verifyExplosion(view, name, moves) {
  assert.ok(view, name);
  assert.equal(view.moves.length, moves.length, JSON.stringify(view));
  for (const [index, expected] of moves.entries()) {
    const stored = view.moves[index];
    assert.equal(stored.type, 'translate', JSON.stringify(stored));
    assert.deepEqual(stored.paths, [expected.path]);
    const translation = [expected.x_mm ?? 0, expected.y_mm ?? 0, expected.z_mm ?? 0];
    assert.equal(stored.direction.length, 3, JSON.stringify(stored));
    translation.forEach((value, axis) => near(stored.direction[axis] * stored.value, value));
  }
}

async function verifyOccurrencePages(assembly, bom, baseModel, basePath, secondSubId) {
  const first = await call('creo_assembly_tree', { assembly, limit: 2 });
  assert.equal(first.next_offset, 2);
  assert.equal(first.occurrences.length, 2);
  const last = await call('creo_assembly_tree', { assembly, offset: first.next_offset, limit: 4 });
  assert.equal(last.next_offset, null);
  assert.equal(last.occurrences.length, 4);
  for (const page of [first, last]) {
    assert.equal(page.complete, true);
    assert.equal(page.total, bom.occurrences.length);
    for (const occurrence of page.occurrences) {
      assert.equal(occurrence.status, 'active');
      assert.equal(occurrence.available, true);
      assert.equal(occurrence.position.length, 4);
      assert.equal(occurrence.bounds_mm, undefined);
      assert.equal(occurrence.mass_kg, undefined);
    }
  }
  const all = [...first.occurrences, ...last.occurrences];
  assert.deepEqual(all.map(item => item.path), bom.occurrences.map(item => item.path));
  const search = options => call('creo_component_search', { assembly, ...options });
  const filter = { query: 'BASE_', model_type: 'part', status: 'active', include_bounds: true, include_mass: true, limit: 1 };
  const matches = await search(filter);
  assert.equal(matches.total, 2);
  assert.equal(matches.next_offset, 1);
  const more = await search({ ...filter, offset: matches.next_offset });
  assert.equal(more.total, 2);
  assert.equal(more.next_offset, null);
  const secondPath = [secondSubId, basePath[1]];
  const bases = [...matches.occurrences, ...more.occurrences];
  assert.deepEqual(bases.map(item => item.path), [basePath, secondPath]);
  for (const [index, item] of bases.entries()) {
    const x = index * 50;
    assert.equal(item.model.toLowerCase(), baseModel);
    assert.equal(item.model_type, 'part');
    assertAssemblyTranslation(item, [x, 0, 0]);
    assertVector(item.bounds_mm.min, [x - 10, -10, 0]);
    assertVector(item.bounds_mm.max, [x + 10, 10, 5]);
    assertVector(item.size_mm, [20, 20, 5]);
    near(item.volume_mm3, 2000 - 5 * Math.PI * 1.5 ** 2);
    assertVector(item.centroid_mm, item.local_centroid_mm.map((value, axis) => value + (axis === 0 ? x : 0)));
  }
  assertVector(bases[1].local_centroid_mm, bases[0].local_centroid_mm);
  const nested = await call('creo_component_transform', { assembly, component_path: secondPath });
  assert.deepEqual(nested.component_path, secondPath);
  assertVector(nested.origin_mm, [50, 0, 0]);
  assert.deepEqual(nested.position, bases[1].position);
  const descendants = await search({ under_path: [secondSubId], model_type: 'part' });
  assert.equal(descendants.total, 1);
  assert.deepEqual(descendants.occurrences[0].path, secondPath);
  assert.equal((await search({ model_type: 'assembly' })).total, 2);
  const suppressed = await search({ status: 'suppressed' });
  assert.equal(suppressed.total, 0);
  assert.equal(suppressed.next_offset, null);
  assert.deepEqual(suppressed.occurrences, []);

  const direct = await call('creo_model_parameters', { model: baseModel, limit: 1 });
  const viaPath = await call('creo_model_parameters', { model: assembly, model_type: 'assembly',
    component_path: secondPath, limit: 1 });
  assert.equal(viaPath.total, direct.total);
  assert.equal(viaPath.parameters.length, Math.min(1, direct.total));
  assert.equal(viaPath.next_offset, direct.total > 1 ? 1 : null);
  assert.deepEqual(viaPath.parameters, direct.parameters);
  for (const parameter of viaPath.parameters) {
    assert.equal(typeof parameter.name, 'string');
    assert.equal(typeof parameter.type, 'string');
    assert.ok(Object.hasOwn(parameter, 'value') && Object.hasOwn(parameter, 'unit'));
    const byParameter = { query: baseModel, parameter_name: parameter.name.toLowerCase(), limit: 1 };
    assert.equal((await search(byParameter)).total, 2);
    if (parameter.type === 'string') {
      const page = await search({ ...byParameter, parameter_value: parameter.value, offset: 1 });
      assert.equal(page.total, 2);
      assert.deepEqual(page.occurrences[0].path, secondPath);
      assert.equal((await search({ ...byParameter, parameter_value: 'no_match_v190' })).total, 0);
    }
  }
  assert.equal((await search({ parameter_name: 'MISSING_V190_PARAMETER' })).total, 0);
}

function assertClearanceTotals(result, total, excluded = 0) {
  assert.equal(result.complete, true, JSON.stringify(result));
  assert.equal(result.pair_count, total, JSON.stringify(result));
  assert.equal(result.excluded_count, excluded);
  assert.equal(result.screened_count + result.measured_count, total);
  assert.equal(result.pairs.length, result.measured_count);
  assert.equal(result.counts.failed, 0);
  for (const status of ['interference', 'contact_candidate', 'insufficient', 'pass']) {
    const measured = result.pairs.filter(pair => pair.status === status).length;
    assert.equal(result.counts[status], measured + (status === 'pass' ? result.screened_count : 0), status);
  }
  const distances = result.pairs.map(pair => pair.distance_mm);
  assert.deepEqual(distances, [...distances].sort((first, second) => first - second));
}

function assertMeasuredPair(result, paths, status, distance) {
  const [pair] = result.pairs;
  assert.equal(pair?.status, status, JSON.stringify(result));
  assert.deepEqual(new Set([pair.first.path.join('/'), pair.second.path.join('/')]),
    new Set([paths.first_path.join('/'), paths.second_path.join('/')]));
  near(pair.distance_mm, distance);
  if (distance > 0) {
    assert.equal(pair.points_mm?.length, 2, JSON.stringify(pair));
    const [first, second] = pair.points_mm;
    for (const point of [first, second]) assert.ok(point.length === 3 && point.every(Number.isFinite));
    near(Math.hypot(...first.map((value, axis) => value - second[axis])), distance);
  }
  return pair;
}

async function verifyInitialClearances(placement, secondSubId) {
  const { assembly, first_path: basePath, second_path: movingPath } = placement;
  const repeated = { assembly, first_path: basePath, second_path: [secondSubId, basePath[1]] };
  const nested = await call('creo_minimum_distance', repeated);
  await expectError('creo_minimum_distance', { ...repeated, first_path: [basePath[0]] }, /require_active_clearance_scope/);
  await expectError('creo_keepout_check', { assembly, keepout_path: [basePath[0]], threshold_mm: 3 }, /require_active_clearance_scope/);
  await expectError('creo_assembly_clearance', { assembly, threshold_mm: 3, first_path: [basePath[0]], second_path: movingPath,
    exclude_pairs: [{ first_path: basePath, second_path: repeated.second_path }] }, /require_unique_excluded_leaf_pairs_in_scope/);
  assertClearanceTotals(nested, 1);
  assert.equal(nested.threshold_mm, 0);
  assert.equal(nested.view, undefined);
  const bases = assertMeasuredPair(nested, repeated, 'pass', 30);
  assert.equal(bases.first.model, bases.second.model);
  assert.deepEqual(bases.first.path, repeated.first_path);
  near(bases.points_mm[0][0], 10);
  near(bases.points_mm[1][0], 40);

  const threshold = await call('creo_assembly_clearance', { assembly, threshold_mm: 3,
    first_path: [basePath[0]], second_path: movingPath });
  assertClearanceTotals(threshold, 1);
  assertMeasuredPair(threshold, placement, 'pass', 3);
  const keepout = await call('creo_keepout_check', { assembly, keepout_path: movingPath,
    under_path: [basePath[0]], threshold_mm: 4 });
  assertClearanceTotals(keepout, 1);
  assertMeasuredPair(keepout, placement, 'insufficient', 3);

  const focused = await call('creo_focus_pair', { ...placement, threshold_mm: 4,
    mode: 'nearest', screenshot: true, report: true });
  assertClearanceTotals(focused, 1);
  const gap = assertMeasuredPair(focused, placement, 'insufficient', 3);
  assert.deepEqual(gap.first.path, basePath);
  near(gap.points_mm[0][2], 5);
  near(gap.points_mm[1][2], 8);
  assert.equal(focused.view?.highlighted, true, JSON.stringify(focused));
  assert.equal(focused.view.applied, 'nearest');
  assert.ok(focused.view.zoom > 1 && focused.view.zoom <= 10 + 1e-6, JSON.stringify(focused.view));
  assert.ok(isAbsolute(focused.screenshot_path));
  const image = await readFile(focused.screenshot_path);
  assert.deepEqual([...image.subarray(0, 3)], [0xff, 0xd8, 0xff]);
  assert.ok(isAbsolute(focused.report.html_path) && isAbsolute(focused.report.json_path));
  const recorded = JSON.parse(await readFile(focused.report.json_path, 'utf8'));
  assert.deepEqual(recorded.pairs, focused.pairs);
  assert.equal(recorded.model.toLowerCase(), assembly);
  const html = await readFile(focused.report.html_path, 'utf8');
  assert.ok(html.includes(basePath.join('/')) && html.includes('data:image/jpeg;base64,'));
  const pairFocus = await call('creo_focus_pair', { ...repeated, mode: 'pair' });
  assert.equal(pairFocus.view?.highlighted, true, JSON.stringify(pairFocus));
  assert.ok(['pair', 'fit'].includes(pairFocus.view.applied));
  assert.equal(pairFocus.screenshot_path, undefined);
  assert.equal(pairFocus.report, undefined);
  return focused.report;
}

async function verifyPenetration(placement) {
  const { assembly, first_path: basePath, second_path: movingPath } = placement;
  const all = await call('creo_assembly_clearance', { assembly, threshold_mm: 0.1, screenshot: true, report: true });
  assertClearanceTotals(all, 6);
  assert.ok(all.view.highlighted && all.view.captured && all.screenshot_path);
  assert.ok(['pair', 'fit'].includes(all.view.applied));
  assert.deepEqual(JSON.parse(await readFile(all.report.json_path, 'utf8')).pairs, all.pairs);
  assert.equal(all.counts.interference, 1);
  assert.ok(all.screened_count > 0, JSON.stringify(all));
  const overlap = assertMeasuredPair(all, placement, 'interference', 0);
  near(overlap.volume_mm3, 128);
  assert.equal(overlap.points_mm, null);
  const withoutPlate = await call('creo_assembly_clearance', { assembly, threshold_mm: 1,
    exclude_pairs: [{ first_path: movingPath, second_path: basePath }] });
  assertClearanceTotals(withoutPlate, 5, 1);
  assert.equal(withoutPlate.counts.interference, 0);
  const rule = { assembly, keepout_path: movingPath, threshold_mm: 0.1 };
  const keepout = await call('creo_keepout_check', rule);
  assertClearanceTotals(keepout, 3);
  assert.deepEqual(keepout.pairs[0].first.path, movingPath);
  near(assertMeasuredPair(keepout, placement, 'interference', 0).volume_mm3, 128);
  const filtered = await call('creo_keepout_check', { ...rule,
    exclude_pairs: [{ first_path: basePath, second_path: movingPath }] });
  assertClearanceTotals(filtered, 2, 1);
  assert.equal(filtered.counts.interference, 0);
  assert.ok(filtered.pairs[0]?.distance_mm > rule.threshold_mm, JSON.stringify(filtered));
  assert.ok(filtered.pairs.every(pair => [pair.first, pair.second].every(item => item.path.join('/') !== basePath.join('/'))));
}

async function verifyClearanceFailures(tag, baseModel, pinModel) {
  const assembly = `agent_check_${tag}`;
  const empty = `agent_empty_${tag}`;
  await call('creo_new_part', { name: empty });
  await call('creo_save_part', { model: empty });
  await call('creo_new_assembly', { name: assembly });
  const add = (component, position) => call('creo_assembly_add_component', { assembly, component, ...position });
  const base = await add(baseModel, { fixed: true });
  const pin = await add(pinModel, { translation_x_mm: 2 });
  const placeholder = await add(empty, { translation_x_mm: 400 });
  const paths = { assembly, first_path: [base.feature_id], second_path: [pin.feature_id] };
  const inside = await call('creo_minimum_distance', paths);
  near(assertMeasuredPair(inside, paths, 'interference', 0).volume_mm3, 5 * Math.PI);
  await expectError('creo_minimum_distance', { ...paths, second_path: [placeholder.feature_id] }, /require_metric_solid/);
  const mixed = await call('creo_assembly_clearance', { assembly, threshold_mm: 2 });
  assert.equal(mixed.complete, false, JSON.stringify(mixed));
  assert.equal(mixed.counts.failed, 2);
  assert.equal(mixed.counts.interference, 1);
  assert.equal(mixed.counts.pass, 0);
  assert.ok(mixed.pairs.slice(1).every(pair => pair.status === 'failed' && pair.stage && pair.distance_mm === null));
  await call('creo_save_assembly', { assembly });
}

async function verifyExtendedAssembly() {
  const tag = Date.now().toString(36);
  const baseModel = `agent_base_${tag}`;
  const movingModel = `agent_plate_${tag}`;
  const pinModel = `agent_pin_${tag}`;
  const subassembly = `agent_sub_${tag}`;
  const assembly = `agent_fit_${tag}`;
  const viewName = 'service_view';

  await call('creo_new_part', { name: baseModel });
  const baseSketch = await call('creo_rectangle_sketch', { model: baseModel, width_mm: 20, height_mm: 20 });
  const baseExtrusion = await call('creo_extrude', { model: baseModel, sketch_id: baseSketch.feature_id, depth_mm: 5 });
  const bore = await call('creo_through_hole', { model: baseModel, extrude_id: baseExtrusion.feature_id,
    x_mm: 6, y_mm: 6, diameter_mm: 3 });
  await call('creo_save_part', { model: baseModel });

  await call('creo_new_part', { name: movingModel });
  const plateSketch = await call('creo_rectangle_sketch', { model: movingModel, width_mm: 8, height_mm: 8 });
  await call('creo_extrude', { model: movingModel, sketch_id: plateSketch.feature_id, depth_mm: 3 });
  await call('creo_save_part', { model: movingModel });

  await call('creo_new_part', { name: pinModel });
  const pinSketch = await call('creo_circle_sketch', { model: pinModel, diameter_mm: 2 });
  const pinExtrusion = await call('creo_extrude', { model: pinModel, sketch_id: pinSketch.feature_id, depth_mm: 5 });
  await call('creo_save_part', { model: pinModel });

  await call('creo_new_assembly', { name: subassembly });
  const { feature_id: baseId } = await call('creo_assembly_add_component', {
    assembly: subassembly, component: baseModel, fixed: true,
  });
  await call('creo_save_assembly', { assembly: subassembly });

  await call('creo_new_assembly', { name: assembly });
  const emptyFit = await call('creo_assembly_interference', { assembly });
  assert.equal(emptyFit.pair_count, 0, JSON.stringify(emptyFit));
  const emptyScan = await call('creo_assembly_clearance', { assembly, threshold_mm: 0, screenshot: true });
  assertClearanceTotals(emptyScan, 0);
  assert.equal(emptyScan.screenshot_path, undefined);
  assert.ok(emptyScan.screenshot_error);
  assert.deepEqual(emptyFit.pairs, []);
  const { feature_id: firstSubId } = await call('creo_assembly_add_component', { assembly, component: subassembly, fixed: true });
  const { feature_id: secondSubId } = await call('creo_assembly_add_component', {
    assembly, component: subassembly, translation_x_mm: 50,
  });
  const { feature_id: movingId } = await call('creo_assembly_add_component', {
    assembly, component: movingModel, translation_x_mm: 2, translation_y_mm: -2, translation_z_mm: 8,
  });
  const { feature_id: pinId } = await call('creo_assembly_add_component', {
    assembly, component: pinModel, translation_x_mm: 5, translation_y_mm: 5,
  });

  const basePath = [firstSubId, baseId];
  const rootGeometry = await call('creo_assembly_geometry', { assembly, component_path: [] });
  assert.ok(rootGeometry.coordinate_systems.length > 0, JSON.stringify(rootGeometry));
  const baseGeometry = await call('creo_assembly_geometry', { assembly, component_path: basePath });
  const movingGeometry = await call('creo_assembly_geometry', { assembly, component_path: [movingId] });
  const pinGeometry = await call('creo_assembly_geometry', { assembly, component_path: [pinId] });
  const boreFace = baseGeometry.surfaces.find(surface => surface.type === 'cylinder' && surface.feature_id === bore.feature_id);
  const pinFace = pinGeometry.surfaces.find(surface => surface.type === 'cylinder' && surface.feature_id === pinExtrusion.feature_id);
  assert.ok(boreFace && pinFace, JSON.stringify({ baseGeometry, pinGeometry }));

  const insert = [{ type: 'insert', assembly_reference: { path: basePath, kind: 'surface', id: boreFace.id },
    component_reference: { kind: 'surface', id: pinFace.id } }];
  await call('creo_assembly_set_constraints', { assembly, component_id: pinId, constraints: insert });
  let inspected = await call('creo_assembly_get_constraints', { assembly, component_id: pinId });
  assertNativeConstraints(inspected.constraints, insert);
  let tree = await call('creo_assembly_inspect', { assembly });
  const placedPin = assemblyFeature(tree, pinModel);
  near(placedPin.position[3][0], boreFace.axis_origin_mm[0]);
  near(placedPin.position[3][1], boreFace.axis_origin_mm[1]);
  near(Math.abs(placedPin.position[2][2]), 1);

  const placement = { assembly, first_path: basePath, second_path: [movingId] };
  const radial = { assembly, first_path: basePath, second_path: [pinId] };
  const pinGap = await call('creo_minimum_distance', { ...radial, threshold_mm: 1 });
  assertMeasuredPair(pinGap, radial, 'insufficient', 0.5);
  const report = await verifyInitialClearances(placement, secondSubId);

  const mate = { type: 'mate', assembly_reference: { path: basePath, kind: 'surface', id: assemblyPlane(baseGeometry, 2, 5).id },
    component_reference: { kind: 'surface', id: assemblyPlane(movingGeometry, 2, 0).id } };
  const aligns = [0, 1].map(axis => ({ type: 'align', assembly_reference: assemblyDatum(rootGeometry, axis),
    component_reference: assemblyDatum(movingGeometry, axis) }));
  const setPlacement = constraints => call('creo_assembly_set_constraints', { assembly, component_id: movingId, constraints });
  const getPlacement = () => call('creo_assembly_get_constraints', { assembly, component_id: movingId });
  await setPlacement([mate, ...aligns]);
  inspected = await getPlacement();
  assertNativeConstraints(inspected.constraints, [mate, ...aligns]);
  tree = await call('creo_assembly_inspect', { assembly });
  const touchingPlate = assemblyFeature(tree, movingModel);
  assert.equal(touchingPlate.underconstrained, false, JSON.stringify(touchingPlate));
  assertAssemblyTranslation(touchingPlate, [0, 0, 5]);
  const contact = await call('creo_assembly_interference', { assembly });
  assert.equal(contact.pair_count, 0, JSON.stringify(contact));
  assert.deepEqual(contact.pairs, []);
  const touching = await call('creo_minimum_distance', placement);
  assertClearanceTotals(touching, 1);
  assertMeasuredPair(touching, placement, 'contact_candidate', 0);

  const offsetMate = { ...mate, type: 'mate_offset', offset_mm: -2 };
  await setPlacement([offsetMate, ...aligns]);
  inspected = await getPlacement();
  assertNativeConstraints(inspected.constraints, [offsetMate, ...aligns]);
  const beforeInvalid = assemblyFeature(await call('creo_assembly_inspect', { assembly }), movingModel);
  assertAssemblyTranslation(beforeInvalid, [0, 0, 3]);
  await expectError('creo_assembly_set_constraints', { assembly, component_id: movingId,
    constraints: [{ ...offsetMate, assembly_reference: { ...mate.assembly_reference, id: 2_147_483_647 } }, ...aligns] }, /stage/i);
  assert.deepEqual((await getPlacement()).constraints, inspected.constraints);
  assert.deepEqual(assemblyFeature(await call('creo_assembly_inspect', { assembly }), movingModel).position, beforeInvalid.position);
  await expectError('creo_assembly_set_constraints', { assembly, component_id: movingId,
    constraints: [offsetMate, { ...offsetMate, offset_mm: 4 }, ...aligns] },
    /solve_native_component_constraints|regenerate_assembly_without_resolve_ui|verify_regenerated_component_constraints/);
  assert.deepEqual((await getPlacement()).constraints, inspected.constraints);
  assert.deepEqual(assemblyFeature(await call('creo_assembly_inspect', { assembly }), movingModel).position, beforeInvalid.position);

  const fit = await call('creo_assembly_interference', { assembly });
  assert.equal(fit.pair_count, 1, JSON.stringify(fit));
  assert.equal(fit.pairs.length, 1, JSON.stringify(fit));
  const [pair] = fit.pairs;
  const pairPaths = [pair.first.path, pair.second.path].map(path => path.join('/'));
  assert.deepEqual(new Set(pairPaths), new Set([basePath.join('/'), String(movingId)]));
  assert.deepEqual(new Set([pair.first.model.toLowerCase(), pair.second.model.toLowerCase()]), new Set([baseModel, movingModel]));
  near(pair.volume_mm3, 128);
  await verifyPenetration(placement);

  const bom = await call('creo_assembly_bom', { assembly });
  assert.equal(bom.complete, true, JSON.stringify(bom));
  assert.equal(bom.items.length, 4, JSON.stringify(bom));
  assert.equal(bom.occurrences.length, 6, JSON.stringify(bom));
  for (const [model, type, paths] of [
    [subassembly, 'assembly', [[firstSubId], [secondSubId]]],
    [baseModel, 'part', [basePath, [secondSubId, baseId]]],
    [movingModel, 'part', [[movingId]]],
    [pinModel, 'part', [[pinId]]],
  ]) {
    const entry = bom.items.find(item => item.model.toLowerCase() === model);
    assert.equal(entry?.model_type, type, JSON.stringify(bom));
    assert.equal(entry.quantity, paths.length, JSON.stringify(entry));
    assert.equal(entry.available_quantity, paths.length, JSON.stringify(entry));
    const occurrences = bom.occurrences.filter(item => item.model.toLowerCase() === model);
    assert.deepEqual(new Set(occurrences.map(item => item.path.join('/'))), new Set(paths.map(path => path.join('/'))));
    assert.ok(occurrences.every(item => item.available), JSON.stringify(occurrences));
  }

  await verifyOccurrencePages(assembly, bom, baseModel, basePath, secondSubId);

  const getViews = () => call('creo_assembly_exploded_views', { assembly });
  const initialViews = await getViews();
  assert.equal(initialViews.exploded, false, JSON.stringify(initialViews));
  const initialMoves = [{ path: [movingId], z_mm: 20 }, { path: [pinId], x_mm: 12, y_mm: -5 }];
  await call('creo_assembly_create_exploded_view', { assembly, name: viewName, moves: initialMoves, activate: false });
  let display = await getViews();
  assert.equal(display.exploded, false, JSON.stringify(display));
  assert.equal(display.views.length, initialViews.views.length + 1, JSON.stringify(display));
  const initialView = display.views.find(view => view.name.toLowerCase() === viewName);
  verifyExplosion(initialView, viewName, initialMoves);
  await expectError('creo_assembly_create_exploded_view', { assembly, name: viewName, moves: initialMoves }, /stage/i);
  await call('creo_assembly_show_exploded_view', { assembly, name: viewName });
  display = await getViews();
  assert.equal(display.exploded, true, JSON.stringify(display));
  assert.equal(display.active_name?.toLowerCase(), viewName);
  await expectError('creo_assembly_interference', { assembly }, /require_unexploded_assembly_for_interference/i);
  for (const [tool, args] of [['creo_minimum_distance', placement], ['creo_focus_pair', placement],
    ['creo_assembly_clearance', { assembly, threshold_mm: 3 }],
    ['creo_keepout_check', { assembly, keepout_path: [movingId], threshold_mm: 3 }]]) {
    await expectError(tool, args, /require_unexploded_assembly/i);
  }

  const updatedMoves = [{ path: [movingId], x_mm: 15, z_mm: 8 }, { path: basePath, y_mm: 25 }];
  await call('creo_assembly_create_exploded_view', { assembly, name: viewName, moves: updatedMoves, replace: true });
  display = await getViews();
  assert.equal(display.exploded, true, JSON.stringify(display));
  const updatedView = display.views.find(view => view.name.toLowerCase() === viewName);
  verifyExplosion(updatedView, viewName, updatedMoves);
  assert.equal(updatedView.id, initialView.id, JSON.stringify(display));
  await expectError('creo_assembly_create_exploded_view', { assembly, name: viewName, replace: true,
    moves: [{ path: [2_147_483_647], x_mm: 1 }] }, /stage/i);
  assert.deepEqual(await getViews(), display);
  await call('creo_assembly_unexplode', { assembly });
  await call('creo_assembly_unexplode', { assembly });
  assert.equal((await getViews()).exploded, false);
  assert.deepEqual((await getPlacement()).constraints, inspected.constraints);
  assert.deepEqual(assemblyFeature(await call('creo_assembly_inspect', { assembly }), movingModel).position, beforeInvalid.position);

  const saved = await call('creo_save_assembly', { assembly });
  await call('creo_open_assembly', { assembly, reload: true });
  const reopenedView = (await getViews()).views.find(view => view.name.toLowerCase() === viewName);
  verifyExplosion(reopenedView, viewName, updatedMoves);
  assert.equal(reopenedView.id, updatedView.id);
  assertNativeConstraints((await getPlacement()).constraints, [offsetMate, ...aligns]);
  assertNativeConstraints((await call('creo_assembly_get_constraints', { assembly, component_id: pinId })).constraints, insert);
  assert.deepEqual((await call('creo_assembly_bom', { assembly })).items, bom.items);
  const rechecked = await call('creo_minimum_distance', placement);
  near(assertMeasuredPair(rechecked, placement, 'interference', 0).volume_mm3, 128);
  await call('creo_assembly_show_exploded_view', { assembly, name: viewName });
  display = await getViews();
  assert.equal(display.exploded, true, JSON.stringify(display));
  assert.equal(display.active_name?.toLowerCase(), viewName);
  await call('creo_assembly_unexplode', { assembly });
  console.log(JSON.stringify({ assembly, path: saved.path, bom_occurrences: bom.occurrences.length,
    volume_mm3: pair.volume_mm3, exploded_view: viewName, report }));
  await verifyClearanceFailures(tag, baseModel, pinModel);
}

async function verifyReleaseFiles(result, suffixes) {
  assert.equal(result.complete, true);
  const manifest = JSON.parse(await readFile(result.manifest_path, 'utf8'));
  assert.deepEqual(manifest.files, result.files);
  assert.equal(manifest.snapshot_id, result.snapshot_id);
  for (const suffix of suffixes) assert.ok(result.files.some(item => item.name.toLowerCase().endsWith(suffix)), suffix);
  for (const item of result.files) {
    const bytes = await readFile(join(result.directory, item.name));
    assert.equal(bytes.length, item.bytes);
    assert.equal(createHash('sha256').update(bytes).digest('hex'), item.sha256);
    if (/\.stp$/i.test(item.name)) assert.match(bytes.toString('ascii'), /ISO-10303-21;[\s\S]+END-ISO-10303-21;/);
    if (/\.igs$/i.test(item.name)) assert.ok(bytes.length > 320);
    if (/\.pdf$/i.test(item.name)) assert.equal(bytes.toString('ascii', 0, 5), '%PDF-');
    if (/\.stl$/i.test(item.name)) {
      const triangles = bytes.readUInt32LE(80);
      assert.ok(triangles > 0);
      assert.equal(bytes.length, 84 + 50 * triangles);
    }
  }
  assert.equal((await readFile(result.zip_path)).readUInt32LE(), 0x04034b50);
}

async function verifyPublication() {
  const tag = Date.now().toString(36);
  const model = `agent_release_${tag}`;
  await call('creo_new_part', { name: model });
  await expectError('creo_export_model', { model, format: 'step' }, /require_exportable_model_geometry/);
  const sketch = await call('creo_rectangle_sketch', { model, width_mm: 100, height_mm: 70 });
  const body = await call('creo_extrude', { model, sketch_id: sketch.feature_id, depth_mm: 12 });
  await call('creo_through_hole', { model, extrude_id: body.feature_id, x_mm: -36, y_mm: 22, diameter_mm: 6 });
  await call('creo_save_part', { model });
  const initial = await call('creo_model_snapshot', { model, label: '修改前' });
  const recorded = JSON.parse(await readFile(initial.json_path, 'utf8'));
  assert.equal(recorded.modified, false);
  assert.equal(recorded.volume_mm3, undefined);
  const width = dimension(feature(recorded, sketch.feature_id, 'sketch'), 'RECT_WIDTH_');
  await call('creo_redefine_features', { model, preview: false, changes: [
    { feature_id: sketch.feature_id, dimension_id: width.id, expected_value: 100, value_mm: 105 }] });
  await call('creo_save_part', { model });
  const part = await call('creo_release_package', { model, label: '修改后', formats: ['native', 'step', 'iges', 'stl', 'drawing'] });
  assert.notEqual(part.version_stamp, initial.version_stamp);
  const drawing = part.operations.find(item => item.format === 'drawing');
  assert.equal(drawing.view_count, 3);
  assert.equal(drawing.dimension_count, 3);
  await verifyReleaseFiles(part, ['.prt.1', '.stp', '.igs', '.stl', '.drw.1', '.pdf', 'summary.html', 'snapshot.json']);
  const status = await call('creo_status');
  assert.equal(status.active_model?.toLowerCase(), model);
  assert.equal(status.active_modified, false);
  const diff = await call('creo_compare_snapshots', { before_id: initial.snapshot_id, after_id: part.snapshot_id });
  const change = diff.changes.find(item => item.dimension_id === width.id && item.feature_id === sketch.feature_id);
  near(change.before.value, 100);
  near(change.after.value, 105);
  assert.match(await readFile(diff.html_path, 'utf8'), /修改前/);
  await call('creo_open_part', { name: model, reload: true });
  const standalone = await call('creo_export_model', { model, format: 'native' });
  assert.match(standalone.path, /\.prt\.\d+$/i);

  const assembly = `agent_pack_${tag}`;
  const target = { model: assembly, model_type: 'assembly' };
  await call('creo_new_assembly', { name: assembly });
  await call('creo_assembly_add_component', { assembly, component: model, fixed: true });
  const baseline = await call('creo_model_snapshot', target);
  const moved = await call('creo_assembly_add_component', { assembly, component: model, translation_z_mm: 30 });
  await call('creo_save_assembly', { assembly });
  const bom = await call('creo_export_bom', { assembly });
  assert.equal(bom.item_count, 1);
  assert.equal(bom.occurrence_count, 2);
  assert.equal((await readFile(bom.xlsx_path)).readUInt32LE(), 0x04034b50);
  const details = JSON.parse(await readFile(bom.json_path, 'utf8'));
  assert.equal(details.items[0].quantity, 2);
  assert.equal(details.occurrences[1].mass_kg, undefined);
  near(details.occurrences[1].position[3][2], 30);
  const packed = await call('creo_release_package', target);
  await verifyReleaseFiles(packed, ['.asm.1', '.prt.1', '.drw.1', '.pdf', '.stp', '.igs', 'bom.xlsx', 'instances.csv']);
  const delta = await call('creo_compare_snapshots', { before_id: baseline.snapshot_id, after_id: packed.snapshot_id });
  assert.equal(delta.counts.added, 1);
  assert.deepEqual(delta.changes.find(item => item.change === 'added').path, [moved.feature_id]);
  assert.equal((await call('creo_status')).active_modified, false);
  const mass = await call('creo_export_bom', { assembly, include_mass: true });
  const raw = JSON.parse(await readFile(mass.json_path, 'utf8'));
  assert.ok(raw.occurrences.every(item => item.density_status));
  console.log(JSON.stringify({ model, assembly, part: part.zip_path, package: packed.zip_path, diff: diff.html_path }));
}

try {
  const setup = await rpc('initialize', {
    protocolVersion: '2024-11-05', capabilities: {}, clientInfo: { name: 'creo2-smoke', version: '1.0.0' },
  });
  assert.equal(setup.protocolVersion, '2024-11-05');
  assert.equal(setup.serverInfo.version, '2.2.0');
  server.stdin.write('{"jsonrpc":"2.0","method":"notifications/initialized"}\n');
  const available = await rpc('tools/list');
  for (const name of ['creo_status', 'creo_new_part', 'creo_rectangle_sketch', 'creo_extrude', 'creo_through_hole', 'creo_hole',
    'creo_slot_cut', 'creo_geometry', 'creo_inspect', 'creo_set_dimension', 'creo_save_part', 'creo_open_part',
    'creo_chamfer', 'creo_sheet_metal_base_wall', 'creo_sheet_metal_flange', 'creo_sheet_metal_flat_pattern',
    'creo_line_sketch', 'creo_datum_axis', 'creo_revolve', 'creo_sweep', 'creo_fill_surface', 'creo_extrude_surface',
    'creo_circle_sketch', 'creo_arc_sketch', 'creo_extrude_cut', 'creo_round', 'creo_circular_pattern', 'creo_set_pattern_count',
    'creo_new_assembly', 'creo_assembly_add_component', 'creo_assembly_inspect', 'creo_save_assembly', 'creo_open_assembly',
    'creo_assembly_geometry', 'creo_assembly_set_constraints', 'creo_assembly_get_constraints', 'creo_assembly_bom',
    'creo_assembly_interference', 'creo_assembly_create_exploded_view', 'creo_assembly_show_exploded_view',
    'creo_minimum_distance', 'creo_assembly_clearance', 'creo_keepout_check', 'creo_focus_pair',
    'creo_export_bom', 'creo_model_snapshot', 'creo_compare_snapshots', 'creo_export_model', 'creo_create_drawing', 'creo_release_package',
    'creo_sketch_constraints', 'creo_sheet_metal_info', 'creo_redefine_features', 'creo_set_sketch_ratio', 'creo_flip_extrusion',
    'creo_copy_part', 'creo_feature_state', 'creo_linear_pattern', 'creo_mirror_quilt', 'creo_ring_sketch', 'creo_thicken',
    'creo_assembly_unexplode', 'creo_assembly_exploded_views', 'creo_view_focus', 'creo_model_parameters',
    'creo_assembly_tree', 'creo_component_search', 'creo_component_transform', 'creo_component_coordinates',
    'creo_component_bounds', 'creo_component_mass_properties', 'creo_assembly_mass_properties', 'creo_part_mass_properties']) {
    assert.ok(available.tools.some(tool => tool.name === name), name);
  }
  assert.equal(available.tools.length, 73);
  const fields = name => available.tools.find(tool => tool.name === name).inputSchema.properties;
  const hyphenated = 'ASM-FIXTURE-B-20261218';
  const distanceArgs = { assembly: hyphenated, first_path: [1, 9], second_path: [2, 9] };
  for (const name of ['creo_minimum_distance', 'creo_focus_pair', 'creo_assembly_clearance', 'creo_keepout_check']) {
    const schema = fields(name);
    assert.match(hyphenated, new RegExp(schema.assembly.pattern));
    assert.equal(schema.report.type, 'boolean');
    assert.equal(schema.screenshot.type, 'boolean');
    assert.equal(schema.threshold_mm.minimum, 0);
  }
  for (const name of ['creo_minimum_distance', 'creo_focus_pair']) {
    assert.equal(fields(name).threshold_mm.default, 0);
    await expectError(name, { ...distanceArgs, first_path: [] }, /first_path/i);
    await expectError(name, { ...distanceArgs, second_path: [0] }, /second_path/i);
    await expectError(name, { ...distanceArgs, screenshot: 'yes' }, /screenshot/i);
    await expectError(name, { ...distanceArgs, threshold_mm: -1 }, /threshold_mm/i);
  }
  await expectError('creo_focus_pair', { ...distanceArgs, mode: 'all' }, /mode/i);
  await expectError('creo_assembly_clearance', { assembly: hyphenated }, /threshold_mm/i);
  await expectError('creo_assembly_clearance', { assembly: hyphenated, threshold_mm: 3,
    exclude_pairs: [{ first_path: [1], second_path: [] }] }, /second_path/i);
  await expectError('creo_keepout_check', { assembly: hyphenated, keepout_path: [], threshold_mm: 2 }, /keepout_path/i);
  await expectError('creo_keepout_check', { assembly: hyphenated, keepout_path: [1], threshold_mm: 2,
    under_path: Array(26).fill(1) }, /under_path/i);
  for (const field of [fields('creo_assembly_inspect').assembly, fields('creo_assembly_bom').assembly,
    fields('creo_assembly_add_component').component, fields('creo_inspect').model, fields('creo_new_part').name]) {
    assert.match(hyphenated, new RegExp(field.pattern));
  }
  for (const model of ['3号-模型_01', '舱'.repeat(31), '9'.repeat(31), 'a'.repeat(31)]) {
    for (const field of [fields('creo_assembly_bom').assembly, fields('creo_assembly_tree').assembly,
      fields('creo_component_bounds').assembly, fields('creo_inspect').model, fields('creo_model_parameters').model]) {
      assert.match(model, new RegExp(field.pattern));
    }
    await expectError('creo_new_part', { name: model }, /non-reserved/i);
  }
  for (const assembly of ['-fixture', 'a'.repeat(32), '舱'.repeat(32), 'a-b.asm', 'a-b/part', 'a-b\n', 'LPT2', 'CON']) {
    await expectError('creo_assembly_bom', { assembly }, /non-reserved/i);
  }
  await expectError('creo_assembly_tree', { assembly: hyphenated, limit: 101 }, /limit/i);
  await expectError('creo_model_parameters', { model: 'plate', offset: -1 }, /offset/i);
  await expectError('creo_model_parameters', { model: 'plate', component_path: [1] }, /model_type/i);
  await expectError('creo_component_search', { assembly: hyphenated, under_path: [0] }, /under_path/i);
  await expectError('creo_component_search', { assembly: hyphenated, status: 'hidden' }, /status/i);
  for (const name of ['creo_component_transform', 'creo_component_coordinates', 'creo_component_mass_properties']) {
    await expectError(name, { assembly: hyphenated, component_path: [] }, /component_path/i);
  }
  await expectError('creo_view_focus', { model: 'plate', mode: 'feature' }, /feature_id/i);
  await expectError('creo_view_focus', { model: 'plate', mode: 'fit', feature_id: 2 }, /feature_id/i);
  await expectError('creo_view_focus', { model: 'plate', follow: 'always' }, /follow/i);
  await expectError('creo_assembly_show_exploded_view', { assembly: hyphenated, name: 'bad-view' }, /name must match/i);
  await expectError('creo_new_part', { name: '../escape' }, /name/i);
  await expectError('creo_new_part', { name: 'mmns_part_solid' }, /non-reserved/i);
  await expectError('creo_new_part', { name: 'mmns_part_sheetmetal' }, /non-reserved/i);
  await expectError('creo_new_part', { name: 'plate', part_type: 'assembly' }, /part_type/i);
  await expectError('creo_new_assembly', { name: '../assembly' }, /name/i);
  await expectError('creo_assembly_add_component', { assembly: 'asm', component: '../part' }, /component/i);
  await expectError('creo_assembly_add_component', { assembly: 'asm', component: 'part', rotation_x_deg: 361 }, /rotation_x_deg/i);
  await expectError('creo_assembly_geometry', { assembly: 'asm', component_path: [0] }, /component_path/i);
  await expectError('creo_assembly_geometry', { assembly: 'asm', component_path: Array(26).fill(1) }, /component_path/i);
  await expectError('creo_assembly_get_constraints', { assembly: 'asm', component_id: 0 }, /component_id/i);
  const componentReference = { kind: 'surface', id: 10 };
  const assemblyReference = { ...componentReference, path: [20] };
  const relationArgs = { assembly: 'asm', component_id: 30 };
  const relation = { type: 'mate', assembly_reference: assemblyReference, component_reference: componentReference };
  await expectError('creo_assembly_set_constraints', { ...relationArgs, constraints: [] }, /constraints/i);
  await expectError('creo_assembly_set_constraints', { ...relationArgs, constraints: [{ ...relation, type: 'unknown' }] }, /type/i);
  await expectError('creo_assembly_set_constraints', { ...relationArgs, constraints: [{ ...relation,
    component_reference: { ...componentReference, id: 0 } }] }, /id/i);
  await expectError('creo_assembly_set_constraints', { ...relationArgs, constraints: [{ ...relation,
    assembly_reference: { ...assemblyReference, path: [0] } }] }, /path/i);
  const explodeArgs = { assembly: 'asm', name: 'service_view' };
  await expectError('creo_assembly_create_exploded_view', { ...explodeArgs, moves: [] }, /moves/i);
  await expectError('creo_assembly_create_exploded_view', { ...explodeArgs, moves: [{ path: [], x_mm: 1 }] }, /path/i);
  await expectError('creo_assembly_create_exploded_view', { ...explodeArgs, moves: [{ path: [1] }] }, /translation|zero|moves/i);
  await expectError('creo_assembly_create_exploded_view', { ...explodeArgs, moves: [{ path: [1], z_mm: 100001 }] }, /z_mm/i);
  await expectError('creo_open_part', { name: '../escape' }, /name/i);
  await expectError('creo_open_assembly', { assembly: '../escape' }, /assembly|name/i);
  await expectError('creo_set_dimension', { model: 'plate', feature_id: 1, value_mm: 1 }, /exactly one|dimension/i);
  await expectError('creo_set_dimension', { model: 'plate', feature_id: 1, dimension_id: 1, dimension_symbol: 'WIDTH', value_mm: 1 }, /exactly one|dimension/i);
  await expectError('creo_set_dimension', { model: 'plate', feature_id: 1, dimension_id: 1, value_mm: 1, value_deg: 90 }, /exactly one of value_mm or value_deg/i);
  await expectError('creo_set_dimension', { model: 'plate', feature_id: 1, dimension_id: 1, value_deg: 361 }, /value_deg must be/i);
  const faceHole = { model: 'plate', surface_id: 1, center_u_mm: 0, center_v_mm: 0, diameter_mm: 6 };
  await expectError('creo_hole', { ...faceHole, surface_id: 0 }, /surface_id must be/i);
  await expectError('creo_hole', { ...faceHole, diameter_mm: 0 }, /diameter_mm must be/i);
  await expectError('creo_hole', { ...faceHole, depth_mm: -1 }, /depth_mm must be/i);
  await expectError('creo_slot_cut', { model: 'plate', surface_id: 1, center_u_mm: 0, center_v_mm: 0, length_mm: 8, width_mm: 8 }, /length_mm/i);
  await expectError('creo_slot_cut', { model: 'plate', surface_id: 0, center_u_mm: 0, center_v_mm: 0, length_mm: 20, width_mm: 8 }, /surface_id/i);
  await expectError('creo_chamfer', { model: 'plate', edge_id: 1, distance_mm: 0 }, /distance_mm/i);
  await expectError('creo_sheet_metal_base_wall', { model: 'plate', sketch_id: 1, thickness_mm: -1 }, /thickness_mm/i);
  await expectError('creo_sheet_metal_flange', { model: 'plate', edge_id: 1, height_mm: 18, angle_deg: 180, radius_mm: 3 }, /angle_deg/i);
  await expectError('creo_sheet_metal_flat_pattern', { model: 'plate', fixed_surface_id: 0 }, /fixed_surface_id/i);
  await expectError('creo_rectangle_sketch', { model: 'plate', width_mm: 8, height_mm: 6,
    surface_id: 8, datum_plane_id: 3 }, /at most one of surface_id or datum_plane_id/i);
  await expectError('creo_circle_sketch', { model: 'plate', diameter_mm: 4, datum_plane_id: -1 }, /datum_plane_id must be/i);
  await expectError('creo_line_sketch', { model: 'plate', start_x_mm: 2, start_y_mm: 5, end_x_mm: 2, end_y_mm: 5 }, /points/i);
  await expectError('creo_datum_axis', { model: 'plate', direction: 'z', offset_mm: 1 }, /offset_mm/i);
  await expectError('creo_circle_sketch', { model: 'plate', diameter_mm: 0 }, /diameter_mm/i);
  await expectError('creo_arc_sketch', { model: 'plate', radius_mm: 3, start_angle_deg: 0, sweep_angle_deg: 360 }, /sweep_angle_deg/i);
  await expectError('creo_extrude', { model: 'plate', sketch_id: 1, depth_mm: 4, direction: 'up' }, /direction must be/i);
  await expectError('creo_extrude_cut', { model: 'plate', sketch_id: 1, depth_mm: -1 }, /depth_mm/i);
  await expectError('creo_round', { model: 'plate', edge_id: 1, radius_mm: -1 }, /radius_mm/i);
  await expectError('creo_circular_pattern', { model: 'plate', seed_feature_id: 1, axis_id: 2, count: 3.5 }, /count/i);
  await expectError('creo_set_pattern_count', { model: 'plate', seed_feature_id: 1, count: 101 }, /count/i);
  await expectError('creo_revolve', { model: 'plate', sketch_id: 1, axis_id: 1, angle_deg: 361 }, /angle_deg/i);
  await expectError('creo_sweep', { model: 'plate', curve_id: 1, edge_id: 2, diameter_mm: 2 }, /exactly one of curve_id or edge_id/i);
  await expectError('creo_sweep', { model: 'plate', diameter_mm: 2 }, /exactly one of curve_id or edge_id/i);
  await expectError('creo_fill_surface', { model: 'plate', sketch_id: 0 }, /sketch_id/i);
  await expectError('creo_extrude_surface', { model: 'plate', sketch_id: 1, depth_mm: -1 }, /depth_mm/i);

  const status = await call('creo_status');
  const assemblyOnly = process.env.CREO2_ASSEMBLY_ONLY === '1';
  const editingOnly = process.env.CREO2_EDIT_ONLY === '1';
  const deliveryOnly = process.env.CREO2_DELIVERY_ONLY === '1';
  const reopenAssembly = process.env.CREO2_REOPEN_ASSEMBLY;
  if (reopenAssembly) {
    assert.equal(status.connected, true, JSON.stringify(status));
    assert.equal(status.bridge_version, setup.serverInfo.version);
    const assembly = reopenAssembly;
    await call('creo_open_assembly', { assembly });
    const bom = await call('creo_assembly_bom', { assembly });
    assert.equal(bom.complete, true);
    const parts = bom.items.filter(item => item.model_type === 'part');
    assert.ok(parts.length);
    for (const { model, quantity, available_quantity } of parts) {
      assert.equal(available_quantity, quantity, model);
      await call('creo_open_part', { name: model });
      assert.equal((await call('creo_status')).active_model?.toUpperCase(), model.toUpperCase());
    }
    await call('creo_open_assembly', { assembly });
    assert.deepEqual((await call('creo_assembly_bom', { assembly })).items, bom.items);
    console.log(JSON.stringify({ assembly, reopened_parts: parts.map(item => item.model) }));
  } else if (process.env.CREO2_LIVE_TEST !== '1' && !assemblyOnly && !editingOnly && !deliveryOnly) {
    console.log('MCP handshake, tool list and validation passed. Live modeling skipped.');
  } else if (deliveryOnly) {
    assert.equal(status.bridge_version, setup.serverInfo.version);
    await verifyPublication();
  } else if (editingOnly) {
    assert.equal(status.bridge_version, setup.serverInfo.version);
    await verifyEditing();
    await verifySheetMetal();
  } else if (assemblyOnly) {
    assert.equal(status.connected, true, JSON.stringify(status));
    assert.equal(status.protocol, 9);
    assert.equal(status.bridge_version, setup.serverInfo.version);
    await verifyAssembly();
    await verifyExtendedAssembly();
  } else {
    assert.equal(status.connected, true, JSON.stringify(status));
    assert.equal(status.protocol, 9);
    assert.equal(status.bridge_version, setup.serverInfo.version);
    const bracket = await verifyPlanarBracket();
    await verifyEditing();
    await verifyPlanarHoles(bracket);
    await verifyFaceHolePattern();
    await verifyPlanarDatumSketches();
    await verifyArcSweep();
    const model = process.env.CREO2_SMOKE_MODEL || `agent_plate_${Date.now().toString(36)}`;
    await call('creo_new_part', { name: model });
    const sketch = await call('creo_rectangle_sketch', { model, width_mm: 80, height_mm: 50 });
    const extrude = await call('creo_extrude', { model, sketch_id: sketch.feature_id, depth_mm: 12 });
    const edgeHole = await call('creo_through_hole', { model, extrude_id: extrude.feature_id, x_mm: -11, y_mm: 6, diameter_mm: 6, placement: 'edge_offset' });
    const datumHole = await call('creo_through_hole', { model, extrude_id: extrude.feature_id, x_mm: 11, y_mm: -6, diameter_mm: 6, placement: 'datum_xy' });
    assertFocus(datumHole, 'auto', ['feature'], 4);
    assert.ok(datumHole.view.zoom > 1, JSON.stringify(datumHole));
    const focus = options => call('creo_view_focus', { model, ...options });
    const held = await focus({ mode: 'refresh', follow: 'off' });
    near(held.view.zoom, datumHole.view.zoom);
    try {
      const hole = feature(await call('creo_inspect', { model }), datumHole.feature_id, 'hole');
      const dimension_id = dimension(hole, 'HOLE_OFFSET_Y_').id;
      const editOffset = value_mm => call('creo_set_dimension', {
        model, feature_id: datumHole.feature_id, dimension_id, value_mm,
      });
      const unchanged = await editOffset(7);
      assertFocus(unchanged, 'off', ['refresh']);
      near(unchanged.view.zoom, held.view.zoom);
      near((await focus({ mode: 'refresh' })).view.zoom, held.view.zoom);
      await editOffset(6);
      await expectError('creo_view_focus', { model, mode: 'feature', feature_id: 2_147_483_647, follow: 'fit' }, /stage/);
      assert.equal((await call('creo_status')).follow, 'off');
    } finally {
      const restored = await focus({ mode: 'fit', follow: 'auto' });
      assertFocus(restored, 'auto', ['fit']);
      near(restored.view.zoom, 1);
    }
    let inspection = await call('creo_inspect', { model });
    const sketchInfo = feature(inspection, sketch.feature_id, 'sketch');
    const extrudeInfo = feature(inspection, extrude.feature_id, 'extrusion');
    const edgeHoleInfo = feature(inspection, edgeHole.feature_id, 'hole');
    const datumHoleInfo = feature(inspection, datumHole.feature_id, 'hole');
    const width = dimension(sketchInfo, 'RECT_WIDTH_');
    const height = dimension(sketchInfo, 'RECT_HEIGHT_');
    const depth = dimension(extrudeInfo, 'EXTRUDE_DEPTH_');
    assert.ok(edgeHoleInfo.dimensions.length && datumHoleInfo.dimensions.length);
    const edit = (item, dim, value_mm) => call('creo_set_dimension', { model, feature_id: item.id, dimension_symbol: dim.symbol, value_mm });
    const verifyPlate = (expected) => {
      near(inspection.volume_mm3, (expected.width * expected.height - 2 * Math.PI * 3 ** 2) * expected.depth);
      near(inspection.centroid_mm[2], expected.depth / 2);
      for (const [item, dim, value] of [[sketchInfo, width, expected.width], [sketchInfo, height, expected.height], [extrudeInfo, depth, expected.depth]]) {
        const found = inspection.features.find(entry => entry.id === item.id).dimensions.find(entry => entry.symbol === dim.symbol);
        near(found.value, value);
      }
      [-expected.width / 2, -expected.height / 2, 0].forEach((value, axis) => near(inspection.bounds_mm.min[axis], value));
      [expected.width / 2, expected.height / 2, expected.depth].forEach((value, axis) => near(inspection.bounds_mm.max[axis], value));
    };
    verifyPlate({ width: 80, height: 50, depth: 12 });
    await edit(sketchInfo, width, 90); await edit(sketchInfo, height, 60); await edit(extrudeInfo, depth, 14);
    inspection = await call('creo_inspect', { model }); verifyPlate({ width: 90, height: 60, depth: 14 });
    const verifyHole = (surfaceGeometry, hole, x, y) => {
      const walls = surfaceGeometry.surfaces.filter(surface => surface.feature_id === hole.feature_id &&
        surface.type === 'cylinder' && Math.abs(surface.axis[2]) > 0.99);
      assert.ok(walls.length, `No cylindrical wall for hole ${hole.feature_id}`);
      for (const wall of walls) {
        near(wall.radius_mm, 3);
        near(wall.axis_origin_mm[0], x);
        near(wall.axis_origin_mm[1], y);
      }
    };
    const initialGeometry = await call('creo_geometry', { model });
    verifyHole(initialGeometry, edgeHole, -16, 1);
    verifyHole(initialGeometry, datumHole, 11, -6);
    const offsetY = dimension(datumHoleInfo, 'HOLE_OFFSET_Y_');
    near(offsetY.value, 6);
    await edit(datumHoleInfo, offsetY, 9);
    const geometry = await call('creo_geometry', { model, include_edges: true });
    verifyHole(geometry, datumHole, 11, -9);
    const topFace = geometry.surfaces.find(surface => surface.type === 'plane' &&
      Math.abs(surface.normal[2]) > 0.99 && Math.abs(surface.origin_mm[2] - inspection.bounds_mm.max[2]) < 1e-6);
    assert.ok(topFace, JSON.stringify(geometry));
    const slotCenter = [-6, -16, inspection.bounds_mm.max[2]];
    const slot = await call('creo_slot_cut', { model, surface_id: topFace.id,
      center_u_mm: project(slotCenter, topFace.origin_mm, topFace.u_axis), center_v_mm: project(slotCenter, topFace.origin_mm, topFace.v_axis),
      length_mm: 24, width_mm: 8, angle_deg: 30, depth_mm: 0 });
    inspection = await call('creo_inspect', { model });
    const slotInfo = feature(inspection, slot.feature_id, 'cut');
    assert.ok(slotInfo.parent_ids?.includes(extrude.feature_id), JSON.stringify(slotInfo));
    const slotWidth = dimension(slotInfo, 'SLOT_WIDTH_');
    const verifySlot = (slotGeometry, expectedWidth) => {
      const currentSlot = feature(inspection, slot.feature_id, 'cut');
      near(dimension(currentSlot, 'SLOT_WIDTH_').value, expectedWidth);
      near(dimension(currentSlot, 'SLOT_RUN_').value, 16);
      const slotRadius = expectedWidth / 2;
      const slotArea = 16 * expectedWidth + Math.PI * slotRadius ** 2;
      near(inspection.volume_mm3, (90 * 60 - 2 * Math.PI * 3 ** 2 - slotArea) * 14);
      const slotEnds = slotGeometry.surfaces.filter(surface => surface.feature_id === slot.feature_id &&
        surface.type === 'cylinder' && Math.abs(surface.axis[2]) > 0.99);
      assert.equal(slotEnds.length, 2, JSON.stringify(slotGeometry.surfaces));
      for (const end of slotEnds) near(end.radius_mm, slotRadius);
    };
    verifySlot(await call('creo_geometry', { model }), 8);
    await edit(slotInfo, slotWidth, 10);
    inspection = await call('creo_inspect', { model });
    verifySlot(await call('creo_geometry', { model }), 10);
    await call('creo_save_part', { model }); await call('creo_open_part', { name: model, reload: true });
    inspection = await call('creo_inspect', { model });
    const reloadedGeometry = await call('creo_geometry', { model });
    verifySlot(reloadedGeometry, 10);
    verifyHole(reloadedGeometry, edgeHole, -16, 1);
    verifyHole(reloadedGeometry, datumHole, 11, -9);
    near(dimension(feature(inspection, datumHole.feature_id, 'hole'), 'HOLE_OFFSET_Y_').value, 9);
    const reloadedSlot = feature(inspection, slot.feature_id, 'cut');
    await edit(reloadedSlot, dimension(reloadedSlot, 'SLOT_WIDTH_'), 9);
    inspection = await call('creo_inspect', { model });
    verifySlot(await call('creo_geometry', { model }), 9);
    const dirtyReload = await rpc('tools/call', { name: 'creo_open_part', arguments: { name: model, reload: true } });
    assert.equal(dirtyReload.isError, true); assert.equal(JSON.parse(dirtyReload.content[0].text).code, -10004);

    const blindCenter = [24, 18, inspection.bounds_mm.max[2]];
    const beforeBlind = inspection.volume_mm3;
    const blind = await call('creo_slot_cut', { model, surface_id: topFace.id,
      center_u_mm: project(blindCenter, topFace.origin_mm, topFace.u_axis), center_v_mm: project(blindCenter, topFace.origin_mm, topFace.v_axis),
      length_mm: 18, width_mm: 6, angle_deg: -20, depth_mm: 4 });
    inspection = await call('creo_inspect', { model });
    const blindInfo = feature(inspection, blind.feature_id, 'cut');
    const blindDepth = dimension(blindInfo, 'SLOT_DEPTH_');
    const blindArea = 12 * 6 + Math.PI * 3 ** 2;
    near(blindDepth.value, 4);
    near(beforeBlind - inspection.volume_mm3, blindArea * 4);
    await edit(blindInfo, blindDepth, 6);
    await call('creo_save_part', { model });
    await call('creo_open_part', { name: model, reload: true });
    inspection = await call('creo_inspect', { model });
    near(dimension(feature(inspection, blind.feature_id, 'cut'), 'SLOT_DEPTH_').value, 6);
    near(beforeBlind - inspection.volume_mm3, blindArea * 6);

    const beforeChamfer = inspection;
    const chamferGeometry = await call('creo_geometry', { model, surface_id: topFace.id, include_edges: true });
    const chamferEdge = straightEdge(chamferGeometry.surfaces[0], point => Math.abs(point[1] - 30) < 1e-6);
    await expectError('creo_chamfer', { model, edge_id: 2_147_483_647, distance_mm: 2 }, /stage/i);
    assert.equal((await call('creo_inspect', { model })).features.length, beforeChamfer.features.length);
    const chamfer = await call('creo_chamfer', { model, edge_id: chamferEdge.id, distance_mm: 2 });
    inspection = await call('creo_inspect', { model });
    const chamferInfo = feature(inspection, chamfer.feature_id, 'chamfer');
    const chamferSize = drivingLength(chamferInfo, 2);
    near(beforeChamfer.volume_mm3 - inspection.volume_mm3, 180);
    await edit(chamferInfo, chamferSize, 3);
    const saved = await call('creo_save_part', { model });
    await call('creo_open_part', { name: model, reload: true });
    inspection = await call('creo_inspect', { model });
    near(drivingLength(feature(inspection, chamfer.feature_id, 'chamfer'), 3).value, 3);
    near(beforeChamfer.volume_mm3 - inspection.volume_mm3, 405);
    console.log(JSON.stringify({ model, path: saved.path, features: [sketch, extrude, edgeHole, datumHole, slot, blind, chamfer],
      volume: inspection.volume_mm3, bounds: inspection.bounds_mm }));
    await verifySheetMetal();
    const revolvedModel = await verifyRevolve();
    await verifySweep();
    const edgeSample = await verifyEdgeSweep();
    await verifySurfaces();
    await call('creo_open_part', { name: edgeSample.model });
    const reopenedEdgeSample = await call('creo_inspect', { model: edgeSample.model });
    feature(reopenedEdgeSample, edgeSample.solidId, 'sweep');
    near(reopenedEdgeSample.volume_mm3, edgeSample.volume);
    await call('creo_open_part', { name: revolvedModel, reload: true });
    near((await call('creo_inspect', { model: revolvedModel })).volume_mm3, 8000 * Math.PI);
    await call('creo_open_part', { name: edgeSample.model, reload: true });
    near((await call('creo_inspect', { model: edgeSample.model })).volume_mm3, edgeSample.volume);
    await verifyCircularSketchAndCut();
    await verifyFlange();
    await verifyAssembly();
    await verifyExtendedAssembly();
    await verifyPublication();
    await call('creo_open_part', { name: bracket });
  }
} finally {
  lines.close();
  server.stdin.end();
}
