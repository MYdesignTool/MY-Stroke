#pragma once

#include "AE_GeneralPlug.h"
#include "StrokeSuites.h"

#include <array>
#include <cmath>

namespace stroke {
namespace texture {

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

}  // namespace texture

// Map full-resolution effect pixels to the target layer's local texture coordinates.
inline std::array<double, 9> ReadTextureProjection(PF_InData* in, double& layerPixelAspect)
{
    constexpr std::array<double, 9> identity{1, 0, 0, 0, 1, 0, 0, 0, 1};
    const auto inputAspect = in->pixel_aspect_ratio;
    layerPixelAspect = inputAspect.num > 0 && inputAspect.den > 0
        ? static_cast<double>(inputAspect.num) / inputAspect.den : 1.0;
    ScopedSuite<AEGP_PFInterfaceSuite1> pf(in->pica_basicP, kAEGPPFInterfaceSuite,
                                          kAEGPPFInterfaceSuiteVersion1);
    ScopedSuite<AEGP_LayerSuite9> layers(in->pica_basicP, kAEGPLayerSuite, kAEGPLayerSuiteVersion9);
    AEGP_LayerH layer = nullptr;
    if (!pf || !layers || pf->AEGP_GetEffectLayer(in->effect_ref, &layer) || !layer) {
        return identity;
    }

    AEGP_ObjectType type{};
    AEGP_LayerFlags flags{};
    if (layers->AEGP_GetLayerObjectType(layer, &type) || layers->AEGP_GetLayerFlags(layer, &flags)) {
        return identity;
    }
    if (type == AEGP_ObjectType_AV && !(flags & AEGP_LayerFlag_COLLAPSE)) {
        // AE applies the layer transform and camera after rendering this effect.
        return identity;
    }

    // Invert the projection for continuously rasterized or collapsed inputs already in comp space.
    A_Boolean is3D = FALSE;
    A_Time time{};
    A_Matrix4 world{};
    if (layers->AEGP_IsLayer3D(layer, &is3D) ||
        pf->AEGP_ConvertEffectToCompTime(in->effect_ref, in->current_time, in->time_scale, &time) ||
        layers->AEGP_GetLayerToWorldXform(layer, &time, &world)) {
        return identity;
    }

    const ScopedSuite<AEGP_ItemSuite9> items(in->pica_basicP, kAEGPItemSuite, kAEGPItemSuiteVersion9);
    if (type == AEGP_ObjectType_AV && items) {
        AEGP_ItemH source = nullptr;
        A_Ratio sourceAspect{};
        if (!layers->AEGP_GetLayerSourceItem(layer, &source) && source &&
            !items->AEGP_GetItemPixelAspectRatio(source, &sourceAspect) &&
            sourceAspect.num > 0 && sourceAspect.den > 0) {
            layerPixelAspect = static_cast<double>(sourceAspect.num) / sourceAspect.den;
        }
    }
    const auto compToLayer2D = texture::InvertProjection(
        {world.mat[0][0], world.mat[1][0], world.mat[3][0],
         world.mat[0][1], world.mat[1][1], world.mat[3][1], 0, 0, 1});
    if (!is3D) {
        return compToLayer2D;
    }

    const ScopedSuite<AEGP_CompSuite11> comps(in->pica_basicP, kAEGPCompSuite, kAEGPCompSuiteVersion11);
    AEGP_CompH comp = nullptr;
    AEGP_ItemH item = nullptr;
    A_long planeWidth{}, planeHeight{};
    if (!comps || !items || layers->AEGP_GetLayerParentComp(layer, &comp) || !comp ||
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
    if (const auto active = texture::ActiveCamera(*layers, comp, time)) {
        ScopedSuite<AEGP_StreamSuite6> streams(in->pica_basicP, kAEGPStreamSuite, kAEGPStreamSuiteVersion6);
        AEGP_StreamVal2 zoom{};
        if (!streams || layers->AEGP_GetLayerToWorldXform(active, &time, &camera) ||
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

    const auto x = texture::Cross(camera.mat[1], camera.mat[2]);
    const auto y = texture::Cross(camera.mat[2], camera.mat[0]);
    const auto z = texture::Cross(camera.mat[0], camera.mat[1]);
    const auto determinant = texture::Dot(camera.mat[0], x.data());
    if (!std::isfinite(determinant) || determinant == 0.0) {
        return compToLayer2D;
    }
    const double origin[] = {world.mat[3][0] - camera.mat[3][0],
                             world.mat[3][1] - camera.mat[3][1],
                             world.mat[3][2] - camera.mat[3][2]};
    const double* bases[] = {world.mat[0], world.mat[1], origin};
    std::array<double, 9> projection{};
    for (std::size_t column = 0; column < 3; ++column) {
        const auto cameraX = texture::Dot(bases[column], x.data()) / determinant;
        const auto cameraY = texture::Dot(bases[column], y.data()) / determinant;
        const auto depth = texture::Dot(bases[column], z.data()) / determinant;
        projection[column] = cameraX * focalLength / compPixelAspect + planeWidth * 0.5 * depth;
        projection[3 + column] = cameraY * focalLength + planeHeight * 0.5 * depth;
        projection[6 + column] = depth;
    }
    return texture::InvertProjection(projection);
}

}  // namespace stroke
