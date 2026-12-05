# MY Stroke

MY Stroke 是面向 After Effects 2023（23.x）及以上版本的 Windows x64 原生描边效果。它沿输入图层的 Alpha 轮廓向外扩展，并把描边合成在原图下方。可用于文字、形状、透明图片、预合成及带 Alpha 通道的视频。

## 安装与使用

1. 退出 After Effects。
2. 从 1.0 升级时，先移出 `Support Files\Plug-ins` 中旧的 `ContourStudio.aex`。将 `MY Stroke.aex` 复制到对应 AE 版本的这个文件夹。
3. 重新打开 After Effects，选中图层，在「效果和预设」搜索 **MY Stroke** 后应用。

在使用简体中文系统代码页的 Windows 上，插件显示简体中文参数。其他代码页使用英文标签。升级保留旧工程使用的效果匹配名 `MY Contour Studio`。

## 极端缩放下保持清晰描边

普通位图先执行效果，再由 AE 缩放。比如把 JPG 放大到 5702% 时，合成里的 15 像素描边在素材上只约占 0.26 像素。直接使用「保持视觉粗细」时，AE 会放大这个半透明像素，锐度和视觉厚度取决于位图采样。

要在完成缩放后绘制外描边，选中位图图层，在 AE 选择「文件 → 脚本 → 运行脚本文件」，运行 `MY Stroke - Composition Pixels.jsx`。脚本把图层和变换放进与父合成同尺寸的预合成，然后把 MY Stroke 加到外层。调整内层素材的缩放，外层的粗细和羽化继续使用合成像素。脚本产生的修改可一次撤销。

脚本适用于单个独立的普通 2D 素材图层。已有的 MY Stroke 放在效果列表末尾时，脚本会把它的参数和关键帧移到外层。图层使用父级、轨道遮罩或表达式等设置时，脚本会先提示。[合成像素脚本](scripts/MY%20Stroke%20-%20Composition%20Pixels.jsx)

复杂图层也可以手动预合成。在预合成对话框中选择「将所有属性移到新合成」，删除或停用内层原有的 MY Stroke，再把它应用在 100% 缩放的外层预合成上。这个流程在合成分辨率下生成描边，原始位图的细节仍由素材分辨率决定。[Adobe 渲染顺序说明](https://helpx.adobe.com/after-effects/desktop/work-with-compositions/precomposing-and-nesting/precomposing-nesting-pre-rendering.html)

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
| 视觉粗细 | 关闭 | 开启后在普通 2D 图层上补偿图层及父级缩放。极端放大时可用上面的合成像素脚本。 |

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
