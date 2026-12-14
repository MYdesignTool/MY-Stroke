#include "AEConfig.h"
#include "AE_Effect.h"
#include "AE_EffectCBSuites.h"
#include "AE_EffectSuites.h"
#include "AE_GeneralPlug.h"
#include "AE_Macros.h"
#include "Param_Utils.h"
#include "entry.h"

#include "CompositionPixelsScript.h"
#include "StrokeConfig.h"
#include "StrokeRender.h"
#include "StrokeSuites.h"
#include "StrokeLayerProjection.h"
#if STROKE_CUDA_ENABLED
#include "StrokeCuda.h"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>

#include <Windows.h>

namespace {

using stroke::ScopedSuite;

enum ParamIndex {
    Input,
    OutputMode,
    Mode,
    Width,
    Opacity,
    Feather,
    SolidColor,
    GradientGroup,
    GradientStartPoint,
    GradientStart,
    GradientStartOpacity,
    GradientEndPoint,
    GradientEnd,
    GradientEndOpacity,
    GradientGroupEnd,
    TextureGroup,
    TextureLayer,
    TextureOffset,
    TextureRotation,
    TextureScale,
    TextureTilingMode,
    TextureGroupEnd,
    CornerRoundness,
    ConcaveRoundness,
    AlphaThreshold,
    SharpenAlpha,
    VisualWidth,
    ConvertToCompositionPixels,
    GradientReferenceFirst,
    GradientReferenceLast = GradientReferenceFirst + 8,
    LegacySquareCorners,
    UseLegacyCorners,
    ParamCount,
};

// These IDs are part of the settings saved in After Effects projects.
enum ParamId {
    ModeId = 1,
    WidthId = 2,
    SolidColorId = 3,
    AlphaThresholdId = 4,
    FeatherId = 5,
    OpacityId = 6,
    GradientGroupId = 7,
    GradientStartId = 8,
    GradientEndId = 9,
    GradientGroupEndId = 10,
    LegacySquareCornersId = 11,
    VisualWidthId = 12,
    SharpenAlphaId = 13,
    ConvertToCompositionPixelsId = 14,
    GradientStartPointId = 15,
    GradientStartOpacityId = 16,
    GradientEndPointId = 17,
    GradientEndOpacityId = 18,
    TextureLayerId = 19,
    TextureOffsetId = 20,
    TextureGroupId = 21,
    TextureRotationId = 22,
    TextureScaleId = 23,
    TextureTilingModeId = 24,
    TextureGroupEndId = 25,
    GradientReferenceFirstId = 26,
    CornerRoundnessId = 35,
    UseLegacyCornersId = 36,
    ConcaveRoundnessId = 37,
    OutputModeId = 38,
};

constexpr A_long kInputCheckout = 0;
constexpr A_long kTextureCheckout = 1;
constexpr float kMinVisualScale = 0.05f;
constexpr float kReferenceLimit = 1.0e12f;

// Native effect controls in this SDK take platform-encoded narrow strings.
UINT ChineseControlCodePage()
{
    if constexpr (STROKE_CHINESE_UI) {
        const UINT codePage = GetACP();
        return codePage == 936 || codePage == CP_UTF8 ? codePage : 0;
    } else {
        return 0;
    }
}

struct UiLabel {
    std::array<char, 256> translated{};
    const char* english;

    UiLabel(const char* fallback, const wchar_t* simplified) : english(fallback)
    {
        if (const UINT codePage = ChineseControlCodePage()) {
            if (!WideCharToMultiByte(codePage, 0, simplified, -1, translated.data(),
                                     static_cast<int>(translated.size()), nullptr, nullptr)) {
                translated[0] = '\0';
            }
        }
    }

    const char* Get() const { return translated[0] ? translated.data() : english; }
};

struct UiLabels {
    UiLabel mode{"Fill Mode", L"填充模式"};
    UiLabel modes{"Solid|Distance Gradient|Point Gradient|Source Color Extension|Layer",
                  L"纯色|距离渐变|梯度渐变|源颜色扩展|图层"};
    UiLabel width{"Stroke Width", L"描边粗细"};
    UiLabel solidColor{"Stroke Color", L"描边颜色"};
    UiLabel threshold{"Alpha Threshold", L"Alpha 阈值"};
    UiLabel feather{"Stroke Feather", L"描边羽化"};
    UiLabel opacity{"Stroke Opacity", L"描边不透明度"};
    UiLabel gradient{"Gradient Settings", L"渐变设置"};
    UiLabel startPoint{"Start Point", L"开始点"};
    UiLabel start{"Start Color", L"开始颜色"};
    UiLabel startOpacity{"Start Opacity", L"开始不透明度"};
    UiLabel endPoint{"End Point", L"结束点"};
    UiLabel end{"End Color", L"结束颜色"};
    UiLabel endOpacity{"End Opacity", L"结束不透明度"};
    UiLabel cornerRoundness{"Corner Roundness", L"圆角程度"};
    UiLabel concaveRoundness{"Concave Roundness", L"凹角圆滑度"};
    UiLabel visualWidth{"Visual Width", L"视觉粗细"};
    UiLabel keepVisualWidth{"Keep Visual Width", L"保持视觉粗细"};
    UiLabel renderMode{"Render Mode", L"渲染模式"};
    UiLabel renderModes{"Final View|Stroke Only", L"最终视图|仅描边"};
    UiLabel sharpenAlpha{"Sharpen Source Alpha", L"锐化源 Alpha 边缘"};
    UiLabel compositionPixels{"Stroke After Scaling", L"缩放后描边"};
    UiLabel convert{"Convert to Comp", L"转换为合成"};
    UiLabel textureGroup{"Layer Properties", L"图层属性"};
    UiLabel textureLayer{"Texture Layer", L"纹理图层"};
    UiLabel textureOffset{"Texture Offset", L"纹理偏移"};
    UiLabel textureRotation{"Texture Rotation", L"纹理旋转"};
    UiLabel textureScale{"Texture Scale", L"纹理缩放"};
    UiLabel textureTiling{"Tiling Mode", L"拼贴模式"};
    UiLabel textureTilingModes{
        "Repeat|Checker Flip H|Checker Flip V|Unfold|Checker 180 deg|Checker Flip 45 deg|"
        "Checker 90 deg CCW|Checker 90 deg CW|Rosette|Random",
        L"重复|交错水平翻转|交错垂直翻转|镜像展开|交错旋转 180°|交错 45° 翻转|"
        L"交错逆时针 90°|交错顺时针 90°|玫瑰花形|随机"};
    UiLabel scriptingUnavailable{"Composition pixel conversion needs After Effects scripting.",
                                 L"合成像素转换需要 After Effects 的脚本功能。"};
    UiLabel layerUnavailable{"Could not identify the layer containing this effect.",
                             L"无法定位当前效果所在的图层。"};
    UiLabel schedulingFailed{"After Effects could not start composition pixel conversion.",
                             L"After Effects 无法启动合成像素转换。"};
};

const UiLabels& Labels()
{
    static const UiLabels labels;
    return labels;
}

static_assert(STROKE_VERSION == PF_VERSION(1, 9, 0, PF_Stage_RELEASE, 1));
static_assert(STROKE_OUT_FLAGS == (PF_OutFlag_DEEP_COLOR_AWARE | PF_OutFlag_I_EXPAND_BUFFER |
                                   PF_OutFlag_SEND_UPDATE_PARAMS_UI | PF_OutFlag_I_DO_DIALOG));
static_assert(STROKE_OUT_FLAGS2 ==
              (PF_OutFlag2_SUPPORTS_SMART_RENDER | PF_OutFlag2_FLOAT_COLOR_AWARE |
               PF_OutFlag2_SUPPORTS_THREADED_RENDERING | PF_OutFlag2_I_MIX_GUID_DEPENDENCIES |
               PF_OutFlag2_PARAM_GROUP_START_COLLAPSED_FLAG
#if STROKE_CUDA_ENABLED
               | PF_OutFlag2_SUPPORTS_GPU_RENDER_F32
#endif
              ));

// Only global setup and main-thread UI callbacks use this ID.
std::optional<AEGP_PluginID> registeredPluginId;

PF_Err GlobalSetup(PF_InData* in_data, PF_OutData* out_data)
{
    out_data->my_version = STROKE_VERSION;
    out_data->out_flags = STROKE_OUT_FLAGS;
    out_data->out_flags2 = STROKE_OUT_FLAGS2;
    if (!registeredPluginId) {
        ScopedSuite<AEGP_UtilitySuite6> utility(in_data->pica_basicP, kAEGPUtilitySuite,
                                                kAEGPUtilitySuiteVersion6);
        AEGP_PluginID id{};
        if (utility && !utility->AEGP_RegisterWithAEGP(nullptr, STROKE_MATCH_NAME, &id)) {
            registeredPluginId = id;
        }
    }
    return PF_Err_NONE;
}

PF_Err ShowVersion(PF_InData* in_data)
{
    ScopedSuite<AEGP_UtilitySuite6> utility(in_data->pica_basicP, kAEGPUtilitySuite,
                                            kAEGPUtilitySuiteVersion6);
    HWND owner = nullptr;
    if (utility) {
        utility->AEGP_GetMainHWND(&owner);
    }
    MessageBoxA(owner, STROKE_DISPLAY_NAME " v" STROKE_VERSION_TEXT, STROKE_DISPLAY_NAME,
                MB_OK | MB_ICONINFORMATION);
    return PF_Err_NONE;
}

PF_Err ParamsSetup(PF_InData* in_data, PF_OutData* out_data)
{
    PF_ParamDef def{};
    const auto& text = Labels();
    PF_ADD_POPUPX(text.renderMode.Get(), 2, 1, text.renderModes.Get(), 0, OutputModeId);
    PF_ADD_POPUPX(text.mode.Get(), 5, 1, text.modes.Get(), PF_ParamFlag_SUPERVISE, ModeId);
    PF_ADD_FLOAT_SLIDERX(text.width.Get(), 0, 1024, 0, 100, 5,
                         PF_Precision_TENTHS, 0, 0, WidthId);
    PF_ADD_FLOAT_SLIDERX(text.opacity.Get(), 0, 100, 0, 100, 100,
                         PF_Precision_TENTHS, PF_ValueDisplayFlag_PERCENT, 0, OpacityId);
    PF_ADD_FLOAT_SLIDERX(text.feather.Get(), 0, 512, 0, 50, 1,
                         PF_Precision_TENTHS, 0, 0, FeatherId);
    constexpr PF_ParamFlags fillFlags = PF_ParamFlag_SKIP_REVEAL_WHEN_UNHIDDEN;
    def = {};
    def.flags = fillFlags;
    PF_ADD_COLOR(text.solidColor.Get(), 255, 255, 255, SolidColorId);
    PF_ADD_TOPICX(text.gradient.Get(), PF_ParamFlag_START_COLLAPSED | fillFlags, GradientGroupId);
    def = {};
    def.flags = fillFlags | PF_ParamFlag_SUPERVISE;
    PF_ADD_POINT(text.startPoint.Get(), 10, 50, FALSE, GradientStartPointId);
    def = {};
    def.flags = fillFlags;
    PF_ADD_COLOR(text.start.Get(), 255, 255, 255, GradientStartId);
    PF_ADD_FLOAT_SLIDERX(text.startOpacity.Get(), 0, 100, 0, 100, 100,
                         PF_Precision_TENTHS, PF_ValueDisplayFlag_PERCENT, fillFlags, GradientStartOpacityId);
    def = {};
    def.flags = fillFlags | PF_ParamFlag_SUPERVISE;
    PF_ADD_POINT(text.endPoint.Get(), 90, 50, FALSE, GradientEndPointId);
    def = {};
    def.flags = fillFlags;
    PF_ADD_COLOR(text.end.Get(), 0, 0, 0, GradientEndId);
    PF_ADD_FLOAT_SLIDERX(text.endOpacity.Get(), 0, 100, 0, 100, 100,
                         PF_Precision_TENTHS, PF_ValueDisplayFlag_PERCENT, fillFlags, GradientEndOpacityId);
    def = {};
    PF_END_TOPIC(GradientGroupEndId);
    PF_ADD_TOPICX(text.textureGroup.Get(), PF_ParamFlag_START_COLLAPSED | fillFlags, TextureGroupId);
    def = {};
    def.flags = fillFlags;
    PF_ADD_LAYER(text.textureLayer.Get(), PF_LayerDefault_NONE, TextureLayerId);
    def = {};
    def.flags = fillFlags;
    PF_ADD_POINT(text.textureOffset.Get(), 0, 0, FALSE, TextureOffsetId);
    def = {};
    def.flags = fillFlags | PF_ParamFlag_START_COLLAPSED;
    PF_ADD_ANGLE(text.textureRotation.Get(), 0, TextureRotationId);
    PF_ADD_FLOAT_SLIDERX(text.textureScale.Get(), 1, 2000, 10, 400, 100,
                         PF_Precision_TENTHS, PF_ValueDisplayFlag_PERCENT, fillFlags, TextureScaleId);
    PF_ADD_POPUPX(text.textureTiling.Get(), static_cast<int>(stroke::TextureTiling::Random), 1,
                  text.textureTilingModes.Get(), fillFlags, TextureTilingModeId);
    def = {};
    PF_END_TOPIC(TextureGroupEndId);
    PF_ADD_FLOAT_SLIDERX(text.cornerRoundness.Get(), 0, 100, 0, 100, 100,
                         PF_Precision_TENTHS, PF_ValueDisplayFlag_PERCENT, PF_ParamFlag_SUPERVISE,
                         CornerRoundnessId);
    PF_ADD_FLOAT_SLIDERX(text.concaveRoundness.Get(), 0, 100, 0, 100, 0,
                         PF_Precision_TENTHS, PF_ValueDisplayFlag_PERCENT, 0, ConcaveRoundnessId);
    PF_ADD_FLOAT_SLIDERX(text.threshold.Get(), 0, 255, 0, 255, 128,
                         PF_Precision_TENTHS, 0, 0, AlphaThresholdId);
    PF_ADD_CHECKBOXX(text.sharpenAlpha.Get(), FALSE, 0, SharpenAlphaId);
    def = {};
    PF_ADD_CHECKBOX(text.visualWidth.Get(), text.keepVisualWidth.Get(), FALSE, 0, VisualWidthId);
    PF_ADD_BUTTON(text.compositionPixels.Get(), text.convert.Get(), 0,
                  PF_ParamFlag_SUPERVISE | PF_ParamFlag_CANNOT_TIME_VARY, ConvertToCompositionPixelsId);
    for (auto index = 0; index <= GradientReferenceLast - GradientReferenceFirst; ++index) {
        def = {};
        def.flags = PF_ParamFlag_CANNOT_TIME_VARY;
        def.ui_flags = PF_PUI_INVISIBLE;
        PF_ADD_FLOAT_SLIDER("Gradient Reference", -kReferenceLimit, kReferenceLimit, -1, 1, 0, 0,
                            PF_Precision_TEN_THOUSANDTHS, 0, 0, GradientReferenceFirstId + index);
    }
    def = {};
    def.ui_flags = PF_PUI_INVISIBLE;
    PF_ADD_CHECKBOX("Legacy Square Corners", "", FALSE, 0, LegacySquareCornersId);

    // Old effects keep their checkbox stream (including HOLD keys) until the slider is edited.
    def = {};
    def.param_type = PF_Param_CHECKBOX;
    def.flags = PF_ParamFlag_USE_VALUE_FOR_OLD_PROJECTS | PF_ParamFlag_CANNOT_TIME_VARY;
    def.ui_flags = PF_PUI_INVISIBLE;
    PF_STRNNCPY(def.name, "Use Legacy Corners", sizeof(def.name));
    def.u.bd.u.nameptr = "";
    def.u.bd.value = TRUE;
    def.u.bd.dephault = FALSE;
    def.uu.id = UseLegacyCornersId;
    if (const auto err = PF_ADD_PARAM(in_data, -1, &def)) {
        return err;
    }
    out_data->num_params = ParamCount;
    return PF_Err_NONE;
}

float Ratio(PF_RationalScale value)
{
    return value.num > 0 && value.den > 0
        ? static_cast<float>(value.num) / static_cast<float>(value.den)
        : 1.0f;
}

std::array<float, 2> LayerScale(PF_InData* in_data)
{
    const std::array<float, 2> identity{1.0f, 1.0f};
    ScopedSuite<AEGP_PFInterfaceSuite1> pf(in_data->pica_basicP, kAEGPPFInterfaceSuite,
                                           kAEGPPFInterfaceSuiteVersion1);
    ScopedSuite<AEGP_LayerSuite9> layers(in_data->pica_basicP, kAEGPLayerSuite,
                                        kAEGPLayerSuiteVersion9);
    AEGP_LayerH layer = nullptr;
    AEGP_ObjectType type = AEGP_ObjectType_NONE;
    AEGP_LayerFlags flags = 0;
    A_Boolean is3D = FALSE;
    A_Time time{};
    A_Matrix4 transform{};
    // Text and shape inputs are continuously rasterized by the host.
    if (!pf || !layers ||
        pf->AEGP_GetEffectLayer(in_data->effect_ref, &layer) || !layer ||
        layers->AEGP_GetLayerObjectType(layer, &type) || type != AEGP_ObjectType_AV ||
        layers->AEGP_GetLayerFlags(layer, &flags) || (flags & AEGP_LayerFlag_COLLAPSE) ||
        layers->AEGP_IsLayer3D(layer, &is3D) || is3D ||
        pf->AEGP_ConvertEffectToCompTime(in_data->effect_ref, in_data->current_time,
                                         in_data->time_scale, &time) ||
        layers->AEGP_GetLayerToWorldXform(layer, &time, &transform)) {
        return identity;
    }

    std::array<float, 2> scale{};
    for (std::size_t axis = 0; axis < scale.size(); ++axis) {
        const auto& basis = transform.mat[axis];
        const double length = std::hypot(basis[0], basis[1], basis[2]);
        if (!std::isfinite(length)) {
            return identity;
        }
        scale[axis] = static_cast<float>(std::max<double>(length, kMinVisualScale));
    }
    return scale;
}

stroke::Settings ReadGeometry(PF_InData* in_data, PF_ParamDef* const params[])
{
    stroke::Settings settings;
    settings.width = static_cast<float>(params[Width]->u.fs_d.value);
    settings.feather = static_cast<float>(params[Feather]->u.fs_d.value);
    settings.opacity = static_cast<float>(params[Opacity]->u.fs_d.value) / 100.0f;
    settings.sharpenSourceAlpha = params[SharpenAlpha]->u.bd.value != 0;
    settings.pixelSizeX = Ratio(in_data->pixel_aspect_ratio) / Ratio(in_data->downsample_x);
    settings.pixelSizeY = 1.0f / Ratio(in_data->downsample_y);
    settings.gradientPixelSizeX = settings.pixelSizeX;
    settings.gradientPixelSizeY = settings.pixelSizeY;
    if (params[VisualWidth]->u.bd.value && settings.width > 0 && settings.opacity > 0) {
        const auto scale = LayerScale(in_data);
        settings.pixelSizeX *= scale[0];
        settings.pixelSizeY *= scale[1];
    }
    return settings;
}

stroke::Color ReadColor(PF_InData* in_data,
                        const ScopedSuite<PF_ColorParamSuite1>& colors,
                        const PF_ParamDef* param)
{
    PF_PixelFloat value{};
    if (colors && !colors->PF_GetFloatingPointColorFromColorDef(in_data->effect_ref, param, &value)) {
        return {value.red, value.green, value.blue};
    }
    const auto& rgb = param->u.cd.value;
    return {rgb.red / 255.0f, rgb.green / 255.0f, rgb.blue / 255.0f};
}

stroke::Point ReadPoint(PF_InData* in_data, const ScopedSuite<PF_PointParamSuite1>& points,
                        const PF_ParamDef* param, stroke::Point offset)
{
    A_FloatPoint value{};
    if (points && !points->PF_GetFloatingPointValueFromPointDef(in_data->effect_ref, param, &value)) {
        return {value.x + offset.x, value.y + offset.y};
    }
    constexpr double fixedUnit = 65536.0;
    return {param->u.td.x_value / fixedUnit + offset.x, param->u.td.y_value / fixedUnit + offset.y};
}

PF_RationalScale ValidDownsample(PF_RationalScale ratio)
{
    return ratio.num > 0 && ratio.den > 0 ? ratio : PF_RationalScale{1, 1};
}

std::array<double, 9> ReadGradientReference(PF_ParamDef* const params[])
{
    std::array<double, 9> pose{};
    for (std::size_t i = 0; i < pose.size(); ++i) {
        if (const auto* parameter = params[GradientReferenceFirst + i]) {
            pose[i] = parameter->u.fs_d.value;
        }
    }
    return pose;
}

std::array<double, 9> RenderProjection(PF_InData* in_data, double downsampleX, double downsampleY,
                                       stroke::Point renderOrigin, stroke::ProjectionSpace space, double& aspect,
                                       const std::array<double, 9>& reference = stroke::projection::singular)
{
    auto projection = stroke::ReadLayerProjection(in_data, aspect, space, reference);
    for (std::size_t row = 0; row < 9; row += 3) {
        projection[row] /= downsampleX;
        projection[row + 1] /= downsampleY;
        projection[row + 2] -= projection[row] * renderOrigin.x + projection[row + 1] * renderOrigin.y;
    }
    return projection;
}

void ReadCornerSettings(PF_ParamDef* const params[], stroke::Settings& settings)
{
    const auto roundness = params[CornerRoundness]->u.fs_d.value;
    settings.cornerRoundness = std::isfinite(roundness)
        ? static_cast<float>(std::clamp(roundness, 0.0, 100.0) * 0.01) : 1.0f;
    const auto concave = params[ConcaveRoundness]->u.fs_d.value;
    settings.concaveRoundness = std::isfinite(concave)
        ? static_cast<float>(std::clamp(concave, 0.0, 100.0) * 0.01) : 0.0f;
    settings.contourCorners = !params[UseLegacyCorners]->u.bd.value;
    if (!settings.contourCorners) {
        settings.cornerRoundness = params[LegacySquareCorners]->u.bd.value ? 0.0f : 1.0f;
    }
}

void ReadAppearance(PF_InData* in_data, PF_ParamDef* const params[], stroke::Settings& settings,
                    stroke::Point pointOffset, stroke::Point renderOrigin)
{
    const auto mode = params[Mode]->u.pd.value;
    if (mode >= 1 && mode <= static_cast<int>(stroke::FillMode::Texture)) {
        settings.fillMode = static_cast<stroke::FillMode>(mode);
    }
    settings.renderMode = params[OutputMode]->u.pd.value == static_cast<int>(stroke::RenderMode::StrokeOnly)
        ? stroke::RenderMode::StrokeOnly : stroke::RenderMode::FinalView;
    settings.alphaThreshold = static_cast<float>(params[AlphaThreshold]->u.fs_d.value);
    ReadCornerSettings(params, settings);
    if (settings.fillMode == stroke::FillMode::SourceColor || settings.fillMode == stroke::FillMode::Texture) {
        return;
    }
    ScopedSuite<PF_ColorParamSuite1> colors(in_data->pica_basicP, kPFColorParamSuite,
                                            kPFColorParamSuiteVersion1);
    if (settings.fillMode == stroke::FillMode::Solid) {
        settings.solidColor = ReadColor(in_data, colors, params[SolidColor]);
    } else {
        settings.gradientStart = ReadColor(in_data, colors, params[GradientStart]);
        settings.gradientEnd = ReadColor(in_data, colors, params[GradientEnd]);
        settings.gradientStartOpacity = static_cast<float>(params[GradientStartOpacity]->u.fs_d.value) / 100.0f;
        settings.gradientEndOpacity = static_cast<float>(params[GradientEndOpacity]->u.fs_d.value) / 100.0f;
    }
    if (settings.fillMode == stroke::FillMode::PointGradient) {
        ScopedSuite<PF_PointParamSuite1> points(in_data->pica_basicP, kPFPointParamSuite,
                                               kPFPointParamSuiteVersion1);
        settings.gradientStartPoint = ReadPoint(in_data, points, params[GradientStartPoint], pointOffset);
        settings.gradientEndPoint = ReadPoint(in_data, points, params[GradientEndPoint], pointOffset);
        const auto horizontal = ValidDownsample(in_data->downsample_x);
        const auto vertical = ValidDownsample(in_data->downsample_y);
        const double downsampleX = static_cast<double>(horizontal.num) / horizontal.den;
        const double downsampleY = static_cast<double>(vertical.num) / vertical.den;
        double aspect{};
        settings.gradientTransform = RenderProjection(in_data, downsampleX, downsampleY, renderOrigin,
                                                      stroke::ProjectionSpace::ReferenceFrame, aspect,
                                                      ReadGradientReference(params));
        for (std::size_t column = 0; column < 3; ++column) {
            settings.gradientTransform[column] *= downsampleX;
            settings.gradientTransform[3 + column] *= downsampleY;
        }
    }
}

stroke::TextureMapping MapTexture(PF_InData* in_data, PF_ParamDef* const params[],
                                  stroke::Point offsetOrigin, stroke::Point renderOrigin,
                                  A_long textureWidth, A_long textureHeight, double textureAspect)
{
    const auto horizontal = ValidDownsample(in_data->downsample_x);
    const auto vertical = ValidDownsample(in_data->downsample_y);
    const double downsampleX = static_cast<double>(horizontal.num) / horizontal.den;
    const double downsampleY = static_cast<double>(vertical.num) / vertical.den;
    stroke::TextureMapping mapping{};
    if (textureWidth <= 0 || textureHeight <= 0) {
        return mapping;
    }
    // Exact ceiling keeps an integral sample count integral at ratios such as one third.
    const auto sampledExtent = [](A_long extent, PF_RationalScale ratio) {
        const auto scaled = (static_cast<long long>(extent) * ratio.num + ratio.den - 1) / ratio.den;
        return static_cast<int>(std::min<long long>(scaled, std::numeric_limits<int>::max()));
    };
    mapping.width = sampledExtent(textureWidth, horizontal);
    mapping.height = sampledExtent(textureHeight, vertical);
    const double squareSide = std::min(textureWidth, textureHeight);
    mapping.squarePitchX = squareSide * mapping.width / textureWidth;
    mapping.squarePitchY = squareSide * mapping.height / textureHeight;

    const ScopedSuite<PF_PointParamSuite1> points(in_data->pica_basicP, kPFPointParamSuite,
                                                  kPFPointParamSuiteVersion1);
    const auto offset = ReadPoint(in_data, points, params[TextureOffset], offsetOrigin);
    const ScopedSuite<PF_AngleParamSuite1> angles(in_data->pica_basicP, kPFAngleParamSuite,
                                                   kPFAngleParamSuiteVersion1);
    const auto* rotation = params[TextureRotation];
    PF_FpLong degrees{};
    if (!angles || angles->PF_GetFloatingPointValueFromAngleDef(in_data->effect_ref, rotation, &degrees)) {
        degrees = rotation->u.ad.value / 65536.0;
    }
    constexpr double radiansPerDegree = 0.01745329251994329577;
    const auto radians = std::isfinite(degrees) ? std::remainder(degrees, 360.0) * radiansPerDegree : 0.0;
    const auto cosine = std::cos(radians);
    const auto sine = std::sin(radians);
    const auto percent = params[TextureScale]->u.fs_d.value;
    const auto scale = std::isfinite(percent) ? std::clamp(percent, 1.0, 2000.0) / 100.0 : 1.0;
    mapping.tiling = static_cast<stroke::TextureTiling>(params[TextureTilingMode]->u.pd.value);
    double layerAspect = 1.0;
    const auto projection = RenderProjection(in_data, downsampleX, downsampleY, renderOrigin,
                                             stroke::ProjectionSpace::Layer, layerAspect);
    const double textureScaleX = mapping.width / (static_cast<double>(textureWidth) * textureAspect * scale);
    const double textureScaleY = mapping.height / (static_cast<double>(textureHeight) * scale);
    const double offsetX = offset.x / downsampleX;
    const double offsetY = offset.y / downsampleY;
    for (std::size_t i = 0; i < 3; ++i) {
        const double w = projection[6 + i];
        const auto x = (projection[i] - offsetX * w) * layerAspect;
        const auto y = projection[3 + i] - offsetY * w;
        mapping.transform[i] = (cosine * x + sine * y) * textureScaleX;
        mapping.transform[3 + i] = (cosine * y - sine * x) * textureScaleY;
        mapping.transform[6 + i] = w;
    }
    return mapping;
}

bool HasArea(const PF_LRect& rect)
{
    return rect.left < rect.right && rect.top < rect.bottom;
}

PF_LRect Expanded(PF_LRect rect, int x, int y)
{
    if (!HasArea(rect)) {
        return rect;
    }
    const auto shift = [](A_long value, int delta) {
        return static_cast<A_long>(std::clamp<long long>(
            static_cast<long long>(value) + delta,
            std::numeric_limits<A_long>::min(), std::numeric_limits<A_long>::max()));
    };
    return {shift(rect.left, -x), shift(rect.top, -y),
            shift(rect.right, x), shift(rect.bottom, y)};
}

PF_LRect Intersected(const PF_LRect& a, const PF_LRect& b)
{
    const PF_LRect result{std::max(a.left, b.left), std::max(a.top, b.top),
                          std::min(a.right, b.right), std::min(a.bottom, b.bottom)};
    return HasArea(result) ? result : PF_LRect{};
}

PF_LRect United(const PF_LRect& a, const PF_LRect& b)
{
    if (!HasArea(a)) {
        return b;
    }
    if (!HasArea(b)) {
        return a;
    }
    return {std::min(a.left, b.left), std::min(a.top, b.top),
            std::max(a.right, b.right), std::max(a.bottom, b.bottom)};
}

void DeleteSettings(void* data)
{
    delete static_cast<stroke::Settings*>(data);
}

PF_Err PreRender(PF_InData* in_data, PF_PreRenderExtra* extra)
{
    constexpr ParamIndex renderParams[] = {
        OutputMode, Mode, Width, AlphaThreshold, Feather, Opacity,
        CornerRoundness, ConcaveRoundness, VisualWidth, SharpenAlpha,
        LegacySquareCorners, UseLegacyCorners,
    };
    std::array<PF_ParamDef, ParamCount> values{};
    std::array<PF_ParamDef*, ParamCount> params{};
    const auto checkoutParam = [&](ParamIndex index) -> PF_Err {
        params[index] = &values[index];
        return PF_CHECKOUT_PARAM(in_data, index, in_data->current_time, in_data->time_step,
                                 in_data->time_scale, params[index]);
    };
    for (const auto index : renderParams) {
        const PF_Err err = checkoutParam(index);
        if (err) {
            return err;
        }
    }
    // Avoid evaluating animated or expression-driven controls hidden by
    // the selected fill. Match the fallback to Solid in ReadAppearance.
    const auto mode = static_cast<stroke::FillMode>(params[Mode]->u.pd.value);
    if (mode == stroke::FillMode::DistanceGradient || mode == stroke::FillMode::PointGradient) {
        for (const auto index : {GradientStart, GradientStartOpacity, GradientEnd, GradientEndOpacity}) {
            if (const auto err = checkoutParam(index)) return err;
        }
    } else if (mode != stroke::FillMode::Texture && mode != stroke::FillMode::SourceColor) {
        if (const auto err = checkoutParam(SolidColor)) return err;
    }
    if (mode == stroke::FillMode::PointGradient) {
        for (const auto index : {GradientStartPoint, GradientEndPoint}) {
            if (const auto err = checkoutParam(index)) return err;
        }
        for (int index = GradientReferenceFirst; index <= GradientReferenceLast; ++index) {
            if (const auto err = checkoutParam(static_cast<ParamIndex>(index))) {
                return err;
            }
        }
    }
    // After Effects checks in parameters checked out during Smart Pre-Render.
    auto data = std::make_unique<stroke::Settings>(ReadGeometry(in_data, params.data()));
    auto& settings = *data;
    const stroke::Point pointOrigin{-static_cast<double>(in_data->pre_effect_source_origin_x),
                                    -static_cast<double>(in_data->pre_effect_source_origin_y)};
    ReadAppearance(in_data, params.data(), settings, pointOrigin, {});
    if (settings.fillMode == stroke::FillMode::Texture && settings.width > 0 && settings.opacity > 0) {
        PF_RenderRequest textureRequest = extra->input->output_request;
        textureRequest.rect = {0, 0, PF_MAX_WORLD_WIDTH, PF_MAX_WORLD_HEIGHT};
        textureRequest.channel_mask = PF_ChannelMask_ARGB;
        textureRequest.preserve_rgb_of_zero_alpha = FALSE;
        textureRequest.field = PF_Field_FRAME;
        PF_CheckoutResult texture{};
        PF_Err err = extra->cb->checkout_layer(in_data->effect_ref, TextureLayer, kTextureCheckout,
                                              &textureRequest, in_data->current_time, in_data->time_step,
                                              in_data->time_scale, &texture);
        if (err) {
            return err;
        }
        // During a bounds-only pass, AE may know the texture dimensions before pixels are available.
        if (texture.ref_width > 0 && texture.ref_height > 0) {
            for (const auto index : {TextureOffset, TextureRotation, TextureScale, TextureTilingMode}) {
                err = checkoutParam(index);
                if (err) {
                    return err;
                }
            }
            settings.texture = MapTexture(in_data, params.data(), pointOrigin, {},
                                          texture.ref_width, texture.ref_height, Ratio(texture.par));
        }
    }
    if (extra->cb->GuidMixInPtr) {
        // AE requires a contribution on every pre-render when GUID mixing is enabled.
        const float pixelSize[] = {settings.pixelSizeX, settings.pixelSizeY};
        PF_Err err = extra->cb->GuidMixInPtr(in_data->effect_ref, sizeof(pixelSize), pixelSize);
        if (!err && settings.fillMode == stroke::FillMode::PointGradient) {
            const auto& transform = settings.gradientTransform;
            err = extra->cb->GuidMixInPtr(in_data->effect_ref, sizeof(transform), transform.data());
        }
        if (!err && settings.fillMode == stroke::FillMode::Texture) {
            const auto& texture = settings.texture;
            const int tile[] = {texture.width, texture.height, static_cast<int>(texture.tiling)};
            const double squarePitch[] = {texture.squarePitchX, texture.squarePitchY};
            err = extra->cb->GuidMixInPtr(in_data->effect_ref, sizeof(texture.transform), texture.transform);
            if (!err) {
                err = extra->cb->GuidMixInPtr(in_data->effect_ref, sizeof(tile), tile);
            }
            if (!err) {
                err = extra->cb->GuidMixInPtr(in_data->effect_ref, sizeof(squarePitch), squarePitch);
            }
        }
        if (err) {
            return err;
        }
    }

    PF_RenderRequest request = extra->input->output_request;
    if (stroke::UsesContourCorners(settings) || stroke::UsesConcaveCorners(settings)) {
        // Join detection needs whole contours even for small or tiled output requests.
        request.rect = {-PF_MAX_WORLD_WIDTH, -PF_MAX_WORLD_HEIGHT, PF_MAX_WORLD_WIDTH, PF_MAX_WORLD_HEIGHT};
    } else {
        request.rect = Expanded(request.rect, stroke::Padding(settings, settings.pixelSizeX),
                                stroke::Padding(settings, settings.pixelSizeY));
    }
    request.channel_mask |= PF_ChannelMask_ARGB;
    request.field = PF_Field_FRAME;

    PF_CheckoutResult input{};
    const PF_Err err = extra->cb->checkout_layer(in_data->effect_ref, Input, kInputCheckout,
                                                &request, in_data->current_time,
                                                in_data->time_step, in_data->time_scale, &input);
    if (err) {
        return err;
    }
    auto& output = *extra->output;
    const auto& inputBounds = input.max_result_rect;
    const auto& available = input.result_rect;
    const bool hasAllInput = HasArea(inputBounds) &&
                             available.left <= inputBounds.left && available.top <= inputBounds.top &&
                             available.right >= inputBounds.right && available.bottom >= inputBounds.bottom;
    if (hasAllInput && input.solid && stroke::CanUseOpaqueRectangle(
            settings, available.right - available.left, available.bottom - available.top)) {
        // A solid rectangle cannot have an acute miter. Avoid asking AE for
        // its much larger overscan before any output worlds are allocated.
        settings.opaqueRectangle = true;
        settings.contourCorners = false;
    }
    const int padX = stroke::Padding(settings, settings.pixelSizeX);
    const int padY = stroke::Padding(settings, settings.pixelSizeY);
    const auto expandedResult = Expanded(available, padX, padY);
    output.result_rect = Intersected(extra->input->output_request.rect, expandedResult);
    if ((padX || padY) && hasAllInput && HasArea(extra->input->output_request.rect)) {
        // Keep ordinary overscan for layer edges. The larger acute-tip envelope
        // is only returned where the host actually requested those pixels.
        const auto ordinary = Expanded(available, stroke::Padding(settings, settings.pixelSizeX, false),
                                       stroke::Padding(settings, settings.pixelSizeY, false));
        output.result_rect = United(output.result_rect, ordinary);
        output.flags |= PF_RenderOutputFlag_RETURNS_EXTRA_PIXELS;
    }
    output.max_result_rect = Expanded(input.max_result_rect, padX, padY);
    output.solid = settings.renderMode == stroke::RenderMode::FinalView && !padX && !padY && input.solid;
#if STROKE_CUDA_ENABLED
    if (extra->input->what_gpu == PF_GPU_Framework_CUDA && extra->input->gpu_data) {
        output.flags |= PF_RenderOutputFlag_GPU_RENDER_POSSIBLE;
    }
#endif
    output.pre_render_data = data.release();
    output.delete_pre_render_data_func = DeleteSettings;
    return PF_Err_NONE;
}

stroke::PixelFormat PixelFormat(short bitDepth)
{
    switch (bitDepth) {
        case 8: return stroke::PixelFormat::Argb8;
        case 16: return stroke::PixelFormat::Argb16;
        case 32: return stroke::PixelFormat::Argb32f;
        default: throw static_cast<PF_Err>(PF_Err_BAD_CALLBACK_PARAM);
    }
}

void RenderWorlds(const PF_EffectWorld* input, const PF_EffectWorld* texture, PF_EffectWorld& output,
                  int inputX, int inputY, int outputX, int outputY,
                  stroke::PixelFormat format, const stroke::Settings& settings)
{
    stroke::ConstImageView source{};
    source.format = format;
    if (input) {
        source = {input->data, input->rowbytes, input->width, input->height, inputX, inputY, format};
    }
    const stroke::ImageView destination{output.data, output.rowbytes, output.width, output.height,
                                         outputX, outputY, format};
    stroke::ConstImageView textureImage{};
    if (texture) {
        textureImage = {texture->data, texture->rowbytes, texture->width, texture->height,
                        texture->origin_x, texture->origin_y, format};
    }
    stroke::RenderStroke(source, destination, settings, textureImage);
}

PF_Err SmartRender(PF_InData* in_data, PF_SmartRenderExtra* extra, bool useGpu = false)
{
    const auto* settings = static_cast<const stroke::Settings*>(extra->input->pre_render_data);
    if (!settings) {
        return PF_Err_BAD_CALLBACK_PARAM;
    }
    PF_EffectWorld* input = nullptr;
    PF_Err err = extra->cb->checkout_layer_pixels(in_data->effect_ref, kInputCheckout, &input);
    if (err) {
        return err;
    }
    PF_EffectWorld* texture = nullptr;
    if (settings->texture.width > 0 && settings->texture.height > 0) {
        err = extra->cb->checkout_layer_pixels(in_data->effect_ref, kTextureCheckout, &texture);
        if (err) {
            return err;
        }
    }
    PF_EffectWorld* output = nullptr;
    err = extra->cb->checkout_output(in_data->effect_ref, &output);
    if (!err && output) {
        if (useGpu) {
#if STROKE_CUDA_ENABLED
            return stroke::gpu::Render(in_data, *extra->input, input, texture, *output, *settings);
#else
            return PF_Err_BAD_CALLBACK_PARAM;
#endif
        }
        RenderWorlds(input, texture, *output, input ? input->origin_x : 0, input ? input->origin_y : 0,
                     output->origin_x, output->origin_y,
                     PixelFormat(extra->input->bitdepth), *settings);
    }
    // The host automatically releases checked-out pixels when this selector returns.
    return err;
}

PF_Err FrameSetup(PF_InData* in_data, PF_OutData* out_data, PF_ParamDef* params[])
{
    auto settings = ReadGeometry(in_data, params);
    ReadCornerSettings(params, settings);
    const int padX = stroke::Padding(settings, settings.pixelSizeX);
    const int padY = stroke::Padding(settings, settings.pixelSizeY);
    const auto& input = params[Input]->u.ld;
    const auto width = input.width + 2LL * padX;
    const auto height = input.height + 2LL * padY;
    if (width > std::numeric_limits<A_long>::max() || height > std::numeric_limits<A_long>::max()) {
        return PF_Err_OUT_OF_MEMORY;
    }
    out_data->width = static_cast<A_long>(width);
    out_data->height = static_cast<A_long>(height);
    out_data->origin.h = padX;
    out_data->origin.v = padY;
    return PF_Err_NONE;
}

PF_Err Render(PF_InData* in_data, PF_ParamDef* params[], PF_EffectWorld* output)
{
    auto settings = ReadGeometry(in_data, params);
    const stroke::Point origin{static_cast<double>(in_data->output_origin_x),
                               static_cast<double>(in_data->output_origin_y)};
    ReadAppearance(in_data, params, settings, {}, origin);
    const auto format = PF_WORLD_IS_DEEP(output) ? stroke::PixelFormat::Argb16 : stroke::PixelFormat::Argb8;
    const auto render = [&](const PF_EffectWorld* texture) {
        RenderWorlds(&params[Input]->u.ld, texture, *output,
                     in_data->output_origin_x, in_data->output_origin_y, 0, 0, format, settings);
    };
    if (settings.fillMode != stroke::FillMode::Texture || settings.width <= 0 || settings.opacity <= 0) {
        render(nullptr);
        return PF_Err_NONE;
    }

    PF_ParamDef texture{};
    const PF_Err checkout = PF_CHECKOUT_PARAM(in_data, TextureLayer, in_data->current_time,
                                              in_data->time_step, in_data->time_scale, &texture);
    if (checkout) {
        return checkout;
    }
    try {
        if (texture.u.ld.data) {
            const auto width = std::lround(texture.u.ld.width / Ratio(in_data->downsample_x));
            const auto height = std::lround(texture.u.ld.height / Ratio(in_data->downsample_y));
            settings.texture = MapTexture(in_data, params, {}, origin,
                                          width, height, Ratio(texture.u.ld.pix_aspect_ratio));
            settings.texture.width = texture.u.ld.width;
            settings.texture.height = texture.u.ld.height;
        }
        render(&texture.u.ld);
    } catch (...) {
        PF_CHECKIN_PARAM(in_data, &texture);
        throw;
    }
    return PF_CHECKIN_PARAM(in_data, &texture);
}

PF_Err ShowConversionError(PF_OutData* out_data, const UiLabel& message)
{
    std::snprintf(out_data->return_msg, sizeof(out_data->return_msg), "%s", message.Get());
    out_data->out_flags |= PF_OutFlag_DISPLAY_ERROR_MESSAGE;
    return PF_Err_NONE;
}

PF_Err UpdateFillUi(PF_InData* in_data, PF_ParamDef* params[])
{
    if (!registeredPluginId || !params || !params[Mode]) {
        return PF_Err_NONE;
    }

    auto* basic = in_data->pica_basicP;
    ScopedSuite<AEGP_PFInterfaceSuite1> pf(basic, kAEGPPFInterfaceSuite, kAEGPPFInterfaceSuiteVersion1);
    ScopedSuite<AEGP_EffectSuite4> effects(basic, kAEGPEffectSuite, kAEGPEffectSuiteVersion4);
    ScopedSuite<AEGP_StreamSuite6> streams(basic, kAEGPStreamSuite, kAEGPStreamSuiteVersion6);
    ScopedSuite<AEGP_DynamicStreamSuite4> visibility(basic, kAEGPDynamicStreamSuite, kAEGPDynamicStreamSuiteVersion4);
    AEGP_EffectRefH effect = nullptr;
    if (!pf || !effects || !streams || !visibility ||
        pf->AEGP_GetNewEffectForEffect(*registeredPluginId, in_data->effect_ref, &effect) || !effect) {
        return PF_Err_NONE;
    }

    const auto mode = static_cast<stroke::FillMode>(params[Mode]->u.pd.value);
    const bool usePoints = mode == stroke::FillMode::PointGradient;
    const bool useGradient = usePoints || mode == stroke::FillMode::DistanceGradient;
    const bool useTexture = mode == stroke::FillMode::Texture;
    const struct {
        ParamIndex index;
        bool visible;
    } fillControls[] = {
        {SolidColor, mode == stroke::FillMode::Solid},
        {GradientGroup, useGradient},
        {GradientStartPoint, usePoints}, {GradientStart, useGradient}, {GradientStartOpacity, useGradient},
        {GradientEndPoint, usePoints}, {GradientEnd, useGradient}, {GradientEndOpacity, useGradient},
        {TextureGroup, useTexture},
    };

    // AE's stream visibility is per effect instance and leaves values and keyframes intact.
    for (const auto& control : fillControls) {
        AEGP_StreamRefH stream = nullptr;
        if (!streams->AEGP_GetNewEffectStreamByIndex(*registeredPluginId, effect, control.index, &stream) &&
            stream) {
            AEGP_DynStreamFlags flags{};
            const bool hide = !control.visible;
            if (!visibility->AEGP_GetDynamicStreamFlags(stream, &flags) &&
                ((flags & AEGP_DynStreamFlag_HIDDEN) != 0) != hide) {
                visibility->AEGP_SetDynamicStreamFlag(stream, AEGP_DynStreamFlag_HIDDEN, FALSE, hide);
            }
            streams->AEGP_DisposeStream(stream);
        }
    }
    effects->AEGP_DisposeEffect(effect);
    return PF_Err_NONE;
}

std::string ScheduleConversion(AEGP_LayerIDVal layerId, A_long compId)
{
    std::string script = "(function () {\nvar myStrokeTargetLayerId = " + std::to_string(layerId)
        + ";\nvar myStrokeTargetCompId = " + std::to_string(compId) + ";\n";
    script += STROKE_CHINESE_UI ? "var myStrokeUseChinese = true;\n"
                               : "var myStrokeUseChinese = false;\n";
    script += stroke::CompositionPixelsScript();
    script += "\n}());";

    // The deferred script can move this effect after its button callback has returned.
    std::string command = "app.scheduleTask(\"";
    command.reserve(script.size() + 64);
    for (const char character : script) {
        switch (character) {
            case '\\': command += "\\\\"; break;
            case '"': command += "\\\""; break;
            case '\r': command += "\\r"; break;
            case '\n': command += "\\n"; break;
            default: command += character; break;
        }
    }
    command += "\", 25, false);";
    return command;
}

void EditGradientReference(PF_InData* in_data, PF_ParamDef* params[], PF_ParamIndex changed)
{
    if (!params || !params[Mode] || params[Mode]->u.pd.value != static_cast<int>(stroke::FillMode::PointGradient)) {
        return;
    }
    const auto reference = ReadGradientReference(params);
    if (changed == Mode && reference != stroke::projection::singular) {
        return;
    }
    double aspect{};
    const auto currentPose = stroke::ReadLayerProjection(in_data, aspect, stroke::ProjectionSpace::EditReference);
    if (currentPose == stroke::projection::singular) {
        return;
    }
    if (reference == stroke::projection::singular) {
        // Keep the authoring pose fixed even when the whole layer is repositioned at the same time.
        for (std::size_t i = 0; i < currentPose.size(); ++i) {
            if (!params[GradientReferenceFirst + i] || !std::isfinite(currentPose[i]) ||
                std::abs(currentPose[i]) > kReferenceLimit) {
                return;
            }
        }
        for (std::size_t i = 0; i < currentPose.size(); ++i) {
            auto& parameter = *params[GradientReferenceFirst + i];
            parameter.u.fs_d.value = currentPose[i];
            parameter.uu.change_flags = PF_ChangeFlag_CHANGED_VALUE;
        }
        return;
    }
    if (currentPose == reference || !params[changed]) {
        return;
    }

    // Convert a pick from the current view to the same reference space as the other endpoint.
    const auto matrix = stroke::projection::Multiply(reference, stroke::projection::InvertProjection(currentPose));
    const auto horizontal = ValidDownsample(in_data->downsample_x);
    const auto vertical = ValidDownsample(in_data->downsample_y);
    const double dsX = static_cast<double>(horizontal.num) / horizontal.den;
    const double dsY = static_cast<double>(vertical.num) / vertical.den;
    const ScopedSuite<PF_PointParamSuite1> points(in_data->pica_basicP, kPFPointParamSuite, kPFPointParamSuiteVersion1);
    auto& parameter = *params[changed];
    const auto point = ReadPoint(in_data, points, &parameter, {});
    const auto x = point.x / dsX;
    const auto y = point.y / dsY;
    const auto depth = matrix[6] * x + matrix[7] * y + matrix[8];
    if (!std::isfinite(depth) || depth == 0.0) {
        return;
    }
    constexpr double fixedUnit = 65536.0;
    const auto fixedX = std::round((matrix[0] * x + matrix[1] * y + matrix[2]) / depth * dsX * fixedUnit);
    const auto fixedY = std::round((matrix[3] * x + matrix[4] * y + matrix[5]) / depth * dsY * fixedUnit);
    if (!(fixedX >= PF_Fixed_MINVAL && fixedX <= PF_Fixed_MAXVAL &&
          fixedY >= PF_Fixed_MINVAL && fixedY <= PF_Fixed_MAXVAL)) {
        return;
    }
    parameter.u.td.x_value = static_cast<PF_Fixed>(fixedX);
    parameter.u.td.y_value = static_cast<PF_Fixed>(fixedY);
    parameter.uu.change_flags = PF_ChangeFlag_CHANGED_VALUE;
}

PF_Err UserChangedParam(PF_InData* in_data, PF_OutData* out_data, PF_ParamDef* params[],
                        const PF_UserChangedParamExtra* extra)
{
    if (extra && extra->param_index == CornerRoundness && params && params[UseLegacyCorners] &&
        params[UseLegacyCorners]->u.bd.value) {
        params[UseLegacyCorners]->u.bd.value = FALSE;
        params[UseLegacyCorners]->uu.change_flags = PF_ChangeFlag_CHANGED_VALUE;
    }
    if (extra && (extra->param_index == Mode || extra->param_index == GradientStartPoint ||
                  extra->param_index == GradientEndPoint)) {
        EditGradientReference(in_data, params, extra->param_index);
    }
    if (extra && extra->param_index == Mode) {
        return UpdateFillUi(in_data, params);
    }
    if (!extra || extra->param_index != ConvertToCompositionPixels) {
        return PF_Err_NONE;
    }

    const auto& text = Labels();
    auto* basic = in_data->pica_basicP;
    ScopedSuite<AEGP_UtilitySuite6> utility(basic, kAEGPUtilitySuite, kAEGPUtilitySuiteVersion6);
    A_Boolean scriptingAvailable = FALSE;
    if (!registeredPluginId || !utility || utility->AEGP_IsScriptingAvailable(&scriptingAvailable) ||
        !scriptingAvailable) {
        return ShowConversionError(out_data, text.scriptingUnavailable);
    }

    ScopedSuite<AEGP_PFInterfaceSuite1> pf(basic, kAEGPPFInterfaceSuite, kAEGPPFInterfaceSuiteVersion1);
    ScopedSuite<AEGP_LayerSuite9> layers(basic, kAEGPLayerSuite, kAEGPLayerSuiteVersion9);
    ScopedSuite<AEGP_CompSuite11> comps(basic, kAEGPCompSuite, kAEGPCompSuiteVersion11);
    ScopedSuite<AEGP_ItemSuite9> items(basic, kAEGPItemSuite, kAEGPItemSuiteVersion9);
    AEGP_LayerH layer = nullptr;
    AEGP_CompH comp = nullptr;
    AEGP_ItemH item = nullptr;
    AEGP_LayerIDVal layerId{};
    A_long compId = 0;
    if (!pf || !layers || !comps || !items ||
        pf->AEGP_GetEffectLayer(in_data->effect_ref, &layer) || !layer ||
        layers->AEGP_GetLayerID(layer, &layerId) ||
        layers->AEGP_GetLayerParentComp(layer, &comp) || !comp ||
        comps->AEGP_GetItemFromComp(comp, &item) || !item ||
        items->AEGP_GetItemID(item, &compId)) {
        return ShowConversionError(out_data, text.layerUnavailable);
    }

    const auto command = ScheduleConversion(layerId, compId);
    if (utility->AEGP_ExecuteScript(*registeredPluginId, command.c_str(), FALSE, nullptr, nullptr)) {
        return ShowConversionError(out_data, text.schedulingFailed);
    }
    return PF_Err_NONE;
}

}  // namespace

extern "C" DllExport PF_Err PluginDataEntryFunction(
    PF_PluginDataPtr inPtr, PF_PluginDataCB inPluginDataCallBackPtr,
    SPBasicSuite*, const char*, const char*)
{
    return inPluginDataCallBackPtr(inPtr,
                                  reinterpret_cast<const A_u_char*>(STROKE_DISPLAY_NAME),
                                  reinterpret_cast<const A_u_char*>(STROKE_MATCH_NAME),
                                  reinterpret_cast<const A_u_char*>(STROKE_CATEGORY),
                                  reinterpret_cast<const A_u_char*>(STROKE_ENTRY_POINT_NAME),
                                  'eFKT', STROKE_PF_API_VERSION, STROKE_PF_API_SUBVERSION,
                                  STROKE_RESERVED_INFO);
}

extern "C" DllExport PF_Err EffectMain(
    PF_Cmd cmd, PF_InData* in_data, PF_OutData* out_data, PF_ParamDef* params[],
    PF_LayerDef* output, void* extra)
{
    try {
        switch (cmd) {
            case PF_Cmd_ABOUT:
                std::snprintf(out_data->return_msg, sizeof(out_data->return_msg),
                              "%s v%s\rAlpha-based outer stroke.", STROKE_DISPLAY_NAME,
                              STROKE_VERSION_TEXT);
                return PF_Err_NONE;
            case PF_Cmd_DO_DIALOG:
                return ShowVersion(in_data);
            case PF_Cmd_GLOBAL_SETUP:
                return GlobalSetup(in_data, out_data);
            case PF_Cmd_PARAMS_SETUP:
                return ParamsSetup(in_data, out_data);
            case PF_Cmd_USER_CHANGED_PARAM:
                return UserChangedParam(in_data, out_data, params,
                                        static_cast<const PF_UserChangedParamExtra*>(extra));
            case PF_Cmd_UPDATE_PARAMS_UI:
                return UpdateFillUi(in_data, params);
            case PF_Cmd_SMART_PRE_RENDER:
                return PreRender(in_data, static_cast<PF_PreRenderExtra*>(extra));
            case PF_Cmd_SMART_RENDER:
                return SmartRender(in_data, static_cast<PF_SmartRenderExtra*>(extra));
#if STROKE_CUDA_ENABLED
            case PF_Cmd_GPU_DEVICE_SETUP:
                return stroke::gpu::Setup(in_data, out_data, *static_cast<PF_GPUDeviceSetupExtra*>(extra));
            case PF_Cmd_GPU_DEVICE_SETDOWN:
                return stroke::gpu::Setdown(*static_cast<PF_GPUDeviceSetdownExtra*>(extra));
            case PF_Cmd_SMART_RENDER_GPU:
                return SmartRender(in_data, static_cast<PF_SmartRenderExtra*>(extra), true);
#endif
            case PF_Cmd_FRAME_SETUP:
                return FrameSetup(in_data, out_data, params);
            case PF_Cmd_RENDER:
                return Render(in_data, params, output);
            default:
                return PF_Err_NONE;
        }
    } catch (const PF_Err& err) {
        return err;
    } catch (const std::bad_alloc&) {
        return PF_Err_OUT_OF_MEMORY;
    } catch (const std::length_error&) {
        return PF_Err_OUT_OF_MEMORY;
    } catch (...) {
        return PF_Err_INTERNAL_STRUCT_DAMAGED;
    }
}
