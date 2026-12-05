#include "StrokeRender.h"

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
}

void TestCornersFeatherAndPixelSize()
{
    Image<float> source(0, 0, 1, 1);
    Image<float> round(-3, -3, 7, 7);
    Image<float> square(-3, -3, 7, 7);
    source.At(0, 0) = {1.0f, 0.0f, 0.0f, 0.0f};

    auto settings = OnePixelStroke();
    stroke::RenderStroke(source.Input(), round.Output(), settings);
    settings.squareCorners = true;
    stroke::RenderStroke(source.Input(), square.Output(), settings);
    Check(Near(round.At(1, 1)[0], 0.7853981634f), "Rounded corner did not cover a quarter circle");
    Check(Near(square.At(1, 1)[0], 1.0f), "Square corner has different coverage from its edges");
    Check(round.At(2, 1)[0] == 0.0f && round.At(1, 2)[0] == 0.0f,
          "Rounded corner leaked a halo beyond the geometric radius");

    settings.width = 0.5f;
    stroke::RenderStroke(source.Input(), square.Output(), settings);
    Check(Near(square.At(1, 1)[0], 0.25f), "Subpixel square corner had the wrong area");

    settings.width = 1.0f;
    settings.squareCorners = false;
    settings.feather = 2.0f;
    stroke::RenderStroke(source.Input(), round.Output(), settings);
    Check(Near(round.At(3, 0)[0], 0.1875f), "Feather did not integrate over the final edge pixel");

    settings.feather = 0.0f;
    settings.pixelSizeX = 2.0f;
    stroke::RenderStroke(source.Input(), round.Output(), settings);
    Check(Near(round.At(1, 0)[0], 0.5f), "Horizontal scale was ignored");
    Check(Near(round.At(0, 1)[0], 1.0f), "Vertical scale was incorrect");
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
    settings.gradientStartOpacity = 0.0f;
    settings.gradientEndOpacity = 0.0f;

    settings.fillMode = stroke::FillMode::DistanceGradient;
    stroke::RenderStroke(source.Input(), output.Output(), settings);
    Check(output.At(3, 5) == Image<float>::Pixel{1.0f, 0.875f, 0.0f, 0.125f},
          "Distance gradient was nonlinear or used the point controls");
    settings.fillMode = stroke::FillMode::SourceColor;
    stroke::RenderStroke(source.Input(), output.Output(), settings);
    Check(output.At(3, 5) == Image<float>::Pixel{1.0f, 1.5f, -0.375f, 0.0f}, "Straight HDR source color was altered");

    Image<std::uint16_t> source16(0, 0, 1, 1);
    Image<std::uint16_t> output16(0, 0, 3, 1);
    source16.At(0, 0) = {24576, 12288, 24576, 0};
    stroke::RenderStroke(source16.Input(), output16.Output(), settings);
    Check(output16.At(1, 0) == Image<std::uint16_t>::Pixel{32768, 12288, 24576, 0}, "16 bpc straight source color was altered");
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
    for (const bool square : {false, true}) {
        settings.squareCorners = square;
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
                            const auto cost = square ? std::max(dx, dy) : dx * dx + dy * dy;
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
    for (const auto& [mode, square] : {std::pair{stroke::FillMode::SourceColor, false},
                                     std::pair{stroke::FillMode::SourceColor, true},
                                     std::pair{stroke::FillMode::PointGradient, false},
                                     std::pair{stroke::FillMode::PointGradient, true}}) {
        settings.fillMode = mode;
        settings.squareCorners = square;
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

void TestDistanceFieldBandBoundary()
{
    Image<std::uint8_t> source(0, 0, 2100, 1040);
    Image<std::uint8_t> full(0, 0, 2100, 1040);
    Image<std::uint8_t> slice(1990, 0, 80, 1040, 1);
    for (int y = 1; y < source.height; y += 4) {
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
        TestStraightAlphaOnPartialPixels();
        TestCornersFeatherAndPixelSize();
        TestNativeAndMagnifiedCoverage();
        TestSharpenedSourceAlpha();
        TestGradientAndSourceColor();
        TestPointGradient();
        TestPassThroughAndEmpty();
        TestNearestSeeds();
        TestTiledRendering();
        TestDistanceFieldBandBoundary();
        std::cout << "All stroke render tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
