#pragma once

#if defined(__CUDACC__) || defined(__CUDACC_RTC__)
#define MY_STROKE_COVERAGE_INLINE __device__ inline
#else
#include <cmath>
#define MY_STROKE_COVERAGE_INLINE inline
#endif

namespace stroke::coverage {

template<class T>
MY_STROKE_COVERAGE_INLINE T Min(T a, T b) { return b < a ? b : a; }

template<class T>
MY_STROKE_COVERAGE_INLINE T Max(T a, T b) { return a < b ? b : a; }

template<class T>
MY_STROKE_COVERAGE_INLINE T Clamp(T value, T low, T high) { return Min(Max(value, low), high); }

MY_STROKE_COVERAGE_INLINE bool IsFinite(double value)
{
#if defined(__CUDACC__) || defined(__CUDACC_RTC__)
    return isfinite(value);
#else
    return std::isfinite(value);
#endif
}

MY_STROKE_COVERAGE_INLINE double Sqrt(double value)
{
#if defined(__CUDACC__) || defined(__CUDACC_RTC__)
    return sqrt(value);
#else
    return std::sqrt(value);
#endif
}

MY_STROKE_COVERAGE_INLINE double ArcSin(double value)
{
#if defined(__CUDACC__) || defined(__CUDACC_RTC__)
    return asin(value);
#else
    return std::asin(value);
#endif
}

MY_STROKE_COVERAGE_INLINE double Positive(double value)
{
    return IsFinite(value) && value > 0.0 ? value : 0.0;
}

MY_STROKE_COVERAGE_INLINE double PixelSize(double value)
{
    return IsFinite(value) && value > 0.0 ? value : 1.0;
}

MY_STROKE_COVERAGE_INLINE double Unit(double value)
{
    return value > 0.0 ? Min(value, 1.0) : 0.0;
}

MY_STROKE_COVERAGE_INLINE double SmoothStep(double value)
{
    return value * value * (3.0 - 2.0 * value);
}

struct Footprint {
    double nearX;
    double farX;
    double nearY;
    double farY;
};

enum class CornerProfile { Square, Round, RoundedSquare };

template<CornerProfile Profile>
MY_STROKE_COVERAGE_INLINE double EdgeDistance(double x, double y, double roundness)
{
    if constexpr (Profile == CornerProfile::Square) {
        return Max(x, y);
    } else if constexpr (Profile == CornerProfile::Round) {
        return Sqrt(x * x + y * y);
    } else {
        const auto straight = 1.0 - roundness;
        const auto longest = Max(x, y);
        if (Min(x, y) <= straight * longest) {
            return longest;
        }
        // Solve for the radius of a square core plus circular corners passing through (x, y).
        const auto squaredLength = x * x + y * y;
        const auto difference = straight * (x - y);
        const auto discriminant = roundness * roundness * squaredLength - difference * difference;
        return squaredLength / (straight * (x + y) + Sqrt(Max(0.0, discriminant)));
    }
}

// All rows of a binary rectangle have the same nearest column. Match the
// envelope's earliest-row tie break on the flat part of the corner profile,
// including when source-color extension can distinguish two tied seeds.
MY_STROKE_COVERAGE_INLINE long long RectangleSeedY(long long y, long long top, long long bottom,
                                                  double horizontal, double scaleY, double roundness)
{
    if (y <= top || horizontal == 0.0 || roundness == 1.0) {
        return Clamp(y, top, bottom - 1);
    }
    const auto flat = (1.0 - roundness) * horizontal;
    const auto offset = static_cast<long long>(Min(flat / scaleY, static_cast<double>(y - top)));
    auto row = y - offset;
    // Check the boundary after division using the same multiplication as the
    // distance transform. An arc just outside the flat can also round to a tie.
    if (offset * scaleY > flat) {
        ++row;
    }
    if (row > top) {
        const auto previous = (y - row + 1) * scaleY;
        if (previous <= flat || (roundness > 0.0 &&
            EdgeDistance<CornerProfile::RoundedSquare>(horizontal, previous, roundness) <= horizontal)) {
            --row;
        }
    }
    return Min(row, bottom - 1);
}

MY_STROKE_COVERAGE_INLINE double CircleHeight(double squaredRadius, double x)
{
    return Sqrt(Max(0.0, squaredRadius - x * x));
}

MY_STROKE_COVERAGE_INLINE double CircleIntegral(double x, double radius, double squaredRadius)
{
    return 0.5 * (x * CircleHeight(squaredRadius, x) + squaredRadius * ArcSin(Unit(x / radius)));
}

template<CornerProfile Profile>
MY_STROKE_COVERAGE_INLINE double HardCoverage(const Footprint& pixel, double radius,
                                              double nearest, double farthest, double roundness)
{
    if (radius <= nearest) {
        return 0.0;
    }
    if (radius >= farthest) {
        return 1.0;
    }
    const auto width = pixel.farX - pixel.nearX;
    const auto height = pixel.farY - pixel.nearY;
    if constexpr (Profile == CornerProfile::Square) {
        const auto x = Unit((radius - pixel.nearX) / width);
        const auto y = Unit((radius - pixel.nearY) / height);
        return x * y;
    } else if constexpr (Profile == CornerProfile::Round) {
        // Integrate the circular part of the seed rectangle's expansion within this pixel.
        const auto squaredRadius = radius * radius;
        const auto flatRight = Clamp(CircleHeight(squaredRadius, pixel.farY), pixel.nearX, pixel.farX);
        const auto curveRight = Min(pixel.farX, CircleHeight(squaredRadius, pixel.nearY));
        const auto area = (flatRight - pixel.nearX) * height + CircleIntegral(curveRight, radius, squaredRadius)
            - CircleIntegral(flatRight, radius, squaredRadius) - pixel.nearY * (curveRight - flatRight);
        return Unit(area / (width * height));
    } else {
        // Split the pixel into the core, two straight strips and the quarter-circle at the corner.
        const auto inset = radius * (1.0 - roundness);
        const auto corner = radius * roundness;
        const auto coreWidth = Clamp(inset - pixel.nearX, 0.0, width);
        const auto coreHeight = Clamp(inset - pixel.nearY, 0.0, height);
        const auto arcWidth = width - coreWidth;
        const auto arcHeight = height - coreHeight;
        const auto arcX = Max(0.0, pixel.nearX - inset);
        const auto arcY = Max(0.0, pixel.nearY - inset);
        auto area = coreWidth * coreHeight + coreHeight * Clamp(corner - arcX, 0.0, arcWidth)
            + coreWidth * Clamp(corner - arcY, 0.0, arcHeight);
        if (arcWidth > 0.0 && arcHeight > 0.0) {
            const Footprint arc{arcX, arcX + arcWidth, arcY, arcY + arcHeight};
            const auto near = EdgeDistance<CornerProfile::Round>(arc.nearX, arc.nearY, roundness);
            const auto far = EdgeDistance<CornerProfile::Round>(arc.farX, arc.farY, roundness);
            area += arcWidth * arcHeight * HardCoverage<CornerProfile::Round>(arc, corner, near, far, roundness);
        }
        return Unit(area / (width * height));
    }
}

MY_STROKE_COVERAGE_INLINE double FeatherIntegral(double t)
{
    return t - t * t * t * (1.0 - t * 0.5);
}

MY_STROKE_COVERAGE_INLINE double AxisCoverage(double near, double scale, double width, double feather)
{
    const auto hard = Unit((width - near) / scale);
    if (feather == 0.0) {
        return hard;
    }
    // Integrate the feather's smoothstep over a pixel crossing a straight edge.
    const auto from = Unit((near - width) / feather);
    const auto to = Unit((near + scale - width) / feather);
    const auto strength = Unit(width / scale);
    return Unit(hard + strength * feather * (FeatherIntegral(to) - FeatherIntegral(from)) / scale);
}

template<CornerProfile Profile>
MY_STROKE_COVERAGE_INLINE double FeatherSample(const Footprint& pixel, double nearest, double farthest,
                                               double t, double width, double feather, double roundness)
{
    const auto radius = width + feather * t;
    return 6.0 * t * (1.0 - t) * HardCoverage<Profile>(pixel, radius, nearest, farthest, roundness);
}

template<CornerProfile Profile>
MY_STROKE_COVERAGE_INLINE double StrokeCoverage(double x, double y, double scaleX, double scaleY,
                                                double width, double feather, double roundness)
{
    if (x == 0.0 && y == 0.0) {
        return Unit(width / Min(scaleX, scaleY));
    }
    if (x == 0.0) {
        return AxisCoverage(y - scaleY, scaleY, width, feather);
    }
    if (y == 0.0) {
        return AxisCoverage(x - scaleX, scaleX, width, feather);
    }

    const Footprint pixel{x - scaleX, x, y - scaleY, y};
    const auto nearest = EdgeDistance<Profile>(pixel.nearX, pixel.nearY, roundness);
    if (nearest >= width + feather) {
        return 0.0;
    }
    const auto farthest = EdgeDistance<Profile>(pixel.farX, pixel.farY, roundness);
    if (feather == 0.0 || farthest <= width) {
        return HardCoverage<Profile>(pixel, width, nearest, farthest, roundness);
    }

    // Integrate the feather over concentric radii with three Gauss-Legendre samples.
    const auto from = Unit((nearest - width) / feather);
    const auto to = Unit((farthest - width) / feather);
    const auto half = (to - from) * 0.5;
    const auto middle = (from + to) * 0.5;
    constexpr double node = 0.7745966692414834;
    const auto before = FeatherSample<Profile>(pixel, nearest, farthest, middle - half * node, width, feather, roundness);
    const auto after = FeatherSample<Profile>(pixel, nearest, farthest, middle + half * node, width, feather, roundness);
    const auto center = FeatherSample<Profile>(pixel, nearest, farthest, middle, width, feather, roundness);
    const auto partial = (5.0 / 9.0) * (before + after) + (8.0 / 9.0) * center;
    const auto feathered = Unit(1.0 - SmoothStep(to) + half * partial);
    // Limit the soft extension of strokes that are thinner than one sample.
    const auto pitch = [&] {
        if constexpr (Profile == CornerProfile::RoundedSquare) {
            const auto straight = 1.0 - roundness;
            const auto inset = straight * farthest;
            if (Min(x, y) <= inset) {
                return x >= y ? scaleX : scaleY;
            }
            // Project the sample size along the local gradient of the rounded-square distance.
            const auto arcX = x - inset;
            const auto arcY = y - inset;
            return (arcX * scaleX + arcY * scaleY)
                / (straight * (arcX + arcY) + roundness * roundness * farthest);
        } else {
            return Profile == CornerProfile::Square ? (x >= y ? scaleX : scaleY) : (x * scaleX + y * scaleY) / farthest;
        }
    }();
    const auto hard = HardCoverage<Profile>(pixel, width, nearest, farthest, roundness);
    return hard + Unit(width / pitch) * (feathered - hard);
}

MY_STROKE_COVERAGE_INLINE double Abs(double value)
{
    return value < 0.0 ? -value : value;
}

MY_STROKE_COVERAGE_INLINE bool FractionalAlpha(double alpha)
{
    return alpha > 0.0 && alpha < 1.0;
}

template<class SampleAlpha>
MY_STROKE_COVERAGE_INLINE bool CanRefineHorizontalReach(int direction, SampleAlpha sample)
{
    // Near the horizontal cutoff, only a continuous alpha contour can add coverage.
    for (int row = -1; row <= 1; ++row) {
        if (FractionalAlpha(sample(0, row)) || FractionalAlpha(sample(direction, row))) {
            return true;
        }
    }
    return false;
}

template<CornerProfile Profile, class SampleAlpha>
MY_STROKE_COVERAGE_INLINE double ContourAdjustment(double dx, double dy, double scaleX, double scaleY,
                                                   double threshold, double roundness, SampleAlpha sample)
{
    const auto steps = Max(Abs(dx), Abs(dy));
    const auto rayX = Abs(dx) / steps;
    const auto rayY = Abs(dy) / steps;
    const int stepX = dx < 0.0 ? -1 : 1;
    const int stepY = dy < 0.0 ? -1 : 1;
    const auto center = sample(0, 0);
    const auto horizontal = rayX > 0.0 ? sample(stepX, 0) : center;
    const auto vertical = rayY > 0.0 ? sample(0, stepY) : center;
    const auto diagonal = rayX > 0.0 && rayY > 0.0 ? sample(stepX, stepY) : center;
    if (!FractionalAlpha(center) && !FractionalAlpha(horizontal) &&
        !FractionalAlpha(vertical) && !FractionalAlpha(diagonal)) {
        return 0.0;
    }
    // A lone translucent sample can be a small object instead of the edge of a larger one.
    const bool horizontalRay = Abs(dx) >= Abs(dy);
    if (horizontalRay ? (sample(0, -1) <= 0.0 && sample(0, 1) <= 0.0)
                      : (sample(-1, 0) <= 0.0 && sample(1, 0) <= 0.0)) {
        return 0.0;
    }

    // Restrict the local bilinear alpha patch to the ray from the seed toward the sample.
    const auto linear = rayX * (horizontal - center) + rayY * (vertical - center);
    const auto quadratic = rayX * rayY * (center - horizontal - vertical + diagonal);
    if (center + linear + quadratic > threshold || (linear == 0.0 && quadratic == 0.0)) {
        return 0.0;
    }

    double crossing;
    if (quadratic == 0.0) {
        crossing = Unit((threshold - center) / linear);
    } else {
        double inside = 0.0;
        double outside = 1.0;
        for (int step = 0; step < 10; ++step) {
            const auto midpoint = (inside + outside) * 0.5;
            if (center + midpoint * (linear + midpoint * quadratic) >= threshold) {
                inside = midpoint;
            } else {
                outside = midpoint;
            }
        }
        crossing = (inside + outside) * 0.5;
    }
    // The hard seed rectangle starts halfway along the same ray.
    return (crossing - 0.5) * EdgeDistance<Profile>(rayX * scaleX, rayY * scaleY, roundness);
}

template<CornerProfile Profile>
MY_STROKE_COVERAGE_INLINE bool WithinRadius(double x, double y, double radius, double roundness)
{
    if constexpr (Profile == CornerProfile::Square) {
        return Max(x, y) < radius;
    } else if constexpr (Profile == CornerProfile::Round) {
        return x * x + y * y < radius * radius;
    } else {
        const auto inset = radius * (1.0 - roundness);
        const auto corner = radius * roundness;
        const auto arcX = Max(0.0, x - inset);
        const auto arcY = Max(0.0, y - inset);
        return arcX * arcX + arcY * arcY < corner * corner;
    }
}

template<CornerProfile Profile, class SampleAlpha>
MY_STROKE_COVERAGE_INLINE double ContouredStrokeCoverage(double dx, double dy, double scaleX, double scaleY,
                                                        double width, double feather, double threshold,
                                                        double roundness, SampleAlpha sample)
{
    const auto x = Abs(dx) * scaleX;
    const auto y = Abs(dy) * scaleY;
    if (x == 0.0 && y == 0.0) {
        return StrokeCoverage<Profile>(x, y, scaleX, scaleY, width, feather, roundness);
    }

    // Only the outer band can change after the at-most-half-pixel-diameter correction.
    const auto guard = (scaleX + scaleY) * 0.5;
    if (width > guard && WithinRadius<Profile>(x, y, width - guard, roundness)) {
        return 1.0;
    }
    if (!WithinRadius<Profile>(Max(0.0, x - scaleX), Max(0.0, y - scaleY), width + feather + guard, roundness)) {
        return 0.0;
    }

    const auto refinedWidth = width + ContourAdjustment<Profile>(dx, dy, scaleX, scaleY, threshold, roundness, sample);
    return refinedWidth > 0.0 ? StrokeCoverage<Profile>(x, y, scaleX, scaleY, refinedWidth, feather, roundness) : 0.0;
}

}  // namespace stroke::coverage

#undef MY_STROKE_COVERAGE_INLINE
