#pragma once

#include "StrokeTexture.h"

#include <cstddef>

namespace stroke {

enum class PixelFormat { Argb8, Argb16, Argb32f };

struct ConstImageView {
    const void* data = nullptr;
    std::ptrdiff_t rowBytes = 0;
    int width = 0;
    int height = 0;
    int originX = 0;
    int originY = 0;
    PixelFormat format = PixelFormat::Argb8;
};

struct ImageView {
    void* data = nullptr;
    std::ptrdiff_t rowBytes = 0;
    int width = 0;
    int height = 0;
    int originX = 0;
    int originY = 0;
    PixelFormat format = PixelFormat::Argb8;
};

enum class FillMode { Solid = 1, DistanceGradient = 2, PointGradient = 3, SourceColor = 4, Texture = 5 };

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
    FillMode fillMode = FillMode::Solid;
    float width = 5.0f;
    float feather = 1.0f;
    float alphaThreshold = 128.0f;
    float opacity = 1.0f;
    float pixelSizeX = 1.0f;
    float pixelSizeY = 1.0f;
    bool squareCorners = false;
    bool sharpenSourceAlpha = false;
    Color solidColor{1.0f, 1.0f, 1.0f};
    Color gradientStart{1.0f, 1.0f, 1.0f};
    Color gradientEnd{0.0f, 0.0f, 0.0f};
    // Point controls and image origins share render coordinates. Samples are at pixel centers.
    Point gradientStartPoint{0.0, 0.0};
    Point gradientEndPoint{1.0, 0.0};
    float gradientStartOpacity = 1.0f;
    float gradientEndOpacity = 1.0f;
    // Pixel aspect ratio and resolution, independent of visual stroke-width compensation.
    double gradientPixelSizeX = 1.0;
    double gradientPixelSizeY = 1.0;
    TextureMapping texture{};
};

// Width and feather are in the same units as the size of one rendered pixel.
// Pad an output request by this many rendered pixels on each side of the axis.
int Padding(const Settings& settings, float pixelSize);

// The source and destination use straight alpha, the same format and workspace coordinates.
// A tiled destination requires the corresponding padded source rectangle.
// Source and destination storage must be separate.
void RenderStroke(const ConstImageView& source,
                  const ImageView& destination,
                  const Settings& settings,
                  const ConstImageView& texture = {});

}  // namespace stroke
