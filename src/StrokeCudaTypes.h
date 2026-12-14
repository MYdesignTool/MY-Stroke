#pragma once

#include "StrokeTexture.h"

#if !defined(__CUDACC_RTC__)
#include <type_traits>
#endif

namespace stroke::cuda {

using DeviceAddress = unsigned long long;
using Index = int;
constexpr Index joinTileSize = 32;
constexpr Index alphaRowThreads = 128;
constexpr Index seedRowThreads = 128;
constexpr Index seedRowLimit = 32 * 32 * 32;

struct Image {
    DeviceAddress data;
    Index rowBytes;
    Index width;
    Index height;
    Index originX;
    Index originY;
};

struct Rect {
    Index left;
    Index top;
    Index right;
    Index bottom;
};

// Nonzero alpha bounds in source-local coordinates and count of alpha=1.
struct AlphaSpan {
    Index left;
    Index right;
    Index opaquePixels;
};

// Optional second half of the row summary for inner corners. [firstEnd,
// lastStart) is empty for one run. A negative firstEnd marks nonbinary alpha.
struct AlphaGap {
    Index firstEnd;
    Index lastStart;
};

#if !defined(__CUDACC_RTC__)
inline Rect OpaqueBounds(const AlphaSpan* rows, Index height, Rect* occupied = nullptr)
{
    Rect rect{};
    long long opaquePixels = 0;
    for (Index y = 0; y < height; ++y) {
        const auto span = rows[y];
        if (span.right == 0) {
            continue;
        }
        if (rect.bottom == 0) {
            rect = {span.left, y, span.right, y + 1};
        } else {
            if (span.left < rect.left) rect.left = span.left;
            if (span.right > rect.right) rect.right = span.right;
            rect.bottom = y + 1;
        }
        opaquePixels += span.opaquePixels;
    }
    if (occupied) {
        *occupied = rect;
    }
    // Equality excludes gaps, holes, fractional edges and out-of-range alpha.
    const auto area = static_cast<long long>(rect.right - rect.left) * (rect.bottom - rect.top);
    return opaquePixels == area ? rect : Rect{};
}
#endif

struct Color {
    float red;
    float green;
    float blue;
};

struct Settings {
    Index fillMode;
    float cornerRoundness;
    Index sharpenSourceAlpha;
    float width;
    float feather;
    float alphaThreshold;
    float opacity;
    float pixelSizeX;
    float pixelSizeY;
    Color solidColor;
    Color gradientStart;
    Color gradientEnd;
    float gradientStartOpacity;
    float gradientEndOpacity;
    double gradientNumerator[3];
    double gradientDenominator[3];
};

// Passed by value as the sole NVIDIA Driver API argument to the render kernels.
// The rectangles are absolute layer coordinates and may differ in origin or size.
// Each address refers to signed 32-bit scratch elements in device memory.
struct Work {
    Image source;
    Image destination;
    Image texture;
    Rect seeds;
    Rect output;
    DeviceAddress rowNearest;
    DeviceAddress envelopeRows;
    DeviceAddress envelopeStarts;
    DeviceAddress columnNearest;
    Settings settings;
    TextureMapping textureMapping;
    Index padY;
    Index rectangular;  // seeds is the full solid rectangle. No nearest-seed buffers.
    DeviceAddress joinAlpha;
    DeviceAddress joinPatches;
    DeviceAddress joinTileOffsets;
    DeviceAddress joinTileIndices;
    Index joinTilesX;
    Index traceCorners;
    double concaveReach;
    Index searchY;
    Index strokeOnly;
};

static_assert(sizeof(DeviceAddress) == 8 && sizeof(Index) == 4);
static_assert(sizeof(Image) == 32 && sizeof(Rect) == 16 && sizeof(Settings) == 128);
static_assert(sizeof(TextureMapping) == 104);
static_assert(sizeof(Work) == 456 && alignof(Work) == 8);
#if !defined(__CUDACC_RTC__)
static_assert(std::is_standard_layout_v<Work> && std::is_trivial_v<Work>);
#endif

}  // namespace stroke::cuda
