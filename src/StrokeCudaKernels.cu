#include "StrokeCudaTypes.h"
#include "StrokeCoverage.h"

namespace {

using stroke::cuda::Color;
using stroke::cuda::DeviceAddress;
using stroke::cuda::Image;
using stroke::cuda::Index;
using stroke::cuda::Settings;
using stroke::cuda::Work;
using Coordinate = long long;
using stroke::coverage::Clamp;
using stroke::coverage::EdgeDistance;
using stroke::coverage::Max;
using stroke::coverage::Min;
using stroke::coverage::PixelSize;
using stroke::coverage::Positive;
using stroke::coverage::Unit;

struct alignas(16) Pixel {
    float blue;
    float green;
    float red;
    float alpha;
};

static_assert(sizeof(Pixel) == 16);

__device__ bool Contains(const Image& image, Coordinate x, Coordinate y)
{
    return image.data != 0 && x >= image.originX && x - image.originX < image.width &&
           y >= image.originY && y - image.originY < image.height;
}

__device__ Pixel* PixelAt(const Image& image, Coordinate x, Coordinate y)
{
    auto* data = reinterpret_cast<char*>(image.data);
    return reinterpret_cast<Pixel*>(data + (y - image.originY) * image.rowBytes) + (x - image.originX);
}

__device__ double SourceAlpha(const Image& source, Coordinate x, Coordinate y)
{
    return Contains(source, x, y) ? Unit(PixelAt(source, x, y)->alpha) : 0.0;
}

__device__ Index* Scratch(DeviceAddress address)
{
    return reinterpret_cast<Index*>(address);
}

__device__ Coordinate Offset(Index row, Index column, Index columns)
{
    return static_cast<Coordinate>(row) * columns + column;
}

__device__ Index SeedRows(const Work& work)
{
    if (work.source.data == 0 || work.seeds.left >= work.seeds.right) {
        return 0;
    }
    return Max(0, work.seeds.bottom - work.seeds.top);
}

__device__ Index NextSeed(const Work& work, Coordinate y, double threshold, Coordinate& cursor)
{
    while (cursor < work.seeds.right) {
        const auto x = cursor++;
        const auto alpha = PixelAt(work.source, x, y)->alpha;
        if (alpha > 0.0 && alpha >= threshold) {
            return static_cast<Index>(x - work.source.originX);
        }
    }
    return -1;
}

struct Candidate {
    Coordinate y;
    double horizontal;
};

template<bool Square>
__device__ double SeedCost(const Candidate& seed, Coordinate y, double scaleY)
{
    const auto vertical = fabs(static_cast<double>(y - seed.y)) * scaleY;
    if constexpr (Square) {
        return Max(seed.horizontal, vertical);
    } else {
        return seed.horizontal * seed.horizontal + vertical * vertical;
    }
}

template<bool Square>
__device__ bool Better(const Candidate& earlier, const Candidate& later, Coordinate y, double scaleY)
{
    return SeedCost<Square>(later, y, scaleY) < SeedCost<Square>(earlier, y, scaleY);
}

template<bool Square>
__device__ Coordinate FirstBetter(const Candidate& earlier, const Candidate& later, double scaleY,
                                  Coordinate first, Coordinate end)
{
    if ((!Square || earlier.horizontal == 0.0) && earlier.horizontal == later.horizontal) {
        const auto midpoint = earlier.y + (later.y - earlier.y) / 2;
        return Clamp(midpoint + 1, first, end);
    }

    double crossing = static_cast<double>(earlier.y + later.y) * 0.5;
    if constexpr (Square) {
        if (earlier.horizontal > later.horizontal) {
            crossing = Min(crossing, static_cast<double>(later.y) - earlier.horizontal / scaleY);
        } else {
            crossing = Max(crossing, static_cast<double>(earlier.y) + later.horizontal / scaleY);
        }
    } else {
        const auto difference = (later.horizontal - earlier.horizontal) *
                                (later.horizontal + earlier.horizontal);
        crossing += difference / (2.0 * static_cast<double>(later.y - earlier.y) * scaleY * scaleY);
    }

    // Check the crossing on integer rows so equality stays with the earlier seed.
    const auto candidate = static_cast<Coordinate>(Clamp(floor(crossing) + 1.0,
        static_cast<double>(first), static_cast<double>(end)));
    if ((candidate == first || !Better<Square>(earlier, later, candidate - 1, scaleY)) &&
        (candidate == end || Better<Square>(earlier, later, candidate, scaleY))) {
        return candidate;
    }
    auto low = first;
    auto high = end;
    while (low < high) {
        const auto middle = low + (high - low) / 2;
        if (Better<Square>(earlier, later, middle, scaleY)) {
            high = middle;
        } else {
            low = middle + 1;
        }
    }
    return low;
}

__device__ Candidate ReadCandidate(const Work& work, Coordinate x, Index row, Index sourceColumn,
                                   double scaleX)
{
    const auto dx = fabs(static_cast<double>(x - work.source.originX - sourceColumn)) * scaleX;
    return {static_cast<Coordinate>(work.seeds.top) + row, dx};
}

template<bool Square>
__device__ void FindColumnSeeds(const Work& work, Index column, Index columns)
{
    const auto x = static_cast<Coordinate>(work.output.left) + column;
    const auto top = static_cast<Coordinate>(work.output.top);
    const auto bottom = static_cast<Coordinate>(work.output.bottom);
    const auto scaleX = PixelSize(work.settings.pixelSizeX);
    const auto scaleY = PixelSize(work.settings.pixelSizeY);
    const auto reach = Positive(work.settings.width) + Positive(work.settings.feather) + scaleX;
    const auto rows = SeedRows(work);
    const auto* nearest = Scratch(work.rowNearest);
    auto* envelopeRows = Scratch(work.envelopeRows);
    auto* starts = Scratch(work.envelopeStarts);
    auto* result = Scratch(work.columnNearest);
    Index count = 0;
    for (Index row = 0; row < rows; ++row) {
        const auto sourceColumn = nearest[Offset(row, column, columns)];
        if (sourceColumn < 0) {
            continue;
        }
        const auto later = ReadCandidate(work, x, row, sourceColumn, scaleX);
        const auto seedX = static_cast<Coordinate>(work.source.originX) + sourceColumn;
        if (later.horizontal >= reach &&
            (later.horizontal >= reach + 0.5 * (scaleX + scaleY) ||
             !stroke::coverage::CanRefineHorizontalReach(x < seedX ? -1 : 1, [&](int dx, int dy) {
                return SourceAlpha(work.source, seedX + dx, later.y + dy);
             }))) {
            continue;
        }

        auto start = top;
        while (count > 0) {
            const auto last = Offset(count - 1, column, columns);
            const auto earlierRow = envelopeRows[last];
            const auto earlierColumn = nearest[Offset(earlierRow, column, columns)];
            const auto earlier = ReadCandidate(work, x, earlierRow, earlierColumn, scaleX);
            start = FirstBetter<Square>(earlier, later, scaleY, top, bottom);
            if (start > starts[last]) {
                break;
            }
            --count;
        }
        if (start < bottom) {
            const auto offset = Offset(count++, column, columns);
            envelopeRows[offset] = row;
            starts[offset] = static_cast<Index>(start);
        }
    }

    if (count == 0) {
        for (auto y = top; y < bottom; ++y) {
            result[Offset(static_cast<Index>(y - top), column, columns)] = -1;
        }
        return;
    }
    for (Index interval = 0; interval < count; ++interval) {
        const auto offset = Offset(interval, column, columns);
        const auto row = envelopeRows[offset];
        const auto seedY = static_cast<Coordinate>(work.seeds.top) + row;
        const auto end = interval + 1 < count ? starts[offset + columns] : bottom;
        for (auto y = static_cast<Coordinate>(starts[offset]); y < end; ++y) {
            result[Offset(static_cast<Index>(y - top), column, columns)] =
                y >= seedY - work.padY && y <= seedY + work.padY ? row : -1;
        }
    }
}

__device__ double RampSlope(double before, double center, double after)
{
    const auto monotone = (before < center && center < after) || (after < center && center < before);
    return monotone ? fabs(after - before) * 0.5 : 0.0;
}

__device__ float SharpenAlpha(const Work& work, Coordinate x, Coordinate y, double alpha)
{
    const auto horizontal = RampSlope(SourceAlpha(work.source, x - 1, y), alpha,
                                      SourceAlpha(work.source, x + 1, y));
    const auto vertical = RampSlope(SourceAlpha(work.source, x, y - 1), alpha,
                                    SourceAlpha(work.source, x, y + 1));
    const auto slope = horizontal + vertical;
    if (slope > 0.0 && slope < 0.25) {
        const auto threshold = Unit(work.settings.alphaThreshold / 255.0);
        return static_cast<float>(Unit(0.5 + (alpha - threshold) / slope));
    }
    return static_cast<float>(alpha);
}

__device__ double PointFraction(const Settings& settings, Coordinate x, Coordinate y)
{
    const auto scaleX = PixelSize(settings.gradientPixelSizeX);
    const auto scaleY = PixelSize(settings.gradientPixelSizeY);
    const auto axisX = (settings.gradientEndPoint.x - settings.gradientStartPoint.x) * scaleX;
    const auto axisY = (settings.gradientEndPoint.y - settings.gradientStartPoint.y) * scaleY;
    const auto lengthSquared = axisX * axisX + axisY * axisY;
    if (!(lengthSquared > 0.0 && isfinite(lengthSquared))) {
        return 0.0;
    }
    const auto projectionX = (axisX / lengthSquared) * scaleX;
    const auto projectionY = (axisY / lengthSquared) * scaleY;
    return Unit((static_cast<double>(x) + 0.5 - settings.gradientStartPoint.x) * projectionX +
                (static_cast<double>(y) + 0.5 - settings.gradientStartPoint.y) * projectionY);
}

__device__ float Mix(float first, float second, double fraction)
{
    return static_cast<float>(static_cast<double>(first) * (1.0 - fraction) + second * fraction);
}

__device__ Color FillColor(const Work& work, Coordinate seedX, Coordinate seedY, double fraction)
{
    const auto& settings = work.settings;
    switch (settings.fillMode) {
    case 2:
    case 3:
        return {Mix(settings.gradientStart.red, settings.gradientEnd.red, fraction),
                Mix(settings.gradientStart.green, settings.gradientEnd.green, fraction),
                Mix(settings.gradientStart.blue, settings.gradientEnd.blue, fraction)};
    case 4: {
        const auto pixel = *PixelAt(work.source, seedX, seedY);
        return {pixel.red, pixel.green, pixel.blue};
    }
    default:
        return settings.solidColor;
    }
}

__device__ float CompositeChannel(float original, float fill, double alpha, double strokeAlpha,
                                 double outputAlpha)
{
    const auto originalContribution = alpha > 0.0 ? original * alpha : 0.0;
    return static_cast<float>((originalContribution + fill * strokeAlpha) / outputAlpha);
}

template<bool Square>
__device__ Pixel CompositeStroke(const Work& work, Pixel pixel, Coordinate x, Coordinate y,
                                 Coordinate seedX, Coordinate seedY, double width, double opacity)
{
    const auto alpha = Unit(pixel.alpha);
    const auto& settings = work.settings;
    const auto scaleX = PixelSize(settings.pixelSizeX);
    const auto scaleY = PixelSize(settings.pixelSizeY);
    const auto dx = fabs(static_cast<double>(x - seedX)) * scaleX;
    const auto dy = fabs(static_cast<double>(y - seedY)) * scaleY;
    const auto coverage = stroke::coverage::ContouredStrokeCoverage<Square>(
        static_cast<double>(x - seedX), static_cast<double>(y - seedY), scaleX, scaleY,
        width, Positive(settings.feather), Unit(settings.alphaThreshold / 255.0),
        [&](int offsetX, int offsetY) {
            return SourceAlpha(work.source, seedX + offsetX, seedY + offsetY);
        });
    if (coverage <= 0.0) {
        return pixel;
    }

    auto fraction = 0.0;
    auto fillOpacity = 1.0;
    if (settings.fillMode == 3) {
        fraction = PointFraction(settings, x, y);
        fillOpacity = Unit(settings.gradientStartOpacity) * (1.0 - fraction) +
                      Unit(settings.gradientEndOpacity) * fraction;
    }
    const bool textured = settings.fillMode == 5;
    stroke::TextureSample textureSample{};
    if (textured) {
        textureSample = stroke::texture::Sample(work.textureMapping,
            static_cast<double>(x), static_cast<double>(y),
            [&](int u, int v) -> stroke::TextureSample {
                if (!Contains(work.texture, u, v)) {
                    return {};
                }
                const auto texel = *PixelAt(work.texture, u, v);
                return {texel.red, texel.green, texel.blue, static_cast<float>(Unit(texel.alpha))};
            });
        fillOpacity = textureSample.alpha;
    }
    const auto strokeAlpha = (1.0 - alpha) * opacity * coverage * fillOpacity;
    if (strokeAlpha <= 0.0) {
        return pixel;
    }
    const auto outputAlpha = alpha + strokeAlpha;
    const auto encodedAlpha = static_cast<float>(outputAlpha);
    if (encodedAlpha == 0.0f && alpha == 0.0) {
        return pixel;
    }

    if (settings.fillMode == 2) {
        const auto distance = EdgeDistance<Square>(Max(0.0, dx - scaleX * 0.5), Max(0.0, dy - scaleY * 0.5));
        fraction = Unit(distance / width);
    }
    const auto color = textured ? Color{textureSample.red, textureSample.green, textureSample.blue}
                                : FillColor(work, seedX, seedY, fraction);
    return {CompositeChannel(pixel.blue, color.blue, alpha, strokeAlpha, outputAlpha),
            CompositeChannel(pixel.green, color.green, alpha, strokeAlpha, outputAlpha),
            CompositeChannel(pixel.red, color.red, alpha, strokeAlpha, outputAlpha),
            encodedAlpha};
}

__device__ Pixel RenderPixel(const Work& work, Coordinate x, Coordinate y, Index column, Index row,
                             Index columns)
{
    const auto hasOriginal = Contains(work.source, x, y);
    auto pixel = hasOriginal ? *PixelAt(work.source, x, y) : Pixel{};
    const auto width = Positive(work.settings.width);
    const auto opacity = Unit(work.settings.opacity);
    if (width == 0.0 || opacity == 0.0 ||
        (work.settings.fillMode == 5 && work.texture.data == 0)) {
        return pixel;
    }

    if (work.settings.sharpenSourceAlpha != 0 && hasOriginal && pixel.alpha > 0.0f && pixel.alpha < 1.0f) {
        pixel.alpha = SharpenAlpha(work, x, y, pixel.alpha);
    }
    if (pixel.alpha >= 1.0f || work.columnNearest == 0) {
        return pixel;
    }
    const auto nearestRow = Scratch(work.columnNearest)[Offset(row, column, columns)];
    if (nearestRow < 0) {
        return pixel;
    }
    const auto nearestColumn = Scratch(work.rowNearest)[Offset(nearestRow, column, columns)];
    const auto seedX = static_cast<Coordinate>(work.source.originX) + nearestColumn;
    const auto seedY = static_cast<Coordinate>(work.seeds.top) + nearestRow;
    if (work.settings.squareCorners != 0) {
        return CompositeStroke<true>(work, pixel, x, y, seedX, seedY, width, opacity);
    }
    return CompositeStroke<false>(work, pixel, x, y, seedX, seedY, width, opacity);
}

}  // namespace

extern "C" __global__ void StrokeFindRowSeeds(Work work)
{
    const auto row = static_cast<Index>(blockIdx.x * blockDim.x + threadIdx.x);
    if (row >= SeedRows(work)) {
        return;
    }

    const auto columns = work.output.right - work.output.left;
    const auto y = static_cast<Coordinate>(work.seeds.top) + row;
    const auto threshold = Unit(work.settings.alphaThreshold / 255.0);
    auto cursor = static_cast<Coordinate>(work.seeds.left);
    auto previous = NextSeed(work, y, threshold, cursor);
    auto next = NextSeed(work, y, threshold, cursor);
    auto* nearest = Scratch(work.rowNearest) + Offset(row, 0, columns);
    auto x = static_cast<Coordinate>(work.output.left);
    const auto right = static_cast<Coordinate>(work.output.right);
    while (next >= 0 && x < right) {
        // The previous seed owns the midpoint when a pair is equidistant.
        const auto midpoint = static_cast<Coordinate>(work.source.originX) + previous +
                              (next - previous) / 2;
        const auto end = Min(right, midpoint + 1);
        while (x < end) {
            nearest[x++ - work.output.left] = previous;
        }
        if (x == right) {
            return;
        }
        previous = next;
        next = NextSeed(work, y, threshold, cursor);
    }
    while (x < right) {
        nearest[x++ - work.output.left] = previous;
    }
}

extern "C" __global__ void StrokeFindColumnSeeds(Work work)
{
    const auto column = static_cast<Index>(blockIdx.x * blockDim.x + threadIdx.x);
    const auto columns = work.output.right - work.output.left;
    if (column >= columns) {
        return;
    }
    if (work.settings.squareCorners != 0) {
        FindColumnSeeds<true>(work, column, columns);
    } else {
        FindColumnSeeds<false>(work, column, columns);
    }
}

extern "C" __global__ void StrokeCompose(Work work)
{
    const auto column = static_cast<Index>(blockIdx.x * blockDim.x + threadIdx.x);
    const auto row = static_cast<Index>(blockIdx.y * blockDim.y + threadIdx.y);
    const auto columns = work.output.right - work.output.left;
    const auto rows = work.output.bottom - work.output.top;
    if (column >= columns || row >= rows) {
        return;
    }
    const auto x = static_cast<Coordinate>(work.output.left) + column;
    const auto y = static_cast<Coordinate>(work.output.top) + row;
    *PixelAt(work.destination, x, y) = RenderPixel(work, x, y, column, row, columns);
}
