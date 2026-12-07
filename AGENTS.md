# AGENTS.md：CSP 插件单仓库规则

仓库根 `F:\Programs\ClipStudioPaint\Plugins`，五个插件在同一个 git 仓库下统一管理：

| 目录 | 插件 |
| --- | --- |
| `Ben3Cutout` | BEN3 抠图滤镜（ONNX 推理） |
| `ColorBridge` | CSP 内桥接：事件通道 + 主色读写 |
| `LightGrade` | LR 风格调色滤镜 |
| `LutGrade` | .cube LUT 调色滤镜 |
| `MixGrade` | LR 混色器风格（6 固定色相带的色相/饱和度/明度） |

本仓库由 agent 维护，但**提交频率要低**：一部分改进完成、验证通过后整理为一次提交，不逐条提交，也不让改动长期堆积。只有用户明确授权后才提交或改写提交记录。

## 1. 通用边界

- 宿主锁定 CLIP STUDIO PAINT EX 5.1.1.0 x64（host version 6），不假设其他版本可用。
- **禁止修改 `D:\Painting\CELSYS` 下任何文件**。DLL 的放入/删除由用户完成，agent 只准备文件并说明步骤，不替用户重启 CSP。
- **禁止 UI 测试**：不点击、不键入、不抢焦点、不 `PostMessage` 模拟输入，不做 UI 自动化。面板、对话框、预览手感一律由用户实测；agent 只负责编译通过和离线自测通过。
- 构建产物（dll / obj / exe / 日志 / 快照 / 模型包）不入库；各插件目录的 `.gitignore` 已覆盖，不要绕过。
- 临时、实验性产物写在对应插件目录内，或 `F:\Programs\.Tests\ClipStudioPaint`，不要散落到项目外。

## 2. 需求与沟通

- 需求不清楚、或有多种合理解法时，**先向用户提问确认，不要自己猜**。
- 技术取舍由 agent 判断并说明理由，只把真正影响用户目标的选择拿出来确认；不要把决策甩回给用户。
- 改动会影响用户可见行为时，先说清方案和影响，再动手。

## 3. Git 工作流（agent 自主提交，低频）

- 提交时机：一个完整的改进（代码 + 文档同步）完成并验证通过后提交一次；同主题改动合成一个 commit。
- 不提交半成品，不把不相关主题塞进同一个 commit，不让未提交改动无限堆积；构建产物不混入。
- 信息格式 `type(scope): 摘要`；type 取 `feat|fix|refactor|docs|chore|test`，scope 取插件名 `ben3|bridge|grade|lut|mix` 或 `repo|docs|build`。
- scope 判定：插件专属改动写插件名（Ben3Cutout 用 `ben3`），顶层共享文档与跨插件改动写 `repo`，纯文档层写 `docs`，构建脚本整理写 `build`；不写 `plugin`、`research` 这类目录名。
- 摘要与正文一律中文，整句英文的提交视为不合格，改写成中文再入库。
- 正文：摘要空一行后以 `- ` 列要点（改了什么、为什么），有验证时最后一行写 `验证：结论或数据`；含验证行不超过 5 行。
- 要点一条一行写完，不按列宽硬换行，不残留字面 `\n`。
- 执行 commit、amend 或其他历史改写前，必须取得用户明确授权。
- 不打 tag：除非用户明确要求，否则不创建、不推送任何 tag，仓库里也不保留历史 tag。

## 4. 文档分层

- 顶层 `README.md` 只放项目概览：插件一览、仓库结构、快速开始、文档地图。
- 顶层 `docs/` 只放跨插件共用的项目经验（CSP 插件机制、初始化顺序、属性面板、预览、像素读写、逆向方法），每条都必须是本项目验证过的做法；不写通用教程，也不复制某个插件的具体 RVA。
- 各插件 `README.md` 只放该项目的定位、用法、构建、参数、已知限制和当前状态；细节进各自 `docs/`。
- `CHANGELOG.md` 只记面向使用者的变化，一条一行，不写任务日志。
- **顶层文档（README / docs / AGENTS）只保留当前状态、架构、未完成计划和必要经验**；不写「某任务已完成」「某日修了什么」这类历史流水账。过程记录放各插件 `docs/archive/` 或交给 git 历史，不再往顶层搬。
- 零散经验先归到正确的层：跨插件通用 → 顶层 `docs/`；某插件独有 → 该插件 `docs/` 或 README；一条只留一处。
- 带日期、版本号的实测表和事故过程一律进 `docs/archive/`，正文只留结论和指向 archive 的链接。

## 5. 各插件要点（改之前先读）

### Ben3Cutout

- 构建：`Ben3Cutout\build\compile.bat`（插件）、`compile_test.bat`（自测）、`compile_bundled.bat`（自带运行时的打包版）。
- `dist/`、`Ben3CutoutRuntime/` 是 GB 级打包产物，不入库。
- 打包版运行库改名是为了避开 CSP 扫描，改名规则不要随意改动。

### ColorBridge

- 目录：`bridge/` 交付实现（DLL 源码、编译脚本、客户端、基准）；`research/` 逆向工具与证据；`docs/` 结论文档；`docs/archive/` 只读历史。
- 逆向先读 `docs/reverse-engineering.md` 第 5、6 节，不重做已排除的探测（全内存数值搜索、ICC/PCS 缓存写入、已列出的 vtable 槽、模拟输入、UIA）。
- 不硬编码会话绝对地址：用 RVA + 运行时定位，实例地址每次重扫；动态验证优先虚表槽 hook，其次单次硬件执行断点。
- 改 `bridge/` 后必须：编译 → 注入 → `ping`/`get`/`set` 往返 → 读回原色 → 确认 CSP `Responding=True`。
- 插件形态的最终验证由用户把 DLL 放进 `PlugIn\PAINT` 并重启 CSP；agent 不写该目录。
- 桥接无鉴权，本机任意进程都能改色；文档必须保留这条限制。
- 新结论（无论正负）写进 `docs/reverse-engineering.md`，并补"已排除项"。

### LightGrade

- 构建：`build\compile.bat`（DLL）、`compile_test.bat`（自测）、`compile_photo.bat`（照片试跑）。
- 改 `plugin/grade_core.cpp` 必须跑 `build\grade_selftest.exe`，核心处理与进度测试全绿；改 `grade_plugin.cpp` 只保证编译，面板手感由用户实测。
- property 对话框布局完全由 CSP 生成，控件顺序、滑块长度、对话框尺寸插件改不了。
- 预览回调遇到 `Exit`/`Restart` 必须直接返回，绝不能发 `ProcessStateEnd`，否则 CSP 会把预览当成完成，对话框被关闭。
- 读写图层用分块 `getBlockImageProc`；不要整幅 `getBitmapProc`/`setBitmapProc`（CSP 6 上单次 2.5 s 以上且写回不一定生效）。
- 不要调用 `setItemStoreValueProc`：5.1.1.0 上一打开属性面板就崩（BEX64）。
- 输入是 8bit sRGB，没有 RAW 高光余量；不做直方图。
- 日志：`%LOCALAPPDATA%\Lilith-LightGrade.log`，每行带版本号、尺寸、耗时和参数。

### LutGrade

- 构建：`build\compile.bat`（DLL + json）、`compile_test.bat`（自测）。
- `lut_cube` 滤镜核心保持与宿主无关，改完先跑自测。
- 面板控件只用已验证组合：`Decimal + Default`（强度）、`Decimal + PushButton`（按钮）、`Boolean + Default`（勾选）；`String` 控件宿主行为未验证，不要加回。
- 属性回调不要回写属性值、不要返回 `Modify`，只改插件自己的 state。
- 部署前确认 CSP 已退出；DLL 被占用时由用户自己关 CSP，不结束进程。

### MixGrade

- 构建：`build\compile.bat`（DLL）、`compile_test.bat`（自测）。
- 改 `plugin/mixgrade_core.cpp` 必须先跑 `build\mixgrade_selftest.exe`；里面有整体 vs 分块逐字节一致用例，多线程和抖动原点都靠它兜底。
- 分块读写用 `getBlockImageProc`，每块算完立刻 `updateDestinationOffscreenRect`；无选区且 RGBA 直排时走目标块原地快路径。
- 每像素的色相权重、色相偏移、饱和度增益、曝光增益由运行参数预计算成色相表，不要退回逐像素 cos/sin/pow；表是线程本地缓存，参数变了才重建。
- 大块按行摊到复用的工作线程池（对齐 LightGrade 的 `RowWorkerPool`）；小块（面积 < 16384 或行数 < 32）强制单线程，避免起线程反而变慢。
- `GamutMapLinear` 对 1e-4 级越界只裁剪、不触发整颗去饱和；表插值会把贴顶点像素带到阈值附近，硬阈值会造成亮度跳变。
- `setItemStoreValueProc` 不要调用（5.1.1.0 上崩属性面板）；参数在 `ProcessStateStart` 之后读，回调里不读写属性值。
- 日志：`%LOCALAPPDATA%\Lilith-MixGrade.log`。

## 6. 环境

- `git` 不在 PATH，直接调用 `C:\Program Files\Git\cmd\git.exe`。
- Windows + PowerShell 7，构建脚本是 `.bat`。
- agent shell 的 `PATH` 可能不含 `System32`，`vcvars64.bat` 内部的 `reg`/`where` 会静默失败，导致它探测不到 Windows SDK（`crtdbg.h`、`winapifamily.h`、`kernel32.lib`、`rc.exe` 全部缺失）。各插件的 build 脚本已在 `call vcvars64.bat` 前补 `set "PATH=%SystemRoot%\System32;%PATH%"`，不要删掉；新加构建脚本也照这个写法。
