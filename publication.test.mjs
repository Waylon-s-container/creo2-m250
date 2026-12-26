import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { existsSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, renameSync, rmSync, unlinkSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { createInterface } from 'node:readline';
import test from 'node:test';
import { fileURLToPath } from 'node:url';

const script = fileURLToPath(new URL('./server.mjs', import.meta.url));
const model = 'plate';
const releaseId = /^[a-f0-9]{24}$/;
const readJson = path => JSON.parse(readFileSync(path, 'utf8'));

function publicationBridge(context, version, respond) {
  const session = mkdtempSync(join(tmpdir(), 'creo2-publish-'));
  const queue = join(session, 'queue');
  const ready = { pid: process.pid, protocol: 9, epoch: 'a'.repeat(32), bridge_version: version };
  mkdirSync(queue);
  writeFileSync(join(session, 'ready.json'), JSON.stringify(ready));
  const child = spawn(process.execPath, [script, '--session', session], { windowsHide: true, timeout: 15000,
    stdio: ['pipe', 'pipe', 'inherit'], env: { ...process.env, CREO2_DESKTOP_READ: '0' } });
  const closed = once(child, 'close');
  const replies = createInterface({ input: child.stdout })[Symbol.asyncIterator]();
  const calls = [];
  let id = 0, fault;
  const timer = setInterval(() => {
    try {
      for (const file of readdirSync(queue).filter(name => name.endsWith('.req'))) {
        const request = join(queue, file);
        const [epoch, deadline, command, ...args] = readFileSync(request, 'ascii').trimEnd().split('\t');
        unlinkSync(request);
        assert.equal(epoch, ready.epoch);
        assert.ok(Number(deadline) > Date.now());
        calls.push([command, ...args]);
        const result = command === 'status' ? ready : { ...(version === '2.2.0' && { version_stamp: 'stamp-1' }),
          ...respond(command, args, session) };
        const path = request.slice(0, -4);
        writeFileSync(path + '.out', JSON.stringify({ ok: true, ...result }), { flag: 'wx' });
        renameSync(path + '.out', path + '.res');
      }
    } catch (error) {
      fault = error;
      clearInterval(timer);
      child.kill();
    }
  }, 10);
  context.after(async () => {
    child.stdin.end();
    try {
      const [code] = await closed;
      if (fault) throw fault;
      assert.equal(code, 0, JSON.stringify(calls));
      assert.deepEqual(readdirSync(queue), []);
    } finally {
      clearInterval(timer);
      rmSync(session, { recursive: true, force: true });
    }
  });
  async function call(name, args, expectedError) {
    child.stdin.write(JSON.stringify({ jsonrpc: '2.0', id: ++id, method: 'tools/call', params: { name, arguments: args } }) + '\n');
    const { value } = await replies.next();
    if (fault) throw fault;
    assert.ok(value, name);
    const response = JSON.parse(value);
    assert.equal(response.id, id);
    const data = JSON.parse(response.result.content[0].text);
    assert.equal(Boolean(response.result.isError), Boolean(expectedError), name + ' ' + JSON.stringify(data));
    assert.equal(data.ok, !expectedError);
    if (expectedError) assert.match([data.message, data.stage].join(' '), expectedError, name);
    return data;
  }
  return { call, calls, session };
}

function partRecord(value) {
  return { model, part_type: 'solid', volume_mm3: 100, features: [{ id: 45, type: 'hole', status: 0,
    dimensions: [{ id: 3, symbol: 'd3', value, unit: 'mm', driving: true }] }] };
}

function assemblyPage([assembly, offset, limit, , includeMass], changed = false) {
  const start = Number(offset), size = Number(limit);
  assert.ok(size >= 1 && size <= 100);
  const total = changed && start ? 102 : 101;
  const end = Math.min(start + size, total);
  const occurrences = Array.from({ length: end - start }, (_, index) => ({
    path: [start + index + 41], model, model_type: 'part', status: 'active', feature_status: 0, available: true,
    position: [[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 1, 0], [start + index, 0, 0, 1]],
    ...(includeMass === '1' && { mass_kg: 0.25, centroid_mm: [start + index, 0, 0] }),
  }));
  return { model: assembly, total, complete: true, occurrences, next_offset: end < total ? end : null };
}

function readAssembly(command, args) {
  if (command === 'assembly_tree') return assemblyPage(args);
  if (command === 'assembly_inspect') return { model: args[0], model_type: 'assembly', features:
    Array.from({ length: 101 }, (_, index) => ({ id: index + 41, type: 'component', model, model_type: 'part', placed: true })) };
  assert.equal(command, 'assembly_bom');
  return { model: args[0], complete: true, items: [{ model, model_type: 'part', quantity: 101, available_quantity: 101 }],
    occurrences: Array.from({ length: 101 }, (_, index) => ({ path: [index + 41], model, model_type: 'part', status: 0, available: true })) };
}

test('publishing validates arguments and disallows caller-supplied paths before dispatch', async context => {
  const { call, calls } = publicationBridge(context, '2.2.0', command => assert.fail(command));
  for (const [name, args, expected] of [
    ['creo_export_bom', { assembly: 'deck', include_mass: 1 }, /include_mass/i],
    ['creo_model_snapshot', { model, model_type: 'drawing' }, /model_type/i],
    ['creo_model_snapshot', { model, label: 'bad\nlabel' }, /label/i],
    ['creo_model_snapshot', { model, label: 'bad\u007f' }, /label/i],
    ['creo_model_snapshot', { model, label: '' }, /label/i],
    ['creo_model_snapshot', { model, label: 'a'.repeat(81) }, /label/i],
    ['creo_compare_snapshots', { before_id: '../file', after_id: '1'.repeat(24) }, /before_id|invalid/i],
    ['creo_compare_snapshots', { before_id: 'a'.repeat(24), after_id: 'b'.repeat(25) }, /after_id|invalid/i],
    ['creo_compare_snapshots', { before_id: 'a'.repeat(24), after_id: 'b'.repeat(24) + '\n' }, /after_id|invalid/i],
    ['creo_export_model', { model, format: 'pdf' }, /format/i],
    ['creo_create_drawing', { model, path: 'custom.drw' }, /path/i],
    ['creo_release_package', { model, release_id: 'c'.repeat(24) }, /release_id/i],
    ['creo_release_package', { model, label: 'bad\tlabel' }, /label/i],
    ['creo_release_package', { model, formats: [] }, /formats/i],
    ['creo_release_package', { model, formats: ['step', 'step'] }, /formats|duplicate|unique/i],
    ['creo_release_package', { model, formats: ['step', 'pdf'] }, /formats/i],
  ]) await call(name, args, expected);
  assert.deepEqual(calls, []);
});

test('2.1 blocks native deliveries but still supports read-only snapshots and local comparisons', async context => {
  let diameter = 4;
  const { call, calls, session } = publicationBridge(context, '2.1.0', (command, args) => {
    assert.equal(command, 'inspect');
    assert.deepEqual(args, [model]);
    return partRecord(diameter);
  });
  const status = await call('creo_status', {});
  assert.equal(status.upgrade_required, true);
  for (const name of ['creo_model_snapshot', 'creo_compare_snapshots', 'creo_export_bom', 'creo_redefine_features']) {
    assert.ok(status.available_tools.includes(name), name);
  }
  for (const name of ['creo_export_model', 'creo_create_drawing', 'creo_release_package']) {
    assert.ok(!status.available_tools.includes(name), name);
  }
  for (const [name, args] of [['creo_export_model', { model, format: 'step' }], ['creo_create_drawing', { model }],
    ['creo_release_package', { model }]]) await call(name, args, /2\.2\.0/);
  assert.ok(!calls.some(([command]) => command === 'deliver'));
  await call('creo_model_snapshot', { model }, /2\.2\.0/);
  const before = await call('creo_model_snapshot', { model, label: '改前', include_mass: true });
  assert.match(before.snapshot_id, releaseId);
  assert.equal(before.model_type, 'part');
  assert.equal(readJson(before.json_path).label, '改前');
  diameter = 7;
  const after = await call('creo_model_snapshot', { model, label: 'a'.repeat(80), include_mass: true });
  assert.notEqual(after.snapshot_id, before.snapshot_id);
  unlinkSync(join(session, 'ready.json'));
  const result = await call('creo_compare_snapshots', { before_id: before.snapshot_id, after_id: after.snapshot_id });
  assert.equal(result.change_count, 1);
  assert.equal(result.changes[0].dimension_id, 3);
  assert.deepEqual(result.changes[0].before, { value: 4 });
  assert.deepEqual(result.changes[0].after, { value: 7 });
});

test('BOM exports all pages without mass by default and supports an explicit opt-in on 2.1', async context => {
  const { call, calls } = publicationBridge(context, '2.1.0', readAssembly);
  for (const includeMass of [true, false]) {
    const start = calls.length;
    const result = await call('creo_export_bom', { assembly: 'DECK-1', ...(includeMass && { include_mass: true }) });
    const bom = readJson(result.json_path);
    assert.equal(result.occurrence_count, 101);
    assert.equal(bom.items[0].quantity, 101);
    assert.deepEqual(bom.occurrences.at(-1).path, [141]);
    assert.equal(bom.occurrences.at(-1).mass_kg, includeMass ? 0.25 : undefined);
    const pages = calls.slice(start).filter(([command]) => command === 'assembly_tree');
    assert.ok(pages.length >= 2);
    for (const page of pages) assert.equal(page[5], includeMass ? '1' : '0');
  }
});

test('a changing assembly total is rejected before a snapshot or BOM can be published', async context => {
  const { call, calls, session } = publicationBridge(context, '2.2.0', (command, args) =>
    command === 'assembly_tree' ? assemblyPage(args, true) : readAssembly(command, args));
  const assembly = 'deck-1';
  for (const [name, args] of [['creo_model_snapshot', { model: assembly, model_type: 'assembly' }], ['creo_export_bom', { assembly }]]) {
    const start = calls.length;
    await call(name, args, /changed|inconsistent|pagination|pages|retry/i);
    assert.ok(calls.slice(start).some(([command, , offset]) => command === 'assembly_tree' && Number(offset) > 0));
  }
  for (const directory of ['reports', 'snapshots']) {
    const path = join(session, directory);
    if (existsSync(path)) assert.deepEqual(readdirSync(path), []);
  }
});

test('a repeated occurrence across pages cannot silently replace a missing instance', async context => {
  const { call } = publicationBridge(context, '2.2.0', (command, args) => {
    const response = readAssembly(command, args);
    if (command === 'assembly_tree' && Number(args[1]) > 0) response.occurrences[0].path = [41];
    return response;
  });
  await call('creo_model_snapshot', { model: 'deck', model_type: 'assembly' }, /changed|inconsistent|duplicate|path|retry/i);
});

test('a missing first stamp and later stamped page cannot be merged', async context => {
  const { call } = publicationBridge(context, '2.2.0', (command, args) => {
    const response = readAssembly(command, args);
    if (command === 'assembly_tree' && args[1] === '0') response.version_stamp = undefined;
    return response;
  });
  await call('creo_model_snapshot', { model: 'deck', model_type: 'assembly' }, /changed|version|retry/i);
});

test('assembly pages with unchanged counts must still refer to one version and session', async context => {
  let restart = false;
  const { call, calls } = publicationBridge(context, '2.2.0', (command, args, session) => {
    const response = readAssembly(command, args);
    if (command === 'assembly_tree' && Number(args[1]) > 0) response.version_stamp = 'stamp-2';
    if (restart && command === 'assembly_tree') {
      const readyPath = join(session, 'ready.json');
      writeFileSync(readyPath, JSON.stringify({ ...readJson(readyPath), epoch: 'b'.repeat(32) }));
    }
    return response;
  });
  await call('creo_model_snapshot', { model: 'deck', model_type: 'assembly' }, /changed|version|retry/i);
  assert.ok(calls.some(([command, , offset]) => command === 'assembly_tree' && Number(offset) > 0));
  restart = true;
  const start = calls.length;
  await call('creo_export_bom', { assembly: 'deck' }, /session changed/i);
  assert.equal(calls.slice(start).filter(([command]) => command === 'assembly_tree').length, 1);
});

function simulateDelivery(command, args, session) {
  if (command === 'inspect') return partRecord(5);
  assert.equal(command, 'deliver');
  const [name, kind, format, id] = args;
  assert.match(id, releaseId);
  assert.equal(name, model);
  assert.equal(kind, 'part');
  const directory = join(session, 'releases', id);
  const extension = { native: 'prt.1', step: 'stp', iges: 'igs', stl: 'stl', drawing: 'drw.1' }[format];
  assert.ok(extension, format);
  const path = join(directory, name + '.' + extension);
  writeFileSync(path, 'test ' + format, { flag: 'wx' });
  if (format !== 'drawing') return { model: name, path, format };
  const pdf_path = join(directory, name + '.pdf');
  writeFileSync(join(directory, name + '.prt.1'), 'drawing reference', { flag: 'wx' });
  writeFileSync(pdf_path, 'test PDF', { flag: 'wx' });
  return { model: name, path, format, pdf_path, drawing_name: name, view_count: 3 };
}

test('individual exports use separate batches and a package shares one ID across default formats', async context => {
  const { call, calls } = publicationBridge(context, '2.2.0', simulateDelivery);
  const drawing = await call('creo_create_drawing', { model });
  assert.equal(drawing.view_count, 3);
  const solid = await call('creo_export_model', { model });
  assert.equal(solid.format, 'step');
  assert.match(solid.path, /\.stp$/i);
  const mesh = await call('creo_export_model', { model, format: 'stl' });
  assert.match(mesh.path, /\.stl$/i);
  const start = calls.length;
  const result = await call('creo_release_package', { model });
  assert.match(result.release_id, releaseId);
  const deliveries = calls.slice(start).filter(([command]) => command === 'deliver');
  assert.deepEqual(deliveries.map(fields => fields[3]).sort(), ['drawing', 'iges', 'step']);
  assert.ok(deliveries.every(fields => fields[4] === result.release_id));
  assert.equal(new Set(calls.filter(([command]) => command === 'deliver').map(fields => fields[4])).size, 4);
  const names = readJson(result.manifest_path).files.map(file => file.name);
  for (const suffix of ['prt.1', 'stp', 'igs', 'drw.1', 'pdf']) assert.ok(names.includes(model + '.' + suffix));
  assert.ok(!names.includes(model + '.stl'));
  assert.equal(readFileSync(result.zip_path).readUInt32LE(), 0x04034b50);
});

test('a native and STL package contains only the requested formats and retains the label', async context => {
  const { call, calls } = publicationBridge(context, '2.2.0', simulateDelivery);
  const result = await call('creo_release_package', { model, label: '加工件', formats: ['native', 'stl'] });
  const formats = calls.filter(([command]) => command === 'deliver').map(fields => fields[3]);
  assert.deepEqual(formats.sort(), ['native', 'stl']);
  assert.equal(readJson(join(result.directory, 'snapshot.json')).label, '加工件');
  const names = readJson(result.manifest_path).files.map(file => file.name);
  assert.ok(names.includes(model + '.prt.1'));
  assert.ok(names.includes(model + '.stl'));
});

test('a native assembly package requires its references and includes the complete BOM', async context => {
  let includeReference = false;
  const { call, session } = publicationBridge(context, '2.2.0', (command, args, root) => {
    if (command !== 'deliver') return readAssembly(command, args);
    const [name, kind, format, id] = args;
    assert.deepEqual([name, kind, format], ['deck-1', 'assembly', 'native']);
    assert.match(id, releaseId);
    const directory = join(root, 'releases', id);
    const path = join(directory, name + '.asm.1');
    writeFileSync(path, 'test assembly', { flag: 'wx' });
    if (includeReference) writeFileSync(join(directory, model + '.prt.1'), 'test reference', { flag: 'wx' });
    return { model: name, format, path };
  });
  const args = { model: 'DECK-1', model_type: 'assembly', formats: ['native'] };
  await call('creo_release_package', args, /missing native reference.*plate\.prt/i);
  includeReference = true;
  const result = await call('creo_release_package', args);
  assert.equal(result.complete, true);
  assert.equal(result.version_stamp, 'stamp-1');
  const names = readJson(result.manifest_path).files.map(file => file.name);
  for (const name of ['deck-1.asm.1', 'plate.prt.1', 'bom.xlsx', 'bom.csv', 'instances.csv', 'bom.json']) {
    assert.ok(names.includes(name), name);
  }
  const snapshot = readJson(join(session, 'snapshots', result.snapshot_id + '.json'));
  assert.equal(snapshot.occurrences.length, 101);
  assert.deepEqual(readJson(join(result.directory, 'bom.json')).occurrences, snapshot.occurrences);
});

test('final snapshot verification prevents packaging geometry different from the original inspection', async context => {
  let diameter = 5;
  const { call, calls, session } = publicationBridge(context, '2.2.0', (command, args, folder) => {
    if (command === 'inspect') return partRecord(diameter);
    diameter = 6;
    return simulateDelivery(command, args, folder);
  });
  await call('creo_release_package', { model, formats: ['step'] }, /model changed/i);
  assert.deepEqual(calls.map(([command]) => command), ['inspect', 'deliver', 'inspect']);
  assert.ok(!existsSync(join(session, 'releases', calls[1][4], 'release.zip')));
});

test('an export failure prevents a partial package from being published', async context => {
  const { call, calls, session } = publicationBridge(context, '2.2.0', (command, args, folder) => {
    if (command === 'deliver' && args[2] === 'stl') return { ok: false, code: -1, stage: 'export_stl' };
    return simulateDelivery(command, args, folder);
  });
  await call('creo_release_package', { model, formats: ['step', 'stl'] }, /export_stl|stl/i);
  const deliveries = calls.filter(([command]) => command === 'deliver');
  assert.deepEqual(deliveries.map(fields => fields[3]), ['step', 'stl']);
  const folder = join(session, 'releases', deliveries[0][4]);
  assert.ok(!existsSync(join(folder, 'manifest.json')));
  assert.ok(!existsSync(join(folder, 'release.zip')));
});
