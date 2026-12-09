#pragma once

#include "StrokeTexture.h"

#if !defined(__CUDACC_RTC__)
#include <type_traits>
#endif

namespace stroke::cuda {

using DeviceAddress = unsigned long long;
using Index = int;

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

struct Color {
    float red;
    float green;
    float blue;
};

struct Point {
    double x;
    double y;
};

struct Settings {
    Index fillMode;
    Index squareCorners;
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
    Point gradientStartPoint;
    Point gradientEndPoint;
    float gradientStartOpacity;
    float gradientEndOpacity;
    double gradientPixelSizeX;
    double gradientPixelSizeY;
};

// Passed by value as the sole NVIDIA Driver API argument to all three kernels.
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
};

static_assert(sizeof(DeviceAddress) == 8 && sizeof(Index) == 4);
static_assert(sizeof(Image) == 32 && sizeof(Rect) == 16 && sizeof(Settings) == 128);
static_assert(sizeof(TextureMapping) == 104);
static_assert(sizeof(Work) == 400 && alignof(Work) == 8);
#if !defined(__CUDACC_RTC__)
static_assert(std::is_standard_layout_v<Work> && std::is_trivial_v<Work>);
#endif

}  // namespace stroke::cuda
