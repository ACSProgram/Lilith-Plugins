# AGENTS：CSP 插件仓库规则

本文件只写规则：边界、流程、git、文档、改前检查、环境。插件介绍与用法在根 `README.md` 和各插件 `README.md`，跨插件技术经验在 `docs/plugin-dev.md`，逆向方法在 `docs/reverse-engineering.md`。**规则不在这里重复别处的技术细节。**

本仓库由 agent 维护，但**提交频率要低**：一部分改进完成、验证通过后整理为一次提交，不逐条提交，也不让改动长期堆积。只有用户明确授权后才提交或改写提交记录。

## 1. 边界

- 宿主锁定 CLIP STUDIO PAINT EX 5.1.1.0 x64（host version 6），不假设其他版本可用。
- **禁止修改 `D:\Painting\CELSYS` 下任何文件**。DLL 的放入/删除由用户完成，agent 只准备文件并说明步骤，不替用户重启 CSP。
- **禁止 UI 测试**：不点击、不键入、不抢焦点、不 `PostMessage` 模拟输入，不做 UI 自动化。面板、对话框、预览手感一律由用户实测；agent 只负责编译通过和离线自测通过。
- 构建产物（dll / obj / exe / 日志 / 快照 / 模型包）不入库；各插件目录的 `.gitignore` 已覆盖，不要绕过。
- 临时、实验性产物写在对应插件目录内，或 `F:\Programs\.Tests\ClipStudioPaint`，不要散落到项目外。
- 共享层只能是**源码级**（`shared/*/*.cpp` 编进各插件），不产出 helper DLL：CSP 启动会加载 `PlugIn\PAINT` 下每个 DLL，多一个文件既会被当插件扫描，也让部署从 1 个 DLL 变成 2 个。
- `shared/sdk` 四个滤镜共用；`shared/io` / `entry` / `props` 由三个滤镜共用；`shared/host` 由四个滤镜共用（Ben3Cutout 的入口与日志仍是自有实现）。往里加东西的前提是**至少两个插件真的在用**；只服务一个插件的逻辑留在插件里。ColorBridge 完全不接。`shared/tests` 只放不加载 CSP 的离线自测，不编进任何 DLL。

## 2. 变更流程

- 需求不清楚、或有多种合理解法时，**先向用户提问确认，不要自己猜**。
- 技术取舍由 agent 判断并说明理由，只把真正影响用户目标的选择拿出来确认；不要把决策甩回给用户。
- 改动会影响用户可见行为时，先说清方案和影响，再动手。
- 一次只迁一个插件或一个层次；每步编译 + 离线自测通过，再由用户冒烟。
- 改宿主协议、属性面板、分块读写前，先读 `docs/plugin-dev.md` 第 8 节「崩溃坑速查」。

## 3. Git 工作流（低频提交）

- 提交时机：一个完整的改进（代码 + 文档同步）完成并验证通过后提交一次；同主题改动合成一个 commit。
- 不提交半成品，不把不相关主题塞进同一个 commit，不让未提交改动无限堆积；构建产物不混入。
- 信息格式 `type(scope): 摘要`；type 取 `feat|fix|refactor|docs|chore|test`，scope 取插件名 `ben3|bridge|grade|lut|mix` 或 `repo|docs|build`。
- scope 判定：插件专属改动写插件名（Ben3Cutout 用 `ben3`），顶层共享文档与跨插件改动写 `repo`，纯文档层写 `docs`，构建脚本整理写 `build`；不写 `plugin`、`research` 这类目录名。
- 摘要与正文一律中文，整句英文的提交视为不合格，改写成中文再入库。
- 正文：摘要空一行后以 `- ` 列要点（改了什么、为什么），有验证时最后一行写 `验证：结论或数据`；含验证行不超过 5 行。
- 要点一条一行写完，不按列宽硬换行，不残留字面 `\n`。
- 涉及文档或版本号的改动，提交前先跑 `tools/check_docs.ps1`，必须全绿。
- 执行 commit、amend 或其他历史改写前，必须取得用户明确授权。
- 不打 tag：除非用户明确要求，否则不创建、不推送任何 tag，仓库里也不保留历史 tag。

## 4. 文档规则

分层（每类文档只回答一类问题）：

| 文档 | 只放 | 不放 |
| --- | --- | --- |
| `AGENTS.md` | 规则、边界、流程、必跑验证 | 插件介绍、用法、版本状态、算法 |
| 根 `README.md` | 项目是什么、有哪些插件、怎么构建/安装、文档去哪 | 规则、详细参数、算法、版本号 |
| 插件 `README.md` | 定位、当前状态、构建、安装、参数、实现要点、限制、自测、日志 | 跨插件规则、其他插件的内容 |
| `docs/`（顶层） | 跨插件验证过的共性 | 单插件细节、具体 RVA |
| 插件 `docs/` | 该插件独有的算法/校准/逆向/实测表 | 与别人重复的通用内容 |
| `CHANGELOG.md` | 用户可见变化，一条一行 | 任务日志、内部重构细节（除非影响行为） |
| `docs/archive/` | 带日期/版本的过程记录、事故复盘 | 现行结论（结论要提炼回正文） |

- **同一条信息只写一处**，其它位置只放链接或一句引用。构建命令尤其如此。
- 插件 `README.md` 必须按固定章节顺序写：当前状态 / 功能·参数 / 构建 / 安装 / 用法 / 实现要点 / 已知限制 / 自测 / 日志 / 文档索引。不允许自创章节名，没有的章节省略。
- `CHANGELOG.md` 条目格式固定为 `## x.y.z — YYYY-MM-DD`，一条一个用户可见变化，不用多行编号列表，不留没有版本标题的裸 bullet。
- **版本号只有一个来源**：插件 `plugin/version.h` 的 `LILITH_VERSION_COMMA`（ColorBridge 在 `bridge/plugin/version.h`）。`.rc` 通过 `#include "version.h"` 引用它，源码用 `LILITH_VERSION_STRING`，插件 `README.md`「当前状态」写同一个数字，根 `README.md` 不写版本号。`tools/check_docs.ps1` 会校验这四处一致，禁止在任何地方另写一份版本字面量。
- 版本资源的口径是「**DLL 必须带 VERSIONINFO 资源，位号不敏感**」：五个插件都用 `Lilith 0.x` 可加载，历史上的 `CELSYS 5.1.2.0` 也可加载。不要写成「必须 5.1.2.0 / CELSYS」。
- 顶层文档（README / docs / AGENTS）只保留当前状态、架构、未完成计划和必要经验；不写「某任务已完成」「某日修了什么」。过程记录进 `docs/archive/` 或交给 git 历史。
- 零散经验先归到正确的层：跨插件通用 → 顶层 `docs/`；某插件独有 → 该插件 `docs/` 或 README；一条只留一处。

## 5. 插件改前检查表

| 插件 | 构建 | 必跑验证 | 特有禁区 |
| --- | --- | --- | --- |
| `Ben3Cutout` | `build\compile.bat`（外部服务版）、`build\compile_bundled.bat`（打包版）、`build\compile_test.bat`、`build\compile_bundled_test.bat`、`build\compile_manual_test.bat`（手动排障，非必跑） | `build\ben3_selftest.exe`；打包版另跑 `build\bundled_selftest.exe` | 运行库改名规则、Job 对象生命周期、`dist/` 不入库 |
| `LightGrade` | `build\compile.bat`、`build\compile_test.bat`、`build\compile_photo.bat` | `build\grade_selftest.exe` 全绿 | 全图统计路径、复位语义、灰度只写单通道 |
| `LutGrade` | `build\compile.bat`、`build\compile_test.bat` | `build\test\lut_selftest.exe` 全绿 | 文件选择回调、LUT 缓存键（路径+修改时间+大小） |
| `MixGrade` | `build\compile.bat`、`build\compile_test.bat` | `build\mixgrade_selftest.exe` 全绿（含整体 vs 分块逐字节一致） | 枚举状态机、色相表、`GamutMapLinear` 阈值 |
| `ColorBridge` | `bridge\build\compile_plugin.bat`、`compile_bridge.bat`、`compile_test.bat` | 编译 → 注入 → `ping`/`get`/`set` 往返 → 读回原色 → CSP `Responding=True` | 见第 7 节 |

- 改动 `shared/host`：先跑 `shared\tests\build\compile_test.bat` → `shared\tests\build\host_selftest.exe` 全绿，再跑受影响插件的自测；分块路径改动还要补 mock host 用例。

面板控件只用已验证组合：`Decimal + Default`（滑杆）、`Decimal + PushButton`（按钮）、`Enumeration`（下拉）、`Integer + Default`（整数滑杆，Ben3Cutout 羽化在用）。`PushButton` 必须给 min/max。`Boolean` 与 `String` 宿主行为未验证，不要在没有实测前加回生产代码。

三个滤镜的面板一律走 `shared/props`：新增控件只需往 `kPanelItems` 表里加一行，不要回到手写 `addItemProc` 的老路。回调里禁止读属性值、禁止回写属性值，只置标记并发 `Modify`（`lilith::RequestModify` / `ForceModify`）。

## 6. 环境与构建

- `git` 不在 PATH，直接调用 `C:\Program Files\Git\cmd\git.exe`。
- Windows + PowerShell 7，构建脚本是 `.bat`。
- **构建脚本一律走 `tools/`**：插件的 `compile*.bat` 只设 `BP_*` / `BE_*` 变量再 `call` 共享驱动，不重复写 `cl` 命令行。新增构建目标照这个写。ColorBridge 是例外：它的 `compile*.bat` 保留自己的 `cl` 行，只共用 `vcenv.bat`。
- `tools/vcenv.bat` 负责探测 Visual Studio：`vswhere -latest -requires ...VC.Tools.x86.x64` → 环境变量 `VSINSTALLDIR` → 固定路径。换机器或换 VS 版本只需保证这三者之一可用。
- agent shell 的 `PATH` 可能不含 `System32`，`vcvars64.bat` 内部的 `reg`/`where` 会静默失败，导致它探测不到 Windows SDK（`crtdbg.h`、`winapifamily.h`、`kernel32.lib`、`rc.exe` 全部缺失）。`vcenv.bat` 已在调用前补 `set "PATH=%SystemRoot%\System32;%SystemRoot%;%PATH%"`，不要删掉。
- `cl` 必须加 `/utf-8`，否则中文注释会让 MSVC 解析报错。
- 插件源码保持 `/W4` 零警告；测试程序由 `build_exe.bat` 额外开 `_CRT_SECURE_NO_WARNINGS`，插件构建不开这个宏（插件里遇到 CRT 警告就改代码，不要靠宏掩盖）。
- `.bat` 文件只用 ASCII 注释：cmd 按本地代码页解析，UTF-8 中文注释会打乱命令。
- `rc.exe` 也不认 UTF-8 中文注释，会吞掉换行。`.rc` 与它 include 的 `version.h` 都保持 ASCII 注释，中文界面串靠 `#pragma code_page(65001)`。
- `rc` 不会自动搜索 `.rc` 所在目录，`build_plugin.bat` 已补 `/i`（并额外加 `plugin`，Ben3 打包版的 `.rc` 也要 include 同一份 `plugin/version.h`），`#include "version.h"` 才找得到。

## 7. 特殊形态

### ColorBridge（不接共享层）

- 目录职责：`bridge/` 交付实现（DLL 源码、编译脚本、客户端、基准）；`research/` 逆向工具与证据；`docs/` 结论文档；`docs/archive/` 只读历史。
- 逆向先读 `ColorBridge/docs/reverse-engineering.md` 第 5、6 节，不重做已排除的探测（全内存数值搜索、ICC/PCS 缓存写入、已列出的 vtable 槽、模拟输入、UIA）。
- 不硬编码会话绝对地址：用 RVA + 运行时定位，实例地址每次重扫；动态验证优先虚表槽 hook，其次单次硬件执行断点。
- 插件形态的最终验证由用户把 DLL 放进 `PlugIn\PAINT` 并重启 CSP；agent 不写该目录。
- **桥接无鉴权**，本机任意进程都能改色；文档必须保留这条限制。
- 新结论（无论正负）写进 `ColorBridge/docs/reverse-engineering.md`，并补「已排除项」。

### Ben3Cutout 打包版

- 打包版的运行库统一改名 `.bin`（如 `onnxruntime.bin`），首次运行时在 `PlugIn\Ben3CutoutRuntime` 生成真实 `.dll` 名的副本（同盘优先硬链接）。**改名规则不要随意改动**——它是为了让 CSP 不把这些 DLL 当插件扫描。
- 服务进程用 Job 对象绑定：CSP 正常退出时主动停服务，崩溃/强杀时 Job 一起回收，避免孤儿进程。
- 外部服务版与打包版的模块 ID、DLL 名都不同，可以并存，互不覆盖。
