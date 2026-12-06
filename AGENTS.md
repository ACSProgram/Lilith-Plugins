# AGENTS.md：LutGrade 仓库规则

CSP 滤镜插件，加载 `.cube` LUT（3D / 1D）并按强度混合到当前栅格图层。

## 1. 项目边界

- 目标版本：CLIP STUDIO PAINT EX 5.1.1.0 x64（host version 6）。
- 源码与产物只写在 `F:\Programs\ClipStudioPaint\Plugins\LutGrade` 内。
- 部署目录：`D:\Painting\CELSYS\CLIP STUDIO 1.5\CLIP STUDIO PAINT\PlugIn\PAINT`。
  - 部署前先确认 CSP 已退出，否则 DLL 被占用无法覆盖。
  - 不要为了腾出文件锁去结束 CSP 进程；由用户自己关闭。
- UI 操作（打开滤镜面板、选文件、点确定）由用户执行，agent 不去模拟点击。

## 2. 目录职责

| 目录 | 放什么 | 不放什么 |
| --- | --- | --- |
| `plugin/` | 插件源码与资源（`lut_grade.cpp`、`lut_cube.*`、`lut.rc`） | 构建产物、临时分析文件 |
| `sdk/` | 官方 CELSYS FilterPlugIn SDK 头文件（仅编译用，不改） | 第三方库 |
| `test/` | 自测源码与测试 LUT（`identity_17.cube`、`invert_17.cube`） | 真实生产 LUT |
| `build/` | 编译脚本与构建输出 | 手工维护的源码 |

`.gitignore` 已覆盖 obj / dll / lib / exp / map / lastpath / exe / 日志；临时反汇编、转储分析文本不要进仓库。

## 3. 构建与自测

```bat
build\compile.bat        :: 产出 build\plugin\LutGrade.dll + LutGrade.json
build\compile_test.bat   :: 产出 build\test\lut_selftest.exe
```

改完先跑自测；滤镜核心逻辑（`lut_cube`）应保持与宿主无关，能在自测里覆盖。

## 4. 面板与属性

- 面板由 CSP 按 property 自动排版，插件只能控制控件类型、顺序、标题、取值范围。
- 已验证可用的组合：`Decimal + Default`（强度）、`Decimal + PushButton`（按钮，参考官方 Waveform）、`Boolean + Default`（勾选框）。
- 官方滤镜未使用过 `String` 控件；宿主对它的处理未验证，不要轻易加回。
- 属性回调里不要回写属性值，也不要返回 `Modify`；只改插件自己的 state，避免宿主在通知栈里重建控件。

## 5. 提交

- 使用 Conventional Commits：`feat(lut): …`、`fix(lut): …`、`docs(lut): …`、`chore(repo): …`。
- 一次提交只做一件事；构建产物不提交。
- 涉及面板结构、部署路径、宿主兼容性的改动，先在 README / CHANGELOG 记录结论再提交。
