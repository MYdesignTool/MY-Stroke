#include "StrokeCudaTypes.h"
#include "StrokeCoverage.h"
#include "StrokeJoinCoverage.h"

namespace {

using stroke::cuda::Color;
using stroke::cuda::DeviceAddress;
using stroke::cuda::Image;
using stroke::cuda::Index;
using stroke::cuda::Settings;
using stroke::cuda::Work;
using stroke::cuda::joinTileSize;
using Coordinate = long long;
using stroke::coverage::Clamp;
using stroke::coverage::CornerProfile;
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

template<CornerProfile Profile>
__device__ double SeedCost(const Candidate& seed, Coordinate y, double scaleY, double roundness)
{
    const auto vertical = fabs(static_cast<double>(y - seed.y)) * scaleY;
    if constexpr (Profile == CornerProfile::Square) {
        return Max(seed.horizontal, vertical);
    } else if constexpr (Profile == CornerProfile::Round) {
        return seed.horizontal * seed.horizontal + vertical * vertical;
    } else {
        return EdgeDistance<Profile>(seed.horizontal, vertical, roundness);
    }
}

template<CornerProfile Profile>
__device__ bool Better(const Candidate& earlier, const Candidate& later, Coordinate y, double scaleY, double roundness)
{
    return SeedCost<Profile>(later, y, scaleY, roundness) < SeedCost<Profile>(earlier, y, scaleY, roundness);
}

template<CornerProfile Profile>
__device__ Coordinate FirstBetter(const Candidate& earlier, const Candidate& later, double scaleY, double roundness,
                                  Coordinate first, Coordinate end)
{
    if ((Profile == CornerProfile::Round || earlier.horizontal == 0.0) &&
        earlier.horizontal == later.horizontal) {
        const auto midpoint = earlier.y + (later.y - earlier.y) / 2;
        return Clamp(midpoint + 1, first, end);
    }

    double crossing = static_cast<double>(earlier.y + later.y) * 0.5;
    if constexpr (Profile == CornerProfile::Square) {
        if (earlier.horizontal > later.horizontal) {
            crossing = Min(crossing, static_cast<double>(later.y) - earlier.horizontal / scaleY);
        } else {
            crossing = Max(crossing, static_cast<double>(earlier.y) + later.horizontal / scaleY);
        }
    } else if constexpr (Profile == CornerProfile::Round) {
        const auto difference = (later.horizontal - earlier.horizontal) *
                                (later.horizontal + earlier.horizontal);
        crossing += difference / (2.0 * static_cast<double>(later.y - earlier.y) * scaleY * scaleY);
    } else if (earlier.horizontal == later.horizontal) {
        crossing = Max(crossing, static_cast<double>(earlier.y) + (1.0 - roundness) * earlier.horizontal / scaleY);
    }

    // Check the crossing on integer rows so equality stays with the earlier seed.
    const auto candidate = static_cast<Coordinate>(Clamp(floor(crossing) + 1.0,
        static_cast<double>(first), static_cast<double>(end)));
    if ((candidate == first || !Better<Profile>(earlier, later, candidate - 1, scaleY, roundness)) &&
        (candidate == end || Better<Profile>(earlier, later, candidate, scaleY, roundness))) {
        return candidate;
    }
    auto low = first;
    auto high = end;
    while (low < high) {
        const auto middle = low + (high - low) / 2;
        if (Better<Profile>(earlier, later, middle, scaleY, roundness)) {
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

template<CornerProfile Profile>
__device__ void FindColumnSeeds(const Work& work, Index column, Index columns, double roundness)
{
    const auto x = static_cast<Coordinate>(work.output.left) + column;
    const auto top = static_cast<Coordinate>(work.output.top);
    const auto bottom = static_cast<Coordinate>(work.output.bottom);
    const auto scaleX = PixelSize(work.settings.pixelSizeX);
    const auto scaleY = PixelSize(work.settings.pixelSizeY);
    const auto reach = Positive(work.settings.width) + work.concaveReach + Positive(work.settings.feather) + scaleX;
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
            start = FirstBetter<Profile>(earlier, later, scaleY, roundness, top, bottom);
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
    const auto px = static_cast<double>(x) + 0.5;
    const auto py = static_cast<double>(y) + 0.5;
    const auto& w = settings.gradientDenominator;
    const auto depth = w[0] * px + w[1] * py + w[2];
    if (!(depth > 0.0)) {
        return 0.0;
    }
    const auto& t = settings.gradientNumerator;
    return Unit((t[0] * px + t[1] * py + t[2]) / depth);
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

struct CornerPixel {
    float alpha{};
    float distance{};
    Coordinate sourceX{};
    Coordinate sourceY{};
    bool concave{};
};

__device__ CornerPixel JoinAt(const Work& work, Coordinate x, Coordinate y,
                              double scaleX, double scaleY, double width, double feather)
{
    CornerPixel winner{};
    if (work.joinPatches == 0) {
        return winner;
    }
    const auto tileX = (x - work.destination.originX) / joinTileSize;
    const auto tileY = (y - work.destination.originY) / joinTileSize;
    const auto tile = tileY * work.joinTilesX + tileX;
    const auto* offsets = reinterpret_cast<const Index*>(work.joinTileOffsets);
    const auto* indices = reinterpret_cast<const Index*>(work.joinTileIndices);
    const auto* patches = reinterpret_cast<const stroke::miter::JoinCoverage*>(work.joinPatches);
    const auto sampleX = (static_cast<double>(x) + 0.5) * scaleX;
    const auto sampleY = (static_cast<double>(y) + 0.5) * scaleY;
    for (auto i = offsets[tile]; i < offsets[tile + 1]; ++i) {
        const auto& patch = patches[indices[i]];
        if (x < patch.left || x >= patch.right || y < patch.top || y >= patch.bottom) {
            continue;
        }
        const auto distance = patch.Distance(sampleX, sampleY);
        const auto alpha = static_cast<float>(patch.PixelCoverage(sampleX, sampleY, scaleX, scaleY,
                                                                   width, feather, distance));
        if (alpha > 0.0f && (alpha > winner.alpha || (alpha == winner.alpha && distance < winner.distance))) {
            winner = {alpha, static_cast<float>(distance), patch.sourceX, patch.sourceY, patch.IsConcave()};
        }
    }
    return winner;
}

// Isolate the texture sampler so its callback never takes the address of
// the kernel's Work argument. Otherwise NVRTC copies all of Work to local
// memory for every pixel, even in non-textured fills.
__device__ __noinline__ stroke::TextureSample SampleTexture(Image image, stroke::TextureMapping mapping,
                                                           Coordinate x, Coordinate y)
{
    return stroke::texture::Sample(mapping, static_cast<double>(x), static_cast<double>(y),
        [&](int u, int v) -> stroke::TextureSample {
            if (!Contains(image, u, v)) {
                return {};
            }
            const auto texel = *PixelAt(image, u, v);
            return {texel.red, texel.green, texel.blue, static_cast<float>(Unit(texel.alpha))};
        });
}

template<CornerProfile Profile>
__device__ Pixel CompositeStroke(const Work& work, Pixel pixel, Coordinate x, Coordinate y,
                                 Coordinate seedX, Coordinate seedY, double width, double opacity, double roundness,
                                 bool hasSeed, const CornerPixel& join)
{
    const auto alpha = Unit(pixel.alpha);
    const auto& settings = work.settings;
    const auto scaleX = PixelSize(settings.pixelSizeX);
    const auto scaleY = PixelSize(settings.pixelSizeY);
    const auto feather = Positive(settings.feather);
    const auto distanceGradient = settings.fillMode == 2;
    double coverage = 0.0;
    double distance = width;
    if (hasSeed) {
        coverage = stroke::coverage::ContouredStrokeCoverage<Profile>(
            static_cast<double>(x - seedX), static_cast<double>(y - seedY), scaleX, scaleY,
            width, feather, Unit(settings.alphaThreshold / 255.0), roundness,
            [&](int offsetX, int offsetY) {
                return SourceAlpha(work.source, seedX + offsetX, seedY + offsetY);
            });
        if (coverage > 0.0 && distanceGradient) {
            const auto dx = fabs(static_cast<double>(x - seedX)) * scaleX;
            const auto dy = fabs(static_cast<double>(y - seedY)) * scaleY;
            distance = EdgeDistance<Profile>(Max(0.0, dx - scaleX * 0.5),
                                             Max(0.0, dy - scaleY * 0.5), roundness);
        }
    }
    if (join.alpha > 0.0f) {
        if (join.alpha > coverage) {
            if (!join.concave || !hasSeed) {
                seedX = join.sourceX;
                seedY = join.sourceY;
            }
            coverage = join.alpha;
        }
        distance = Min(distance, static_cast<double>(join.distance));
    }
    if (coverage <= 0.0) {
        return pixel;
    }

    const auto pointGradient = settings.fillMode == 3;
    const auto fraction = distanceGradient ? Unit(distance / width)
        : pointGradient ? PointFraction(settings, x, y) : 0.0;
    auto fillOpacity = 1.0;
    if (distanceGradient || pointGradient) {
        fillOpacity = Unit(settings.gradientStartOpacity) * (1.0 - fraction) +
                      Unit(settings.gradientEndOpacity) * fraction;
    }
    const bool textured = settings.fillMode == 5;
    stroke::TextureSample textureSample{};
    if (textured) {
        textureSample = SampleTexture(work.texture, work.textureMapping, x, y);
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
    if (pixel.alpha >= 1.0f) {
        return pixel;
    }
    const auto roundness = Unit(work.settings.cornerRoundness);
    Coordinate seedX, seedY;
    bool hasSeed = true;
    CornerPixel join{};
    if (work.rectangular) {
        seedX = Clamp<Coordinate>(x, work.seeds.left, work.seeds.right - 1);
        const auto scaleX = PixelSize(work.settings.pixelSizeX);
        const auto horizontal = fabs(static_cast<double>(x - seedX)) * scaleX;
        if (horizontal >= width + Positive(work.settings.feather) + scaleX) {
            return pixel;
        }
        // All rows offer the same horizontal seed. Preserve the EDT's
        // earliest-row tie break for square and partially rounded corners.
        seedY = stroke::coverage::RectangleSeedY(y, work.seeds.top, work.seeds.bottom,
                                                 horizontal, PixelSize(work.settings.pixelSizeY), roundness);
        if (y < seedY - work.padY || y > seedY + work.padY) {
            return pixel;
        }
    } else {
        const auto nearestRow = work.columnNearest != 0
            ? Scratch(work.columnNearest)[Offset(row, column, columns)] : -1;
        hasSeed = nearestRow >= 0;
        if (!hasSeed && !work.joinPatches) {
            return pixel;
        }
        const auto nearestColumn = hasSeed ? Scratch(work.rowNearest)[Offset(nearestRow, column, columns)] : -1;
        seedX = static_cast<Coordinate>(work.source.originX) + nearestColumn;
        seedY = static_cast<Coordinate>(work.seeds.top) + nearestRow;
        // Concave-only patches can augment any base profile, including the
        // axial square profile, and can cover pixels beyond the seed band.
        if (work.joinPatches) {
            join = JoinAt(work, x, y, PixelSize(work.settings.pixelSizeX), PixelSize(work.settings.pixelSizeY),
                          width, Positive(work.settings.feather));
        }
    }
    if (work.traceCorners || roundness == 1.0) {
        return CompositeStroke<CornerProfile::Round>(work, pixel, x, y, seedX, seedY, width, opacity,
                                                     roundness, hasSeed, join);
    }
    if (roundness == 0.0) {
        return CompositeStroke<CornerProfile::Square>(work, pixel, x, y, seedX, seedY, width, opacity,
                                                      roundness, hasSeed, join);
    }
    return CompositeStroke<CornerProfile::RoundedSquare>(work, pixel, x, y, seedX, seedY, width, opacity,
                                                         roundness, hasSeed, join);
}

// Reduce each row to nonzero bounds and a count of exactly opaque pixels.
// Hidden RGB outside these bounds is still preserved by StrokeCompose.
template<bool IncludeGap>
__device__ void AnalyzeRows(const Work& work)
{
    using stroke::cuda::AlphaGap;
    using stroke::cuda::AlphaSpan;
    using stroke::cuda::alphaRowThreads;
    __shared__ AlphaSpan runs[alphaRowThreads];
    __shared__ AlphaGap gaps[alphaRowThreads];
    const auto lane = static_cast<Index>(threadIdx.x);
    const auto row = static_cast<Index>(blockIdx.y);
    const auto y = static_cast<Coordinate>(work.source.originY) + row;
    const auto* pixels = PixelAt(work.source, work.source.originX, y);
    AlphaSpan run{work.source.width, 0, 0};
    AlphaGap gap{work.source.width, 0};
    for (Index x = lane; x < work.source.width; x += alphaRowThreads) {
        const auto alpha = pixels[x].alpha;
        if (alpha != 0.0f) {
            run.left = Min(run.left, x);
            run.right = x + 1;
            run.opaquePixels += alpha == 1.0f;
        }
        if constexpr (IncludeGap) {
            const auto previous = x > 0 && pixels[x - 1].alpha != 0.0f;
            if (alpha != 0.0f && alpha != 1.0f) {
                gap.firstEnd = -1;
            } else if (!previous && alpha != 0.0f) {
                gap.lastStart = x;
            } else if (previous && alpha == 0.0f) {
                gap.firstEnd = Min(gap.firstEnd, x);
            }
        }
    }
    runs[lane] = run;
    if constexpr (IncludeGap) {
        gaps[lane] = gap;
    }
    for (Index stride = alphaRowThreads / 2; stride; stride /= 2) {
        __syncthreads();
        if (lane < stride) {
            const auto other = runs[lane + stride];
            run.left = Min(run.left, other.left);
            run.right = Max(run.right, other.right);
            run.opaquePixels += other.opaquePixels;
            runs[lane] = run;
            if constexpr (IncludeGap) {
                gap.firstEnd = Min(gap.firstEnd, gaps[lane + stride].firstEnd);
                gap.lastStart = Max(gap.lastStart, gaps[lane + stride].lastStart);
                gaps[lane] = gap;
            }
        }
    }
    if (lane == 0) {
        auto* rows = reinterpret_cast<AlphaSpan*>(work.joinAlpha);
        rows[row] = run.right ? run : AlphaSpan{};
        if constexpr (IncludeGap) {
            reinterpret_cast<AlphaGap*>(rows + work.source.height)[row] = gap;
        }
    }
}

}  // namespace

extern "C" __global__ void StrokeAnalyzeRows(Work work)
{
    AnalyzeRows<false>(work);
}

extern "C" __global__ void StrokeAnalyzeRuns(Work work)
{
    AnalyzeRows<true>(work);
}

extern "C" __global__ void StrokeExtractAlpha(Work work)
{
    const auto column = static_cast<Index>(blockIdx.x * blockDim.x + threadIdx.x);
    const auto row = static_cast<Index>(blockIdx.y * blockDim.y + threadIdx.y);
    if (column >= work.source.width || row >= work.source.height) {
        return;
    }
    const auto x = static_cast<Coordinate>(work.source.originX) + column;
    const auto y = static_cast<Coordinate>(work.source.originY) + row;
    reinterpret_cast<float*>(work.joinAlpha)[Offset(row, column, work.source.width)] = PixelAt(work.source, x, y)->alpha;
}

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
    const auto roundness = Unit(work.settings.cornerRoundness);
    if (work.traceCorners != 0) {
        FindColumnSeeds<CornerProfile::Round>(work, column, columns, roundness);
    } else if (roundness == 0.0) {
        FindColumnSeeds<CornerProfile::Square>(work, column, columns, roundness);
    } else if (roundness == 1.0) {
        FindColumnSeeds<CornerProfile::Round>(work, column, columns, roundness);
    } else {
        FindColumnSeeds<CornerProfile::RoundedSquare>(work, column, columns, roundness);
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
