#include "visual/total.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <numeric>
#include <utility>

namespace gucci::visual {
    namespace {

        template <class T, class Of>
        T const* findBy(std::vector<T> const& list, int32_t uid, Of of) {
            auto const at = std::lower_bound(list.begin(), list.end(), uid, [&](T const& a, int32_t u) { return of(a) < u; });
            return at != list.end() && of(*at) == uid ? &*at : nullptr;
        }
        Track const* trackOf(Look const& l, int32_t uid) {
            return findBy(l.tracks, uid, [](Track const& t) { return t.uid; });
        }
        bool elsewhere(Look const& l, int32_t uid) {
            return findBy(l.others, uid, [](int32_t u) { return u; }) != nullptr;
        }

        float secondsAt(std::vector<Look> const& looks, uint32_t tick) {
            auto const at = std::lower_bound(looks.begin(), looks.end(), tick, [](Look const& l, uint32_t t) { return l.tick < t; });
            if (at == looks.begin())
                return looks.front().seconds;
            if (at == looks.end())
                return looks.back().seconds;
            auto const& a = *(at - 1);
            float const part = static_cast<float>(tick - a.tick) / static_cast<float>(at->tick - a.tick);
            return a.seconds + (at->seconds - a.seconds) * part;
        }
        float percentAt(std::vector<Look> const& looks, uint32_t tick) {
            auto const at = std::lower_bound(looks.begin(), looks.end(), tick, [](Look const& l, uint32_t t) { return l.tick < t; });
            if (at == looks.begin() || at == looks.end())
                return at == looks.begin() ? looks.front().percent : looks.back().percent;
            auto const& a = *(at - 1);
            return a.percent + (at->percent - a.percent) * static_cast<float>(tick - a.tick) / static_cast<float>(at->tick - a.tick);
        }
        size_t firstAfter(std::vector<Look> const& looks, float seconds) {
            return static_cast<size_t>(std::upper_bound(looks.begin(), looks.end(), seconds,
                                                        [](float s, Look const& l) { return s < l.seconds; }) -
                                       looks.begin());
        }

        // How well a thing (or one side of it) could be seen between two times:
        // over its best looks, as long as it takes to take it in. Something
        // that isn't in the picture by `there` either (the spikes at the bottom
        // of a pit the macro jumps over) can't be judged.
        struct Glances {
            float chance = 1.f;
            ClickSeen why;
            bool any = false;
        };
        Glances glancesAt(std::vector<Look> const& looks, int32_t uid, int side, float from, float to, float there,
                          Model const& m) {
            struct One {
                float chance = 0.f, shown = 0.f, visible = 0.f;
                Look const* look = nullptr;
                Track const* track = nullptr;
            };
            std::vector<One> best;
            // How long there was to look, how long it was in the picture then,
            // and how much of that could be scored.
            float time = 0.f, inView = 0.f, scored = 0.f;
            bool ever = false;
            for (size_t i = firstAfter(looks, from); i < looks.size() && looks[i].seconds <= std::max(to, there); ++i) {
                auto const& l = looks[i];
                auto const* t = trackOf(l, uid);
                bool const unscored = !t && elsewhere(l, uid);
                ever |= t || unscored;
                if (l.seconds > to) {
                    if (ever)
                        break;
                    continue;
                }
                float const shown = i + 1 < looks.size() ? std::min(looks[i + 1].seconds - l.seconds, 0.2f) : 0.08f;
                time += shown;
                if (t || unscored)
                    inView += shown;
                if (!t)
                    continue;
                scored += shown;
                float visible = t->visible / 255.f;
                if (t->kind == Kind::Block) {
                    // Its side, or whichever of them are open (a slope's two,
                    // or something stands right on that one).
                    float sum = 0.f;
                    int n = 0;
                    if (side != Hit::kWhole && t->side[side] != Track::kClosed)
                        sum = t->side[side] / 254.f, n = 1;
                    else
                        for (uint8_t const one : t->side)
                            if (one != Track::kClosed)
                                sum += one / 254.f, ++n;
                    visible = n ? sum / n : visible;
                }
                best.push_back({chanceOf(m, visible, t->standsOut / 255.f, t->clutter / 255.f, l.dark, l.flash), shown,
                                visible, &l, t});
            }
            Glances out;
            // The level starts with it in view: that's all the time there is.
            float const need = looks.front().seconds > from ? std::min(m.glance, time) : m.glance;
            // Nor can what was in the picture long enough be judged when none
            // of it was scored.
            if (!ever || need <= 0.f || (scored <= 0.f && inView >= need))
                return out;
            std::stable_sort(best.begin(), best.end(), [](One const& a, One const& b) { return a.chance > b.chance; });
            float const looked = std::min(scored, need);
            float left = looked, chance = 0.f;
            for (auto const& one : best) {
                float const part = std::min(one.shown, left) / std::max(looked, 1e-6f);
                if (part <= 0.f)
                    break;
                left -= std::min(one.shown, left);
                chance += one.chance * part;
                out.why.covered += (1.f - one.visible) * part;
                out.why.blends += (1.f - one.track->standsOut / 255.f) * part;
                out.why.clutter += one.track->clutter / 255.f * part;
                out.why.dark += one.look->dark * part;
                out.why.flash += one.look->flash * part;
            }
            float const enough = std::min(inView / need, 1.f);
            out.any = true;
            out.chance = (looked > 0.f ? chance : 1.f) * enough;
            out.why.late = 1.f - enough;
            return out;
        }

        // Whether an icon (`only` that one, or -1) is on a thing at some time
        // from `from` to `to`; from one look to the next both move in a
        // straight line.
        bool touched(Look const& a, Look const& b, Track const& t, float from, float to, int only) {
            constexpr float kIcon = 15.f;  // half an icon
            auto const* later = trackOf(b, t.uid);
            for (int k = 0; k < 2; ++k)
                for (int i = 0; (only < 0 || only == k) && a.icon[k].there && b.icon[k].there && i < 4; ++i) {
                    float const part = i * 0.25f, when = a.seconds + (b.seconds - a.seconds) * part;
                    auto const mix = [&](float x, float y) { return x + (y - x) * part; };
                    if (when >= from && when <= to &&
                        std::abs(mix(a.icon[k].x - t.x, b.icon[k].x - (later ? later->x : t.x))) <= t.w * 0.5f + kIcon &&
                        std::abs(mix(a.icon[k].y - t.y, b.icon[k].y - (later ? later->y : t.y))) <= t.h * 0.5f + kIcon)
                        return true;
                }
            return false;
        }

    } // namespace

    Look keep(Scores const& s) {
        Look l;
        l.tick = s.tick;
        l.seconds = static_cast<float>(s.seconds);
        l.percent = s.percent;
        l.dark = s.dark, l.flash = s.flash;
        l.icon[0] = s.icon[0], l.icon[1] = s.icon[1];
        l.tracks = s.tracks;
        l.others = s.others;
        std::sort(l.tracks.begin(), l.tracks.end(), [](Track const& a, Track const& b) { return a.uid < b.uid; });
        std::sort(l.others.begin(), l.others.end());
        return l;
    }

    std::vector<Cause> causesOf(std::vector<Look> const& looks, Asked const& click, Model const& m) {
        std::vector<Cause> out;
        if (looks.empty())
            return out;
        float const t = secondsAt(looks, click.tick);
        auto add = [&](int32_t uid, int side, float when, float from, float to, float there, float weight = 1.f) {
            for (auto const& c : out)
                if (c.uid == uid && c.side == side)
                    return;
            if (Glances const g = glancesAt(looks, uid, side, from, to, there, m); g.any)
                out.push_back({uid, side, when, weight, g.chance, g.why});
        };
        size_t const after = firstAfter(looks, t), now = after ? after - 1 : 0;
        for (int k = 0; k < 2; ++k)
            if ((click.icon < 0 || click.icon == k) && looks[now].icon[k].there)
                add(-1 - k, Hit::kWhole, 0.f, t - 0.5f, t, t);
        // The orb, now or in a moment.
        for (size_t i = now; i + 1 < looks.size() && looks[i].seconds <= t + 0.1f; ++i)
            for (auto const& one : looks[i].tracks)
                if (one.kind == Kind::Orb && touched(looks[i], looks[i + 1], one, t - 0.03f, t + 0.1f, click.icon))
                    add(one.uid, Hit::kWhole, 0.f, t - m.seenFrom, t - m.seenTo, t, m.orbWeight);
        for (auto const& h : click.hits) {
            float const when = h.uid ? secondsAt(looks, h.tick) - t : kFarOff + 1.f;
            if (when > kFarOff)
                continue;
            float const by = t + std::max(when - m.about, 0.f);
            add(h.uid, h.side, when, by - m.seenFrom, by - m.seenTo, t + when + 0.1f);
        }
        return out;
    }

    std::vector<ClickSeen> seenInTime(std::vector<Look> const& looks, std::vector<Asked> const& clicks, Model const& m) {
        std::vector<ClickSeen> out;
        out.reserve(clicks.size());
        for (auto const& click : clicks) {
            ClickSeen& mine = out.emplace_back();
            // What a player goes by: the orb first, else what's hit early and
            // late, on average. And where the icon is: the less sure of two.
            constexpr std::array kWhy{&ClickSeen::covered, &ClickSeen::blends, &ClickSeen::clutter,
                                      &ClickSeen::dark,    &ClickSeen::flash,  &ClickSeen::late};
            float seen = 0.f, weights = 0.f;
            Cause const* icon = nullptr;
            auto const causes = causesOf(looks, click, m);
            for (auto const& c : causes) {
                if (c.uid < 0) {
                    if (!icon || c.chance < icon->chance)
                        icon = &c;
                    continue;
                }
                seen += c.weight * c.chance, weights += c.weight;
                for (auto const why : kWhy)
                    mine.*why += c.weight * (1.f - c.chance) * (c.why.*why);
            }
            mine.chance = weights > 0.f ? seen / weights : 1.f;
            float const known = icon ? icon->chance : 1.f;
            for (auto const why : kWhy)
                mine.*why = known * (weights > 0.f ? mine.*why / weights : 0.f) + (icon ? (1.f - known) * (icon->why.*why) : 0.f);
            mine.chance *= known;
            if (!looks.empty())
                mine.percent = percentAt(looks, click.tick);
        }
        return out;
    }

    double countedFrames(Window const& w, double tps) {
        double const side = kFar * (tps > 0.0 ? tps / 240.0 : 1.0), widest = 2.0 * side + 1.0;
        if (w.stopped)
            return widest;
        double more = 0.0;
        if (w.openEarly)
            more += std::max(0.0, side + static_cast<double>(w.low));
        if (w.openLate)
            more += std::max(0.0, side - static_cast<double>(w.high));
        return std::min(w.frames + more, widest);
    }

    namespace {

        // The very good player: at every step of the hours they put in, their
        // clicks are off by so much, and so often does an attempt get through
        // what there is of the level so far.
        class Practice {
        public:
            explicit Practice(Model const& m) : m_memory(std::max(1.0, static_cast<double>(m.blind))) {
                for (double at = kFirst; at < kLast; at *= kStep)
                    m_steps.push_back({at, at * (kStep - 1.0), m.firstHour * std::pow(at * std::sqrt(kStep), static_cast<double>(m.practice)),
                                       1.0, std::max(0.01, static_cast<double>(m.respawn))});
            }
            // The next click: how many seconds after the last one, how many its
            // window is wide, and the chance that what it's about was seen.
            void click(double after, double window, double seen) {
                for (auto& s : m_steps) {
                    s.seconds += s.through * after;
                    s.through *= 1.0 - missed(window, seen, s.precision);
                }
            }
            // The chance to miss one, for clicks off by 1 / `precision` seconds
            // (their standard deviation).
            double missed(double window, double seen, double precision) const {
                // Half the window in standard deviations, over the root of 2.
                double const x = window * precision * 0.35355339059327373;
                if (x >= 6.0 * m_memory)
                    return 0.0;
                return seen * std::erfc(x) + (seen < 1.0 ? (1.0 - seen) * std::erfc(x / m_memory) : 0.0);
            }
            struct Beaten {
                double hours = 0.0, attempts = 0.0, precision = 0.0;
            };
            // When they'd have got through once, if the level ended here.
            Beaten beaten() const {
                Beaten out;
                double times = 0.0;
                for (auto const& s : m_steps) {
                    double const tries = s.hours * 3600.0 / s.seconds, more = tries * s.through;
                    double const part = times + more >= 1.0 ? (1.0 - times) / more : 1.0;
                    out = {s.at + part * s.hours, out.attempts + part * tries, s.precision};
                    if (part < 1.0 || times + more >= 1.0)
                        break;
                    times += more;
                }
                return out;
            }

        private:
            static constexpr double kFirst = 1e-4, kLast = 1e5, kStep = 1.06;
            struct Step {
                double at, hours;        // from when, how long
                double precision;        // the player's by then
                double through, seconds; // attempts that get this far, how long one takes
            };
            double m_memory;
            std::vector<Step> m_steps;
        };

        std::string withCommas(long n) {
            std::string s = std::to_string(n);
            for (int i = static_cast<int>(s.size()) - 3; i > 0; i -= 3)
                s.insert(static_cast<size_t>(i), ",");
            return s;
        }
        std::string say(float hours, char const* minute, char const* minutes, char const* unit) {
            if (hours >= kNever)
                return withCommas(std::lround(kNever));
            if (long const m = std::lround(hours * 60.f); m < 90)
                return std::to_string(m) + (m == 1 ? minute : minutes);
            if (hours >= 9.95f)
                return withCommas(std::lround(hours)) + unit;
            char text[16];
            std::snprintf(text, sizeof text, "%.1f", hours);
            return std::string(text) + unit;
        }

    } // namespace

    std::string inWords(float hours) {
        if (hours * 60.f < 0.5f)
            return "under a minute";
        return hours >= kNever ? "over " + say(hours, "", "", "") + " hours" : say(hours, " minute", " minutes", " hours");
    }
    std::string inShort(float hours) {
        return hours >= kNever ? say(hours, "", "", "") + "+ h" : say(hours, " min", " min", " h");
    }

    std::string about(float number) {
        double const n = std::max(1.0, static_cast<double>(number)), unit = std::pow(10.0, std::max(0.0, std::floor(std::log10(n)) - 1.0));
        return withCommas(std::lround(std::round(n / unit) * unit));
    }

    Level levelOf(std::vector<lstar::Input> const& inputs, std::vector<ClickSeen> const& seen, double tps, Model const& m) {
        Level out;
        if (inputs.empty() || inputs.size() != seen.size())
            return out;
        out.tps = tps > 0.0 ? tps : 240.0;
        std::vector<size_t> order(inputs.size());
        std::iota(order.begin(), order.end(), size_t{0});
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return inputs[a].m_frame != inputs[b].m_frame ? inputs[a].m_frame < inputs[b].m_frame
                                                          : inputs[a].m_input < inputs[b].m_input;
        });
        auto const window = [&](lstar::Input const& in) { return (in.m_frames > 0.0 ? in.m_frames : 1.0) / out.tps; };
        auto const chance = [&](size_t i) { return std::clamp(static_cast<double>(seen[i].chance), 0.0, 1.0); };
        Practice eyes(m), plain(m);
        Practice::Beaten all;
        double last = 0.0;
        for (size_t const i : order) {
            auto const& in = inputs[i];
            double const at = in.m_frame / out.tps, after = at - std::exchange(last, at);
            eyes.click(after, in.m_ignored ? 1e9 : window(in), chance(i));
            plain.click(after, in.m_ignored ? 1e9 : window(in), 1.0);
            all = eyes.beaten();
            Click c;
            c.tick = in.m_frame;
            c.seen = seen[i];
            c.hours = static_cast<float>(all.hours), c.plain = static_cast<float>(plain.beaten().hours);
            out.clicks.push_back(c);
        }
        out.hours = out.clicks.back().hours, out.plain = out.clicks.back().plain;
        out.attempts = static_cast<float>(all.attempts);
        for (size_t k = 0; k < order.size(); ++k) {
            auto const& in = inputs[order[k]];
            if (in.m_ignored)
                continue;
            auto const nats = [&](double p) {
                return static_cast<float>(-std::log(std::max(1.0 - eyes.missed(window(in), p, all.precision), 1e-15)));
            };
            out.clicks[k].nats = nats(chance(order[k])), out.clicks[k].timing = nats(1.0);
        }
        return out;
    }

    Click const* Level::at(uint32_t tick) const {
        auto const next = std::upper_bound(clicks.begin(), clicks.end(), tick,
                                           [](uint32_t t, Click const& c) { return t < c.tick; });
        return next == clicks.begin() ? nullptr : &*(next - 1);
    }

    Curve curveOf(Level const& level) {
        Curve out;
        if (!level)
            return out;
        constexpr float kWide = 0.12f;  // seconds
        float const per = Curve::kPerSecond;
        auto const when = [&](Click const& c) { return static_cast<float>(c.tick / level.tps); };
        out.timing.assign(static_cast<size_t>((when(level.clicks.back()) + 1.f) * per) + 1, 0.f);
        out.visuals = out.timing;
        for (auto const& c : level.clicks) {
            float const t = when(c);
            int const from = std::max(0, static_cast<int>(std::ceil((t - 3.f * kWide) * per)));
            int const to = std::min(static_cast<int>(out.timing.size()) - 1, static_cast<int>((t + 3.f * kWide) * per));
            for (int i = from; i <= to; ++i) {
                float const z = (i / per - t) / kWide, share = std::exp(-0.5f * z * z) / (kWide * 2.5066283f);
                out.timing[i] += c.timing * share;
                out.visuals[i] += std::max(c.nats - c.timing, 0.f) * share;
            }
        }
        for (size_t i = 0; i < out.timing.size(); ++i)
            out.most = std::max(out.most, out.timing[i] + out.visuals[i]);
        float most = 1e-9f;
        for (auto const& c : level.clicks) {
            float const mid = c.seen.percent / 100.f * Curve::kParts;
            for (int i = std::max(0, static_cast<int>(mid) - 4); i <= std::min(Curve::kParts - 1, static_cast<int>(mid) + 4); ++i) {
                float const z = (i + 0.5f - mid) / 1.2f, share = std::exp(-0.5f * z * z);
                out.timingAt[i] += c.timing * share;
                out.visualsAt[i] += std::max(c.nats - c.timing, 0.f) * share;
                most = std::max(most, out.timingAt[i] + out.visualsAt[i]);
            }
        }
        for (int i = 0; i < Curve::kParts; ++i)
            out.timingAt[i] /= most, out.visualsAt[i] /= most;
        return out;
    }

    std::span<Known const> knownLevels() {
        // Easiest first.
        static constexpr Known kKnown[] = {
            {"Stereo Madness", 0.53f}, {"HyperSonic", 2.9f}, {"Bloodbath", 12.f},        {"Sonic Wave", 51.f},
            {"Tartarus", 81.f},        {"Kenos", 134.f},     {"Sakupen Circles", 265.f},
        };
        return kKnown;
    }

    std::string comparedTo(float hours, std::span<Known const> known) {
        if (known.empty() || !(hours > 0.f))
            return {};
        auto const with = [](Known const& k) { return std::string(k.name) + " (" + inWords(k.hours) + ")"; };
        // Twice as hard is as far off as half as hard.
        auto const off = [&](Known const& k) { return std::abs(std::log(k.hours / hours)); };
        auto const closest = std::min_element(known.begin(), known.end(), [&](Known const& a, Known const& b) { return off(a) < off(b); });
        if (off(*closest) <= 0.1f)
            return "About as hard as " + with(*closest);
        auto const above = std::find_if(known.begin(), known.end(), [&](Known const& k) { return k.hours > hours; });
        if (above == known.begin())
            return "Easier than " + with(known.front());
        if (above == known.end())
            return "Harder than " + with(known.back());
        return "Between " + with(*(above - 1)) + " and " + with(*above);
    }

} // namespace gucci::visual
