# CSP 主色逆向记录

目标：让外部进程读写 CLIP STUDIO PAINT 的颜色选择器主色（"当前前景色"）。
结论日期：2026-12-05。适用版本：CSP EX 5.1.1.0 x64。本文只记录**已验证**的事实与**已排除**的方向，结论以本文为准，过程记录见 `docs/archive/`。

## 1. 总结论

- 官方没有颜色 API：SDK 只覆盖滤镜/文件插件，不暴露颜色选择器，也不提供 UI 扩展。
- 可行路径是**进程内执行代码 + 调用 CSP 自己的颜色提交函数**，再由进程内的命名管道对进程外提供接口。这条路径已经做成产品（见 `docs/bridge.md`）。
- 主色**不是**一个可直接读写的数值字段。面板上的 Lab/RGB 都是派生显示；真正的主色存在 `PWColorSelectionModel` 索引 0 的 `PWColorSaver` 里，必须通过 CSP 自己的读写函数访问。
- 写颜色必须走 CSP 的"类型 1 更新包装函数"，由 CSP 提交状态并通知界面。直接写内存字段不会刷新调色板和画笔。
- 版本锁定在 5.1.1.0：只使用模块内 RVA + 运行时重定位 + 代码签名校验，不依赖会话绝对地址。

## 2. 环境事实

| 项 | 值 |
| --- | --- |
| 版本 | CLIP STUDIO PAINT EX 5.1.1.0，x64，英文资源 + 中文界面 |
| 安装目录 | `D:\Painting\CELSYS\CLIP STUDIO 1.5\CLIP STUDIO PAINT` |
| 插件目录 | `...\PlugIn\PAINT`（37 个滤镜 DLL + `.cfpi`/`.tgcpi` 文件插件） |
| 进程结构 | 单进程，无子进程 |
| 界面框架 | 自绘 `PW*` 控件框架，非 Win32 原生控件 |
| 编译器 | VS 18 Community，`vcvars64.bat` |

约束（长期有效）：不修改安装目录任何文件；所有 UI 操作由用户执行；逆向产物只放本项目。

## 3. 插件体系：目录 DLL 能不能用

### 3.1 机制事实

- `PlugIn\PAINT` 下的 DLL 在 **CSP 启动时全部加载**，不需要点滤镜菜单。因此"把 DLL 放进插件目录"在机制上等于"启动时进入进程"。
- 正版滤镜插件只有 1 个导出 `TriglavPluginCall`，带 CELSYS 数字签名与版本资源（5.1.2.0）。
- 文件插件 `.cfpi` 导出 `FPWFilePlugInEntryPoint`。
- 官方 SDK 服务面：Bitmap / Layer / Offscreen / Property / String / FilePath / ColorProfile / TextLayout / Stream。**没有颜色，也没有 UI 扩展**。

### 3.2 目录实验记录（三次尝试）

| 版本 | 内容 | 结果 |
| --- | --- | --- |
| v1 | 空导出 + 硬件断点 + VEH | 黑屏后 CSP 退出 |
| v2 | 无导出、无版本资源、只读 | 被拒，提示"只有 PAINT 的最新版才能使用" |
| v3 | 版本资源（5.1.2.0 / CELSYS）+ 导出 `TriglavPluginCall`，只读 | **加载成功**（日志出现 loaded），但 CSP 在启动流程中直接退出 |
| v4 | 版本资源 + 导出按真实 ABI 声明，命令 `0x101` 把 `*status` 置 -1 | 启动成功、插件保持加载、管道可用，但每次启动弹提示（2026-12-05 实机验证） |
| v5 | 同上，`0x101` 按成功返回（`*instance` 给 0x40 字节不透明实例、`*status = 0`） | **启动成功、无提示框、管道可用**（2026-12-05 实机验证） |

v3 退出的原因是导出只 `return 0`、既没写 `*status` 也没写 `*instance`，CSP 当成注册成功并拿去解引用，空指针崩溃。真实 ABI（反汇编 `Zigzag.dll` 入口得出）：

`int TriglavPluginCall(int* status, void** instance, uint32_t command, void* host)`

- `0x101` 创建实例：成功时写 `*instance`、`*status = 0`；失败时 `*status = -1`。
- `0x102` 销毁实例。
- `*status` 是判定结果的地方，返回值本身不被使用。

v4 明确返回失败后，CSP 跳过滤镜注册、保留已加载的 DLL，后台管道线程正常。因此**不需要**转发给正版插件的 `TriglavPluginCall`。

### 3.3 启动提示框的判据（v5 已解决）

- 提示文案来自 `resource\<语言>\742DEA58-ED6B-4402-BC11-20DFC6D08040`（消息表，UTF-8）。
- 全安装目录与语言包里**没有插件文件名白名单**（按 UTF-8 / UTF-16 搜 `Zigzag`、`TPPAddNoise` 均只在插件自身导出表里命中）；全安装目录的 DLL/EXE 也**没有 Authenticode 校验调用**（无 `WinVerifyTrust`、`CryptMsg*`），所以判据不是“文件名不在名单”或“未签名”。安装目录里搜到的 `CRYPT32` 导入只有证书库枚举（`CertOpenStore` / `CertFindCertificateInStore` 等），属于许可证路径。
- 正版插件入口 `Zigzag.dll` 在 `0x101` 里先调宿主函数表第一个函数（`rcx=&out_int`、`rdx=host+0x1000`），返回值 `< 2` 就写 `*status = -1` 并退出。CSP 对 `*status == -1` 统一按“插件需要更新版 PAINT”处理，于是弹该提示。
- 因此：插件初始化失败（`-1`，包括 v2 没有导出、CSP 取不到入口）都会弹这条提示；按成功返回（`*status = 0` + 有效 `*instance`）后不再弹。已排除“文件名白名单 / 版本资源差异 / 签名 / 缺失 RT_STRING 资源”等猜测。

## 4. 内部对象模型

- 用 MSVC RTTI 名称定位虚表，再按虚表指针在堆里找实例。RTTI 名字形如 `.?AVPWColorSelectionModel@Planeswalker@@`。运行时 RTTI 存在；早期"RTTI 搜索失败"是 PE `.rdata` 扫描边界处理错误，不是事实。
- 已验证存在且可定位的对象：`PWColorSelectionModel`、`PWCurrentColorManager`、`PWColorSelectionController`、`PWColorSaver`、`PWColorHistoryManager`、`PWVault`、`PWApplicationColor`、`PWSmartColorBoxCtrl` / `PWColorBoxCtrl` / `PWColorPickerCtrl` / `PWColorCircleView`。
- 定位手段：`research/tools/cspmem.py`（外部进程读写 + RTTI→vtable→实例）、`research/tools/resolve_vtable.py`（运行时 vtable 反查 RTTI 名）。
- 动态验证手段：虚表槽 hook（把槽位改成注入 DLL 里的 thunk，记录参数后跳回）比硬件断点安全；硬件执行断点适合抓单次调用现场；写断点用于定位字段。

## 5. 主色数据模型（已确认）

### 5.1 状态布局

- `PWColorSelectionModel +0x58` → `PWColorSaver` 数组，每项 `0x60` 字节。
- `PWColorSelectionModel +0x70` → 当前索引：`0` = 主色，`1` = 子色。
- 索引 0 的 saver 里，12 字节颜色载荷位于 `+0x38..+0x43`；实测 `tag=4 / flags=8`（type 4 路径）与 `type=1 / flags=1`（RGB 输入框路径）都出现过。

### 5.2 读颜色

- 入口：模块 RVA `0x1BFE280`，原型 `void(__fastcall*)(PWColorSaver*, uint8_t out[12])`。
- 输出 3 个 32-bit 字，每个字内是**重复的 16-bit 通道值**（0..65535）。取低 16 位后按 0..65535 → 0..255 四舍五入。
- 读索引 0 即主色。实测读回与 RGB 输入框显示逐值一致（例：`(214,201,228)`、`(91,177,43)`）。

### 5.3 写颜色

- 入口：模块 RVA `0x1C00B40`，即"按类型 1 构造 `PWColorSaver` 并提交到模型索引 0"的包装函数。
- 输入 3 个 32-bit 通道字，每个由对应 8-bit 值的重复构成：`91 → 0x5B5B5B5B`（即 `b * 0x0101` 再高低半字重复）。
- 调用后 CSP 自己更新模型状态、触发通知，调色板/画笔同源刷新。实测外部写入 `(120,80,200)` 后读回一致，再恢复原色也一致。

### 5.4 副色读写（2026-12-05 实测）

- 副色与主色共用 `PWColorSelectionModel +0x58` 指向的 `PWColorSaver` 数组，单项步长 `0x60`；副色 saver 是数组索引 1。`+0x70` 是当前选中索引，不是本次读写目标的唯一来源。
- 读取入口仍为 RVA `0x1BFE280`，参数为目标 saver 和 12 字节输出缓冲区。读取副色时传入 `array + 0x60`，输出通道解码与主色相同。
- 写入入口仍为 RVA `0x1C00B40`，ABI 为 `void(__fastcall*)(PWColorSelectionModel*, uint32_t index, void* rgb, uint32_t, uint32_t)`。第二个参数传 `1` 会提交副色，RGB 输入仍是三个重复 16-bit 的 32-bit 通道字。
- 动态验证：副色原值 `(28,32,31)`，通过索引 1 写为 `(29,32,31)` 后读回一致；主色保持 `(152,204,59)`。随后用同一入口恢复副色 `(28,32,31)` 并读回一致，主色仍为 `(152,204,59)`。CSP 在操作前后均响应。验证仅改变并恢复颜色状态，没有绘制笔画。
- 因此副色的读写入口和提交语义与主色相同，区别仅在 saver 数组索引及读函数的 saver 指针。该结论适用于 5.1.1.0 x64，其他版本未验证。

### 5.5 type 4 路径（不要混用）

- 主色 setter 链还包含 `0x1C002F0`（构造临时 saver 的封装）、`0x1C003E0`（比较并提交索引槽，更新 `+0xD4` 状态并通知）、`0x1C005C0`（type 4 模型更新入口，用户改色时被命中）、`0x1C00600`、`0x1C006E0`。
- `0x1C005C0` 携带的 12 字节是**不透明载荷**（tag 4），不是 R,G,B 三个字节。把它当 HSL 或缓存回灌会量化漂移；把只读检查 `0x7FD7790` 的输出直接喂给 `0x1C005C0` 会让 CSP 退出（已发生一次）。**不要再试**。

## 6. 误导路径与已排除项（避免重复劳动）

1. **全内存数值搜索**：对 1.07~1.09 GB 已提交内存穷举 RGB(0..1 / 0..255 / linear)、Lab、XYZ、HSL、HSV、ICC 16 位等编码，全部 0 命中（只有噪声误报）。主色不是独立数值字段，此路不通。
2. **内存快照差分**：单次改色 3~4 万个块变化，绝大多数是色轮/面板重绘缓冲；按对象图做 depth 4 差分也有约 250 个对象字节变化，全是 UI/分配器噪声。
3. **ICC/PCS 缓冲**：XYZ 3×float、归一化 Lab 三元组（如 `+0x170/+0x140/+0x0` 命中的三处）是 `CIccApplyCmm` 转换缓存，改色时会重写，但**写它无效**，CSP 会重算覆盖。已彻底排除，不要当主状态或 setter。
4. **vtable 槽批量 hook 已排除**：`PWApplicationColor` slots 11/16/19/26–39/45/46；`PWVault` 的共享 `PWView` 次级基类 slots 8–24；`PWColorSelectionModel` / `PWColorSetModel` slots 2–3、5–7；`PWColorSelectionController` slots 7/9；`PWCurrentColorManager` slots 3/4；picker / color box / smart color box / circle view / selection view 的 slot 0。这些探针安装后的实际改色都没有相关回调。
5. **slot 0 不是通知入口**：旧判断有误。`PWColorBoxCtrl` / `PWSmartColorBoxCtrl` / `PWColorPickerCtrl` 的 slot 0 是带业务参数的虚函数，slot 1 才是删除析构。
6. **命令/状态键不是执行入口**：`applicationchangemaincolor` 等共享注册器 `0x19E66C0` 只写命令描述符；`DrawColorMainRed/Green/Blue` 通过 `0x20E60B0` 注册的是通用状态键。两者都只是注册，改它们不改变颜色。
7. **模拟输入**：`PostMessage` / `keybd_event` 对自绘 UI 无效，还会抢焦点点到别的窗口。已被用户明确否决，不要再用。
8. **UI Automation**：自绘 `PW*` 控件无 UIA 树，不可用。
9. **历史面板候选回调**：`URColorHistoryController` 的候选方法和 `URColorHistoryModel` 的通用处理方法没有命中历史追加；`RVA 0x19CEC60` 的命中对象实际为 `PWScrollView`，属于通用视口查询，不能作为历史记录入口。
10. **当前主/副色模式不需要从颜色值或历史推断**：`PWColorSelectionModel +0x70` 是活动颜色槽索引，`0` 为主色、`1` 为副色；`PWCurrentColorManager +0x08` 是同步状态。两字段在手动切换时同一时刻改变，不能把当前色值或最近历史项当作活动槽判据。
11. **键盘焦点字段初轮采样未确认**：运行时定位到 `PWKeyboardDispatcher` 与 `UXFocusScopeView` 实例后，对画布、图层名行和笔刷尺寸数值框做只读采样。数值框被选中时未能确认进入文本插入态，Windows GUI 线程状态也没有报告插入光标；分派器与焦点视图中观测到的变化是短暂指针或几何字段变化，未证实为文本输入状态。不要将 `PWKeyboardDispatcher +0x150` 或其邻近指针字段视为焦点标志。
12. **`PWKeyboardDispatcher` 临时指针尚未证实为门控**：本轮文字编辑态样本中，主实例 `+0x20` 指向一个次级 `PWKeyboardDispatcher` 实例，次级实例 `+0x18` 回指主实例；退出编辑时关联指针曾清空，但切换附近也有短暂置入/清空。该关系与文字编辑相关，仍需更多状态样本确认，不能单独当作通用焦点标志。
13. **`PWTextInput` 实例总数不是焦点标志**：空闲时已有 43 个实例，图层名编辑期间增至 44，说明总数差只能用于同一会话的对照，不能作为通用焦点入口。
14. **`PWEditBox` 与快捷键抑制状态相关，但不是已证实的 CSP 内部读取点**：`PWEditBox` vtable RVA 为 `0x458FD58`。普通图层名编辑和笔刷尺寸数值编辑时各出现一个实例，退出后消失；同会话按 S 对照也显示编辑时快捷键受抑制、非编辑时快捷键触发。全堆扫描只适合离线定位，不适合作为逐键读取方案；生命周期入口见第 15 条。尚未证明 CSP 快捷键分派器直接查询该对象。
15. **`PWEditBox` 生命周期入口已通过运行时样本核对**：在目标 EXE `.text` 中，`0x1A4B4C0` 将 `0x458FD58` 写入 `this` 首字段；工厂函数 `0x1A4EC80` 分配 `0x4D0` 字节后直接调用该构造函数。vtable slot 1 指向 `0x1A4B840`，该函数先恢复同一 vtable，释放多个成员，并在参数低位为 1 时按 `0x4D0` 大小释放对象，符合 deleting destructor。2026-12-05 的一次性硬件执行断点样本中，双击图层名进入内联编辑时命中构造函数，按 Esc 退出时命中删除析构函数；两次 `RCX` 为同一对象地址，析构标志为 `1`，均在主 UI 线程。探针只记录寄存器参数并自动移除断点；CSP 操作前后保持响应。该样本验证了图层名编辑路径可用生命周期事件维护实例集合；数值框的行为已验证，但其生命周期入口仍待单独采样。
16. **`PWTextLayerEdit` 生命周期入口已通过运行时样本核对**：vtable RVA `0x45E05D0` 的构造写入点位于 `0x24A99C0`，删除析构位于 slot 1 `0x24AB0E0`；工厂 `0x24B2D60` 分配 `0x2488` 字节后调用构造函数。第二次一次性硬件执行断点样本中，进入画布文字编辑时命中构造函数，按 Esc 退出时命中删除析构函数；两次 `RCX` 为同一对象地址，析构标志为 `1`，且均在主 UI 线程。该路径可与 `PWEditBox` 生命周期集合合并作为已观测编辑态的低成本门控。

17. **不要子类化 CSP 主窗口的 WndProc**（2026-12-06，10 个崩溃 dump 确认）：主窗口的 `GWLP_WNDPROC` 在插件拿到它时已是 `comctl32.dll+0x2CC00`（`_SubclassWndProc`，`DefSubclassProc` 在 `0x2CD80`），即它的窗口过程链由 comctl32 的子类化机制管理。用 `SetWindowLongPtrW(GWLP_WNDPROC)` 换成自己的过程后，comctl32 会把该过程记成链的终点，形成 `_SubclassWndProc → 链上各项 → 插件过程 → CallWindowProc(_SubclassWndProc) → …` 的自我递归，任何消息都会爆栈（`0xC00000FD`）。需要在该线程执行代码时，用装在线程上的 `WH_GETMESSAGE` 钩子，或改用 comctl32 的 `SetWindowSubclass`；主窗口只当“线程定位器”读。

## 7. 关键 RVA 表（仅 5.1.1.0 x64）

| 用途 | RVA |
| --- | --- |
| `PWEditBox` vtable | `0x458FD58` |
| `PWEditBox` 构造函数 | `0x1A4B4C0` |
| `PWEditBox` 删除析构函数（vtable slot 1） | `0x1A4B840` |
| `PWEditBox` 分配并构造工厂 | `0x1A4EC80` |
| `PWTextLayerEdit` vtable | `0x45E05D0` |
| `PWTextLayerEdit` 构造函数 | `0x24A99C0` |
| `PWTextLayerEdit` 删除析构函数（vtable slot 1） | `0x24AB0E0` |
| `PWTextLayerEdit` 分配并构造工厂 | `0x24B2D60` |
| `PWColorSelectionModel` vtable | `0x459D058` |
| 模型 vtable 首方法（签名校验用） | `0x1BFF650` |
| 读 RGB（saver → 12 字节） | `0x1BFE280` |
| saver 字段复制（定位线索） | `0x1BFDF00` |
| type 4 模型更新入口 | `0x1C005C0` |
| 提交索引槽并通知 | `0x1C003E0` |
| 临时 saver 封装 | `0x1C002F0` |
| type 4 辅助 | `0x1C00600` / `0x1C006E0` |
| 写 RGB（type 1 包装，提交索引 0） | `0x1C00B40` |
| 直接调用 setter 的 UI/状态分发路径 | `0x1E57D51` |
| 命令注册器（仅注册） | `0x19E66C0` |
| 状态键注册器（仅注册） | `0x20E60B0` |
| 只读转换检查（输出不可回灌） | `0x7FD7790` |

签名校验（`bridge/src/csp_main_color_bridge.cpp` 的 `IsSupportedBuild`）：模型 vtable 首方法、读函数、写函数三处代码前缀同时匹配才启用。

## 8. 遗留问题 / 下一步

- type 4 的 12 字节载荷语义未解（可能是颜色管理上下文下的 Lab/ICC 通道），不影响当前 RGB 读写。
- 子色（索引 1）与主色共用同一套读写入口，桥接已暴露 `get_sub` / `set_sub`。
- 最近使用色的独立存储与颜色历史的关系未探索。

### 8.1 颜色历史记录（只读定位，2026-12-05 实测）

- 目标版本仍为 CSP EX 5.1.1.0 x64。通过 `PWColorHistoryManager` RTTI 重新定位当前实例后，历史条目位于该对象 `+0x18` 所指对象的 `+0x70` 指针数组中。实例地址和数组地址随进程会话变化，必须运行时重新定位。
- 数组每项 `0x10` 字节，首个指针指向 `PWColorSetItem`，后一个指针为配对所有权对象。该实例中数组从新到旧排列。
- `PWColorSetItem +0x08`、`+0x0C`、`+0x10` 分别保存 R、G、B。每个 32 位字由同一 16 位通道值重复组成。读取每字低 16 位，并按 `round(value * 255 / 65535)` 转为 8 位 RGB。
- 动态样本核对结果：最近五项依次为 `(152,204,59)`、`(116,90,53)`、`(196,163,115)`、`(106,65,76)`、`(206,84,117)`，与用户按时间提供并确认进入历史的颜色一致。该结构及通道语义由只读进程内存核验，未写入历史对象。
- 探测教训：仅比较 `PWColorHistoryManager` 本体和第一层目标会漏掉嵌套数组，单次颜色样本也会产生大量 UI 与分配器差异。应沿对象指针关系比较历史项集合，并用连续多个已知样本验证顺序和通道解码。
- 补充实测（2026-12-05，桥接 v6）：通过 `0x1C00B40` 写 saver 并提交**不会**追加历史条目（写入前后 `history[0]` 不变）；历史是“用过的颜色”记录，`history[0]` 也不保证等于当前主色。历史数组只读解码，未写入。

### 8.2 当前活动颜色槽（2026-12-05 实测）

- 当前目标仅区分主色和副色。活动槽的直接读取位置是 `PWColorSelectionModel +0x70`：`0` = 主色，`1` = 副色。此字段与模型的 saver 数组索引相同，但语义是当前活动槽。
- `PWCurrentColorManager +0x08` 是同步的活动槽状态副本，动态切换时与模型字段同一时刻变化。读取实现优先使用 `PWColorSelectionModel +0x70`，可由已验证的模型 RTTI/vtable 运行时定位。
- 动态验证：用户确认初态为主色，切换到副色后两字段均从 `0` 变 `1`；切回主色后均从 `1` 恢复为 `0`。三次观测均对应同一 CSP 会话，进程保持响应。验证只读采样，没有改写字段或模拟 UI 输入。
- 本结论覆盖主/副色选择。透明色状态未探测，不能据此判断透明色模式。

### 8.3 键盘快捷键与文本编辑焦点（2026-12-05 实测）

- CSP 中可定位到 `PWKeyboardDispatcher`、`UXFocusScopeView`、`UXTextView`、`PWEditBox` 与 `PWTextInput` 实例。通过界面控制点击画布、图层名行和笔刷尺寸数值框，并连续只读采样上述对象。
- 数值框显示选中态时，辅助功能树仍只暴露窗口与通用窗格；`GetGUIThreadInfo` 返回 CSP 顶层窗口为活动/焦点窗口，未报告 caret。此次操作未确认进入文本插入状态，因此不能声称已覆盖“在文本框内输入字符”的状态。
- `PWKeyboardDispatcher` 主实例 `+0x20` 出现短暂指针设置后清零，`+0x150` 也短暂出现指针值；后者在后续读取时已失效。`UXFocusScopeView` 多个字段变化符合视图几何更新特征。它们都没有形成可稳定读取、可与文本输入状态对应的标志。
- 对已定位分派器虚表的静态检查中，可见槽位对应析构、引用计数辅助或返回 RTTI 名称的函数；键盘事件分派与快捷键抑制路径尚未由这些槽位确定。`PWKeyboardEventParameter` 与 `PWHotKeyEventParameter` 的 RTTI 存在，但只凭类名不足以确定输入抑制条件。
- 后续用户创建了画布文字控件并确认处于文字编辑态。此时运行时存在一个 `PWTextLayerEdit` 实例，其 vtable RVA 为 `0x45E05D0`，对象 `+0xD8` 的低位为 1。用户按 Esc 退出编辑态后，重新按该 vtable 扫描不再找到实例。这个实例生命周期与文字编辑态一致，可作为当前文字层编辑模式的只读候选标志。该类实例释放后地址会被复用，必须每次按 RTTI/vtable 重新定位，不能继续读取旧地址。
- 再次进入文字编辑后，用户按下单字母键 S，S 被插入文字，工具没有切换。该次只读扫描同时找到 `PWTextLayerEdit` 实例，`+0xD8` 为 `0x39`；这证明候选对象与 CSP 实际接受文字输入的状态同时存在，但未证明 CSP 快捷键抑制代码直接读取它。
- 同一文字编辑态下，主 `PWCommandDispatcher +0x60` 指向新建的次级 `PWCommandDispatcher` 对象；该对象内含 `PWKeyboardDispatcher` 子对象，子对象 `+0x18` 回指主键盘分派器，主键盘分派器 `+0x20` 又指向该子对象。用户删除测试字符并按 Esc 后，重新扫描不到 `PWTextLayerEdit` 和次级命令分派器，主 `PWCommandDispatcher +0x60` 与主 `PWKeyboardDispatcher +0x20` 均为零。由 RTTI/vtable 重新定位主分派器后读取 `+0x60`，是目前对画布文字编辑态最直接的只读候选入口。
- 该指针链与“按 S 后 S 成为文字、快捷键没有切换工具”的样本一致，但尚未证明 CSP 的快捷键抑制逻辑直接读取 `PWCommandDispatcher +0x60`。它也可能代表更一般的嵌套命令上下文，需用普通文本框焦点样本区分。
- 同次进入/退出对照中，唯一的 `UXFocusScopeView`（`+0x48`、`+0x60`）和 `UXTextView`（`+0x58`）字段没有随编辑状态变化，不能作为已证实的编辑态开关。`PWKeyboardDispatcher +0x20`、`+0x150` 在切换附近短暂置入后清零，也不稳定。
- `PWTextLayerEdit` 虚表 slot 71 的实现读取 `+0xD8` 并与第二参数按位与；当前编辑态样本中该字段为 `0x39`，因此第二参数为 1 时结果为 1。尚未证明快捷键抑制分派路径调用此槽，也未验证该标志能覆盖图层名、数值框等其他文本输入控件。CSP 在采样后保持响应。
- 补充实测（2026-12-05，图层名内联编辑）：双击图层名后出现一个 `PWEditBox` 实例；该实例的 `+0x48`、`+0x58`、`+0x68` 读数均为 `1`，`+0x70` 为 `0x17C`。这些字段的语义尚未确认。名称框内按 S 后输入内容显示为 `s`，编辑框仍保持打开；按 Esc 后编辑框关闭，原图层名 `2132132` 保持不变。退出后 `PWEditBox` 实例数恢复为 0，`PWTextInput` 实例数由 44 回到 43，CSP 保持响应。对象地址为会话堆地址，不记录、不复用。
- 补充实测（2026-12-05，笔刷尺寸数值框）：双击数值文本进入蓝色编辑态时，扫描到一个 `PWEditBox` 和 44 个 `PWTextInput`；`PWEditBox +0x48/+0x58/+0x68` 均为 `1`，`+0x70` 为 `0x86`。按 S 后数值未变化，也没有打开颜色历史面板；按 Esc 退出后，`PWEditBox` 回到 0 个，`PWTextInput` 回到 43 个，数值保持原值，CSP 保持响应。数值控件只接受数值，因此此样本可证明 S 未执行快捷键，但不能证明 S 字符被接受。
- 负对照（2026-12-05，未进入数值文字编辑态）：单击数值控件但没有出现蓝色文本编辑态时，`PWEditBox` 为 0；随后按 S 打开颜色历史面板。紧接着双击数值文本进入蓝色编辑态，`PWEditBox` 为 1，按 S 未打开该面板。该同会话对照支持“活动 `PWEditBox` 存在时单字母快捷键受抑制”的动态判断。
- 查找该 `PWEditBox` 实例的堆引用后，命中多个容器/列表引用，未能确认其中哪个是键盘分派器实际读取的活动焦点入口。静态检查目前也没有把键盘事件分派路径连接到 `PWEditBox` 字段或 `PWTextLayerEdit` 标志。
- 一次性硬件执行断点实测（2026-12-05，图层名内联编辑）：主 UI 线程分别命中 `PWEditBox` ctor RVA `0x1A4B4C0` 与删除 dtor RVA `0x1A4B840`，两次 `RCX` 为同一对象；dtor `RDX=1`。断点命中后各自立即禁用，结束时恢复线程原调试寄存器并移除 VEH。该结果核实图层名内联编辑可用 ctor/dtor 事件维护实例集合，且不需要全堆扫描。探针未修改 CSP 对象或输入状态，源文件和日志保留在外部测试目录且未纳入仓库。
- 对画布文字编辑对象 `PWTextLayerEdit`（vtable `0x45E05D0`）静态交叉引用得到 ctor `0x24A99C0`、slot 1 删除 dtor `0x24AB0E0` 和工厂 `0x24B2D60`；工厂分配大小为 `0x2488`。同日实测进入/退出画布文字编辑均在主 UI 线程命中相应函数，且 ctor/dtor 的 `RCX` 对象地址相同，dtor `RDX=1`。
- 当前低成本方案是对 `PWEditBox` 和 `PWTextLayerEdit` 的已定位 ctor/dtor 建立生命周期事件集合，快捷键反馈侧只读检查集合是否非空，不再按键扫描进程内存。两类编辑路径均已在目标 UI 线程实测到同一对象地址的创建/销毁事件；图层名、数值框与画布文字编辑的行为样本也支持相应门控。实现时应维护对象集合或计数以兼容多实例，并确保探针/钩子按 RVA 定位、只在目标版本启用。尚未静态证明 CSP 自身分派代码直接读取该集合或候选对象，因此已定位的是面向反馈系统的工程入口，CSP 内部判断分支仍未还原。
- 实现落地（2026-12-05，插件 v7）：`bridge/plugin/csp_color_plugin.cpp` 在 CSP 主 UI 线程的 Dr0–Dr3 上挂 4 个执行断点（`0x1A4B4C0` / `0x1A4B840` / `0x24A99C0` / `0x24AB0E0`），VEH 里按 `RIP` 增减 `PWEditBox` / `PWTextLayerEdit` 的实例计数；键盘钩子读到计数 >0 时单键绑定既不触发也不吞键。装门控时挂起/恢复 UI 线程各一次，之后只在 ctor/dtor 命中时进出 VEH，不挂全局断点。已知弱点：计数只靠 dtor 递减，某次析构没命中就会停在 >0，单键热键持续被抑制（见 `docs/bridge.md` §10 已知边界）。

## 9. 工具链坑位

- `cl` 必须加 `/utf-8`，否则中文注释导致 MSVC 解析错误。
- ctypes 调 `WriteProcessMemory` 必须设 `argtypes/restype`，否则报 998。
- 快照差分按地址对齐，不能按列表顺序 zip（区域数量会变）。
- 浮点求和哈希会溢出，改用 uint32 乘常数累加。
- 注入到管理员权限的 CSP 需要同等级权限。
