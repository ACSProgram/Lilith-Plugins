# MixGrade

CSP 滤镜插件，Lightroom Color Mixer 风格：6 个固定色相带（红、黄、绿、青、蓝、品红），每个带可调色相 / 饱和度 / 明度。

当前 v0.1.3 已接通真实像素处理：分块读源图层、按 HSL 色相带调色、写回目标图层，支持预览、选区和灰度图层。点颜色已移除，暂不做。

## 功能

- 一个“颜色”下拉，6 个选项：红、黄、绿、青、蓝、品红。
- 三条滑块（色相 / 饱和度 / 明度，-100～+100）只改当前颜色带。
- 相邻色相带用 cos² 权重平滑过渡，不会出现硬分桶。
- 色相/饱和度在 gamma sRGB 的 HSL 里算；明度在线性光里做等比增益，避免洗淡颜色。
- 低饱和像素有门控，灰色不会被染色。
- 出色彩域时按保色相降饱和压回，输出带 4×4 Bayer 抖动。
- 复位按钮只清零当前颜色这一页的 6 个值（色相/饱和度/明度），其他颜色保持不动，并立即刷新预览。

## 分块路径

- 逐块 `getBlockImageProc` 读源、写目标，每块处理完立刻 `updateDestinationOffscreenRect`，预览按块刷新。
- 无选区、源与目标都是 RGBA 直排时，源块整段拷进目标块就地计算，省掉一次 gather/scatter；选区、灰度、通道重排仍走中间缓冲。
- 色相权重、色相偏移、饱和度/曝光增益按当次参数预计算成 2048 段色相表（线性插值），每像素不再做 cos/sin/pow；参数不变时表在线程内复用。
- 大块按行摊到复用的工作线程池（同 LightGrade 的做法）；面积小于 16384 像素或行数不足 32 时强制单线程。
- 抖动用绝对坐标，分块边界不出现接缝；`test/` 有整体（多线程） vs 64×64 分块（单线程）逐字节一致的自测。

离线实测（4096×4096 RGBA，单遍）：优化前约 1283 ms，优化后约 118 ms；与逐像素精确公式相比最大偏差 1 个码值。

## 目录

```
MixGrade/
├─ plugin/            滤镜实现、核心、资源
├─ build/             构建脚本与产物（产物不入库）
├─ test/              离线自测
├─ docs/              正式文档
├─ sdk/               CELSYS TriglavPlugInSDK
└─ _design_tmp/       设计草案（gitignore，不入库）
```

## 构建

```
build\compile.bat        # 生成 build\plugin\MixGrade.dll
build\compile_test.bat   # 生成 build\mixgrade_selftest.exe
```

Visual Studio 路径沿用 LightGrade 的 `vcvars64.bat`。构建产物已被 `.gitignore` 覆盖。

## 安装

由用户自行把 `build\plugin\MixGrade.dll` 放进 CSP 的 `PlugIn\PAINT`，重启 CSP。agent 不写 `D:\Painting\CELSYS`。

日志：`%LOCALAPPDATA%\Lilith-MixGrade.log`。

## 已按文档规避的坑

- 设置了 property 回调，否则宿主刷新属性会空指针。
- 不调用 `setItemStoreValueProc`（5.1.1.0 上会崩属性面板）。
- PushButton 注册时给了 min/max。
- 参数在 `ProcessStateStart` 之后读取，Start 前不读。
- 回调里不读、不写属性值；只置标记并在运行阶段统一处理。
- 同一 pass 内合并滑杆的 Modify；按钮动作强制发 Modify，不被合并吞掉。
- 收到 Exit/Restart 时直接结束本轮，不补发 End；稳定完成才发 End。
- 全部走 `getBlockImageProc` 分块读写，不用整幅 `getBitmapProc`。
- 每块校验 rect / rowBytes / pixelBytes / 通道索引；灰度只写单通道。
- 有选区时只写选区内，按 mask 混合。

## 当前限制

- 点颜色已移除，暂不做。
- 色相满量程固定 ±30°，明度固定 ±1.5 EV，尚未和 LR 校准。
- 6 色比 LR 少橙/紫，红黄之间过渡会比 LR 粗。
- 未做 8bit 输入的色域外软裁剪以外的特殊色域处理。

## 文档

- 正式文档：`docs/`
- 设计草案：`_design_tmp/framework-design.md`（未入库）
