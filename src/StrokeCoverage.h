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

template<bool Square>
MY_STROKE_COVERAGE_INLINE double EdgeDistance(double x, double y)
{
    if constexpr (Square) {
        return Max(x, y);
    } else {
        return Sqrt(x * x + y * y);
    }
}

MY_STROKE_COVERAGE_INLINE double CircleHeight(double squaredRadius, double x)
{
    return Sqrt(Max(0.0, squaredRadius - x * x));
}

MY_STROKE_COVERAGE_INLINE double CircleIntegral(double x, double radius, double squaredRadius)
{
    return 0.5 * (x * CircleHeight(squaredRadius, x) + squaredRadius * ArcSin(Unit(x / radius)));
}

template<bool Square>
MY_STROKE_COVERAGE_INLINE double HardCoverage(const Footprint& pixel, double radius,
                                              double nearest, double farthest)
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
        // Integrate the circular part of the seed rectangle's expansion within this pixel.
        const auto squaredRadius = radius * radius;
        const auto flatRight = Clamp(CircleHeight(squaredRadius, pixel.farY), pixel.nearX, pixel.farX);
        const auto curveRight = Min(pixel.farX, CircleHeight(squaredRadius, pixel.nearY));
        const auto area = (flatRight - pixel.nearX) * height + CircleIntegral(curveRight, radius, squaredRadius)
            - CircleIntegral(flatRight, radius, squaredRadius) - pixel.nearY * (curveRight - flatRight);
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

template<bool Square>
MY_STROKE_COVERAGE_INLINE double FeatherSample(const Footprint& pixel, double nearest, double farthest,
                                               double t, double width, double feather)
{
    const auto radius = width + feather * t;
    return 6.0 * t * (1.0 - t) * HardCoverage<Square>(pixel, radius, nearest, farthest);
}

template<bool Square>
MY_STROKE_COVERAGE_INLINE double StrokeCoverage(double x, double y, double scaleX, double scaleY,
                                                double width, double feather)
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
    const auto nearest = EdgeDistance<Square>(pixel.nearX, pixel.nearY);
    if (nearest >= width + feather) {
        return 0.0;
    }
    const auto farthest = EdgeDistance<Square>(pixel.farX, pixel.farY);
    if (feather == 0.0 || farthest <= width) {
        return HardCoverage<Square>(pixel, width, nearest, farthest);
    }

    // Integrate the feather over concentric radii with three Gauss-Legendre samples.
    const auto from = Unit((nearest - width) / feather);
    const auto to = Unit((farthest - width) / feather);
    const auto half = (to - from) * 0.5;
    const auto middle = (from + to) * 0.5;
    constexpr double node = 0.7745966692414834;
    const auto before = FeatherSample<Square>(pixel, nearest, farthest, middle - half * node, width, feather);
    const auto after = FeatherSample<Square>(pixel, nearest, farthest, middle + half * node, width, feather);
    const auto center = FeatherSample<Square>(pixel, nearest, farthest, middle, width, feather);
    const auto partial = (5.0 / 9.0) * (before + after) + (8.0 / 9.0) * center;
    const auto feathered = Unit(1.0 - SmoothStep(to) + half * partial);
    // Limit the soft extension of strokes that are thinner than one sample.
    const auto pitch = Square ? (x >= y ? scaleX : scaleY) : (x * scaleX + y * scaleY) / farthest;
    const auto hard = HardCoverage<Square>(pixel, width, nearest, farthest);
    return hard + Unit(width / pitch) * (feathered - hard);
}

}  // namespace stroke::coverage

#undef MY_STROKE_COVERAGE_INLINE
