#pragma once

#include "AE_GeneralPlug.h"
#include "StrokeSuites.h"

#include <array>
#include <cmath>
#include <limits>

namespace stroke {
namespace projection {

constexpr std::array<double, 9> identity{1, 0, 0, 0, 1, 0, 0, 0, 1};
constexpr std::array<double, 9> singular{};

inline AEGP_LayerH ActiveCamera(const AEGP_LayerSuite9& layers, AEGP_CompH comp, const A_Time& time)
{
    A_long count{};
    if (!comp || !time.scale || layers.AEGP_GetCompNumLayers(comp, &count)) {
        return nullptr;
    }
    const auto seconds = [](const A_Time& value) {
        return static_cast<double>(value.value) / value.scale;
    };
    const auto now = seconds(time);
    for (A_long index = 0; index < count; ++index) {
        AEGP_LayerH candidate = nullptr;
        AEGP_ObjectType type{};
        AEGP_LayerFlags flags{};
        A_Time start{}, duration{};
        if (layers.AEGP_GetCompLayerByIndex(comp, index, &candidate) || !candidate ||
            layers.AEGP_GetLayerObjectType(candidate, &type) || type != AEGP_ObjectType_CAMERA ||
            layers.AEGP_GetLayerFlags(candidate, &flags) || !(flags & AEGP_LayerFlag_VIDEO_ACTIVE) ||
            layers.AEGP_GetLayerInPoint(candidate, AEGP_LTimeMode_CompTime, &start) || !start.scale ||
            layers.AEGP_GetLayerDuration(candidate, AEGP_LTimeMode_CompTime, &duration) || !duration.scale) {
            continue;
        }
        const auto elapsed = now - seconds(start);
        if (elapsed >= 0.0 && elapsed < seconds(duration)) {
            return candidate;
        }
    }
    return nullptr;
}

inline std::array<double, 3> Cross(const double* a, const double* b)
{
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

inline double Dot(const double* a, const double* b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline std::array<double, 9> InvertProjection(const std::array<double, 9>& projection)
{
    const auto x = Cross(projection.data() + 3, projection.data() + 6);
    const auto y = Cross(projection.data() + 6, projection.data());
    const auto z = Cross(projection.data(), projection.data() + 3);
    const double determinant = Dot(projection.data(), x.data());
    if (!std::isfinite(determinant) || determinant == 0.0) {
        return {};
    }
    return {x[0] / determinant, y[0] / determinant, z[0] / determinant,
            x[1] / determinant, y[1] / determinant, z[1] / determinant,
            x[2] / determinant, y[2] / determinant, z[2] / determinant};
}

inline std::array<double, 9> CompToLayer(PF_InData* in, const AEGP_LayerSuite9& layers, AEGP_LayerH layer,
                                        const A_Time& time, const A_Matrix4& world, bool is3D)
{
    const auto compToLayer2D = InvertProjection(
        {world.mat[0][0], world.mat[1][0], world.mat[3][0],
         world.mat[0][1], world.mat[1][1], world.mat[3][1], 0, 0, 1});
    if (!is3D) {
        return compToLayer2D;
    }

    const ScopedSuite<AEGP_ItemSuite9> items(in->pica_basicP, kAEGPItemSuite, kAEGPItemSuiteVersion9);
    const ScopedSuite<AEGP_CompSuite11> comps(in->pica_basicP, kAEGPCompSuite, kAEGPCompSuiteVersion11);
    AEGP_CompH comp = nullptr;
    AEGP_ItemH item = nullptr;
    A_long planeWidth{}, planeHeight{};
    if (!comps || !items || layers.AEGP_GetLayerParentComp(layer, &comp) || !comp ||
        comps->AEGP_GetItemFromComp(comp, &item) || !item ||
        items->AEGP_GetItemDimensions(item, &planeWidth, &planeHeight) || planeWidth <= 0 || planeHeight <= 0) {
        return compToLayer2D;
    }
    double compPixelAspect = 1.0;
    A_Ratio ratio{};
    if (!items->AEGP_GetItemPixelAspectRatio(item, &ratio) && ratio.num > 0 && ratio.den > 0) {
        compPixelAspect = static_cast<double>(ratio.num) / ratio.den;
    }
    A_Matrix4 camera{};
    A_FpLong focalLength{};
    // Query the comp's camera layer so AE can use this effect on both 2D and 3D layers.
    if (const auto active = ActiveCamera(layers, comp, time)) {
        ScopedSuite<AEGP_StreamSuite6> streams(in->pica_basicP, kAEGPStreamSuite, kAEGPStreamSuiteVersion6);
        AEGP_StreamVal2 zoom{};
        if (!streams || layers.AEGP_GetLayerToWorldXform(active, &time, &camera) ||
            streams->AEGP_GetLayerStreamValue(active, AEGP_LayerStream_ZOOM, AEGP_LTimeMode_CompTime,
                                              &time, FALSE, &zoom, nullptr) || !(zoom.one_d > 0.0)) {
            return compToLayer2D;
        }
        focalLength = zoom.one_d;
    } else {
        const ScopedSuite<AEGP_CameraSuite2> cameras(in->pica_basicP, kAEGPCameraSuite, kAEGPCameraSuiteVersion2);
        if (!cameras || cameras->AEGP_GetDefaultCameraDistanceToImagePlane(comp, &focalLength) ||
            !(focalLength > 0.0)) {
            return compToLayer2D;
        }
        camera.mat[0][0] = 1.0 / compPixelAspect;
        camera.mat[1][1] = camera.mat[2][2] = 1.0;
        camera.mat[3][0] = planeWidth * 0.5;
        camera.mat[3][1] = planeHeight * 0.5;
        camera.mat[3][2] = -focalLength;
    }

    const auto x = Cross(camera.mat[1], camera.mat[2]);
    const auto y = Cross(camera.mat[2], camera.mat[0]);
    const auto z = Cross(camera.mat[0], camera.mat[1]);
    const auto determinant = Dot(camera.mat[0], x.data());
    if (!std::isfinite(determinant) || determinant == 0.0) {
        return compToLayer2D;
    }
    const double origin[] = {world.mat[3][0] - camera.mat[3][0],
                             world.mat[3][1] - camera.mat[3][1],
                             world.mat[3][2] - camera.mat[3][2]};
    const double* bases[] = {world.mat[0], world.mat[1], origin};
    std::array<double, 9> projection{};
    for (std::size_t column = 0; column < 3; ++column) {
        const auto cameraX = Dot(bases[column], x.data()) / determinant;
        const auto cameraY = Dot(bases[column], y.data()) / determinant;
        const auto depth = Dot(bases[column], z.data()) / determinant;
        projection[column] = cameraX * focalLength / compPixelAspect + planeWidth * 0.5 * depth;
        projection[3 + column] = cameraY * focalLength + planeHeight * 0.5 * depth;
        projection[6 + column] = depth;
    }
    return InvertProjection(projection);
}

inline std::array<double, 9> Multiply(const std::array<double, 9>& a, const std::array<double, 9>& b)
{
    std::array<double, 9> result{};
    for (std::size_t row = 0; row < 9; row += 3) {
        for (std::size_t col = 0; col < 3; ++col) {
            result[row + col] = a[row] * b[col] + a[row + 1] * b[3 + col] + a[row + 2] * b[6 + col];
        }
    }
    return result;
}

// An outer precomp can keep the outline in comp pixels while the sole visible subject animates inside it.
inline AEGP_LayerH SingleVisibleSubject(PF_InData* in, const AEGP_LayerSuite9& layers, AEGP_LayerH outer)
{
    const ScopedSuite<AEGP_ItemSuite9> items(in->pica_basicP, kAEGPItemSuite, kAEGPItemSuiteVersion9);
    const ScopedSuite<AEGP_CompSuite11> comps(in->pica_basicP, kAEGPCompSuite, kAEGPCompSuiteVersion11);
    AEGP_ItemH source = nullptr;
    AEGP_ItemType sourceType{};
    AEGP_CompH nested = nullptr;
    A_long count{};
    if (!items || !comps || layers.AEGP_GetLayerSourceItem(outer, &source) || !source ||
        items->AEGP_GetItemType(source, &sourceType) || sourceType != AEGP_ItemType_COMP ||
        comps->AEGP_GetCompFromItem(source, &nested) || !nested || layers.AEGP_GetCompNumLayers(nested, &count)) {
        return nullptr;
    }
    constexpr auto excluded = AEGP_LayerFlag_ADJUSTMENT_LAYER | AEGP_LayerFlag_NULL_LAYER | AEGP_LayerFlag_GUIDE_LAYER;
    AEGP_LayerH subject = nullptr;
    for (A_long index = 0; index < count; ++index) {
        AEGP_LayerH candidate = nullptr;
        AEGP_LayerFlags flags{};
        AEGP_ObjectType type{};
        if (layers.AEGP_GetCompLayerByIndex(nested, index, &candidate) || !candidate ||
            layers.AEGP_GetLayerFlags(candidate, &flags) || layers.AEGP_GetLayerObjectType(candidate, &type)) {
            return nullptr;
        }
        const bool visualType = type == AEGP_ObjectType_AV || type == AEGP_ObjectType_VECTOR || type == AEGP_ObjectType_TEXT;
        if (!visualType || !(flags & AEGP_LayerFlag_VIDEO_ACTIVE) || flags & excluded) {
            continue;
        }
        if (subject) {
            return nullptr;
        }
        subject = candidate;
    }
    return subject;
}

}  // namespace projection

enum class ProjectionSpace { Layer, ReferenceFrame, EditReference };

// EditReference returns the layer-to-comp projection at the current UI time for authoring a gradient.
// The render spaces map full-resolution effect pixels to the layer or to the stored point-control frame.
inline std::array<double, 9> ReadLayerProjection(
    PF_InData* in, double& layerPixelAspect, ProjectionSpace space,
    const std::array<double, 9>& savedReference = projection::singular)
{
    const bool editing = space == ProjectionSpace::EditReference;
    const auto& unavailable = editing ? projection::singular : projection::identity;
    const auto inputAspect = in->pixel_aspect_ratio;
    layerPixelAspect = inputAspect.num > 0 && inputAspect.den > 0
        ? static_cast<double>(inputAspect.num) / inputAspect.den : 1.0;
    ScopedSuite<AEGP_PFInterfaceSuite1> pf(in->pica_basicP, kAEGPPFInterfaceSuite,
                                          kAEGPPFInterfaceSuiteVersion1);
    ScopedSuite<AEGP_LayerSuite9> layers(in->pica_basicP, kAEGPLayerSuite, kAEGPLayerSuiteVersion9);
    AEGP_LayerH layer = nullptr;
    AEGP_ObjectType type{};
    AEGP_LayerFlags flags{};
    if (!pf || !layers || pf->AEGP_GetEffectLayer(in->effect_ref, &layer) || !layer ||
        layers->AEGP_GetLayerObjectType(layer, &type) || layers->AEGP_GetLayerFlags(layer, &flags)) {
        return unavailable;
    }
    A_Time time{};
    if (type == AEGP_ObjectType_AV && !(flags & AEGP_LayerFlag_COLLAPSE)) {
        // For ordinary footage, AE applies the owning layer transform and camera after the effect.
        if (space == ProjectionSpace::Layer) {
            return projection::identity;
        }
        const auto subject = projection::SingleVisibleSubject(in, *layers, layer);
        if (!subject) {
            return unavailable;
        }
        time = {in->current_time, in->time_scale};
        if (editing && layers->AEGP_GetLayerCurrentTime(layer, AEGP_LTimeMode_LayerTime, &time)) {
            return unavailable;
        }
        if (flags & AEGP_LayerFlag_TIME_REMAPPING) {
            const ScopedSuite<AEGP_StreamSuite6> streams(in->pica_basicP, kAEGPStreamSuite, kAEGPStreamSuiteVersion6);
            AEGP_StreamVal2 remap{};
            A_Time compTime{};
            const auto timeError = editing ? layers->AEGP_GetLayerCurrentTime(layer, AEGP_LTimeMode_CompTime, &compTime)
                : pf->AEGP_ConvertEffectToCompTime(in->effect_ref, time.value, time.scale, &compTime);
            if (!streams || timeError ||
                streams->AEGP_GetLayerStreamValue(layer, AEGP_LayerStream_TIME_REMAP, AEGP_LTimeMode_CompTime,
                                                 &compTime, FALSE, &remap, nullptr)) {
                return unavailable;
            }
            const auto ticks = std::round(remap.one_d * time.scale);
            if (!std::isfinite(ticks) || ticks < std::numeric_limits<A_long>::min() ||
                ticks > std::numeric_limits<A_long>::max()) {
                return unavailable;
            }
            time.value = static_cast<A_long>(ticks);
        }
        layer = subject;
    } else {
        const auto timeError = editing ? layers->AEGP_GetLayerCurrentTime(layer, AEGP_LTimeMode_CompTime, &time)
            : pf->AEGP_ConvertEffectToCompTime(in->effect_ref, in->current_time, in->time_scale, &time);
        if (timeError) {
            return unavailable;
        }
    }

    // Continuously rasterized and collapsed inputs arrive in comp space. A nested subject's
    // transform is measured in the source comp, which is the ordinary outer effect's space.
    if (editing) {
        A_Time inPoint{};
        if (!layers->AEGP_GetLayerInPoint(layer, AEGP_LTimeMode_CompTime, &inPoint) && inPoint.scale && time.scale &&
            static_cast<long long>(time.value) * inPoint.scale < static_cast<long long>(inPoint.value) * time.scale) {
            time = inPoint;
        }
    }
    A_Boolean is3D = FALSE;
    A_Matrix4 world{};
    if (!time.scale || layers->AEGP_IsLayer3D(layer, &is3D) || layers->AEGP_GetLayerToWorldXform(layer, &time, &world)) {
        return unavailable;
    }
    const auto current = projection::CompToLayer(in, *layers, layer, time, world, is3D);
    if (editing) {
        return projection::InvertProjection(current);
    }
    if (space == ProjectionSpace::ReferenceFrame && savedReference != projection::singular) {
        return projection::Multiply(savedReference, current);
    }
    if (space == ProjectionSpace::Layer) {
        if (type == AEGP_ObjectType_AV) {
            const ScopedSuite<AEGP_ItemSuite9> items(in->pica_basicP, kAEGPItemSuite, kAEGPItemSuiteVersion9);
            AEGP_ItemH source = nullptr;
            A_Ratio sourceAspect{};
            if (items && !layers->AEGP_GetLayerSourceItem(layer, &source) && source &&
                !items->AEGP_GetItemPixelAspectRatio(source, &sourceAspect) &&
                sourceAspect.num > 0 && sourceAspect.den > 0) {
                layerPixelAspect = static_cast<double>(sourceAspect.num) / sourceAspect.den;
            }
        }
        return current;
    }

    // AE stores these layers' native point controls in comp space. Keep their values at the
    // in-point and transport the entire gradient (including its orientation) with the layer.
    A_Time anchor{};
    if (layers->AEGP_GetLayerInPoint(layer, AEGP_LTimeMode_CompTime, &anchor) || !anchor.scale ||
        static_cast<long long>(anchor.value) * time.scale == static_cast<long long>(time.value) * anchor.scale) {
        return projection::identity;
    }
    const auto referenceProjection = [&] {
        A_Matrix4 referenceWorld{};
        if (layers->AEGP_GetLayerToWorldXform(layer, &anchor, &referenceWorld)) {
            return std::array<double, 9>{};
        }
        return projection::CompToLayer(in, *layers, layer, anchor, referenceWorld, is3D);
    };
    auto reference = referenceProjection();
    if (reference == projection::singular) {
        // A scale-in may begin at zero. Use a deterministic frame inside the visible span.
        A_Time duration{};
        if (layers->AEGP_GetLayerDuration(layer, AEGP_LTimeMode_CompTime, &duration) ||
            !duration.scale || duration.value <= 0) {
            return projection::identity;
        }
        const auto midpoint = anchor.value + (static_cast<double>(duration.value) / duration.scale) * anchor.scale * 0.5;
        if (midpoint > std::numeric_limits<A_long>::max()) {
            return projection::identity;
        }
        anchor.value = static_cast<A_long>(midpoint);
        reference = referenceProjection();
    }
    if (reference == current) {
        return projection::identity;
    }
    const auto layerToReference = projection::InvertProjection(reference);
    return layerToReference == projection::singular ? projection::identity : projection::Multiply(layerToReference, current);
}

}  // namespace stroke
