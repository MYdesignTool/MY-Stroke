#include "StrokeRender.h"
#include "StrokeCoverage.h"
#include "StrokeJoinSetup.h"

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
using coverage::CornerProfile;
using coverage::EdgeDistance;
using coverage::PixelSize;
using coverage::Positive;
using coverage::Unit;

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

struct CornerPixel {
    float alpha{};
    float distance{};
    Coordinate sourceX{};
    Coordinate sourceY{};
};

void RasterizeCorners(const std::vector<miter::JoinCoverage>& patches, const Rect& band,
                      double scaleX, double scaleY, double width, double feather, std::vector<CornerPixel>& field)
{
    const auto height = static_cast<std::size_t>(band.bottom - band.top);
    field.assign(static_cast<std::size_t>(band.right - band.left) * height, {});
    for (const auto& patch : patches) {
        const auto left = std::max<Coordinate>(band.left, patch.left);
        const auto right = std::min<Coordinate>(band.right, patch.right);
        const auto top = std::max<Coordinate>(band.top, patch.top);
        const auto bottom = std::min<Coordinate>(band.bottom, patch.bottom);
        for (auto x = left; x < right; ++x) {
            const auto sampleX = (static_cast<double>(x) + 0.5) * scaleX;
            auto* column = field.data() + (x - band.left) * height;
            for (auto y = top; y < bottom; ++y) {
                const auto sampleY = (static_cast<double>(y) + 0.5) * scaleY;
                const auto distance = patch.Distance(sampleX, sampleY);
                auto& corner = column[y - band.top];
                const auto alpha = static_cast<float>(patch.PixelCoverage(sampleX, sampleY, scaleX, scaleY,
                                                                           width, feather, distance));
                if (alpha > 0.0f && (alpha > corner.alpha || (alpha == corner.alpha && distance < corner.distance))) {
                    corner = {alpha, static_cast<float>(distance), patch.sourceX, patch.sourceY};
                }
            }
        }
    }
}

template<CornerProfile Profile>
double Cost(const Candidate& seed, Coordinate y, double scaleY, double roundness)
{
    const auto vertical = std::abs(static_cast<double>(y - seed.row)) * scaleY;
    if constexpr (Profile == CornerProfile::Square) {
        return std::max(seed.horizontal, vertical);
    } else if constexpr (Profile == CornerProfile::Round) {
        return seed.horizontal * seed.horizontal + vertical * vertical;
    } else {
        return EdgeDistance<Profile>(seed.horizontal, vertical, roundness);
    }
}

template<CornerProfile Profile>
Coordinate FirstBetter(const Candidate& earlier, const Candidate& later, double scaleY, double roundness,
                       Coordinate first, Coordinate end)
{
    if ((Profile == CornerProfile::Round || earlier.horizontal == 0.0) &&
        earlier.horizontal == later.horizontal) {
        const auto midpoint = earlier.row + (later.row - earlier.row) / 2;
        return std::clamp(midpoint + 1, first, end);
    }
    // The column costs cross at most once in row order. Euclidean costs are
    // parabolas and square costs are absolute-value curves with a flat minimum.
    double crossing = static_cast<double>(earlier.row + later.row) * 0.5;
    if constexpr (Profile == CornerProfile::Square) {
        if (earlier.horizontal > later.horizontal) {
            crossing = std::min(crossing, static_cast<double>(later.row) - earlier.horizontal / scaleY);
        } else {
            crossing = std::max(crossing, static_cast<double>(earlier.row) + later.horizontal / scaleY);
        }
    } else if constexpr (Profile == CornerProfile::Round) {
        const auto difference = (later.horizontal - earlier.horizontal)
            * (later.horizontal + earlier.horizontal);
        crossing += difference / (2.0 * static_cast<double>(later.row - earlier.row) * scaleY * scaleY);
    } else if (earlier.horizontal == later.horizontal) {
        crossing = std::max(crossing, static_cast<double>(earlier.row) + (1.0 - roundness) * earlier.horizontal / scaleY);
    }

    // Verify the discrete boundary with the same cost used for nearest-seed ties.
    const auto better = [&](Coordinate y) {
        return Cost<Profile>(later, y, scaleY, roundness) < Cost<Profile>(earlier, y, scaleY, roundness);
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
        : projection(ProjectGradientAxis(settings)), startOpacity(Unit(settings.gradientStartOpacity)),
          endOpacity(Unit(settings.gradientEndOpacity))
    {}

    double Fraction(Coordinate x, Coordinate y) const
    {
        const auto px = static_cast<double>(x) + 0.5;
        const auto py = static_cast<double>(y) + 0.5;
        const auto& w = projection.denominator;
        const auto depth = w[0] * px + w[1] * py + w[2];
        if (!(depth > 0.0)) {
            return 0.0;
        }
        const auto& t = projection.numerator;
        return Unit((t[0] * px + t[1] * py + t[2]) / depth);
    }

    double Opacity(double fraction) const
    {
        return startOpacity * (1.0 - fraction) + endOpacity * fraction;
    }

    GradientProjection projection;
    double startOpacity;
    double endOpacity;
};

template<typename Channel>
Color FillColor(const Settings& settings, const ConstImageView& source, Coordinate sourceX,
                Coordinate sourceY, double fraction)
{
    switch (settings.fillMode) {
    case FillMode::DistanceGradient:
    case FillMode::PointGradient:
        return Mix(settings.gradientStart, settings.gradientEnd, fraction);
    case FillMode::SourceColor: {
        const auto pixel = ReadPixel<Channel>(PixelAt<Channel>(source, sourceX, sourceY));
        return {static_cast<float>(Decode(pixel[1])),
                static_cast<float>(Decode(pixel[2])),
                static_cast<float>(Decode(pixel[3]))};
    }
    default:
        return settings.solidColor;
    }
}

template<typename Channel, CornerProfile Profile>
void CompositeStroke(const Settings& settings, const ConstImageView& source,
                     const ConstImageView& textureImage, std::byte* address,
                     const Candidate* seed, const CornerPixel* corner,
                     const GradientAxis& gradient, Coordinate x, Coordinate y,
                     const Rect& sourceBounds, double threshold, double scaleX, double scaleY,
                     double width, double feather, double opacity, double roundness)
{
    auto pixel = ReadPixel<Channel>(address);
    const auto alpha = Unit(Decode(pixel[0]));
    if (alpha >= 1.0) {
        return;
    }

    const auto distanceGradient = settings.fillMode == FillMode::DistanceGradient;
    Coordinate sampleX{};
    Coordinate sampleY{};
    double coverage = 0.0;
    double distance = width;
    if (seed) {
        sampleX = static_cast<Coordinate>(source.originX) + seed->column;
        sampleY = seed->row;
        coverage = coverage::ContouredStrokeCoverage<Profile>(
            static_cast<double>(x - sampleX), static_cast<double>(y - sampleY), scaleX, scaleY,
            width, feather, threshold, roundness, [&](int dx, int dy) {
                return SourceAlpha<Channel>(source, sourceBounds, sampleX + dx, sampleY + dy);
            });
        if (coverage > 0.0 && distanceGradient) {
            const auto vertical = std::abs(static_cast<double>(y - sampleY)) * scaleY;
            distance = EdgeDistance<Profile>(std::max(0.0, seed->horizontal - scaleX * 0.5),
                                             std::max(0.0, vertical - scaleY * 0.5), roundness);
        }
    }
    if (corner && corner->alpha > 0.0f) {
        if (corner->alpha > coverage) {
            sampleX = corner->sourceX;
            sampleY = corner->sourceY;
            coverage = corner->alpha;
        }
        distance = std::min(distance, static_cast<double>(corner->distance));
    }
    if (coverage <= 0.0) {
        return;
    }
    const auto pointGradient = settings.fillMode == FillMode::PointGradient;
    const auto fraction = distanceGradient ? Unit(distance / width)
        : pointGradient ? gradient.Fraction(x, y) : 0.0;
    auto fillOpacity = distanceGradient || pointGradient ? gradient.Opacity(fraction) : 1.0;
    const bool textured = settings.fillMode == FillMode::Texture;
    TextureSample textureSample{};
    if (textured) {
        textureSample = texture::Sample(settings.texture, static_cast<double>(x), static_cast<double>(y),
            [&](int u, int v) -> TextureSample {
                const auto column = static_cast<Coordinate>(u) - textureImage.originX;
                const auto row = static_cast<Coordinate>(v) - textureImage.originY;
                if (column < 0 || column >= textureImage.width || row < 0 || row >= textureImage.height) {
                    return {};
                }
                const auto texel = ReadPixel<Channel>(PixelAt<Channel>(textureImage, u, v));
                return {static_cast<float>(Decode(texel[1])), static_cast<float>(Decode(texel[2])),
                        static_cast<float>(Decode(texel[3])), static_cast<float>(Unit(Decode(texel[0])))};
            });
        fillOpacity = textureSample.alpha;
    }
    const auto strokeAlpha = (1.0 - alpha) * opacity * coverage * fillOpacity;
    if (strokeAlpha <= 0.0) {
        return;
    }
    const auto outputAlpha = alpha + strokeAlpha;
    const auto encodedAlpha = Encode<Channel>(outputAlpha);
    if (encodedAlpha == 0 && alpha == 0.0) {
        return;
    }

    const auto color = textured ? Color{textureSample.red, textureSample.green, textureSample.blue}
                                : FillColor<Channel>(settings, source, sampleX, sampleY, fraction);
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

template<typename Channel, CornerProfile Profile>
void Render(const ConstImageView& source, const ImageView& destination, const Settings& settings,
            const ConstImageView& textureImage, double roundness,
            const std::vector<miter::JoinCoverage>* patches = nullptr)
{
    const auto outputBounds = Bounds(destination);
    if (outputBounds.Empty()) {
        return;
    }
    const auto sourceBounds = Bounds(source);
    CopyOriginal<Channel>(source, destination, sourceBounds, outputBounds);
    const auto width = Positive(settings.width);
    const auto opacity = Unit(settings.opacity);
    if (width == 0.0 || opacity == 0.0 || sourceBounds.Empty() ||
        (settings.fillMode == FillMode::Texture && !textureImage.data)) {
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
    const auto bandRows = patches && !patches->empty()
        ? std::max(rows, static_cast<std::size_t>(output.bottom - output.top)) : rows;
    const auto bandWidth = std::min(static_cast<std::size_t>(output.right - output.left),
                                    std::max<std::size_t>(1, maxScratchCells / bandRows));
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
    std::vector<CornerPixel> field;
    envelope.reserve(rows);
    for (auto left = output.left; left < output.right; left += static_cast<Coordinate>(bandWidth)) {
        const auto right = std::min(left + static_cast<Coordinate>(bandWidth), output.right);
        const auto columns = static_cast<std::size_t>(right - left);
        if (patches && !patches->empty()) {
            RasterizeCorners(*patches, {left, output.top, right, output.bottom}, scaleX, scaleY, width, feather, field);
        }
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
                const auto seedX = static_cast<Coordinate>(source.originX) + seedColumn;
                const auto seedY = seeds.top + static_cast<Coordinate>(row);
                const auto horizontal = std::abs(static_cast<double>(x - seedX)) * scaleX;
                const auto reach = width + feather + scaleX;
                if (horizontal >= reach &&
                    (horizontal >= reach + 0.5 * (scaleX + scaleY) ||
                     !coverage::CanRefineHorizontalReach(x < seedX ? -1 : 1, [&](int dx, int dy) {
                        return SourceAlpha<Channel>(source, sourceBounds, seedX + dx, seedY + dy);
                     }))) {
                    continue;
                }
                Candidate candidate{seedY, horizontal, seedColumn, output.top};
                while (!envelope.empty()) {
                    candidate.start = FirstBetter<Profile>(envelope.back(), candidate, scaleY, roundness,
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
            if (!field.empty()) {
                const auto height = static_cast<std::size_t>(output.bottom - output.top);
                const auto* corner = field.data() + column * height;
                std::size_t interval = 0;
                for (auto y = output.top; y < output.bottom; ++y) {
                    while (interval + 1 < envelope.size() && envelope[interval + 1].start <= y) {
                        ++interval;
                    }
                    const auto* seed = envelope.empty() ? nullptr : &envelope[interval];
                    if (seed && (y < seed->row - padY || y > seed->row + padY)) {
                        seed = nullptr;
                    }
                    const auto& patch = corner[y - output.top];
                    if (seed || patch.alpha > 0.0f) {
                        CompositeStroke<Channel, Profile>(settings, source, textureImage,
                            PixelAt<Channel>(destination, x, y), seed, &patch, gradient, x, y,
                            sourceBounds, threshold, scaleX, scaleY, width, feather, opacity, roundness);
                    }
                }
                continue;
            }
            for (std::size_t interval = 0; interval < envelope.size(); ++interval) {
                const auto& candidate = envelope[interval];
                const auto end = interval + 1 < envelope.size() ? envelope[interval + 1].start : output.bottom;
                const auto top = std::max(candidate.start, candidate.row - padY);
                const auto bottom = std::min(end, candidate.row + padY + 1);
                for (auto y = top; y < bottom; ++y) {
                    CompositeStroke<Channel, Profile>(settings, source, textureImage,
                                                      PixelAt<Channel>(destination, x, y),
                                                      &candidate, nullptr, gradient, x, y, sourceBounds, threshold,
                                                      scaleX, scaleY, width, feather,
                                                      opacity, roundness);
                }
            }
        }
    }
}

template<typename Channel>
void RenderFormat(const ConstImageView& source, const ImageView& destination, const Settings& settings,
                  const ConstImageView& textureImage)
{
    const auto roundness = Unit(settings.cornerRoundness);
    if (UsesContourCorners(settings)) {
        const auto input = Bounds(source);
        const auto output = Bounds(destination);
        const auto joins = miter::PrepareJoins(input.left, input.top, input.right, input.bottom,
            output.left, output.top, output.right, output.bottom, settings, [&](Coordinate x, Coordinate y) {
                return SourceAlpha<Channel>(source, input, x, y);
            });
        if (joins.traceCorners) {
            Render<Channel, CornerProfile::Round>(source, destination, settings, textureImage, roundness, &joins.patches);
            return;
        }
    }
    if (roundness == 0.0) {
        Render<Channel, CornerProfile::Square>(source, destination, settings, textureImage, roundness);
    } else if (roundness == 1.0) {
        Render<Channel, CornerProfile::Round>(source, destination, settings, textureImage, roundness);
    } else {
        Render<Channel, CornerProfile::RoundedSquare>(source, destination, settings, textureImage, roundness);
    }
}

}  // namespace

GradientProjection ProjectGradientAxis(const Settings& settings)
{
    const auto& transform = settings.gradientTransform;
    GradientProjection projection{{}, {transform[6], transform[7], transform[8]}};
    const auto start = settings.gradientStartPoint;
    const auto scaleX = PixelSize(settings.gradientPixelSizeX);
    const auto scaleY = PixelSize(settings.gradientPixelSizeY);
    const auto x = (settings.gradientEndPoint.x - start.x) * scaleX;
    const auto y = (settings.gradientEndPoint.y - start.y) * scaleY;
    const auto lengthSquared = x * x + y * y;
    if (lengthSquared > 0.0 && std::isfinite(lengthSquared)) {
        const auto axisX = (x / lengthSquared) * scaleX;
        const auto axisY = (y / lengthSquared) * scaleY;
        // First subtract the start in homogeneous layer space, then project onto the local axis.
        for (std::size_t i = 0; i < projection.numerator.size(); ++i) {
            const auto depth = projection.denominator[i];
            projection.numerator[i] = (transform[i] - start.x * depth) * axisX
                                    + (transform[i + 3] - start.y * depth) * axisY;
        }
    }
    return projection;
}

int Padding(const Settings& settings, float pixelSize, bool extendedMiter)
{
    const auto width = Positive(settings.width);
    if (width == 0.0 || Unit(settings.opacity) == 0.0) {
        return 0;
    }
    const auto scaleX = PixelSize(settings.pixelSizeX);
    const auto scaleY = PixelSize(settings.pixelSizeY);
    const auto strokeReach = width + Positive(settings.feather);
    auto radius = strokeReach + 1.5 * std::hypot(scaleX, scaleY);
    auto recovery = 0.0;
    if (UsesContourCorners(settings)) {
        auto limit = miter::minimumMiterLimit;
        if (extendedMiter) {
            // A clipped corner can also extend transversely from its bisector.
            limit = std::hypot(miter::MiterLimit(strokeReach, scaleX, scaleY), 1.0);
            recovery = miter::VertexRecovery(width, scaleX, scaleY);
        }
        radius += (1.0 - Unit(settings.cornerRoundness)) * (limit - 1.0) * strokeReach;
    }
    const auto padding = std::ceil(radius / PixelSize(pixelSize) + recovery);
    return static_cast<int>(std::min(padding, static_cast<double>(std::numeric_limits<int>::max())));
}

void RenderStroke(const ConstImageView& source, const ImageView& destination, const Settings& settings,
                  const ConstImageView& textureImage)
{
    if (source.format != destination.format) {
        throw std::invalid_argument("Stroke input and output pixel formats must match");
    }
    if (settings.fillMode == FillMode::Texture && textureImage.data && textureImage.format != destination.format) {
        throw std::invalid_argument("Stroke texture and output pixel formats must match");
    }
    switch (destination.format) {
    case PixelFormat::Argb8:
        RenderFormat<std::uint8_t>(source, destination, settings, textureImage);
        break;
    case PixelFormat::Argb16:
        RenderFormat<std::uint16_t>(source, destination, settings, textureImage);
        break;
    case PixelFormat::Argb32f:
        RenderFormat<float>(source, destination, settings, textureImage);
        break;
    }
}

}  // namespace stroke
