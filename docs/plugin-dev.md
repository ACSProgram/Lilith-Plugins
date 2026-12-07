# CSP FilterPlugIn 开发经验

面向 CLIP STUDIO PAINT EX 5.1.1.0 x64（host version 6）。只写本仓库四个插件验证过的事实，具体插件的构建命令和参数见各插件 `README.md`。

## 1. 插件加载机制

- `PlugIn\PAINT` 下的 DLL 在 CSP 启动时全部加载，不需要点滤镜菜单。把 DLL 放进该目录，机制上等于启动即进入进程。
- 正版滤镜插件只导出一个 `TriglavPluginCall`，并带 CELSYS 数字签名与版本资源（5.1.2.0）。文件插件 `.cfpi` 导出 `FPWFilePlugInEntryPoint`。
- 没有版本资源会被拒绝；校验只看版本资源，不依赖文件签名。
- 真实 ABI（反汇编官方 `Zigzag.dll` 入口得出）：

  ```text
  int TriglavPluginCall(int* status, void** instance, uint32_t command, void* host)
  ```

  - `0x101` 创建实例：成功时写 `*instance`（0x40 字节不透明实例）并把 `*status` 置 0；失败置 -1。
  - `0x102` 销毁实例。
  - 返回值本身不被使用，结果看 `*status`。
- `*status = -1` 会让 CSP 弹「只有 PAINT 的最新版才能使用下列文件名的插件」；按成功初始化返回则不弹。
- 只做桥接、不注册滤镜也是合法形态：`0x101` 按成功返回、不注册任何滤镜，CSP 的滤镜列表不会多出项目。不需要转发给正版插件的入口。
- 需要长期驻留的 DLL 用 `GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN)` 钉在进程里，避免宿主释放插件时后台线程和钩子代码被卸载。

## 2. 初始化顺序

按官方滤镜（Dust / GaussBlur）反汇编核对出的顺序：

1. 检查 `hostVersion >= 2` 才继续；
2. 设置分类/名称 → 预览开关 → 目标图层类型；
3. 创建属性 → `setPropertyProc` → **`setPropertyCallBackProc`** → 释放属性；
4. CSP 5.1.1.0 上不调用 `PropertyService2::setItemStoreValueProc`；每轮处理从运行属性对象读取当前值。

- 属性回调必须设置，否则 CSP 打开滤镜或刷新属性时调用空指针，表现为 BEX64 / c0000005。
- 官方滤镜不调用 `setUseBlankImageProc`，自己的插件也不要调。

## 3. 属性面板

- 面板完全由 CSP 按 property 自动生成：控件顺序、滑块长度、对话框尺寸插件都改不了，SDK 没有对应接口。
- 已验证可用的控件组合：`Decimal + Default`（滑杆）、`Decimal + PushButton`（按钮）、`Boolean + Default`（勾选）。
- `PushButton` 必须给 min/max，否则构建面板阶段宿主直接崩。
- `String` 控件官方滤镜没用过，宿主行为未验证，不要默认启用。
- 一般不要在属性回调里回写属性值。返回 `Modify` 会请求宿主重新处理属性或滤镜。若运行中收到连续值通知，应合并同一轮请求，避免每个通知都触发重启。按钮动作需要独立保留其重启请求，不能被滑杆通知的合并逻辑吞掉。
- LightGrade 的复位按钮是已实测例外。按钮回调使用传入的 property 和 `setDecimalValueProc` 将各滑块归零，设置期间用 state 标记屏蔽同步重入的值变更通知，再返回 `Modify` 更新预览。不要把这个做法扩展到 `FilterRun`，也不要改用 `setItemStoreValueProc`。
- 通知回调可能在宿主属性通知栈内重入，不要在回调里再调用属性服务读取值；在滤镜运行阶段读取。
- 当前属性值在 `ProcessStateStart` 后读取。Ben3Cutout 在 Start 前读到的是默认值，即使 getter 返回成功；跨插件不要把初始化时或 Start 前的值当成用户当前值。

## 4. 预览

- 预览由宿主驱动。`processProc` 返回 `Exit` 时结束本轮，返回 `Restart` 时重跑滤镜处理。
- 官方 GaussBlur 的反汇编显示，`Start` 只在首轮调用；收到 `Restart` 后重跑处理循环，不重新调用 `Start`。稳定完成时才调用 `End`，并继续检查 `End` 返回的 `Continue` / `Restart` / `Exit`。
- 参数回调可能在 `processProc(End)` 内重入。属性变更返回 `Modify` 可触发宿主重启；只在同一处理 pass 内合并重复滑杆通知，每次 `Restart` 开始新 pass 时重置合并状态。按钮通知需单独处理，避免被合并后延迟到宿主退出对话框才执行。
- 在 `Continue` 阶段收到 `Exit` / `Restart` 时直接结束或重跑本轮，不要再补发 `End`，否则宿主可能把预览阶段当成确认完成。
- LightGrade 不依赖全图统计的参数可直接按宿主块处理；分块核心复用工作线程和参数派生表，避免每块启动线程或重建曲线。常见 RGB 四通道无选区图层可在目标块内直写，非标准通道或选区走缓冲兼容路径。
- LightGrade 的纹理、清晰度、高光/阴影依赖低频亮度金字塔，去朦胧依赖全图空气光估计；启用这些效果时必须先完成对应预处理，之后再分块更新目标图层。
- 分块输出应与整图参考路径对比，并在非整齐块尺寸下验证坐标相关抖动相位连续；测性能时使用高精度单调时钟，避免毫秒计时器分辨率掩盖差异。

## 5. 像素读写

- 用分块接口 `getBlockImageProc` 读、写同一函数直接改图层像素（Ben3Cutout / LightGrade 都走这条路径）。
- 对不依赖全图数据的效果逐块读入、处理并写回，临时像素缓冲按图块分配；避免把整图暂存后才开始输出。若算法确实需要全图统计，保留必要的预处理并在该阶段报告进度，再分块写出。
- 多块处理不要在每块内创建/销毁线程，也不要重复构建不随图块变化的曲线或转换表；使用单次运行内复用的工作线程与派生参数缓存，并通过基准对比调节并行粒度。
- 整幅 `getBitmapProc` / `setBitmapProc` 在 CSP 6 上单次 2.5 s 以上，而且写回不一定生效，不要再用。
- 每次分块访问校验 rect / rowBytes / channel index，越界只跳过该分块。
- 有选区时只写选区内；图层类型不支持（CMYK、二值、矢量、文字、3D、调整层）直接失败，不改像素。
- 插件不能新建图层、蒙版或选区；结果是覆盖当前层，靠 CSP 撤销。
- alpha 一般保持不动；写入前检查 NaN / Inf，异常值按 0 处理并记日志。

## 6. 崩溃坑速查

| 现象 | 原因与处理 |
| --- | --- |
| 打开滤镜 / 刷新属性时 BEX64、c0000005 | 没设 `setPropertyCallBackProc`，宿主调了空指针 |
| 打开属性面板就崩（BEX64，日志只有 init） | 检查是否调用 `setItemStoreValueProc`；5.1.1.0 上已验证该调用会导致属性面板崩溃 |
| 滑块值每次都像默认值 | 在 `ProcessStateStart` 后读取运行属性；Start 前 getter 即使成功也可能返回默认值 |
| 构建面板阶段宿主崩溃 | `PushButton` 没给 min/max |
| 参数通知或预览切换后滤镜提前完成 | 检查 `processProc` 的返回值；`Restart` 后重跑处理且不重复 `Start`，`Exit` 时结束当前处理，不要把它当作稳定完成 |
| 启动弹「需要最新版 PAINT」 | `0x101` 返回 -1，或没写 `*status` / `*instance` |
| 插件不加载、提示「只有最新版才能使用」 | 缺版本资源（5.1.2.0 / CELSYS），或没有导出 |
| 栈溢出 0xC00000FD | 子类化了 CSP 主窗口 WndProc，见 `docs/reverse-engineering.md` |

## 7. 色彩

- 输入是 8bit sRGB（CSP 内部 16bit：写入按 `b * 0x0101` 复制，读回量化，误差 ±1/255）。
- 没有 RAW 高光余量：高光 -100 是把高光压回去，不是恢复削顶通道。
- 8bit 管线注意色带，可用抖动（LightGrade 用 4×4 Bayer）。
- LUT 直接作用在 8bit sRGB 像素值上，不做色彩空间转换；为 log 素材做的 LUT 直接用会偏。

## 8. 失败处理与日志

- 所有失败只记日志并返回 `Failed`，不弹 MessageBox：SDK 没有提供插件调用宿主对话框的接口，官方滤镜也只返回失败。
- 入口 `TriglavPluginCall` 外层兜 `try/catch(...)`；内部函数调用包 SEH，异常只让本次请求失败。
- 日志写 `%LOCALAPPDATA%`，不在安装目录写任何东西。

## 9. 部署与分发

- DLL 由用户放进 `PlugIn\PAINT`，agent 不写安装目录、不替用户重启 CSP。
- 两种分发形态：
  - 外部服务版：DLL + JSON 配置 + 本机服务（HTTP / MessagePack），模型路径可配。
  - 打包版：DLL + ONNX 运行时 + 模型一起放进 `PlugIn\PAINT`，随 CSP 分发。
- 打包版的运行时 DLL 统一改名 `.bin`（如 `onnxruntime.bin`），避免 CSP 把它们当插件扫描。
- 服务进程用 Job 对象绑定：CSP 正常退出时主动停服务，崩溃/强杀时 Job 一起回收，避免孤儿进程。
- 端口自动挑空闲的；模型从 DLL 同目录加载；首次运行生成真实 DLL 名的运行时，同盘优先硬链接，没有写权限时退回 `%LOCALAPPDATA%`。

## 10. 构建环境

- Windows x64 + MSVC，编译脚本是 `.bat`，内部调 `vcvars64.bat`；换机器要改脚本里的 VS 路径。
- `call vcvars64.bat` 之前先 `set "PATH=%SystemRoot%\System32;%PATH%"`：agent shell 的 PATH 可能不含 System32，vcvars 靠 `reg`/`where` 探测 SDK 会静默失败，症状是找不到 `crtdbg.h` / `winapifamily.h` / `kernel32.lib` / `rc.exe`。
- `cl` 必须加 `/utf-8`，否则中文注释会让 MSVC 解析报错。
- 各插件附带的 `sdk/TriglavPlugInSDK` 是只读参考，不要改。
