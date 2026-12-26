# Creo 2.0 M250 MCP

通过 Codex 等 MCP 客户端操作 **Creo Parametric 2.0 M250 x64**。可以从草图、拉伸和打孔开始建模，也可以检查已有装配的间隙、导出 BOM、生成三视图和发布包。保存的 `.prt` 和 `.asm` 保留可编辑的原生特征树、组件约束和命名爆炸视图。

**MCP v2.2.0 · 桥接协议 9**　首次使用请先[编译并注册](#快速开始)。已安装旧版可直接查看[升级步骤](#从旧版升级)。

| 使用场景 | 启动方式 | 可用工具 |
| --- | --- | --- |
| 查已有模型、分析装配、导出 BOM 或记录快照 | [用桌面图标打开 Creo](#读取普通窗口的模型) | 25 个只读或本地工具，不自动保存模型 |
| 建模、改尺寸、装配、对焦、截图、出图或发布 | [用启动脚本打开专用会话](#启动建模会话) | 73 个工具，默认在每步建模后对焦修改位置 |

两个窗口同时打开时，MCP 优先连接专用会话。操作前用 `creo_status` 核对 `mode`、`active_model` 和 `available_tools`。

## 版本变化

| MCP 版本 | 专用工具总数 | 本版新增能力 |
| --- | ---: | --- |
| **2.2.0** | 73 | [工程图与发布](#工程图与发布) · Excel、CSV 和 JSON 格式的 BOM，快照对比，原生备份，STEP、IGES、STL，A3 三视图及 ZIP 发布包 |
| **2.1.0** | 67 | [特征编辑与校核](#特征编辑与校核) · 独立副本、批量尺寸预检与修改、草图比例、拉伸翻转、抑制与恢复、直孔阵列、曲面组镜像与加厚、钣金展开长度 |
| **2.0.0** | 56 | [装配间隙与禁布区](#装配间隙与禁布区) · 最近点测量、批量间隙检查、禁布区检查、双件高亮和带截图的报告 |

[界面语言与视图](#界面语言与视图) · [装配组件与约束](#装配组件与约束) · [多层装配与质量属性](#多层装配与质量属性) · [当前 MCP 接口](#当前-mcp-接口) · [连接排查](#连接排查) · [验证](#验证)

## 环境要求

- Creo Parametric 2.0 M250 x64，已安装 C TOOLKIT，且当前 Creo 会话有权加载本机编译的 TOOLKIT 插件。
- Visual C++ 2010 x64 编译工具和 Windows SDK 7.1，用于生成插件。
- PowerShell 7、Node.js 18 或更高版本，以及支持本地 `stdio` 的 MCP 客户端。

将仓库放在当前 Windows 用户可写的短路径下，路径使用 ASCII 字符，例如 `C:\Projects\creo2-m250`。Creo 2.0 的插件登记文件由启动脚本按 ASCII 写入。仓库提供项目源码，编译使用本机安装的 PTC 和 Microsoft 开发组件。

## 快速开始

在 Windows 桌面登录账户下打开 PowerShell 7，从仓库根目录编译插件。

```powershell
.\build.ps1
```

构建生成专用会话插件 `bin/2.2.0/creo2_agent.dll` 和桌面只读程序 `bin/2.2.0/creo2_reader.exe`。需要安装 M250 TOOLKIT 的 `protk_dll.lib`、`protoolkit.lib` 和 `pt_asynchronous.lib`。如果依赖安装在其他位置，可以给 `build.ps1` 指定 `-CreoRoot`、`-VisualCpp`、`-VisualCppHeaders` 和 `-WindowsSdk`，也可以用 `-ToolRoot` 指向脚本支持的 VC++ 2010 和 Windows SDK 7.1 解包目录。若改用其他 Creo 安装路径，启动时也要传入对应的 `-CreoRoot`。

### 从旧版升级

从 v1.7.2、v1.9.0、v2.0.0 或 v2.1.0 升级时，可以沿用原会话目录及其中的模型。插件按版本存放，允许先编译新版再切换。

1. 运行 `codex mcp get creo2-m250 --json`，记下 `transport.args` 中的 `server.mjs` 路径和 `--session` 后的目录。
2. 在新版源码目录运行 `.\build.ps1`。若脚本路径未变，保留原注册。若换了源码目录，按[首次注册](#首次注册)更新服务路径，将 `$sessionDirectory` 设为上一步记下的绝对路径。
3. 保存工作并退出旧的专用 Creo。按[启动建模会话](#启动建模会话)重新打开原会话目录，再完全退出并重启 Codex。
4. 调用 `creo_status`，核对 `server_version` 和 `bridge_version` 均为 `2.2.0`，且 `upgrade_required` 为 `false`。

`server_version` 来自 MCP 客户端启动的 Node.js 服务，`bridge_version` 来自 Creo 启动时加载的插件。两者可以使用相同的协议 9 却支持不同的工具。若只有一端显示新版，请核对另一端的启动路径并重启对应程序。仅更新磁盘文件不会替换已加载的服务和插件。

### 首次注册

在同一个 PowerShell 中用 Codex CLI 注册 MCP。可以将示例的 `session` 换成任意符合上述路径要求的本地目录。

```powershell
$nodeRuntime = (Get-Command node).Source
$serverFile = (Resolve-Path .\server.mjs).Path
$sessionDirectory = Join-Path (Get-Location).Path 'session'
codex mcp add creo2-m250 -- $nodeRuntime $serverFile --session $sessionDirectory
```

只读已有模型时，直接按[读取普通窗口的模型](#读取普通窗口的模型)操作。其他 MCP 客户端也可使用同样的 Node.js 命令和参数注册本地 `stdio` 服务。

### 启动建模会话

需要建模时，按 `--session` 指向的目录启动专用会话。下面的命令适用于 `node <server.mjs> --session <目录>` 格式的注册。

```powershell
$registration = codex mcp get creo2-m250 --json | ConvertFrom-Json
$sessionDirectory = $registration.transport.args[2]
.\start-creo.ps1 -Session $sessionDirectory
```

普通 Creo 已打开时，可在启动命令末尾加 `-AllowParallel`。专用会话在线期间，MCP 优先访问该会话中的模型。

### 确认连接

在 Codex 中让 Agent 调用 `creo_status`。确认 `connected: true`、`mode: "dedicated"`、`protocol: 9`，且 `server_version` 和 `bridge_version` 均为 `2.2.0`，再发出建模请求。

> 用 `creo2-m250` 新建 `plate_01`。在 XY 平面画一个 100 × 60 mm 的矩形，向 +Z 拉伸 12 mm。在顶面 X=12、Y=−8 mm 处创建 Ø8 mm 通孔。保存原生零件，并列出草图、拉伸和孔三个特征。

## 读取普通窗口的模型

在普通 Creo 2.0 M250 中打开毫米制零件或装配。让 Agent 调用 `creo_status`，确认 `connected: true`、`mode: "desktop_read_only"` 和 `read_only: true`。用 `active_model` 和 `active_model_type` 核对当前窗口，用 `available_tools` 查看可用工具。

> 用 `creo_assembly_inspect` 和 `creo_assembly_bom` 读取已打开的 `ASM-FIXTURE-B-01`，核对顶层组件的位姿和 BOM 的实例路径，分别统计活动和抑制实例。

- 只读模型名可用 1 到 31 个英文字母、数字、常用汉字、`_`、`-`，开头可用字母、数字或汉字，例如 `3号-舱板_01`。不带目录、扩展名或版本号。新建、打开、修改、保存和视图控制仍要求以英文字母开头，共 1 到 30 个英文字母、数字、`_` 或 `-`。保留名称仍受限制。
- 专用插件优先。仅在 `ready.json` 缺失或记录的进程已退出时，只读工具才尝试连接本机当前用户的 Creo。每次查询独立连接并断开，多个会话同时匹配时停止选择。专用会话协议不兼容、请求超时或执行失败时不会转发或重试。
- 只读命令只查询内存中已加载的模型，包括尚未保存的状态。读取不会打开磁盘文件、保存、再生、切换窗口、调整视图或将模型加入可写列表。零件可用 `creo_inspect`、`creo_geometry`、`creo_model_parameters` 和 `creo_part_mass_properties`。装配还可查直接组件、几何、约束、BOM、实体干涉和多层实例。
- 建模、保存、修改约束、爆炸视图及主动对焦需要专用会话。可设置 MCP 进程环境变量 `CREO2_DESKTOP_READ=0` 关闭普通窗口读取。Creo 装在非默认路径时，将 MCP 环境变量 `PRO_COMM_MSG_EXE` 设为该安装下的 `Common Files\M250\x86e_win64\obj\pro_comm_msg.exe` 完整路径。
- 更新后在新启动的 MCP 服务中检查 `reader_version` 或 `bridge_version`。若已有聊天仍沿用旧工具定义，重启 Codex 即可重新加载服务。普通 Creo 窗口可以保持打开。

## 界面语言与视图

每次启动专用 Creo 会话时，脚本为 `LANG` 和 `PRO_LANG` 分别读取 Windows 用户级设置，再回退到系统级设置。两者都未设置时，由 Creo 根据 Windows 环境自动选择已安装的界面语言。改变 Windows 语言设置后，下一次启动专用会话时生效。当前语言可在会话 `models` 目录中最新的 `trail.txt.*` 头部查看，简体中文记作 `chinese_cn`。

专用会话默认使用 `follow: "auto"`。新建、打开模型和切换爆炸状态时显示全貌。每条创建特征、修改尺寸、放置组件、更新约束的命令完成后，插件会请求显示目标模型，在保留观察方向的前提下，根据刚修改的特征或直属组件计算视窗中心和缩放，然后重绘并主动刷新。刷新发生在每条建模命令完成时。单个特征内部的求解过程不会逐帧显示。

局部自动放大最多为整模适配的 4 倍，手动指定特征最多为 10 倍。每次从整模适配重新计算，避免连续命令累乘。特征已经足够大时保留全貌，无法定位几何时自动模式也回到全貌。普通查询和保存保持现有视角。显式请求截图时会定位到测量对象。

| 想看到的画面 | `creo_view_focus` 示例参数 |
| --- | --- |
| 回到整模，下一步继续跟随 | `{"model":"plate_01","mode":"fit","follow":"auto"}` |
| 定位指定孔，保持当前跟随策略 | `{"model":"plate_01","mode":"feature","feature_id":76}` |
| 定位装配中的直属组件 | `{"model":"fixture_01","model_type":"assembly","mode":"feature","feature_id":43}` |
| 保留手动视角，后续不自动切换或缩放 | `{"model":"plate_01","mode":"refresh","follow":"off"}` |
| 每步均显示全貌 | `{"model":"plate_01","mode":"fit","follow":"fit"}` |

示例 ID 需换成当前模型的特征 ID。`follow` 对整个专用会话生效，省略时保持原策略，重启时恢复 `auto`。建模响应的 `view.applied` 表示实际采用的 `feature`、`fit`、`refresh` 或 `none`，`zoom` 为当前窗口缩放倍数，0 表示未读到。`fallback_code` 记录局部定位失败原因，`activation_code` 记录切窗返回码。Creo 会在插件交还控制后处理窗口激活，可用下一次 `creo_status.active_model` 核对。若建模返回 `ok: true` 且 `view.code` 非零，先核对特征树，避免重复创建同一个特征。

## 连接排查

`creo_status` 返回 `connected: false` 时，按 `message` 检查。

| 提示 | 处理方式 |
| --- | --- |
| `The Creo bridge is not running in this session` | 核对 Creo 启动命令的 `-Session` 和 MCP 注册的 `--session`。确认该目录中出现了 `ready.json`，也可在 `models` 下最新的 `trail.txt.*` 中检查 `Creo2_MCP` 的初始化。 |
| `The Creo bridge PID … is unavailable` | 专用会话进程已退出。若 `connected: true` 且 `mode: "desktop_read_only"`，可继续读取装配。需要建模时按同一会话目录启动专用 Creo，插件会写出新的 `ready.json`。请勿手工替换 PID。 |
| `Multiple Creo sessions matched` | 检测到多个匹配会话。确认目标会话，保留一个需要读取的 Creo 实例，或使用指定目录的专用会话。 |
| `Build bin/2.2.0/creo2_reader.exe` | 用当前版本的 `build.ps1` 编译，确认脚本所在目录下存在 `bin/2.2.0/creo2_reader.exe`。 |
| `upgrade_required: true` | 服务与专用插件版本不同，`available_tools` 仅列出兼容工具。保存并退出旧的专用 Creo，用新版启动器打开原会话，重启 MCP 客户端。 |
| `Incompatible Creo bridge session` | 核对 `ready.json` 中的 `protocol` 和 `bridge_version`。若插件仍是旧版，保存并退出专用 Creo，再构建和启动。若新版插件在线而旧聊天仍报错，重启 Codex 以重新加载 MCP 服务。 |
| `check_loaded_part_origin` | 装配已在内存中加载同名模型，但插件无法确认它来自当前会话的 `models` 目录。核对 Creo 实际加载的文件和搜索路径。保存工作后，在新会话中从同一目录打开总装及引用件。 |
| Creo 请求超时 | 检查专用 Creo 窗口是否有对话框在等待处理。若超时前发出的是建模请求，先检查特征树，再决定是否重试。 |

若启动环境提示缺少 `asyncoremt.dll`、`baselibmt.dll`、`i18nmt.dll` 或 `utfstrmt.dll`，请从正常 Windows 桌面账户下的 PowerShell 启动专用 Creo 会话。启动脚本会提前拦截 `CodexSandboxOffline` 账户。

## 特征编辑与校核

v2.1 增加 11 个工具。推荐先用 `creo_inspect` 读取特征和驱动尺寸，再用 `creo_copy_part` 为复杂修改建立独立副本。Creo 复制时会在 `session/models` 自动写入副本的首个 `.prt.1` 文件。后续修改需要用 `creo_save_part` 显式保存。

### 在副本上试改装配零件

以底板和 6 个套筒组成的装配为例。先将总装与引用件一起放入专用会话的 `models` 目录。以下名称和尺寸对应测试样件，使用时请替换为自己的模型数据。

1. 用 `creo_open_assembly` 打开 `agent-fixture-22`，用 `creo_assembly_bom` 核对套筒数量和可用数量均为 6。
2. 用 `creo_open_part` 打开随总装加载的 `agent-sleeve-22`，再用 `creo_copy_part` 复制为 `agent-sleeve-edit-22`。复制不会替换总装中的引用。
3. 对副本调用 `creo_inspect`，传 `include_mass: false`，确认草图外径是可驱动的 Ø12 mm，记下特征 ID 和尺寸符号。
4. 用 `creo_redefine_features` 预检外径修改。核对结果后，对同一副本把 `preview` 改为 `false` 再执行。用 `creo_save_part` 保存副本，再用 `creo_open_part` 传 `reload: true` 从磁盘重开。
5. 复核副本外径 Ø14 mm、原件外径 Ø12 mm、两者内径均为 Ø6 mm。重新读取总装 BOM，确认 6 个实例仍引用原件。

第 4 步的预检参数如下，实际的 `feature_id` 和 `dimension_symbol` 取自第 3 步。

```json
{
  "model": "agent-sleeve-edit-22",
  "preview": true,
  "changes": [
    { "feature_id": 40, "dimension_symbol": "OUTER_DIAMETER_40", "expected_value": 12, "value_mm": 14 }
  ]
}
```

### 批量修改驱动尺寸

一次修改矩形宽度和拉伸深度时，可将两个尺寸放入同一组 `changes`。请将示例中的 ID 和符号替换为实际查询值。

```json
{
  "model": "plate_trial",
  "preview": true,
  "changes": [
    { "feature_id": 41, "dimension_symbol": "RECT_WIDTH_41", "expected_value": 100, "value_mm": 110 },
    { "feature_id": 54, "dimension_id": 27, "expected_value": 12, "value_mm": 15 }
  ]
}
```

- `creo_redefine_features` 每批处理同一零件 1 到 24 个驱动尺寸。长度、直径、半径用 `value_mm`，角度用 `value_deg`。可选 `expected_value` 防止覆盖已变动的尺寸。实际执行时统一再生、逐项读回，失败后尝试恢复原值。若恢复失败，暂停保存并重新检查模型。
- 批量改尺寸、设置比例、翻转拉伸和抑制或恢复均默认 `preview: true`。预检只核对输入和引用，不会试算再生。确认预检结果后显式传 `preview: false` 执行。建模、阵列和单尺寸修改直接执行。
- 矩形高宽比只适用于保留本工具原始居中关系的草图。设为 0 解除联动。环形草图保留同心约束，内径必须小于外径。几何约束可查询，暂不提供任意约束求解或任意轮廓编辑。
- 线性阵列以活动直孔为种子，方向取自基准面法线，需垂直于孔轴。间距可带符号，双向阵列同时传入第二组基准面、间距和数量。每方向至少 2 个，含种子总计最多 100 个。镜像适用于曲面组。
- 查询钣金展开长度不会改变当前成形状态。需要比较两种状态时，可分别在原生平整形态抑制和恢复后读取包络、板厚和可用的展开长度。几何或材料数据不可用时请检查相应字段和错误码。

## 工程图与发布

v2.2 增加六个工具，输出到注册会话的 `reports`、`snapshots` 或 `releases` 目录。工具为每次导出创建新目录，不接受自定义输出路径。日常查询和对比可直接使用普通 Creo 窗口。原生备份、出图、中性格式导出和整包发布需要用新版启动器打开专用会话，并在其中新建或打开受管模型。

| 操作 | 工具 | 示例参数 |
| --- | --- | --- |
| 导出物料清单 | `creo_export_bom` | `{"assembly":"fixture_01"}` |
| 记录零件或装配 | `creo_model_snapshot` | `{"model":"fixture_01","model_type":"assembly","label":"第一轮装配"}` |
| 对比两个快照 | `creo_compare_snapshots` | `{"before_id":"0123456789abcdef01234567","after_id":"1123456789abcdef01234567"}` |
| 导出单种格式 | `creo_export_model` | `{"model":"plate_01","format":"step"}` |
| 生成工程图 | `creo_create_drawing` | `{"model":"plate_01"}` |
| 生成发布包 | `creo_release_package` | `{"model":"fixture_01","model_type":"assembly","label":"装配评审"}` |

**先保存快照，再执行变更。** 对同一名称、类型的模型，在变更前后各调用一次 `creo_model_snapshot`。将返回的两个 `snapshot_id` 填入示例中的 ID 位置。对比可离线执行，按特征 ID、尺寸 ID 和多层实例路径输出增加、删除、修改项。MCP 最多返回前 100 项，完整结果见 `html_path` 和 `json_path`。快照保留已读取的特征、尺寸、包络和位姿等信息，无法据此恢复完整几何。恢复用模型请选择原生备份。

**检查 BOM 质量数据。** `bom.xlsx` 含物料汇总和实例明细，另有 `bom.csv`、`instances.csv`、`bom.json`。总装坐标单位为 mm。`complete` 反映装配树是否完整，请同时检查可用数量、受抑制项和单个实例的读取错误。BOM 导出、快照和发布包默认 `include_mass: false`，避免首次质量计算改变模型状态。显式传 `true` 后，只有 `density_status: "assigned"` 的行在表格中显示 kg，空白表示质量未经确认或不可用。JSON 保留原始数据。前后快照的质量选项必须一致。

**核对图纸与引用。** 工程图依赖 M250 的 `a3_drawing.drw` 模板和适用的模型方向。先在 Creo 处理启动时的“检索”对话框。出图创建原生三视图，自动备份所引用的模型，并尝试生成 PDF。零件有合适的全长直边时，最多标注三个轴向外形尺寸。装配图不自动标尺寸。返回的 `view_count`、`dimension_count` 和 `scale` 用于核对结果，`pdf_error` 和 `title_error` 表示可选输出存在问题。孔位、加工公差、材料和图签仍需工程审核。

**选择导出格式。** 单文件工具 `creo_export_model` 的 `format` 默认是 `step`，还可选 `iges`、`stl` 或 `native`。`model_type` 默认是 `part`，装配需指定 `assembly`。发布包的 `formats` 默认包含 `native`、`step`、`iges`、`drawing`，可按需添加 `stl`。选择 `drawing` 时已包含原生备份。

STEP 支持实体和曲面组。当前 IGES 和 STL 导出要求模型中存在实体，分别输出曲面表示和二进制网格。**只有曲面组时**，请向 `creo_release_package` 显式传入 `"formats": ["native", "step"]`，避免默认的 IGES 导出因缺少实体而失败。

**复核发布包。** 发布前后会核对会话、模型版本标记和快照，装配还会检查分页结果和原生引用。请求失败时目录中可能保留已生成的文件，请勿将中间目录当作发布包。成功后检查 `complete`，再解压 `zip_path` 指向的 `release.zip`。用 `summary.html` 浏览文件及警告，用 `manifest.json` 核对字节数和 SHA-256。包内还含 `snapshot.json`、`operations.json` 和所选工程文件，装配包另含 BOM。每个输入文件上限 256 MiB，总计上限 1 GiB。外发前请核对接收权限以及原生模型、PDF 和中性文件中可能保留的作者和计算机信息。

## 当前 MCP 接口

| 工具 | 用途 |
| --- | --- |
| `creo_status` | 查看连接方式、版本、可用工具以及当前窗口的 `active_model`、`active_model_type` 和可获取时的 `active_modified`。专用会话中的 `model` 保留上次由插件打开或新建的模型名 |
| `creo_view_focus` | 在专用会话适配全貌、定位特征或直属组件、刷新视图，设置后续建模的跟随方式 |
| `creo_model_parameters` | 按页读取零件、装配或路径所指组件的模型参数、类型、值和单位 |
| `creo_part_mass_properties` | 查询零件体积、密度状态、质量、质心、惯量和主轴 |
| `creo_assembly_tree` | 分页遍历多层装配，返回实例路径、状态和相对总装的位姿，可附带包络和质量属性 |
| `creo_component_search` | 按名称片段、模型类型、状态、所属分支和模型参数筛选实例 |
| `creo_component_transform` | 根据组件路径读取到总装的 4×4 变换矩阵 |
| `creo_component_coordinates` | 在总装坐标系中读取组件原点与三个单位轴方向 |
| `creo_component_bounds` | 返回组件局部包络、总装坐标下的保守包络和三轴尺寸。空路径选择根装配 |
| `creo_component_mass_properties` | 读取实例在总装中的质心、惯量、主轴和质量属性 |
| `creo_assembly_mass_properties` | 读取整机质量、体积、质心和惯量，提示核对组件材料 |
| `creo_new_part` | 新建毫米制零件。默认 `part_type: "solid"`，钣金件用 `part_type: "sheet_metal"` |
| `creo_copy_part` | 将受管零件按 `new_name` 复制到独立模型并生成初始版本 |
| `creo_sketch_constraints` | 读取草图几何约束、引用、关系及截面和特征的尺寸映射 |
| `creo_set_sketch_ratio` | 用原生关系保持矩形的 `height_per_width`，传 0 解除 |
| `creo_redefine_features` | 预检或批量修改驱动尺寸，支持按 ID 或符号选择 |
| `creo_flip_extrusion` | 反向重定义没有下游引用的拉伸，保留特征 ID |
| `creo_feature_state` | 预检、抑制或恢复独立特征，检查 `blocking_ids`，避免级联修改 |
| `creo_ring_sketch` | 创建同心双圆，使用 `outer_diameter_mm` 和 `inner_diameter_mm` |
| `creo_linear_pattern` | 以直孔和基准面为输入，创建一维或二维原生阵列 |
| `creo_mirror_quilt` | 用 `quilt_id` 和 `datum_plane_id` 创建关联曲面组镜像 |
| `creo_thicken` | 按 `thickness_mm` 加厚曲面组，`side` 可选 `one`、`two`、`both` |
| `creo_sheet_metal_info` | 读取钣金板厚、材料、当前包络尺寸和可用的折弯展开长度 |
| `creo_export_bom` | 导出汇总及实例级 BOM，支持 XLSX、CSV 和 JSON |
| `creo_model_snapshot` | 记录当前零件或装配的快照，返回会话内可用的快照编号 |
| `creo_compare_snapshots` | 比较两份快照，输出 HTML 和 JSON 变更报告 |
| `creo_export_model` | 导出 STEP、IGES、二进制 STL 或原生备份 |
| `creo_create_drawing` | 生成 A3 原生三视图、引用备份和可用时的 PDF |
| `creo_release_package` | 同批输出模型、快照、操作记录、装配 BOM 及校验清单 |
| `creo_new_assembly` | 新建毫米制原生设计装配 |
| `creo_assembly_add_component` | 将已有零件或子装配按初始平移和 XYZ 欧拉旋转放入装配，可将组件固定 |
| `creo_rectangle_sketch` | 在 XY、平面实体面或已有基准面创建矩形草图，修改宽高时保持指定中心 |
| `creo_line_sketch` | 在选定平面按两个端点创建直线草图，返回草图特征 ID 和 `curve_id` |
| `creo_circle_sketch` | 在选定平面按 `diameter_mm` 创建可编辑的闭合圆，返回草图特征 ID 和 `curve_id` |
| `creo_arc_sketch` | 在选定平面按 `radius_mm`、`start_angle_deg` 和 `sweep_angle_deg` 创建可编辑的开口圆弧，返回草图特征 ID 和 `curve_id` |
| `creo_datum_axis` | 创建平行 X、Y 或 Z 的原生基准轴，返回 `axis_id`。Z 轴穿过原点 |
| `creo_extrude` | 引用闭合平面草图创建实体盲拉伸，支持同心环形双轮廓 |
| `creo_extrude_cut` | 引用闭合平面草图，沿草图平面的一侧做原生拉伸切除，支持盲切和贯穿 |
| `creo_revolve` | 引用已有的 XY 闭合草图和共面轴，按指定角度创建实体或旋转曲面 |
| `creo_sweep` | 沿一条草图直线、单段开口圆弧或实体直边扫描固定直径的圆截面，支持实体和曲面 |
| `creo_fill_surface` | 从已有平面闭合草图创建原生填充曲面，保留草图关联 |
| `creo_extrude_surface` | 从开放或闭合草图创建侧壁曲面，支持草图正反法向及平行 XY 时的 ±Z |
| `creo_through_hole` | 在拉伸顶面创建可编辑直通孔；支持边缘相对定位和绝对模型坐标定位 |
| `creo_hole` | 在指定平面实体面上，沿面法向往实体内创建原生直通孔或盲孔 |
| `creo_slot_cut` | 在任意平面实体面创建带半圆端的原生长圆槽切除；支持盲切和贯穿 |
| `creo_chamfer` | 按 `edge_id` 对单条边创建原生等距 D×D 倒角，距离由 `distance_mm` 指定 |
| `creo_round` | 按 `edge_id` 对一条实体边创建原生定半径圆角，半径由 `radius_mm` 指定 |
| `creo_circular_pattern` | 用 `seed_feature_id`、`axis_id` 和 `count` 创建原生单排等间距整圆孔阵列，返回阵列头的特征 ID |
| `creo_set_pattern_count` | 按 `seed_feature_id` 修改整圆孔阵列的总数，保留阵列头和种子孔的特征 ID |
| `creo_sheet_metal_base_wall` | 用已有的 XY 单闭环草图创建带 `thickness_mm` 的首个原生平面壁，矩形已通过实机验证 |
| `creo_sheet_metal_flange` | 沿外轮廓直边创建整边折边，输入 `height_mm`、`angle_deg` 和内半径 `radius_mm` |
| `creo_sheet_metal_flat_pattern` | 按 `fixed_surface_id` 固定一张平面钣金面，创建原生平整形态 |
| `creo_geometry` | 查询实体面的几何和朝向。可选查询轮廓边、基准面、基准轴、草图曲线和曲面组 |
| `creo_inspect` | 读取原生特征、父级关系、驱动尺寸、草图坐标系、体积和包围盒等零件属性 |
| `creo_set_dimension` | 按尺寸 ID 或精确 symbol 修改驱动尺寸并再生。长度、直径和半径用 `value_mm`，角度用 `value_deg` |
| `creo_save_part` | 保存零件并返回版本文件路径 |
| `creo_open_part` | 打开已保存的零件；`reload: true` 从磁盘重新加载并拒绝覆盖未保存修改 |
| `creo_assembly_inspect` | 读取当前装配层级的组件、组件类型、放置状态、欠约束状态、约束数量、FIX 状态和位姿矩阵 |
| `creo_assembly_geometry` | 按组件路径读取局部面、基准面、轴、坐标系等几何引用 |
| `creo_assembly_set_constraints` | 整组设置或替换直属组件的原生放置约束，支持 Mate、Align、Insert、偏移、Orient 和坐标系对齐 |
| `creo_assembly_get_constraints` | 查询组件的原生约束、引用路径、几何 ID、基准侧、偏移和放置状态 |
| `creo_assembly_bom` | 汇总零件和子装配数量，并递归列出组件实例路径与状态 |
| `creo_assembly_interference` | 用 Creo 精确检查零件实体干涉，返回冲突实例路径和重叠体积 |
| `creo_minimum_distance` | 测量两个零件实例的最小实体间隙，给出总装坐标系下的最近点或重叠体积 |
| `creo_assembly_clearance` | 按阈值检查全装配或指定分支，排除明确指定的零件对，按风险和间距排序 |
| `creo_keepout_check` | 检查已有禁布实体与指定分支或全装配中其他零件的穿透、接触和安全距离 |
| `creo_focus_pair` | 在专用会话中同时高亮两个零件实例，定位最近点或显示两件全貌，可附截图和报告 |
| `creo_assembly_create_exploded_view` | 用按顺序执行的平移创建命名爆炸视图，或替换已有视图的动作 |
| `creo_assembly_show_exploded_view` | 显示指定的原生命名爆炸视图 |
| `creo_assembly_unexplode` | 恢复正常装配显示，保留已定义的爆炸视图 |
| `creo_assembly_exploded_views` | 查询当前爆炸状态及已命名视图的动作与组件路径 |
| `creo_save_assembly` | 保存原生 `.asm` 装配 |
| `creo_open_assembly` | 打开已保存的装配；`reload: true` 从磁盘重新加载并拒绝覆盖未保存修改 |

### 多层装配与质量属性

先调用 `creo_assembly_tree` 获取路径。对同一子装配的两次插入，内部零件的特征 ID 可能相同，完整路径不同。按路径读取可保留各实例自己的位姿。`creo_component_search` 的参数可以组合使用，例如只查某个分支下带有指定描述的活动零件。

```json
{
  "assembly": "ASM-FIXTURE-B-01",
  "under_path": [43],
  "model_type": "part",
  "status": "active",
  "parameter_name": "DESCRIPTION",
  "parameter_value": "安装支架",
  "include_bounds": true,
  "include_mass": true,
  "limit": 10
}
```

- `query` 按名称片段匹配。`under_path` 只查该实例的后代。`status` 支持 `all`、`active`、`suppressed`、`unavailable`。抑制项保留路径，`position` 为空。`feature_status` 保留 Creo 数值状态码。`complete` 表示基础 BOM 的完整性，个别实例空间信息不可用时检查其 `spatial_error`、`bounds_error` 或 `mass_error`。
- `parameter_name` 查询已加载模型是否有该参数。`parameter_value` 为可选字符串，文本按完整值匹配，忽略英文大小写，数值使用参数自身单位，布尔值传 `"true"` 或 `"false"`。读取参数详情时，用 `creo_model_parameters` 传 `model`，若从总装出发，指定 `model_type: "assembly"` 和 `component_path`。返回项含 `name`、`type`、`value`、`unit`，单项异常可查看 `value_error` 或 `unit_error`。
- 装配树、组件搜索和模型参数均支持 `offset` 和 `limit`，从 0 开始，每页默认 50 条，最多 100 条。`total` 为筛选后的条数。用 `next_offset` 获取下一页，直到返回 `null`。大装配建议先按名称或路径缩小范围，再开启 `include_bounds` 和 `include_mass`，避免单次查询时间过长。
- `position` 使用行向量约定，点按 `[x,y,z,1] × position` 转换。前三行的前三列对应局部 X、Y、Z 轴在总装中的方向，第 4 行前三列是以 mm 计的原点。空间查询要求毫米制和刚性变换。`local_bounds_mm` 为局部包络，`bounds_mm` 由局部包络八角变换后取各轴极值，旋转后可能比实际外形大。`size_mm` 是总装坐标下的三轴尺寸，精确干涉应另用 `creo_assembly_interference` 检查。
- `mass_kg` 单位为 kg，`volume_mm3` 为 mm³，`centroid_mm` 为根坐标下的质心，`local_centroid_mm` 为模型局部质心。`cg_inertia_kg_mm2` 和 `origin_inertia_kg_mm2` 分别为关于质心和根坐标原点的惯量张量。`principal_axes` 每行一个单位方向，和 `principal_moments_kg_mm2` 同序。总装质量直接读取 Creo 计算结果，避免把子装配与内部零件重复累加。

首次计算零件质量属性时，即使模型已保存，M250 也可能把模型标为已修改，还可能将未赋的密度初始化为 1。`creo_inspect` 为兼容既有调用默认计算体积和质心。v2.2 可传 `include_mass: false` 跳过计算，保留特征树、驱动尺寸和包络。需要体积、质量和惯量时可显式传 `true`。查询不会自动保存这些变化。旧插件不支持跳过零件质量计算，请升级后再采集默认零件快照。

**先核实材料密度再使用质量结果。** `density_status` 为 `possible_default` 时，Creo 可能在使用模板默认密度 1。`mmNs` 的质量单位是吨，默认密度会产生极大的质量数值。`unassigned` 和 `invalid` 返回空质量与惯量。`unverified` 和 `assembly_unverified` 表示密度尚未核实，需逐件确认材料后再采用质量、质心和惯量。`assigned` 表示读到了非默认的正密度，仍需检查材料是否符合实际。

### 装配组件与约束

先创建公制装配，再用 `creo_assembly_add_component` 插入已打开或已保存在 `session/models` 的零件与子装配。`fixed: true` 可为首件建立原生 FIX，其余组件可先给出毫米平移和 `rotation_x_deg`、`rotation_y_deg`、`rotation_z_deg` 初始角度。`creo_assembly_inspect` 列出直属组件和组件到所属装配的 4×4 位姿矩阵，平移位于第 4 行。

组件路径从当前调用的根装配出发，逐层填写组件特征 ID。`[]` 选中根装配，`[40]` 选中直属组件，`[40, 42]` 选中第 40 号子装配中的第 42 号组件。先用 `creo_assembly_inspect` 或 `creo_assembly_bom` 取路径，再用 `creo_assembly_geometry` 的 `component_path` 查看该模型的局部几何。默认返回基准引用。引用中的 `id` 使用 `surfaces`、`datum_planes`、`axes` 或 `coordinate_systems` 对应条目的几何 ID。每条几何记录所附的 `feature_id` 用于追溯父特征。

`creo_assembly_set_constraints` 一次替换目标组件的整组放置约束，接受 1 到 16 条。`component_id` 是直属组件的特征 ID。要修改子装配内部的组件，可将该子装配作为目标装配，对它的直属组件调用。`component_reference` 使用目标组件自身模型的几何。`assembly_reference.path` 可以留空以引用根装配，也可以填写其他组件的嵌套路径。`side` 用于基准面，默认 `yellow`，可选 `red` 或 `none`。实体面、轴和坐标系默认 `none`。

| 约束 `type` | 几何和作用 |
| --- | --- |
| `mate` | 配对两个平面。也可选同类型的圆柱面、圆锥面或圆环面，由 Creo 求解 |
| `align` | 对齐两个平面或两根基准轴 |
| `mate_offset`、`align_offset` | 对两个平面应用带符号的 `offset_mm`，符号按 Creo 的原生约束方向解释 |
| `insert` | 用圆柱面、圆锥面或圆环面建立同轴关系，例如销和孔。轴向与转动自由度可由其他兼容约束控制 |
| `orient` | 用两个平面约束方向 |
| `csys` | 对齐两个坐标系 |

下面是 `creo_assembly_set_constraints` 的参数示例。将第 49 号板的底面 Mate 到子装配内底座的顶面，再用两个根装配基准面 Align 定位板件。示例数字需替换成当前模型查询得到的 ID。

```json
{
  "assembly": "fixture",
  "component_id": 49,
  "constraints": [
    {
      "type": "mate",
      "assembly_reference": { "path": [40, 42], "kind": "surface", "id": 81 },
      "component_reference": { "kind": "surface", "id": 35 }
    },
    {
      "type": "align",
      "assembly_reference": { "kind": "datum_plane", "id": 4 },
      "component_reference": { "kind": "datum_plane", "id": 4 }
    },
    {
      "type": "align",
      "assembly_reference": { "kind": "datum_plane", "id": 6 },
      "component_reference": { "kind": "datum_plane", "id": 6 }
    }
  ]
}
```

要编辑板件的配对距离，查询 `creo_assembly_get_constraints`，把第一条改为 `mate_offset` 并设置 `offset_mm`，连同两条 Align 一起提交。提交时使用表中定义的约束类型和引用字段。对轴、坐标系和实体面省略 `side`，查询结果可能显示 Creo 为该引用保存的原生方向值。再查询 `underconstrained` 确认剩余自由度，用 `creo_assembly_inspect` 核对实际位姿。

同一装配中的第 50 号销可以用孔壁与销外圆柱面做 Insert。

```json
{
  "assembly": "fixture",
  "component_id": 50,
  "constraints": [
    {
      "type": "insert",
      "assembly_reference": { "path": [40, 42], "kind": "surface", "id": 95 },
      "component_reference": { "kind": "surface", "id": 76 }
    }
  ]
}
```

### 递归 BOM 与实体干涉

两个工具都用 `{"assembly":"fixture"}` 调用。

- `creo_assembly_bom` 的 `items` 按模型名和类型汇总各层零件与子装配。`quantity` 计入模型可识别的活动与未再生实例，`available_quantity` 计入活动且可读取的实例。`occurrences` 逐个返回 `path`、`model`、`model_type`、`status`、`available`。重复插入同一子装配时，各分支的实例路径和数量分别计入。抑制或非活动实例保留路径记录，汇总跳过这一分支。活动实例缺失、无法识别或尚未再生时，`complete` 为 `false`。
- `status` 使用 Creo 特征状态码。`0` 为活动，`1` 为非活动，`2` 至 `5` 依次为族表、简化表示、Pro/PROGRAM 和常规抑制，`6` 为等待再生，`-1` 为状态不可用。
- `creo_assembly_interference` 对主表示下完成放置的静态装配执行精确的零件实体干涉检查。在 Creo 中编辑后先完成再生，分析使用已再生的几何和装配位置。精确计算会排除仅相切的接触。`pair_count` 是干涉对数。每条 `pairs` 记录包含 `first` 和 `second` 的模型名、组件路径及 `volume_mm3`。Creo 无法计算某对的重叠体积时，该对的 `volume_mm3` 为 `null`。若当前正在显示爆炸视图，先调用 `creo_assembly_unexplode`，再进行干涉检查。

### 装配间隙与禁布区

> 检查已打开的总装中所有单机与侧板的间隙，要求至少 3 mm。列出穿透、接触候选和低于阈值的零件对，按严重程度和间距排序。给出每个实例的路径、最近点及计算失败清单，生成一份中文报告。

先用 `creo_assembly_tree` 或 `creo_component_search` 核对实例路径。路径从顶层装配开始，每一级填写该层组件的特征 ID。下表中的装配名、ID 和阈值仅为示例。

| 场景 | 工具 | 调用参数 |
| --- | --- | --- |
| 测量两次插入同一子装配后的两个零件 | `creo_minimum_distance` | `{"assembly":"fixture","first_path":[40,40],"second_path":[43,40]}` |
| 全装配筛查，保留当前视角并生成报告 | `creo_assembly_clearance` | `{"assembly":"fixture","threshold_mm":3,"report":true}` |
| 检查一个分支与侧板，排除一对已核实的接触件 | `creo_assembly_clearance` | `{"assembly":"fixture","first_path":[40],"second_path":[44],"threshold_mm":3,"exclude_pairs":[{"first_path":[40,40],"second_path":[44]}]}` |
| 检查预留空间与一个子装配 | `creo_keepout_check` | `{"assembly":"fixture","keepout_path":[45],"under_path":[40],"threshold_mm":2}` |
| 定位最近点并导出带图报告 | `creo_focus_pair` | `{"assembly":"fixture","first_path":[40,40],"second_path":[44],"threshold_mm":4,"mode":"nearest","screenshot":true,"report":true}` |

**检查范围**

- 要求毫米制、刚性放置、主表示、非爆炸、非动态、BOM 完整且已完成再生。编辑后先在 Creo 中完成再生，再重新检查。读取不会自动再生。遇到 `regenerate_assembly_and_components_before_clearance` 时，请核对总装、子装配和零件的再生状态。某些带循环引用或分析特征的装配可能持续处于待再生状态。
- `creo_minimum_distance` 和 `creo_focus_pair` 要求两个不同的末级零件实例。批量检查的 `first_path` 和 `second_path` 各自可指向零件或整个分支，省略或 `[]` 代表总装。重复组合只检查一次，跳过自身。
- `keepout_path` 必须指向装配里已有的单个实体零件，例如接插件维护空间的占位实体。检查对象为 `under_path` 下的活动零件，默认检查其余全部零件。禁布实体始终是结果中的 `first`。检查基于当前位置，不会创建占位体，也不评估运动轨迹或拆装通道。
- 两项批量检查均可用 `exclude_pairs` 排除最多 16 对范围内的末级零件实例，正反顺序等效。**排除整对零件也会跳过两者其他面的干涉**，不能用来仅豁免某一安装面。重复、路径错误或超出范围的排除项会报错。
- `threshold_mm` 取值 0 到 100000 mm，单对测量和定位默认 0，批量检查必填。仅检查实体，曲面组和网格不参与。没有实体的零件不计为通过。

**如何判断结果**

先看 `complete`、`counts.failed` 和 `pair_count`。没有可检查的零件对或计算不完整时，不能认定间隙达标。完整检查中，`pairs[0]` 是最需要复核的实测零件对。距离、坐标和重叠体积均来自当前 Creo 模型，结果受几何精度影响，临界值请按工程公差复核。

| `status` | 含义 |
| --- | --- |
| `interference` | 检出正重叠体积，`volume_mm3` 单位为 mm³。间隙记 0，`points_mm` 为空 |
| `contact_candidate` | 无正重叠体积且距离接近 0（不超过 1e-8 mm），需结合安装关系判断 |
| `insufficient` | 存在正间隙，低于阈值。比较时留出 1e-9 mm 的浮点误差 |
| `pass` | 达到阈值。正间隙等于阈值时通过 |
| `failed` | 批量检查中该对无法计算。查看 `stage` 和 `code`，结果标记 `complete: false`。单对测量失败直接报错 |

`pair_count` 是排除后实际检查的组合数，等于 `screened_count + measured_count`。包络间距下界同时超过阈值和当前实测最小值时，后续更远的组合只计入 `screened_count` 和 `counts.pass`。`pairs` 只列出进入原生测量的组合，穿透优先，失败记录在最后。`points_mm` 的两个点对应 `first` 和 `second`，坐标均相对顶层装配。单次上限为 100000 对候选、512 对实测。超过限制或遇到超时时，按分支缩小范围，检查跨分支组合时也要分别指定两端。

**跟焦、截图与报告**

- 普通窗口支持上述三种测量和 `report: true`，不移动视角。`creo_focus_pair` 或任一工具的 `screenshot: true` 需要在专用会话中先新建或打开目标装配。请求截图时自动定位排序后的第一对成功测量结果。
- `mode: "nearest"` 默认围绕最近点留出局部空间，`mode: "pair"` 取两件整体。穿透或无有效最近点时取两件整体。两种模式都保留观察方向，缩放最高 10 倍。`view.applied` 记录实际使用的 `nearest`、`pair` 或 `fit`。窗口重绘可能清除临时标记，可再次定位。原生 JPEG 可能省略测距辅助线，准确端点以 `points_mm` 为准。
- `report` 和 `screenshot` 默认为 `false`，可单独请求。输出在当前会话的 `reports` 目录。`report.html_path` 是可打印的离线中文报告，包含成功截取的 JPEG。`report.json_path` 保留原始读数，`screenshot_path` 指向原图。报告或截图写入出错时检查 `report_error` 或 `screenshot_error`。分享前请核对模型名称、路径和截图内容。

### 命名爆炸视图

`creo_assembly_create_exploded_view` 接受 1 到 32 个平移动作，按数组顺序执行。`path` 选中直属或嵌套组件。`x_mm`、`y_mm`、`z_mm` 以根装配坐标系为准，省略的分量为零，每个动作至少有一个非零分量。默认立即显示新视图，可用 `activate: false` 创建并保留当前显示状态。修改已有视图时，用原名称和 `replace: true` 提交完整的动作列表。

```json
{
  "assembly": "fixture",
  "name": "service_view",
  "moves": [
    { "path": [49], "z_mm": 45 },
    { "path": [50], "x_mm": 20, "z_mm": 30 }
  ]
}
```

用 `creo_assembly_exploded_views` 读取 `exploded`、`active_name` 以及各命名视图中的动作。平移动作中，`direction` 乘以 `value` 即对应的毫米平移向量。用 `creo_assembly_unexplode` 恢复正常显示，或用 `creo_assembly_show_exploded_view` 传入 `assembly` 和 `name` 再次显示。保存装配后，可以用 `creo_open_assembly` 的 `reload: true` 重开，并按名称显示保存的视图。

### 模型保存

默认零件目录为 `session/models`。Creo 为每次保存生成 `.prt.N` 版本。若要修改手头的零件，可以把独立的毫米制 `.prt` 副本放入该目录，再按模型名打开。`reload: true` 会重新读取磁盘上的版本，并拒绝覆盖会话中尚未保存的修改。

重开当前显示的零件时，Creo 会短暂切换到公制模板，读盘完成后切回目标零件。

装配同样保存在会话的 `models` 目录，版本文件为 `.asm.N`。装配通过相对模型名引用组件，复制装配时需要带上关联的零件和子装配文件。将装配及其引用文件放在同一个 `models` 目录后，可以先用 `creo_open_assembly` 打开总装，再用 `creo_open_part` 打开随总装加载的零件。若同名零件来自其他目录，插件会拒绝接管。需要试改时，用 `creo_copy_part` 建立副本，装配仍引用原零件。

### 坐标和参数语义

- 草图可传 `surface_id` 或 `datum_plane_id`，每次最多选一项。不传时使用模型 XY。`surface_id` 取自 `creo_geometry.surfaces[].id` 的平面实体面。`datum_plane_id` 取自 `include_references: true` 返回的 `datum_planes[].id`，同一条记录的 `feature_id` 可用于核对父级关系。
- 指定平面时，草图工具的 `*_x_mm` 和 `*_y_mm` 分别是沿该平面 `u_axis` 和 `v_axis` 的毫米偏移，以 `origin_mm` 为起点。矩形、圆和圆弧的中心默认为局部 `(0, 0)`。矩形的 Creo 特征关系保持指定中心，宽高通过 `RECT_WIDTH_*` 和 `RECT_HEIGHT_*` 修改。
- 圆的直径通过 `CIRCLE_DIAMETER_*` 修改。圆弧从 +U 向 +V 计角，默认 XY 的方向是从 +X 向 +Y。`start_angle_deg` 范围为 `[-360, 360]`，`sweep_angle_deg` 范围为 `(0, 360)`。用 `ARC_RADIUS_*` 和 `ARC_SWEEP_*` 修改半径和扫过角度。
- 实体拉伸和切除的 `direction` 支持 `+normal`、`-normal`，方向以草图创建结果和 `creo_inspect` 中的 `section_frame.normal` 为准。默认 `auto` 在平行 XY 的草图上沿模型 +Z，在其他平面上沿 `+normal`。显式 `+z` 和 `-z` 用于平行 XY 的草图。
- 平面实体面的 `outward_normal` 指向实体外部。把它与 `section_frame.normal` 点乘，正值时向外拉伸选 `+normal`、向内切除选 `-normal`，负值时方向互换。实体拉伸深度可用 `EXTRUDE_DEPTH_*` 修改。切除从草图平面开始，`depth_mm` 默认为 0（贯穿），正值为盲切，可用 `CUT_DEPTH_*` 修改。
- `creo_datum_axis` 的 `offset_mm` 默认是 0。`direction: "x"` 以 Y 坐标偏置，`direction: "y"` 以 X 坐标偏置。`direction: "z"` 通过原点，`offset_mm` 只能是 0。旋转引用单个闭合轮廓和共面轴，轮廓应位于轴的同一侧。旋转角范围为 `(0, 360]`，通过 `REVOLVE_ANGLE_*` 和 `value_deg` 修改。
- 扫描只接受一个轨迹 ID。草图直线或单段开口圆弧用 `curve_id`，实体直边用 `edge_id`。截面保持圆形。用 `SWEEP_DIAMETER_*` 修改截面直径，直线长度用 `LINE_LENGTH_*` 修改，圆弧半径和扫过角度用 `ARC_RADIUS_*` 和 `ARC_SWEEP_*` 修改。实体直边扫描引用横向基准面来确定截面方向。旋转和扫描均默认 `output: "solid"`，曲面模式用 `output: "surface"`。
- 填充曲面的边界随闭合草图尺寸更新。曲面拉伸保留侧壁，深度用 `SURFACE_DEPTH_*` 修改。
- `creo_geometry` 的 `include_edges` 返回轮廓和边，`include_references` 返回 `datum_planes`、`axes` 和 `curves`，`include_quilts` 返回 `quilts`。曲面组的每个面报告所属特征、面积和可取得的几何数据。按曲面面 ID 查询时同时设置 `include_quilts: true`。
- Creo 可能把完整的圆轮廓拆为多段 `arc`，也可能返回一条 `circle`。闭合草图交给拉伸或切除时使用草图的 `feature_id`。检查整个轮廓时，按草图特征 ID 查询所有曲线，结合 `center_mm`、`radius_mm` 和弧长识别各段。选实体外缘时，在目标平面的 `outer: true` 轮廓中查找圆或圆弧边。
- `creo_through_hole` 默认 `placement: "edge_offset"`。`x_mm`/`y_mm` 是创建时的模型 XY 坐标；Creo 将其转换成相对矩形左/下边的尺寸，因此板件以后变宽或变高时孔保持相同边距，兼容旧调用。
- `placement: "datum_xy"` 时，`x_mm`/`y_mm` 是模型绝对坐标。该分支引用原点基准面，并读取圆柱面轴线校验坐标。板件改为 90 × 60 mm 后，原孔仍位于 `(11, -6)`。编辑该孔的 `HOLE_OFFSET_Y_*`，将偏移大小从 6 改为 9 mm，孔轴移至 `(11, -9)`。
- `creo_hole` 通过 `surface_id` 选择平面实体面。`center_u_mm` 和 `center_v_mm` 是相对该面的 `origin_mm` 沿 `u_axis`、`v_axis` 的偏移。孔口圆周需落在选中面的实体范围内。`depth_mm` 默认为 0，表示贯穿。正值创建有平底的原生直盲孔。
- `creo_hole` 从已有基准面或轮廓直边获得两条定位引用：一条控制面内 U 方向，一条控制面内 V 方向。基准面的法向与对应偏移方向一致，外轮廓直边需垂直于对应偏移方向；方向贴齐时会生成原生对齐约束，因而可能没有可编辑的偏移尺寸。用 `HOLE_DIAMETER_*` 和 `HOLE_DEPTH_*` 修改孔径和盲孔深度，用 `HOLE_OFFSET_U_*`、`HOLE_OFFSET_V_*` 修改两条定位引用的距离。修改后可用 `creo_geometry` 查询孔轴坐标。
- 圆形法兰顶面的种子孔可以用 `creo_hole`。输入顶面 `surface_id`，将模型坐标换算为面内 U/V，编辑时使用实际生成的 `HOLE_OFFSET_U_*` 或 `HOLE_OFFSET_V_*`。也可以用 `creo_through_hole`，设置 `placement: "datum_xy"` 并传入模型 X/Y 坐标，编辑时使用 `HOLE_OFFSET_X_*` 或 `HOLE_OFFSET_Y_*`。`creo_circular_pattern` 沿所选轴对种子孔做 360° 单排等间距阵列。创建和编辑的 `count` 都是 2 到 100 的整数，包含种子孔。`creo_set_pattern_count` 同时更新孔数与角间距，均布角间距为 `360° ÷ count`。`creo_inspect` 用 `pattern_role` 标记 `header`、`seed` 和 `member`，以 `pattern_id` 和 `seed_feature_id` 关联各项，并在阵列头报告 `pattern_count`。
- 对中心在原点、沿 Z 轴阵列且种子孔位于 `(x, 0)` 的法兰，孔中心分布圆直径为 `2 × |x|`。以种子孔特征 ID 和 `HOLE_OFFSET_X_*` 的实际符号调用 `creo_set_dimension`，可在保持孔径和孔数的同时移动整排孔。`HOLE_OFFSET_X_*` 从 27 改为 31 mm 时，分布圆直径从 54 改为 62 mm。
- `creo_slot_cut` 的 `center_u_mm`/`center_v_mm` 使用 `creo_geometry` 返回的目标平面局部 `u_axis`/`v_axis`；`angle_deg` 在该局部坐标系内旋转。`depth_mm: 0` 表示贯穿，正值表示盲切。
- 槽特征内部保留可编辑 Sketcher 草图，驱动 symbol 为 `SLOT_RUN_*`、`SLOT_WIDTH_*`，盲切深度为 `SLOT_DEPTH_*`。输入的 `length_mm` 是槽的总长，`SLOT_RUN_*` 是两端圆弧圆心间的直线段长度（总长减槽宽）。
- 倒角的边 ID 来自 `creo_geometry`，查询时开启 `include_edges`。用 `creo_inspect` 找到 `CHAMFER_DISTANCE_*` 后可修改倒角距离并再生。
- 圆角同样使用 `include_edges: true` 返回的 `edge_id`。用 `creo_inspect` 找到 `ROUND_RADIUS_*` 后，可按 `value_mm` 修改驱动半径。
- 钣金使用 Creo 随附的公制 `mmns_part_sheetmetal.prt` 模板。首壁关联已有草图，同一草图的宽高修改会驱动壁轮廓。
- 折边可从 `sheet_role: "driving"` 的平面钣金面选取 `outer: true` 轮廓中的自由直边。`height_mm` 表示折边矩形截面的高度。创建平整形态前重新查询几何，选择基础壁的大平面作为固定面。
- `creo_inspect` 的尺寸 `unit` 为 `mm` 或 `deg` 时，使用对应的修改参数。首壁的板厚为 `SHEET_THICKNESS_*`，折边高度为 `SHEET_FLANGE_HEIGHT_*`。可唯一定位的折弯角和内半径分别标记为 `SHEET_BEND_ANGLE_*` 和 `SHEET_BEND_RADIUS_*`。遇到同值的候选尺寸时，Creo 保留原始尺寸符号，可通过 `dimension_id` 修改已确认的尺寸。

> 用 `creo2-m250` 新建毫米制钣金件，画 80 × 50 mm 的 XY 矩形，生成 2 mm 厚的首壁。在一条 80 mm 外直边上做 18 mm 高、90°、内半径 3 mm 的折边。固定基础壁平面，生成平整形态并保存原生零件。

> 用 `creo2-m250` 新建 `ring_sector`，在 XY 画 20 × 10 mm 矩形。在 X = −20 mm 处建立平行 Y 的基准轴，围绕它旋转 120° 成实体。保存后重开，把旋转角改成 180°，检查体积和特征树。

> 用 `creo2-m250` 新建 `bracket_01`。从 XY 上的 60 × 48 mm 矩形向 +Z 拉伸 24 mm。在顶面 Y = 24 mm 的长边做 8 mm 等距倒角。用 `creo_geometry` 找到 X = 30 mm 的侧面和倒角斜面。在侧面模型坐标 `(30, -7, 11)` 处画 12 × 8 mm 矩形，沿侧面向外拉伸 7 mm。在斜面模型坐标 `(9, 20, 20)` 处画 Ø5 mm 圆，沿斜面向内盲切 3 mm。将这两个中心换算到各自平面的局部 U/V 坐标。保存再重开，把凸台草图宽度改成 16 mm，把盲切深度改成 5 mm，并检查几何和父级引用。

> 在同一个支架上用 `creo_hole` 新增两个原生孔。在 X = 30 mm 的侧面 `(30, 12, 10)` 做 Ø6 mm、深 8 mm 的盲孔。在倒角面 `(-12, 20, 20)` 做 Ø4.125 mm 通孔。用 `creo_geometry` 将模型坐标转换为各自平面的局部 U/V 坐标。保存重开后，把盲孔改为 Ø8 mm、深 10 mm，并把中心移到 `(30, 15, 12)`，再核对孔轴。

### 圆形法兰示例

把这段请求复制给已连接 `creo2-m250` 的 Agent。

```text
新建毫米制实体 flange_01，用 creo_circle_sketch 在 XY 原点绘制 Ø90 mm 圆。
用圆草图的 feature_id 向 +Z 拉伸 12 mm，并用 creo_datum_axis 创建穿过原点的 Z 轴。
用 creo_through_hole 在拉伸顶面创建一个 Ø6 mm 通孔，placement 设为 datum_xy，孔中心为 (27, 0) mm。
用该孔的 feature_id 和 Z 轴的 axis_id 做四孔整圆阵列，四孔包含种子孔。
查询包含边的几何，在 Z=12 mm 顶面的外轮廓中选取一条 Ø90 mm 的圆或圆弧边，用 creo_round 创建 R2 圆角。
保存后从磁盘重新加载，用 creo_set_pattern_count 把总孔数改为 6，保留阵列头和种子孔的特征 ID。
从 creo_inspect 获取种子孔的 HOLE_OFFSET_X_* 符号，将该尺寸改为 31 mm，使六孔均布在 Ø62 mm 的分布圆上。
检查特征树、孔数和孔位，再保存原生零件。
```

建模会话应放在可信的本地目录，因为能写入 `session/queue` 的程序可以提交该会话的建模指令。

## Creo TOOLKIT API 层

MCP 客户端通过标准输入输出连接 `server.mjs`。在专用会话中，Node.js 服务把请求写入会话队列，Creo 进程中的 C TOOLKIT 插件读取队列并调用原生 API。普通窗口查询使用独立的只读程序。

- `reader.cpp` 用 `ProEngineerConnect` 连接唯一匹配的本机 Creo，核对版本，用 `ProMdlInit` 按名称定位已加载的零件或装配，读取后调用 `ProEngineerDisconnect`。
- 会话和文件：`ProMdlLoad`、`ProMdlCopy`、`ProMdlSave`、`ProMdlErase`、`ProMdlInit`。
- 特征树：`ProFeatureWithoptionsCreate`、`ProFeatureWithoptionsRedefine`、`ProFeatureElemtreeExtract`、`ProFeatureParentsGet`、`ProFeatureDimensionVisit`。
- 草图和尺寸：`ProSectionEntityAdd`、`ProSectionConstraintCreate`、`ProSecdimCreate`、`ProSecdimValueSet`、`ProSectionRegenerate`、`ProDimensionValueSet`。
- 轴阵列使用 `ProPatternCreate`、`ProPatternHeaderGet`、`ProPatternLeaderGet` 和 `ProPatternMemberVisit`。
- 装配约束使用 `ProAsmcompConstraintsGet`、`ProAsmcompConstraintsSet` 和 `ProAsmcomppathTrfGet`。
- BOM 使用 `ProSolidFeatVisit`、`ProAsmcompMdlNameGet` 和 `ProAsmcompMdlGet` 递归读取组件特征。
- 精确干涉使用 `ProFitGlobalinterferenceCompute` 和 `ProFitInterferencevolumeCompute`。爆炸视图使用 `ProExpldstateCreate`、`ProExpldstateMovesSet`、`ProExpldstateActivate` 和 `ProAssemblyUnexplode`。
- `clearance_scan.c` 按实例路径配对并计算包络下界。`assembly_analysis.c` 用 `ProFitInterferenceCompute` 和 `ProFitClearanceCompute` 测量指定两件。双高亮和截图使用 `ProSelectionHighlight` 和 `ProRasterFileWrite`。`clearance-report.mjs` 输出 HTML 与 JSON。
- 几何和选取：`ProSolidSurfaceVisit`、`ProSolidAxisVisit`、`ProSolidQuiltVisit`、`ProQuiltSurfaceVisit`、`ProSurfaceContourVisit`、`ProEdgeXyzdataEval`、`ProReference`/`ProSelection`。
- 质量和校验：`ProSolidMassPropertyGet`、`ProSolidOutlineGet`、`ProFeatureStatusGet`、`ProSolidRegenerate`。
- `model_parameters.c` 通过 `ProParameterVisit`、`ProParameterScaledvalueGet` 和 `ProParameterUnitsGet` 读取模型参数。`spatial_properties.c` 负责单位换算、包络和惯量变换。
- `delivery.c` 用 `ProMdlBackup`、`ProIntf3DFileWrite`、`ProIntfSliceFileWithOptionsExport`、`ProDrawingFromTmpltCreate` 和 `ProPDFExport` 生成工程文件。`release-files.mjs` 和 `zip.mjs` 输出工作簿、报告及 ZIP，无须额外安装 Node 包。
- `view_focus.c` 用 `ProMdlWindowGet` 定位窗口，通过 `ProWindowRefit`、`ProViewMatrixGet` 和 `ProWindowPanZoomMatrixSet` 调整视图，完成重绘后调用 `ProWindowDeviceFlush`。

`bridge.c` 负责调度。草图和实体拉伸在 `sketch.c`，拉伸切除在 `cut.c`，基准轴和旋转在 `revolve.c`，扫描在 `sweep.c`，填充和拉伸曲面在 `surface.c`。孔阵列在 `pattern.c`，圆角在 `round.c`。孔、槽、倒角和钣金各有对应的实现文件。Agent 通过模型名、几何 ID 和设计尺寸调用这些命令。

## 为什么选这个 MCP

本仓库的 **本地 stdio MCP + Creo TOOLKIT bridge** 能创建原生 `PRO_FEAT_CURVE`、实体拉伸、孔和切除特征，保存重开后可按尺寸 symbol 继续编辑。同样可以生成原生 `.asm` 和组件特征，在 Creo 中编辑已保存的组件约束及命名爆炸视图。

MCP 负责传输请求和校验工具参数。Creo TOOLKIT 在 Creo 进程内生成几何、建立特征依赖并执行再生。

## 验证

没有 Creo 时，可以检查脚本和 MCP 握手、工具列表及参数校验。

```powershell
node --check .\server.mjs
node --check .\smoke.mjs
node --test .\desktop-read.test.mjs .\clearance-report.test.mjs .\engineering.test.mjs .\publication.test.mjs .\release-files.test.mjs
node .\smoke.mjs --session (Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString()))
```

如需只读实机验证，在单个普通 Creo 会话打开装配，替换下面的示例名。测试在临时目录模拟过期的会话记录，对比装配树顶层组件和 BOM 路径。建模测试 `smoke.mjs` 始终关闭普通窗口读取，仅在显式设置实机测试变量时创建模型。

```powershell
$env:CREO2_READ_ASSEMBLY = 'ASM-FIXTURE-B-01'
try { node --test .\desktop-read.test.mjs } finally { Remove-Item Env:\CREO2_READ_ASSEMBLY }
```

启动专用 Creo 测试会话后，先处理启动时的检索或恢复对话框。完整实机测试会在会话的 `models` 目录创建并保存实体、曲面、钣金和装配样件，检查特征、尺寸、约束和保存重开。完整测试和 `CREO2_DELIVERY_ONLY` 专项测试都会校验生成的 PDF，运行前请确认 A3 模板可用且能导出 PDF。日常出图时，PDF 为可选输出。

下面使用仓库的默认会话目录。自定义会话时，把 `$sessionDirectory` 改为启动 Creo 时指定的目录。

```powershell
$sessionDirectory = Join-Path (Get-Location).Path 'session'
$env:CREO2_LIVE_TEST = '1'
try { node .\smoke.mjs --session $sessionDirectory } finally { Remove-Item Env:\CREO2_LIVE_TEST }
```

在刚启动的专用测试会话中，可设置 `$env:CREO2_REOPEN_ASSEMBLY` 为测试装配名（不带扩展名），再运行 `node .\smoke.mjs --session $sessionDirectory`。该项优先于其他实机测试，要求装配和全部引用零件位于同一 `models` 目录。它按总装、零件、总装的顺序打开模型并复核 BOM，不保存模型。完成后用 `Remove-Item Env:\CREO2_REOPEN_ASSEMBLY` 清除变量。

若只运行装配实机用例，沿用同一个 `$sessionDirectory`。

```powershell
$env:CREO2_ASSEMBLY_ONLY = '1'
try { node .\smoke.mjs --session $sessionDirectory } finally { Remove-Item Env:\CREO2_ASSEMBLY_ONLY }
```

实机验收重点：

1. 80 × 50 mm 改为 90 × 60 mm 后，`bounds_mm` 中心仍为 `(0, 0)`。
2. `datum_xy` 孔的圆柱轴保持在 `(11, -6)`，`edge_offset` 孔保持距原有边缘的偏移。
3. 贯穿槽保存重开后仍可修改 `SLOT_WIDTH_*`。−20° 盲槽的 `SLOT_DEPTH_*` 从 4 改到 6 mm 后，实测切除体积随深度改变。
4. `reload: true` 遇到未保存的修改时，返回错误并保留当前模型状态。
5. 90 mm 长直边上的等距倒角从 2 改到 3 mm 后，实测材料去除量从 180 变为 405 mm³。保存重开后仍有原生倒角特征和驱动距离。
6. 80 × 50 mm 的基础壁厚度从 2 改到 2.5 mm 后，体积从 8,000 变为 10,000 mm³。验证 75° 改 90°、内半径 3 改 4.5 mm 时折弯几何随之更新。展开样件保存重开后仍可修改折边高度并重新生成。
7. 旋转实体从 120° 改到 180° 和 360°，体积按角度更新。旋转曲面保留草图和轴的依赖，重开后仍可修改角度并检查面积。
8. 扫描支持斜向草图直线、单段开口圆弧和实体直边。圆弧覆盖跨过 0° 的大圆弧与非基准角半圆，整圆轨迹被拒绝。重开后修改直线长度、圆弧半径和扫过角度、实体直径或曲面直径，体积或面积按尺寸更新。
9. 平面填充和曲面拉伸在重开后仍受原草图宽高驱动。修改拉伸深度后，侧壁面积和 +Z 端点随之更新。
10. 圆和开口圆弧检查圆心、半径和弧长。盲切与贯穿切除保留草图依赖，并按圆直径和盲切深度核对切除体积。覆盖修改圆直径、弧半径、扫过角度和盲切深度，以及保存重开后的再生。
11. Ø90 × 12 mm 法兰检查原点 Z 轴、Ø6 mm 孔的半径与柱面面积、孔中心分布和外缘 R2 圆角。覆盖保存重开、孔数从 4 改为 6、保留原阵列头与种子孔，以及分布圆直径从 54 改为 62 mm。用两孔的体积核对增孔造成的材料去除量。
12. 支架从垂直侧面拉出凸台，并在 45° 斜面做圆形盲切。保存重开后将凸台宽度从 12 改为 16 mm、盲切深度从 3 改为 5 mm。核对中心位置、端面、切除轴线、体积、特征 ID 和父级引用。用垂直基准面检查直线、圆弧、圆以及负 X 拉伸。
13. 在支架侧面加入原生直盲孔，在 45° 斜面加入 Ø4.125 mm 原生直通孔。保存重开后把盲孔从 Ø6 × 8 mm 改为 Ø8 × 10 mm，并将中心从 `(30, 12, 10)` 移到 `(30, 15, 12)`，再保存重开。核对特征 ID、父级引用、孔轴、平底位置和材料去除体积。非平面、超出面边界和突破厚度的孔口应返回错误。
14. 在 Ø68 × 12 mm 圆形法兰顶面用 `creo_hole` 创建位于 `(-22, 0, 12)` 的 Ø5 mm 通孔，再以原点 Z 轴做四孔阵列。保存重开后把种子孔的相关 `HOLE_OFFSET_U_*` 或 `HOLE_OFFSET_V_*` 从 22 改为 24 mm、直径改为 7 mm，确认四个孔仍保留原特征 ID，分布圆从 Ø44 变为 Ø48，并再次保存重开验证。
15. 新建两个带草图和拉伸的零件、创建毫米制装配，固定首件并插入第二件（平移 30/40/50 mm、绕 Z 轴旋转 90°）。检查 FIX 约束、组件树、4×4 位姿矩阵、保存重开后的旋转与平移以及组件零件的原生特征树。
16. 用嵌套孔壁和外圆柱面建立 Insert，用 Mate 和两条 Align 确定板件位姿。将 Mate 改为 −2 mm 的偏移配对，核对原生引用、偏移和位姿。提交无效引用及相互冲突的偏移，确认 Creo 返回错误后原约束和位姿仍可读取。
17. 递归统计重复插入的子装配和零件实例。精确干涉覆盖空装配、接触无穿透，以及板件与嵌套底座重叠 128 mm³ 的情形。
18. 新建、显示、更新、查询和还原命名爆炸视图。重开 `.asm` 后检查约束、BOM 和爆炸视图，并重新按名称显示。
19. 检查偏心孔的自动放大、关闭跟随后的缩放保持、无效特征 ID 处理、整模恢复和跨模型窗口切换。
20. 检查两次插入子装配后的完整路径、参数筛选与分页。验证旋转组件的总装坐标、包络、质心、主惯量和惯量张量。
21. 验证旋转组件的最近点、重复件 30 mm、板件 3 mm 和孔销约 0.5 mm 间隙。区分接触与 128 mm³ 穿透。核对全装配、禁布实体、反向排除、无实体零件、爆炸状态拒绝及重开后的结果。
22. 验证双对象高亮、最近点与整体定位、JPEG 文件头、HTML 内嵌截图和原始 JSON 数据一致性。
23. 检查副本隔离、草图比例、批量改尺寸与失败恢复、翻转、抑制恢复、环形草图、阵列、镜像加厚和钣金展开状态。
24. 用 `$env:CREO2_DELIVERY_ONLY = '1'` 可单独测试工程交付。测试覆盖空模型拒绝、零件及装配三视图、重开、快照差异、重复实例 BOM、默认跳过质量、可选质量、原生引用、STEP、IGES、STL、PDF 和发布文件校验。运行前处理启动恢复对话框，完成后删除该环境变量。

可单独设置 `$env:CREO2_EDIT_ONLY = '1'` 运行 `smoke.mjs` 的编辑与钣金实机测试。测试会在专用会话中创建并保存带随机名称的样件，完成后删除该环境变量。完整回归已包含这些用例。

## 后续完善路线

优先级建议如下：

1. **实机回归矩阵**：持续覆盖不同 Creo 配置、任意基准朝向和更多零件轮廓。
2. **扩展原生草图**，支持任意多轮廓、线性和角度约束，以及引用已有边的稳定选择器。
3. **扩展特征类型**，支持更多曲线轨迹与自定义截面扫描、边界混合曲面、对称拉伸、壳、拔模、变半径圆角和实体特征镜像。
4. **参数化修改**，扩展尺寸依赖图、按特征名查询，以及失败再生时的详细诊断。
5. **装配工程**，扩展安装孔匹配、自动布置、质量预算、约束诊断和装配规则。
6. **工程协作**，扩展企业图框、孔位标注、公差、审查记录和自动化构建。
7. **交付质量**：将 TOOLKIT 头文件和本机编译产物留在本地，仓库只提交源码、脚本和文档；增加安装自检脚本，明确 Creo 2.0 M250、x64 和 VC++ 2010 的兼容性。
