# v0.1.7

- WebUI 新增液态玻璃通透度设置，可实时预览 Glasmio 的混色、阴影与方向高光。
- 通透度统一应用于 HWUI 和受支持的 HyOS 玻璃。
- 配置备份支持通透度，兼容旧版应用范围备份。
- HyOS 子进程通过短消息刷新通透度，省去重复传输应用范围与系统包列表。
- 构建时校验模块原生二进制的 16 KiB ELF 加载段对齐。

# v0.1.6

- 将 Glasmio 玻璃材质应用到 HyperOS HWUI 和受支持的 HyOS Impeller 应用，支持与 HyperRoundCorners 同时使用。
- 修复 HyOS 桌面文件夹与组件的玻璃外缘锯齿。
- 兼容 HyOS 应用内置引擎的另一种 shader 库布局。
- 减少全透明玻璃的绘制准备，以及 HyOS 图集采样中的重复计算。
- 支持白名单、黑名单和作用域配置导入导出。
- 支持模块管理器检查更新。
- 模块管理器与 WebUI 统一显示为 Hyper Apple Glass。
