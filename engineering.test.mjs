import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdirSync, mkdtempSync, readdirSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import test from 'node:test';
import { fileURLToPath } from 'node:url';

const script = fileURLToPath(new URL('./server.mjs', import.meta.url));
const model = 'plate';
const edit = { feature_id: 40, dimension_id: 2, value_mm: 80 };
const pattern = { model, seed_feature_id: 80, datum_plane_id: 2, spacing_mm: 10, count: 3 };

function rejects(calls, expected, version) {
  const session = mkdtempSync(join(tmpdir(), 'creo2-check-'));
  try {
    const queue = join(session, 'queue');
    mkdirSync(queue);
    if (version) writeFileSync(join(session, 'ready.json'), JSON.stringify({ pid: process.pid,
      bridge_version: version, protocol: 9, epoch: '2'.repeat(32) }));
    const input = calls.map(([name, args], id) => JSON.stringify({ jsonrpc: '2.0', id, method: 'tools/call',
      params: { name, arguments: args } })).join('\n') + '\n';
    const output = execFileSync(process.execPath, [script, '--session', session], { input, encoding: 'utf8',
      env: { ...process.env, CREO2_DESKTOP_READ: '0' }, windowsHide: true, timeout: 5000 });
    const replies = output.trim().split(/\r?\n/).map(line => JSON.parse(line));
    assert.equal(replies.length, calls.length);
    for (const { id, result } of replies) {
      assert.equal(result.isError, true, calls[id][0]);
      assert.match(JSON.parse(result.content[0].text).message, expected, calls[id][0]);
    }
    assert.deepEqual(readdirSync(queue), []);
  } finally {
    rmSync(session, { recursive: true, force: true });
  }
}

test('editing rejects ambiguous or stale dimension selectors before reaching Creo', () => {
  const changes = [[], [edit, edit], Array(25).fill(edit), [{ ...edit, value_deg: 25 }],
    [{ ...edit, dimension_symbol: 'd2' }], [{ ...edit, expected_value: '10' }], [{ ...edit, extra: true }],
    [{ ...edit, value_mm: -30 }], [{ feature_id: 40, dimension_symbol: 'bad\nname', value_deg: 40 }]];
  rejects(changes.map(items => ['creo_redefine_features', { model, changes: items }]), /changes|exactly one|duplicate|dimension/i);
});

test('invalid second directions, oversized grids, sketch ratios and copy names are refused', () => {
  const second = { second_count: 5, second_spacing_mm: -8, second_datum_plane_id: 6 };
  rejects([...[{ spacing_mm: 0 }, { spacing_mm: 1e-8 }, { second_count: 2 }, { ...second, count: 22 },
    { ...second, second_datum_plane_id: 2 }].map(args => ['creo_linear_pattern', { ...pattern, ...args }]),
  ['creo_copy_part', { model, new_name: 'PLATE' }], ['creo_set_sketch_ratio', { model, sketch_id: 3, height_per_width: -1 }],
  ['creo_ring_sketch', { model, inner_diameter_mm: 12, outer_diameter_mm: 12 }],
  ['creo_feature_state', { model, feature_id: 2, action: 'delete' }], ['creo_thicken', { model, quilt_id: 2, thickness_mm: 0 }]],
  /spacing|second|pattern|different|height|diameter|action|thickness/i);
});

test('new editing operations and nondefault surface directions stop at a 2.0 bridge', () => {
  rejects([['creo_redefine_features', { model, changes: [edit] }], ['creo_copy_part', { model, new_name: 'second' }],
    ['creo_thicken', { model, quilt_id: 5, thickness_mm: 2 }], ['creo_mirror_quilt', { model, quilt_id: 4, datum_plane_id: 3 }],
    ['creo_linear_pattern', pattern], ['creo_sketch_constraints', { model, sketch_id: 40 }], ['creo_sheet_metal_info', { model }],
    ['creo_flip_extrusion', { model, feature_id: 5 }], ['creo_extrude_surface', { model, sketch_id: 4, depth_mm: 1, direction: '-z' }],
    ['creo_set_sketch_ratio', { model, sketch_id: 4, height_per_width: 0.5 }],
    ['creo_ring_sketch', { model, outer_diameter_mm: 8, inner_diameter_mm: 5 }],
    ['creo_feature_state', { model, feature_id: 5, action: 'resume' }]], /2\.1\.0/, '2.0.0');
});
