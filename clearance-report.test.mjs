import assert from 'node:assert/strict';
import { mkdir, mkdtemp, readFile, readdir, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { basename, dirname, join } from 'node:path';
import test from 'node:test';
import { writeClearanceReport } from './clearance-report.mjs';

const pair = {
  first: { model: '侧板', path: [12, 81] }, second: { model: '侧板', path: [22, 81] },
  status: 'insufficient', distance_mm: 2.125, points_mm: [[0, -5, 11], [0, -5, 13.125]], volume_mm3: null,
};
const report = {
  model: '总装-02', check: 'assembly_clearance', threshold_mm: 3, complete: true,
  scope: { first_path: [12], second_path: [], exclude_pairs: [{ first_path: [12, 81], second_path: [9] }] },
  pair_count: 3, excluded_count: 1, screened_count: 2, measured_count: 1,
  counts: { interference: 0, contact_candidate: 0, insufficient: 1, pass: 2, failed: 0 }, pairs: [pair],
};

async function temporarySession(context) {
  const session = await mkdtemp(join(tmpdir(), 'creo2-report-'));
  context.after(() => rm(session, { recursive: true, force: true }));
  return session;
}

async function render(session, data) {
  const paths = await writeClearanceReport(session, data);
  for (const path of Object.values(paths)) assert.equal(dirname(path), join(session, 'reports'));
  assert.deepEqual(JSON.parse(await readFile(paths.json_path, 'utf8')), data);
  const html = await readFile(paths.html_path, 'utf8');
  assert.ok(html.includes(basename(paths.json_path)));
  assert.doesNotMatch(html, /undefined|NaN|<script/i);
  return html;
}

test('parallel reports keep unique files, root-frame points, instance paths and explicit exclusions', async context => {
  const session = await temporarySession(context);
  const [html] = await Promise.all([render(session, report), render(session, report)]);
  assert.equal((await readdir(join(session, 'reports'))).length, 4);
  for (const text of ['总装-02', '间隙不足', '12/81', '22/81', '2.125', '0, -5, 13.125', '包络', '排除', '@media print']) {
    assert.ok(html.includes(text), text);
  }
  assert.doesNotMatch(html, /<img/);
});

test('a failed measurement and screenshot are visible and untrusted fields are plain text', async context => {
  const session = await temporarySession(context);
  const failed = { ...pair, status: 'failed', code: -9, stage: '<stage>&', distance_mm: null, points_mm: null,
    first: { model: '<img src=x>', path: [10] } };
  const html = await render(session, { ...report, complete: false, model: '../<script>alert(1)</script>',
    counts: { ...report.counts, insufficient: 0, failed: 1 }, pairs: [failed], screenshot_error: '<error>' });
  for (const text of ['检查未完成', '计算失败', '-9', '&lt;stage&gt;&amp;', '&lt;img src=x&gt;', '&lt;error&gt;']) {
    assert.ok(html.includes(text), text);
  }
  assert.doesNotMatch(html, /<img|全部通过/);
});

test('empty and screened-only reports distinguish no coverage from safe exclusions', async context => {
  const session = await temporarySession(context);
  const screened = { ...report, pairs: [], measured_count: 0, pair_count: 2, counts: { ...report.counts, insufficient: 0 } };
  const html = await render(session, screened);
  assert.match(html, /全部通过/);
  assert.match(html, /包络/);
  const empty = await render(session, { ...screened, pair_count: 0, screened_count: 0, counts: { ...screened.counts, pass: 0 } });
  assert.match(empty, /没有可检查的零件对/);
  assert.doesNotMatch(empty, /全部通过/);
});

test('contact needs review even with a zero threshold and incomplete checks never pass', async context => {
  const session = await temporarySession(context);
  const contact = { ...pair, status: 'contact_candidate', distance_mm: 0, points_mm: null };
  const result = { ...report, check: 'minimum_distance', scope: { first_path: [12, 81], second_path: [22, 81] },
    threshold_mm: 0, pair_count: 1, screened_count: 0, excluded_count: 0, pairs: [contact],
    counts: { ...report.counts, insufficient: 0, pass: 0, contact_candidate: 1 } };
  const html = await render(session, result);
  assert.match(html, /需确认接触/);
  assert.match(html, /0 mm/);
  assert.doesNotMatch(html, /全部通过/);
  const incomplete = await render(session, { ...result, check: 'focus_pair', complete: false,
    counts: { ...result.counts, contact_candidate: 0, pass: 1 }, pairs: [{ ...pair, status: 'pass' }] });
  assert.match(incomplete, /检查未完成/);
  assert.doesNotMatch(incomplete, /全部通过/);
});

test('keep-out reports embed only a local JPEG and label the first successful pair', async context => {
  const session = await temporarySession(context);
  const folder = join(session, 'reports');
  await mkdir(folder);
  const jpeg = Buffer.from([0xff, 0xd8, 0xff, 0xdb, 0xff, 0xd9]);
  const path = join(folder, 'view.JPG');
  await writeFile(path, jpeg);
  const overlap = { ...pair, status: 'interference', distance_mm: 0, volume_mm3: 128, points_mm: null };
  const failed = { ...pair, first: { path: [42], model: '天线' }, status: 'failed', distance_mm: null, points_mm: null };
  const html = await render(session, { ...report, check: 'keepout_check', screenshot_path: path, complete: false,
    pairs: [failed, overlap], measured_count: 2, pair_count: 4,
    counts: { ...report.counts, insufficient: 0, interference: 1, failed: 1 } });
  assert.ok(html.includes('data:image/jpeg;base64,' + jpeg.toString('base64')));
  assert.match(html, /禁布实体/);
  assert.match(html, /穿透/);
  assert.match(html, /128/);
  assert.match(html, /<figcaption>[^<]*12\/81[^<]*22\/81<\/figcaption>/);
  assert.ok(!html.includes(session));
  for (const file of [join(session, 'other.jpg'), join(folder, 'image.svg'), join(folder, 'corrupt.jpg')]) {
    await writeFile(file, file.endsWith('corrupt.jpg') ? 'invalid' : jpeg);
    const invalid = await render(session, { ...report, screenshot_path: file });
    assert.match(invalid, /截图不可用/);
    assert.doesNotMatch(invalid, /<img/);
  }
});
