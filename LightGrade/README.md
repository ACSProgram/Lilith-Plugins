# LightGrade — CSP 调色滤镜（LR 风格）

Clip Studio Paint 的滤镜插件。面板项对齐 Lightroom Classic 的「基本」面板，输入只要求普通 8bit RGB 图层（不需要 RAW）。直方图按需求不做。

## 功能对照

| 面板项 | 范围 | 实现 |
| --- | --- | --- |
| 配置文件 | 颜色 / 中性 / 人像 / 平坦 | 内置的轻量影调偏移（不是相机 profile LUT） |
| 色温 / 色调 | -100 ~ +100 | 线性光下的通道增益，亮度归一 |
| 曝光度 | -5 ~ +5 EV | log2 亮度域整体平移 |
| 对比度 | -100 ~ +100 | 中灰为轴、越远越强的 S 曲线 |
| 高光 / 阴影 | -100 ~ +100 | 基于低频 base 的局部影调，高光从中灰以上起效，阴影在中暗部最强、接近纯黑时收手 |
| 白色色阶 / 黑色色阶 | -100 ~ +100 | 两端软拐点，作用范围比 LR 略窄 |
| 纹理 | -100 ~ +100 | 1~2px 尺度的高频增益 |
| 清晰度 | -100 ~ +100 | 5~20px 尺度的局部对比，亮部自动降权抑制光晕 |
| 去朦胧 | -100 ~ +100 | 暗通道估计透射率 + 空气光，负值加雾 |
| 鲜艳度 | -100 ~ +100 | 低饱和像素加权，橙色/肤色保护 |
| 饱和度 | -100 ~ +100 | 统一色度增益 |

## 安装

1. 退出 CLIP STUDIO PAINT。
2. 把 `build\plugin\LightGrade.dll` 复制到：
   `D:\Painting\CELSYS\CLIP STUDIO 1.5\CLIP STUDIO PAINT\PlugIn\PAINT\`
3. 启动 CSP，菜单「滤镜」→「Lilith」→「调色（Lightroom 风格）」。

对话框由 CSP 按 property 自动生成，插件不画界面；控件顺序、滑块长度、对话框尺寸都由 CSP 决定，SDK 没有对应接口。`预览` 复选框由 CSP 提供。所有参数默认 0，此时输出与原图逐字节一致。

## 管线

1. 8bit sRGB → 32bit float 线性（256 项 LUT）。
2. 白平衡通道增益。
3. 亮度转 `log2(Y/0.18)`，构建 1/2、1/4、1/8 金字塔 + box blur，得到低频 base。
4. 2048 点色调 LUT：全局（曝光/对比度/白阶/黑阶）作用于每个像素，局部（高光/阴影）只作用于 base。
5. `ratio = 2^(v' - v)` 回写 RGB，保持色度不变。
6. 清晰度 / 纹理按频率带软压缩增益。
7. 去朦胧：1/8 层暗通道 + 3×3 min filter，99.5 分位取空气光。
8. 鲜艳度 / 饱和度。
9. sRGB 编码 LUT + 4×4 Bayer 抖动（抑制 8bit 色带），alpha 不动。

## 与 Lightroom 的差距

- 输入是已显影的 8bit sRGB，没有 RAW 的高光余量：高光 -100 是把高光压回去，不是把削顶通道救回来。
- 配置文件只是近似影调，和 LR 的相机 profile / 创意 profile 不是一回事。
- 高光/阴影的分离半径固定（短边 2%），大图和小图的手感略有差异。
- 没有直方图、色调曲线、HSL、局部蒙版（按本次需求省略）。
- 单次处理仍将整幅图层放入中间缓冲，超过 64MP 会拒绝处理；分块用于宿主像素读写，不代表调色核心已分块。
- 预览每次全量重算，约 15–30 ms/百万像素（8 线程），加上图层分块读写；4K 图约 0.2 s。

## 自测

```bat
build\compile_test.bat
build\grade_selftest.exe
```

覆盖：默认恒等、曝光 +1EV、阴影 +100、高光 -100、饱和度 -100、去朦胧、白平衡增益、曲线单调性，并输出 `build\test_before.png` / `test_after.png`。

想拿真实照片试跑：

```bat
build\compile_photo.bat
build\grade_photo.exe build\photo\src.bmp
```

后 14 个可选参数依次是 profile/temp/tint/曝光/对比度/高光/阴影/白/黑/纹理/清晰度/去朦胧/鲜艳度/饱和度，不填就用截图里那一组。输出 `build\photo_before.bmp` 与 `build\photo_after.bmp`。

## 构建

```bat
build\compile.bat
```

产物 `build\plugin\LightGrade.dll`。脚本里的 `vcvars64.bat` 路径按本机 VS 安装位置写死，换机器需要改。
SDK 来自 `sdk\TriglavPlugInSDK`（CELSYS 官方头文件），架构参考同目录的 `Ben3Cutout`。

