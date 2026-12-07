# LightGrade — CSP 调色滤镜（Lightroom 基本面板风格）

Clip Studio Paint 的滤镜插件。面板项对齐 Lightroom Classic 的「基本」面板，输入只要求普通 8bit RGB 图层（不需要 RAW）。直方图按需求不做。

## 当前状态

**0.5.4**，可用。面板与预览正常，14 个滑块 + 复位按钮全部生效；分块处理大图，不设像素数上限。已知问题见「已知限制」。

## 功能 / 参数

| 面板项（从上到下） | 范围 | 实现 |
| --- | --- | --- |
| 亮度 | -100 ~ +100 | log2 亮度域中间调偏移，向阴影与高光两端渐弱 |
| 对比度 | -100 ~ +100 | 中灰为轴、越远越强的 S 曲线 |
| 曝光度 | -5 ~ +5 EV | log2 亮度域整体平移 |
| 高光 / 阴影 | -100 ~ +100 | 基于低频 base 的局部影调，高光从中灰以上起效，阴影在中暗部最强、接近纯黑时收手 |
| 白色色阶 / 黑色色阶 | -100 ~ +100 | 两端软拐点，作用范围比 LR 略窄 |
| 色调 / 色温 | -100 ~ +100 | 线性光下的通道增益，亮度归一 |
| 饱和度 | -100 ~ +100 | 统一色度增益 |
| 鲜艳度 | -100 ~ +100 | 低饱和像素加权，橙色/肤色保护 |
| 纹理 | -100 ~ +100 | 1~2px 尺度的高频增益 |
| 清晰度 | -100 ~ +100 | 5~20px 尺度的局部对比，亮部自动降权抑制光晕 |
| 去朦胧 | -100 ~ +100 | 暗通道估计透射率 + 空气光，负值加雾 |
| 复位 | 按钮 | 将 14 个滑块归零，并立即重算预览 |

所有参数默认 0，此时输出与原图逐字节一致。`预览` 复选框由 CSP 提供。

## 构建

```bat
build\compile.bat
```

产物 `build\plugin\LightGrade.dll`。`cl` 命令行在 `..\tools\build_plugin.bat`，VS 路径由 `..\tools\vcenv.bat` 自动探测（`vswhere` → `VSINSTALLDIR` → 固定路径），换机器一般不用改。

## 安装

1. 退出 CLIP STUDIO PAINT。
2. 把 `build\plugin\LightGrade.dll` 复制到：
   `D:\Painting\CELSYS\CLIP STUDIO 1.5\CLIP STUDIO PAINT\PlugIn\PAINT\`
3. 启动 CSP，菜单「滤镜」→「Lilith」→「调色（LR 风格）」。

## 用法

选中 RGB 或灰度栅格图层 → 打开滤镜 → 拖滑杆看预览 → 确定落图。结果覆盖当前层，可撤销。

## 实现要点

- 插件壳（`DllMain`、`TriglavPluginCall` 分发、模块状态、日志、属性面板构建与回调门控）来自 `shared/io` / `shared/entry` / `shared/props`；分块/整图读写来自 `shared/host`。本节只写这个插件独有的部分。
- 管线：8bit sRGB → 32bit float 线性（256 项 LUT）→ 白平衡通道增益 → `log2(Y/0.18)` 建 1/2、1/4、1/8 金字塔 + box blur 得低频 base → 2048 点色调 LUT（全局作用于每个像素，高光/阴影只作用于 base）→ `ratio = 2^(v'-v)` 回写 RGB 保持色度 → 清晰度/纹理按频率带软压缩 → 去朦胧（1/8 层暗通道 + 3×3 min filter，99.5 分位取空气光）→ 鲜艳度/饱和度 → sRGB 编码 LUT + 4×4 Bayer 抖动。
- **两条处理路径**：不依赖全图统计的参数（亮度、对比度、曝光、白平衡、色阶、色彩）走 `RunBlockPass`，按宿主块直接读、算、写，第一块完成即可刷新预览；纹理、清晰度、高光、阴影、去朦胧非零时走 `RunPreparedPass`（先建低频金字塔/空气光，再分块写回）。
- 两条路径的图层解析、gather/scatter、选区混合、进度与 End 协议都由 `shared/host` 处理；插件只提供调色回调。
- 常见 RGB 四通道无选区图层在目标块内直写；非标准通道、灰度、选区走中间缓冲。
- 核心按行块并行（最多 8 线程），复用工作线程与调色曲线缓存，不每块重建。

## 已知限制

- 输入是已显影的 8bit sRGB，没有 RAW 的高光余量：高光 -100 是把高光压回去，不是把削顶通道救回来。
- 高光/阴影的分离半径固定（短边 2%），大图和小图的手感略有差异。
- 没有直方图、色调曲线、HSL、局部蒙版（按需求省略）。
- 全图路径会分配一整幅 `W*H*4` 的缓冲，超过 1.5 GB 时直接报「图层过大」而不处理。
- 预览每次全量重算，耗时随图像尺寸和局部效果参数变化。

## 自测

```bat
build\compile_test.bat
build\grade_selftest.exe
```

覆盖：默认恒等、曝光 +1EV、亮度 +100 与分块进度、阴影 +100、高光 -100、饱和度 -100、去朦胧、白平衡增益、曲线单调性，并输出 `build\test_before.bmp` / `test_after.bmp`。

想拿真实照片试跑：

```bat
build\compile_photo.bat
build\grade_photo.exe build\photo\src.bmp
```

后 14 个可选参数依次对应面板顺序（亮度/对比度/曝光/高光/阴影/白阶/黑阶/色调/色温/饱和度/鲜艳度/纹理/清晰度/去朦胧），不填就用内置试跑参数。输出 `build\photo_before.bmp` 与 `build\photo_after.bmp`。

## 日志

```text
%LOCALAPPDATA%\Lilith-LightGrade.log
```

以 `v<版本号>` 开头的两行（`stream run` / `full-frame run`）带图层尺寸、分块数、耗时和完整参数；其余行只有时间戳和消息。每行都带本地日期与毫秒；进程启动后首次写日志时若文件已超过 8 MB，会滚到 `Lilith-LightGrade.log.1`。CSP 里出错时先看这个。

## 文档索引

本插件没有独立 `docs/`。跨插件的宿主机制见 `../docs/plugin-dev.md`。
