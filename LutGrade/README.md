# LutGrade

CSP 滤镜插件：选一个 `.cube` LUT 文件，应用到当前栅格图层。

菜单：`滤镜 → Lilith → LUT 调色`（无快捷键）。

## 目录

- `plugin/` 插件源码与资源
- `sdk/TriglavPlugInSDK/` 官方 CELSYS FilterPlugIn SDK 头文件（仅编译用）
- `build/compile.bat` 编译插件
- `build/compile_test.bat` 编译独立自测
- `test/lut_selftest.cpp` 自测源码

## 编译

```bat
build\compile.bat
```

产物：

```text
build\plugin\LutGrade.dll
```

## 安装

1. 关闭 CSP。
2. 把 `LutGrade.dll` 放进：

   ```text
   D:\Painting\CELSYS\CLIP STUDIO 1.5\CLIP STUDIO PAINT\PlugIn\PAINT\
   ```

3. 启动 CSP，`滤镜 → Lilith` 下应出现 `LUT 调色`。

## 用法

1. 选中要调色的 RGB 或灰度栅格图层。
2. 打开滤镜，点 `选择 LUT 文件…`，在弹出的系统文件框里选 `.cube`。
3. 调 `强度`（0–100%，默认 100%），确定。

LUT 路径会记在 `%LOCALAPPDATA%\Lilith-LutGrade.lastpath`，下次打开面板直接确定即可复用上次的 LUT。

### 快速验证

`test/` 下有两个 17³ 测试 LUT：

- `identity_17.cube`：恒等，应用后画面应完全不变；
- `invert_17.cube`：RGB 反相，效果很直观。

先用它们确认面板按钮和读写链路正常，再上正式 LUT。

## 参数

| 参数 | 说明 |
| --- | --- |
| `选择 LUT 文件…` | 按钮，点击弹 Windows 文件对话框，只筛 `.cube`。 |
| `强度` | 0–100%，LUT 结果与原图按比例混合。 |

## 实现说明

- 解析 `.cube` 的 `LUT_1D_SIZE` / `LUT_3D_SIZE`、`DOMAIN_MIN` / `DOMAIN_MAX`、`LUT_3D_INPUT_RANGE`，忽略 `TITLE` 与注释。
- 3D LUT 用四面体插值；载入时预生成 256³ 查找表（约 50MB），之后逐像素只做查表和混合。强度混合表会在强度改变时重建，否则跨图块复用。
- 建表失败时自动退回逐像素插值，结果一致但慢一些。
- 源图层和目标图层按 CSP 返回的图块对应读取、转换、写回，临时像素缓冲仅覆盖当前图块；不设图层像素数上限，并按图块上报处理进度。
- 灰度层按 RGB 三通道同样值过 LUT，再取亮度（0.2126 / 0.7152 / 0.0722）写回单通道。
- 有选区时只写选区内，边缘按选区灰度混合；alpha 不动。
- 支持预览：改强度或换 LUT 会重跑；LUT 按「路径 + 修改时间 + 文件大小」缓存，拖滑杆不重复解析。

## 已知限制

- 只支持 RGB / 灰度栅格层；CMYK、二值、矢量、文字、调整层不支持。
- LUT 直接作用在 CSP 的 8-bit sRGB 像素值上，不做色彩空间转换。为 log 素材做的 LUT 直接用会偏；需要先转码的素材请在 CSP 里先处理。
- 插件不能新建图层/蒙版，结果是覆盖当前层（可撤销）。
- 没有 LUT 预设列表，只能选文件；需要的话后续可以加。
- 文件对话框由 CSP 滤镜面板中的已验证按钮触发。错误信息写入日志，不弹模态提示框。
- 如果面板按钮不可用，可以把 LUT 绝对路径写进 `%LOCALAPPDATA%\Lilith-LutGrade.lastpath`（UTF-8 纯文本，一行），滤镜会直接用它。

## 独立自测（不启动 CSP）

```bat
build\compile_test.bat
build\test\lut_selftest.exe
```

覆盖 1D/3D 解析、恒等、反相、通道交换、DOMAIN 钳制、强度混合、分块一致性、强度缓存更新、灰度、坏数据拒绝和文件读取，最后跑一次 33³ 建表 + 4MP 应用计时。

也可以带一个 `.cube` 路径，直接验证真实文件：

```bat
build\test\lut_selftest.exe test\identity_17.cube
```

## 日志

```text
%LOCALAPPDATA%\Lilith-LutGrade.log
```

记录初始化、LUT 载入、失败原因和处理完成状态。CSP 里出错时先看这个。
