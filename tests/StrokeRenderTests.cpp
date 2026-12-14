#include "StrokeRender.h"
#include "StrokeCoverage.h"
#include "StrokeMiter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

template<typename Channel>
struct Image {
    using Pixel = std::array<Channel, 4>;

    int x;
    int y;
    int width;
    int height;
    int stride;
    std::vector<Pixel> pixels;

    Image(int left, int top, int imageWidth, int imageHeight, int padding = 0)
        : x(left), y(top), width(imageWidth), height(imageHeight), stride(width + padding),
          pixels(static_cast<std::size_t>(stride) * height)
    {
    }

    static constexpr stroke::PixelFormat Format()
    {
        if constexpr (std::is_same_v<Channel, std::uint8_t>) {
            return stroke::PixelFormat::Argb8;
        } else if constexpr (std::is_same_v<Channel, std::uint16_t>) {
            return stroke::PixelFormat::Argb16;
        } else {
            return stroke::PixelFormat::Argb32f;
        }
    }

    std::ptrdiff_t RowBytes() const { return stride * static_cast<std::ptrdiff_t>(sizeof(Pixel)); }

    std::size_t Index(int column, int row) const
    {
        return static_cast<std::size_t>(row - y) * stride + static_cast<std::size_t>(column - x);
    }

    Pixel& At(int column, int row) { return pixels[Index(column, row)]; }
    const Pixel& At(int column, int row) const { return pixels[Index(column, row)]; }

    stroke::ConstImageView Input() const { return Input(x, y, x + width, y + height); }

    stroke::ConstImageView Input(int left, int top, int right, int bottom) const
    {
        return {&At(left, top), RowBytes(), right - left, bottom - top, left, top, Format()};
    }

    stroke::ImageView Output() { return Output(x, y, x + width, y + height); }

    stroke::ImageView Output(int left, int top, int right, int bottom)
    {
        return {&At(left, top), RowBytes(), right - left, bottom - top, left, top, Format()};
    }
};

void Check(bool passed, const char* description)
{
    if (!passed) {
        throw std::runtime_error(description);
    }
}

bool Near(float first, float second)
{
    return std::abs(first - second) < 0.000002f;
}

void TestSubpixelContour()
{
    constexpr double slope = 0.44;
    constexpr double intercept = 17.13;
    constexpr float width = 5.0f;
    const auto halfPlaneAlpha = [slope](int x, int y, double edge) {
        double covered = 0.0;
        for (int i = 0; i < 32; ++i) {
            const auto bound = slope * (x + (i + 0.5) / 32.0) + edge;
            covered += std::clamp(y + 1.0 - bound, 0.0, 1.0);
        }
        return static_cast<float>(covered / 32.0);
    };
    Image<float> source(0, 0, 72, 64);
    Image<float> thresholded(0, 0, 72, 64);
    Image<float> soft(0, 0, 72, 64);
    Image<float> hard(0, 0, 72, 64);
    auto settings = stroke::Settings{};
    settings.width = width;
    settings.feather = 0;
    for (int y = 0; y < source.height; ++y) {
        for (int x = 0; x < source.width; ++x) {
            const float alpha = halfPlaneAlpha(x, y, intercept);
            source.At(x, y) = {alpha, 1.0f, 1.0f, 1.0f};
            thresholded.At(x, y) = {alpha >= settings.alphaThreshold / 255.0f ? 1.0f : 0.0f,
                                    1.0f, 1.0f, 1.0f};
        }
    }
    stroke::RenderStroke(source.Input(), soft.Output(), settings);
    stroke::RenderStroke(thresholded.Input(), hard.Output(), settings);
    const auto expectedEdge = intercept - width * std::hypot(1.0, slope);
    double softError = 0.0;
    double hardError = 0.0;
    for (int x = 8; x < 64; ++x) {
        const auto middle = static_cast<int>(slope * x + expectedEdge);
        for (int y = middle - 2; y <= middle + 2; ++y) {
            const auto expected = halfPlaneAlpha(x, y, expectedEdge);
            softError += std::abs(soft.At(x, y)[0] - expected);
            hardError += std::abs(hard.At(x, y)[0] - expected);
        }
    }
    Check(softError < 0.6 * hardError, "Subpixel contour left excessive stair-step error on a slanted matte");
    Check(soft.At(50, 60) == source.At(50, 60), "Contour refinement changed an opaque source pixel");
}

void TestLayerTexture()
{
    Image<float> source(0, 0, 1, 1);
    Image<float> output(-3, -1, 7, 3, 2);
    Image<float> tile(0, 0, 2, 1, 1);
    source.At(0, 0) = {1.0f, 0.0f, 1.0f, 0.0f};
    tile.At(0, 0) = {1.0f, 1.0f, 0.0f, 0.0f};
    tile.At(1, 0) = {0.5f, 0.0f, 0.0f, 1.0f};
    auto settings = stroke::Settings{};
    settings.fillMode = stroke::FillMode::Texture;
    settings.width = 3.0f;
    settings.feather = 0.0f;
    settings.texture = {{1, 0, 0, 0, 1, 0, 0, 0, 1}, 2, 1};
    stroke::RenderStroke(source.Input(), output.Output(), settings, tile.Input());
    Check(output.At(-2, 0) == tile.At(0, 0) && output.At(-1, 0) == tile.At(1, 0),
          "Layer texture failed to tile in negative render coordinates");
    Check(output.At(0, 0) == source.At(0, 0), "Layer texture changed original opaque color");
    auto isolated = settings;
    isolated.opaqueRectangle = true;
    isolated.renderMode = stroke::RenderMode::StrokeOnly;
    stroke::RenderStroke(source.Input(), output.Output(), isolated, tile.Input());
    Check(output.At(-1, 0) == tile.At(1, 0) && output.At(0, 0) == Image<float>::Pixel{},
          "Stroke Only failed to isolate a translucent texture with a host solid hint");

    settings.texture.transform[2] = 0.5;
    stroke::RenderStroke(source.Input(), output.Output(), settings, tile.Input());
    const auto pixel = output.At(-1, 0);
    Check(Near(pixel[0], 0.75f) && Near(pixel[1], 2.0f / 3.0f) && Near(pixel[3], 1.0f / 3.0f),
          "Texture bilinear interpolation did not preserve straight color across a translucent seam");

    stroke::RenderStroke(source.Input(), output.Output(), settings);
    Check(output.At(-1, 0)[0] == 0.0f && output.At(0, 0) == source.At(0, 0),
          "Unselected texture did not pass the source through");
}

void TestTextureTileModes()
{
    using Tiling = stroke::TextureTiling;
    stroke::TextureMapping mapping{{1, 0, 0, 0, 1, 0, 0, 0, 1}, 4, 4, Tiling::Repeat};
    const auto read = [](int x, int y) {
        return stroke::TextureSample{static_cast<float>(10 * y + x), 0.0f, 0.0f, 1.0f};
    };
    const auto sample = [&](Tiling mode, double x, double y) {
        mapping.tiling = mode;
        return stroke::texture::Sample(mapping, x, y, read).red;
    };

    Check(sample(static_cast<Tiling>(0), -4, 1) == sample(Tiling::Repeat, -4, 1),
          "Zero-valued tiling did not preserve the Repeat default");
    Check(sample(Tiling::Repeat, 4, 1) == 10.0f && sample(Tiling::Repeat, 4, 5) == 10.0f,
          "Repeat changed the original tile pitch");
    Check(sample(Tiling::CheckerFlipH, 4, 1) == 13.0f && sample(Tiling::CheckerFlipH, -4, 1) == 13.0f &&
          sample(Tiling::CheckerFlipH, 4, 5) == 10.0f,
          "Horizontal checker reflection or negative parity was wrong");
    Check(sample(Tiling::CheckerFlipV, 4, 1) == 20.0f && sample(Tiling::CheckerFlipV, 4, 5) == 10.0f,
          "Vertical checker reflection was wrong");
    Check(Near(sample(Tiling::CheckerFlipV, -1e-16, 0), 0.0f),
          "A subpixel coordinate immediately before zero selected the wrong reflected tile");
    Check(sample(Tiling::Unfold, 4, 1) == 13.0f && sample(Tiling::Unfold, 0, 5) == 20.0f &&
          sample(Tiling::Unfold, 4, 5) == 23.0f, "Unfold did not mirror both axes independently");
    Check(sample(Tiling::Checker180, 4, 1) == 23.0f && sample(Tiling::Checker180, 4, 5) == 10.0f,
          "Half-turn checker orientation was wrong");
    Check(sample(Tiling::CheckerFlip45, 4, 1) == 1.0f, "Diagonal checker reflection was wrong");
    Check(sample(Tiling::Checker90CCW, 4, 1) == 2.0f && sample(Tiling::Checker90CW, 4, 1) == 31.0f,
          "Quarter-turn checker orientations were swapped");
    Check(sample(Tiling::Rosette, 4, 1) == 31.0f && sample(Tiling::Rosette, 0, 5) == 2.0f &&
          sample(Tiling::Rosette, 4, 5) == 23.0f, "Rosette did not use a four-orientation group");

    const auto randomValue = sample(Tiling::Random, -8, 1);
    bool hasDifferentOrientation = false;
    for (int tile = -3; tile <= 3; ++tile) {
        hasDifferentOrientation |= sample(Tiling::Random, tile * 4, 1) != randomValue;
    }
    Check(hasDifferentOrientation && sample(Tiling::Random, -8, 1) == randomValue,
          "Random tiling did not vary geometrically or changed after sampling a different tile");

    mapping.height = 2;
    Check(sample(Tiling::Checker90CW, 2, 0) == 10.0f && sample(Tiling::Checker90CW, 4, 0) == 0.0f &&
          sample(Tiling::CheckerFlipH, 4, 0) == 3.0f,
          "Quarter-turn modes did not use the largest top-left square or axis mirrors cropped the tile");
    mapping.width = 2;
    mapping.height = 4;
    Check(sample(Tiling::Checker90CW, 2, 0) == 10.0f && sample(Tiling::CheckerFlipV, 2, 0) == 30.0f,
          "Square tiling or full-height reflection failed for a portrait texture");

    // An 8x6 texture sampled at half horizontal resolution retains its original 6x6 crop as 3x6 samples.
    mapping.width = 4;
    mapping.height = 6;
    mapping.squarePitchX = 3.0;
    mapping.squarePitchY = 6.0;
    Check(sample(Tiling::Repeat, 3, 5) == 53.0f && sample(Tiling::CheckerFlip45, 2, 5) == 52.0f &&
          sample(Tiling::CheckerFlip45, 6, 5) == 50.0f,
          "Anisotropic sampling changed the texture crop or repeat pitch");
    Check(Near(sample(Tiling::CheckerFlip45, 3, 2), 5.75f) &&
          Near(sample(Tiling::Checker90CW, 3, 2), 45.75f) &&
          Near(sample(Tiling::Checker90CCW, 3, 2), 6.25f),
          "Anisotropic tiling applied a diagonal or rotation in preview pixels instead of source pixels");

    mapping.squarePitchX = 3.5;
    Check(Near(sample(Tiling::CheckerFlip45, -2.95, 2), sample(Tiling::CheckerFlip45, 4.05, 2)) &&
          Near(sample(Tiling::CheckerFlip45, 4.05, 2), sample(Tiling::CheckerFlip45, 11.05, 2)),
          "Fractional texture periods changed phase or filtering from one checker pair to the next");

    mapping.width = 2;
    mapping.height = 1;
    mapping.tiling = Tiling::CheckerFlipH;
    const auto translucent = [](int x, int) {
        return x == 0 ? stroke::TextureSample{1.0f, 0.0f, 0.0f, 1.0f}
                      : stroke::TextureSample{0.0f, 0.0f, 1.0f, 0.5f};
    };
    const auto mirrorEdge = stroke::texture::Sample(mapping, 1.5, 0, translucent);
    Check(mirrorEdge.alpha == 0.5f && mirrorEdge.red == 0.0f && mirrorEdge.blue == 1.0f,
          "Bilinear sampling crossed a reflected seam on the wrong side of the tile");
    const auto crossing = stroke::texture::Sample(mapping, 1.5, 0.5, translucent);
    Check(Near(crossing.alpha, 0.75f) && Near(crossing.red, 2.0f / 3.0f) && Near(crossing.blue, 1.0f / 3.0f),
          "Double-seam filtering mixed straight RGB without weighting by texture alpha");
}

stroke::Settings OnePixelStroke()
{
    stroke::Settings settings;
    settings.width = 1.0f;
    settings.feather = 0.0f;
    return settings;
}

void TestCompositionAndBounds()
{
    Image<std::uint8_t> source(8, -5, 3, 1, 3);
    Image<std::uint8_t> output(7, -6, 5, 3, 4);
    source.At(8, -5) = {127, 0, 0, 255};
    source.At(9, -5) = {128, 0, 255, 0};
    source.At(10, -5) = {255, 255, 255, 255};
    std::fill(output.pixels.begin(), output.pixels.end(), Image<std::uint8_t>::Pixel{11, 11, 11, 11});

    auto settings = OnePixelStroke();
    settings.opacity = 0.5f;
    settings.solidColor = {1.0f, 0.0f, 0.0f};
    stroke::RenderStroke(source.Input(), output.Output(), settings);
    Check(output.At(7, -5) == Image<std::uint8_t>::Pixel{}, "Alpha below threshold generated stroke");
    Check(output.At(8, -5) == Image<std::uint8_t>::Pixel{191, 85, 0, 170}, "Incorrect straight alpha source-over");
    Check(output.At(9, -5) == Image<std::uint8_t>::Pixel{192, 85, 170, 0}, "Threshold equality failed");
    Check(output.At(10, -5) == source.At(10, -5), "Fully opaque source changed");
    Check(output.At(11, -5) == Image<std::uint8_t>::Pixel{128, 255, 0, 0}, "Stroke should extend past the source with straight RGB");
    Check(output.At(12, -6) == Image<std::uint8_t>::Pixel{11, 11, 11, 11}, "Wrote beyond destination width");
}

void TestStraightAlphaOnPartialPixels()
{
    Image<float> source(0, 0, 1, 1);
    Image<float> output(-1, 0, 3, 1);
    source.At(0, 0) = {0.51f, 0.0f, 1.0f, 0.0f};
    auto settings = OnePixelStroke();
    settings.opacity = 0.4f;
    settings.solidColor = {1.0f, 0.0f, 0.0f};
    stroke::RenderStroke(source.Input(), output.Output(), settings);
    Check(output.At(1, 0) == Image<float>::Pixel{0.4f, 1.0f, 0.0f, 0.0f},
          "A 40% red stroke should carry full straight red");
    const auto pixel = output.At(0, 0);
    Check(Near(pixel[0], 0.706f) && Near(pixel[0] * pixel[2], 0.51f) &&
          Near(pixel[0] * pixel[1], 0.196f),
          "Compositing onto black changed the partial source's green contribution");

    Image<std::uint8_t> hidden(0, 0, 2, 1);
    Image<std::uint8_t> hiddenOutput(0, 0, 2, 1);
    hidden.At(0, 0) = {255, 0, 255, 0};
    hidden.At(1, 0) = {0, 12, 37, 96};
    settings.opacity = 0.001f;
    stroke::RenderStroke(hidden.Input(), hiddenOutput.Output(), settings);
    Check(hiddenOutput.At(1, 0) == hidden.At(1, 0),
          "A stroke quantized to zero alpha erased hidden source RGB");
    settings.renderMode = stroke::RenderMode::StrokeOnly;
    stroke::RenderStroke(hidden.Input(), hiddenOutput.Output(), settings);
    Check(hiddenOutput.At(0, 0) == Image<std::uint8_t>::Pixel{} &&
          hiddenOutput.At(1, 0) == Image<std::uint8_t>::Pixel{},
          "A stroke quantized to zero alpha retained source or fill RGB");
}

void TestRenderModes()
{
    Image<float> source(3, -1, 3, 1);
    source.At(3, -1) = {1.0f, 0.0f, 1.0f, 0.0f};
    source.At(4, -1) = {0.75f, 0.4f, 0.2f, 1.0f};
    source.At(5, -1) = {0.0f, 0.9f, 0.3f, 0.1f};
    Image<float> texture(0, 0, 1, 1);
    texture.At(0, 0) = {0.5f, 1.2f, 0.0f, 0.5f};
    Image<float> finalView(0, -1, 9, 1, 2);
    auto only = finalView;
    auto settings = OnePixelStroke();
    Check(settings.renderMode == stroke::RenderMode::FinalView, "The default must keep the source visible");
    settings.opacity = 0.5f;
    settings.gradientStartOpacity = 0.25f;
    settings.gradientEndOpacity = 0.75f;
    settings.gradientEndPoint = {9.0, 0.0};
    settings.texture = {{1, 0, 0, 0, 1, 0, 0, 0, 1}, 1, 1};
    for (auto fill : {stroke::FillMode::Solid, stroke::FillMode::DistanceGradient,
                      stroke::FillMode::PointGradient, stroke::FillMode::SourceColor, stroke::FillMode::Texture}) {
        settings.fillMode = fill;
        settings.renderMode = stroke::RenderMode::FinalView;
        stroke::RenderStroke(source.Input(), finalView.Output(), settings, texture.Input());
        settings.renderMode = stroke::RenderMode::StrokeOnly;
        std::fill(only.pixels.begin(), only.pixels.end(), source.At(3, -1));
        stroke::RenderStroke(source.Input(), only.Output(), settings, texture.Input());
        Check(only.At(3, -1) == Image<float>::Pixel{} && only.At(0, -1) == Image<float>::Pixel{} &&
              only.At(9, -1) == source.At(3, -1), "Stroke Only failed to clear the image or wrote into padding");
        Check(only.At(2, -1) == finalView.At(2, -1) && only.At(2, -1)[0] > 0.0f,
              "Stroke Only changed the exterior stroke");
        const auto& src = source.At(4, -1);
        const auto& visible = only.At(4, -1);
        const auto& result = finalView.At(4, -1);
        Check(visible[0] > 0.0f && Near(visible[0] + src[0], result[0]), "Incorrect visible stroke alpha");
        for (int c = 1; c <= 3; ++c) {
            Check(Near(visible[c] * visible[0] + src[c] * src[0], result[c] * result[0]),
                  "Stroke Only included source color or premultiplied the fill twice");
        }
    }
    const auto checkEmpty = [&] {
        std::fill(only.pixels.begin(), only.pixels.end(), source.At(3, -1));
        stroke::RenderStroke(source.Input(), only.Output(), settings);
        for (int x = 0; x < only.width; ++x) {
            Check(only.At(x, -1) == Image<float>::Pixel{}, "A disabled stroke left pixels in Stroke Only");
        }
    };
    settings.fillMode = stroke::FillMode::Texture;
    checkEmpty();
    settings.fillMode = stroke::FillMode::DistanceGradient;
    settings.gradientStartOpacity = settings.gradientEndOpacity = 0.0f;
    checkEmpty();
    settings.fillMode = stroke::FillMode::Solid;
    settings.opacity = 0.0f;
    checkEmpty();
    settings.opacity = 1.0f;
    settings.width = 0.0f;
    checkEmpty();
}

void TestCornersFeatherAndPixelSize()
{
    Image<float> source(0, 0, 1, 1);
    Image<float> round(-3, -3, 7, 7);
    Image<float> square(-3, -3, 7, 7);
    Image<float> middle(-3, -3, 7, 7);
    source.At(0, 0) = {1.0f, 0.0f, 0.0f, 0.0f};

    auto settings = OnePixelStroke();
    stroke::RenderStroke(source.Input(), round.Output(), settings);
    settings.cornerRoundness = 0.0f;
    stroke::RenderStroke(source.Input(), square.Output(), settings);
    Check(Near(round.At(1, 1)[0], 0.7853981634f), "Rounded corner did not cover a quarter circle");
    Check(Near(square.At(1, 1)[0], 1.0f), "Square corner has different coverage from its edges");
    Check(round.At(2, 1)[0] == 0.0f && round.At(1, 2)[0] == 0.0f,
          "Rounded corner leaked a halo beyond the geometric radius");
    settings.cornerRoundness = 0.5f;
    stroke::RenderStroke(source.Input(), middle.Output(), settings);
    Check(Near(middle.At(1, 1)[0], 0.75f + 0.25f * 0.7853981634f),
          "Half-rounded corner did not cover its flat strips and circular arc");
    Check(middle.At(1, 0) == round.At(1, 0) && middle.At(0, 1) == square.At(0, 1),
          "Changing roundness changed the straight-edge width");

    settings.cornerRoundness = 0.0f;
    settings.width = 0.5f;
    stroke::RenderStroke(source.Input(), square.Output(), settings);
    Check(Near(square.At(1, 1)[0], 0.25f), "Subpixel square corner had the wrong area");

    settings.width = 1.0f;
    settings.cornerRoundness = 1.0f;
    settings.feather = 2.0f;
    stroke::RenderStroke(source.Input(), round.Output(), settings);
    Check(Near(round.At(3, 0)[0], 0.1875f), "Feather did not integrate over the final edge pixel");

    settings.feather = 0.0f;
    settings.pixelSizeX = 2.0f;
    stroke::RenderStroke(source.Input(), round.Output(), settings);
    Check(Near(round.At(1, 0)[0], 0.5f), "Horizontal scale was ignored");
    Check(Near(round.At(0, 1)[0], 1.0f), "Vertical scale was incorrect");
}

void TestObliqueMiter()
{
    Image<float> source(-36, -36, 73, 73);
    Image<float> output(-72, -72, 145, 145);
    for (int y = -32; y <= 32; ++y) {
        for (int x = -32; x <= 32; ++x) {
            const auto alpha = std::clamp((33.0f - std::abs(x) - std::abs(y)) * 0.5f, 0.0f, 1.0f);
            source.At(x, y) = {alpha, 1.0f, 0.0f, 0.0f};
        }
    }
    auto settings = OnePixelStroke();
    settings.contourCorners = true;
    settings.width = 20.0f;
    settings.opacity = 0.5f;
    settings.cornerRoundness = 0.0f;
    stroke::RenderStroke(source.Input(), output.Output(), settings);
    Check(Near(output.At(0, -58)[0], 0.5f) && output.At(0, -64)[0] == 0.0f,
          "Oblique sides did not meet at a bounded, sharp miter");
    Check(Near(output.At(29, -29)[0], 0.5f) && output.At(33, -33)[0] == 0.0f,
          "The miter changed diagonal stroke width or accumulated opacity");
    settings.cornerRoundness = 0.5f;
    stroke::RenderStroke(source.Input(), output.Output(), settings);
    Check(Near(output.At(0, -54)[0], 0.5f) && output.At(0, -58)[0] == 0.0f,
          "A half-round join did not shorten the tip with a tangent arc");
    settings.cornerRoundness = 1.0f;
    stroke::RenderStroke(source.Input(), output.Output(), settings);
    Check(output.At(0, -54)[0] == 0.0f, "A fully round join retained a miter tip");
}

void TestAcuteMiter()
{
    constexpr double degrees = 3.14159265358979323846 / 180.0;
    constexpr double direction = 25.0 * degrees;
    const auto axisX = std::cos(direction);
    const auto axisY = std::sin(direction);
    constexpr double width = 31.0;
    constexpr double maximumReach = 1280.0;
    constexpr int sourceWidth = 1000;
    constexpr int alphaSamples = 32;

    for (const auto angle : {3.25, 1.5}) {
        const auto halfAngle = angle * 0.5 * degrees;
        const auto lowerSlope = std::tan(direction - halfAngle);
        const auto upperSlope = std::tan(direction + halfAngle);
        const auto miterReach = width / std::sin(halfAngle);
        const auto reach = std::min(miterReach, maximumReach);
        // A different phase leaves a different pattern of partially covered pixels at the acute vertex.
        const auto phase = angle < 2.0 ? 0.25 : 0.0;
        const auto tipX = 0.5 + phase;
        const auto tipY = phase;
        Image<float> source(0, -1, sourceWidth, 570);
        Image<float> output(-1200, -575, 1204, 579);
        for (int x = 0; x < sourceWidth; ++x) {
            const auto firstRow = static_cast<int>(std::floor(tipY + lowerSlope * (x - tipX)));
            const auto lastRow = static_cast<int>(std::ceil(tipY + upperSlope * (x + 1.0 - tipX)));
            for (int y = firstRow; y < lastRow; ++y) {
                double alpha = 0.0;
                for (int sample = 0; sample < alphaSamples; ++sample) {
                    const auto dx = x + (sample + 0.5) / alphaSamples - tipX;
                    if (dx > 0.0) {
                        const auto lo = std::max(static_cast<double>(y), tipY + lowerSlope * dx);
                        const auto hi = std::min(y + 1.0, tipY + upperSlope * dx);
                        alpha += std::max(0.0, hi - lo);
                    }
                }
                source.At(x, y) = {static_cast<float>(alpha / alphaSamples), 1.0f, 0.0f, 0.0f};
            }
        }

        const auto sample = [&](double distance, double side) {
            const auto x = static_cast<int>(std::floor(tipX - axisX * distance - axisY * side));
            const auto y = static_cast<int>(std::floor(tipY - axisY * distance + axisX * side));
            return output.At(x, y)[0];
        };
        const auto checkTangents = [&](double distance) {
            const auto halfWidth = (width - distance * std::sin(halfAngle)) / std::cos(halfAngle);
            for (const auto sign : {-1.0, 1.0}) {
                Check(sample(distance, sign * (halfWidth - 3.0)) > 0.9f &&
                      sample(distance, sign * (halfWidth + 3.0)) < 0.01f,
                      "An acute miter bent away from a parallel offset of the source edge");
            }
        };

        auto settings = OnePixelStroke();
        settings.width = static_cast<float>(width);
        settings.contourCorners = true;
        settings.cornerRoundness = 0.0f;
        stroke::RenderStroke(source.Input(), output.Output(), settings);
        Check(sample(reach - 60.0, 0.0) > 0.9f && sample(reach + 15.0, 0.0) < 0.01f,
              "An acute miter did not reach its inside point or exceeded its expected tip");
        checkTangents(reach * 0.3);
        checkTangents(reach * 0.8);
        const auto padding = stroke::Padding(settings, 1.0f);
        Check(padding >= reach && padding <= maximumReach + 52.0,
              "Acute miter padding did not cover its bounded reach");
        const auto tipColumn = static_cast<int>(std::floor(tipX - axisX * reach));
        const auto tipRow = static_cast<int>(std::floor(tipY - axisY * reach));
        Image<float> cropped(tipColumn - 16, tipRow - 16, 33, 33, 2);
        stroke::RenderStroke(source.Input(), cropped.Output(), settings);
        for (int y = cropped.y; y < cropped.y + cropped.height; ++y) {
            for (int x = cropped.x; x < cropped.x + cropped.width; ++x) {
                Check(cropped.At(x, y) == output.At(x, y), "An acute miter changed when its tip rendered in a crop");
            }
        }

        settings.cornerRoundness = 0.5f;
        stroke::RenderStroke(source.Input(), output.Output(), settings);
        Check(sample(reach * 0.42, 0.0) > 0.9f && sample(reach * 0.6, 0.0) < 0.01f,
              "Rounding did not shorten an acute miter");
        checkTangents(reach * 0.34);

        settings.cornerRoundness = 1.0f;
        stroke::RenderStroke(source.Input(), output.Output(), settings);
        Check(sample(65.0, 0.0) < 0.01f, "A fully round acute vertex retained an extended tip");
    }
}

void TestNativeAndMagnifiedCoverage()
{
    Image<float> source(0, 0, 1, 1);
    Image<float> output(0, 0, 18, 1);
    source.At(0, 0) = {1.0f, 0.0f, 0.0f, 0.0f};
    auto settings = OnePixelStroke();
    settings.width = 15.0f;

    stroke::RenderStroke(source.Input(), output.Output(), settings);
    Check(output.At(15, 0)[0] == 1.0f && output.At(16, 0)[0] == 0.0f,
          "An integral composition-pixel width did not end on the pixel boundary");

    settings.pixelSizeX = settings.pixelSizeY = 57.0f;
    stroke::RenderStroke(source.Input(), output.Output(), settings);
    Check(Near(output.At(1, 0)[0], 15.0f / 57.0f) && output.At(2, 0)[0] == 0.0f,
          "Magnified raster stroke did not conserve its fractional source-pixel coverage");

    settings.feather = 1.0f;
    stroke::RenderStroke(source.Input(), output.Output(), settings);
    Check(output.At(1, 0)[0] > 15.0f / 57.0f && output.At(1, 0)[0] < 16.0f / 57.0f,
          "Subpixel feather either disappeared or exceeded its geometric support");
}

void TestSharpenedSourceAlpha()
{
    Image<float> source(-26, 3, 80, 1);
    Image<float> normal(-110, 3, 160, 1);
    Image<float> sharpened(normal.x, normal.y, normal.width, normal.height);
    for (int x = source.x; x < source.x + source.width; ++x) {
        const auto alpha = std::clamp(0.5f + static_cast<float>(x) / 50.0f, 0.0f, 1.0f);
        source.At(x, 3) = {alpha, 1.0f, 0.0f, 0.0f};
    }

    auto settings = OnePixelStroke();
    settings.width = 100.0f;
    settings.feather = 1.0f;
    stroke::RenderStroke(source.Input(), normal.Output(), settings);
    settings.sharpenSourceAlpha = true;
    stroke::RenderStroke(source.Input(), sharpened.Output(), settings);

    const auto edge = [](const Image<float>& image, float level) {
        auto first = image.x + image.width;
        auto last = image.x - 1;
        for (int x = image.x; x < image.x + image.width; ++x) {
            const auto& pixel = image.At(x, 3);
            if (pixel[0] * pixel[2] >= level) {
                first = std::min(first, x);
                last = x;
            }
        }
        return std::array<int, 2>{first, last};
    };
    const auto original10 = edge(normal, 0.1f);
    const auto original90 = edge(normal, 0.9f);
    const auto sharpened10 = edge(sharpened, 0.1f);
    const auto sharpened50 = edge(sharpened, 0.5f);
    const auto sharpened90 = edge(sharpened, 0.9f);
    Check(original10[1] - original90[1] == 40, "Default source alpha ramp was altered");
    Check(sharpened90[0] - sharpened10[0] == 1, "Source sharpening changed the outer feather");
    Check(sharpened10[1] - sharpened90[1] == 1, "Source sharpening did not restore the inner edge");
    Check(sharpened50[1] - sharpened50[0] == 100, "Source sharpening changed the visual stroke width");

    // The red source contributes no green, so premultiplied green isolates the visible white stroke.
    settings.renderMode = stroke::RenderMode::StrokeOnly;
    stroke::RenderStroke(source.Input(), normal.Output(), settings);
    for (int x = normal.x; x < normal.x + normal.width; ++x) {
        Check(Near(normal.At(x, 3)[0], sharpened.At(x, 3)[0] * sharpened.At(x, 3)[2]),
              "Stroke Only did not use the sharpened source alpha");
    }
    settings.renderMode = stroke::RenderMode::FinalView;

    // The pass also reconstructs pixels beyond the stroke's active seed range.
    settings.width = 1.0f;
    stroke::RenderStroke(source.Input(), sharpened.Output(), settings);
    Check(sharpened.At(-16, 3) == Image<float>::Pixel{0.0f, 1.0f, 0.0f, 0.0f},
          "No-coverage alpha reconstruction changed source RGB or left a broad halo");
    const auto pad = stroke::Padding(settings, settings.pixelSizeX);
    Check(pad >= 1, "Source sharpening requires at least a one-pixel checkout margin");
    Image<float> tile(-17, 3, 11, 1);
    stroke::RenderStroke(source.Input(tile.x - pad, 3, tile.x + tile.width + pad, 4),
                         tile.Output(), settings);
    for (int x = tile.x; x < tile.x + tile.width; ++x) {
        Check(sharpened.At(x, 3) == tile.At(x, 3), "Source alpha reconstruction differed at a tile edge");
    }

    Image<float> native(0, 3, 7, 1);
    Image<float> nativeDefault(0, 3, 7, 1);
    Image<float> nativeSharpened(0, 3, 7, 1);
    const float inputAlpha[] = {0.0f, 0.5f, 1.0f, 0.75f, 0.75f, 0.75f, 0.75f};
    for (int x = 0; x < native.width; ++x) {
        native.At(x, 3) = {inputAlpha[x], 1.25f, 0.0f, -0.3f};
    }
    stroke::RenderStroke(native.Input(), nativeSharpened.Output(), settings);
    settings.sharpenSourceAlpha = false;
    stroke::RenderStroke(native.Input(), nativeDefault.Output(), settings);
    Check(nativeSharpened.pixels == nativeDefault.pixels, "Sharpening changed native or flat-alpha input");

    settings.sharpenSourceAlpha = true;
    settings.width = 0.0f;
    stroke::RenderStroke(source.Input(), sharpened.Output(), settings);
    Check(sharpened.At(-16, 3) == source.At(-16, 3), "Zero width did not bypass source sharpening");
    settings.width = 100.0f;
    settings.opacity = 0.0f;
    stroke::RenderStroke(source.Input(), sharpened.Output(), settings);
    Check(sharpened.At(-16, 3) == source.At(-16, 3), "Zero opacity did not bypass source sharpening");
}

void TestGradientAndSourceColor()
{
    Image<float> source(2, 5, 1, 1);
    Image<float> output(1, 5, 7, 1);
    source.At(2, 5) = {0.75f, 1.5f, -0.375f, 0.0f};
    auto settings = OnePixelStroke();
    settings.width = 4.0f;
    settings.gradientStart = {1.0f, 0.0f, 0.0f};
    settings.gradientEnd = {0.0f, 0.0f, 1.0f};
    settings.gradientStartPoint = {-17.0, 99.0};
    settings.gradientEndPoint = {8.25, -12.0};

    settings.fillMode = stroke::FillMode::DistanceGradient;
    stroke::RenderStroke(source.Input(), output.Output(), settings);
    Check(output.At(3, 5) == Image<float>::Pixel{1.0f, 0.875f, 0.0f, 0.125f},
          "Distance gradient was nonlinear or used the point controls");

    settings.feather = 2.0f;
    stroke::RenderStroke(source.Input(), output.Output(), settings);
    const auto featherAlpha = output.At(7, 5)[0];
    Check(featherAlpha > 0.0f && featherAlpha < 1.0f, "Regression sample did not reach the distance feather");

    settings.opacity = 0.5f;
    settings.gradientStartOpacity = 0.25f;
    settings.gradientEndOpacity = 0.75f;
    stroke::RenderStroke(source.Input(), output.Output(), settings);
    Check(output.At(3, 5) == Image<float>::Pixel{0.15625f, 0.875f, 0.0f, 0.125f} &&
          output.At(4, 5) == Image<float>::Pixel{0.21875f, 0.625f, 0.0f, 0.375f},
          "Distance stops did not use the color fraction and overall stroke opacity");
    Check(Near(output.At(7, 5)[0], featherAlpha * 0.375f),
          "Distance opacity did not hold the end stop throughout the feather");

    settings.opacity = 1.0f;
    settings.feather = 0.0f;
    settings.gradientStartOpacity = 0.0f;
    settings.gradientEndOpacity = 0.0f;
    stroke::RenderStroke(source.Input(), output.Output(), settings);
    Check(output.At(2, 5) == source.At(2, 5) && output.At(3, 5) == Image<float>::Pixel{},
          "Zero distance stops did not preserve the source and suppress the stroke");

    settings.fillMode = stroke::FillMode::SourceColor;
    stroke::RenderStroke(source.Input(), output.Output(), settings);
    Check(output.At(3, 5) == Image<float>::Pixel{1.0f, 1.5f, -0.375f, 0.0f}, "Straight HDR source color was altered");

    Image<std::uint16_t> source16(0, 0, 1, 1);
    Image<std::uint16_t> output16(0, 0, 3, 1);
    source16.At(0, 0) = {24576, 12288, 24576, 0};
    stroke::RenderStroke(source16.Input(), output16.Output(), settings);
    Check(output16.At(1, 0) == Image<std::uint16_t>::Pixel{32768, 12288, 24576, 0}, "16 bpc straight source color was altered");
    settings.renderMode = stroke::RenderMode::StrokeOnly;
    stroke::RenderStroke(source16.Input(), output16.Output(), settings);
    Check(output16.At(0, 0) == Image<std::uint16_t>::Pixel{8192, 12288, 24576, 0},
          "16 bpc Stroke Only changed the source-color fill or its visible alpha");
}

void TestPointGradient()
{
    Image<float> source(7, -4, 4, 2);
    Image<float> output(5, -8, 11, 9);
    source.At(8, -4) = {0.25f, 0.0f, 1.0f, 0.0f};
    source.At(10, -4) = {1.0f, 0.0f, 0.0f, 0.0f};
    auto settings = OnePixelStroke();
    settings.fillMode = stroke::FillMode::PointGradient;
    settings.width = 16.0f;
    settings.opacity = 0.5f;
    settings.gradientStart = {1.0f, 0.0f, 0.0f};
    settings.gradientEnd = {0.0f, 0.0f, 1.0f};
    settings.gradientStartPoint = {8.5, -3.5};
    settings.gradientEndPoint = {12.5, -3.5};
    settings.gradientStartOpacity = 0.2f;
    settings.gradientEndOpacity = 1.0f;

    const auto checkStroke = [&](int x, int y, float alpha, float red, float blue, const char* message) {
        const auto pixel = output.At(x, y);
        Check(Near(pixel[0], alpha) && Near(pixel[1], red) && Near(pixel[2], 0.0f) && Near(pixel[3], blue), message);
    };
    stroke::RenderStroke(source.Input(), output.Output(), settings);
    checkStroke(6, -4, 0.1f, 1.0f, 0.0f, "Point gradient did not clamp before the start point");
    checkStroke(9, -4, 0.2f, 0.75f, 0.25f, "Point gradient did not use the pixel center and interpolate opacity");
    checkStroke(10, -3, 0.3f, 0.5f, 0.5f, "Point gradient did not preserve a horizontal gradient across rows");
    checkStroke(14, -4, 0.5f, 0.0f, 1.0f, "Point gradient did not clamp past the end point outside the input world");
    const auto covered = output.At(8, -4);
    Check(Near(covered[0], 0.325f) && Near(covered[0] * covered[1], 0.075f) &&
          Near(covered[0] * covered[2], 0.25f), "Point opacity was not applied before straight-alpha compositing");

    std::swap(settings.gradientStartPoint, settings.gradientEndPoint);
    stroke::RenderStroke(source.Input(), output.Output(), settings);
    checkStroke(9, -4, 0.4f, 0.25f, 0.75f, "Reversing the points did not reverse the gradient");

    std::swap(settings.gradientStartPoint, settings.gradientEndPoint);
    settings.width = 0.5f;
    stroke::RenderStroke(source.Input(), output.Output(), settings);
    checkStroke(11, -4, 0.2f, 0.25f, 0.75f, "Point opacity ignored fractional stroke coverage");

    settings.width = 16.0f;
    settings.gradientEndPoint = {12.5, 0.5};
    settings.gradientPixelSizeX = 2.0;
    settings.pixelSizeX = 3.0f;
    settings.pixelSizeY = 0.5f;
    stroke::RenderStroke(source.Input(), output.Output(), settings);
    checkStroke(12, -4, 0.42f, 0.2f, 0.8f, "Diagonal point gradient projection used the stroke scale or ignored anisotropy");

    settings.gradientEndPoint = settings.gradientStartPoint;
    stroke::RenderStroke(source.Input(), output.Output(), settings);
    checkStroke(12, -4, 0.1f, 1.0f, 0.0f, "Coincident points did not keep the start stop");
}

void TestLayerSpacePointGradient()
{
    Image<float> source(0, 0, 1, 1);
    Image<float> output(-2, -2, 16, 16);
    source.At(0, 0) = {1.0f, 1.0f, 1.0f, 1.0f};
    auto settings = OnePixelStroke();
    settings.fillMode = stroke::FillMode::PointGradient;
    settings.width = 16.0f;
    settings.gradientStart = {1.0f, 0.0f, 0.0f};
    settings.gradientEnd = {0.0f, 0.0f, 1.0f};
    settings.gradientEndPoint = {10.0, 10.0};
    settings.gradientStartOpacity = 0.25f;
    settings.gradientEndOpacity = 0.75f;
    settings.gradientPixelSizeX = 2.0;
    settings.gradientTransform = {0.0, 0.5, 0.25, -2.0, 0.0, 9.0, 0.0, 0.25, 0.125};
    stroke::RenderStroke(source.Input(), output.Output(), settings);

    const auto checkStroke = [&](int x, int y, float fraction) {
        const auto pixel = output.At(x, y);
        Check(Near(pixel[0], 0.25f + fraction * 0.5f) && Near(pixel[1], 1.0f - fraction) &&
              Near(pixel[2], 0.0f) && Near(pixel[3], fraction),
              "Point gradient did not sample color and opacity in projected layer coordinates");
    };
    // Inverse-transform pixel centers into layer positions (2, 4), (2, 0), and (2, 2).
    // With horizontal PAR 2, projection onto (10, 10) is (4x + y) / 50.
    checkStroke(2, 3, 0.24f);
    checkStroke(4, 3, 0.16f);
    checkStroke(2, 7, 0.20f);
}

void TestPassThroughAndEmpty()
{
    Image<std::uint8_t> source(-8, 3, 2, 1);
    Image<std::uint8_t> output(-9, 3, 4, 1);
    source.At(-8, 3) = {0, 22, 71, 13};
    source.At(-7, 3) = {255, 12, 94, 35};

    auto settings = OnePixelStroke();
    settings.width = 0.0f;
    settings.feather = 100.0f;
    stroke::RenderStroke(source.Input(), output.Output(), settings);
    Check(output.At(-8, 3) == source.At(-8, 3) && output.At(-7, 3) == source.At(-7, 3), "Zero width did not preserve original pixel words");
    Check(output.At(-9, 3) == Image<std::uint8_t>::Pixel{} && output.At(-6, 3) == Image<std::uint8_t>::Pixel{}, "Disabled stroke generated exterior pixels");
    Check(stroke::Padding(settings, 1.0f) == 0, "Disabled stroke requested padding");

    settings.width = 1.0f;
    settings.opacity = 0.0f;
    stroke::RenderStroke(source.Input(), output.Output(), settings);
    Check(output.At(-8, 3) == source.At(-8, 3) && output.At(-7, 3) == source.At(-7, 3), "Zero opacity did not preserve original pixels");

    settings.opacity = 1.0f;
    settings.alphaThreshold = 0.0f;
    source.At(-7, 3)[0] = 0;
    stroke::RenderStroke(source.Input(), output.Output(), settings);
    Check(output.At(-8, 3) == source.At(-8, 3) && output.At(-6, 3) == Image<std::uint8_t>::Pixel{}, "Transparent colors generated stroke");

    stroke::RenderStroke({}, output.Output(), settings);
    Check(std::all_of(output.pixels.begin(), output.pixels.end(), [](const auto& pixel) { return pixel == Image<std::uint8_t>::Pixel{}; }), "Absent source left stale output pixels");
}

void TestNearestSeeds()
{
    std::minstd_rand random(5371);
    Image<float> source(-9, 15, 9, 7, 2);
    Image<float> output(-12, 13, 15, 11, 3);
    auto settings = OnePixelStroke();
    settings.width = 100.0f;
    settings.fillMode = stroke::FillMode::SourceColor;
    settings.opacity = 0.65f;
    using stroke::coverage::CornerProfile;
    for (const float roundness : {0.0f, 0.17f, 0.5f, 0.93f, 1.0f}) {
        settings.cornerRoundness = roundness;
        for (int attempt = 0; attempt < 30; ++attempt) {
            settings.pixelSizeX = 0.3f + static_cast<float>(attempt % 7) * 0.4f;
            settings.pixelSizeY = 0.5f + static_cast<float>(attempt % 5) * 0.5f;
            for (int y = source.y; y < source.y + source.height; ++y) {
                for (int x = source.x; x < source.x + source.width; ++x) {
                    const auto color = static_cast<float>(1 + source.Index(x, y)) / 100.0f;
                    source.At(x, y) = random() % 5 == 0 ? Image<float>::Pixel{1.0f, color, 0.0f, 0.0f} : Image<float>::Pixel{};
                }
            }
            source.At(source.x, source.y) = {1.0f, 0.01f, 0.0f, 0.0f};

            stroke::RenderStroke(source.Input(), output.Output(), settings);
            for (int y = output.y; y < output.y + output.height; ++y) {
                for (int x = output.x; x < output.x + output.width; ++x) {
                    auto bestCost = std::numeric_limits<double>::infinity();
                    auto bestHorizontal = bestCost;
                    auto bestRow = std::numeric_limits<int>::max();
                    float color = 0.0f;
                    for (int sy = source.y; sy < source.y + source.height; ++sy) {
                        for (int sx = source.x; sx < source.x + source.width; ++sx) {
                            if (source.At(sx, sy)[0] == 0.0f) {
                                continue;
                            }
                            const auto dx = std::abs(x - sx) * static_cast<double>(settings.pixelSizeX);
                            const auto dy = std::abs(y - sy) * static_cast<double>(settings.pixelSizeY);
                            const auto cost = roundness == 0.0f ? std::max(dx, dy)
                                : roundness == 1.0f ? dx * dx + dy * dy
                                : stroke::coverage::EdgeDistance<CornerProfile::RoundedSquare>(dx, dy, roundness);
                            if (cost < bestCost || (cost == bestCost && sy == bestRow && dx < bestHorizontal)) {
                                bestCost = cost;
                                bestHorizontal = dx;
                                bestRow = sy;
                                color = source.At(sx, sy)[1];
                            }
                        }
                    }
                    const auto expectedAlpha = bestCost == 0.0 ? 1.0f : settings.opacity;
                    const auto pixel = output.At(x, y);
                    Check(Near(pixel[0], expectedAlpha) && Near(pixel[1], color), "Distance transform disagreed with nearest-seed reference");
                }
            }
        }
    }
}

void TestTiledRendering()
{
    std::minstd_rand random(127);
    Image<float> source(13, -15, 31, 27, 3);
    Image<float> full(9, -19, 39, 35, 6);
    Image<float> tiled(full.x, full.y, full.width, full.height, 9);
    for (auto& pixel : source.pixels) {
        if (random() % 7 == 0) {
            const auto alpha = 0.4f + static_cast<float>(random() % 60) * 0.01f;
            const auto channel = static_cast<float>(random() % 100) * 0.01f;
            pixel = {alpha, channel, 1.0f, 0.0f};
        }
    }

    stroke::Settings settings;
    settings.width = 2.3f;
    settings.feather = 1.7f;
    settings.pixelSizeX = 0.9f;
    settings.pixelSizeY = 1.3f;
    settings.gradientStartPoint = {10.5, -14.25};
    settings.gradientEndPoint = {44.5, 9.75};
    settings.gradientStartOpacity = 0.2f;
    settings.gradientEndOpacity = 0.8f;
    settings.gradientPixelSizeY = 2.0;
    const auto padX = stroke::Padding(settings, settings.pixelSizeX);
    const auto padY = stroke::Padding(settings, settings.pixelSizeY);
    for (const auto& [mode, roundness] : {std::pair{stroke::FillMode::SourceColor, 0.0f},
                                         std::pair{stroke::FillMode::SourceColor, 0.53f},
                                         std::pair{stroke::FillMode::SourceColor, 1.0f},
                                         std::pair{stroke::FillMode::PointGradient, 0.0f},
                                         std::pair{stroke::FillMode::PointGradient, 0.53f},
                                         std::pair{stroke::FillMode::PointGradient, 1.0f}}) {
        settings.fillMode = mode;
        settings.cornerRoundness = roundness;
        stroke::RenderStroke(source.Input(), full.Output(), settings);
        for (int y = tiled.y; y < tiled.y + tiled.height; y += 4) {
            for (int x = tiled.x; x < tiled.x + tiled.width; x += 3) {
                const auto right = std::min(tiled.x + tiled.width, x + 3);
                const auto bottom = std::min(tiled.y + tiled.height, y + 4);
                const auto sourceLeft = std::max(source.x, x - padX);
                const auto sourceTop = std::max(source.y, y - padY);
                const auto sourceRight = std::min(source.x + source.width, right + padX);
                const auto sourceBottom = std::min(source.y + source.height, bottom + padY);
                auto input = stroke::ConstImageView{nullptr, 0, 0, 0, 0, 0, source.Format()};
                if (sourceLeft < sourceRight && sourceTop < sourceBottom) {
                    input = source.Input(sourceLeft, sourceTop, sourceRight, sourceBottom);
                }
                stroke::RenderStroke(input, tiled.Output(x, y, right, bottom), settings);
            }
        }
        for (int y = full.y; y < full.y + full.height; ++y) {
            for (int x = full.x; x < full.x + full.width; ++x) {
                Check(full.At(x, y) == tiled.At(x, y), "Tiled checkout produced a visible seam");
            }
        }
    }
}

void TestRectangleProfiles()
{
    Image<float> source(-8, -9, 144, 48, 5);
    for (int y = -3; y < 22; ++y) {
        for (int x = 1; x < 32; ++x) {
            source.At(x, y) = {1.0f, x / 32.0f, (y + 4) / 26.0f, 0.0f};
        }
    }
    // A remote, separate contour forces the general renderer without
    // influencing the nearest seed or the visible joins in this tile.
    auto reference = source;
    reference.At(119, 7)[0] = 1.0f;
    Image<float> actual(-14, -16, 60, 54, 3);
    auto expected = actual;
    stroke::Settings settings;
    settings.contourCorners = true;
    settings.width = 8.75f;
    settings.feather = 1.4f;
    settings.opacity = 0.63f;
    settings.gradientStartOpacity = 0.24f;
    settings.gradientEndOpacity = 0.81f;
    for (const auto mode : {stroke::FillMode::SourceColor, stroke::FillMode::DistanceGradient,
                            stroke::FillMode::Solid}) {
        settings.fillMode = mode;
        for (const auto roundness : {0.0f, 0.17f, 0.4f, 0.5f, 0.99f, 1.0f}) {
            settings.cornerRoundness = roundness;
            for (const auto scale : {0.75f, 1.0f, 1.333f}) {
                settings.pixelSizeY = scale;
                stroke::RenderStroke(reference.Input(), expected.Output(), settings);
                stroke::RenderStroke(source.Input(), actual.Output(), settings);
                Check(actual.pixels == expected.pixels, "Rectangular stroke differs from a general contour");
                settings.opaqueRectangle = true;
                stroke::RenderStroke(source.Input(1, -3, 32, 22), actual.Output(), settings);
                Check(actual.pixels == expected.pixels, "Host solid hint changed the stroke");
                settings.opaqueRectangle = false;
            }
        }
    }
    settings.cornerRoundness = 0.0f;
    for (const auto alpha : {0.0f, 0.25f}) {
        source.At(12, 14)[0] = alpha;
        stroke::RenderStroke(source.Input(), actual.Output(), settings);
        Check(actual.At(12, 14)[0] > alpha, "Rectangular optimization missed a one-pixel hole");
    }
}

void TestContourAlphaReaders()
{
    using namespace stroke::miter;
    constexpr int left = -21, top = -14, width = 37, height = 29, pitch = 41;
    using Bits = std::array<std::uint8_t, width>;
    struct Row { int left, right; };
    struct Gap { int firstEnd, lastStart; };
    Row rows[height]{};
    Gap gaps[height]{};
    float pixels[height * pitch]{};
    for (int y = 2; y < height - 2; ++y) {
        rows[y] = {2, 35};
        gaps[y] = (y >= 9 && y < 20) ? Gap{9, 26} : Gap{35, 2};
        for (int x = 2; x < 35; ++x) {
            pixels[y * pitch + x] = (y < 9 || y >= 20 || x < 9 || x >= 26) ? 1.f : 0.f;
        }
    }
    // Row zero holds fractional probes outside the binary contour bounds.
    for (const int x : {4, 19, 34}) pixels[x] = 0.5f;
    pixels[5] = 128.f / 255.f;
    const auto scalar = [&](std::int64_t x, std::int64_t y) { return pixels[(y - top) * pitch + x - left]; };
    const PlaneAlphaReader plane{pixels, left, top, pitch};
    const RunAlphaReader<Row, Gap> runs{rows, gaps, left, top};
    for (const double threshold : {0.0, 0.5, std::nextafter(0.5, 1.0), 128.0 / 255, 1.0}) {
        const auto trace = [&](auto read) {
            std::vector<Fillet> inner;
            const auto outer = FindJoins(left, top + 1, left + width, top + height, 1, 1, threshold, 8, read, &inner);
            Check(outer.size() == 4 && inner.size() == 4, "Missing corners on the perforated rectangle");
            std::vector<std::array<double, 4>> corners;
            for (const auto& c : outer) corners.push_back({c.vertex.x, c.vertex.y, c.axis.x, c.axis.y});
            for (const auto& c : inner) corners.push_back({c.vertex.x, c.vertex.y, c.axis.x, c.axis.y});
            return corners;
        };
        const auto reference = trace(scalar);
        Check(trace(plane) == reference && trace(runs) == reference, "Alpha readers traced different corners");

        // Crop through both runs and the gap. Test a narrow row and a partial SIMD tail.
        for (const int count : {7, 17, 33}) {
            const auto classify = [&](auto read, int row) {
                Bits bits{};
                detail::ClassifyRow(bits.data(), count, left + 3, top + row, threshold, read);
                return bits;
            };
            Check(classify(runs, 10) == classify(scalar, 10), "Run clipping changed the binary row");
            Check(classify(plane, 0) == classify(scalar, 0), "Plane threshold changed a fractional sample");
        }
    }
}

void TestConcaveRoundness()
{
    Image<float> source(-9, -7, 159, 114, 3);
    Image<float> before(-27, -27, 196, 152, 2);
    auto after = before;
    const Image<float>::Pixel red{1.0f, 1.0f, 0.0f, 0.0f};
    for (int y = -7; y < 107; ++y) {
        for (int x = -9; x < 150; ++x) {
            const bool hole = x >= 16 && x < 112 && y >= 15 && y < 83;
            if (!hole) {
                source.At(x, y) = red;
            }
        }
    }
    stroke::Settings settings;
    settings.width = 12;
    settings.feather = 0;
    settings.contourCorners = true;
    Check(settings.concaveRoundness == 0, "Existing projects should retain unrounded holes");
    for (const float outer : {0.f, 0.5f, 1.f}) {
        settings.cornerRoundness = outer;
        settings.concaveRoundness = 0;
        stroke::RenderStroke(source.Input(), before.Output(), settings);
        Check(before.At(30, 29)[0] == 0, "Zero concave rounding modified the hole");
        for (const float inner : {0.25f, 0.5f, 1.f}) {
            settings.concaveRoundness = inner;
            stroke::RenderStroke(source.Input(), after.Output(), settings);
            const auto radius = settings.width * inner;
            const auto expected = settings.width + radius * (1.0 - std::sqrt(0.5));
            for (const int dx : {0, 1}) {
                for (const int dy : {0, 1}) {
                    for (int i = 0; i < 25; ++i) {
                        const auto a = after.At(dx ? 111 - i : 16 + i, dy ? 82 - i : 15 + i)[0];
                        if (i + 1 < expected) Check(a == 1, "Missing inner arc");
                        if (i > expected) Check(a == 0, "Excessive inner arc");
                    }
                }
            }
            for (int y = before.y; y < before.y + before.height; ++y) {
                for (int x = before.x; x < before.x + before.width; ++x) {
                    if (x < 16 || x >= 112 || y < 15 || y >= 83 || (x >= 48 && x < 80)) {
                        Check(after.At(x,y) == before.At(x,y), "Inner rounding affected source, exterior or straight spans");
                    }
                }
            }
        }
        // A value saved above 100% by a preview build must render as 100%.
        settings.concaveRoundness = 1.5f;
        stroke::RenderStroke(source.Input(), before.Output(), settings);
        Check(before.pixels == after.pixels, "Concave roundness exceeded the 100% limit");
    }
    settings.concaveRoundness = 1.0f;
    settings.fillMode = stroke::FillMode::DistanceGradient;
    settings.gradientEndOpacity = 0.25f;
    stroke::RenderStroke(source.Input(), after.Output(), settings);
    const auto& arc = after.At(29, 28);
    Check(arc[1] > 0.05f && arc[1] < 0.25f && Near(arc[0], 0.25f + arc[1] * 0.75f),
          "Distance gradient failed to follow the inner arc");
    settings.fillMode = stroke::FillMode::SourceColor;
    settings.feather = 1.2f;
    stroke::RenderStroke(source.Input(), after.Output(), settings);
    Check(after.At(30, 29) == red, "Inner arc did not use source color");
    auto tiled = before;
    for (int x = tiled.x; x < tiled.x + tiled.width; x += 17) {
        stroke::RenderStroke(source.Input(), tiled.Output(x, tiled.y, std::min(x + 17, tiled.x + tiled.width),
                                                         tiled.y + tiled.height), settings);
    }
    Check(tiled.pixels == after.pixels, "An inner join changed across output tile boundaries");
    settings.renderMode = stroke::RenderMode::StrokeOnly;
    stroke::RenderStroke(source.Input(), tiled.Output(), settings);
    Check(tiled.At(30, 29) == red && tiled.At(0, 0) == Image<float>::Pixel{},
          "Stroke Only lost the inner join or retained the opaque interior");
    settings.renderMode = stroke::RenderMode::FinalView;

    // Leave a 2-pixel opening after subtracting the two straight strokes.
    for (int y = 41; y < 83; ++y) {
        for (int x = 16; x < 112; ++x) source.At(x, y) = red;
    }
    settings.feather = 0;
    settings.concaveRoundness = 1.0f;
    stroke::RenderStroke(source.Input(), after.Output(), settings);
    Check(after.At(64, 27)[0] == 0 && after.At(64, 28)[0] == 0, "Narrow hole was filled");
}

void TestTiltedConcaveRoundness()
{
    Image<float> source(0, 0, 374, 237, 7);
    Image<float> before(0, 0, source.width, source.height);
    auto after = before;
    const auto local = [](int x, int y) {
        return std::pair{(x - 187) * 0.84f + (y - 116) * 0.542f,
                         (y - 116) * 0.84f - (x - 187) * 0.542f};
    };
    for (int y = 8; y < source.height - 8; ++y) {
        for (int x = 8; x < source.width - 8; ++x) {
            const auto [u, v] = local(x, y);
            const float distance = std::max(std::abs(u) - 51.5f, std::abs(v) - 63.25f);
            source.At(x, y) = {std::clamp(distance, 0.f, 1.f), 1.f, 0.f, 0.f};
        }
    }
    stroke::Settings settings;
    settings.width = 19;
    settings.feather = 1;
    settings.contourCorners = true;
    for (const float outer : {0.f, 0.5f, 1.f}) {
        settings.cornerRoundness = outer;
        settings.concaveRoundness = 0;
        stroke::RenderStroke(source.Input(), before.Output(), settings);
        settings.concaveRoundness = 0.5f;
        stroke::RenderStroke(source.Input(), after.Output(), settings);
        // A square profile reaches farther along diagonal normals. An arc
        // placed at the circular offset can be completely hidden by the stroke.
        std::array<double, 4> added{};
        for (int y = 0; y < source.height; ++y) {
            for (int x = 0; x < source.width; ++x) {
                const auto [u, v] = local(x, y);
                if (std::abs(u) > 51.5f || std::abs(v) > 63.25f ||
                    std::abs(u) < 10.f || std::abs(v) < 10.f) {
                    Check(before.At(x, y) == after.At(x, y), "Tilted fillet changed a straight edge or exterior");
                }
                const float delta = after.At(x, y)[0] - before.At(x, y)[0];
                Check(delta >= 0, "Tilted fillet cut into the stroke");
                added[(u > 0 ? 1 : 0) + (v > 0 ? 2 : 0)] += delta;
            }
        }
        for (const auto area : added) {
            Check(area > 5, "Missing arc in a tilted hole");
        }
    }
}

void TestDistanceFieldBandBoundary()
{
    Image<std::uint8_t> source(0, 0, 2100, 1040);
    Image<std::uint8_t> full(0, 0, 2100, 1040);
    Image<std::uint8_t> slice(1990, 0, 80, 1040, 1);
    // Keep all rows active so the 2 Mi-cell scratch limit still splits the
    // output near x=2016 after empty-row compaction.
    for (int y = 0; y < source.height; ++y) {
        source.At(2005 + y % 37, y) = {255, 220, 0, 0};
        source.At(2010 + y % 71, y) = {255, 0, 255, 0};
    }
    auto settings = OnePixelStroke();
    settings.width = 5;
    settings.feather = 2;
    settings.fillMode = stroke::FillMode::SourceColor;
    const auto padding = stroke::Padding(settings, 1.0f);
    stroke::RenderStroke(source.Input(), full.Output(), settings);
    stroke::RenderStroke(source.Input(slice.x - padding, 0, slice.x + slice.width + padding,
                                       source.height), slice.Output(), settings);
    for (int y = 0; y < slice.height; ++y) {
        for (int x = slice.x; x < slice.x + slice.width; ++x) {
            Check(slice.At(x, y) == full.At(x, y), "Bounded distance storage introduced a band seam");
        }
    }
}

}  // namespace

int main()
{
    try {
        TestCompositionAndBounds();
        TestSubpixelContour();
        TestLayerTexture();
        TestTextureTileModes();
        TestStraightAlphaOnPartialPixels();
        TestRenderModes();
        TestCornersFeatherAndPixelSize();
        TestObliqueMiter();
        TestAcuteMiter();
        TestNativeAndMagnifiedCoverage();
        TestSharpenedSourceAlpha();
        TestGradientAndSourceColor();
        TestPointGradient();
        TestLayerSpacePointGradient();
        TestPassThroughAndEmpty();
        TestNearestSeeds();
        TestTiledRendering();
        TestRectangleProfiles();
        TestContourAlphaReaders();
        TestConcaveRoundness();
        TestTiltedConcaveRoundness();
        TestDistanceFieldBandBoundary();
        std::cout << "All stroke render tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
