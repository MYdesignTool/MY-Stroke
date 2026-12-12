#pragma once

#include "StrokeCoverage.h"

#if defined(__CUDACC__) || defined(__CUDACC_RTC__)
#define MY_STROKE_JOIN_INLINE __device__ inline
#else
#include <type_traits>
#define MY_STROKE_JOIN_INLINE inline
#endif

namespace stroke::miter {

// Unit-radius join: the convex hull of the original round join and the disks
// at the end of the miter. An unclipped miter has one disk on its axis.
struct JoinCoverage {
    double vertexX;
    double vertexY;
    double axisX;
    double axisY;
    double center;
    double centerAcross;
    double normalX;
    double normalY;
    double capSlope;
    double radius;
    long long sourceX;
    long long sourceY;
    int left;
    int top;
    int right;
    int bottom;
    // For a concave join the center and radius describe the tangent circle
    // at unit stroke width. This denominator is its center² minus radius².
    double filletDenominator;

    MY_STROKE_JOIN_INLINE bool IsConcave() const { return filletDenominator > 0.0; }

    MY_STROKE_JOIN_INLINE double Distance(double absoluteX, double absoluteY) const
    {
        const auto x = absoluteX - vertexX;
        const auto y = absoluteY - vertexY;
        const auto along = x * axisX + y * axisY;
        const auto lateral = x * axisY - y * axisX;
        const auto across = coverage::Abs(lateral);
        if (IsConcave()) {
            // Invert |center * d - point| = radius * d on the near side
            // of the circle. Its distance meets the original edges
            // tangentially and also drives the distance gradient.
            const auto mid = centerAcross * along / (center - radius * normalX);
            if (along <= 0.0 || coverage::Abs(lateral - mid) > along * capSlope) {
                return 1.0e30;
            }
            const auto cross = center * lateral - centerAcross * along;
            const auto discriminant = radius * radius * (along * along + lateral * lateral) - cross * cross;
            return (center * along + centerAcross * lateral +
                    coverage::Sqrt(coverage::Max(0.0, discriminant))) / filletDenominator;
        }
        const auto squaredLength = x * x + y * y;
        if (along <= 0.0 || along * along <= normalX * normalX * squaredLength) {
            return coverage::Sqrt(squaredLength);
        }
        if (across > along * capSlope) {
            return along * normalX + across * normalY;
        }
        const auto face = center + radius;
        if (radius == 0.0 || across * face <= along * centerAcross) {
            return along / face;
        }
        // Solve the outer arc's tangency equation for the smallest offset
        // radius whose end disk reaches this point. Use the stable root.
        const auto cross = center * across - centerAcross * along;
        const auto discriminant = radius * radius * squaredLength - cross * cross;
        return squaredLength / (center * along + centerAcross * across +
                                coverage::Sqrt(coverage::Max(0.0, discriminant)));
    }

    MY_STROKE_JOIN_INLINE double PixelCoverage(double x, double y, double scaleX, double scaleY,
                                              double width, double feather, double distance) const
    {
        // The unit join contains the unit circle, so its distance cannot change
        // by more than the physical half-diagonal of this sample.
        const auto halfDiagonal = 0.5 * (scaleX + scaleY);
        if (distance + halfDiagonal <= width) {
            return 1.0;
        }
        if (distance - halfDiagonal >= width + feather) {
            return 0.0;
        }
        double sum = 0.0;
        // Integrate only near the outline. Subpixel samples keep slanted
        // tangents and the curved tip antialiased at every slider setting.
        constexpr double offsets[] = {-0.375, -0.125, 0.125, 0.375};
        for (const auto dy : offsets) {
            for (const auto dx : offsets) {
                const auto sample = Distance(x + dx * scaleX, y + dy * scaleY);
                if (sample <= width) {
                    sum += 1.0;
                } else if (feather > 0.0) {
                    sum += 1.0 - coverage::SmoothStep(coverage::Unit((sample - width) / feather));
                }
            }
        }
        return sum / 16.0;
    }
};

static_assert(sizeof(JoinCoverage) == 120 && alignof(JoinCoverage) == 8);
#if !defined(__CUDACC__) && !defined(__CUDACC_RTC__)
static_assert(std::is_standard_layout_v<JoinCoverage> && std::is_trivial_v<JoinCoverage>);
#endif

}  // namespace stroke::miter

#undef MY_STROKE_JOIN_INLINE
