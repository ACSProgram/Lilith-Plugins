# CSP FilterPlugIn 开发经验

面向 CLIP STUDIO PAINT EX 5.1.1.0 x64（host version 6）。只写本仓库插件验证过的事实；具体插件的构建命令、参数和独有结论见各插件 `README.md` 与 `docs/`。

## 1. 插件加载机制

- `PlugIn\PAINT` 下的 DLL 在 CSP 启动时全部加载，不需要点滤镜菜单。把 DLL 放进该目录，机制上等于启动即进入进程。
- 滤镜插件只导出一个 `TriglavPluginCall`。文件插件 `.cfpi` 导出 `FPWFilePlugInEntryPoint`。
- **DLL 必须带 `VERSIONINFO` 资源，否则会被拒绝；具体位号不敏感。** 本仓库五个插件都用 `Lilith 0.x`，历史版本用 `CELSYS 5.1.2.0` 也能被加载。官方滤镜额外带 CELSYS 数字签名，但那是官方特征，不是加载前提。
- 真实 ABI 分三层看，别混为一谈：

  ```text
  SDK 头声明：  void TriglavPluginCall(status, instance, command, host, userData)   // 5 参数
  官方反汇编：  int  TriglavPluginCall(int* status, void** instance, uint32_t command, void* host)  // 4 参数
  ColorBridge： int  TriglavPluginCall(...)  // 4 参数导出
  ```

  - 调用点实际只传 4 个参数，SDK 多声明的那一个未被使用；导出返回类型不影响调用约定。
  - `0x101` 创建实例：成功时写 `*instance`（0x40 字节不透明实例）并把 `*status` 置 0；失败置 -1。
  - `0x102` 销毁实例。
  - 返回值本身不被使用，结果看 `*status`。
- `*status = -1` 会让 CSP 弹「只有 PAINT 的最新版才能使用下列文件名的插件」；按成功初始化返回则不弹。
- 只做桥接、不注册滤镜也是合法形态：`0x101` 按成功返回、不注册任何滤镜，CSP 的滤镜列表不会多出项目。不需要转发给正版插件的入口。
- 需要长期驻留的 DLL 用 `GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN)` 钉在进程里，避免宿主释放插件时后台线程和钩子代码被卸载。

## 2. 初始化顺序

按官方滤镜（Dust / GaussBlur）反汇编核对出的顺序：

1. 检查 `hostVersion >= 1` 才继续（模块初始化本身）。属性面板另有一条 `hostVersion >= 2` 的门槛，见第 3 节——两者不是同一个检查。
2. 设置分类/名称 → 预览开关 → 目标图层类型。
3. 创建属性 → `setPropertyProc` → **`setPropertyCallBackProc`** → 释放属性。
4. CSP 5.1.1.0 上不调用 `PropertyService2::setItemStoreValueProc`；每轮处理从运行属性对象读取当前值。

- 属性回调必须设置，否则 CSP 打开滤镜或刷新属性时调用空指针，表现为 BEX64 / c0000005。
- 官方滤镜不调用 `setUseBlankImageProc`，自己的插件也不要调。

## 3. 属性面板

- 面板完全由 CSP 按 property 自动生成：控件顺序、滑块长度、对话框尺寸插件都改不了，SDK 没有对应接口。所谓「UI 二次包装」只能是 item 表的构造与回调分发，不是自定义控件库。
- 已验证可用的控件组合：
  - `Decimal + Default`：滑杆。
  - `Decimal + PushButton`：按钮。
  - `Enumeration + Default`：下拉（MixGrade 的 6 色相带在用）。
  - `Integer + Default`：整数滑杆（Ben3Cutout 的羽化在用，同样要给 min/max）。
- **未验证**：`Boolean + Default`（勾选）在 SDK 头里有定义，但本仓库生产代码零使用；`String` 控件宿主行为也未验证。两者都不要在没有实测前加回生产代码。
- `PushButton` 必须给 min/max，否则构建面板阶段宿主直接崩。
- 挂载 `setPropertyProc` / `setPropertyCallBackProc` 需要 `hostVersion >= 2`；不满足时插件应放弃注册而不是挂一个空回调。
- 一般不要在属性回调里回写属性值。返回 `Modify` 会请求宿主重新处理属性或滤镜。若运行中收到连续值通知，应合并同一轮请求，避免每个通知都触发重启。按钮动作需要独立保留其重启请求，不能被滑杆通知的合并逻辑吞掉。
- **`Start` 阶段收到的值变更通知不算用户编辑**：宿主在 `Start` 时会校验当前 property 对象并触发一次回调，把它当编辑会请求一次多余的重启。回调里要用「已有实际参数 + 当前不处于 `Start`」双条件挡掉。
- 三个滤镜已把这套判定收进 `shared/props`：`LiveEditAllowed(state)` 挡 Start 与未就绪，`RequestModify(state, result)` 做同轮合并，`ForceModify(state, result)` 给按钮与枚举切换用（不参与合并）。新插件不要自己再写一遍条件表达式。
- 复位类按钮可以回写属性值，但只限按钮回调内、且必须用 state 标记屏蔽同步重入的值变更通知（LightGrade 与 MixGrade 都这么做）。不要把这个做法扩展到 `FilterRun`，也不要改用 `setItemStoreValueProc`。
- 通知回调可能在宿主属性通知栈内重入，不要在回调里再调用属性服务读取值；在滤镜运行阶段读取。
- 当前属性值在 `ProcessStateStart` 后读取。Ben3Cutout 在 Start 前读到的是默认值，即使 getter 返回成功；跨插件不要把初始化时或 Start 前的值当成用户当前值。

## 4. 预览与处理协议

- 预览由宿主驱动。`processProc` 返回 `Exit` 时结束本轮，返回 `Restart` 时重跑滤镜处理。
- 官方 GaussBlur 的反汇编显示，`Start` 只在首轮调用；收到 `Restart` 后重跑处理循环，不重新调用 `Start`。稳定完成时才调用 `End`，并继续检查 `End` 返回的 `Continue` / `Restart` / `Exit`。
- 参数回调可能在 `processProc(End)` 内重入。属性变更返回 `Modify` 可触发宿主重启；只在同一处理 pass 内合并重复滑杆通知，每次 `Restart` 开始新 pass 时重置合并状态。按钮通知需单独处理，避免被合并后延迟到宿主退出对话框才执行。
- 在 `Continue` 阶段收到 `Exit` / `Restart` 时直接结束或重跑本轮，**不要再补发 `End`**，否则宿主可能把预览阶段当成确认完成，对话框被关闭。
- 重跑循环要有上限（例如 64 次）：宿主若持续返回 `Restart`，裸 `for(;;)` 会一直转。超限记日志并按成功返回。
- 三个滤镜的这套协议已收进 `shared/host`：`BeginRun` 只负责首轮 `Start`，`RunBlockPass` / `RunPreparedPass` 负责块循环与 `End`，`RunPassLoop` 负责重入保护与 Restart 上限。Ben3Cutout 只复用 `ResolveLayerPair` / `RunBlockPass`，`Start` 仍由插件自己发。改协议时先改这里，不要在插件里再复制一份。
- 每块处理完立刻 `updateDestinationOffscreenRect`，预览才能按块刷新，而不是等整图算完。
- 分块输出应与整图参考路径对比，并在非整齐块尺寸下验证坐标相关抖动相位连续；测性能时使用高精度单调时钟，避免毫秒计时器分辨率掩盖差异。

## 5. 像素读写

- 用分块接口 `getBlockImageProc` 读、写同一函数直接改图层像素，所有滤镜都走这条路径。
- 对不依赖全图数据的效果逐块读入、处理并写回，临时像素缓冲按图块分配；避免把整图暂存后才开始输出。若算法确实需要全图统计，保留必要的预处理并在该阶段报告进度，再分块写出。
- 多块处理不要在每块内创建/销毁线程，也不要重复构建不随图块变化的曲线或转换表；使用单次运行内复用的工作线程与派生参数缓存，并通过基准对比调节并行粒度。
- 整幅 `getBitmapProc` / `setBitmapProc` 在 CSP 6 上单次 2.5 s 以上，而且写回不一定生效，不要再用。
- 每次分块访问校验 rect / rowBytes / pixelBytes / channel index，越界只跳过该分块。校验选区块时取 `Intersect(selRect, blk)` 算实际交集宽高，不要用「某端点减块原点」这种可能为负的表达式。
- **灰度层只写单通道**：`gray` 时 `dcr == dcg == dcb`，写三次等于用最后一个通道覆盖同一个字节。全图路径与分块路径必须都只写 `dcr`，否则两条路径结果不一致。
- 分块引擎（`shared/host`）统一处理图层解析、gather/scatter、直写快路径与选区混合；插件只提供 `BlockApply` / `PrepareBuffer` 回调。直写路径与缓冲路径的输出必须逐字节一致，由 `shared/tests` 的 mock host 兜底。
- 有选区时只写选区内；图层类型不支持（CMYK、二值、矢量、文字、3D、调整层）直接失败，不改像素。
- 插件不能新建图层、蒙版或选区；结果是覆盖当前层，靠 CSP 撤销。
- alpha 一般保持不动；写入前检查 NaN / Inf，异常值按 0 处理并记日志。
- 进度总数统一 `max(1, n)`：块数为 0 时传 0 会让宿主进度条异常。

## 6. 色彩

- 输入是 8bit sRGB（CSP 内部 16bit：写入按 `b * 0x0101` 复制，读回量化，误差 ±1/255）。
- 没有 RAW 高光余量：高光 -100 是把高光压回去，不是恢复削顶通道。
- 8bit 管线注意色带，可用抖动（LightGrade 与 MixGrade 都用 4×4 Bayer，且用绝对坐标保证分块无接缝）。
- LUT 直接作用在 8bit sRGB 像素值上，不做色彩空间转换；为 log 素材做的 LUT 直接用会偏。

## 7. 失败处理与日志

处理结果分四类，不要混：

| 类别 | 何时用 | 行为 |
| --- | --- | --- |
| `Fail` | 真正的错误（接口缺失、图层类型不支持、内存不足） | 记 `ERROR` 日志、返回 `Failed` |
| `SoftSkip` | 「尚未就绪」（未选 LUT、LUT 文件无效） | 记日志、**返回成功**，保持面板打开 |
| 空写区 | 目标层没有可写块 | 发 `End`、记日志、返回成功 |
| 静默跳过 | 单个分块布局非法 | 记一行日志、跳过该块、继续下一块 |

- 为什么不统一成 `Failed`：宿主收到 `Failed` 会直接关掉滤镜对话框。还没选文件就关窗，用户体验上等于插件坏了。
- 不弹 MessageBox：SDK 没有提供插件调用宿主对话框的接口，官方滤镜也只返回失败。
- 入口 `TriglavPluginCall` 外层兜 `try/catch(...)`；内部函数调用包 SEH，异常只让本次请求失败。
- 日志写 `%LOCALAPPDATA%`，不在安装目录写任何东西。时间戳用本地日期 + 时间 + 毫秒（只用 `GetTickCount64 % 1h` 无法跨天对齐）。
- 日志要轮转：进程首次写日志前检查一次，文件超过 8 MB 就改名为 `<日志文件名>.1`（例 `Lilith-LightGrade.log.1`，覆盖旧备份）。预览拖动会高频写日志，不轮转会无限增长；一次进程内不再二次检查，长时间预览仍可能超出配额。
- `FilterTerminate` 至少要记一条日志，便于定位「关掉面板之后崩」。

## 8. 崩溃坑速查

| 现象 | 原因与处理 |
| --- | --- |
| 打开滤镜 / 刷新属性时 BEX64、c0000005 | 没设 `setPropertyCallBackProc`，宿主调了空指针 |
| 打开属性面板就崩（BEX64，日志只有 init） | 检查是否调用 `setItemStoreValueProc`；5.1.1.0 上已验证该调用会导致属性面板崩溃 |
| 滑块值每次都像默认值 | 在 `ProcessStateStart` 后读取运行属性；Start 前 getter 即使成功也可能返回默认值 |
| 构建面板阶段宿主崩溃 | `PushButton` 没给 min/max |
| 拖滑杆时预览反复重跑、越来越卡 | 回调在 `Start` 阶段也返回了 `Modify`，或没合并同一 pass 的重复通知 |
| 参数通知或预览切换后滤镜提前完成 | 检查 `processProc` 的返回值；`Restart` 后重跑处理且不重复 `Start`，`Exit` 时结束当前处理，不要把它当作稳定完成 |
| 取消预览后对话框消失 | `Continue` 阶段收到 `Exit`/`Restart` 后仍补发了 `End` |
| 启动弹「需要最新版 PAINT」 | `0x101` 返回 -1，或没写 `*status` / `*instance` |
| 插件不加载、提示「只有最新版才能使用」 | 缺 `VERSIONINFO` 资源，或没有导出 `TriglavPluginCall` |
| 栈溢出 0xC00000FD | 子类化了 CSP 主窗口 WndProc，见 `docs/reverse-engineering.md` 第 4 节 |

## 9. 构建环境与共享层

- Windows x64 + MSVC，编译脚本是 `.bat`。`tools/vcenv.bat` 用 `vswhere -latest -requires ...VC.Tools.x86.x64` 探测 VS，失败回落到 `VSINSTALLDIR`，再回落到固定路径；换机器不用改脚本。
- 插件的 `compile*.bat` 只声明 `BP_*`（DLL）或 `BE_*`（exe）参数，实际 `cl` 命令行在 `tools/build_plugin.bat` / `tools/build_exe.bat`。新增构建目标照这个写，不要复制 `cl` 命令。ColorBridge 例外：只共用 `vcenv.bat`，`cl` 行留在自己的脚本里。
- `call vcvars64.bat` 之前先 `set "PATH=%SystemRoot%\System32;%SystemRoot%;%PATH%"`：agent shell 的 PATH 可能不含 System32，vcvars 靠 `reg`/`where` 探测 SDK 会静默失败，症状是找不到 `crtdbg.h` / `winapifamily.h` / `kernel32.lib` / `rc.exe`。
- `cl` 必须加 `/utf-8`，否则中文注释会让 MSVC 解析报错。
- 任何**包含 SDK 头**的 exe 构建（把插件 `.cpp` 编进测试程序）都必须加 `/D_WINDOWS`：`TriglavPlugInExtern.h` 用 `_WINDOWS` 选导出宏，缺了就落到 GCC 分支，报 `visibility` 未定义。`build_plugin.bat` 已带，`build_exe.bat` 默认不带，需在 `BE_DEFINES` 里补。
- 插件源码把 `shared/host` 编进来时，exe 测试程序也要一起编 `..\shared\host\lilith_host.cpp`，否则链接缺符号。
- 警告级别 `/W4`，不加 `/WX`：插件源码保持零警告，出现警告就改代码。测试程序用 `fopen` 读写临时文件，`build_exe.bat` 额外开 `_CRT_SECURE_NO_WARNINGS`；插件构建不开这个宏。
- `.bat` 只用 ASCII 注释，`rc.exe` 与它 include 的文件也一样：两者都按本地代码页读文件，UTF-8 中文注释会打乱命令或吞掉换行。`.rc` 的中文界面串靠 `#pragma code_page(65001)`。
- `rc.exe` 不自动搜索 `.rc` 所在目录，`build_plugin.bat` 已补 `/i`，否则 `#include "version.h"` 找不到。
- `shared/sdk/TriglavPlugInSDK` 是 CELSYS 官方头文件，全仓唯一一份，只读参考，不要改。
- 共享层只能源码级复用（编进各插件），不产出 helper DLL——CSP 会把 `PlugIn\PAINT` 下每个 DLL 当插件扫描。

### 共享层边界

| 层 | 负责 | 不负责 |
| --- | --- | --- |
| `shared/io` | 模块实例、DLL 目录、日志（时间戳 + 8 MB 轮转）、UTF-8 转换 | 业务日志内容 |
| `shared/entry` | `DllMain`、`TriglavPluginCall` 分发、模块初始化/终止、`FilterTerminate` 日志 | 滤镜逻辑、面板 |
| `shared/props` | 声明式建面板（`PropItem` 表）、`PanelState` 门控（`LiveEditAllowed` / `RequestModify` / `ForceModify`） | 具体控件的业务语义 |
| `shared/host` | 图层解析、分块 gather/scatter、选区混合、直写快路径、整图预处理、`Start/Continue/End` 协议 | 滤镜算法、参数面板语义 |
| `shared/tests` | mock host 与分块引擎自测（不加载 CSP） | 生产代码 |

- 插件通过 `lilith::Hooks()` 提供 `moduleId` / 组件名 / 版本 / 状态工厂 / 两个滤镜回调；入口函数与 `DllMain` 由 `shared/entry` 提供，插件里不要再写一遍。Ben3Cutout 是例外：它保留自己的入口与日志（要读 JSON 配置、允许覆盖日志路径），只把 `lilith::LogLine` 转发到自有日志。
- 版本号只有一个来源：插件 `plugin/version.h` 的 `LILITH_VERSION_COMMA`（ColorBridge 在 `bridge/plugin/version.h`），`.rc` 与源码都 include 它。`tools/check_docs.ps1` 校验它、README、CHANGELOG 三者一致。
- 加共享层代码的前提是至少两个插件真在用；只服务一个插件的逻辑留在插件里。

## 10. 分块引擎与 mock host

`shared/host/lilith_host.h` 是四个滤镜共用的分块层（Ben3Cutout 只用 `ResolveLayerPair` / `EnumerateBlocks` / `RunBlockPass`）：

- `EnumerateBlocks`：枚举 offscreen 对象在某个矩形内的块，块矩形已与该矩形求交。宿主返回的块以传入的 `pos` 为左上角，缓冲下标也用同一个原点（`shared/tests` 的 mock host 按此口径实现）。
- `ResolveLayerPair`：读源/目标图层、尺寸、通道序与通道下标、选区；灰度判定以源图层为准。
- `RunBlockPass`：逐块 gather → `BlockApply` → scatter，处理选区混合、alpha 不动、`updateDestinationOffscreenRect`、进度与 `End`。
- `RunPreparedPass`：先把源层 gather 成整图缓冲，调用一次 `PrepareBuffer`，再分块 scatter；LightGrade 的局部效果走这条。
- `RunPassLoop`：重入保护、每个 pass 重置 Modify 合并状态、Restart 上限。

失败口径：图层类型不支持、选区接口缺失、内存不足 → 失败；空写区、单个分块布局非法 → 成功 + 日志；选区为空 → 失败。

`shared/tests/mock_host.h` 伪造 offscreen service、filter run record、property service 与 `processProc` 脚本。`host_selftest` 用整图参考逐字节对比分块路径和整图路径，覆盖多块、非整齐块、非 0 原点、灰度、通道重排、选区 0/128/255、空块、空像素指针、非法布局、`Start`/`Continue`/`End` 的 `Restart`/`Exit` 以及连续 `Restart`。进 CSP 冒烟前必须先跑它，命令见根 `README.md`。
