#include "StrokeRender.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace stroke {
namespace {

using Coordinate = std::int64_t;

struct Rect {
    Coordinate left;
    Coordinate top;
    Coordinate right;
    Coordinate bottom;

    bool Empty() const { return left >= right || top >= bottom; }
};

template<typename View>
Rect Bounds(const View& view)
{
    if (view.data == nullptr || view.width <= 0 || view.height <= 0) {
        return {0, 0, 0, 0};
    }
    return {view.originX, view.originY,
            static_cast<Coordinate>(view.originX) + view.width,
            static_cast<Coordinate>(view.originY) + view.height};
}

Rect Intersect(const Rect& first, const Rect& second)
{
    return {std::max(first.left, second.left), std::max(first.top, second.top),
            std::min(first.right, second.right), std::min(first.bottom, second.bottom)};
}

Rect Expand(const Rect& rect, int x, int y)
{
    return {rect.left - x, rect.top - y, rect.right + x, rect.bottom + y};
}

double Positive(double value)
{
    return std::isfinite(value) && value > 0.0 ? value : 0.0;
}

double PixelSize(double value)
{
    return std::isfinite(value) && value > 0.0 ? value : 1.0;
}

double Unit(double value)
{
    return value > 0.0 ? std::min(value, 1.0) : 0.0;
}

double SmoothStep(double value)
{
    return value * value * (3.0 - 2.0 * value);
}

template<typename Channel>
constexpr double ChannelMax = sizeof(Channel) == 1 ? 255.0 : 32768.0;

template<typename Channel>
constexpr std::size_t PixelBytes = 4 * sizeof(Channel);

template<typename Channel>
double Decode(Channel channel)
{
    if constexpr (std::is_same_v<Channel, float>) {
        return channel;
    } else {
        return channel / ChannelMax<Channel>;
    }
}

template<typename Channel>
Channel Encode(double value)
{
    if constexpr (std::is_same_v<Channel, float>) {
        return static_cast<float>(value);
    } else {
        return static_cast<Channel>(std::lround(Unit(value) * ChannelMax<Channel>));
    }
}

template<typename Channel, typename View>
auto PixelAt(const View& view, Coordinate x, Coordinate y)
{
    using Byte = std::conditional_t<std::is_same_v<View, ConstImageView>,
                                    const std::byte, std::byte>;
    return static_cast<Byte*>(view.data)
        + static_cast<std::ptrdiff_t>(y - view.originY) * view.rowBytes
        + static_cast<std::ptrdiff_t>(x - view.originX) * PixelBytes<Channel>;
}

template<typename Channel>
double ReadAlpha(const std::byte* pixel)
{
    Channel alpha;
    std::memcpy(&alpha, pixel, sizeof(alpha));
    return Decode(alpha);
}

template<typename Channel>
std::array<Channel, 4> ReadPixel(const std::byte* address)
{
    std::array<Channel, 4> pixel;
    std::memcpy(pixel.data(), address, PixelBytes<Channel>);
    return pixel;
}

template<typename Channel>
void CopyOriginal(const ConstImageView& source, const ImageView& destination,
                  const Rect& sourceBounds, const Rect& outputBounds)
{
    const auto overlap = Intersect(sourceBounds, outputBounds);
    const auto bytesPerRow = static_cast<std::size_t>(destination.width) * PixelBytes<Channel>;
    for (auto y = outputBounds.top; y < outputBounds.bottom; ++y) {
        auto* row = PixelAt<Channel>(destination, outputBounds.left, y);
        if (overlap.Empty() || y < overlap.top || y >= overlap.bottom) {
            std::memset(row, 0, bytesPerRow);
            continue;
        }
        const auto leftBytes = static_cast<std::size_t>(overlap.left - outputBounds.left)
            * PixelBytes<Channel>;
        const auto copyBytes = static_cast<std::size_t>(overlap.right - overlap.left)
            * PixelBytes<Channel>;
        std::memset(row, 0, leftBytes);
        std::memcpy(row + leftBytes, PixelAt<Channel>(source, overlap.left, y), copyBytes);
        std::memset(row + leftBytes + copyBytes, 0, bytesPerRow - leftBytes - copyBytes);
    }
}

template<typename Channel>
double SourceAlpha(const ConstImageView& source, const Rect& bounds, Coordinate x, Coordinate y)
{
    if (x < bounds.left || x >= bounds.right || y < bounds.top || y >= bounds.bottom) {
        return 0.0;
    }
    return Unit(ReadAlpha<Channel>(PixelAt<Channel>(source, x, y)));
}

double RampSlope(double before, double center, double after)
{
    // A single discontinuity or the edge of a flat translucent region is not a ramp.
    if ((before < center && center < after) || (after < center && center < before)) {
        return std::abs(after - before) * 0.5;
    }
    return 0.0;
}

template<typename Channel>
void SharpenSourceAlpha(const ConstImageView& source, const ImageView& destination,
                        const Rect& sourceBounds, const Rect& outputBounds, double threshold)
{
    const auto overlap = Intersect(sourceBounds, outputBounds);
    // Leave native one- and two-pixel antialiasing in place.
    constexpr double maxRampSlope = 0.25;
    for (auto y = overlap.top; y < overlap.bottom; ++y) {
        for (auto x = overlap.left; x < overlap.right; ++x) {
            auto* address = PixelAt<Channel>(destination, x, y);
            const auto original = ReadAlpha<Channel>(address);
            if (!(original > 0.0 && original < 1.0)) {
                continue;
            }
            const auto horizontal = RampSlope(SourceAlpha<Channel>(source, sourceBounds, x - 1, y),
                                              original, SourceAlpha<Channel>(source, sourceBounds, x + 1, y));
            const auto vertical = RampSlope(SourceAlpha<Channel>(source, sourceBounds, x, y - 1),
                                            original, SourceAlpha<Channel>(source, sourceBounds, x, y + 1));
            const auto slope = horizontal + vertical;
            if (slope > 0.0 && slope < maxRampSlope) {
                const auto alpha = Encode<Channel>(Unit(0.5 + (original - threshold) / slope));
                std::memcpy(address, &alpha, sizeof(alpha));
            }
        }
    }
}

struct RowSeeds {
    Coordinate cursor;
    int previous;
    int next;
};

template<typename Channel>
int NextSeed(const ConstImageView& source, Coordinate right, Coordinate y,
             double threshold, Coordinate& cursor)
{
    while (cursor < right) {
        const auto x = cursor++;
        const auto alpha = ReadAlpha<Channel>(PixelAt<Channel>(source, x, y));
        if (alpha > 0.0 && alpha >= threshold) {
            return static_cast<int>(x - source.originX);
        }
    }
    return -1;
}

template<typename Channel>
void FindRowSeeds(const ConstImageView& source, Coordinate sourceRight, Coordinate y,
                  double threshold, RowSeeds& seeds, Coordinate left, Coordinate right, int* nearest)
{
    auto x = left;
    while (seeds.next >= 0) {
        // Consecutive seeds divide the row at their midpoint. Earlier seeds win ties.
        const auto midpoint = static_cast<Coordinate>(source.originX) + seeds.previous
            + (seeds.next - seeds.previous) / 2;
        const auto end = std::min(right, midpoint + 1);
        if (end > x) {
            std::fill_n(nearest + (x - left), end - x, seeds.previous);
            x = end;
            if (x == right) {
                return;
            }
        }
        seeds.previous = seeds.next;
        seeds.next = NextSeed<Channel>(source, sourceRight, y, threshold, seeds.cursor);
    }
    std::fill_n(nearest + (x - left), right - x, seeds.previous);
}

struct Candidate {
    Coordinate row;
    double horizontal;
    int column;
    Coordinate start;
};

template<bool Square>
double Cost(const Candidate& seed, Coordinate y, double scaleY)
{
    const auto vertical = std::abs(static_cast<double>(y - seed.row)) * scaleY;
    if constexpr (Square) {
        return std::max(seed.horizontal, vertical);
    } else {
        return seed.horizontal * seed.horizontal + vertical * vertical;
    }
}

template<bool Square>
Coordinate FirstBetter(const Candidate& earlier, const Candidate& later, double scaleY,
                       Coordinate first, Coordinate end)
{
    if ((!Square || earlier.horizontal == 0.0) && earlier.horizontal == later.horizontal) {
        const auto midpoint = earlier.row + (later.row - earlier.row) / 2;
        return std::clamp(midpoint + 1, first, end);
    }
    // The column costs cross at most once in row order. Euclidean costs are
    // parabolas and square costs are absolute-value curves with a flat minimum.
    double crossing = static_cast<double>(earlier.row + later.row) * 0.5;
    if constexpr (Square) {
        if (earlier.horizontal > later.horizontal) {
            crossing = std::min(crossing, static_cast<double>(later.row) - earlier.horizontal / scaleY);
        } else {
            crossing = std::max(crossing, static_cast<double>(earlier.row) + later.horizontal / scaleY);
        }
    } else {
        const auto difference = (later.horizontal - earlier.horizontal)
            * (later.horizontal + earlier.horizontal);
        crossing += difference / (2.0 * static_cast<double>(later.row - earlier.row) * scaleY * scaleY);
    }

    // Verify the discrete boundary with the same cost used for nearest-seed ties.
    const auto better = [&](Coordinate y) {
        return Cost<Square>(later, y, scaleY) < Cost<Square>(earlier, y, scaleY);
    };
    const auto candidate = static_cast<Coordinate>(std::clamp(std::floor(crossing) + 1.0,
        static_cast<double>(first), static_cast<double>(end)));
    if ((candidate == first || !better(candidate - 1)) && (candidate == end || better(candidate))) {
        return candidate;
    }

    auto low = first;
    auto high = end;
    while (low < high) {
        const auto middle = low + (high - low) / 2;
        if (better(middle)) {
            high = middle;
        } else {
            low = middle + 1;
        }
    }
    return low;
}

Color Mix(const Color& first, const Color& second, double fraction)
{
    const auto mix = [fraction](float from, float to) {
        return static_cast<float>(static_cast<double>(from) * (1.0 - fraction) + to * fraction);
    };
    return {mix(first.red, second.red), mix(first.green, second.green), mix(first.blue, second.blue)};
}

struct GradientAxis {
    explicit GradientAxis(const Settings& settings)
        : start(settings.gradientStartPoint), startOpacity(Unit(settings.gradientStartOpacity)),
          endOpacity(Unit(settings.gradientEndOpacity))
    {
        const auto scaleX = PixelSize(settings.gradientPixelSizeX);
        const auto scaleY = PixelSize(settings.gradientPixelSizeY);
        const auto x = (settings.gradientEndPoint.x - start.x) * scaleX;
        const auto y = (settings.gradientEndPoint.y - start.y) * scaleY;
        const auto lengthSquared = x * x + y * y;
        if (lengthSquared > 0.0 && std::isfinite(lengthSquared)) {
            projection = {(x / lengthSquared) * scaleX, (y / lengthSquared) * scaleY};
        }
    }

    double Fraction(Coordinate x, Coordinate y) const
    {
        return Unit((static_cast<double>(x) + 0.5 - start.x) * projection.x
                  + (static_cast<double>(y) + 0.5 - start.y) * projection.y);
    }

    double Opacity(double fraction) const
    {
        return startOpacity * (1.0 - fraction) + endOpacity * fraction;
    }

    Point start;
    Point projection{0.0, 0.0};
    double startOpacity;
    double endOpacity;
};

template<typename Channel>
Color FillColor(const Settings& settings, const ConstImageView& source, const Candidate& nearest,
                double fraction)
{
    switch (settings.fillMode) {
    case FillMode::DistanceGradient:
    case FillMode::PointGradient:
        return Mix(settings.gradientStart, settings.gradientEnd, fraction);
    case FillMode::SourceColor: {
        const auto x = static_cast<Coordinate>(source.originX) + nearest.column;
        const auto pixel = ReadPixel<Channel>(PixelAt<Channel>(source, x, nearest.row));
        return {static_cast<float>(Decode(pixel[1])),
                static_cast<float>(Decode(pixel[2])),
                static_cast<float>(Decode(pixel[3]))};
    }
    default:
        return settings.solidColor;
    }
}

struct PixelFootprint {
    double nearX;
    double farX;
    double nearY;
    double farY;
};

template<bool Square>
double EdgeDistance(double x, double y)
{
    if constexpr (Square) {
        return std::max(x, y);
    } else {
        return std::sqrt(x * x + y * y);
    }
}

double CircleHeight(double squaredRadius, double x)
{
    return std::sqrt(std::max(0.0, squaredRadius - x * x));
}

template<bool Square>
double HardCoverage(const PixelFootprint& pixel, double radius, double nearest, double farthest)
{
    if (radius <= nearest) {
        return 0.0;
    }
    if (radius >= farthest) {
        return 1.0;
    }
    const auto width = pixel.farX - pixel.nearX;
    const auto height = pixel.farY - pixel.nearY;
    if constexpr (Square) {
        const auto x = Unit((radius - pixel.nearX) / width);
        const auto y = Unit((radius - pixel.nearY) / height);
        return x * y;
    } else {
        // A seed pixel is a rectangle. Its Euclidean expansion in this
        // quadrant has a circular corner, clipped to the output pixel.
        const auto squaredRadius = radius * radius;
        const auto flatRight = std::clamp(CircleHeight(squaredRadius, pixel.farY),
                                           pixel.nearX, pixel.farX);
        const auto curveRight = std::min(pixel.farX, CircleHeight(squaredRadius, pixel.nearY));
        const auto integral = [radius, squaredRadius](double x) {
            return 0.5 * (x * CircleHeight(squaredRadius, x)
                + squaredRadius * std::asin(Unit(x / radius)));
        };
        const auto area = (flatRight - pixel.nearX) * height + integral(curveRight)
            - integral(flatRight) - pixel.nearY * (curveRight - flatRight);
        return Unit(area / (width * height));
    }
}

double AxisCoverage(double near, double scale, double width, double feather)
{
    const auto hard = Unit((width - near) / scale);
    if (feather == 0.0) {
        return hard;
    }
    // Integrate the feather's smoothstep over a pixel crossing a straight edge.
    const auto integral = [](double t) { return t - t * t * t * (1.0 - t * 0.5); };
    const auto from = Unit((near - width) / feather);
    const auto to = Unit((near + scale - width) / feather);
    const auto strength = Unit(width / scale);
    return Unit(hard + strength * feather * (integral(to) - integral(from)) / scale);
}

template<bool Square>
double StrokeCoverage(double x, double y, double scaleX, double scaleY,
                      double width, double feather)
{
    if (x == 0.0 && y == 0.0) {
        return Unit(width / std::min(scaleX, scaleY));
    }
    if (x == 0.0) {
        return AxisCoverage(y - scaleY, scaleY, width, feather);
    }
    if (y == 0.0) {
        return AxisCoverage(x - scaleX, scaleX, width, feather);
    }

    const PixelFootprint pixel{x - scaleX, x, y - scaleY, y};
    const auto nearest = EdgeDistance<Square>(pixel.nearX, pixel.nearY);
    if (nearest >= width + feather) {
        return 0.0;
    }
    const auto farthest = EdgeDistance<Square>(pixel.farX, pixel.farY);
    if (feather == 0.0 || farthest <= width) {
        return HardCoverage<Square>(pixel, width, nearest, farthest);
    }

    // Integrate the smoothstep feather as weighted coverage at concentric radii.
    // The constant regions are exact and three Gauss-Legendre samples cover the curved part.
    const auto from = Unit((nearest - width) / feather);
    const auto to = Unit((farthest - width) / feather);
    const auto half = (to - from) * 0.5;
    const auto middle = (from + to) * 0.5;
    const auto sample = [&](double t) {
        const auto radius = width + feather * t;
        return 6.0 * t * (1.0 - t) * HardCoverage<Square>(pixel, radius, nearest, farthest);
    };
    constexpr double node = 0.7745966692414834;
    const auto partial = (5.0 / 9.0) * (sample(middle - half * node) + sample(middle + half * node))
        + (8.0 / 9.0) * sample(middle);
    const auto feathered = Unit(1.0 - SmoothStep(to) + half * partial);
    // Limit the soft extension of strokes that are thinner than one sample.
    const auto pitch = Square ? (x >= y ? scaleX : scaleY) : (x * scaleX + y * scaleY) / farthest;
    const auto hard = HardCoverage<Square>(pixel, width, nearest, farthest);
    return hard + Unit(width / pitch) * (feathered - hard);
}

template<typename Channel, bool Square>
void CompositeStroke(const Settings& settings, const ConstImageView& source, std::byte* address,
                     const Candidate& seed, const GradientAxis& gradient, Coordinate x, Coordinate y,
                     double scaleX, double scaleY,
                     double width, double feather, double opacity)
{
    auto pixel = ReadPixel<Channel>(address);
    const auto alpha = Unit(Decode(pixel[0]));
    if (alpha >= 1.0) {
        return;
    }

    const auto vertical = std::abs(static_cast<double>(y - seed.row)) * scaleY;
    const auto coverage = StrokeCoverage<Square>(seed.horizontal, vertical, scaleX, scaleY, width, feather);
    if (coverage <= 0.0) {
        return;
    }
    const auto pointGradient = settings.fillMode == FillMode::PointGradient;
    auto fraction = pointGradient ? gradient.Fraction(x, y) : 0.0;
    const auto fillOpacity = pointGradient ? gradient.Opacity(fraction) : 1.0;
    const auto strokeAlpha = (1.0 - alpha) * opacity * coverage * fillOpacity;
    if (strokeAlpha <= 0.0) {
        return;
    }
    const auto outputAlpha = alpha + strokeAlpha;
    const auto encodedAlpha = Encode<Channel>(outputAlpha);
    if (encodedAlpha == 0 && alpha == 0.0) {
        return;
    }

    if (settings.fillMode == FillMode::DistanceGradient) {
        const auto distance = EdgeDistance<Square>(std::max(0.0, seed.horizontal - scaleX * 0.5),
                                                   std::max(0.0, vertical - scaleY * 0.5));
        fraction = Unit(distance / width);
    }
    const auto color = FillColor<Channel>(settings, source, seed, fraction);
    const auto composite = [&](Channel channel, float value) {
        const auto original = alpha > 0.0 ? Decode(channel) * alpha : 0.0;
        return Encode<Channel>((original + value * strokeAlpha) / outputAlpha);
    };
    pixel[0] = encodedAlpha;
    pixel[1] = composite(pixel[1], color.red);
    pixel[2] = composite(pixel[2], color.green);
    pixel[3] = composite(pixel[3], color.blue);
    std::memcpy(address, pixel.data(), PixelBytes<Channel>);
}

template<typename Channel, bool Square>
void Render(const ConstImageView& source, const ImageView& destination, const Settings& settings)
{
    const auto outputBounds = Bounds(destination);
    if (outputBounds.Empty()) {
        return;
    }
    const auto sourceBounds = Bounds(source);
    CopyOriginal<Channel>(source, destination, sourceBounds, outputBounds);
    const auto width = Positive(settings.width);
    const auto opacity = Unit(settings.opacity);
    if (width == 0.0 || opacity == 0.0 || sourceBounds.Empty()) {
        return;
    }
    const auto threshold = Unit(settings.alphaThreshold / 255.0);
    if (settings.sharpenSourceAlpha) {
        SharpenSourceAlpha<Channel>(source, destination, sourceBounds, outputBounds, threshold);
    }

    const auto padX = Padding(settings, settings.pixelSizeX);
    const auto padY = Padding(settings, settings.pixelSizeY);
    const auto seeds = Intersect(sourceBounds, Expand(outputBounds, padX, padY));
    const auto output = Intersect(outputBounds, Expand(sourceBounds, padX, padY));
    if (seeds.Empty() || output.Empty()) {
        return;
    }

    const auto rows = static_cast<std::size_t>(seeds.bottom - seeds.top);
    constexpr std::size_t maxScratchCells = 2 * 1024 * 1024;
    const auto bandWidth = std::min(static_cast<std::size_t>(output.right - output.left),
                                    std::max<std::size_t>(1, maxScratchCells / rows));
    std::vector<RowSeeds> rowSeeds;
    rowSeeds.reserve(rows);
    bool hasSeed = false;
    for (std::size_t row = 0; row < rows; ++row) {
        const auto y = seeds.top + static_cast<Coordinate>(row);
        auto cursor = seeds.left;
        const auto first = NextSeed<Channel>(source, seeds.right, y, threshold, cursor);
        const auto second = NextSeed<Channel>(source, seeds.right, y, threshold, cursor);
        rowSeeds.push_back({cursor, first, second});
        hasSeed = hasSeed || first >= 0;
    }
    if (!hasSeed) {
        return;
    }

    // Source rows are scanned once, while each band reuses the same distance-field storage.
    std::vector<int> nearest(bandWidth * rows);
    const auto scaleX = PixelSize(settings.pixelSizeX);
    const auto scaleY = PixelSize(settings.pixelSizeY);
    const auto feather = Positive(settings.feather);
    const GradientAxis gradient(settings);
    std::vector<Candidate> envelope;
    envelope.reserve(rows);
    for (auto left = output.left; left < output.right; left += static_cast<Coordinate>(bandWidth)) {
        const auto right = std::min(left + static_cast<Coordinate>(bandWidth), output.right);
        const auto columns = static_cast<std::size_t>(right - left);
        for (std::size_t row = 0; row < rows; ++row) {
            FindRowSeeds<Channel>(source, seeds.right, seeds.top + static_cast<Coordinate>(row),
                                  threshold, rowSeeds[row], left, right, nearest.data() + row * columns);
        }
        for (std::size_t column = 0; column < columns; ++column) {
            const auto x = left + static_cast<Coordinate>(column);
            envelope.clear();
            for (std::size_t row = 0; row < rows; ++row) {
                const auto seedColumn = nearest[row * columns + column];
                if (seedColumn < 0) {
                    continue;
                }
                const auto horizontal = std::abs(static_cast<double>(x - source.originX - seedColumn)) * scaleX;
                if (horizontal >= width + feather + scaleX) {
                    continue;
                }
                Candidate candidate{seeds.top + static_cast<Coordinate>(row),
                                    horizontal, seedColumn, output.top};
                while (!envelope.empty()) {
                    candidate.start = FirstBetter<Square>(envelope.back(), candidate, scaleY,
                                                          output.top, output.bottom);
                    if (candidate.start > envelope.back().start) {
                        break;
                    }
                    envelope.pop_back();
                }
                if (envelope.empty()) {
                    candidate.start = output.top;
                }
                if (candidate.start < output.bottom) {
                    envelope.push_back(candidate);
                }
            }
            for (std::size_t interval = 0; interval < envelope.size(); ++interval) {
                const auto& candidate = envelope[interval];
                const auto end = interval + 1 < envelope.size() ? envelope[interval + 1].start : output.bottom;
                const auto top = std::max(candidate.start, candidate.row - padY);
                const auto bottom = std::min(end, candidate.row + padY + 1);
                for (auto y = top; y < bottom; ++y) {
                    CompositeStroke<Channel, Square>(settings, source, PixelAt<Channel>(destination, x, y),
                                                      candidate, gradient, x, y, scaleX, scaleY, width, feather,
                                                      opacity);
                }
            }
        }
    }
}

template<typename Channel>
void RenderFormat(const ConstImageView& source, const ImageView& destination, const Settings& settings)
{
    if (settings.squareCorners) {
        Render<Channel, true>(source, destination, settings);
    } else {
        Render<Channel, false>(source, destination, settings);
    }
}

}  // namespace

int Padding(const Settings& settings, float pixelSize)
{
    const auto width = Positive(settings.width);
    if (width == 0.0 || Unit(settings.opacity) == 0.0) {
        return 0;
    }
    // The diagonal bounds the projected sample width for any edge direction.
    const auto antialias = std::hypot(PixelSize(settings.pixelSizeX), PixelSize(settings.pixelSizeY));
    const auto radius = width + Positive(settings.feather) + antialias;
    const auto padding = std::ceil(radius / PixelSize(pixelSize));
    return static_cast<int>(std::min(padding, static_cast<double>(std::numeric_limits<int>::max())));
}

void RenderStroke(const ConstImageView& source, const ImageView& destination, const Settings& settings)
{
    if (source.format != destination.format) {
        throw std::invalid_argument("Stroke input and output pixel formats must match");
    }
    switch (destination.format) {
    case PixelFormat::Argb8:
        RenderFormat<std::uint8_t>(source, destination, settings);
        break;
    case PixelFormat::Argb16:
        RenderFormat<std::uint16_t>(source, destination, settings);
        break;
    case PixelFormat::Argb32f:
        RenderFormat<float>(source, destination, settings);
        break;
    }
}

}  // namespace stroke
