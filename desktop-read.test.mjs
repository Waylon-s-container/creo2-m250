import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { copyFileSync, mkdirSync, mkdtempSync, readdirSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import test from 'node:test';
import { fileURLToPath } from 'node:url';

const assembly = 'ASM-DEMO-C-123';
const reads = [['creo_status', {}], ['creo_assembly_inspect', { assembly }], ['creo_assembly_bom', { assembly }]];
const writes = [['creo_save_assembly', { assembly }], ['creo_new_part', { name: 'P-DEMO' }]];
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

test('malformed session data and live incompatible bridges block desktop reads', () => {
  checkRouting('{', reads, /not valid JSON|malformed|invalid/i);
  checkRouting(JSON.stringify({ ...stale, epoch: 'invalid' }), reads, /incompatible|invalid/i);
  checkRouting(JSON.stringify({ ...stale, pid: process.pid }), reads, /incompatible/i);
});

test('a live pre-hyphen bridge cannot receive a hyphenated model request', () => {
  const legacy = { ...stale, pid: process.pid, protocol: 9, bridge_version: '1.7.1' };
  const insert = ['creo_assembly_add_component', { assembly: 'fixture', component: 'P-DEMO' }];
  checkRouting(JSON.stringify(legacy), [...reads.slice(1), ...writes, insert], /1\.7\.2/);
});

const loaded = process.env.CREO2_READ_ASSEMBLY;
test('desktop assembly inspection matches root BOM paths', { skip: !loaded }, () => {
  const directory = mkdtempSync(join(tmpdir(), 'creo2-loaded-'));
  try {
    writeFileSync(join(directory, 'ready.json'), JSON.stringify(stale));
    const calls = reads.map(([tool]) => [tool, tool === 'creo_status' ? {} : { assembly: loaded }]);
    const [status, tree, bom] = send(server, directory, calls, 150_000).map(({ data, isError }) => {
      assert.ok(data.ok && !isError, data.message);
      assert.equal(data.mode, 'desktop_read_only');
      assert.equal(data.read_only, true);
      return data;
    });
    assert.equal(status.connected, true);
    assert.deepEqual(status.available_tools, calls.map(([tool]) => tool));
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
