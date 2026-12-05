# ClipStudioPaint 主色外部读写桥

给 CLIP STUDIO PAINT EX 5.1.1.0 x64 提供"外部进程读写主色（前景色）"的能力。不依赖官方 SDK（官方 SDK 没有颜色接口），通过进程内 DLL + 本机命名管道（JSON Lines）实现。

当前状态：**插件形态与注入形态都已双向验证**。插件 DLL 放进 `PlugIn\PAINT`，CSP 启动即加载；读取/写入主色、写后读回、界面同步都正常。延迟约 30 µs（持久连接）/ 0.1 ms（每次新建连接）。

## 目录

```
bridge/
  plugin/              插件形态源码 + 版本资源（交付形态）
  src/                 注入形态源码（开发调试）
  build/               编译脚本（产物不入库）
  client/              Python 客户端
  bench/               延迟基准
research/              逆向部分：工具、关键探针源码、证据数据
docs/
  reverse-engineering.md   逆向结论（RVA 表、排除清单、失败经验）
  bridge.md                桥接架构、协议、插件细节、实测数据
  archive/                 原始过程记录
```

## 快速开始（插件形态）

```bat
bridge\build\compile_plugin.bat
:: 把 bridge\build\plugin\CSPColorBridge.dll 复制到
::   D:\Painting\CELSYS\CLIP STUDIO 1.5\CLIP STUDIO PAINT\PlugIn\PAINT\
:: 然后重启 CSP

python bridge\client\csp_main_color_client.py get
python bridge\client\csp_main_color_client.py set 120 80 200
```

启动时会弹一次"只有 PAINT 的最新版才能使用下列文件名的插件"提示，点确定即可，CSP 正常启动、插件正常工作。

开发调试用注入形态，改代码不必重启 CSP：

```bat
bridge\build\compile_bridge.bat
python research\tools\inject.py bridge\build\csp_main_color_bridge.dll
python bridge\bench\bench_client.py
```

## 重要结论

- 主色不是可读写的数值字段，必须走 CSP 内部的 saver 读取函数（RVA `0x1BFE280`）和 type 1 提交函数（RVA `0x1C00B40`）。
- 插件 DLL 想过校验，必须带版本资源（5.1.2.0 / CELSYS）；导出 `TriglavPluginCall` 必须返回失败，CSP 才会跳过滤镜注册而不崩溃。
- 全内存 RGB/Lab/XYZ 搜索、ICC PCS 缓存、已列出的 vtable 槽 hook 均已排除，不要重复。详见 `docs/reverse-engineering.md` 第 5、6 节。
- 版本锁定 5.1.1.0：升级后桥接会校验失败并拒绝调用，不会乱写。

## 维护

仓库由 agent 维护，规则见 `AGENTS.md`。
