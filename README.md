# MY Stroke

MY Stroke 是面向 After Effects 2023（23.x）及以上版本的 Windows x64 原生描边效果。它沿输入图层的 Alpha 轮廓向外扩展，默认把描边合成在原图下方，也可以单独输出透明背景上的描边。可用于文字、形状、透明图片、预合成及带 Alpha 通道的视频。

[![Release](https://img.shields.io/github/v/release/MYdesignTool/MY-Stroke?label=Release)](https://github.com/MYdesignTool/MY-Stroke/releases)
[![Platform](https://img.shields.io/badge/Windows-x64-0078D4)](#安装与使用)
[![After Effects](https://img.shields.io/badge/After%20Effects-2023%2B-9999FF)](#安装与使用)
[![License](https://img.shields.io/badge/License-GPL--3.0-blue)](LICENSE)

**[下载插件](https://github.com/MYdesignTool/MY-Stroke/releases)** · [安装与使用](#安装与使用) · [参数说明](#参数) · [反馈问题](https://github.com/MYdesignTool/MY-Stroke/issues)

## 安装与使用

1. 在 [GitHub Releases](https://github.com/MYdesignTool/MY-Stroke/releases) 下载英文版（`en`）或简体中文版（`zh-CN`）。
2. 退出 After Effects，解压后将 `MY Stroke.aex` 复制到对应 AE 版本的 `Support Files\Plug-ins` 文件夹。两版使用同一效果标识，安装时只保留一个版本。
3. 重新打开 After Effects，选中图层，在「效果和预设」搜索 **MY Stroke** 后应用。在效果标题的 **Reset** 旁点击 **Options…** 可查看版本。

英文版固定使用英文。简体中文版在 Windows 系统代码页为简体中文（936）或 UTF-8 时显示简体中文参数，其他代码页上的原生参数标签回退为英文。Reset 和 Options 的文字由 AE 的界面语言决定。

## GPU 和多帧渲染

在「文件 → 项目设置 → 视频渲染和效果」中选择 Mercury GPU 加速（CUDA）。插件通过 AE 的 32 位浮点 GPU 渲染接口在 Windows 的 NVIDIA 显卡上绘制并合成描边，支持「圆角程度」和「凹角圆滑度」的全部取值。选择软件渲染或 AE 提供其他 GPU 后端时使用 CPU。安装已编译的插件时使用现有 NVIDIA 驱动即可。[Adobe GPU 设置说明](https://helpx.adobe.com/in/after-effects/desktop/get-started/technical-requirements/basics-gpu-after-effects.html)

五种填充和十种纹理拼贴都支持 CUDA。插件对确认完全不透明的矩形直接计算描边。未选纹理的图层填充、两端都完全透明的渐变，以及粗细或不透明度为零的描边均可跳过 GPU 距离场计算。

其他图形在「圆角程度」低于 100% 或「凹角圆滑度」高于 0% 时，由 CPU 追踪轮廓并计算转角位置，CUDA 负责绘制。对于只有全透明和全不透明像素、且每行最多有两段不透明区域的蒙版，GPU 可只传回每行的区间信息。带抗锯齿边缘或更复杂的轮廓则传回有效范围内的 Alpha 数据。密集轮廓、大面积羽化和高分辨率仍会增加渲染时间。

在「编辑 → 首选项 → 内存与性能」中启用多帧渲染，可让 AE 同时处理不同帧。每帧使用独立工作区。CUDA 距离场分块计算，每帧临时距离场缓冲最多 32 MiB。需要追踪轮廓时另用 Alpha 平面和接合数据的临时缓冲。对带透明边距的输入，GPU 可先确定有效范围，减少传回 CPU 的 Alpha 数据量。[Adobe 多帧渲染说明](https://helpx.adobe.com/mena_en/after-effects/desktop/render-and-export/multi-frame-rendering/multi-frame-rendering.html)

## 极端缩放下保持清晰描边

普通位图先执行效果，再由 AE 缩放。5000% 时，合成里的 100 像素描边在原始图层上只占 2 个像素，内缘、外缘和圆角都会随位图一起被插值。「保持视觉粗细」在变换前补偿宽度。[Adobe 渲染顺序说明](https://helpx.adobe.com/after-effects/desktop/work-with-compositions/precomposing-and-nesting/precomposing-nesting-pre-rendering.html)

在 MY Stroke 效果控件中，点击「缩放后描边」一行的「转换为合成」（英文为 **Convert to Comp**）。插件会把素材和变换放进同尺寸预合成，并把描边及参数关键帧移到 100% 缩放的外层。后续在内层调整缩放，外层负责按合成像素绘制描边。转换可以一次撤销。

无蒙版和前置效果的普通纯色图层在预合成内用跟随原图层变换的矢量矩形绘制，以获得锐利的轮廓和圆角。需要改色时编辑生成形状的填充颜色。简单的不透明位图在转换后会启用「锐化源 Alpha 边缘」，缩短源边界的透明过渡。

转换适用于单个独立的普通 2D 素材图层。已有的 MY Stroke 需位于效果列表末尾。带父级、轨道遮罩或启用表达式的复杂图层可以手动预合成并移动描边。也可以从 AE 的「文件 → 脚本 → 运行脚本文件」为选中的图层运行同一项转换。[独立脚本](scripts/MY%20Stroke%20-%20Composition%20Pixels.jsx)

## 参数

| 参数 | 默认值 | 行为 |
| --- | --- | --- |
| 渲染模式 | 最终视图 | 「最终视图」显示原图和描边。「仅描边」隐藏原图，保留可见的描边，半透明边缘仍按原图的 Alpha 遮挡描边。 |
| 填充模式 | 纯色 | 距离渐变从描边内缘向外缘混色。梯度渐变沿开始点到结束点的方向混色。源颜色扩展沿轮廓采样最近的有效源像素。图层模式用所选纹理图层的颜色和 Alpha 填充描边。 |
| 描边粗细 | 5.0 | 控制外扩宽度，范围 0–1024 像素。设为 0 时不绘制描边。 |
| 描边不透明度 | 100% | 调整描边的透明度。设为 0 时「最终视图」只显示原图，「仅描边」输出全透明画面。 |
| 描边羽化 | 1.0 | 控制外缘的透明过渡，范围 0–512 像素。设为 0 时仍使用源 Alpha 的亚像素边缘信息计算抗锯齿。 |
| 描边颜色 | 白色 | 在纯色模式下显示。 |
| 渐变设置 | 白色到黑色，两端不透明度 100% | 两种渐变都可调整开始和结束的颜色及不透明度。距离渐变从内缘向外缘插值，梯度渐变另外显示开始点、结束点。端点不透明度与整体的「描边不透明度」相乘。 |
| 图层属性 | 重复拼贴 | 图层模式下显示纹理图层、偏移、旋转、缩放和拼贴模式。 |
| 圆角程度 | 100% | 0% 沿相邻轮廓边的外侧平行线延伸至交点，矩形上呈方角。100% 为圆角。极锐角达到延伸上限时会截平，描边两侧保持与轮廓边平行。中间值逐渐收短并圆化尖端。 |
| 凹角圆滑度 | 0% | 独立调整孔洞和开放凹槽内的描边转角，范围 0–100%，可设置关键帧。0% 保留原效果，100% 的目标圆弧半径等于描边粗细。空间不足时自动缩小半径，避免相邻圆弧交叉。 |
| Alpha 阈值 | 128.0 | 控制哪些像素参与确定轮廓，数值范围 0–255，影响所有项目色深。 |
| 锐化源 Alpha 边缘 | 关闭 | 将源 Alpha 阈值附近的宽过渡缩短到约一个输出像素。适用于被放大的硬边素材，使用柔边或半透明轮廓时可关闭。 |
| 视觉粗细 | 关闭 | 在普通 2D 图层的变换前补偿图层及父级缩放。 |
| 缩放后描边 | 手动转换 | 将当前效果所在的图层转换为按合成像素描边。 |

本插件随效果堆栈渲染，输入轮廓来自当前效果之前的图像。直接补偿以两个图层轴的缩放为依据，缩放低于 5% 时按 5% 计算。文字和形状通常在应用效果前完成变换。3D 图层和开启折叠变换的图层沿 AE 提供的输入像素渲染。

打开使用旧「方角」开关的工程时，效果保留旧开关及其关键帧的渲染结果。首次调整「圆角程度」后使用滑块设置。

例如，给带矩形孔的图层添加 80 像素描边，将「凹角圆滑度」设为 100%，孔内描边会在四角形成目标半径为 80 像素的圆弧。原图与描边相接的边界仍保持直角，外轮廓继续由「圆角程度」控制。

### 设置渐变方向

将填充模式设为「梯度渐变」，在「渐变设置」中用开始点和结束点的取点按钮在画面中划定方向。沿该方向线性插值，两个端点外各使用最近一端的颜色和不透明度。端点的不透明度还会乘以整体的「描边不透明度」。普通素材图层的两个默认端点在图层水平中心线上，分别位于宽度的 10% 和 90% 处。

渐变填充会随图层位移、旋转和缩放。形状、文字、折叠变换图层及仅有一个可见主体的预合成，会在首次选择梯度渐变或编辑端点时保存参考姿态。AE 原生取点手柄显示参考合成坐标，之后在画面上重新取点时，插件会把当前点换算回该坐标。

已有的梯度渐变还没有保存参考姿态时，可以在希望保留颜色分布的画面上重新设置一个端点。播放动画时，未绑定的渐变使用图层入点作为参考。若入点缩放为零，则使用图层可见区间的中点。

将已有的梯度渐变转换为合成像素时，固定的等比例图层变换会用于换算端点和端点关键帧，以保留转换前的颜色分布。

### 使用图层纹理

将填充模式设为「图层」，展开「图层属性」，选择同一合成中的「纹理图层」。纹理源图层可以关闭可见性。纹理以描边所在图层的本地原点为基准平铺，随该图层一同移动、旋转和缩放。应用在 3D 图层上时，纹理和描边一起随活动摄像机产生透视变化。

「纹理偏移」以目标图层像素为单位，决定旋转和缩放的基点。「纹理旋转」的正值为顺时针方向，「纹理缩放」默认为 100%。「拼贴模式」控制相邻图块的翻转或旋转。交错 45° 翻转、交错 90° 旋转、玫瑰花形和随机模式取纹理左上角的最大正方形作为图块。随机模式按图块坐标确定方向，静止纹理在不同帧保持同一排列。纹理源自身的变换可烘入纹理预合成。

## 从源码构建

需要 Visual Studio C++ x64 工具链、Windows SDK、CMake 和 Adobe After Effects SDK。请单独取得 Adobe SDK，解压到本项目的 `May2023_AfterEffectsSDK`，或用 `-DAE_SDK_ROOT=<SDK 路径>` 指定包含 `Examples` 的 SDK 目录。

在配置好 CMake 的 PowerShell 中运行以下命令。

```powershell
cmake -S . -B build/en -A x64 -DMY_STROKE_UI_LANGUAGE=en
cmake --build build/en --config Release
ctest --test-dir build/en -C Release --output-on-failure

cmake -S . -B build/zh-CN -A x64 -DMY_STROKE_UI_LANGUAGE=zh-CN
cmake --build build/zh-CN --config Release
```

使用 Visual Studio 生成器时，每个构建目录下的 `Release` 文件夹都包含 `MY Stroke.aex`。如果只需测试像素渲染，可在配置时添加 `-DCONTOUR_BUILD_PLUGIN=OFF`。

要嵌入 CUDA 内核，使用 NVIDIA NVRTC 11.8 或兼容版本重新配置。编译结果会嵌入插件，NVRTC 仅在构建时使用。

```powershell
cmake -S . -B build/en -A x64 -DMY_STROKE_UI_LANGUAGE=en -DMY_STROKE_ENABLE_CUDA=ON "-DMY_STROKE_NVRTC_ROOT=C:/Program Files/NVIDIA GPU Computing Toolkit/CUDA/v11.8"
cmake --build build/en --config Release
```

`MY_STROKE_NVRTC_ROOT` 也可指定包含 `bin` 的 NVIDIA NVRTC 解压目录。使用已停止支持 `compute_52` 的编译器时，可以设置 `-DMY_STROKE_CUDA_ARCHITECTURE=75`，构建面向 Turing 及更新架构的版本。[NVIDIA NVRTC 文档](https://docs.nvidia.com/cuda/archive/11.8.0/nvrtc/index.html)

## 开源许可

MY Stroke 的项目原创代码采用 **GNU General Public License v3.0（GPL-3.0-only）**，完整条款见 [LICENSE](LICENSE)。Adobe After Effects SDK、NVIDIA CUDA/NVRTC 等外部依赖不由本项目重新授权，适用其各自的许可条款。

© MYdesignTool
