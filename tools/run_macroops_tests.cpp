// Macro Tools' work (src/tools/macro_ops.hpp), outside the game. Run by
// run_tests.bat: the file round trip, Trim, Merge, TPS changes and Diff on
// small macros, then a fuzz that trims and merges random well-formed macros
// and checks every lane stays paired.
#include "core/tick_plan.hpp"
#include "tools/macro_ops.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <random>

using namespace gucci;
using namespace gucci::macroops;
using T = gb::ActionType;

static int fails = 0;
#define CHECK(c)                                             \
    do {                                                     \
        if (!(c)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #c); \
            fails++;                                         \
        }                                                    \
    } while (0)

static gb::Action in(uint32_t f, bool press, bool p2 = false, T t = T::Jump) {
    gb::Action a;
    a.m_frame = f;
    a.m_type = t;
    a.m_holding = press;
    a.m_player2 = p2;
    return a;
}

static gb::Action ev(uint32_t f, T t, double tps = 0.0) {
    gb::Action a;
    a.m_frame = f;
    a.m_type = t;
    a.m_tps = tps;
    return a;
}

static gb::Action box(uint32_t f, float x, float y, bool p2 = false, bool held = false, float height = 0.f) {
    gb::Action a;
    a.m_frame = f;
    a.m_type = T::Player;
    a.m_player2 = p2;
    a.m_box = {x, y, held, height};
    return a;
}

static Macro mk(Actions a, float tps = 240.f) {
    Macro m;
    m.header.tps = tps;
    m.header.name = "t";
    m.header.levelName = "Level";
    m.actions = std::move(a);
    return m;
}

static Macro roundTrip(Macro const& m) {
    auto bytes = toFile(m).serialize();
    auto f = GBR6File::deserialize(bytes.data(), bytes.size());
    CHECK(f.has_value());
    return f ? fromFile(*f) : Macro{};
}

static bool same(Actions const& x, Actions const& y) {
    if (x.size() != y.size())
        return false;
    for (size_t i = 0; i < x.size(); ++i)
        if (x[i].m_frame != y[i].m_frame || x[i].m_type != y[i].m_type || x[i].m_holding != y[i].m_holding ||
            x[i].m_player2 != y[i].m_player2 || x[i].m_tps != y[i].m_tps || x[i].m_subtick != y[i].m_subtick ||
            !(x[i].m_box == y[i].m_box))
            return false;
    return true;
}

int main() {
    // file round trip: inputs of every lane, a sub-tick offset, a death, a
    // TPS change, the header -- and a platformer left tap stays a left tap
    {
        auto a = in(10, true);
        a.m_subtick = 0.5;
        auto m = mk({a, in(14, false), in(20, true, false, T::Left), in(22, false, false, T::Left),
                     in(30, true, true, T::Right), in(31, false, true, T::Right), ev(40, T::Death),
                     ev(50, T::TPS, 480.0), in(60, true), in(61, false)});
        auto r = roundTrip(m);
        CHECK(same(m.actions, r.actions));
        CHECK(r.header.levelName == "Level" && r.header.tps == 240.f);
        auto s = stats(r);
        CHECK(s.inputs == 8 && s.clicks == 4 && s.resets == 1 && s.tpsChanges == 1 && s.subticks == 1);
        CHECK(s.problems == 0 && s.player2 && s.lastFrame == 61);
    }
    // release then press of one button on one frame keeps its order
    {
        auto m = mk({in(10, true), in(20, false), in(20, true), in(30, false)});
        auto r = roundTrip(m);
        CHECK(same(m.actions, r.actions));
        CHECK(macrocheck::check(r.actions).ok());
    }

    // TPS changes
    {
        auto m = mk({in(10, true), in(20, false), in(30, true), in(40, false)});
        std::string err;
        CHECK(!setTpsChange(m, 0, 360.0, &err) && !err.empty());
        CHECK(!setTpsChange(m, 15, -1.0, &err));
        CHECK(setTpsChange(m, 30, 360.0, &err));
        CHECK(m.actions[2].m_frame == 30 && m.actions[2].m_type == T::Jump);  // after the press on 30
        CHECK(m.actions[3].m_type == T::TPS);
        CHECK(setTpsChange(m, 30, 480.0, &err) && tpsChanges(m).size() == 1 && tpsChanges(m)[0].tps == 480.0);
        CHECK(tpsBefore(m, 30) == 240.0 && tpsBefore(m, 31) == 480.0);
        auto r = roundTrip(m);
        CHECK(same(m.actions, r.actions));
        CHECK(removeTpsChange(m, 30) && tpsChanges(m).empty() && !removeTpsChange(m, 30));
    }

    // trim: a hold across the start is pressed again there, one across the
    // end is let go of on end + 1, the header takes the rate at the start
    {
        auto m = mk({in(10, true), ev(12, T::TPS, 480.0), in(20, false), in(30, true), in(40, false),
                     in(50, true), in(60, false)});
        auto o = trim(m, 15, 45, false);
        CHECK(o.ok && o.report.ok());
        CHECK(o.macro.header.tps == 480.f);
        CHECK(o.macro.actions.front().m_frame == 15 && o.macro.actions.front().m_holding);
        CHECK(o.macro.actions.size() == 4);  // press 15, release 20, press 30, release 40
        auto o2 = trim(m, 15, 35, false);
        CHECK(o2.ok && o2.report.ok() && o2.macro.actions.back().m_frame == 36 && !o2.macro.actions.back().m_holding);
        auto o3 = trim(m, 15, 35, true);
        CHECK(o3.ok && o3.macro.actions.front().m_frame == 1 && o3.macro.actions.back().m_frame == 22);
        CHECK(!trim(m, 41, 49, false).ok);  // nothing there
        CHECK(!trim(m, 30, 20, false).ok);
    }
    // trim: a hold to the very end of the source stays held
    {
        auto m = mk({in(10, true), in(20, false), in(30, true)});
        auto o = trim(m, 5, 35, false);
        CHECK(o.ok && o.report.findings.empty() && o.report.heldToEnd == 1);
    }
    // trim just after a death: the recorder's release after the respawn is
    // left out instead of becoming a release with nothing to end
    {
        auto m = mk({in(10, true), ev(15, T::Death), in(16, false), in(20, true), in(25, false)});
        CHECK(macrocheck::check(m.actions).ok());
        auto o = trim(m, 16, 30, false);
        CHECK(o.ok && o.report.ok() && o.macro.actions.size() == 2);
    }

    // merge: B shifted, A's open hold let go of, a TPS change where B begins
    {
        auto a = mk({in(10, true), in(20, false), in(30, true)}, 240.f);
        auto b = mk({in(5, true), in(8, false)}, 360.f);
        auto o = merge(a, b, 10);
        CHECK(o.ok && o.report.ok());
        // A: 10,20,30 ; release at 40 ; TPS at 41 ; B at 45, 48
        CHECK(o.macro.actions.size() == 7);
        CHECK(o.macro.actions[3].m_frame == 40 && !o.macro.actions[3].m_holding);
        CHECK(o.macro.actions[4].m_type == T::TPS && o.macro.actions[4].m_frame == 41 &&
              o.macro.actions[4].m_tps == 360.0);
        CHECK(o.macro.actions[5].m_frame == 45 && o.macro.actions[6].m_frame == 48);
        auto o0 = merge(a, b, 0);
        CHECK(o0.ok && o0.report.ok());
        CHECK(!merge(a, mk({}), 0).ok);
    }

    // join: both on their own frame numbers, B from frame `at` on
    {
        auto a = mk({in(10, true), in(20, false), in(30, true), in(60, false), in(70, true), in(80, false)});
        auto b = mk({in(12, true), in(18, false), in(45, true), in(55, false), in(90, true), in(95, false)});
        // at 50 both hold: the hold runs on into B's release at 55
        auto o = join(a, b, 50);
        CHECK(o.ok && o.report.ok());
        CHECK(same(o.macro.actions, {in(10, true), in(20, false), in(30, true), in(55, false), in(90, true), in(95, false)}));
        CHECK(o.message.find("Left out: 3 input(s) A has from there on and 3 B has before it") != std::string::npos);
        // at 40 only A holds, at 48 of the other way round only B does
        o = join(a, b, 40);
        CHECK(o.ok && o.report.ok() && o.macro.actions[3].m_frame == 40 && !o.macro.actions[3].m_holding &&
              o.macro.actions[4].m_frame == 45 && o.macro.actions[4].m_holding);
        o = join(b, a, 40);
        CHECK(o.ok && o.report.ok() && o.macro.actions[2].m_frame == 40 && o.macro.actions[2].m_holding &&
              o.macro.actions[3].m_frame == 60 && !o.macro.actions[3].m_holding);
        // a B click right on the frame, B whole: A's hold ends, then B's click
        o = join(a, b, 45);
        CHECK(o.ok && o.report.ok() && o.macro.actions[3].m_frame == 45 && !o.macro.actions[3].m_holding &&
              o.macro.actions[4].m_frame == 45 && o.macro.actions[4].m_holding);
        // 0 finds the frame only when A is done by then
        CHECK(!join(a, b, 0).ok);
        CHECK(join(trim(a, 1, 49, false).macro, trim(b, 50, 200, false).macro, 0).ok);
        // nothing to join on one side
        CHECK(!join(a, b, 10).ok && !join(a, b, 96).ok && !join(a, mk({}), 50).ok);
        // another TPS before the frame: not the same moment
        auto fast = b;
        fast.header.tps = 480.f;
        CHECK(!join(a, fast, 50).ok);
        // ...but a change both have by then is fine, and one B has kept is added once
        auto a2 = a, b2 = b;
        a2.actions.insert(a2.actions.begin(), ev(5, T::TPS, 480.0));
        b2.actions.insert(b2.actions.begin(), ev(5, T::TPS, 480.0));
        o = join(a2, b2, 50);
        CHECK(o.ok && tpsChanges(o.macro).size() == 1);
        // a release after a death that was left out goes with it
        auto d = mk({in(10, true), ev(15, T::Death), in(16, false), in(90, true), in(95, false)});
        CHECK(macrocheck::check(d.actions).ok());
        o = join(mk({in(2, true), in(4, false)}), d, 16);
        CHECK(o.ok && o.report.ok() && o.macro.actions.size() == 4);
    }

    // the GD version a macro was made on (2026-11-17): a file round trip and
    // a trim keep it, a merge keeps A's and says when B's differs
    {
        auto a = mk({in(10, true), in(20, false), in(30, true), in(40, false)});
        a.header.gdVersion = "2.2081";
        a.header.gbVersion = "2.0.0";
        auto r = roundTrip(a);
        CHECK(r.header.gdVersion == "2.2081" && r.header.gbVersion == "2.0.0");
        auto t = trim(a, 5, 25, false);
        CHECK(t.ok && t.macro.header.gdVersion == "2.2081");
        auto b = mk({in(5, true), in(8, false)});
        b.header.gdVersion = "2.2091";
        auto o = merge(a, b, 10);
        CHECK(o.ok && o.macro.header.gdVersion == "2.2081");
        CHECK(o.message.find("different GD versions (2.2081 and 2.2091)") != std::string::npos);
        b.header.gdVersion = "";
        auto o2 = merge(a, b, 10);
        CHECK(o2.ok && o2.message.find("GD versions") == std::string::npos);
    }

    // every tick at the rate it had (2026-12-22): playback starts a TPS change
    // on its own tick (core/tick_plan.hpp), and that is how Trim, Merge and
    // Join cut and place one
    {
        auto const played = [](Macro const& m, uint32_t last) {
            std::vector<double> rates{0.0};
            double tps = m.header.tps;
            size_t index = 0;
            for (uint32_t f = 1; f <= last; ++f) {
                if (auto const c = tickplan::firstChange(f, f, f, [&](size_t i) -> gb::Action const* {
                        return index + i < m.actions.size() ? &m.actions[index + i] : nullptr;
                    }))
                    tps = c->tps;
                while (index < m.actions.size() && m.actions[index].m_frame == f)
                    ++index;
                rates.push_back(tps);
            }
            return rates;
        };
        std::mt19937 rng(20261222);
        double const rates[] = {60, 120, 144, 240, 360, 480, 1000};
        auto randomMacro = [&] {
            Actions a;
            bool down = false;
            for (uint32_t f = 1; f <= 120; ++f) {
                if (rng() % 6 == 0)
                    a.push_back(ev(f, T::TPS, rates[rng() % 7]));
                if (rng() % 5 == 0 || f == 120)
                    a.push_back(in(f, f == 120 ? false : (down = !down)));
            }
            if (!down)
                a.pop_back();  // nothing is held at 120
            return mk(a, (float)rates[rng() % 7]);
        };
        int trims = 0, merges = 0, joins = 0, badTrim = 0, badMerge = 0, badJoin = 0;
        for (int it = 0; it < 500; ++it) {
            auto const a = randomMacro(), b = randomMacro();
            auto const ra = played(a, 120), rb = played(b, 120);
            uint32_t const s = 1 + rng() % 100, e = s + rng() % 60;
            bool const rebase = it % 2 == 0;
            if (auto const o = trim(a, s, e, rebase); o.ok) {
                trims++;
                auto const r = played(o.macro, 200);
                for (uint32_t f = s; f <= std::min<uint32_t>(e, 120); ++f)
                    badTrim += r[rebase ? f - s + 1 : f] != ra[f];
            }
            uint32_t const gap = rng() % 5;
            if (auto const o = merge(a, b, gap); o.ok) {
                merges++;
                uint32_t const base = a.actions.back().m_frame + gap;
                auto const r = played(o.macro, base + 120);
                for (uint32_t f = 1; f <= base; ++f)
                    badMerge += r[f] != ra[std::min<uint32_t>(f, 120)];
                for (uint32_t f = 1; f <= 120; ++f)
                    badMerge += r[base + f] != rb[f];
            }
            // Joined at one moment of both: the same start, another end.
            uint32_t const at = 2 + rng() % 100;
            auto c = b;
            std::erase_if(c.actions, [at](gb::Action const& x) { return x.m_frame < at; });
            c.header.tps = (float)rb[at - 1];
            if (auto const o = join(a, c, at); o.ok) {
                joins++;
                auto const r = played(o.macro, 120);
                for (uint32_t f = 1; f <= 120; ++f)
                    badJoin += r[f] != (f < at ? ra[f] : rb[f]);
            }
        }
        CHECK(trims > 300 && merges > 300 && joins > 200);
        CHECK(badTrim == 0);
        CHECK(badMerge == 0);
        CHECK(badJoin == 0);
    }

    // every tick with the hitbox it had: the same, for a player's box
    {
        using Both = std::array<gb::PlayerBox, 2>;
        auto const played = [](Macro const& m, uint32_t last) {
            std::vector<Both> out(1);
            Both now{};
            size_t index = 0;
            for (uint32_t f = 1; f <= last; ++f) {
                for (; index < m.actions.size() && m.actions[index].m_frame == f; ++index)
                    if (auto const& x = m.actions[index]; x.m_type == T::Player)
                        now[x.m_player2] = x.m_box;
                out.push_back(now);
            }
            return out;
        };
        std::mt19937 rng(20261228);
        float const sizes[] = {0.1f, 0.5f, 1.f, 1.f, 2.f};
        auto const randomMacro = [&] {
            Actions a;
            bool down = false;
            for (uint32_t f = 1; f <= 120; ++f) {
                if (rng() % 5 == 0 || f == 120)
                    a.push_back(in(f, f == 120 ? false : (down = !down)));
                for (bool p2 : {false, true})
                    if (rng() % 12 == 0)
                        a.push_back(box(f, sizes[rng() % 5], sizes[rng() % 5], p2, rng() % 4 == 0, float(rng() % 300)));
            }
            if (!down)
                std::erase_if(a, [](gb::Action const& x) { return x.m_frame == 120 && x.m_type == T::Jump; });
            return mk(a);
        };
        int trims = 0, merges = 0, joins = 0, badFile = 0, badTrim = 0, badMerge = 0, badJoin = 0;
        for (int it = 0; it < 500; ++it) {
            auto const a = randomMacro(), b = randomMacro();
            auto const ra = played(a, 120), rb = played(b, 120);
            badFile += !(played(roundTrip(a), 120) == ra);
            uint32_t const s = 1 + rng() % 100, e = s + rng() % 60;
            bool const rebase = it % 2 == 0;
            if (auto const o = trim(a, s, e, rebase); o.ok) {
                trims++;
                auto const r = played(o.macro, 200);
                for (uint32_t f = s; f <= std::min<uint32_t>(e, 120); ++f)
                    badTrim += !(r[rebase ? f - s + 1 : f] == ra[f]);
            }
            uint32_t const gap = rng() % 5;
            if (auto const o = merge(a, b, gap); o.ok) {
                merges++;
                uint32_t const base = a.actions.back().m_frame + gap;
                auto const r = played(o.macro, base + 120);
                for (uint32_t f = 1; f <= base; ++f)
                    badMerge += !(r[f] == ra[std::min<uint32_t>(f, 120)]);
                for (uint32_t f = 1; f <= 120; ++f)
                    badMerge += !(r[base + f] == rb[f]);
            }
            uint32_t const at = 2 + rng() % 100;
            if (auto const o = join(a, b, at); o.ok) {
                joins++;
                auto const r = played(o.macro, 120);
                for (uint32_t f = 1; f <= 120; ++f)
                    badJoin += !(r[f] == (f < at ? ra[f] : rb[f]));
            }
        }
        CHECK(trims > 300 && merges > 300 && joins > 200);
        CHECK(badFile == 0);
        CHECK(badTrim == 0);
        CHECK(badMerge == 0);
        CHECK(badJoin == 0);
    }

    // a player's box: added, changed, taken out, asked for, compared
    {
        auto m = mk({in(10, true), in(20, false), in(30, true), in(40, false)});
        std::string err;
        CHECK(!setBox(m, 0, false, {0.5f, 0.5f}, &err) && !err.empty());
        CHECK(!setBox(m, 5, false, {0.f, 1.f}, &err) && !setBox(m, 5, false, {1.f, 9.f}, &err));
        CHECK(!setBox(m, 5, false, {1.f, std::nanf("")}, &err));
        CHECK(setBox(m, 20, false, {0.5f, 0.25f}, &err) && setBox(m, 20, true, {1.f, 1.f, true, 315.f}, &err));
        CHECK(m.actions.size() == 6 && m.actions[1].m_type == T::Jump && m.actions[2].m_box.y == 0.25f);
        CHECK(setBox(m, 20, false, {0.5f, 0.75f}, &err) && m.actions.size() == 6);
        CHECK(boxBefore(m, 20, false).plain() && boxBefore(m, 21, false).y == 0.75f && boxBefore(m, 21, true).held);
        CHECK(stats(m).boxes == 2 && stats(m).inputs == 4 && stats(m).problems == 0);
        auto const changes = boxChanges(m);
        CHECK(changes.size() == 2 && !changes[0].player2 && changes[1].player2 && changes[1].box.height == 315.f);
        CHECK(same(roundTrip(m).actions, m.actions));

        auto n = m;
        CHECK(diff(m, n, 5).identical());
        n.actions[2].m_box.x = 0.6f;
        auto const d = diff(m, n, 5);
        CHECK(d.items.size() == 1 && d.items[0].kind == DiffKind::BoxDiffers && !d.items[0].player2 &&
              d.items[0].boxA.x == 0.5f && d.items[0].boxB.x == 0.6f);
        CHECK(removeBox(n, 20, false) && !removeBox(n, 20, false) && n.actions.size() == 5);
        auto const e = diff(m, n, 5);
        CHECK(e.onlyA == 1 && e.onlyB == 0 && e.items.size() == 1 && e.items[0].boxA.y == 0.75f);
    }

    // diff
    {
        auto a = mk({in(10, true), in(20, false), in(30, true), in(40, false), ev(50, T::TPS, 480.0)});
        auto b = a;
        auto d0 = diff(a, b, 5);
        CHECK(d0.identical() && d0.matched == 4);
        b.actions[0].m_frame = 12;            // moved by 2
        b.actions[2].m_subtick = 0.25;        // sub-tick
        b.actions[4].m_tps = 360.0;           // TPS
        b.actions.push_back(in(100, true));   // only B
        b.actions.push_back(in(110, false));
        b.header.tps = 120.f;
        auto d = diff(a, b, 5);
        CHECK(!d.identical() && d.startTpsDiffers && !d.levelDiffers);
        CHECK(d.moved == 1 && d.subtick == 1 && d.tps == 1 && d.onlyB == 2 && d.onlyA == 0);
        CHECK(d.items.front().kind == DiffKind::Moved && d.items.front().frameA == 10 && d.items.front().frameB == 12);
        auto far = diff(a, b, 1);  // 2 frames is past the window: one only-A, one only-B
        CHECK(far.moved == 0 && far.onlyA == 1 && far.onlyB == 3);
    }

    // fuzz: random well-formed macros, random trims and merges, all paired
    {
        std::mt19937 rng(12345);
        auto randomMacro = [&]() {
            Actions a;
            uint32_t f = 1;
            std::array<bool, 6> held{};
            int n = 5 + (int)(rng() % 60);
            for (int k = 0; k < n; ++k) {
                f += 1 + rng() % 12;  // one action per frame: the file has its own order within a frame
                if (rng() % 25 == 0) {
                    a.push_back(ev(f, T::Death));
                    held.fill(false);
                    continue;
                }
                if (rng() % 30 == 0) {
                    a.push_back(ev(f, T::TPS, 120.0 + (rng() % 4) * 120.0));
                    continue;
                }
                if (rng() % 30 == 0) {
                    a.push_back(box(f, 0.01f * float(1 + a.size()), 1.f));  // never what it was already
                    continue;
                }
                int lane = (int)(rng() % 6);
                a.push_back(in(f, !held[lane], lane >= 3, static_cast<T>(lane % 3 + 1)));
                held[lane] = !held[lane];
            }
            return mk(a);
        };
        int ran = 0, joined = 0, halves = 0, mixed = 0;
        for (int it = 0; it < 3000; ++it) {
            auto m = randomMacro();
            auto rt = roundTrip(m);
            CHECK(same(m.actions, rt.actions));
            uint32_t const last = m.actions.empty() ? 1 : m.actions.back().m_frame;
            uint32_t s = rng() % (last + 2), e = s + rng() % (last + 2);
            auto o = trim(m, s, e, rng() % 2);
            if (o.ok) {
                CHECK(o.report.ok());
                ran++;
            }
            auto o2 = merge(m, randomMacro(), rng() % 20);
            if (o2.ok)
                CHECK(o2.report.ok());
            // joined to itself, or to its own two halves, it is itself again
            uint32_t const at = 1 + rng() % (last + 1);
            auto j = join(m, m, at);
            if (j.ok) {
                CHECK(same(j.macro.actions, m.actions));
                joined++;
            }
            auto left = trim(m, 0, at - 1, false), right = trim(m, at, last + 1, false);
            if (left.ok && right.ok) {
                auto k = join(left.macro, right.macro, at);
                if (k.ok) {
                    // a release that only followed a death in the left half
                    // is the one thing Trim leaves out
                    uint32_t const lost = macrocheck::check(m.actions).releaseAfterReset -
                                          macrocheck::check(k.macro.actions).releaseAfterReset;
                    CHECK(k.report.ok() && k.macro.actions.size() + lost == m.actions.size());
                    if (!lost)
                        CHECK(same(k.macro.actions, m.actions));
                    halves++;
                }
            }
            // and two macros at one rate: every lane stays paired
            auto p = randomMacro(), q = randomMacro();
            for (auto* x : {&p, &q})
                std::erase_if(x->actions, [](gb::Action const& y) { return y.m_type == T::TPS; });
            auto j2 = join(p, q, 1 + rng() % 400);
            if (j2.ok) {
                CHECK(j2.report.ok());
                mixed++;
            }
        }
        CHECK(ran > 1000);
        // A macro from the old game: four ticks a frame, the clicks on the first of them.
        {
            auto m = randomMacro();
            std::erase_if(m.actions, [](gb::Action const& a) { return a.m_type == T::Player || a.m_subtick > 0.0; });
            m.header.tps = 60;
            m.header.physics = 0;
            auto const was = m;
            std::string err;
            CHECK(fromOldGame(m, 0, &err));
            CHECK(m.header.physics == 21 && m.header.tps == 240 && m.actions.size() == was.actions.size());
            for (size_t i = 0; i < m.actions.size() && i < was.actions.size(); i++) {
                CHECK(m.actions[i].m_frame == (was.actions[i].m_frame - 1) * 4 + 1);
                CHECK(m.actions[i].m_type == was.actions[i].m_type && m.actions[i].m_holding == was.actions[i].m_holding);
                if (m.actions[i].m_type == T::TPS)
                    CHECK(m.actions[i].m_tps == was.actions[i].m_tps * 4);
            }
            CHECK(!fromOldGame(m, 0, &err) && !err.empty()); // never twice
            auto n = was;
            CHECK(fromOldGame(n, -3, &err) && fromFile(toFile(n)).header.physics == 21);
            for (size_t i = 0; i < n.actions.size(); i++)
                CHECK(n.actions[i].m_frame == static_cast<uint32_t>(std::max<int64_t>(0, int64_t(was.actions[i].m_frame) - 4) * 4 + 1));
            auto c = was;
            c.actions.push_back({9, T::Jump, true, false, 0.0, 0.5});
            CHECK(!fromOldGame(c, 0, &err) && c.header.tps == 60);
            // The 2.1 physics and hitbox changes: never in one macro.
            auto d = was;
            err.clear();
            CHECK(setBox(d, 9, false, {0.5f, 0.5f}, &err) && !setOldPhysics(d, true, &err));
            CHECK(!err.empty() && d.header.physics == 0);
            CHECK(setOldPhysics(m, false, &err) && m.header.physics == 0 && setBox(m, 9, false, {0.5f, 0.5f}, &err));
            CHECK(removeBox(m, 9, false) && setOldPhysics(m, true, &err) && m.header.physics == 21);
            err.clear();
            CHECK(!setBox(m, 9, false, {0.5f, 0.5f}, &err) && !err.empty());
            // and it isn't joined to one made with the game's own physics
            CHECK(!join(m, was, 40).ok && !merge(m, was, {}).ok);
        }
        CHECK(joined > 1000 && halves > 1000 && mixed > 500);
    }

    std::printf(fails ? "macro ops: %d FAILED\n" : "macro ops: all passed\n", fails);
    return fails ? 1 : 0;
}
