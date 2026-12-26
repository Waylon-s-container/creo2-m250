import { randomBytes } from 'node:crypto';
import { lstat, mkdir, open, writeFile } from 'node:fs/promises';
import { basename, dirname, isAbsolute, join, resolve } from 'node:path';
import { isDeepStrictEqual } from 'node:util';
import { writeZip } from './zip.mjs';

const makeId = () => randomBytes(12).toString('hex');
const json = value => JSON.stringify(value, null, 2) + '\n';
const write = (path, data) => writeFile(path, data, { flag: 'wx' });
const escape = value => String(value ?? '').replaceAll('&', '&amp;').replaceAll('<', '&lt;')
  .replaceAll('>', '&gt;').replaceAll('"', '&quot;').replaceAll("'", '&#39;');

function checkedId(value) {
  if (typeof value !== 'string' || !/^[a-f0-9]{24}$/.test(value)) throw new Error('Invalid snapshot or release ID.');
  return value;
}

async function folder(session, name) {
  const directory = resolve(session, name);
  await mkdir(directory, { recursive: true });
  if (!(await lstat(directory)).isDirectory()) throw new Error(`Expected a local ${name} directory.`);
  return directory;
}

async function batch(session, prefix) {
  const directory = join(await folder(session, 'reports'), prefix + '-' + makeId());
  await mkdir(directory);
  return directory;
}

function csv(rows) {
  function field(value) {
    if (typeof value === 'number' && Number.isFinite(value)) return String(value);
    let text = String(value ?? '');
    if (/^[\s\u0000-\u001f]*[=+@\-＝＋＠－]|^[\t\r\n]/.test(text)) text = "'" + text;
    return '"' + text.replaceAll('"', '""') + '"';
  }
  return '\uFEFF' + rows.map(row => row.map(field).join(',')).join('\r\n') + '\r\n';
}

const xml = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>';
const spreadsheet = 'http://schemas.openxmlformats.org/spreadsheetml/2006/main';
const office = 'http://schemas.openxmlformats.org/officeDocument/2006/relationships';
const rels = 'http://schemas.openxmlformats.org/package/2006/relationships';
const sheetType = 'application/vnd.openxmlformats-officedocument.spreadsheetml.';

function cell(value, index, style) {
  const ref = `${String.fromCharCode(65 + index)}${style.row}`;
  if (typeof value === 'number' && Number.isFinite(value)) return `<c r="${ref}" s="${style.id}"><v>${value}</v></c>`;
  const text = escape(value).replace(/_x([\da-f]{4})_/gi, '_x005F_x$1_')
    .replace(/[\u0000-\u0008\u000b\u000c\u000e-\u001f\ufffe\uffff]/g, '');
  return `<c r="${ref}" s="${style.id}" t="inlineStr"><is><t xml:space="preserve">${text}</t></is></c>`;
}

async function* worksheet({ rows, widths }) {
  const range = `A1:${String.fromCharCode(64 + widths.length)}${rows.length}`;
  const columns = widths.map((width, index) => `<col min="${index + 1}" max="${index + 1}" width="${width}" customWidth="1"/>`);
  yield Buffer.from(`${xml}<worksheet xmlns="${spreadsheet}"><dimension ref="${range}"/>
    <sheetViews><sheetView workbookViewId="0"><pane ySplit="1" topLeftCell="A2" activePane="bottomLeft" state="frozen"/></sheetView></sheetViews>
    <cols>${columns.join('')}</cols><sheetData>`);
  let chunk = '';
  for (const [index, row] of rows.entries()) {
    const style = { row: index + 1, id: index === 0 ? 1 : index % 2 ? 0 : 2 };
    chunk += `<row r="${index + 1}" ht="${index ? 19 : 25}" customHeight="1">${row.map((value, column) => cell(value, column, style)).join('')}</row>`;
    if (chunk.length > 65536) {
      yield Buffer.from(chunk);
      chunk = '';
    }
  }
  yield Buffer.from(`${chunk}</sheetData><autoFilter ref="${range}"/></worksheet>`);
}

function workbook(path, sheets) {
  const styles = `${xml}<styleSheet xmlns="${spreadsheet}">
    <fonts count="2"><font><sz val="11"/><name val="Microsoft YaHei"/></font><font><b/><color rgb="FFFFFFFF"/><sz val="11"/><name val="Microsoft YaHei"/></font></fonts>
    <fills count="4"><fill><patternFill patternType="none"/></fill><fill><patternFill patternType="gray125"/></fill>
    <fill><patternFill patternType="solid"><fgColor rgb="FF17374D"/></patternFill></fill>
    <fill><patternFill patternType="solid"><fgColor rgb="FFEEF5F8"/></patternFill></fill></fills>
    <borders count="1"><border/></borders><cellStyleXfs count="1"><xf numFmtId="0" fontId="0" fillId="0" borderId="0"/></cellStyleXfs>
    <cellXfs count="3"><xf numFmtId="0" fontId="0" fillId="0" borderId="0" xfId="0"/>
    <xf numFmtId="0" fontId="1" fillId="2" borderId="0" xfId="0" applyFont="1" applyFill="1"/>
    <xf numFmtId="0" fontId="0" fillId="3" borderId="0" xfId="0" applyFill="1"/></cellXfs>
    <cellStyles count="1"><cellStyle name="Normal" xfId="0" builtinId="0"/></cellStyles></styleSheet>`;
  const manifest = `${xml}<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">
    <Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="xml" ContentType="application/xml"/>
    <Override PartName="/xl/workbook.xml" ContentType="${sheetType}sheet.main+xml"/><Override PartName="/xl/styles.xml" ContentType="${sheetType}styles+xml"/>
    ${sheets.map((_, index) => `<Override PartName="/xl/worksheets/sheet${index + 1}.xml" ContentType="${sheetType}worksheet+xml"/>`).join('')}</Types>`;
  const root = `${xml}<Relationships xmlns="${rels}"><Relationship Id="book" Type="${office}/officeDocument" Target="xl/workbook.xml"/></Relationships>`;
  const book = `${xml}<workbook xmlns="${spreadsheet}" xmlns:r="${office}"><sheets>
    ${sheets.map(({ name }, index) => `<sheet name="${escape(name)}" sheetId="${index + 1}" r:id="sheet${index + 1}"/>`).join('')}</sheets></workbook>`;
  const relations = `${xml}<Relationships xmlns="${rels}"><Relationship Id="styles" Type="${office}/styles" Target="styles.xml"/>
    ${sheets.map((_, index) => `<Relationship Id="sheet${index + 1}" Type="${office}/worksheet" Target="worksheets/sheet${index + 1}.xml"/>`).join('')}</Relationships>`;
  return writeZip(path, [
    { name: '[Content_Types].xml', data: manifest }, { name: '_rels/.rels', data: root },
    { name: 'xl/workbook.xml', data: book }, { name: 'xl/_rels/workbook.xml.rels', data: relations },
    { name: 'xl/styles.xml', data: styles },
    ...sheets.map((sheet, index) => ({ name: `xl/worksheets/sheet${index + 1}.xml`, data: worksheet(sheet) })),
  ]);
}

const typeName = type => type === 'part' ? '零件' : type === 'assembly' ? '子装配' : '未知';
const statusName = new Map([[0, '活动'], [1, '非活动'], [2, '族表抑制'], [3, '简化表示抑制'],
  [4, '程序抑制'], [5, '抑制'], [6, '待再生'], [-1, '状态不可用'],
  ['active', '活动'], ['suppressed', '抑制'], ['unavailable', '不可用']]);

async function bomFiles(directory, bom) {
  const complete = bom.complete === true;
  const root = complete ? '总装' : '总装（清单不完整）';
  const summary = { name: '物料汇总', widths: [32, 34, 14, 12, 14], rows: [
    [root, '模型名称', '类型', '数量', '可用数量'],
    ...bom.items.map(item => [bom.model, item.model, typeName(item.model_type), item.quantity, item.available_quantity]),
  ] };
  const instances = { name: '实例明细', widths: [32, 25, 10, 34, 14, 18, 10], rows: [
    [root, '实例路径', '层级', '模型名称', '类型', '特征状态', '可用'],
  ] };
  const spatial = bom.occurrences.some(item => Object.hasOwn(item, 'position'));
  const mass = bom.occurrences.some(item => Object.hasOwn(item, 'mass_kg') || Object.hasOwn(item, 'mass_error'));
  if (spatial) {
    instances.widths.push(18, 18, 18);
    instances.rows[0].push('总装 X (mm)', '总装 Y (mm)', '总装 Z (mm)');
  }
  if (mass) {
    instances.widths.push(28, 24, 18, 18, 18);
    instances.rows[0].push('质量 (kg，仅已指定密度)', '密度校核状态', '质心 X (mm)', '质心 Y (mm)', '质心 Z (mm)');
  }
  for (const item of bom.occurrences) {
    const status = item.feature_status ?? item.status;
    const row = [bom.model, item.path.join('/'), item.path.length, item.model, typeName(item.model_type),
      statusName.get(status) ?? status, item.available ? '是' : '否'];
    if (spatial) row.push(...(item.position?.[3]?.slice(0, 3) ?? [null, null, null]));
    if (mass) {
      const kilograms = item.density_status === 'assigned' ? item.mass_kg : null;
      row.push(kilograms, item.density_status, ...(item.centroid_mm ?? [null, null, null]));
    }
    instances.rows.push(row);
  }
  const paths = { csv_path: join(directory, 'bom.csv'), instances_csv_path: join(directory, 'instances.csv'),
    xlsx_path: join(directory, 'bom.xlsx'), json_path: join(directory, 'bom.json') };
  await write(paths.csv_path, csv(summary.rows));
  await write(paths.instances_csv_path, csv(instances.rows));
  await write(paths.json_path, json(bom));
  await workbook(paths.xlsx_path, [summary, instances]);
  return paths;
}

export async function writeBom(session, bom) {
  const directory = await batch(session, 'bom');
  return { directory, ...await bomFiles(directory, bom), item_count: bom.items.length,
    occurrence_count: bom.occurrences.length, complete: bom.complete === true };
}

function page(title, model, body) {
  return `<!doctype html><html lang="zh-CN"><head><meta charset="utf-8">
    <meta name="viewport" content="width=device-width,initial-scale=1">
    <meta http-equiv="Content-Security-Policy" content="default-src 'none'; style-src 'unsafe-inline'">
    <title>${title} · ${escape(model)}</title><style>
    body{max-width:1120px;margin:auto;padding:3% 4%;font:15px/1.65 'Microsoft YaHei UI',sans-serif;color:#17374d;overflow-wrap:anywhere}
    h1{font-size:1.5em;border-bottom:3px solid #17374d;padding-bottom:.5em}h2{font-size:1.12em;margin-top:1.5em}
    b{font-size:1.12em}a,.added{color:#09665f}.removed,strong{color:#a63126}.modified{color:#865408}
    table{border-collapse:collapse;width:100%;table-layout:fixed}td,th{text-align:left;padding:.55em;border-bottom:1px solid #cedde6;vertical-align:top}
    th{background:#eef4f6}tr{break-inside:avoid}td:first-child,th:first-child{width:14%}small{display:block;color:#4e6170}
    code{white-space:pre-wrap}footer{margin-top:2em;padding-top:.65em;border-top:1px solid #cedde6;font-size:.9em}
    summary{cursor:pointer;font-variant-numeric:tabular-nums}summary:hover,summary:focus{color:#09665f}
    details code{display:block;background:#f4f8fa;margin:.35em 0;padding:.6em;font-size:.86em;max-height:24em;overflow:auto}
    @page{size:A4;margin:14mm}@media print{body{font-size:10pt;padding:0}}
    </style></head><body><h1>${title}　${escape(model)}</h1>${body}<footer>Creo Parametric 2.0 M250</footer></body></html>`;
}

const format = 'creo2.snapshot.v1';

function checkSnapshot(data) {
  if (!data || !data.model || typeof data.model !== 'string' || data.ok === false ||
      !['part', 'assembly'].includes(data.model_type) ||
      (data.model_type === 'part' && !Array.isArray(data.features)) ||
      (data.model_type === 'assembly' && (!Array.isArray(data.occurrences) || data.next_offset != null ||
        (data.total != null && data.total !== data.occurrences.length)))) {
    throw new Error('Expected a part inspection or all assembly tree pages.');
  }
}

export async function writeSnapshot(session, data) {
  checkSnapshot(data);
  const snapshot_id = makeId();
  const created_at = new Date().toISOString();
  const json_path = join(await folder(session, 'snapshots'), snapshot_id + '.json');
  const contents = json({ ...data, format, snapshot_id, created_at });
  if (Buffer.byteLength(contents) > 64 * 1024 * 1024) throw new Error('Snapshot exceeds 64 MiB.');
  await write(json_path, contents);
  return { snapshot_id, json_path, model: data.model, model_type: data.model_type,
    created_at, complete: data.complete !== false };
}

async function localFile(path, limit) {
  const info = await lstat(path);
  if (!info.isFile() || info.nlink !== 1 || !info.size || info.size > limit) {
    throw new Error(`Invalid, linked, empty or oversized file: ${basename(path)}.`);
  }
  const handle = await open(path, 'r');
  try {
    const opened = await handle.stat();
    if (opened.dev !== info.dev || opened.ino !== info.ino || info.size !== opened.size) {
      throw new Error('The input file was replaced during export.');
    }
    return { handle, size: info.size };
  } catch (error) {
    await handle.close();
    throw error;
  }
}

async function readSnapshot(session, id) {
  const file = checkedId(id) + '.json';
  const path = join(await folder(session, 'snapshots'), file);
  const { handle } = await localFile(path, 64 * 1024 * 1024);
  try {
    const data = JSON.parse(await handle.readFile('utf8'));
    if (data.format !== format || data.snapshot_id !== id) throw new Error('Invalid snapshot or ID mismatch.');
    checkSnapshot(data);
    return data;
  } finally {
    await handle.close();
  }
}

function identity(values, key) {
  const map = new Map();
  for (const item of values) {
    const value = key === 'path' ? item.path?.join('/') : item.id;
    if (value == null || value === '' || map.has(value)) throw new Error(`Missing or duplicate ${key} in snapshot.`);
    map.set(value, item);
  }
  return map;
}

function assemblyComponents(snapshot) {
  const direct = identity(snapshot.features ?? [], 'id');
  return snapshot.occurrences.map(item => {
    const feature = item.path.length === 1 && direct.get(item.path[0]);
    if (!feature) return item;
    const { placed, underconstrained, frozen, fixed, constraint_count } = feature;
    return { ...item, placed, underconstrained, frozen, fixed, constraint_count };
  });
}

const featureNames = new Map(Object.entries({ sketch: '草图', extrusion: '拉伸', cut: '切除', hole: '孔', pattern: '阵列',
  chamfer: '倒角', round: '圆角', revolve: '旋转', sweep: '扫描', mirror: '镜像', thicken: '加厚',
  datum_plane: '基准面', datum_axis: '基准轴', extruded_surface: '拉伸曲面', fill_surface: '填充曲面',
  revolved_surface: '旋转曲面', swept_surface: '扫描曲面', sheet_metal_wall: '钣金壁', sheet_metal_flat_pattern: '钣金展开' }));

function changeSummary(kind, before, after, fields) {
  const current = after ?? before;
  const modified = before && after;
  const transition = render => modified ? `${render(before)} → ${render(after)}` : render(current);
  const named = key => modified && fields.includes(key) ? transition(row => row[key] || '未命名') : current[key];
  const segments = [];
  if (kind === 'component') {
    segments.push(named('model'));
    if (fields.includes('position')) {
      const point = row => row.position?.[3]?.slice(0, 3);
      if (!modified || !isDeepStrictEqual(point(before), point(after))) {
        const xyz = transition(row => point(row) ? `(${point(row).join(', ')})` : '未知');
        segments.push(`总装坐标 ${xyz} mm`);
      }
      if (before?.position && after?.position && !isDeepStrictEqual(before.position.slice(0, 3), after.position.slice(0, 3))) {
        segments.push('方向改变');
      }
    }
    if (modified && fields.includes('fixed')) segments.push(after.fixed ? '已固定' : '已解除固定');
    if (modified && fields.includes('constraint_count')) segments.push(`约束数 ${transition(row => row.constraint_count)}`);
  } else if (kind === 'feature') {
    const type = featureNames.get(current.type);
    segments.push(type, current.name !== type && named('name'));
    if (fields.includes('pattern_role') && current.pattern_role === 'header') segments.push(`种子特征 ${current.seed_feature_id}`);
    if (fields.includes('pattern_role') && current.pattern_role === 'seed') segments.push(`阵列 ${current.pattern_id} 的种子`);
    if (fields.includes('pattern_role') && current.pattern_role === 'member') segments.push(`阵列 ${current.pattern_id} 的成员`);
    if (fields.includes('pattern_count')) segments.push(`${transition(row => row.pattern_count ?? '—')} 个实例`);
  } else if (kind === 'dimension') {
    segments.push(named('symbol') || `尺寸 ${current.id}`);
    if (fields.includes('value') || fields.includes('unit')) {
      segments.push(transition(row => `${row.value ?? '—'}${row.unit === 'deg' ? '°' : row.unit ? ' ' + row.unit : ''}`));
    }
    if (modified && fields.includes('driving')) segments.push(after.driving ? '改为驱动尺寸' : '改为从动尺寸');
  } else {
    for (const [key, label, unit] of [['thickness_mm', '板厚', 'mm'], ['volume_mm3', '体积', 'mm³']]) {
      if (fields.includes(key)) segments.push(`${label} ${transition(row => row[key] ?? '—')} ${unit}`);
    }
    if (fields.includes('centroid_mm')) segments.push('质心改变');
    if (fields.includes('bounds_mm')) segments.push('包络改变');
  }
  if (modified && fields.includes('status')) segments.push(transition(row => statusName.get(row.status) ?? row.status));
  const parts = segments.filter(Boolean);
  if (modified && parts.length === 1 && kind !== 'model' && !fields.some(key => ['symbol', 'model', 'name'].includes(key))) {
    parts.push(`${fields.length} 项属性改变`);
  }
  return parts.join('　') || `${fields.length} 项属性`;
}

function differences(before, after) {
  const changes = [];
  const summaries = [];
  const counts = { added: 0, removed: 0, modified: 0 };
  function compare(kind, ref, left, right, keys) {
    const change = !left ? 'added' : !right ? 'removed' : 'modified';
    const fields = keys.filter(key => !isDeepStrictEqual(left?.[key], right?.[key]));
    if (change === 'modified' && !fields.length) return;
    const select = item => !item ? null : change !== 'modified' ? item :
      Object.fromEntries(fields.map(key => [key, item[key] ?? null]));
    counts[change]++;
    summaries.push(changeSummary(kind, left, right, fields));
    changes.push({ kind, change, ...ref, fields, before: select(left), after: select(right) });
  }
  function entities(kind, left, right, parentId) {
    const key = kind === 'component' ? 'path' : 'id';
    const oldItems = identity(left, key), newItems = identity(right, key);
    for (const id of new Set([...oldItems.keys(), ...newItems.keys()])) {
      const oldItem = oldItems.get(id), newItem = newItems.get(id);
      const ref = kind === 'component' ? { path: (newItem ?? oldItem).path } :
        kind === 'dimension' ? { feature_id: parentId, dimension_id: id } : { feature_id: id };
      const fields = new Set([...Object.keys(oldItem ?? {}), ...Object.keys(newItem ?? {})]);
      fields.delete(key);
      if (kind === 'feature') fields.delete('dimensions');
      compare(kind, ref, oldItem, newItem, [...fields]);
      if (kind === 'feature' && oldItem && newItem) {
        entities('dimension', oldItem.dimensions ?? [], newItem.dimensions ?? [], id);
      }
    }
  }
  compare('model', {}, before, after, ['part_type', 'thickness_mm', 'volume_mm3', 'centroid_mm', 'bounds_mm', 'mass_kg', 'density_status']);
  if (before.model_type === 'assembly') entities('component', assemblyComponents(before), assemblyComponents(after));
  else entities('feature', before.features, after.features);
  return { counts, changes, change_count: changes.length, summaries };
}

function differenceReport(report, before, after, summaries) {
  const names = { component: '组件', feature: '特征', dimension: '尺寸', model: '模型' };
  const actions = { added: '新增', removed: '删除', modified: '修改' };
  const describe = item => `${escape(item.label)}　${escape(item.created_at)}　${escape(item.snapshot_id)}`;
  const value = (title, data) => data ? `<small>${title}</small><code>${escape(json(data))}</code>` : '';
  const rows = report.changes.map((item, index) => {
    const id = item.path?.join('/') ?? [item.feature_id, item.dimension_id].filter(number => number != null).join(' / ');
    return `<tr><td class="${item.change}">${actions[item.change]}${names[item.kind]}<small>${escape(id)}</small></td>
      <td><details><summary>${escape(summaries[index])}</summary>
      ${value('原值', item.before)}${value('新值', item.after)}</details></td></tr>`;
  });
  const { added, removed, modified } = report.counts;
  return page('模型变更报告', report.model, `<p>原快照　${describe(before)}<br>新快照　${describe(after)}</p>
    ${report.complete ? '' : '<p><strong>快照数据不完整，缺少的组件或位姿可能影响判断。</strong></p>'}
    <p><b>新增 ${added}　删除 ${removed}　修改 ${modified}</b></p>
    <p>组件按总装实例路径匹配，尺寸按特征 ID 和尺寸 ID 匹配。仅比较快照中记录的属性。</p>
    ${rows.length ? `<table><thead><tr><th>变更</th><th>变更摘要（展开查看原始数据）</th></tr></thead><tbody>${rows.join('')}</tbody></table>` : ''}
    <p><a href="diff.json" download>下载变更明细 JSON</a></p>`);
}

export async function compareSnapshots(session, beforeId, afterId) {
  const before = await readSnapshot(session, beforeId);
  const after = await readSnapshot(session, afterId);
  if (before.model.toLowerCase() !== after.model.toLowerCase() || before.model_type !== after.model_type) {
    throw new Error('Compare snapshots of the same model name and type.');
  }
  if (typeof before.include_mass === 'boolean' && typeof after.include_mass === 'boolean' && before.include_mass !== after.include_mass) {
    throw new Error('两个快照的 include_mass 设置不同。请使用相同的 include_mass 设置重新采集快照，再进行比较。');
  }
  const directory = await batch(session, 'diff');
  const { summaries, ...difference } = differences(before, after);
  const report = { model: after.model, model_type: after.model_type, before_id: beforeId, after_id: afterId,
    complete: before.complete !== false && after.complete !== false, ...difference };
  const json_path = join(directory, 'diff.json'), html_path = join(directory, 'diff.html');
  await write(json_path, json(report));
  await write(html_path, differenceReport(report, before, after, summaries));
  return { ...report, changes: report.changes.slice(0, 100), truncated: report.change_count > 100, html_path, json_path };
}

export async function createRelease(session) {
  const release_id = makeId();
  const directory = join(await folder(session, 'releases'), release_id);
  await mkdir(directory);
  return { release_id, directory };
}

function drawingSummary(drawing) {
  if (!drawing) return '';
  const issue = (message, code) => code == null ? '' : `<p><strong>${message}（Creo 错误码 ${escape(code)}）。</strong></p>`;
  return `<h2>工程图</h2><p>视图 ${escape(drawing.view_count ?? '—')} 个　外形尺寸 ${escape(drawing.dimension_count ?? '—')} 个。请打开原生图纸核对标注和引用。</p>
    ${issue('PDF 导出失败，交付包内没有该图纸的 PDF', drawing.pdf_error)}
    ${issue('图签写入失败，请核对原生工程图', drawing.title_error)}`;
}

function releaseReport(snapshot, version, bom, entries, operations) {
  const rows = entries.map(({ name, bytes, sha256 }) => `<tr><td><a href="${encodeURIComponent(name)}">${escape(name)}</a></td>
    <td>${bytes.toLocaleString('zh-CN')}</td><td><code>${sha256}</code></td></tr>`);
  return page('工程发布清单', snapshot.model, `<p>版本　${escape(snapshot.label || snapshot.snapshot_id)}<br>
    生成时间　${escape(snapshot.created_at)}<br>快照编号　${snapshot.snapshot_id}<br>Creo MCP　${escape(version)}</p>
    ${snapshot.complete === false || (bom && !bom.complete) ? '<p><strong>模型或物料清单不完整，发布前请核对缺失项。</strong></p>' : ''}
    ${bom ? `<p>物料汇总　${bom.items.length} 项　　装配实例　${bom.occurrences.length} 个（含子装配）</p>` : ''}
    ${drawingSummary(operations.find(item => item.format === 'drawing'))}
    <h2>交付文件</h2><p>解压后可直接打开文件。完整校验值见 <a href="manifest.json">manifest.json</a>。</p>
    <table><thead><tr><th>文件</th><th>字节数</th><th>SHA-256</th></tr></thead><tbody>${rows.join('')}</tbody></table>`);
}

const inputName = /^[^\\/:*?"<>|\u0000-\u001f]+\.(?:stp|step|igs|iges|stl|dxf|dwg|pdf|png|jpe?g|html|json|(?:drw|prt|asm)(?:\.\d+)?)$/i;

function releaseNames(directory, files) {
  const reserved = new Set(['summary.html', 'manifest.json', 'operations.json', 'snapshot.json', 'bom.json']);
  return files.map(path => {
    const name = basename(path);
    if (!isAbsolute(path) || dirname(path) !== directory || name.startsWith('.') ||
        !inputName.test(name) || reserved.has(name.toLowerCase())) {
      throw new Error('Expected a unique, supported file in this release directory.');
    }
    reserved.add(name.toLowerCase());
    return name;
  });
}

export async function writeRelease(session, { release_id, snapshot, bom, files = [], operations = [], version }) {
  const directory = join(await folder(session, 'releases'), checkedId(release_id));
  if (!(await lstat(directory)).isDirectory()) throw new Error('Expected a local release directory.');
  if (bom && (snapshot.model_type !== 'assembly' || bom.model.toLowerCase() !== snapshot.model.toLowerCase())) {
    throw new Error('The release BOM must refer to the same assembly.');
  }
  const names = releaseNames(directory, files);
  const manifest_path = join(directory, 'manifest.json'), html_path = join(directory, 'summary.html');
  const zip_path = join(directory, 'release.zip');
  const entries = [];
  const info = await writeSnapshot(session, snapshot);
  const { snapshot_id, created_at, model, model_type } = info;
  const complete = info.complete && (!bom || bom.complete === true);
  const metadata = { release_id, snapshot_id, created_at, model, model_type, complete, version };
  await write(join(directory, 'snapshot.json'), json({ ...snapshot, format, snapshot_id, created_at }));
  await write(join(directory, 'operations.json'), json(operations));
  names.push('snapshot.json', 'operations.json');
  if (bom) {
    const generated = await bomFiles(directory, bom);
    names.push(...Object.values(generated).map(path => basename(path)));
  }
  async function* contents() {
    let total = 0;
    for (const name of names) {
      const { handle, size } = await localFile(join(directory, name), 256 * 1024 * 1024);
      try {
        total += size;
        if (total > 1024 ** 3) throw new Error('Release inputs exceed 1 GiB.');
        yield { name, data: handle.createReadStream({ autoClose: false, end: size - 1 }) };
        if (entries.at(-1)?.bytes !== size || (await handle.stat()).size !== size) {
          throw new Error('Input file size changed during publication.');
        }
      } finally {
        await handle.close();
      }
    }
    const html = releaseReport({ ...info, label: snapshot.label }, version, bom, entries, operations);
    await write(html_path, html);
    yield { name: 'summary.html', data: html };
    const manifest = json({ ...metadata, files: entries });
    await write(manifest_path, manifest);
    yield { name: 'manifest.json', data: manifest };
  }
  await writeZip(zip_path, contents(), item => {
    if (item.name !== 'manifest.json') entries.push(item);
  });
  return { ...metadata, directory, zip_path, manifest_path, html_path, files: entries };
}
