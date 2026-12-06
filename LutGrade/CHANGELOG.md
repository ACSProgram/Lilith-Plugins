# Changelog

## 0.1.0

- 新增 `.cube` LUT 滤镜：支持 3D / 1D LUT、`DOMAIN_MIN` / `DOMAIN_MAX`、`LUT_3D_INPUT_RANGE`。
- 3D LUT 四面体插值，载入时预生成 256³ 查找表；失败自动退回逐像素插值。
- 面板：LUT 路径字符串 + `选择文件…` 按钮（Win32 文件对话框）+ 强度滑杆。
- 支持 CSP 预览、选区混合、灰度层；alpha 不变。
- LUT 按路径 + 修改时间 + 大小缓存；失败结果也缓存，避免预览反复解析。
- 独立自测覆盖解析/插值/强度/坏数据，附 17³ 恒等与反相测试 LUT。

## 0.1.1

- 修打开面板即崩溃：面板只用已验证控件——按钮改回真正的 `Decimal + PushButton`（照官方 Waveform 的写法），强度 `Decimal`；不再建 String 路径控件。
- 修“选完文件后崩溃”：属性回调里不再回写属性值、不再返回 `Modify`，只改插件 state，避免宿主在通知栈里重建控件。
- 滤镜名改为 `LUT 调色`，accessKey 传 0，去掉快捷键 G。
- 关掉预览（`setCanPreviewProc(FALSE)`），与 BEN3 一致，排除面板阶段触发预览渲染。
- 新增 `uiMode`（button / checkbox / full / safe）便于继续排查；`showErrorDialog` 默认改为 false（只写日志）。

## 0.1.2

- 修复应用阶段崩溃：`FilterRun` 的宿主服务改为每次从 `server` 取，不再依赖缓存的 state（state 被宿主提前释放时指针会失效）。
- `FilterRun` 补齐步骤日志（进入 / 服务 / 参数 / 加载 LUT / 读块 / 应用 / 写回 / 完成），崩溃能停在具体一步。
- 打开预览：`preview` 配置项，默认 `true`；强度拖动和换 LUT 实时刷新，LUT 仍按路径 + mtime + size 缓存。
- 面板标题去掉 `(S)`、`(B)` 快捷键后缀。
