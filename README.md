# ClipStudioPaint 主色外部读写桥

给 CLIP STUDIO PAINT EX 5.1.1.0 x64 提供"外部进程读写主色"的能力：注入 DLL + 本机命名管道（JSON Lines）。不修改 CSP 安装目录，不依赖官方 SDK（官方 SDK 没有颜色接口）。

当前状态：**读写已双向验证**，CSP 侧由自身提交并通知界面。延迟约 30 µs（持久连接）/ 0.1 ms（每次新建连接）。

## 目录

```
bridge/                交付实现
  src/                 DLL 源码
  build/               编译脚本（产物 *.dll / *.log 不入库）
  client/              Python 客户端
  bench/               延迟基准
research/              逆向部分
  tools/               cspmem / inject / resolve_vtable / snapshot_model_graph 等
  probes/              关键探针源码（setter 捕获、读写往返、目录插件实验）
  data/                vtable 反汇编、setter 捕获日志、样本索引
docs/
  reverse-engineering.md   逆向结论（含完整排除清单、RVA 表）
  bridge.md                桥接架构、协议、实测数据、能力边界
  archive/                 2026-12-04/05 的原始过程记录
```

## 快速开始

```bat
bridge\build\compile_bridge.bat
python research\tools\inject.py bridge\build\csp_main_color_bridge.dll
python bridge\client\csp_main_color_client.py get
python bridge\client\csp_main_color_client.py set 120 80 200
python bridge\bench\bench_client.py
```

注入需要与 CSP 相同的权限级别；CSP 重启后需要重新注入。

## 重要结论

- 主色不是可读写的数值字段，必须走 CSP 内部的 saver 读取函数（RVA `0x1BFE280`）和 type 1 提交函数（RVA `0x1C00B40`）。
- 全内存 RGB/Lab/XYZ 搜索、ICC PCS 缓存、已列出的 vtable 槽 hook 均已排除，不要重复。详见 `docs/reverse-engineering.md` 第 5、6 节。
- 版本锁定 5.1.1.0：升级后桥接会校验失败并拒绝调用，不会乱写。

## 已知残留

根目录 `probes/` 是旧注入探针仍在 CSP 进程内占用的日志文件（Windows 不允许移动已打开文件）。CSP 重启后可直接删除该目录；已在 `.gitignore` 中排除。

## 维护

仓库由 agent 维护，规则见 `AGENTS.md`。
