# AGENTS.md：本仓库的工作规则

本仓库由 agent 维护：**改动由 agent 自行提交，不需要等用户催促**。以下规则对每个进入本仓库的 agent 生效。

## 1. 项目边界

- 交付形态是插件 DLL（`build\plugin\LightGrade.dll`），放进 CSP 的 `PlugIn\PAINT` 目录。
- **禁止修改 `D:\Painting\CELSYS` 下任何文件**；DLL 由用户自己放入/删除，agent 不写该目录、不替用户重启 CSP。
- **所有 CSP 内的 UI 操作由用户执行**：不点击、不键入、不模拟输入。
- 一切产出只写在本仓库内，构建产物不进 git。

## 2. 目录职责

| 目录 | 放什么 |
| --- | --- |
| `plugin/` | 交付实现：`grade_core.*`（无 SDK 依赖的调色核心）、`grade_plugin.cpp`（CSP 胶水）、`grade.rc`（字符串/版本） |
| `build/` | 编译脚本（产物被 .gitignore 忽略） |
| `test/` | 离线自测与照片试跑工具 |
| `sdk/` | CELSYS TriglavPlugInSDK 头文件与 NOTICE，只读，不修改 |

## 3. 构建与验证

```bat
build\compile.bat        :: 插件 DLL
build\compile_test.bat   :: 自测 exe
build\grade_selftest.exe :: 恒等/曝光/阴影/高光/饱和/去朦胧/白平衡/曲线单调
build\compile_photo.bat  :: 照片试跑工具
```

- 改 `grade_core.cpp` 后必须跑自测，8 项全绿才算完。
- 改 `grade_plugin.cpp` 后 agent 只能保证编译通过；对话框、预览手感必须由用户装 DLL 实测。
- 实测日志：`%LOCALAPPDATA%\Lilith-LightGrade.log`，每行带版本号、尺寸、耗时和全部参数。

## 4. 已知约束（改之前先读）

- property 对话框完全由 CSP 生成：控件顺序、滑块长度、对话框尺寸都无法由插件控制。
- 预览由 CSP 驱动：宿主返回 `Exit`/`Restart` 时必须直接返回，**绝不能发 `ProcessStateEnd`**，否则 CSP 会把这次预览当成完成，取消预览或改参数会直接关闭对话框。
- 读写图层必须走整幅 bitmap 拷贝（`getBitmapProc`/`setBitmapProc`）。块路径（`getBlockImageProc`）在稀疏图层上会产生海量小块，1.6MP 图层实测能跑出 31 s。
- 输入是 8bit sRGB，没有 RAW 高光余量；高光滑块只是压回，不是恢复削顶细节。
- 直方图不做（用户明确要求）。

## 5. Git 工作流

- 约定式提交，中文正文：`feat(grade): …`、`fix(grade): …`、`docs(docs): …`，scope 用 `grade` / `plugin` / `docs`。
- 标题一句话说清改了什么；正文写**为什么**改、关键取舍；最后一行 `验证：` 写实际跑过的命令与结果。
- 只提交源码、脚本、文档；DLL/obj/exe/测试图不提交。
- 版本号与 `CHANGELOG.md` 同步递增；日志前缀 `vX.Y` 用于确认用户跑的是哪一版。
