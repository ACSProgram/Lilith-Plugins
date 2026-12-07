# LutGrade — CSP 滤镜：把 `.cube` LUT 应用到当前图层

选一个 `.cube` LUT 文件，应用到当前栅格图层。菜单入口：`滤镜 → Lilith → LUT 调色`（无快捷键）。

## 当前状态

**0.1.7**，可用。分块处理大图，不设像素数上限；按钮选文件 + 强度滑杆，预览正常。

## 功能 / 参数

| 参数 | 说明 |
| --- | --- |
| `选择 LUT 文件…` | 按钮，点击弹 Windows 文件对话框，只筛 `.cube`。 |
| `强度` | 0–100%，默认 100%。LUT 结果与原图按比例混合。 |

LUT 路径记在 `%LOCALAPPDATA%\Lilith-LutGrade.lastpath`（UTF-8 纯文本，一行），下次打开面板直接确定即可复用上次的 LUT。

## 构建

```bat
build\compile.bat
```

产物 `build\plugin\LutGrade.dll`。`cl` 命令行在 `..\tools\build_plugin.bat`，VS 路径由 `..\tools\vcenv.bat` 自动探测，换机器一般不用改。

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
3. 调 `强度`，确定。

`test/` 下有两个 17³ 测试 LUT，用来先确认链路正常：

- `identity_17.cube`：恒等，应用后画面应完全不变；
- `invert_17.cube`：RGB 反相，效果很直观。

## 实现要点

- 插件壳（`DllMain`、`TriglavPluginCall` 分发、模块状态、日志、属性面板构建与回调门控）来自 `shared/io` / `shared/entry` / `shared/props`；本节只写这个插件独有的部分。
- 解析 `.cube` 的 `LUT_1D_SIZE` / `LUT_3D_SIZE`、`DOMAIN_MIN` / `DOMAIN_MAX`、`LUT_3D_INPUT_RANGE`，忽略 `TITLE` 与注释。
- 3D LUT 用四面体插值；载入时预生成 256³ 查找表（约 50 MB），之后逐像素只做查表和混合。强度混合表在强度改变时重建，否则跨图块复用。
- 建表失败时自动退回逐像素插值，结果一致但慢一些。
- 源图层和目标图层按 CSP 返回的图块对应读取、转换、写回，临时像素缓冲仅覆盖当前图块，并按图块上报处理进度。
- 灰度层按 RGB 三通道同样值过 LUT，再取亮度（0.2126 / 0.7152 / 0.0722）写回单通道。
- 有选区时只写选区内，边缘按选区灰度混合；alpha 不动。
- LUT 按「路径 + 修改时间 + 文件大小」缓存，拖滑杆不重复解析；失败结果也缓存，避免预览反复解析坏文件。
- 没选 LUT 或 LUT 无效时走「软失败」：记日志、返回成功、不写像素，让面板保持打开（返回 `Failed` 会让 CSP 直接关窗）。

## 已知限制

- 只支持 RGB / 灰度栅格层；CMYK、二值、矢量、文字、调整层不支持。
- LUT 直接作用在 CSP 的 8-bit sRGB 像素值上，不做色彩空间转换。为 log 素材做的 LUT 直接用会偏；需要先转码的素材请在 CSP 里先处理。
- 插件不能新建图层/蒙版，结果是覆盖当前层（可撤销）。
- 没有 LUT 预设列表，只能选文件。
- 文件对话框由 CSP 滤镜面板中的已验证按钮触发。错误信息写入日志，不弹模态提示框。
- 如果面板按钮不可用，可以把 LUT 绝对路径写进 `%LOCALAPPDATA%\Lilith-LutGrade.lastpath`（UTF-8 纯文本，一行），滤镜会直接用它。
- 没有直写快路径：即使无选区、RGBA 直排也走「读源块 → 中间缓冲 → 写目标块」，比 LightGrade / MixGrade 多一次拷贝（待统一）。

## 自测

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

记录初始化、LUT 载入、失败原因和处理完成状态；每行带本地日期与毫秒，单文件超过 8 MB 时滚到 `Lilith-LutGrade.log.1`。CSP 里出错时先看这个。

## 文档索引

本插件没有独立 `docs/`。跨插件的宿主机制见 `../docs/plugin-dev.md`。
