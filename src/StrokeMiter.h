#pragma once

#include "StrokeCoverage.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace stroke::miter {

inline constexpr double minimumMiterLimit = 4.0;
inline constexpr double maximumMiterLimit = 48.0;
inline constexpr double miterSampleBudget = 1280.0;
inline constexpr double maximumVertexRecovery = 48.0;

inline double MiterLimit(double reach, double scaleX, double scaleY)
{
    return std::clamp(miterSampleBudget * std::min({1.0, scaleX, scaleY}) / reach,
                      minimumMiterLimit, maximumMiterLimit);
}

inline double VertexRecovery(double width, double scaleX, double scaleY)
{
    // The outline disks around the observed and fitted tips still overlap
    // after this shift, including the thinnest supported strokes.
    return std::min(maximumVertexRecovery, 1.5 * width / std::max(scaleX, scaleY));
}

struct Point {
    double x;
    double y;
};

struct Join {
    Point vertex;
    Point axis;
    double tangentX;
    Point firstNormal;
    Point lastNormal;
    std::int64_t sourceX;
    std::int64_t sourceY;
};

struct Fillet {
    Point vertex;
    Point axis;
    double cosine;
    double maxOffset;
    std::int64_t sourceX;
    std::int64_t sourceY;
};

// Preserve subpixel alpha for contour interpolation, but let the initial
// threshold pass classify a contiguous row at a time.
struct PlaneAlphaReader {
    const float* pixels;
    std::int64_t left;
    std::int64_t top;
    std::int64_t stride;

    float operator()(std::int64_t x, std::int64_t y) const
    {
        return pixels[(y - top) * stride + (x - left)];
    }
};

template<class Row, class Gap>
struct RunAlphaReader {
    const Row* rows;
    const Gap* gaps;
    std::int64_t left;
    std::int64_t top;

    float operator()(std::int64_t x, std::int64_t y) const
    {
        const auto& row = rows[y - top];
        const auto& gap = gaps[y - top];
        const auto u = x - left;
        return u >= row.left && u < row.right && (u < gap.firstEnd || u >= gap.lastStart) ? 1.f : 0.f;
    }
};

namespace detail {

inline Point operator+(Point a, Point b) { return {a.x + b.x, a.y + b.y}; }
inline Point operator-(Point a, Point b) { return {a.x - b.x, a.y - b.y}; }
inline Point operator*(Point a, double b) { return {a.x * b, a.y * b}; }
inline double Dot(Point a, Point b) { return a.x * b.x + a.y * b.y; }
inline double Cross(Point a, Point b) { return a.x * b.y - a.y * b.x; }
inline Point Unit(Point p) { return p * (1.0 / std::hypot(p.x, p.y)); }

struct EdgePair {
    int from;
    int to;
};

inline constexpr EdgePair end{-1, -1};
inline constexpr EdgePair cellPairs[16][2] = {
    {end, end}, {{0, 3}, end}, {{1, 0}, end}, {{1, 3}, end},
    {{2, 1}, end}, {{0, 3}, {2, 1}}, {{2, 0}, end}, {{2, 3}, end},
    {{3, 2}, end}, {{0, 2}, end}, {{1, 0}, {3, 2}}, {{1, 2}, end},
    {{3, 1}, end}, {{0, 1}, end}, {{3, 0}, end}, {end, end},
};
inline constexpr EdgePair saddlePairs[2][2] = {{{0, 1}, {2, 3}}, {{3, 0}, {1, 2}}};
inline constexpr int nextColumn[4]{0, 1, 0, -1};
inline constexpr int nextRow[4]{-1, 0, 1, 0};
inline constexpr int sampleColumn[4]{0, 1, 1, 0};
inline constexpr int sampleRow[4]{0, 0, 1, 1};
inline constexpr double acuteTipHalfWidth = 1.25;

inline const EdgePair* Edges(std::uint8_t cell)
{
    const auto mask = cell & 15;
    return (cell & 16) ? saddlePairs[mask == 10] : cellPairs[mask];
}

struct Sample {
    Point position;
    std::int64_t sourceX;
    std::int64_t sourceY;
};

inline bool Inside(double alpha, double threshold)
{
    return alpha > 0.0 && alpha >= threshold;
}

template<class ReadAlpha>
void ClassifyRow(std::uint8_t* row, std::size_t width, std::int64_t x, std::int64_t y,
                 double threshold, ReadAlpha readAlpha)
{
    for (std::size_t i = 0; i < width; ++i) {
        row[i] = Inside(readAlpha(x + static_cast<std::int64_t>(i), y), threshold);
    }
}

template<class Row, class Gap>
void ClassifyRow(std::uint8_t* row, std::size_t width, std::int64_t x, std::int64_t y,
                 double, RunAlphaReader<Row, Gap> read)
{
    const auto& range = read.rows[y - read.top];
    const auto& gap = read.gaps[y - read.top];
    const auto offset = read.left - x;
    const auto clip = [&](std::int64_t u) {
        return std::clamp<std::int64_t>(offset + u, 0, static_cast<std::int64_t>(width));
    };
    std::memset(row, 0, width);
    const auto begin = clip(range.left);
    const auto finish = clip(range.right);
    if (begin < finish) {
        std::memset(row + begin, 1, finish - begin);
        if (gap.firstEnd < gap.lastStart) {
            const auto from = clip(gap.firstEnd);
            std::memset(row + from, 0, clip(gap.lastStart) - from);
        }
    }
}

#if defined(_M_X64) || defined(__SSE2__)
inline void ClassifyRow(std::uint8_t* row, std::size_t width, std::int64_t x, std::int64_t y,
                        double threshold, PlaneAlphaReader read)
{
    // Compare strictly against the greatest float below the threshold.
    // This preserves both equality and the transparent exclusion at zero.
    auto cutoff = static_cast<float>(threshold);
    if (cutoff >= threshold && cutoff > 0.f) {
        cutoff = std::nextafter(cutoff, 0.f);
    }
    const auto level = _mm_set1_ps(cutoff);
    const auto classify = [&](const float* pixels) {
        return _mm_castps_si128(_mm_cmpgt_ps(_mm_loadu_ps(pixels), level));
    };
    const auto* pixels = read.pixels + (y - read.top) * read.stride + (x - read.left);
    std::size_t i = 0;
    for (; i + 16 <= width; i += 16) {
        const auto lo = _mm_packs_epi32(classify(pixels + i), classify(pixels + i + 4));
        const auto hi = _mm_packs_epi32(classify(pixels + i + 8), classify(pixels + i + 12));
        const auto mask = _mm_and_si128(_mm_packs_epi16(lo, hi), _mm_set1_epi8(1));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(row + i), mask);
    }
    for (; i < width; ++i) {
        row[i] = Inside(pixels[i], threshold);
    }
}
#endif

// Each byte represents one cell. Load unaligned neighbor columns without
// aliasing the byte buffer or requiring a particular SIMD instruction set.
inline std::uint64_t LoadCells(const std::uint8_t* cells)
{
    std::uint64_t block;
    std::memcpy(&block, cells, sizeof(block));
    return block;
}

template<class ReadAlpha>
Sample EdgeSample(std::int64_t x, std::int64_t y, int side, double threshold, ReadAlpha readAlpha)
{
    const int next = (side + 1) % 4;
    const auto ax = x + sampleColumn[side];
    const auto ay = y + sampleRow[side];
    const auto bx = x + sampleColumn[next];
    const auto by = y + sampleRow[next];
    const auto a = readAlpha(ax, ay);
    const auto b = readAlpha(bx, by);
    const auto insideA = Inside(a, threshold);
    const auto t = std::clamp((threshold - a) / (b - a), 0.00001, 0.99999);
    return {{static_cast<double>(ax) + 0.5 + t * static_cast<double>(bx - ax),
             static_cast<double>(ay) + 0.5 + t * static_cast<double>(by - ay)},
            insideA ? ax : bx, insideA ? ay : by};
}

struct Span {
    std::size_t first;
    std::size_t last;
};

inline double SegmentDistanceSquared(Point p, Point from, Point to)
{
    const auto direction = to - from;
    const auto delta = p - from;
    const auto lengthSquared = Dot(direction, direction);
    const auto t = lengthSquared == 0.0 ? 0.0 : std::clamp(Dot(delta, direction) / lengthSquared, 0.0, 1.0);
    const auto shortest = delta - direction * t;
    return Dot(shortest, shortest);
}

inline void Simplify(const std::vector<Sample>& loop, std::vector<std::size_t>& vertices,
                     std::vector<bool>& retained, std::vector<Span>& spans)
{
    const auto count = loop.size() - 1;
    std::size_t opposite = 1;
    double farthest = 0.0;
    for (std::size_t i = 1; i < count; ++i) {
        const auto d = loop[i].position - loop[0].position;
        const auto distance = Dot(d, d);
        if (distance > farthest) {
            farthest = distance;
            opposite = i;
        }
    }

    retained.assign(count, false);
    retained[0] = retained[opposite] = true;
    spans.clear();
    spans.push_back({0, opposite});
    spans.push_back({opposite, count});
    constexpr double toleranceSquared = 0.82 * 0.82;
    while (!spans.empty()) {
        const auto span = spans.back();
        spans.pop_back();
        double maximum = toleranceSquared;
        auto split = span.first;
        for (auto i = span.first + 1; i < span.last; ++i) {
            const auto distance = SegmentDistanceSquared(loop[i].position,
                loop[span.first].position, loop[span.last].position);
            if (distance > maximum) {
                maximum = distance;
                split = i;
            }
        }
        if (split != span.first) {
            retained[split] = true;
            spans.push_back({span.first, split});
            spans.push_back({split, span.last});
        }
    }

    vertices.clear();
    for (std::size_t i = 0; i < count; ++i) {
        if (retained[i]) {
            vertices.push_back(i);
        }
    }
}

struct Line {
    Point origin;
    Point direction;
};

inline bool Intersection(const Line& before, const Line& after, Point& point)
{
    const auto denominator = Cross(before.direction, after.direction);
    if (denominator == 0.0) {
        return false;
    }
    const auto t = Cross(after.origin - before.origin, after.direction) / denominator;
    point = before.origin + before.direction * t;
    return true;
}

inline Line FitEdge(const std::vector<Sample>& loop, std::size_t first, std::size_t last)
{
    const auto begin = loop[first].position;
    const auto delta = loop[last].position - begin;
    const auto direction = Unit(delta);
    const auto normal = Point{-direction.y, direction.x};
    const auto trim = (last - first) / 8;
    first += trim;
    last -= trim;
    const auto count = static_cast<double>(last - first + 1);
    double sumU = 0.0;
    double sumV = 0.0;
    double sumUU = 0.0;
    double sumUV = 0.0;
    for (auto i = first; i <= last; ++i) {
        const auto point = loop[i].position - begin;
        const auto u = Dot(point, direction);
        const auto v = Dot(point, normal);
        sumU += u;
        sumV += v;
        sumUU += u * u;
        sumUV += u * v;
    }
    const auto variance = sumUU - sumU * sumU / count;
    const auto slope = variance > 0.0 ? (sumUV - sumU * sumV / count) / variance : 0.0;
    return {begin + direction * (sumU / count) + normal * (sumV / count),
            direction + normal * slope};
}

inline bool RecoverAcuteVertex(const Line& before, const Line& after, Point firstSample, Point lastSample,
                               double firstLength, double lastLength, double recoveryLimit, Point& vertex)
{
    const auto first = Unit(before.direction);
    const auto second = Unit(after.direction);
    const auto alignment = Dot(first, second);
    if (alignment > -0.97 || Cross(first, second) <= 0.0 || !Intersection(before, after, vertex)) {
        return false;
    }
    const auto startShift = vertex - firstSample;
    const auto endShift = vertex - lastSample;
    if (Dot(first, startShift) < -1.0 || Dot(second, endShift) > 1.0) {
        return false;
    }

    // Thresholding a needle can lose many pixels along its axis even when
    // the two visible sides differ by less than a pixel near the tip.
    const auto startDistance = std::hypot(startShift.x, startShift.y);
    const auto endDistance = std::hypot(endShift.x, endShift.y);
    const auto halfAngleSine = std::sqrt(std::max(0.0, 0.5 * (1.0 + alignment)));
    return startDistance <= std::min(recoveryLimit, firstLength * 0.5) &&
           endDistance <= std::min(recoveryLimit, lastLength * 0.5) &&
           std::max(startDistance, endDistance) * halfAngleSine <= acuteTipHalfWidth;
}

inline void AddJoin(const Sample& sample, const Line& before, const Line& after,
                    double scaleX, double scaleY, std::vector<Join>& output)
{
    const auto first = Unit({before.direction.x * scaleX, before.direction.y * scaleY});
    const auto second = Unit({after.direction.x * scaleX, after.direction.y * scaleY});
    if (Cross(first, second) <= 0.0 || Dot(first, second) > 0.995) {
        return;
    }
    const Point a{first.y, -first.x};
    const Point b{second.y, -second.x};
    const auto sum = a + b;
    const auto length = std::hypot(sum.x, sum.y);
    if (!(length > 0.0)) {
        return;
    }

    auto corner = sample.position;
    Point intersection{};
    if (Intersection(before, after, intersection)) {
        const auto shift = intersection - corner;
        corner = Dot(shift, shift) <= 4.0 ? intersection : corner;
    }
    output.push_back({{corner.x * scaleX, corner.y * scaleY}, sum * (1.0 / length), length * 0.5,
                      a, b, sample.sourceX, sample.sourceY});
}

// Fit circular arcs only at inward turns. Each adjacent straight edge
// supplies a finite tangent length, shared with the corner at its other end.
// This limits the radius on narrow holes and keeps nearby arcs from crossing.
inline void FindFillets(const std::vector<Sample>& loop, const std::vector<std::size_t>& vertices,
                        const std::vector<Line>& lines, double scaleX, double scaleY,
                        std::vector<Fillet>& output)
{
    const auto count = vertices.size();
    const auto physical = [&](Point p) { return Point{p.x * scaleX, p.y * scaleY}; };
    const auto turn = [](Point a, Point b) {
        const auto cross = Cross(a, b);
        const auto dot = Dot(a, b);
        return cross < 0.0 && dot > -1.0 ? -cross / (1.0 + dot) : 0.0;
    };
    for (std::size_t i = 0; i < count; ++i) {
        const auto previous = (i + count - 1) % count;
        const auto& before = lines[previous];
        if (Cross(before.direction, lines[i].direction) >= 0.0) {
            continue;
        }
        const auto& sample = loop[vertices[i]];
        const auto first = Unit(physical(before.direction));
        const auto firstSpan = sample.position - loop[vertices[previous]].position;
        if (Dot(firstSpan, firstSpan) < 6.25) {
            continue;
        }
        // A threshold crossing can leave a short diagonal across a sharp
        // corner. Reconnect the two supporting lines across that cap.
        auto last = i;
        auto next = (i + 1) % count;
        while (last != previous && next != previous) {
            const auto span = loop[vertices[next]].position - sample.position;
            if (Dot(span, span) >= 6.25 || Cross(lines[last].direction, lines[next].direction) >= 0.0) {
                break;
            }
            last = next;
            next = (next + 1) % count;
        }
        const auto& after = lines[last];
        const auto second = Unit(physical(after.direction));
        const auto tangent = turn(first, second);
        // Reject the shallow turns introduced by fitting a smooth curve.
        if (tangent < 0.2 || !std::isfinite(tangent)) {
            continue;
        }
        Point vertex{};
        if (!Intersection(before, after, vertex)) {
            continue;
        }
        const auto shift = vertex - sample.position;
        if (Dot(shift, shift) > 16.0) {
            continue;
        }
        const auto lengthA = Dot(physical(vertex - loop[vertices[previous]].position), first);
        const auto lengthB = Dot(physical(loop[vertices[next]].position - vertex), second);
        const auto previousDir = Unit(physical(lines[(previous + count - 1) % count].direction));
        const auto nextDir = Unit(physical(lines[next].direction));
        const auto limit = std::min(lengthA / (tangent + turn(previousDir, first)),
                                    lengthB / (tangent + turn(second, nextDir)));
        if (limit > 0.0) {
            const Point sum{first.y + second.y, -first.x - second.x};
            const auto length = std::hypot(sum.x, sum.y);
            output.push_back({physical(vertex), sum * (1.0 / length), length * 0.5, limit,
                              sample.sourceX, sample.sourceY});
        }
    }
}

}  // namespace detail

// Samples are at pixel centers. Return convex joins for the actual alpha contours, including
// the inward-facing solid corners at holes. The alpha callback need only cover these bounds.
template<class ReadAlpha>
std::vector<Join> FindJoins(std::int64_t left, std::int64_t top, std::int64_t right, std::int64_t bottom,
                            double scaleX, double scaleY, double threshold, double recoveryLimit, ReadAlpha readAlpha,
                            std::vector<Fillet>* fillets = nullptr, bool convex = true)
{
    using namespace detail;
    std::vector<Join> joins;
    if (left >= right || top >= bottom) {
        return joins;
    }
    const auto cols = static_cast<std::size_t>(right - left + 1);
    const auto rows = static_cast<std::size_t>(bottom - top + 1);
    const auto alpha = [&](std::int64_t x, std::int64_t y) {
        return x >= left && x < right && y >= top && y < bottom ? coverage::Unit(readAlpha(x, y)) : 0.0;
    };
    constexpr std::size_t blockSize = sizeof(std::uint64_t);
    const auto stride = (cols + blockSize - 1) / blockSize * blockSize;
    // Tracing only enters cells with a crossing. Keep a compact index of
    // potential starts so untouched blocks need neither clearing nor reading.
    const auto cellCount = stride * rows;
    std::unique_ptr<std::uint8_t[]> cells(new std::uint8_t[cellCount]);
    std::vector<std::uint8_t> starts((cellCount + 63) / 64);
    std::vector<std::uint8_t> previous(stride + 1);
    std::vector<std::uint8_t> current(stride + 1);
    for (std::size_t row = 0; row < rows; ++row) {
        const auto y = top + static_cast<std::int64_t>(row);
        if (row + 1 < rows) {
            // The threshold is in [0,1]. Classify once per source sample,
            // reserving normalized alpha reads for saddles and contour edges.
            ClassifyRow(current.data() + 1, cols - 1, left, y, threshold, readAlpha);
        } else {
            std::fill(current.begin(), current.end(), std::uint8_t{});
        }
        for (std::size_t column = 0; column < cols; column += blockSize) {
            const auto a = LoadCells(previous.data() + column);
            const auto b = LoadCells(previous.data() + column + 1);
            const auto c = LoadCells(current.data() + column + 1);
            const auto d = LoadCells(current.data() + column);
            // Each input lane contains either 0 or 1. Uniform blocks have
            // no contour and can be skipped entirely in both passes.
            const auto crossings = (a ^ b) | (a ^ d) | (c ^ d);
            if (!crossings) {
                continue;
            }
            const auto offsetInGrid = row * stride + column;
            // In row-major order a loop's first cell cannot exit to an
            // earlier row or column. Its bottom and right edges must cross.
            if ((b ^ c) & (c ^ d)) {
                starts[offsetInGrid / 64] |= static_cast<std::uint8_t>(1u << ((offsetInGrid / blockSize) % 8));
            }
            auto* block = cells.get() + offsetInGrid;
            const auto masks = a | (b << 1) | (c << 2) | (d << 3);
            std::memcpy(block, &masks, sizeof(masks));
            const auto saddles = (a ^ b) & (a ^ d) & (c ^ d);
            if (saddles) {
                for (std::size_t offset = 0; offset < blockSize; ++offset) {
                    auto& mask = block[offset];
                    if (mask != 5 && mask != 10) {
                        continue;
                    }
                    // A bilinear saddle connects the diagonal above its level.
                    const auto x = left + static_cast<std::int64_t>(column + offset);
                    const auto saddle = (alpha(x - 1, y - 1) - threshold) * (alpha(x, y) - threshold)
                                      - (alpha(x, y - 1) - threshold) * (alpha(x - 1, y) - threshold);
                    if (mask == 5 ? saddle > 0.0 : saddle < 0.0) {
                        mask |= 16;
                    }
                }
            }
        }
        previous.swap(current);
    }

    std::vector<Sample> loop;
    std::vector<std::size_t> vertices;
    std::vector<bool> retained;
    std::vector<Span> spans;
    std::vector<Line> lines;
    std::vector<bool> joined;
    for (std::size_t start = 0; start < cellCount; ++start) {
        if (start % blockSize == 0) {
            const auto group = starts[start / 64];
            if (!group) {
                start += 63;
                continue;
            }
            if (!(group & (1u << ((start / blockSize) % 8)))) {
                start += blockSize - 1;
                continue;
            }
        }
        const auto* entrance = Edges(cells[start]);
        for (int first = 0; first < 2 && entrance[first].from >= 0; ++first) {
            if (cells[start] & (32 << first)) {
                continue;
            }
            loop.clear();
            auto index = start;
            auto edge = first;
            auto x = static_cast<std::int64_t>(start % stride);
            auto y = static_cast<std::int64_t>(start / stride);
            do {
                auto& cell = cells[index];
                const auto crossing = Edges(cell)[edge];
                loop.push_back(EdgeSample(left + x - 1, top + y - 1, crossing.from, threshold, alpha));
                cell = static_cast<std::uint8_t>(cell | (32 << edge));
                x += nextColumn[crossing.to];
                y += nextRow[crossing.to];
                if (x < 0 || x >= static_cast<std::int64_t>(cols) ||
                    y < 0 || y >= static_cast<std::int64_t>(rows)) {
                    break;
                }
                index = static_cast<std::size_t>(y) * stride + static_cast<std::size_t>(x);
                const auto* exits = Edges(cells[index]);
                const auto opposite = (crossing.to + 2) % 4;
                edge = exits[0].from == opposite ? 0 : (exits[1].from == opposite ? 1 : -1);
            } while (edge >= 0 && !(cells[index] & (32 << edge)));

            if (index != start || edge != first || loop.size() < 6) {
                continue;
            }
            loop.push_back(loop.front());
            Simplify(loop, vertices, retained, spans);
            if (vertices.size() < 3) {
                continue;
            }
            lines.clear();
            for (std::size_t i = 1; i < vertices.size(); ++i) {
                lines.push_back(FitEdge(loop, vertices[i - 1], vertices[i]));
            }
            lines.push_back(FitEdge(loop, vertices.back(), loop.size() - 1));
            if (fillets) {
                FindFillets(loop, vertices, lines, scaleX, scaleY, *fillets);
            }
            if (!convex) {
                continue;
            }
            const auto count = vertices.size();
            joined.assign(count, false);
            // Reconnect the long sides of a narrow needle across the subpixel
            // cap left by the alpha threshold. Short, intentional edges still
            // use their own joins when they lie outside this narrow tube.
            for (std::size_t i = 0; i < count; ++i) {
                const auto previousVertex = (i + count - 1) % count;
                const auto& firstSample = loop[vertices[i]];
                const auto firstSpan = firstSample.position - loop[vertices[previousVertex]].position;
                const auto firstLength = std::hypot(firstSpan.x, firstSpan.y);
                if (joined[i] || firstLength < 12.0) {
                    continue;
                }
                for (std::size_t step = 0; step <= 8 && step + 2 <= count; ++step) {
                    const auto next = (i + step) % count;
                    const auto& lastSample = loop[vertices[next]];
                    const auto span = lastSample.position - firstSample.position;
                    if (joined[next] || Dot(span, span) > recoveryLimit * recoveryLimit) {
                        break;
                    }
                    const auto secondSpan = loop[vertices[(next + 1) % count]].position - lastSample.position;
                    const auto lastLength = std::hypot(secondSpan.x, secondSpan.y);
                    if (lastLength < 12.0) {
                        continue;
                    }
                    Point vertex{};
                    if (!RecoverAcuteVertex(lines[previousVertex], lines[next], firstSample.position, lastSample.position,
                                            firstLength, lastLength, recoveryLimit, vertex)) {
                        continue;
                    }
                    const auto across = Unit(lines[previousVertex].direction) + Unit(lines[next].direction);
                    const auto normal = Unit(across);
                    bool narrow = true;
                    for (std::size_t offset = 0; offset <= step; ++offset) {
                        const auto delta = loop[vertices[(i + offset) % count]].position - vertex;
                        narrow = narrow && std::abs(Dot(delta, normal)) <= acuteTipHalfWidth;
                    }
                    if (!narrow) {
                        continue;
                    }
                    const auto firstShift = vertex - firstSample.position;
                    const auto lastShift = vertex - lastSample.position;
                    auto recovered = Dot(firstShift, firstShift) <= Dot(lastShift, lastShift) ? firstSample : lastSample;
                    recovered.position = vertex;
                    AddJoin(recovered, lines[previousVertex], lines[next], scaleX, scaleY, joins);
                    for (std::size_t offset = 0; offset <= step; ++offset) {
                        joined[(i + offset) % count] = true;
                    }
                    break;
                }
            }
            // Partially covered pixels can leave several short segments at an acute tip.
            // Reconnect the two long sides when they clearly meet just beyond those samples.
            for (std::size_t i = 0; count >= 4 && i < count; ++i) {
                const auto previousIndex = (i + count - 1) % count;
                const auto& firstSample = loop[vertices[i]];
                const auto firstSpan = firstSample.position - loop[vertices[previousIndex]].position;
                const auto& firstLine = lines[previousIndex];
                if (joined[i] || Dot(firstSpan, firstSpan) < 25.0) {
                    continue;
                }
                auto capLength = 0.0;
                for (std::size_t step = 1; step <= 3 && step + 2 <= count; ++step) {
                    const auto capIndex = (i + step - 1) % count;
                    const auto nextIndex = (i + step) % count;
                    const auto afterIndex = (nextIndex + 1) % count;
                    const auto& secondSample = loop[vertices[nextIndex]];
                    const auto capSpan = secondSample.position - loop[vertices[capIndex]].position;
                    const auto edgeLength = std::hypot(capSpan.x, capSpan.y);
                    capLength += edgeLength;
                    if (joined[nextIndex] || edgeLength > 2.5 || capLength > 4.5 ||
                        Cross(lines[(capIndex + count - 1) % count].direction, lines[capIndex].direction) <= 0.0) {
                        break;
                    }
                    const auto secondSpan = loop[vertices[afterIndex]].position - secondSample.position;
                    const auto& secondLine = lines[nextIndex];
                    if (Dot(secondSpan, secondSpan) < 25.0 ||
                        Cross(lines[capIndex].direction, secondLine.direction) <= 0.0 ||
                        Cross(firstLine.direction, secondLine.direction) <= 0.0 ||
                        (step > 1 && Dot(Unit(firstLine.direction), Unit(secondLine.direction)) >= 0.5)) {
                        continue;
                    }
                    Point intersection{};
                    if (!Intersection(firstLine, secondLine, intersection)) {
                        continue;
                    }
                    const auto firstShift = intersection - firstSample.position;
                    const auto secondShift = intersection - secondSample.position;
                    const auto firstDistance = Dot(firstShift, firstShift);
                    const auto secondDistance = Dot(secondShift, secondShift);
                    if (std::max(firstDistance, secondDistance) > 100.0) {
                        continue;
                    }
                    auto merged = firstDistance <= secondDistance ? firstSample : secondSample;
                    merged.position = intersection;
                    AddJoin(merged, firstLine, secondLine, scaleX, scaleY, joins);
                    for (std::size_t offset = 0; offset <= step; ++offset) {
                        joined[(i + offset) % count] = true;
                    }
                    break;
                }
            }
            for (std::size_t i = 0; i < count; ++i) {
                if (!joined[i]) {
                    AddJoin(loop[vertices[i]], lines[(i + count - 1) % count], lines[i], scaleX, scaleY, joins);
                }
            }
        }
    }
    return joins;
}

}  // namespace stroke::miter
