# BEN3 Cutout

CSP 滤镜插件：把当前栅格图层做 BEN3 抠图，输出**黑白图**——主体黑色、背景白色，alpha 不变。

之后在 CSP 里执行 `亮度转不透明度`（白变透明、黑保留），就得到抠图结果。

---

## 目录

- `plugin/` 外部服务版源码、资源、配置样例
- `bundled/` 打包版源码（自带服务进程管理，无 JSON）
- `sdk/TriglavPlugInSDK/` 官方 CELSYS FilterPlugIn SDK 头文件（仅用于编译）
- `build/compile.bat` 编译外部服务版
- `build/compile_bundled.bat` 编译打包版
- `build/compile_test.bat` 编译独立自测程序
- `test/` 自测程序和本地 mock 服务
- `dist/` 打包版的 DLL、服务、模型（体积大，不进 Git）

## 编译

```bat
build\compile.bat
```

产物：

```text
build\plugin\Ben3Cutout.dll
build\plugin\Ben3Cutout.json
```

## 安装

1. 关闭 CSP。
2. 把 `Ben3Cutout.dll` 和 `Ben3Cutout.json` 一起放进：

   ```text
   D:\Painting\CELSYS\CLIP STUDIO 1.5\CLIP STUDIO PAINT\PlugIn\PAINT\
   ```

3. 启动 CSP，菜单里应出现 `滤镜 → Lilith → BEN3 抠图`。

> 我不直接写 CSP 安装目录，DLL 由你自己放。

## 打包版（自带服务与模型）

除了上面的外部服务版，另有一个独立的打包版，适合把整套东西放进 `PlugIn\PAINT` 随 CSP 一起分发：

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
- 第一次执行滤镜时，DLL 在 `PlugIn\Ben3CutoutRuntime`（PAINT 的同级目录）生成真实 `.dll` 名字的运行时；同盘优先用硬链接，不复制 1.4GB。没有写权限时退回 `%LOCALAPPDATA%\Lilith-Ben3Cutout-Bundled\runtime`。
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
4. 需要的话调 `边缘羽化`（0–100 px），确定。
5. 执行 `编辑 → 亮度转不透明度`（日文：`輝度を不透明度に変換`）。

结果：主体黑色不透明，背景白色变透明。

## 配置

配置文件和 DLL 同目录：`Ben3Cutout.json`。改完重启 CSP 生效。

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
  "maxPixels": 150000000,
  "feather": 0,
  "idleUnloadMs": 600000,
  "logPath": ""
}
```

字段说明：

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
| `maxPixels` | 图层像素数上限，超过直接拒绝，避免爆内存。 |
| `feather` | 默认羽化像素；滤镜面板里还能改。 |
| `idleUnloadMs` | 空闲多久后让服务端 `POST /unload` 释放 BEN3 显存，默认 `600000`（10 分钟）。`0` 关闭；只控制本插件加载的 BEN3。 |
| `logPath` | 为空写 `%LOCALAPPDATA%\Lilith-Ben3Cutout.log`；可写相对 DLL 目录的路径。 |

相对模型路径示例：

```json
"modelPath": "tests/resources/models/BEN3/ben3_fp32_opt.onnx",
"modelPathBase": "server"
```

这只在服务端的工作目录正好是 `F:\Programs\Lilith Server` 时有效。服务端从别处启动时请用绝对路径，否则会报 `Unable to access 'path'`。`modelPathBase: plugin` 可相对 DLL 目录解析，但跨盘时仍建议绝对路径。

## 与官方滤镜的兼容性

初始化顺序按 `PlugIn\PAINT` 里的官方滤镜（反汇编 Dust/GaussBlur 核对）：

1. `hostVersion >= 2` 才继续；
2. 设置分类/名称 → 预览开关 → 目标图层类型；
3. 创建属性 → `setPropertyProc` → **`setPropertyCallBackProc`** → 释放属性；
4. 通过 `PropertyService2::setItemStoreValueProc` 让 CSP 保存参数值。

官方滤镜不调用 `setUseBlankImageProc`，本插件也不调用。属性回调必须存在，否则 CSP 在打开滤镜时可能调用空指针（BEX64 / c0000005）。

## 空闲自动卸载

插件自己带一个后台定时器，不依赖服务端：

- 默认 `idleUnloadMs = 600000`，即最后一次 BEN3 推理后 10 分钟没有再次使用，就 `POST /unload` 让服务端释放 BEN3 显存；
- 每 30 秒检查一次（`idleUnloadMs` 调小时检查间隔也会缩短）；
- 正在推理时不会卸载：定时器和滤镜执行共用一把锁；
- 卸载失败（服务端没开、超时）不会反复刷请求，5 分钟后重试；
- 下次再执行滤镜会自动 `/health` + `/load`，重新加载模型；
- 插件退出时先停掉并 join 这个线程；CSP 正常关闭时还会在 `ModuleTerminate` 里用 2 秒短超时补一次 `POST /unload`，尽量把显存一起释放；
- 强制结束进程、崩溃退出时插件代码没有机会执行，这种场景无法靠插件卸载；
- `idleUnloadMs = 0` 关闭自动卸载；`autoLoad = false` 时也不会自动卸载。

## 异常处理

插件里所有失败都只返回 `Failed`，不会抛到 CSP：

- 端口不通 / 服务没启动：明确提示 host:port，不重试、不卡死。
- `/load` 失败（模型路径不存在、文件损坏、显存不足）：把服务端返回的 message 带出来。
- `/infer` 超时：WinHTTP 超时后退出，返回失败。
- 响应不是合法 MessagePack / 缺 `alpha` / alpha 不是 1024×1024 float：拒绝写入，图层保持不动。
- alpha 里有 NaN/Inf：按 0 处理并记日志。
- 图层过大、通道类型不支持、选中的是图层蒙版、选区读不到：直接放弃，不写像素。
- 所有分块访问都校验 rect / rowBytes / channel index，越界只跳过该分块。
- 入口 `TriglavPluginCall` 外层兜 `try/catch(...)`，异常也只记日志 + 返回失败。

失败时不弹系统窗口，只写日志并返回 `Failed`，由 CSP 自己处理失败。官方 FilterPlugIn SDK 没有提供插件调用宿主对话框的接口。

日志默认：

```text
%LOCALAPPDATA%\Lilith-Ben3Cutout.log
```

## 独立自测（不启动 CSP）

```bat
build\compile_test.bat
build\ben3_selftest.exe 127.0.0.1 18766
```

它自己生成一张 1024×1024 测试图，走完整的 HTTP + MessagePack + BMP 流程，并检查中心/角落 alpha。

没有 BEN3 服务时，可以先用 mock 验证编解码：

```bat
python test\mock_server.py 18799
build\ben3_selftest.exe 127.0.0.1 18799
```

## 已知限制

- 只支持彩色（RGB）和灰度栅格图层；不支持 CMYK、二值、向量、文字、3D、调整层。
- 不能在插件里新建图层或蒙版；输出是覆盖当前层像素（有撤销）。
- 不能在插件里直接创建选区；有选区时只写选区内。
- 滤镜同步执行，推理期间 CSP 界面会卡住；没有预览。
- BEN3 输出固定 1024×1024，大画布上采样后边缘会偏软；需要更锐可以后续做分块推理。
- 目前是黑白图输出，不是直接带 alpha；需要你在 CSP 里执行一次 `亮度转不透明度`。
