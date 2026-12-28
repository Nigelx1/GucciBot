#include "visual/scores.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace gucci::visual {
    namespace {

        constexpr int kFeatures = 4;  // L, a, b, local contrast
        constexpr int kGap = 3;       // pixels between things that are still one shape
        using Feature = std::array<float, kFeatures>;

        struct Picture {
            int w = 0, h = 0;
            std::vector<Feature> f;  // smoothed a little, with the local contrast
            std::vector<float> light;
            Feature const& at(int x, int y) const {
                return f[static_cast<size_t>(std::clamp(y, 0, h - 1)) * w + std::clamp(x, 0, w - 1)];
            }
        };

        // 1 2 1 both ways.
        template <class T, class Get, class Put>
        void smooth(int w, int h, std::vector<T>& tmp, Get&& get, Put&& put) {
            tmp.resize(static_cast<size_t>(w) * h);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    tmp[static_cast<size_t>(y) * w + x] =
                        (get(std::max(x - 1, 0), y) + get(x, y) * 2.f + get(std::min(x + 1, w - 1), y)) * 0.25f;
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    put(x, y, (tmp[static_cast<size_t>(std::max(y - 1, 0)) * w + x] +
                               tmp[static_cast<size_t>(y) * w + x] * 2.f +
                               tmp[static_cast<size_t>(std::min(y + 1, h - 1)) * w + x]) * 0.25f);
        }

        // sRGB to CIELAB (D65).
        void toLab(Shot const& shot, Picture& p) {
            static auto const linear = [] {
                std::array<float, 256> t{};
                for (int i = 0; i < 256; ++i) {
                    float const c = i / 255.f;
                    t[i] = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
                }
                return t;
            }();
            auto curve = [](float v) {
                return v > 216.f / 24389.f ? std::cbrt(v) : (24389.f / 27.f * v + 16.f) / 116.f;
            };
            p.w = shot.w;
            p.h = shot.h;
            size_t const n = static_cast<size_t>(shot.w) * shot.h;
            p.f.resize(n);
            p.light.resize(n);
            uint32_t lastKey = 0xFFFFFFFFu;
            Feature last{};
            for (size_t i = 0; i < n; ++i) {
                uint8_t const* c = shot.rgba.data() + i * 4;
                uint32_t const key = c[0] | (c[1] << 8) | (c[2] << 16);
                if (key != lastKey) {
                    float const r = linear[c[0]], g = linear[c[1]], b = linear[c[2]];
                    float const x = curve((.4124f * r + .3576f * g + .1805f * b) / .95047f);
                    float const y = curve(.2126f * r + .7152f * g + .0722f * b);
                    float const z = curve((.0193f * r + .1192f * g + .9505f * b) / 1.08883f);
                    last = {116.f * y - 16.f, 500.f * (x - y), 200.f * (y - z), 0.f};
                    lastKey = key;
                }
                p.f[i] = last;
                p.light[i] = last[0];
            }
        }

        // The spread of lightness in 7 x 7 pixels, from running sums.
        void localContrast(Picture& p) {
            int const w = p.w, h = p.h, r = 3;
            std::vector<double> sum(static_cast<size_t>(w + 1) * (h + 1), 0.0), sq(sum.size(), 0.0);
            for (int y = 0; y < h; ++y) {
                double a = 0.0, b = 0.0;
                for (int x = 0; x < w; ++x) {
                    double const v = p.light[static_cast<size_t>(y) * w + x];
                    a += v;
                    b += v * v;
                    sum[static_cast<size_t>(y + 1) * (w + 1) + x + 1] = sum[static_cast<size_t>(y) * (w + 1) + x + 1] + a;
                    sq[static_cast<size_t>(y + 1) * (w + 1) + x + 1] = sq[static_cast<size_t>(y) * (w + 1) + x + 1] + b;
                }
            }
            for (int y = 0; y < h; ++y) {
                int const y0 = std::max(y - r, 0), y1 = std::min(y + r + 1, h);
                for (int x = 0; x < w; ++x) {
                    int const x0 = std::max(x - r, 0), x1 = std::min(x + r + 1, w);
                    auto box = [&](std::vector<double> const& s) {
                        return s[static_cast<size_t>(y1) * (w + 1) + x1] - s[static_cast<size_t>(y0) * (w + 1) + x1] -
                               s[static_cast<size_t>(y1) * (w + 1) + x0] + s[static_cast<size_t>(y0) * (w + 1) + x0];
                    };
                    double const n = static_cast<double>(x1 - x0) * (y1 - y0), m = box(sum) / n;
                    p.f[static_cast<size_t>(y) * w + x][3] =
                        static_cast<float>(std::sqrt(std::max(box(sq) / n - m * m, 0.0)));
                }
            }
        }

        struct Shape {
            Kind kind = Kind::None;
            int x0 = 0, y0 = 0, x1 = 0, y1 = 0, pixels = 0;
            std::vector<uint8_t> mask;  // of the box
            std::vector<uint16_t> ids;  // the things in it (their places in Shot::things)
            std::vector<int> side[4];   // a solid's sides (Side) as far as they're open, as pixels
            bool has(int x, int y) const {
                return x >= x0 && x < x1 && y >= y0 && y < y1 &&
                       mask[static_cast<size_t>(y - y0) * (x1 - x0) + (x - x0)] != 0;
            }
        };

        // What's outside of the shape stays out; every hole is filled.
        void fillHoles(Shape& s) {
            int const w = s.x1 - s.x0, h = s.y1 - s.y0;
            std::vector<uint8_t> out(s.mask.size(), 0);
            std::vector<int> todo;
            auto push = [&](int x, int y) {
                if (x < 0 || y < 0 || x >= w || y >= h)
                    return;
                int const i = y * w + x;
                if (!s.mask[i] && !out[i]) {
                    out[i] = 1;
                    todo.push_back(i);
                }
            };
            for (int x = 0; x < w; ++x)
                push(x, 0), push(x, h - 1);
            for (int y = 0; y < h; ++y)
                push(0, y), push(w - 1, y);
            while (!todo.empty()) {
                int const i = todo.back(), x = i % w, y = i / w;
                todo.pop_back();
                push(x - 1, y), push(x + 1, y), push(x, y - 1), push(x, y + 1);
            }
            s.pixels = 0;
            for (size_t i = 0; i < s.mask.size(); ++i)
                s.pixels += s.mask[i] = !out[i];
        }

        // Seconds until an icon gets to a box in the picture: from when to when.
        // Below 0 it's behind.
        std::pair<float, float> reached(Shot const& shot, int x0, int x1) {
            float const v = std::abs(shot.speed) < 1.f ? 1.f : shot.speed;
            float const a = (x0 - shot.iconX) / v, b = (x1 - shot.iconX) / v;
            return {std::min(a, b), std::max(a, b)};
        }

        // How far a box is above or below the nearer icon, in pixels.
        float aside(Shot const& shot, int y0, int y1) {
            float best = 1e9f;
            for (int k = 0; k < 2; ++k) {
                if (k && !shot.icon[1].there)
                    break;
                float const y = k ? shot.icon[1].py : shot.iconY;
                best = std::min(best, std::max({0.f, static_cast<float>(y0) - y, y - static_cast<float>(y1)}));
            }
            return best;
        }

        // The solids an icon can get to soon, each with its sides toward open
        // space. Where two touch there's nothing to see, and nothing to hit;
        // the same where a spike stands on one.
        void solidsOf(Shot const& shot, std::vector<uint8_t> const& kinds, Model const& m, std::vector<Shape>& out) {
            constexpr int kDeep = 10;  // pixels behind the edge that make up its look
            constexpr auto solid = static_cast<uint8_t>(Kind::Block);
            constexpr int kOut[4][2] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};
            int const w = shot.w, h = shot.h;
            // Room for an icon's edge at least: not a seam between two objects.
            int const room = std::max(3, static_cast<int>(std::lround(5.f * shot.unit)));
            size_t const enough = static_cast<size_t>(std::max(m.smallest / 2.f, 10.f * shot.unit));
            struct Sides {
                std::vector<int> px[4];
            };
            std::vector<Sides> edges(shot.things.size());
            auto open = [&](int x, int y, int const* way) {
                for (int k = 1; k <= room; ++k) {
                    int const ax = x + way[0] * k, ay = y + way[1] * k;
                    if (ax < 0 || ay < 0 || ax >= w || ay >= h)
                        return k > 1;  // the edge of the picture itself is none
                    uint8_t const one = kinds[static_cast<size_t>(ay) * w + ax];
                    if (one == solid || one == static_cast<uint8_t>(Kind::Hazard))
                        return false;
                }
                return true;
            };
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    int const i = y * w + x;
                    if (kinds[i] != solid)
                        continue;
                    // Only what can be reached: ahead, as far as a click is
                    // looked into (total.cpp), and no steeper than 45 degrees.
                    auto const [t0, t1] = reached(shot, x, x);
                    if (t0 < -0.15f || t1 > m.seenFrom + m.about + 0.1f ||
                        aside(shot, y, y) > 60.f * shot.unit + std::abs(shot.speed) * std::max(t1, 0.f))
                        continue;
                    for (int k = 0; k < 4; ++k)
                        if (open(x, y, kOut[k]))
                            edges[shot.ids[i] - 1u].px[k].push_back(i);
                }
            std::vector<int> e;
            for (size_t id = 0; id < edges.size(); ++id) {
                Shape s;
                s.kind = Kind::Block;
                e.clear();
                for (int k = 0; k < 4; ++k)
                    if (auto& px = edges[id].px[k]; px.size() >= enough) {
                        e.insert(e.end(), px.begin(), px.end());
                        s.side[k] = std::move(px);
                    }
                if (e.empty())
                    continue;
                s.x0 = w, s.y0 = h;
                for (int i : e) {
                    s.x0 = std::min(s.x0, std::max(i % w - kDeep, 0)), s.x1 = std::max(s.x1, std::min(i % w + kDeep + 1, w));
                    s.y0 = std::min(s.y0, std::max(i / w - kDeep, 0)), s.y1 = std::max(s.y1, std::min(i / w + kDeep + 1, h));
                }
                int const bw = s.x1 - s.x0;
                s.mask.assign(static_cast<size_t>(bw) * (s.y1 - s.y0), 0);
                for (int i : e)
                    for (int y = std::max(i / w - kDeep, s.y0); y < std::min(i / w + kDeep + 1, s.y1); ++y)
                        for (int x = std::max(i % w - kDeep, s.x0); x < std::min(i % w + kDeep + 1, s.x1); ++x)
                            if (shot.ids[static_cast<size_t>(y) * w + x] == id + 1u)
                                s.mask[static_cast<size_t>(y - s.y0) * bw + (x - s.x0)] = 1;
                for (uint8_t const v : s.mask)
                    s.pixels += v;
                s.ids.push_back(static_cast<uint16_t>(id));
                out.push_back(std::move(s));
            }
        }

        std::vector<Shape> shapesOf(Shot const& shot, std::vector<uint8_t>& kinds, Model const& m) {
            int const w = shot.w, h = shot.h;
            size_t const n = static_cast<size_t>(w) * h;
            kinds.resize(n);
            for (size_t i = 0; i < n; ++i) {
                uint16_t const id = shot.ids[i];
                kinds[i] = id && id <= shot.things.size() ? static_cast<uint8_t>(shot.things[id - 1].kind) : 0;
            }
            std::vector<Shape> out;
            auto cut = [&](Kind kind, std::vector<int> const& px) {
                Shape s;
                s.kind = kind;
                s.x0 = w, s.y0 = h;
                for (int i : px) {
                    s.x0 = std::min(s.x0, i % w), s.x1 = std::max(s.x1, i % w + 1);
                    s.y0 = std::min(s.y0, i / w), s.y1 = std::max(s.y1, i / w + 1);
                }
                s.mask.assign(static_cast<size_t>(s.x1 - s.x0) * (s.y1 - s.y0), 0);
                for (int i : px)
                    s.mask[static_cast<size_t>(i / w - s.y0) * (s.x1 - s.x0) + (i % w - s.x0)] = 1;
                s.pixels = static_cast<int>(px.size());
                uint16_t last = 0;
                for (int i : px)
                    if (uint16_t const id = shot.ids[static_cast<size_t>(i)]; id != last) {
                        last = id;
                        s.ids.push_back(static_cast<uint16_t>(id - 1));
                    }
                std::sort(s.ids.begin(), s.ids.end());
                s.ids.erase(std::unique(s.ids.begin(), s.ids.end()), s.ids.end());
                out.push_back(std::move(s));
            };
            std::vector<uint8_t> done(n, 0);
            std::vector<int> px, icon[2];
            for (size_t start = 0; start < n; ++start) {
                uint8_t const k = kinds[start];
                if (k == static_cast<uint8_t>(Kind::Icon))
                    icon[shot.things[shot.ids[start] - 1u].uid == -2].push_back(static_cast<int>(start));
                if (!k || done[start] || k == static_cast<uint8_t>(Kind::Block) || k == static_cast<uint8_t>(Kind::Icon))
                    continue;
                px.assign(1, static_cast<int>(start));
                done[start] = 1;
                for (size_t at = 0; at < px.size(); ++at) {
                    int const x = px[at] % w, y = px[at] / w;
                    // A row of spikes is one shape, small gaps or not.
                    for (int dy = -kGap; dy <= kGap; ++dy)
                        for (int dx = -kGap; dx <= kGap; ++dx) {
                            int const nx = x + dx, ny = y + dy;
                            if (nx < 0 || ny < 0 || nx >= w || ny >= h)
                                continue;
                            size_t const i = static_cast<size_t>(ny) * w + nx;
                            if (!done[i] && kinds[i] == k) {
                                done[i] = 1;
                                px.push_back(static_cast<int>(i));
                            }
                        }
                }
                cut(static_cast<Kind>(k), px);
            }
            for (auto const& one : icon)
                if (!one.empty()) {  // one shape, whatever its pieces
                    cut(Kind::Icon, one);
                    fillHoles(out.back());
                }
            solidsOf(shot, kinds, m, out);
            return out;
        }

        float distance(Feature const& a, Feature const& b) {
            float const l = a[0] - b[0], x = a[1] - b[1], y = a[2] - b[2];
            return std::sqrt(l * l + x * x + y * y);
        }

        // The clearest color step across an outline at (x, y), gx and gy its
        // way out: 0 can't be seen, 1 can't be missed.
        float stepAt(Picture const& p, int x, int y, float gx, float gy, Model const& m) {
            float best = 0.f;
            for (int o = -m.edgeReach; o <= m.edgeReach; ++o) {
                auto pick = [&](float d) -> Feature const& {
                    return p.at(static_cast<int>(std::lround(x + gx * d)), static_cast<int>(std::lround(y + gy * d)));
                };
                best = std::max(best, distance(pick(o - 1.f), pick(o + 1.f)) * (1.f - std::abs(o) * m.edgeOffLoss));
            }
            return std::clamp((best - m.edgeLow) / std::max(m.edgeHigh - m.edgeLow, 0.01f), 0.f, 1.f);
        }

        // The same for a solid, along one of its open sides only.
        float edgeShows(Picture const& p, std::vector<int> const& edge, std::vector<uint8_t> const& kinds, Model const& m) {
            double sum = 0.0;
            for (int i : edge) {
                int const x = i % p.w, y = i / p.w;
                float gx = 0.f, gy = 0.f;
                for (int dy = -3; dy <= 3; ++dy)
                    for (int dx = -3; dx <= 3; ++dx) {
                        int const nx = std::clamp(x + dx, 0, p.w - 1), ny = std::clamp(y + dy, 0, p.h - 1);
                        if (kinds[static_cast<size_t>(ny) * p.w + nx] == static_cast<uint8_t>(Kind::Block))
                            gx -= dx, gy -= dy;
                    }
                float const len = std::sqrt(gx * gx + gy * gy) + 1e-6f;
                sum += stepAt(p, x, y, gx / len, gy / len, m);
            }
            return edge.empty() ? 1.f : static_cast<float>(sum / edge.size());
        }

        // Whether an icon is on the side's outside with nothing solid in
        // between, so that it could run into it: not the underside of a
        // platform it runs on, nor what's inside of a hollow one.
        bool facing(Shot const& shot, std::vector<uint8_t> const& kinds, Side side, std::vector<int> const& edge) {
            if (edge.empty() || ((side == Left || side == Right) && (shot.speed >= 0.f) != (side == Left)))
                return false;
            int const w = shot.w;
            // Not its very corners, where a neighbor's edge is in the way.
            size_t const corner = std::min(static_cast<size_t>(8.f * shot.unit), (edge.size() - 1) / 2);
            for (int k = 0; k < 2; ++k) {
                if (k && !shot.icon[1].there)
                    break;
                float const ix = k ? shot.icon[1].px : shot.iconX, iy = k ? shot.icon[1].py : shot.iconY;
                float best = 1e18f, x = 0.f, y = 0.f;
                for (size_t i = corner; i + corner < edge.size(); ++i) {
                    float const ex = static_cast<float>(edge[i] % w), ey = static_cast<float>(edge[i] / w);
                    if (float const d = (ex - ix) * (ex - ix) + (ey - iy) * (ey - iy); d < best)
                        best = d, x = ex, y = ey;
                }
                if ((side == Up && iy > y + 3.f) || (side == Down && iy < y - 3.f))
                    continue;
                // One pixel out of the side, then along the line to the icon.
                x += side == Left ? -1.f : side == Right ? 1.f : 0.f, y += side == Up ? -1.f : side == Down ? 1.f : 0.f;
                float const len = std::hypot(ix - x, iy - y);
                bool clear = true;
                for (float at = 0.f; clear && at < len - 4.f * shot.unit; at += 1.f) {
                    int const px = static_cast<int>(std::lround(x + (ix - x) * at / len));
                    int const py = static_cast<int>(std::lround(y + (iy - y) * at / len));
                    clear = px < 0 || py < 0 || px >= w || py >= shot.h ||
                            kinds[static_cast<size_t>(py) * w + px] != static_cast<uint8_t>(Kind::Block);
                }
                if (clear)
                    return true;
            }
            return false;
        }

        // How much of the outline has a color step across it.
        float outlineShows(Picture const& p, Shape const& s, Model const& m) {
            int const pad = 4, w = s.x1 - s.x0 + 2 * pad, h = s.y1 - s.y0 + 2 * pad;
            std::vector<float> soft(static_cast<size_t>(w) * h, 0.f), tmp;
            for (int y = s.y0; y < s.y1; ++y)
                for (int x = s.x0; x < s.x1; ++x)
                    if (s.has(x, y))
                        soft[static_cast<size_t>(y - s.y0 + pad) * w + (x - s.x0 + pad)] = 1.f;
            for (int i = 0; i < 4; ++i)
                smooth(w, h, tmp, [&](int x, int y) { return soft[static_cast<size_t>(y) * w + x]; },
                       [&](int x, int y, float v) { soft[static_cast<size_t>(y) * w + x] = v; });
            double sum = 0.0;
            int n = 0;
            for (int y = s.y0; y < s.y1; ++y)
                for (int x = s.x0; x < s.x1; ++x) {
                    if (!s.has(x, y) || (s.has(x - 1, y) && s.has(x + 1, y) && s.has(x, y - 1) && s.has(x, y + 1)))
                        continue;
                    // Cut off by the edge of the picture: nothing to see there.
                    if ((x == 0 && !s.has(x - 1, y)) || (x == p.w - 1 && !s.has(x + 1, y)) ||
                        (y == 0 && !s.has(x, y - 1)) || (y == p.h - 1 && !s.has(x, y + 1)))
                        if (!(x > 0 && !s.has(x - 1, y)) && !(x < p.w - 1 && !s.has(x + 1, y)) &&
                            !(y > 0 && !s.has(x, y - 1)) && !(y < p.h - 1 && !s.has(x, y + 1)))
                            continue;
                    int const sx = x - s.x0 + pad, sy = y - s.y0 + pad;
                    auto at = [&](int ax, int ay) { return soft[static_cast<size_t>(ay) * w + ax]; };
                    float gx = at(sx - 1, sy) - at(sx + 1, sy), gy = at(sx, sy - 1) - at(sx, sy + 1);
                    float const len = std::sqrt(gx * gx + gy * gy) + 1e-6f;
                    gx /= len, gy /= len;  // outward
                    sum += stepAt(p, x, y, gx, gy, m);
                    ++n;
                }
            return n ? static_cast<float>(sum / n) : 1.f;
        }

        // How far the shape's look is from its surroundings', and how much
        // those vary.
        void againstAround(Picture const& p, Shape const& s, std::vector<uint8_t> const& kinds, float unit,
                           Model const& m, float& standsOut, float& clutter) {
            int const pad = static_cast<int>(m.around * unit) + 4;
            int const x0 = std::max(s.x0 - pad, 0), x1 = std::min(s.x1 + pad, p.w);
            int const y0 = std::max(s.y0 - pad, 0), y1 = std::min(s.y1 + pad, p.h);
            double me[kFeatures] = {}, mean[kFeatures] = {}, c[kFeatures][kFeatures] = {};
            int64_t in = 0, out = 0;
            for (int y = y0; y < y1; ++y)
                for (int x = x0; x < x1; ++x) {
                    size_t const i = static_cast<size_t>(y) * p.w + x;
                    if (s.has(x, y)) {
                        ++in;
                        for (int k = 0; k < kFeatures; ++k)
                            me[k] += p.f[i][k];
                    } else if (kinds[i] != static_cast<uint8_t>(s.kind)) {
                        ++out;
                        for (int k = 0; k < kFeatures; ++k) {
                            mean[k] += p.f[i][k];
                            for (int j = 0; j <= k; ++j)
                                c[k][j] += static_cast<double>(p.f[i][k]) * p.f[i][j];
                        }
                    }
                }
            standsOut = 0.5f, clutter = 0.f;
            if (!in || out < 20)
                return;
            for (int k = 0; k < kFeatures; ++k)
                me[k] /= in, mean[k] /= out;
            double spread = 0.0;
            for (int k = 0; k < kFeatures; ++k)
                for (int j = 0; j <= k; ++j)
                    c[k][j] = c[k][j] / out - mean[k] * mean[j];
            for (int k = 0; k < kFeatures; ++k)
                spread += std::max(c[k][k], 0.0);
            clutter = static_cast<float>(std::sqrt(spread));
            clutter = clutter / (clutter + m.clutterHalf);
            float const floors[kFeatures] = {m.floorL, m.floorA, m.floorB, m.floorContrast};
            for (int k = 0; k < kFeatures; ++k)
                c[k][k] += static_cast<double>(floors[k]) * floors[k];
            // d' C^-1 d by Cholesky.
            double l[kFeatures][kFeatures] = {}, z[kFeatures] = {}, d2 = 0.0;
            for (int k = 0; k < kFeatures; ++k) {
                for (int j = 0; j <= k; ++j) {
                    double v = c[k][j];
                    for (int i = 0; i < j; ++i)
                        v -= l[k][i] * l[j][i];
                    l[k][j] = k == j ? std::sqrt(std::max(v, 1e-6)) : v / l[j][j];
                }
                double v = me[k] - mean[k];
                for (int i = 0; i < k; ++i)
                    v -= l[k][i] * z[i];
                z[k] = v / l[k][k];
                d2 += z[k] * z[k];
            }
            float const d = static_cast<float>(std::sqrt(d2));
            standsOut = d / (d + m.standsOutHalf);
        }

        float darkness(Shot const& shot, Picture const& p, Model const& m) {
            float const u = shot.unit;
            float const ahead = shot.iconX + m.soonTo * shot.speed, back = shot.iconX - std::copysign(30.f * u, shot.speed);
            int const x0 = std::max(static_cast<int>(std::min(ahead, back)), 0);
            int const x1 = std::min(static_cast<int>(std::max(ahead, back)) + 1, p.w);
            int const y0 = std::max(static_cast<int>(shot.iconY - 90.f * u), 0);
            int const y1 = std::min(static_cast<int>(shot.iconY + 90.f * u) + 1, p.h);
            std::vector<float> l;
            for (int y = y0; y < y1; ++y)
                for (int x = x0; x < x1; ++x)
                    l.push_back(p.light[static_cast<size_t>(y) * p.w + x]);
            if (l.empty())
                return 0.f;
            auto const at = l.begin() + static_cast<std::ptrdiff_t>((l.size() - 1) * 0.9);
            std::nth_element(l.begin(), at, l.end());
            return std::clamp(1.f - *at / m.darkFull, 0.f, 1.f);
        }

        float flashing(Shot const& shot, Picture const& p, Model const& m, Before& before) {
            int const cell = std::max(4, static_cast<int>(30.f * shot.unit));
            Before now;
            now.w = p.w / cell, now.h = p.h / cell;
            now.light.assign(static_cast<size_t>(now.w) * now.h, 0.f);
            for (int y = 0; y < now.h * cell; ++y)
                for (int x = 0; x < now.w * cell; ++x)
                    now.light[static_cast<size_t>(y / cell) * now.w + x / cell] += p.light[static_cast<size_t>(y) * p.w + x];
            for (float& v : now.light)
                v /= static_cast<float>(cell * cell);
            float out = 0.f;
            if (before.w == now.w && before.h == now.h && !now.light.empty()) {
                std::vector<float> d(now.light.size());
                double mean = 0.0;
                for (size_t i = 0; i < d.size(); ++i)
                    mean += d[i] = now.light[i] - before.light[i];
                mean /= static_cast<double>(d.size());
                auto const mid = d.begin() + static_cast<std::ptrdiff_t>(d.size() / 2);
                std::nth_element(d.begin(), mid, d.end());
                out = std::clamp((std::abs(*mid) + static_cast<float>(std::abs(mean))) / m.flashFull, 0.f, 1.f);
            }
            before = std::move(now);
            return out;
        }

    } // namespace

    float chanceOf(Model const& m, float visible, float standsOut, float clutter, float dark, float flash) {
        // What doesn't show can't stand out either; half of an outline does for
        // most of a thing.
        float const shows = visible * (2.f - visible);
        float const z = m.base + shows * (m.visible + m.standsOut * standsOut) - m.clutter * clutter - m.dark * dark -
                        m.flash * flash;
        return 1.f / (1.f + std::exp(-z));
    }

    Scores score(Shot const& shot, Model const& m, Before& before) {
        Scores out;
        out.tick = shot.tick;
        out.seconds = shot.seconds;
        out.percent = shot.percent;
        if (shot.w < 8 || shot.h < 8)
            return out;

        Picture p;
        toLab(shot, p);
        localContrast(p);
        std::vector<float> tmp;
        for (int k = 0; k < 3; ++k)
            smooth(p.w, p.h, tmp, [&](int x, int y) { return p.f[static_cast<size_t>(y) * p.w + x][k]; },
                   [&](int x, int y, float v) { p.f[static_cast<size_t>(y) * p.w + x][k] = v; });

        out.dark = darkness(shot, p, m);
        out.flash = flashing(shot, p, m, before);

        out.icon[0] = shot.icon[0], out.icon[1] = shot.icon[1];
        std::vector<uint8_t> kinds, scored(shot.things.size(), 0);
        float const u = shot.unit;
        double weights = 0.0, sum = 0.0, vis = 0.0, sal = 0.0, clu = 0.0;
        for (auto const& s : shapesOf(shot, kinds, m)) {
            if (s.pixels < m.smallest)
                continue;
            Seen t;
            t.kind = s.kind;
            t.x0 = s.x0, t.y0 = s.y0, t.x1 = s.x1, t.y1 = s.y1;
            auto const byte = [](float v, float top = 255.f) {
                return static_cast<uint8_t>(std::lround(std::clamp(v, 0.f, 1.f) * top));
            };
            uint8_t side[4] = {Track::kClosed, Track::kClosed, Track::kClosed, Track::kClosed};
            bool faces = true;
            if (s.kind == Kind::Block) {
                float seen = 0.f;
                size_t of = 0;
                for (int k = 0; k < 4; ++k) {
                    if (s.side[k].empty())
                        continue;
                    float const shows = edgeShows(p, s.side[k], kinds, m);
                    side[k] = byte(shows, 254.f);
                    if (facing(shot, kinds, static_cast<Side>(k), s.side[k]))
                        seen += shows * s.side[k].size(), of += s.side[k].size();
                }
                faces = of > 0;
                t.visible = faces ? seen / of : 1.f;
            } else {
                t.visible = outlineShows(p, s, m);
            }
            againstAround(p, s, kinds, u, m, t.standsOut, t.clutter);
            t.chance = chanceOf(m, t.visible, t.standsOut, t.clutter, out.dark, out.flash);
            if (s.kind == Kind::Icon) {
                t.weight = m.iconWeight;
            } else if (auto const [t0, t1] = reached(shot, s.x0, s.x1);
                       faces && t1 >= m.soonFrom - 15.f * u / std::max(std::abs(shot.speed), 1.f) && t0 <= m.soonTo) {
                float const off = aside(shot, s.y0, s.y1) / std::max(m.reachUpDown * u, 0.01f);
                t.weight = std::exp(-0.5f * off * off);
            }
            weights += t.weight;
            sum += t.weight * -std::log(std::max(t.chance, 1e-3f));
            vis += t.weight * t.visible, sal += t.weight * t.standsOut, clu += t.weight * t.clutter;
            for (uint16_t const id : s.ids) {
                auto const& one = shot.things[id];
                out.of.emplace_back(one.uid, static_cast<uint16_t>(out.things.size()));
                out.tracks.push_back({one.uid, one.kind, byte(t.visible), byte(t.standsOut), byte(t.clutter),
                                      {side[0], side[1], side[2], side[3]}, one.x, one.y, one.w, one.h});
                scored[id] = 1;
            }
            out.things.push_back(t);
        }
        for (size_t i = 0; i < scored.size(); ++i)
            if (!scored[i])
                out.others.push_back(shot.things[i].uid);
        if (weights > 0.0) {
            out.difficulty = static_cast<float>(sum / weights);
            out.visible = static_cast<float>(vis / weights);
            out.standsOut = static_cast<float>(sal / weights);
            out.clutter = static_cast<float>(clu / weights);
        }
        return out;
    }

} // namespace gucci::visual
