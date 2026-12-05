# MY Stroke

MY Stroke 是面向 After Effects 2023（23.x）及以上版本的 Windows x64 原生描边效果。它沿输入图层的 Alpha 轮廓向外扩展，并把描边合成在原图下方。可用于文字、形状、透明图片、预合成及带 Alpha 通道的视频。

## 安装与使用

1. 退出 After Effects。
2. 将新版 `MY Stroke.aex` 复制到对应 AE 版本的 `Support Files\Plug-ins` 文件夹。从 1.0 升级时，先移出旧的 `ContourStudio.aex`。
3. 重新打开 After Effects，选中图层，在「效果和预设」搜索 **MY Stroke** 后应用。

在使用简体中文系统代码页的 Windows 上，插件显示简体中文参数。其他代码页使用英文标签。升级保留旧工程使用的效果匹配名 `MY Contour Studio`。

## 极端缩放下保持清晰描边

普通位图先执行效果，再由 AE 缩放。5000% 时，合成里的 100 像素描边在原始图层上只占 2 个像素，内缘、外缘和圆角都会随位图一起被插值。「保持视觉粗细」在变换前补偿宽度。[Adobe 渲染顺序说明](https://helpx.adobe.com/after-effects/desktop/work-with-compositions/precomposing-and-nesting/precomposing-nesting-pre-rendering.html)

在 MY Stroke 效果控件中，点击「缩放后描边」一行的「转换为合成像素」。插件会把素材和变换放进同尺寸预合成，并把描边及参数关键帧移到 100% 缩放的外层。后续在内层调整缩放，外层负责按合成像素绘制描边。转换可以一次撤销。

无蒙版和前置效果的普通纯色图层在预合成内用跟随原图层变换的矢量矩形绘制，以获得锐利的轮廓和圆角。需要改色时编辑生成形状的填充颜色。简单的不透明位图在转换后会启用「锐化源 Alpha 边缘」，缩短源边界的透明过渡。

转换适用于单个独立的普通 2D 素材图层。已有的 MY Stroke 需位于效果列表末尾。带父级、轨道遮罩或启用表达式的复杂图层可以手动预合成并移动描边。也可以从 AE 的「文件 → 脚本 → 运行脚本文件」为选中的图层运行同一项转换。[独立脚本](scripts/MY%20Stroke%20-%20Composition%20Pixels.jsx)

## 参数

| 参数 | 默认值 | 行为 |
| --- | --- | --- |
| 填充模式 | 纯色 | 距离渐变按从内缘到外缘的距离线性混色。梯度渐变使用两端平滑的混色曲线。源颜色扩展沿轮廓采样最近的有效源像素。 |
| 描边粗细 | 5.0 | 控制外扩宽度，范围 0–1024 像素。设为 0 时保留原图。 |
| 描边颜色 | 白色 | 用于纯色模式。 |
| Alpha 阈值 | 128.0 | 控制哪些像素参与确定轮廓，数值范围 0–255，影响所有项目色深。 |
| 描边羽化 | 1.0 | 控制外缘的透明过渡，范围 0–512 像素。需要硬边时设为 0，保留亚像素抗锯齿。 |
| 描边不透明度 | 100% | 调整描边的透明度。设为 0 时保留原图。 |
| 渐变设置 | 白色到黑色 | 用于两种渐变模式，分别设置靠近轮廓的起始颜色和外缘的结束颜色。 |
| 方角 | 关闭 | 开启后使用方形扩展。 |
| 视觉粗细 | 关闭 | 在普通 2D 图层的变换前补偿图层及父级缩放。 |
| 锐化源 Alpha 边缘 | 关闭 | 将源 Alpha 阈值附近的宽过渡缩短到约一个输出像素。适用于被放大的硬边素材，使用柔边或半透明轮廓时可关闭。 |
| 缩放后描边 | 手动转换 | 将当前效果所在的图层转换为按合成像素描边。 |

本插件随效果堆栈渲染，输入轮廓来自当前效果之前的图像。直接补偿以两个图层轴的缩放为依据，缩放低于 5% 时按 5% 计算。文字和形状通常在应用效果前完成变换。3D 图层和开启折叠变换的图层沿 AE 提供的输入像素渲染。

## 从源码构建

需要 Visual Studio C++ x64 工具链、Windows SDK、CMake 和 Adobe After Effects SDK。请单独取得 Adobe SDK，解压到本项目的 `May2023_AfterEffectsSDK`，或用 `-DAE_SDK_ROOT=<SDK 路径>` 指定包含 `Examples` 的 SDK 目录。

在配置好 CMake 的 PowerShell 中运行以下命令。

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

使用 Visual Studio 生成器时，发布产物位于 `build\Release\MY Stroke.aex`。如果只需测试像素渲染，可在配置时添加 `-DCONTOUR_BUILD_PLUGIN=OFF`。
