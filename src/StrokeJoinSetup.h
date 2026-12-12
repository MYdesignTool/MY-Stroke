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
    bool hasConcave = false;
    std::vector<JoinCoverage> patches;
};

// CPU-only contour tracing shared by the software renderer and CUDA preparation.
// The reader returns source alpha in unit scale. Clipping is deferred to contour samples.
template<class ReadAlpha>
PreparedJoins PrepareJoins(std::int64_t sourceLeft, std::int64_t sourceTop,
                           std::int64_t sourceRight, std::int64_t sourceBottom,
                           std::int64_t outputLeft, std::int64_t outputTop,
                           std::int64_t outputRight, std::int64_t outputBottom,
                           const Settings& settings, ReadAlpha readAlpha)
{
    const bool convex = UsesContourCorners(settings);
    const bool concave = UsesConcaveCorners(settings);
    if ((!convex && !concave) || sourceLeft >= sourceRight || sourceTop >= sourceBottom) {
        return {};
    }

    const auto scaleX = coverage::PixelSize(settings.pixelSizeX);
    const auto scaleY = coverage::PixelSize(settings.pixelSizeY);
    const auto threshold = coverage::Unit(settings.alphaThreshold / 255.0);
    const auto recovery = VertexRecovery(settings.width, scaleX, scaleY);
    std::vector<Fillet> fillets;
    const auto joins = FindJoins(sourceLeft, sourceTop, sourceRight, sourceBottom, scaleX, scaleY,
                                 threshold, recovery, readAlpha, concave ? &fillets : nullptr, convex);
    const auto axisAligned = [](const Point& normal) {
        return std::abs(normal.x) < 1.0e-4 || std::abs(normal.y) < 1.0e-4;
    };
    // The separable profiles already produce the exact joins of an axial contour.
    const bool axial = !joins.empty() && std::all_of(joins.begin(), joins.end(), [&](const Join& join) {
            return axisAligned(join.firstNormal) && axisAligned(join.lastNormal);
        });

    PreparedJoins prepared;
    prepared.traceCorners = convex && !axial;
    prepared.patches.reserve((prepared.traceCorners ? joins.size() : 0) + fillets.size());
    const auto reach = coverage::Positive(settings.width) + coverage::Positive(settings.feather);
    const auto radius = coverage::Unit(settings.cornerRoundness);
    const auto limit = MiterLimit(reach, scaleX, scaleY);
    const auto add = [&](JoinCoverage patch, double minX, double minY, double maxX, double maxY) {
        const auto left = std::max(static_cast<double>(outputLeft), std::floor(minX / scaleX));
        const auto right = std::min(static_cast<double>(outputRight), std::ceil(maxX / scaleX));
        const auto top = std::max(static_cast<double>(outputTop), std::floor(minY / scaleY));
        const auto bottom = std::min(static_cast<double>(outputBottom), std::ceil(maxY / scaleY));
        constexpr auto lowest = static_cast<double>(std::numeric_limits<int>::min());
        constexpr auto highest = static_cast<double>(std::numeric_limits<int>::max());
        if (left >= right || top >= bottom || left < lowest || top < lowest ||
            right > highest || bottom > highest) {
            return;
        }
        patch.left = static_cast<int>(left);
        patch.top = static_cast<int>(top);
        patch.right = static_cast<int>(right);
        patch.bottom = static_cast<int>(bottom);
        prepared.hasConcave |= patch.IsConcave();
        prepared.patches.push_back(patch);
    };
    for (const auto& fillet : fillets) {
        const auto c = fillet.cosine;
        const auto s = std::sqrt(std::max(0.0, 1.0 - c * c));
        if (!(c > 0.0 && s > 0.0)) {
            continue;
        }
        const auto& axis = fillet.axis;
        // A rotated edge can be farther than one width from the source
        // under a square or partially rounded distance profile. Offset
        // each side by the support of that profile along its own normal.
        const auto support = [&](double side) {
            if (prepared.traceCorners || radius == 1.0) {
                return 1.0;
            }
            const auto nx = c * axis.x + side * axis.y;
            const auto ny = c * axis.y - side * axis.x;
            return radius + (1.0 - radius) * (std::abs(nx) + std::abs(ny));
        };
        const auto a = support(s);
        const auto b = support(-s);
        const auto r = std::min(ConcaveRadius(settings) / settings.width,
                                fillet.maxOffset / reach - std::max(a, b));
        if (!(r > 0.0)) {
            continue;
        }
        const auto center = (0.5 * (a + b) + r) / c;
        const auto shift = (a - b) / (2.0 * s);
        const auto tangent = center - r * c;
        const auto across = r * s;
        const auto& p = fillet.vertex;
        // The triangle bounded by the vertex and both tangent points
        // contains the whole correction, including the feathered outline.
        const auto x = p.x + (axis.x * tangent + axis.y * shift) * reach;
        const auto y = p.y + (axis.y * tangent - axis.x * shift) * reach;
        const auto dx = std::abs(axis.y) * across * reach;
        const auto dy = std::abs(axis.x) * across * reach;
        add({p.x, p.y, axis.x, axis.y, center, shift, c, s, across / tangent, r,
             fillet.sourceX, fillet.sourceY, 0, 0, 0, 0, center * center + shift * shift - r * r},
            std::min(p.x, x - dx), std::min(p.y, y - dy),
            std::max(p.x, x + dx), std::max(p.y, y + dy));
    }
    if (!prepared.traceCorners) {
        return prepared;
    }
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
        add({join.vertex.x, join.vertex.y, axisX, axisY, center, across, normalX,
             normalY, capSlope, radius, join.sourceX, join.sourceY, 0, 0, 0, 0, 0.0}, minX, minY, maxX, maxY);
    }
    return prepared;
}

}  // namespace stroke::miter
