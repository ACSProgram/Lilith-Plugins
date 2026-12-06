# Changelog

## 0.1.0

- 新增 `.cube` LUT 滤镜：支持 3D / 1D LUT、`DOMAIN_MIN` / `DOMAIN_MAX`、`LUT_3D_INPUT_RANGE`。
- 3D LUT 四面体插值，载入时预生成 256³ 查找表；失败自动退回逐像素插值。
- 面板：LUT 路径字符串 + `选择文件…` 按钮（Win32 文件对话框）+ 强度滑杆。
- 支持 CSP 预览、选区混合、灰度层；alpha 不变。
- LUT 按路径 + 修改时间 + 大小缓存；失败结果也缓存，避免预览反复解析。
- 独立自测覆盖解析/插值/强度/坏数据，附 17³ 恒等与反相测试 LUT。

## 0.1.1

- 修打开面板即崩溃：去掉未验证的 String 路径控件和 PushButton，默认改为勾选框选文件（`uiMode=checkbox`）；路径始终存 state 与 `LutGrade.lastpath`，面板控件不再参与取值。
- 滤镜名改为 `LUT 调色`，accessKey 传 0，去掉快捷键 G。
- 关掉预览（`setCanPreviewProc(FALSE)`），与 BEN3 一致，排除面板阶段触发预览渲染。
- 新增 `uiMode`（checkbox / full / button / safe）便于继续排查；`showErrorDialog` 默认改为 false（只写日志）。
- 注：属性值类型使用 Boolean(Default) + Decimal，两者在现有滤镜链路已验证范围内。
