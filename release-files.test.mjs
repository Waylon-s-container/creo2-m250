import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { link, mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { basename, join } from 'node:path';
import test from 'node:test';
import { inflateRawSync } from 'node:zlib';
import { compareSnapshots, createRelease, writeBom, writeRelease, writeSnapshot } from './release-files.mjs';
import { writeZip } from './zip.mjs';

async function temporarySession(context) {
  const session = await mkdtemp(join(tmpdir(), 'creo2-release-'));
  context.after(() => rm(session, { recursive: true, force: true }));
  return session;
}

function unzip(bytes) {
  const end = bytes.length - 22;
  assert.equal(bytes.readUInt32LE(end), 0x06054b50);
  let offset = bytes.readUInt32LE(end + 16);
  const files = new Map();
  while (offset < end) {
    assert.equal(bytes.readUInt32LE(offset), 0x02014b50);
    assert.equal(bytes.readUInt16LE(offset + 8) & 0x0800, 0x0800);
    const start = bytes.readUInt32LE(offset + 42);
    assert.equal(bytes.readUInt32LE(start), 0x04034b50);
    const length = bytes.readUInt16LE(offset + 28);
    const name = bytes.toString('utf8', offset + 46, offset + 46 + length);
    assert.equal(bytes.toString('utf8', start + 30, start + 30 + length), name);
    const data = start + 30 + length + bytes.readUInt16LE(start + 28);
    const compressed = bytes.subarray(data, data + bytes.readUInt32LE(offset + 20));
    const unpacked = inflateRawSync(compressed);
    assert.equal(unpacked.length, bytes.readUInt32LE(offset + 24));
    files.set(name, unpacked);
    offset += 46 + length + bytes.readUInt16LE(offset + 30) + bytes.readUInt16LE(offset + 32);
  }
  assert.equal(offset, end);
  assert.equal(files.size, bytes.readUInt16LE(end + 10));
  return files;
}

const part = { model: '3号-底板', model_type: 'part', part_type: 'solid', volume_mm3: 120,
  features: [{ id: 41, name: '孔', type: 'hole', status: 0, dimensions: [
    { id: 12, symbol: 'd12', value: 4.5, unit: 'mm' }, { id: 13, symbol: 'd13', value: 7, unit: 'mm' },
  ] }] };
const assembly = { model: '总装-AB', model_type: 'assembly', complete: true, occurrences: [40, 43].map((id, index) => ({
  model: part.model, model_type: 'part', path: [id, 23], feature_status: 0, status: 'active', available: true,
  position: [[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 1, 0], [index * 30, -6.2, 0, 1]],
  mass_kg: 0.12, density_status: 'assigned', centroid_mm: [2, 4, 6],
})) };
const bom = { ...assembly, items: [{ model: part.model, model_type: 'part', quantity: 2, available_quantity: 2 }] };

test('isolated BOM exports preserve Chinese, instance paths and numeric cells without spreadsheet formulas', async context => {
  const session = await temporarySession(context);
  const unsafe = ' \t=SUM(1,2)"<&';
  const incomplete = { ...bom, complete: false, items: [...bom.items,
    { model: unsafe, model_type: 'part', quantity: 1, available_quantity: 0 }],
    occurrences: [...bom.occurrences, { model: unsafe, model_type: 'part', path: [90], status: 5, available: false }] };
  const [first, second] = await Promise.all([writeBom(session, incomplete), writeBom(session, bom)]);
  assert.notEqual(first.directory, second.directory);
  assert.equal(first.complete, false);
  assert.equal(first.item_count, 2);
  assert.equal(first.occurrence_count, 3);
  assert.deepEqual(JSON.parse(await readFile(first.json_path, 'utf8')), incomplete);
  const csv = await readFile(first.csv_path, 'utf8');
  assert.match(csv, /^\uFEFF.*不完整/);
  assert.match(csv, /"' \t=SUM\(1,2\)""<&"/);
  const instances = await readFile(first.instances_csv_path, 'utf8');
  assert.match(instances, /43\/23.*30,-6.2,0,0.12,"assigned",2,4,6/);
  assert.match(instances, /抑制/);
  const archive = unzip(await readFile(first.xlsx_path));
  assert.match(archive.get('xl/workbook.xml').toString(), /物料汇总.*实例明细/);
  const sheet = archive.get('xl/worksheets/sheet1.xml').toString();
  assert.match(sheet, /<v>2<\/v>/);
  assert.match(sheet, /inlineStr.*=SUM\(1,2\)&quot;&lt;&amp;/);
  assert.doesNotMatch(sheet, /<f[ >]/);
  assert.match(archive.get('xl/worksheets/sheet2.xml').toString(), /40\/23.*43\/23/);
});

test('BOM tables only show kg for assigned densities, preserving raw values and centroid data in the release', async context => {
  const session = await temporarySession(context);
  const states = ['possible_default', 'assembly_unverified', 'unverified', 'unassigned', 'invalid', null, 'assigned'];
  const occurrences = states.map((density_status, index) => ({ ...bom.occurrences[0], path: [index + 1],
    density_status, mass_kg: density_status === 'assigned' ? 0.75 : 81964245 }));
  const source = { ...bom, occurrences };
  const batch = await createRelease(session);
  const result = await writeRelease(session, { ...batch, snapshot: { ...assembly, occurrences }, bom: source, version: '2.2.0' });
  const release = unzip(await readFile(result.zip_path));
  const csv = release.get('instances.csv').toString();
  const sheet = unzip(release.get('bom.xlsx')).get('xl/worksheets/sheet2.xml').toString();
  for (const table of [csv, sheet]) {
    assert.match(table, /已指定密度/);
    assert.doesNotMatch(table, /81964245/);
    assert.match(table, /0\.75/);
    for (const state of states.filter(Boolean)) assert.ok(table.includes(state));
  }
  assert.match(csv, /,"","possible_default",2,4,6/);
  assert.match(sheet, /possible_default.*<v>2<\/v>.*<v>4<\/v>.*<v>6<\/v>/);
  assert.deepEqual(JSON.parse(release.get('bom.json')).occurrences, occurrences);
  assert.deepEqual(JSON.parse(release.get('snapshot.json')).occurrences, occurrences);
});

test('part snapshots compare dimensions by ID and ignore labels, transient state and list order', async context => {
  const session = await temporarySession(context);
  const first = await writeSnapshot(session, { ...part, label: '<script>alert(1)</script>' });
  const edited = structuredClone(part);
  edited.features[0].dimensions.reverse();
  edited.modified = true;
  const reordered = await writeSnapshot(session, edited);
  assert.equal((await compareSnapshots(session, first.snapshot_id, reordered.snapshot_id)).change_count, 0);
  edited.features[0].dimensions[0].value = 8;
  edited.features[0].dimensions.pop();
  edited.features.push({ id: 52, name: '折弯', dimensions: [{ id: 13, value: 1 }] });
  const last = await writeSnapshot(session, edited);
  const result = await compareSnapshots(session, first.snapshot_id, last.snapshot_id);
  assert.deepEqual(result.counts, { modified: 1, removed: 1, added: 1 });
  const change = result.changes.find(item => item.change === 'modified');
  assert.equal(change.feature_id, 41);
  assert.equal(change.dimension_id, 13);
  assert.deepEqual(change.before, { value: 7 });
  assert.deepEqual(change.after, { value: 8 });
  const html = await readFile(result.html_path, 'utf8');
  assert.doesNotMatch(html, /<script/);
  assert.match(html, /&lt;script&gt;/);
  assert.match(html, /41 \/ 13/);
  assert.match(html, /<summary>d13.*7 mm → 8 mm<\/summary>/);
  assert.match(html, /<summary>d12.*4\.5 mm<\/summary>/);
  assert.match(html, /<summary>折弯<\/summary>/);
  assert.doesNotMatch(html, /<details open/);
  assert.match(html, /&quot;value&quot;: 8/);
  assert.deepEqual(JSON.parse(await readFile(result.json_path, 'utf8')).changes, result.changes);
});

test('diff summaries describe pattern roles, counts and escaped feature names while retaining folded JSON', async context => {
  const session = await temporarySession(context);
  const first = await writeSnapshot(session, part);
  const current = structuredClone(part);
  Object.assign(current.features[0], { pattern_role: 'seed', pattern_id: 108, seed_feature_id: 41 });
  current.features.push({ id: 108, type: 'pattern', pattern_role: 'header', pattern_count: 6, seed_feature_id: 41 },
    { id: 109, type: 'hole', pattern_role: 'member', pattern_id: 108, name: '</summary><img src=x>' });
  const next = await writeSnapshot(session, current);
  const diff = await compareSnapshots(session, first.snapshot_id, next.snapshot_id);
  const html = await readFile(diff.html_path, 'utf8');
  assert.match(html, /阵列 108 的种子/);
  assert.match(html, /种子特征 41.*6 个实例/);
  assert.match(html, /阵列 108 的成员/);
  assert.match(html, /&lt;img src=x&gt;/);
  assert.doesNotMatch(html, /<img/);
  assert.equal((html.match(/<details><summary>/g) ?? []).length, 3);
});

test('mismatched explicit mass options require fresh snapshots with the same setting', async context => {
  const session = await temporarySession(context);
  const first = await writeSnapshot(session, { ...part, include_mass: true });
  const next = await writeSnapshot(session, { ...part, include_mass: false });
  const legacy = await writeSnapshot(session, part);
  for (const ids of [[first.snapshot_id, next.snapshot_id], [next.snapshot_id, first.snapshot_id]]) {
    await assert.rejects(compareSnapshots(session, ...ids), /include_mass.*重新/);
  }
  assert.equal((await compareSnapshots(session, legacy.snapshot_id, first.snapshot_id)).change_count, 0);
});

test('assembly snapshots distinguish repeated part paths, incomplete coverage and full output beyond 100 changes', async context => {
  const session = await temporarySession(context);
  const first = await writeSnapshot(session, assembly);
  const edited = structuredClone(assembly);
  edited.complete = false;
  edited.occurrences.reverse();
  edited.occurrences[0].position[3][1] = -20;
  edited.occurrences.push(...Array.from({ length: 100 }, (_, index) => ({ model: 'A', path: [100 + index] })));
  const last = await writeSnapshot(session, edited);
  const result = await compareSnapshots(session, first.snapshot_id, last.snapshot_id);
  assert.equal(result.truncated, true);
  assert.equal(result.complete, false);
  const html = await readFile(result.html_path, 'utf8');
  assert.match(html, /不完整/);
  assert.match(html, /<summary>3号-底板.*\(30, -6\.2, 0\) → \(30, -20, 0\) mm/);
  assert.match(html, /<summary>A<\/summary>/);
  assert.equal(result.changes.length, 100);
  assert.equal(result.change_count, 101);
  assert.equal(JSON.parse(await readFile(result.json_path, 'utf8')).changes.length, 101);
  assert.deepEqual(result.changes[0].path, [43, 23]);
  assert.deepEqual(result.changes[0].fields, ['position']);
  assert.equal(result.changes[0].after.position[3][1], -20);
});

test('a direct assembly component has one diff even when the inspection repeats its placement', async context => {
  const session = await temporarySession(context);
  const occurrence = { ...structuredClone(assembly.occurrences[0]), path: [44] };
  const direct = { id: 44, type: 'component', position: occurrence.position, fixed: true, constraint_count: 1 };
  const data = { ...assembly, occurrences: [occurrence], features: [direct] };
  const first = await writeSnapshot(session, data);
  occurrence.position[3][0] = 20;
  direct.fixed = false;
  const next = await writeSnapshot(session, data);
  const result = await compareSnapshots(session, first.snapshot_id, next.snapshot_id);
  assert.equal(result.change_count, 1);
  assert.equal(result.changes[0].kind, 'component');
  assert.deepEqual(result.changes[0].fields.sort(), ['fixed', 'position']);
});

test('new occurrences show their root coordinates and a rotation without movement is identified', async context => {
  const session = await temporarySession(context);
  const first = await writeSnapshot(session, assembly);
  const edited = structuredClone(assembly);
  edited.occurrences[0].position[0] = [0, 1, 0, 0];
  edited.occurrences[0].position[1] = [-1, 0, 0, 0];
  const sleeve = structuredClone(assembly.occurrences[0]);
  Object.assign(sleeve, { path: [46], model: 'AGENT-SLEEVE-22' });
  sleeve.position[3] = [-36, -22, 12, 1];
  edited.occurrences.push(sleeve);
  const second = await writeSnapshot(session, edited);
  const diff = await compareSnapshots(session, first.snapshot_id, second.snapshot_id);
  const html = await readFile(diff.html_path, 'utf8');
  assert.match(html, /<summary>AGENT-SLEEVE-22.*\(-36, -22, 12\) mm/);
  assert.match(html, /<summary>3号-底板.*方向改变/);
});

test('release ZIP contains only this batch, verified file hashes, BOM, operations and reusable snapshot', async context => {
  const session = await temporarySession(context);
  const batch = await createRelease(session);
  const files = ['unit.stp', 'unit.igs', 'unit.stl', '视图.drw.1', 'view.pdf', 'unit.asm.1', 'base.prt.1']
    .map(name => join(batch.directory, name));
  for (const path of files) await writeFile(path, basename(path).repeat(10000));
  await writeFile(join(batch.directory, 'ignored.stp'), 'other');
  const operations = [{ format: 'step' }, { format: 'drawing', pdf: 'view.pdf', view_count: 3, dimension_count: 0 }];
  const published = await writeRelease(session, { ...batch, files, bom, snapshot: assembly, operations, version: '2.2.0' });
  const archive = unzip(await readFile(published.zip_path));
  const manifest = JSON.parse(archive.get('manifest.json'));
  assert.deepEqual(manifest.files, published.files);
  assert.equal(manifest.snapshot_id, published.snapshot_id);
  assert.deepEqual(JSON.parse(archive.get('operations.json')), operations);
  assert.deepEqual(JSON.parse(archive.get('bom.json')), bom);
  assert.equal(archive.has('ignored.stp'), false);
  assert.ok(archive.has('视图.drw.1'));
  assert.ok(unzip(archive.get('bom.xlsx')).has('xl/worksheets/sheet2.xml'));
  assert.equal(archive.size, published.files.length + 1);
  for (const file of manifest.files) {
    const data = archive.get(file.name);
    assert.equal(data.length, file.bytes);
    assert.equal(file.sha256, createHash('sha256').update(data).digest('hex'));
  }
  assert.doesNotMatch(archive.get('summary.html').toString(), /undefined|NaN/);
  assert.match(archive.get('summary.html').toString(), /视图 3 个.*外形尺寸 0 个/);
  const next = await writeSnapshot(session, assembly);
  assert.equal((await compareSnapshots(session, published.snapshot_id, next.snapshot_id)).change_count, 0);
});

test('release summary preserves the drawing and flags optional PDF and title failures', async context => {
  const session = await temporarySession(context);
  const batch = await createRelease(session);
  const drawing = join(batch.directory, 'valve.drw.1');
  await writeFile(drawing, 'test drawing');
  const operations = [{ format: 'drawing', view_count: 3, dimension_count: 2, title_error: -2, pdf_error: -3 }];
  const result = await writeRelease(session, { ...batch, snapshot: part, files: [drawing], operations, version: '2.2.0' });
  const html = await readFile(result.html_path, 'utf8');
  assert.match(html, /PDF.*-3/);
  assert.match(html, /图签.*-2/);
  assert.match(html, /外形尺寸 2 个/);
  assert.match(html, /valve\.drw\.1/);
  assert.doesNotMatch(html, /href="[^"]+\.pdf"/);
});

test('reject invalid IDs, mixed models, incomplete pages and unsafe or unrelated release entries', async context => {
  const session = await temporarySession(context);
  const first = await writeSnapshot(session, part);
  const second = await writeSnapshot(session, assembly);
  await assert.rejects(compareSnapshots(session, '../other', second.snapshot_id), /Invalid/);
  await assert.rejects(compareSnapshots(session, first.snapshot_id, second.snapshot_id), /same model/);
  await assert.rejects(writeSnapshot(session, { ...assembly, next_offset: 2 }), /all assembly/);
  const batch = await createRelease(session);
  const args = { ...batch, snapshot: part, version: '2.2.0' };
  await assert.rejects(writeRelease(session, { ...args, bom }), /same assembly/);
  const outside = join(session, 'other.stp');
  await writeFile(outside, 'unrelated');
  for (const file of [outside, '../other.stp', join(batch.directory, 'another.exe'), join(batch.directory, 'manifest.json')]) {
    await assert.rejects(writeRelease(session, { ...args, files: [file] }), /supported file/);
  }
  const alias = join(batch.directory, 'linked.stp');
  await link(outside, alias);
  await assert.rejects(writeRelease(session, { ...args, files: [alias] }), /linked/);
  await assert.rejects(readFile(join(batch.directory, 'release.zip')), { code: 'ENOENT' });
  const path = join(session, 'unsafe.zip');
  for (const name of ['../part', '/unit', 'a\\b', 'C:unit']) {
    await assert.rejects(writeZip(path, [{ name, data: 'unsafe' }]), /Invalid/);
  }
});
