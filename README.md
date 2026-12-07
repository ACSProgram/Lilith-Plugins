# CSP 插件集合

给 CLIP STUDIO PAINT EX 5.1.1.0 x64 用的滤镜/桥接插件集合，一个 git 仓库统一管理。五个插件彼此独立，共用同一套宿主约束、构建环境和文档约定。

## 插件一览

| 目录 | 插件 | 形态 | 当前状态 |
| --- | --- | --- | --- |
| `Ben3Cutout` | BEN3 抠图（ONNX 推理，输出黑白图） | 滤镜 DLL，外部服务版 + 打包版 | 可用；无预览，输出后需在 CSP 里做一次「亮度转不透明度」 |
| `ColorBridge` | 颜色桥：主色/副色读写、颜色历史、热键事件通道 | 进程内插件 + 本机命名管道，另有注入调试形态 | 0.8.0，插件形态已实机验证读写往返、事件通道与稳定性 |
| `LightGrade` | LR 风格调色（曝光/对比/高光阴影/清晰度/去朦胧等） | 滤镜 DLL，带自测与照片试跑工具 | 0.4.2，面板与预览可用 |
| `LutGrade` | `.cube` LUT 调色（3D/1D） | 滤镜 DLL，带自测 | 0.1.6，分块处理大图，按钮选文件 + 强度，预览可用 |
| `MixGrade` | LR 混色器风格（6 固定色相带的色相/饱和度/明度） | 滤镜 DLL，带自测 | 0.1.3，分块处理大图，6 色相带与预览可用；点颜色暂未做 |

## 仓库结构

```text
Plugins/
  AGENTS.md          agent 工作规则（提交、边界、文档约定）
  README.md          本文件：项目概览
  docs/              通用经验：CSP 插件开发、逆向方法
  Ben3Cutout/        抠图滤镜
  ColorBridge/       颜色桥 + 事件通道（另有 docs/ 逆向结论）
  LightGrade/        调色滤镜
  LutGrade/          LUT 调色滤镜
  MixGrade/          混色器滤镜
```

每个插件目录自带 `README.md`（该项目的定位、用法、构建、已知限制）、`CHANGELOG.md`、源码和自测；深层结论放各自的 `docs/`。

## 宿主与通用约定

- 目标宿主锁定 CLIP STUDIO PAINT EX 5.1.1.0 x64（host version 6），其他版本未验证。
- 不修改 CSP 安装目录（`D:\Painting\CELSYS`）下任何文件；DLL 由用户自己放进 `PlugIn\PAINT` 并重启。
- CSP 内的 UI 操作一律由用户执行，agent 不做 UI 测试、不模拟输入。
- 构建产物（DLL / obj / exe / 日志 / 快照 / 模型包）不入库。
- 文档只写当前状态、架构、未完成计划和必要经验，不堆历史流水账；git 与文档规则见 `AGENTS.md`。

## 快速开始

| 插件 | 构建 | 安装后入口 |
| --- | --- | --- |
| Ben3Cutout | `Ben3Cutout\build\compile.bat`（外部服务版）、`build\compile_bundled.bat`（打包版） | 滤镜 → Lilith → BEN3 抠图 |
| ColorBridge | `ColorBridge\bridge\build\compile_plugin.bat` | 无菜单；启动即加载，客户端走本机管道 |
| LightGrade | `LightGrade\build\compile.bat` | 滤镜 → Lilith → 调色（Lightroom 风格） |
| LutGrade | `LutGrade\build\compile.bat` | 滤镜 → Lilith → LUT 调色 |
| MixGrade | `MixGrade\build\compile.bat` | 滤镜 → Lilith → 混色器（LR 风格） |

各插件的安装步骤、参数、自测命令见对应目录的 `README.md`。

## 文档地图

- `docs/plugin-dev.md`：CSP FilterPlugIn 的开发经验——插件加载与 ABI、初始化顺序、属性面板、预览协议、像素读写、失败处理、崩溃坑速查。
- `docs/reverse-engineering.md`：逆向经验——对象定位、动态验证手段、线程与消息编组、已排除方向、稳定性与记录规范。
- `ColorBridge/docs/reverse-engineering.md`：颜色相关的具体 RVA 表与结论（按插件版本维护，升级后先做签名校验）。
- `ColorBridge/docs/bridge.md`：桥接架构、协议、实测数据与事故结论。

## 未完成计划

- 插件级遗留问题见各插件 `README.md` 的「已知限制」，不在这里重复维护。
- 仓库层面暂无跨插件待办；新增插件放在同级目录，并在本文件表格登记。
