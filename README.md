# Hyper Apple Glass

将 Glasmio Demo Materials 页的玻璃材质移植到 HyperOS MiGlass。Hyper Apple Glass 负责玻璃底材，Hyper Round Corners 负责系统圆角、裁剪与独立 Bloom。两个模块可以分别启用，也可以同时启用。

## 安装与作用范围

需要 ARM64 HyperOS 和已启用的 Zygisk Next。安装 ZIP 后重启。HyperOS Rust Runtime 应用使用 Zygisk Next HyOS API，修改它们的作用域后需要重启。

WebUI 默认为白名单，覆盖系统应用以及 `com.miui.*`、`com.xiaomi.*` 包。可选择应用、切换为黑名单模式、导入或导出配置。配置保存在 Hyper Apple Glass 的模块目录中。

模块管理器通过 `update.json` 检查新版本，并从 GitHub Releases 下载安装包。

HWUI 的普通 MiGlass 和 Custom MiGlass 默认使用 Glasmio Materials 页 Clear 下方的普通 Glass 按钮配方，并沿用宿主配置的透明度、染色、饱和度和亮度曲线。模块复用 HWUI 的 GPU 上下文和原生背景快照，保留 Compute13Tap 模糊、内外折射、内环、方向高光及按压响应。细描边位于玻璃轮廓内。

从通知栏和控制中心背景容器取样的光学玻璃统一使用 Glasmio Materials 页的 Regular Medium，覆盖主页、二级面板和过渡动画。玻璃共用模糊强度和采样倍率，折射随控件轮廓和尺寸适配，并保留宿主的状态染色。两个页面的整页背景模糊半径缩放为系统值的 45%。

模块在进程初始化时按指令结构、调用关系和数据布局校验渲染引擎 ABI。HyOS 应用加载后，模块优先通过应用的库句柄定位实际使用的引擎，也支持应用随包提供的引擎。准入条件与机型、系统版本和 Build ID 无关。HWUI 已通过 bixi、pandora、K90 及一份来源未确认的 ARM64 样本验证。HyOS Impeller/Vulkan 支持已验证的两种背景采集 ABI。玻璃复用原生背景采集和纹理池。图集丢失后，模块会重新采集背景并恢复玻璃材质。无法校验的引擎继续使用系统材质。纯色、独立模糊和 Self Glass 内容继续使用系统绘制。

HWUI 在渲染线程内按背景快照和裁剪几何复用 mipmap 图集及取样器，缓存容量同时受图集数量与像素总量约束。每次绘制依旧读取当前控件的颜色、透明度和形状。

## 构建

需要 Android NDK、CMake 3.22 或更新版本、Ninja、Python 3 和 `zip`。运行 `./build.sh` 后，安装包生成在 `build/HyperAppleGlass-<version>.zip`。

`python3 tools/extract_glasmio.py /path/to/Glasmio src/glasmio_kernels.h` 从工具固定的 Glasmio 提交重新生成内置着色器。

发版时同步更新 `module/module.prop`、`update.json` 和 `CHANGELOG.md`，再创建与 `version` 一致的 Git tag。GitHub Actions 会校验版本并发布 ZIP。

## 许可

本项目使用 Apache License 2.0。Glasmio 与 HyperRoundCorners 的来源和许可见 [THIRD_PARTY_NOTICES](licenses/THIRD_PARTY_NOTICES)。
