# 逆向部分说明

本目录保存可复用的逆向工具、关键探针源码和证据数据。结论本身不在这里，在 `docs/reverse-engineering.md`。

## tools

| 文件 | 用途 |
| --- | --- |
| `cspmem.py` | 核心：Attach 进程、读写内存、RTTI 名 → vtable → 堆实例 |
| `inject.py` | 注入器（`CreateRemoteThread + LoadLibraryW`），已验证 |
| `resolve_vtable.py` | 运行时 vtable 地址反查 MSVC RTTI 名 |
| `snapshot_model_graph.py` | 从颜色模型根做对象图快照，用于改色差分（需要配合当前 PID 重建基线） |
| `scan_generic.py` | 多编码三值搜索（已证无效，保留作反例/工具） |
| `graph_scan.py` | 对象图 BFS + 值搜索 |
| `list_rtti.py` | 列出模块内 RTTI 类名 |
| `dump_version_resource.py` | 解析 PE 的 `VS_VERSIONINFO`：固定信息、所有翻译块、字符串键值（排查插件版本资源差异用） |
| `list_pe_resources.py` | 列出 PE 资源目录（类型/名称/语言/大小），用于对比正版插件与自建 DLL 的资源差异 |

工具默认连当前运行的 `CLIPStudioPaint.exe`。绝对地址只对当时 PID 有效，重启后必须重新定位。

## probes

| 子目录 | 内容 |
| --- | --- |
| `hook/` | 硬件断点/槽 hook 探针：`main_color_setter_probe_v3.cpp`（确认主色 setter 现场）、`main_color_input_capture_probe.cpp`（捕获 type 1 输入）、`main_color_route_capture_probe.cpp`（调用路径）、`clear_hw_breakpoints.cpp`（清理断点） |
| `readwrite/` | 读写往返验证：`main_color_read_probe.cpp`、`main_color_type1_roundtrip_probe.cpp`、`main_color_roundtrip_probe.cpp`（type 4 弯路，作反例） |
| `plugin_folder/` | 目录插件早期实验（v1–v3）：带版本资源和 `TriglavPluginCall` 导出的只读 DLL 及其日志。当时认为必须转发给正版插件；最终结论是导出返回失败即可，实现见 `bridge/plugin/` |

探针源码里的日志路径写的是当时的 `probes\...`，作为实验记录保留，不保证可直接重编译运行。

## data

| 文件 | 内容 |
| --- | --- |
| `live_color_vtables.txt` | `PWColorSelectionModel` / `PWCurrentColorManager` / 控件等 6 个颜色相关 vtable 的反汇编 |
| `main_color_setter_probe_v3.log` | 主色 setter 命中现场（寄存器、调用栈、输入对象字节） |
| `applicationchangemaincolor_analysis.txt` | 命令注册器分析，说明"注册 ≠ 执行入口" |
| `draw_color_main_red_analysis.txt` | 状态键注册分析 |
| `color_samples_index.jsonl` | 旧标注快照的索引（样本本体 500 MB 已移出仓库，属旧 PID，不可复用） |

## 编译探针

探针当年用 `build/compile_*.bat`（已在归档中）。现在只剩源码；若需重编，用同一套 `vcvars64 + cl /utf-8 /LD` 参数，日志路径需按当前项目结构改。
