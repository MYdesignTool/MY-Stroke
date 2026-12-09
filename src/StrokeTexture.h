#pragma once

#if defined(__CUDACC_RTC__)
#define STROKE_TEXTURE_INLINE __device__ __forceinline__
#define STROKE_TEXTURE_SAMPLE __device__ __noinline__
#else
#include <cmath>
#define STROKE_TEXTURE_INLINE inline
#define STROKE_TEXTURE_SAMPLE inline
#endif

namespace stroke {

enum class TextureTiling : int {
    Repeat = 1,
    CheckerFlipH,
    CheckerFlipV,
    Unfold,
    Checker180,
    CheckerFlip45,
    Checker90CCW,
    Checker90CW,
    Rosette,
    Random,
};

struct TextureMapping {
    // Homogeneous map from effect render coordinates to texture render coordinates.
    double transform[9];
    int width;
    int height;
    TextureTiling tiling;
    // The same square in original layer pixels can span different sampled widths and heights.
    double squarePitchX;
    double squarePitchY;
};

struct TextureSample {
    float red;
    float green;
    float blue;
    float alpha;
};

namespace texture {

STROKE_TEXTURE_INLINE double Wrapped(double coordinate, double size)
{
#if defined(__CUDACC_RTC__)
    const double remainder = fmod(coordinate, size);
#else
    const double remainder = std::fmod(coordinate, size);
#endif
    const double positive = remainder < 0.0 ? remainder + size : remainder;
    return positive == size ? 0.0 : positive;
}

STROKE_TEXTURE_INLINE double Floor(double coordinate)
{
#if defined(__CUDACC_RTC__)
    return floor(coordinate);
#else
    return std::floor(coordinate);
#endif
}

STROKE_TEXTURE_INLINE bool IsFinite(double coordinate)
{
#if defined(__CUDACC_RTC__)
    return isfinite(coordinate);
#else
    return std::isfinite(coordinate);
#endif
}

STROKE_TEXTURE_INLINE TextureSample Blend(const TextureSample (&taps)[4], double fx, double fy)
{
    const double weights[] = {(1.0 - fx) * (1.0 - fy), fx * (1.0 - fy),
                              (1.0 - fx) * fy, fx * fy};
    double alpha = 0.0;
    double red = 0.0;
    double green = 0.0;
    double blue = 0.0;
    for (int i = 0; i < 4; ++i) {
        const auto weight = taps[i].alpha * weights[i];
        if (weight > 0.0) {
            alpha += weight;
            red += weight * taps[i].red;
            green += weight * taps[i].green;
            blue += weight * taps[i].blue;
        }
    }
    if (!(alpha > 0.0)) {
        return {};
    }
    return {static_cast<float>(red / alpha), static_cast<float>(green / alpha),
            static_cast<float>(blue / alpha), static_cast<float>(alpha)};
}

template<class ReadPixel>
STROKE_TEXTURE_SAMPLE TextureSample SampleGrid(double u, double v, int width, int height,
                                               bool wrapEdges, const ReadPixel& readPixel)
{
    const int x0 = static_cast<int>(u);
    const int y0 = static_cast<int>(v);
    const double fx = u - x0;
    const double fy = v - y0;
    if (fx == 0.0 && fy == 0.0) {
        return readPixel(x0, y0);
    }
    const int x1 = x0 + 1 < width ? x0 + 1 : (wrapEdges ? 0 : x0);
    const int y1 = y0 + 1 < height ? y0 + 1 : (wrapEdges ? 0 : y0);
    const TextureSample taps[] = {readPixel(x0, y0), readPixel(x1, y0),
                                  readPixel(x0, y1), readPixel(x1, y1)};
    return Blend(taps, fx, fy);
}

enum Orientation : unsigned {
    Identity = 0,
    FlipH = 1,
    FlipV = 2,
    SwapAxes = 4,
    TurnHalf = FlipH | FlipV,
    TurnCCW = SwapAxes | FlipH,
    TurnCW = SwapAxes | FlipV,
};

STROKE_TEXTURE_INLINE unsigned TileHash(double column, double row)
{
    // The fixed 32-bit hash makes negative tiles and parallel frames deterministic.
    constexpr double period = 4294967296.0;
    const auto x = static_cast<unsigned>(Wrapped(column, period));
    const auto y = static_cast<unsigned>(Wrapped(row, period));
    auto value = (x * 0x9e3779b9u) ^ (y * 0x85ebca6bu) ^ 0x9e3779b9u;
    value = (value ^ (value >> 16)) * 0x7feb352du;
    value = (value ^ (value >> 15)) * 0x846ca68bu;
    return value ^ (value >> 16);
}

STROKE_TEXTURE_INLINE unsigned TileOrientation(TextureTiling mode, double column, double row)
{
    if (mode == TextureTiling::Random) {
        constexpr unsigned orientations[] = {Identity, FlipH, FlipV, TurnHalf, TurnCW, TurnCCW};
        return orientations[TileHash(column, row) % 6u];
    }

    const bool oddColumn = column - 2.0 * Floor(column * 0.5) == 1.0;
    const bool oddRow = row - 2.0 * Floor(row * 0.5) == 1.0;
    const bool checker = oddColumn != oddRow;
    switch (mode) {
    case TextureTiling::CheckerFlipH: return checker ? FlipH : Identity;
    case TextureTiling::CheckerFlipV: return checker ? FlipV : Identity;
    case TextureTiling::Unfold: return (oddColumn ? FlipH : Identity) | (oddRow ? FlipV : Identity);
    case TextureTiling::Checker180: return checker ? TurnHalf : Identity;
    case TextureTiling::CheckerFlip45: return checker ? SwapAxes : Identity;
    case TextureTiling::Checker90CCW: return checker ? TurnCCW : Identity;
    case TextureTiling::Checker90CW: return checker ? TurnCW : Identity;
    case TextureTiling::Rosette:
        return oddRow ? (oddColumn ? TurnHalf : TurnCCW) : (oddColumn ? TurnCW : Identity);
    default: return Identity;
    }
}

STROKE_TEXTURE_INLINE double ClampSample(double coordinate, int size)
{
    const auto last = static_cast<double>(size - 1);
    return coordinate < 0.0 ? 0.0 : (coordinate > last ? last : coordinate);
}

struct TileGrid {
    double pitchX;
    double pitchY;
    int width;
    int height;
};

STROKE_TEXTURE_INLINE TileGrid MakeTileGrid(const TextureMapping& mapping)
{
    if (static_cast<int>(mapping.tiling) < static_cast<int>(TextureTiling::CheckerFlip45)) {
        return {static_cast<double>(mapping.width), static_cast<double>(mapping.height),
                mapping.width, mapping.height};
    }
    const double side = mapping.width < mapping.height ? mapping.width : mapping.height;
    const auto pitchX = mapping.squarePitchX > 0.0 && mapping.squarePitchX <= mapping.width
        ? mapping.squarePitchX : side;
    const auto pitchY = mapping.squarePitchY > 0.0 && mapping.squarePitchY <= mapping.height
        ? mapping.squarePitchY : side;
    // Source samples whose centers fall inside the crop can contribute to its filtering.
    const auto columns = static_cast<int>(-Floor(0.5 - pitchX));
    const auto rows = static_cast<int>(-Floor(0.5 - pitchY));
    return {pitchX, pitchY, columns > 0 ? columns : 1, rows > 0 ? rows : 1};
}

template<class ReadPixel>
STROKE_TEXTURE_SAMPLE TextureSample SampleTile(double u, double v, const TileGrid& grid, TextureTiling mode,
                                               double column, double row, const ReadPixel& readPixel)
{
    const auto orientation = TileOrientation(mode, column, row);
    if (orientation & SwapAxes) {
        const auto x = u;
        if (grid.pitchX == grid.pitchY) {
            u = v;
            v = x;
        } else {
            u = (v + 0.5) * (grid.pitchX / grid.pitchY) - 0.5;
            v = (x + 0.5) * (grid.pitchY / grid.pitchX) - 0.5;
        }
    }
    if (orientation & FlipH) {
        u = (grid.pitchX - 1.0) - u;
    }
    if (orientation & FlipV) {
        v = (grid.pitchY - 1.0) - v;
    }
    return SampleGrid(ClampSample(u, grid.width), ClampSample(v, grid.height),
                      grid.width, grid.height, false, readPixel);
}

struct TileAxis {
    double cell;
    double sample;
    double nextCell;
    double nextSample;
    double blend;
};

STROKE_TEXTURE_INLINE TileAxis SampleAxis(double coordinate, double pitch)
{
    if (pitch == Floor(pitch)) {
        const auto base = Floor(coordinate);
        const auto fraction = coordinate - base;
        const auto cell = Floor(base / pitch);
        const auto local = Wrapped(base, pitch);
        if (fraction > 0.0 && local == pitch - 1.0) {
            return {cell, local, cell + 1.0, 0.0, fraction};
        }
        return {cell, local + fraction, cell, local + fraction, 0.0};
    }

    // Filter within each fractional period so distant copies retain the same interpolation and phase.
    const auto edge = coordinate + 0.5;
    const auto cell = Floor(edge / pitch);
    const auto local = Wrapped(edge, pitch);
    const auto half = pitch < 1.0 ? pitch * 0.5 : 0.5;
    if (local < half) {
        return {cell - 1.0, pitch - half - 0.5, cell, half - 0.5, 0.5 + 0.5 * local / half};
    }
    if (local > pitch - half) {
        return {cell, pitch - half - 0.5, cell + 1.0, half - 0.5,
                0.5 * (local - (pitch - half)) / half};
    }
    return {cell, local - 0.5, cell, local - 0.5, 0.0};
}

template<class ReadPixel>
STROKE_TEXTURE_SAMPLE TextureSample Sample(const TextureMapping& mapping, double x, double y,
                                          const ReadPixel& readPixel)
{
    if (mapping.width <= 0 || mapping.height <= 0) {
        return {};
    }

    x += 0.5;
    y += 0.5;
    const auto& m = mapping.transform;
    const auto w = m[6] * x + m[7] * y + m[8];
    if (!(w > 0.0)) {
        return {};
    }
    const auto u = (m[0] * x + m[1] * y + m[2]) / w - 0.5;
    const auto v = (m[3] * x + m[4] * y + m[5]) / w - 0.5;
    const int mode = static_cast<int>(mapping.tiling);
    if (mode <= static_cast<int>(TextureTiling::Repeat) || mode > static_cast<int>(TextureTiling::Random)) {
        const auto wrappedU = Wrapped(u, mapping.width);
        const auto wrappedV = Wrapped(v, mapping.height);
        if (!(wrappedU >= 0.0 && wrappedU < mapping.width && wrappedV >= 0.0 && wrappedV < mapping.height)) {
            return {};
        }
        return SampleGrid(wrappedU, wrappedV, mapping.width, mapping.height, true, readPixel);
    }
    if (!IsFinite(u) || !IsFinite(v)) {
        return {};
    }

    const auto grid = MakeTileGrid(mapping);
    const auto horizontal = SampleAxis(u, grid.pitchX);
    const auto vertical = SampleAxis(v, grid.pitchY);
    const auto readTile = [&](double column, double row, double localX, double localY) {
        return SampleTile(localX, localY, grid, mapping.tiling, column, row, readPixel);
    };
    const auto topLeft = readTile(horizontal.cell, vertical.cell, horizontal.sample, vertical.sample);
    const bool seamX = horizontal.blend > 0.0;
    const bool seamY = vertical.blend > 0.0;
    if (!seamX && !seamY) {
        return topLeft;
    }

    // At a seam, sample each side's orientation before mixing the taps in straight-alpha form.
    const auto topRight = seamX ? readTile(horizontal.nextCell, vertical.cell, horizontal.nextSample, vertical.sample) : topLeft;
    const auto bottomLeft = seamY ? readTile(horizontal.cell, vertical.nextCell, horizontal.sample, vertical.nextSample) : topLeft;
    const auto bottomRight = seamX && seamY
        ? readTile(horizontal.nextCell, vertical.nextCell, horizontal.nextSample, vertical.nextSample) : topLeft;
    const TextureSample taps[] = {topLeft, topRight, bottomLeft, bottomRight};
    return Blend(taps, horizontal.blend, vertical.blend);
}

}  // namespace texture
}  // namespace stroke

#undef STROKE_TEXTURE_INLINE
#undef STROKE_TEXTURE_SAMPLE
