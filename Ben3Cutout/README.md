# Ben3Cutout — CSP 滤镜：BEN3 抠图（输出黑白图）

把当前栅格图层做 BEN3 抠图，输出**黑白图**——主体黑色、背景白色，alpha 不变。之后在 CSP 里执行 `亮度转不透明度`（白变透明、黑保留），就得到抠图结果。

菜单入口：`滤镜 → Lilith → BEN3 抠图`（打包版显示为 `BEN3 抠图（打包版）`）。

## 当前状态

**0.1.1**，可用。外部服务版与打包版各产出一个 DLL，可以并存。没有预览，推理期间 CSP 界面会卡住。两个 DLL 的版本资源都是 `Lilith 0.1.1.0`。

## 功能 / 参数

| 参数 | 范围 | 说明 |
| --- | --- | --- |
| 边缘羽化 | 0–100 px | 默认取配置里的 `feather`，面板里可改 |

### 配置（仅外部服务版）

配置文件和 DLL 同目录：`Ben3Cutout.json`，改完重启 CSP 生效。打包版不需要这个文件。

```json
{
  "host": "127.0.0.1",
  "port": 10033,
  "modelPath": "F:/Programs/Lilith Server/tests/resources/models/BEN3/ben3_fp32_opt.onnx",
  "modelPathBase": "server",
  "modelBaseDir": "",
  "autoLoad": true,
  "timeoutMs": 20000,
  "loadTimeoutMs": 120000,
  "maxSide": 1024,
  "feather": 0,
  "idleUnloadMs": 600000,
  "logPath": ""
}
```

| 字段 | 说明 |
| --- | --- |
| `host` / `port` | Lilith Onnx 服务地址。只支持 http，host 不要带路径。 |
| `modelPath` | BEN3 onnx 路径。绝对路径或相对路径都行。 |
| `modelPathBase` | `server`：相对路径原样发给服务端，由服务端按自己的工作目录解析（推荐）。`plugin`：相对路径由插件按 DLL 目录解析成绝对路径再发给服务端（要求同一台机器）。 |
| `modelBaseDir` | 仅 `plugin` 模式有用，作为相对路径的基准目录；为空则用 DLL 目录。 |
| `autoLoad` | 首次执行滤镜时先 `/health` 确认服务可达，再按 `modelPath` 调 `/load`。`/health` 的 models 不代表当前加载状态，不能拿来跳过 `/load`。 |
| `timeoutMs` | `/infer` 超时。CPU 跑 BEN3 约 5 秒，建议 ≥ 15000。 |
| `loadTimeoutMs` | `/load` 超时。模型大，建议 ≥ 60000。 |
| `maxSide` | 发给 BEN3 前的最长边，最大 1024。 |
| `feather` | 默认羽化像素；滤镜面板里还能改。 |
| `idleUnloadMs` | 空闲多久后让服务端 `POST /unload` 释放 BEN3 显存，默认 `600000`（10 分钟）。`0` 关闭；只控制本插件加载的 BEN3。 |
| `logPath` | 为空写 `%LOCALAPPDATA%\Lilith-Ben3Cutout.log`；可写相对 DLL 目录的路径。 |

相对模型路径示例：

```json
"modelPath": "tests/resources/models/BEN3/ben3_fp32_opt.onnx",
"modelPathBase": "server"
```

这只在服务端的工作目录正好是 `F:\Programs\Lilith Server` 时有效。服务端从别处启动时请用绝对路径，否则会报 `Unable to access 'path'`。`modelPathBase: plugin` 可相对 DLL 目录解析，但跨盘时仍建议绝对路径。

## 构建

```bat
build\compile.bat          :: 外部服务版
build\compile_bundled.bat  :: 打包版
build\compile_test.bat     :: 独立自测
```

产物：

```text
build\plugin\Ben3Cutout.dll     + build\plugin\Ben3Cutout.json   （外部服务版）
dist\Ben3CutoutBundled.dll      + dist\OnnxRuntimeEngine + dist\model  （打包版）
```

## 安装

外部服务版：

1. 关闭 CSP。
2. 把 `Ben3Cutout.dll` 和 `Ben3Cutout.json` 一起放进：

   ```text
   D:\Painting\CELSYS\CLIP STUDIO 1.5\CLIP STUDIO PAINT\PlugIn\PAINT\
   ```

3. 启动 CSP，菜单里应出现 `滤镜 → Lilith → BEN3 抠图`。

## 打包版

另有一个独立的打包版，适合把整套东西放进 `PlugIn\PAINT` 随 CSP 一起分发：

```text
PlugIn\PAINT\
  Ben3CutoutBundled.dll
  OnnxRuntimeEngine\
    Lilith-OnnxRuntimeEngine-Server.exe
    *.bin
  model\ben3_fp32_opt.onnx
```

- 不需要 `Ben3Cutout.json`。
- `OnnxRuntimeEngine` 里的运行库统一改成 `.bin`（例如 `onnxruntime.bin`），CSP 不会把它们当插件 DLL 扫描。
- 第一次执行滤镜时，DLL 在 `PlugIn\Ben3CutoutRuntime`（PAINT 的同级目录）生成真实 `.dll` 名字的运行时；同盘优先用硬链接，不复制 1.4 GB。没有写权限时退回 `%LOCALAPPDATA%\Lilith-Ben3Cutout-Bundled\runtime`。
- 端口自动从 `18767–18820` 里挑空闲的，再回退到系统临时端口。
- 模型固定从 DLL 同目录的 `model\ben3_fp32_opt.onnx` 加载。
- CSP 正常退出时直接停掉这个服务进程；插件崩溃或 CSP 被强杀时，Job 对象会一起杀掉子进程，避免孤儿服务。
- 打包版滤镜名是 `BEN3 抠图（打包版）`，模块 ID 和 DLL 名都与外部版不同，可以并存，互不覆盖。
- 编译：`build\compile_bundled.bat`，输出 `dist\Ben3CutoutBundled.dll`。

`dist` 目录只用于打包，体积大，不进 Git。

## 用法

1. 选中要做抠图的**彩色或灰度栅格图层**。
2. 想保留原图就先复制一层，在副本上执行。
3. 执行 `滤镜 → Lilith → BEN3 抠图`。
4. 需要的话调 `边缘羽化`，确定。
5. 执行 `编辑 → 亮度转不透明度`（日文：`輝度を不透明度に変換`）。

结果：主体黑色不透明，背景白色变透明。

## 实现要点

- 插件壳（`DllMain`、`TriglavPluginCall` 分发、模块初始化、日志）仍是自己的实现：外部服务版要读 `Ben3Cutout.json`，日志路径可由配置覆盖，这些还没收进共享层。
- 图层解析（源/目标、尺寸、通道序、灰度判定、选区校验）与分块写回（选区混合、进度、`End` 协议、直写快路径）来自 `shared/host`；黑白图的上采样只由本插件提供 `BlockApply` 回调。
- 初始化顺序按 `PlugIn\PAINT` 里的官方滤镜（反汇编 Dust/GaussBlur 核对）：`hostVersion >= 1` 才继续 → 设置分类/名称 → 预览开关 → 目标图层类型 → 创建属性 → `setPropertyProc` → `setPropertyCallBackProc` → 释放属性。不调用 `setItemStoreValueProc`，也不调用 `setUseBlankImageProc`。
- 原始图层按宿主图块读取并缩小到最长边不超过 1024，再执行一次 BEN3 推理；结果按宿主图块上采样写回。超大图不受固定像素数限制，但推理本身仍是单次 1024 边长输入。
- 插件自带空闲卸载线程，不依赖服务端：默认最后一次推理后 10 分钟 `POST /unload`；每 30 秒检查一次（`idleUnloadMs` 调小时间隔也缩短）；推理与卸载共用一把锁；卸载失败 5 分钟后重试。
- 打包版与外部服务版的差异只在服务生命周期与配置来源：打包版自己拉起并停止服务进程，外部版依赖外部服务。

## 已知限制

- 只支持彩色（RGB）和灰度栅格图层；不支持 CMYK、二值、向量、文字、3D、调整层。
- 不能在插件里新建图层或蒙版；输出是覆盖当前层像素（有撤销）。
- 不能在插件里直接创建选区；有选区时只写选区内。
- 滤镜同步执行，推理期间 CSP 界面会卡住；没有预览。
- 输出是黑白图，不是直接带 alpha；需要你在 CSP 里执行一次 `亮度转不透明度`。
- 强制结束进程或崩溃退出时插件代码没有机会执行，服务进程靠 Job 对象回收。

## 自测

```bat
build\compile_test.bat
build\ben3_selftest.exe 127.0.0.1 18766
```

自己生成一张 1024×1024 测试图，走完整的 HTTP + MessagePack + BMP 流程，并检查中心/角落 alpha。

没有 BEN3 服务时，可以先用 mock 验证编解码：

```bat
python test\mock_server.py 18799
build\ben3_selftest.exe 127.0.0.1 18799
```

打包版另有 `bundled_selftest.exe`（验证打包服务进程的启动、推理与停止），需要先 `build\compile_bundled.bat` 产出 `dist\`：

```bat
build\compile_bundled_test.bat
build\bundled_selftest.exe
```

服务生命周期的手动排障程序（不在常规验证里，需要对应的 mock 端口）：

```bat
build\compile_manual_test.bat
python test\mock_server.py 18767   &  build\unload_selftest.exe
python test\mock_server.py 18768   &  build\idle_test.exe
python test\mock_server.py 18769   &  build\terminate_test.exe
```

分别验证 `POST /unload` 契约、空闲线程到点卸载、退出时卸载。三者把 `plugin\ben3_cutout.cpp` 直接编进测试程序，所以构建脚本里要一起编 `shared\host` 并加 `/D_WINDOWS`（SDK 靠 `_WINDOWS` 选导出宏）。

## 日志

外部服务版：

```text
%LOCALAPPDATA%\Lilith-Ben3Cutout.log
```

打包版（两个 DLL 分开写，避免抢同一个文件）：

```text
%LOCALAPPDATA%\Lilith-Ben3Cutout-Bundled.log
```

失败只写日志并返回 `Failed`，不弹系统窗口——官方 FilterPlugIn SDK 没有提供插件调用宿主对话框的接口。

## 文档索引

本插件没有独立 `docs/`。跨插件的宿主机制见 `../docs/plugin-dev.md`。
