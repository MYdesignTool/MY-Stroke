#pragma once

#include "StrokeJoinCoverage.h"
#include "StrokeMiter.h"
#include "StrokeRender.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace stroke::miter {

struct PreparedJoins {
    bool traceCorners = false;
    std::vector<JoinCoverage> patches;
};

// CPU-only contour tracing shared by the software renderer and CUDA preparation.
// The reader returns normalized alpha from the original, unsharpened source.
template<class ReadAlpha>
PreparedJoins PrepareJoins(std::int64_t sourceLeft, std::int64_t sourceTop,
                           std::int64_t sourceRight, std::int64_t sourceBottom,
                           std::int64_t outputLeft, std::int64_t outputTop,
                           std::int64_t outputRight, std::int64_t outputBottom,
                           const Settings& settings, ReadAlpha readAlpha)
{
    if (!UsesContourCorners(settings) || sourceLeft >= sourceRight || sourceTop >= sourceBottom) {
        return {};
    }

    const auto scaleX = coverage::PixelSize(settings.pixelSizeX);
    const auto scaleY = coverage::PixelSize(settings.pixelSizeY);
    const auto threshold = coverage::Unit(settings.alphaThreshold / 255.0);
    const auto recovery = VertexRecovery(settings.width, scaleX, scaleY);
    const auto joins = FindJoins(sourceLeft, sourceTop, sourceRight, sourceBottom, scaleX, scaleY,
                                 threshold, recovery, readAlpha);
    const auto axisAligned = [](const Point& normal) {
        return std::abs(normal.x) < 1.0e-4 || std::abs(normal.y) < 1.0e-4;
    };
    // The separable profiles already produce the exact joins of an axial contour.
    if (!joins.empty() && std::all_of(joins.begin(), joins.end(), [&](const Join& join) {
            return axisAligned(join.firstNormal) && axisAligned(join.lastNormal);
        })) {
        return {};
    }

    PreparedJoins prepared;
    prepared.traceCorners = true;
    prepared.patches.reserve(joins.size());
    const auto reach = coverage::Positive(settings.width) + coverage::Positive(settings.feather);
    const auto radius = coverage::Unit(settings.cornerRoundness);
    const auto limit = MiterLimit(reach, scaleX, scaleY);
    for (const auto& join : joins) {
        const auto axisX = join.axis.x;
        const auto axisY = join.axis.y;
        const auto normalX = join.tangentX;
        const auto normalY = std::sqrt(std::max(0.0, 1.0 - normalX * normalX));
        const auto naturalLength = 1.0 / normalX;
        const auto length = std::min(naturalLength, limit);
        const auto center = (1.0 - radius) * length;
        const auto across = naturalLength > limit ? (1.0 - radius) * (1.0 - limit * normalX) / normalY : 0.0;
        const auto capSlope = (across + radius * normalY) / (center + radius * normalX);
        const auto spreadX = std::abs(axisY) * across + radius;
        const auto spreadY = std::abs(axisX) * across + radius;
        const auto minX = join.vertex.x + reach * std::min(-1.0, axisX * center - spreadX);
        const auto maxX = join.vertex.x + reach * std::max(1.0, axisX * center + spreadX);
        const auto minY = join.vertex.y + reach * std::min(-1.0, axisY * center - spreadY);
        const auto maxY = join.vertex.y + reach * std::max(1.0, axisY * center + spreadY);
        const auto left = std::max(static_cast<double>(outputLeft), std::floor(minX / scaleX));
        const auto right = std::min(static_cast<double>(outputRight), std::ceil(maxX / scaleX));
        const auto top = std::max(static_cast<double>(outputTop), std::floor(minY / scaleY));
        const auto bottom = std::min(static_cast<double>(outputBottom), std::ceil(maxY / scaleY));
        constexpr auto lowest = static_cast<double>(std::numeric_limits<int>::min());
        constexpr auto highest = static_cast<double>(std::numeric_limits<int>::max());
        // CUDA's image bounds use signed 32-bit coordinates.
        if (left >= right || top >= bottom || left < lowest || top < lowest ||
            right > highest || bottom > highest) {
            continue;
        }
        prepared.patches.push_back({join.vertex.x, join.vertex.y, axisX, axisY, center, across, normalX,
                                    normalY, capSlope, radius, join.sourceX, join.sourceY,
                                    static_cast<int>(left), static_cast<int>(top),
                                    static_cast<int>(right), static_cast<int>(bottom)});
    }
    return prepared;
}

}  // namespace stroke::miter
