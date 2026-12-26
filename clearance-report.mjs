import { randomUUID } from 'node:crypto';
import { lstat, mkdir, readFile, unlink, writeFile } from 'node:fs/promises';
import { basename, dirname, isAbsolute, join, resolve } from 'node:path';

const checks = {
  minimum_distance: '最小间距', assembly_clearance: '装配间隙检查',
  keepout_check: '禁布区检查', focus_pair: '双组件定位',
};
const results = {
  interference: '实体穿透', contact_candidate: '接触候选', insufficient: '间隙不足', pass: '通过', failed: '计算失败',
};

function escape(value) {
  return String(value ?? '').replaceAll('&', '&amp;').replaceAll('<', '&lt;').replaceAll('>', '&gt;')
    .replaceAll('"', '&quot;').replaceAll("'", '&#39;');
}

function pathLabel(path) {
  return path?.length ? escape(path.join('/')) : '全装配';
}

function number(value) {
  return Number.isFinite(value) ? String(Number(value.toPrecision(10))) : '—';
}

function summary({ complete, pair_count, counts }) {
  if (!complete || counts.failed) return '<strong class="failed">检查未完成</strong>';
  if (!pair_count) return '<strong>没有可检查的零件对</strong>';
  if (counts.interference || counts.insufficient) return '<strong class="interference">发现间隙问题</strong>';
  if (counts.contact_candidate) return '<strong class="contact_candidate">需确认接触</strong>';
  if (counts.pass === pair_count) return '<strong class="pass">全部通过</strong>';
  return '<strong class="failed">检查未完成</strong>';
}

function scopeText(scope, keepout) {
  if (!scope) return '';
  const excluded = scope.exclude_pairs?.map(item => `${pathLabel(item.first_path)} 与 ${pathLabel(item.second_path)}`);
  return `<p>${keepout ? '禁布实体' : '第一组'}　${pathLabel(scope.first_path)}　/　${keepout ? '检查对象' : '第二组'}　${pathLabel(scope.second_path)}</p>
    ${excluded?.length ? `<p>指定排除　${excluded.join('、')}</p>` : ''}`;
}

async function screenshot(directory, { screenshot_path: path, screenshot_error: error, pairs }) {
  if (error) return `<p class="failed">截图不可用　${escape(error)}</p>`;
  if (!path) return '';
  const unavailable = '<p class="failed">截图不可用，请检查报告目录中的 JPEG 文件。</p>';
  if (!isAbsolute(path) || dirname(resolve(path)) !== directory || !/\.jpe?g$/i.test(path)) return unavailable;
  const info = await lstat(path).catch(() => null);
  if (!info?.isFile() || info.size > 32 * 1024 * 1024) return unavailable;
  const bytes = await readFile(path).catch(() => null);
  if (!bytes || bytes[0] !== 255 || bytes[1] !== 216 || bytes[2] !== 255) return unavailable;
  const pair = pairs.find(item => item.status !== 'failed');
  const paths = pair ? `　${pathLabel(pair.first.path)} 与 ${pathLabel(pair.second.path)}` : '';
  return `<figure><img src="data:image/jpeg;base64,${bytes.toString('base64')}" alt="Creo 装配定位视图">
    <figcaption>Creo 装配定位视图${paths}</figcaption></figure>`;
}

function instance(item, point) {
  const coordinates = point ? `<small>(${point.map(number).join(', ')})</small>` : '';
  return `<td>${escape(item.model)} <code>${pathLabel(item.path)}</code>${coordinates}</td>`;
}

function row(pair) {
  const status = Object.hasOwn(results, pair.status) ? pair.status : 'failed';
  const failure = status === 'failed' ? `<small>${escape(pair.stage)} ${escape(pair.code)}</small>` : '';
  return `<tr><td class="${status}">${results[status]}${failure}</td>
    ${instance(pair.first, pair.points_mm?.[0])}${instance(pair.second, pair.points_mm?.[1])}
    <td>${number(pair.distance_mm)}</td><td>${number(pair.volume_mm3)}</td></tr>`;
}

const css = `
  body{margin:0 auto;max-width:1120px;padding:3% 4%;color:#17374d;font:15px/1.65 "Microsoft YaHei UI","Microsoft YaHei",sans-serif;font-variant-numeric:tabular-nums;overflow-wrap:anywhere}
  header,footer,ul{display:flex;flex-wrap:wrap;align-items:baseline;justify-content:space-between;gap:.5em 1.5em}
  header{border-bottom:3px solid #17374d;padding-bottom:.65em;font-size:1.25em}
  h1{font-size:1.38em;margin:0} h2{margin:1.3em 0 .4em;font-size:1.15em;break-after:avoid}
  p{margin:.35em 0} a,.pass{color:#09665f} .interference,.failed{color:#a63126} .contact_candidate,.insufficient{color:#865408}
  ul{list-style:none;padding:.7em 0;border-block:1px solid #c6d5dc;margin:.85em 0} li{font-weight:600}
  figure{margin:1.3em 0;text-align:center;break-inside:avoid} img{display:block;margin:auto;max-width:100%;max-height:49vh}
  footer,figcaption,small,.note{font-size:.87em;color:#4e6170} figcaption{margin-top:.4em}
  table{width:100%;table-layout:fixed;border-collapse:collapse;font-size:.95em}
  th,td{text-align:left;vertical-align:top;border-bottom:1px solid #d4e0e6;padding:.6em .45em} th{background:#eef4f6}
  th:nth-child(2),th:nth-child(3){width:26%} tr{break-inside:avoid} td:first-child{font-weight:600}
  :is(th,td):nth-last-child(-n+2){text-align:right} small{display:block;font-weight:400} code{font:inherit;color:#4e6170}
  footer{border-top:1px solid #c6d5dc;padding-top:.8em;margin-top:2em}
  @media screen and (max-width:720px){section{overflow:auto}table{min-width:660px}}
  @page{size:A4;margin:14mm}
  @media print{body{padding:0;font-size:10pt}img{max-height:98mm}footer a{display:none}}
`;

async function render(directory, data, jsonName) {
  const { model, check, threshold_mm, scope, pair_count, measured_count, screened_count, excluded_count, counts, pairs } = data;
  const title = checks[check];
  const keepout = check === 'keepout_check';
  const totals = Object.entries(results).map(([key, label]) => `<li class="${key}">${label}　${number(counts[key])}</li>`);
  return `<!doctype html>
<html lang="zh-CN"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; img-src data:; style-src 'unsafe-inline'">
<title>${title} · ${escape(model)}</title><style>${css}</style></head>
<body><header><h1>${title}</h1>${summary(data)}</header>
<h2>${escape(model)}</h2>
<p>间隙阈值　<b>${number(threshold_mm)} mm</b></p>${scopeText(scope, keepout)}
<ul>${totals.join('')}</ul>
<p>检查 ${number(pair_count)} 对，包络筛选通过 ${number(screened_count)} 对，原生测量 ${number(measured_count)} 对，另排除 ${number(excluded_count)} 对。</p>
${counts.contact_candidate ? '<p class="note">零间距需结合安装关系确认是否允许接触。</p>' : ''}
${counts.failed ? '<p class="failed">请根据失败记录核对装配状态和实例路径，再重新检查。</p>' : ''}
${await screenshot(directory, data)}
${pairs.length ? `<h2>原生测量明细</h2>
<p class="note">零件名后为实例路径。括号内为总装坐标系下的最近点 (X, Y, Z)，单位为 mm。包络筛选通过的零件对仅计入汇总。表中数值最多显示 10 位有效数字，原始精度见 JSON。</p>
<section><table><thead><tr><th>判定</th><th>${keepout ? '禁布实体' : '零件 A'}</th><th>${keepout ? '检查对象' : '零件 B'}</th><th>间隙 mm</th><th>重叠 mm³</th></tr></thead>
<tbody>${pairs.map(row).join('')}</tbody></table></section>` : ''}
<footer><span>Creo Parametric 2.0 M250</span><span>生成于 ${new Date().toLocaleString('zh-CN', { hour12: false })}</span>
<a href="${jsonName}" download>下载原始数据 JSON</a></footer></body></html>`;
}

export async function writeClearanceReport(session, result) {
  const directory = resolve(session, 'reports');
  await mkdir(directory, { recursive: true });
  if (!(await lstat(directory)).isDirectory()) throw new Error('Expected a local reports directory.');
  const base = join(directory, `clearance-${randomUUID()}`);
  const paths = { html_path: base + '.html', json_path: base + '.json' };
  const html = await render(directory, result, basename(paths.json_path));
  await writeFile(paths.json_path, JSON.stringify(result, null, 2) + '\n', { flag: 'wx' });
  try {
    await writeFile(paths.html_path, html, { flag: 'wx' });
  } catch (error) {
    await unlink(paths.json_path).catch(() => {});
    throw error;
  }
  return paths;
}
