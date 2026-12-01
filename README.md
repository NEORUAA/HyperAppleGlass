# Hyper Apple Glass

HyperOS 原生 MiGlass 液态玻璃材质模块（Zygisk / Zygisk Next）。

本模块将 [Glasmio](https://github.com/NEORUAA/Glasmio) Demo Materials 页的玻璃材质移植到 HyperOS，覆盖 HWUI 和受支持的 HyOS 原生应用。可独立使用，也可与 [Hyper Round Corners](https://github.com/NEORUAA/HyperRoundCorners) 同时启用。Hyper Apple Glass 提供玻璃底材。在 HWUI 界面中，Hyper Round Corners 可同时接管轮廓、裁剪和独立 Bloom。HyOS 的 Impeller 界面保留宿主轮廓。

## 核心作用

- **普通与自定义 MiGlass**使用 Materials 页的 Glass 按钮配方，保留系统配置的透明度、染色、饱和度与亮度曲线，以及按压和缩放时的材质响应。
- **系统面板玻璃**统一使用 Regular Medium，覆盖通知中心、控制中心及从同类背景容器取样的光学玻璃，包括二级面板与过渡动画。保留宿主状态染色，整页背景模糊半径保持系统值的 45%。
- **HyOS 桌面与原生应用**使用替换后的 Impeller/Vulkan 玻璃，可覆盖进程使用的系统或随包渲染引擎。桌面文件夹和组件使用抗锯齿轮廓。
- **液态玻璃通透度**支持在 WebUI 中实时预览。默认 50% 保留原配方，向左更通透，向右增强雾面填充与面层着色。

## 实现与性能优化

- **进程内替换**使用 Zygisk API v4 与 Zygisk Next HyOS Runtime API。`skip_mount` 让系统分区保持原状。模块按指令结构、调用关系和数据布局校验渲染引擎 ABI，校验失败的路径自动回退系统绘制。
- **GPU 背景复用**利用 HWUI 的原生背景快照和 GPU 上下文，按背景与裁剪几何缓存 mipmap 图集与取样器，并限制缓存项数和像素总量。绘制时继续读取当前控件的染色、透明度和形状。
- **HyOS 纹理复用**利用原生背景采集和纹理池。图集丢失后重新采样。作用域在孵化进程读取一次，命中的子进程以短消息刷新通透度。

## 适用环境及系统要求

- **设备架构**为 `arm64-v8a`（64 位 ARM）。
- **系统版本**为小米 HyperOS 4。HWUI 已在 bixi、pandora、K90 和另一份 ARM64 固件样本上验证。HyOS 支持已验证的两种背景采集 ABI，按渲染结构自动匹配。
- **Root 与注入框架**需要 KernelSU 或 Magisk，以及提供 HyOS Runtime API 的 Zygisk Next 1.5.3 或以上版本。

## 安装与在线更新

1. 前往 [Releases](https://github.com/NEORUAA/HyperAppleGlass/releases) 下载 `HyperAppleGlass-v*.zip`。
2. 在 KernelSU 或 Magisk 管理器中安装 ZIP，重启设备以应用模块。
3. **检查更新**可在模块管理器中进行，模块通过 [`update.json`](update.json) 获取版本与下载地址。
4. **恢复原生材质**时，在管理器中禁用或卸载模块，再重启设备。

### 应用范围

在 KernelSU 中打开 **Hyper Apple Glass → WebUI**。可通过应用名称、包名搜索并选择应用，也可手动填写包名。两份名单分别保存。

- **白名单**是默认模式，预选系统应用、`com.xiaomi.*` 和 `com.miui.*`。三条规则可以独立关闭。
- **黑名单**中的应用沿用系统材质，其余符合注入条件的应用启用模块。

配置备份包含应用范围和通透度。导入后在设置首页保存，导入旧版应用范围备份时会保留当前通透度。模块更新时会保留配置。

### 液态玻璃通透度

在 WebUI 中打开「液态玻璃通透度」，拖动滑杆预览。保存后重启使用玻璃的应用即可读取新档位。修改 HyOS 应用的作用域后需要重启设备。

## 从源码构建

需要 Android NDK（推荐 `28.2.13676358`）、CMake（`>= 3.22`）、Ninja、Python 3 和 `zip`。

```sh
./build.sh
```

模块输出至 `build/HyperAppleGlass-v*.zip`。使用 `python3 tools/extract_glasmio.py /path/to/Glasmio src/glasmio_kernels.h` 从工具固定的 Glasmio 提交重新生成内置着色器。

## 开源致谢

- [**Glasmio**](https://github.com/NEORUAA/Glasmio)（Apache-2.0）提供玻璃材质实现。
- [**Hyper Round Corners**](https://github.com/NEORUAA/HyperRoundCorners)（Apache-2.0）提供模块架构、应用范围和 WebUI 的基础实现。
- [**Zygisk Next**](https://github.com/Dr-TSNG/ZygiskNext) 提供 HyOS Runtime API。
- [**Magisk / Zygisk API v4**](https://github.com/topjohnwu/zygisk-module-sample) 提供公共接口定义。
- [**Dobby**](https://github.com/JingMatrix/Dobby)（Apache-2.0）提供 ARM64 inline hook。

完整第三方声明见 [`licenses/`](licenses/)，并随安装包分发。

## 许可证

本项目基于 [Apache License 2.0](LICENSE) 开源。
