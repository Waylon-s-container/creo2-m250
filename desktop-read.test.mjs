import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { copyFileSync, mkdirSync, mkdtempSync, readdirSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import test from 'node:test';
import { fileURLToPath } from 'node:url';

const assembly = 'ASM-DEMO-C-123';
const coreReads = [['creo_status', {}], ['creo_assembly_inspect', { assembly }], ['creo_assembly_bom', { assembly }]];
const model = '3号-舱板_01';
const instance = { assembly: '总装-01', component_path: [11, 24] };
const pair = { assembly, first_path: [11, 24], second_path: [12, 24] };
const scans = [['creo_minimum_distance', pair], ['creo_assembly_clearance', { assembly, threshold_mm: 3 }],
  ['creo_keepout_check', { assembly: instance.assembly, keepout_path: [7], under_path: [9], threshold_mm: 0 }]];
const reads = [...coreReads, ['creo_inspect', { model }], ['creo_geometry', { model, include_edges: true }],
  ['creo_assembly_geometry', instance], ['creo_assembly_get_constraints', { assembly, component_id: 15 }],
  ['creo_assembly_interference', { assembly }], ['creo_model_parameters', { model }],
  ['creo_model_parameters', { model: assembly, model_type: 'assembly', component_path: [19] }],
  ['creo_assembly_tree', { assembly, offset: 1, limit: 10, include_bounds: true, include_mass: true }],
  ['creo_component_search', { assembly, query: '支架', model_type: 'part', status: 'active' }],
  ['creo_component_search', { assembly, parameter_name: 'DESCRIPTION', parameter_value: '遥感 载荷' }],
  ['creo_component_search', { assembly, parameter_name: 'MODELED_BY', parameter_value: '' }],
  ['creo_component_transform', instance], ['creo_component_coordinates', instance],
  ['creo_component_bounds', instance], ['creo_component_mass_properties', instance],
  ['creo_assembly_mass_properties', { assembly }], ['creo_part_mass_properties', { model }], ...scans,
  ['creo_sketch_constraints', { model, sketch_id: 16 }], ['creo_sheet_metal_info', { model }]];
const writes = [['creo_save_assembly', { assembly }], ['creo_new_part', { name: 'P-DEMO' }],
  ['creo_focus_pair', pair], ...scans.map(([name, args]) => [name, { ...args, assembly, screenshot: true }]),
  ['creo_view_focus', { model: 'plate', mode: 'feature', feature_id: 15 }]];
const stale = { pid: 2_147_483_647, protocol: 8, epoch: 'a'.repeat(32) };
const missingReader = /creo2_reader\.exe/i;
const server = fileURLToPath(new URL('./server.mjs', import.meta.url));

function send(script, session, calls, timeout, disabled = false) {
  const env = { ...process.env };
  if (disabled) env.CREO2_DESKTOP_READ = '0';
  else delete env.CREO2_DESKTOP_READ;
  const input = calls.map(([name, args], id) => JSON.stringify({
    jsonrpc: '2.0', id, method: 'tools/call', params: { name, arguments: args },
  })).join('\n') + '\n';
  const output = execFileSync(process.execPath, [script, '--session', session], {
    env, input, encoding: 'utf8', timeout, windowsHide: true, maxBuffer: 2 * 1024 * 1024,
  });
  const lines = output.trim().split(/\r?\n/);
  assert.equal(lines.length, calls.length);
  return lines.map((line, index) => {
    const { id, result } = JSON.parse(line);
    assert.equal(id, index);
    return { data: JSON.parse(result.content[0].text), isError: Boolean(result.isError) };
  });
}

function checkRouting(ready, calls, expected, disabled = false) {
  const directory = mkdtempSync(join(tmpdir(), 'creo2-read-'));
  try {
    const isolated = join(directory, 'server.mjs');
    copyFileSync(server, isolated);
    for (const module of ['release-files.mjs', 'zip.mjs']) copyFileSync(new URL(module, import.meta.url), join(directory, module));
    const session = join(directory, 'session');
    const queue = join(session, 'queue');
    mkdirSync(queue, { recursive: true });
    if (ready !== undefined) writeFileSync(join(session, 'ready.json'), ready);
    const replies = send(isolated, session, calls, 5000, disabled);
    assert.deepEqual(readdirSync(queue), []);
    replies.forEach(({ data, isError }, index) => {
      if (calls[index][0] === 'creo_status') assert.equal(data.connected, false);
      else assert.equal(isError, true);
      assert.match(data.message, expected);
      if (expected !== missingReader) assert.doesNotMatch(data.message, missingReader);
    });
  } finally {
    rmSync(directory, { recursive: true, force: true });
  }
}

for (const [label, ready] of [
  ['missing', undefined],
  ['stale protocol 8', JSON.stringify(stale)],
  ['stale protocol 9', JSON.stringify({ ...stale, protocol: 9 })],
]) {
  test(`${label} bridge routes only allowed reads to the desktop reader`, () => {
    checkRouting(ready, reads, missingReader);
    checkRouting(ready, reads, /not running|unavailable|not connected/i, true);
    checkRouting(ready, writes, /not running|unavailable|read.only|dedicated/i);
  });
}

test('desktop mode only allows publication of model data and BOM reports', () => {
  const requests = [['creo_model_snapshot', { model }], ['creo_model_snapshot', { model: assembly, model_type: 'assembly' }],
    ['creo_export_bom', { assembly }], ['creo_inspect', { model, include_mass: false }]];
  checkRouting(undefined, requests, missingReader);
  checkRouting(undefined, ['creo_export_model', 'creo_create_drawing', 'creo_release_package'].map(name => [name, { model: 'plate' }]), /dedicated/i);
});

test('malformed session data and live incompatible bridges block desktop reads', () => {
  checkRouting('{', reads, /not valid JSON|malformed|invalid/i);
  checkRouting(JSON.stringify({ ...stale, epoch: 'invalid' }), reads, /incompatible|invalid/i);
  checkRouting(JSON.stringify({ ...stale, pid: process.pid }), reads, /incompatible/i);
});

test('a live pre-hyphen bridge cannot receive a hyphenated model request', () => {
  const legacy = { ...stale, pid: process.pid, protocol: 9, bridge_version: '1.7.1' };
  const insert = ['creo_assembly_add_component', { assembly: 'fixture', component: 'P-DEMO' }];
  checkRouting(JSON.stringify(legacy), [...coreReads.slice(1), ...writes.slice(0, 2), insert], /1\.7\.2/);
});

test('legacy bridges do not receive unsupported requests, even with a valid epoch', () => {
  const legacy = { ...stale, pid: process.pid, protocol: 9, bridge_version: '1.7.2' };
  checkRouting(JSON.stringify(legacy), [reads[3], ['creo_assembly_tree', { assembly }], writes.at(-1)], /1\.9\.0/);
  for (const bridge_version of ['1.7.2', '1.9.0']) {
    checkRouting(JSON.stringify({ ...legacy, bridge_version }), [...scans, ...writes.slice(2, -1)], /2\.0\.0/);
  }
});

test('clearance rejects invalid paths, duplicate exclusions and illegal view requests before dispatch', () => {
  const excluded = { first_path: [7], second_path: [3, 7] };
  const reversed = { first_path: excluded.second_path, second_path: excluded.first_path };
  checkRouting(undefined, [
    ['creo_minimum_distance', { ...pair, second_path: pair.first_path }],
    ['creo_focus_pair', { ...pair, first_path: pair.second_path }],
    ['creo_minimum_distance', { ...pair, assembly: instance.assembly, screenshot: true }],
    ['creo_assembly_clearance', { assembly, threshold_mm: 1, exclude_pairs: [excluded, reversed] }],
    ['creo_keepout_check', { assembly, threshold_mm: 0, keepout_path: [1], exclude_pairs: Array(17).fill(excluded) }],
    ['creo_assembly_clearance', { assembly, threshold_mm: 1, screenshot_path: 'custom.jpg' }],
    ['creo_focus_pair', { ...pair, report: 'yes' }],
  ], /first_path|assembly|exclude_pairs|screenshot_path|report/i);
});

test('read-only name rules do not expand file or editing permissions', () => {
  const invalid = [
    ['creo_open_part', { name: model }], ['creo_new_assembly', { name: '123' }],
    ['creo_save_part', { model }], ['creo_inspect', { model: '3号/支架' }],
    ['creo_assembly_bom', { assembly: '星体.asm.1' }], ['creo_inspect', { model: '1'.repeat(32) }],
    ['creo_geometry', { model: '舱板\t01' }], ['creo_assembly_tree', { assembly: 'nul' }],
  ];
  checkRouting(undefined, invalid, /name|reserved/i);
});

test('invalid paths, pagination and camera targets fail before any connection', () => {
  checkRouting(undefined, [
    ['creo_component_transform', { assembly, component_path: [] }],
    ['creo_component_bounds', { assembly, component_path: [0] }],
    ['creo_model_parameters', { model, component_path: [3] }],
    ['creo_assembly_tree', { assembly, limit: 101 }], ['creo_component_search', { assembly, offset: -1 }],
    ['creo_component_search', { assembly, query: '../invalid' }],
    ['creo_component_search', { assembly, parameter_value: 'missing-key' }],
    ['creo_component_search', { assembly, parameter_name: 'A/B' }],
    ['creo_component_search', { assembly, parameter_name: 'X', parameter_value: 'A\tB' }],
    ['creo_view_focus', { model: 'plate', mode: 'feature' }],
    ['creo_view_focus', { model: 'plate', mode: 'fit', feature_id: 21 }],
  ], /component_path|limit|offset|query|feature_id|parameter_name|parameter_value/i);
});

const loaded = process.env.CREO2_READ_ASSEMBLY;
test('desktop assembly inspection matches root BOM paths', { skip: !loaded }, () => {
  const directory = mkdtempSync(join(tmpdir(), 'creo2-loaded-'));
  try {
    writeFileSync(join(directory, 'ready.json'), JSON.stringify(stale));
    const calls = coreReads.map(([tool]) => [tool, tool === 'creo_status' ? {} : { assembly: loaded }]);
    const [status, tree, bom] = send(server, directory, calls, 150_000).map(({ data, isError }) => {
      assert.ok(data.ok && !isError, data.message);
      assert.equal(data.mode, 'desktop_read_only');
      assert.equal(data.read_only, true);
      return data;
    });
    assert.equal(status.connected, true);
    assert.deepEqual(new Set(status.available_tools), new Set([...reads.map(([tool]) => tool),
      'creo_export_bom', 'creo_model_snapshot', 'creo_compare_snapshots']));
    assert.equal(tree.model, loaded.toLowerCase());
    assert.equal(bom.model, tree.model);
    const direct = bom.occurrences.filter(item => item.path.length === 1);
    assert.deepEqual(tree.features.map(item => item.id), direct.map(item => item.path[0]));
    for (const feature of tree.features) {
      if (!feature.position) continue;
      assert.equal(feature.position.length, 4);
      assert.ok(feature.position.every(row => row.length === 4 && row.every(Number.isFinite)));
    }
    console.log({ components: direct.length, items: bom.items.length, occurrences: bom.occurrences.length,
      complete: bom.complete });
  } finally {
    rmSync(directory, { recursive: true, force: true });
  }
});
