#include "tools/macro_ops.hpp"

#include "tools/path_text.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <system_error>
#include <tuple>

namespace gucci::macroops {

    namespace fs = std::filesystem;

    namespace {

        bool isInput(gb::Action const& a) {
            return macrocheck::laneOf(a) >= 0;
        }

        void sortByFrame(Actions& a) {
            std::stable_sort(a.begin(), a.end(), [](gb::Action const& x, gb::Action const& y) {
                return x.m_frame < y.m_frame;
            });
        }

        std::string num(double v) {
            char buf[64];
            std::snprintf(buf, sizeof buf, "%g", v);
            return buf;
        }

        bool validTps(double tps) {
            return std::isfinite(tps) && tps > 0.0;
        }

        // The problems Check Macro finds on frames lo..hi.
        uint32_t problemsIn(macrocheck::Report const& r, uint32_t lo, uint32_t hi) {
            uint32_t n = 0;
            for (auto const& f : r.findings)
                n += (f.frame >= lo && f.frame <= hi) ? 1 : 0;
            return n;
        }

        // Lanes still held after every action before index `end` (a death or
        // restart lets go of everything), as Check Macro walks them.
        std::array<bool, 6> heldBefore(Actions const& a, size_t end) {
            std::array<bool, 6> held{};
            for (size_t i = 0; i < end && i < a.size(); ++i) {
                if (macrocheck::isReset(a[i])) {
                    held.fill(false);
                    continue;
                }
                int const lane = macrocheck::laneOf(a[i]);
                if (lane >= 0)
                    held[lane] = a[i].m_holding;
            }
            return held;
        }

        gb::Action input(uint32_t frame, int lane, bool press) {
            gb::Action x;
            x.m_frame = frame;
            x.m_type = static_cast<gb::ActionType>(lane % 3 + 1);
            x.m_holding = press;
            x.m_player2 = lane >= 3;
            return x;
        }

        gb::Action tpsAction(uint32_t frame, double tps) {
            gb::Action x;
            x.m_frame = frame;
            x.m_type = gb::ActionType::TPS;
            x.m_tps = tps;
            return x;
        }

        gb::Action boxAction(uint32_t frame, bool player2, gb::PlayerBox const& box) {
            gb::Action x;
            x.m_frame = frame;
            x.m_type = gb::ActionType::Player;
            x.m_player2 = player2;
            x.m_box = box;
            return x;
        }

        bool isBox(gb::Action const& a, uint32_t frame, bool player2) {
            return a.m_type == gb::ActionType::Player && a.m_frame == frame && a.m_player2 == player2;
        }

        // Refuses a result with more problems than its sources had.
        void judge(Outcome& o, uint32_t sourceProblems) {
            o.report = macrocheck::check(o.macro.actions);
            uint32_t const found = static_cast<uint32_t>(o.report.findings.size());
            if (found > sourceProblems) {
                o.ok = false;
                o.message = "The result would have " + std::to_string(found - sourceProblems) +
                            " problem(s) the source didn't (a press without its release, or the reverse), "
                            "so nothing was written.";
                return;
            }
            o.carriedProblems = found;
            o.ok = true;
        }

        // What a macro made from A and B says when their headers disagree.
        std::string headerNotes(Macro const& a, Macro const& b) {
            std::string notes;
            if (!a.header.levelName.empty() && !b.header.levelName.empty() &&
                a.header.levelName != b.header.levelName)
                notes += "They were recorded on different levels ('" + a.header.levelName + "' and '" +
                         b.header.levelName + "'); the result says A's. ";
            if (!a.header.gdVersion.empty() && !b.header.gdVersion.empty() &&
                a.header.gdVersion != b.header.gdVersion)
                notes += "They were made on different GD versions (" + a.header.gdVersion + " and " +
                         b.header.gdVersion + "); the result says A's. They should play the same; double-check "
                         "frame-perfect slope parts. ";
            if (a.header.rngSeed != b.header.rngSeed)
                notes += "They started with different random seeds; the result keeps A's, so random "
                         "triggers in B's part may play differently. ";
            return notes;
        }

        // Level time when the tick `frame` starts: every tick before it at
        // the rate it runs at (a TPS change counts from its own tick on).
        double timeAt(Macro const& m, uint32_t frame) {
            double tps = m.header.tps > 0.f ? static_cast<double>(m.header.tps) : 240.0;
            double t = 0.0;
            uint32_t from = kFirstFrame;
            for (auto const& x : m.actions) {
                if (x.m_frame >= frame)
                    break;
                if (x.m_type != gb::ActionType::TPS || !validTps(x.m_tps))
                    continue;
                uint32_t const f = std::max(x.m_frame, kFirstFrame);
                t += (f - from) / tps;
                from = f;
                tps = x.m_tps;
            }
            return t + (std::max(frame, from) - from) / tps;
        }

    } // namespace

    // ------------------------------------------------------------------ files

    Macro fromFile(GBR6File const& f) {
        Macro m;
        m.header = f.header;

        // Exactly GucciReplaySystem::load's order: P1's stream, P2's, the
        // deaths.
        gb::ActionAtom atom;
        for (auto const& a : f.inputs())
            atom.addAction(a.m_frame, a.m_type, a.m_holding, a.m_player2, a.m_subtick);
        for (auto const& d : f.deaths)
            atom.addAction(d.frame, static_cast<gb::ActionType>(d.type), false, false);
        for (auto const& t : f.tpsChanges) {
            // Playback never asks for frame 0, so a change there would sit
            // unmatched at the front of the list; it is the starting rate.
            if (t.frame == 0)
                m.header.tps = static_cast<float>(t.tps);
            else
                atom.m_actions.push_back(tpsAction(t.frame, t.tps));
        }
        for (auto const& b : f.boxes)
            atom.m_actions.push_back(boxAction(std::max(b.frame, kFirstFrame), b.player2, b.box));
        m.actions = std::move(atom.m_actions);
        sortByFrame(m.actions);
        return m;
    }

    GBR6File toFile(Macro const& m) {
        GBR6Header hdr = m.header;
        hdr.flags &= static_cast<uint8_t>(~(GBR6_HAS_LEVELNAME | GBR6_HAS_DEATHS | GBR6_HAS_SUBTICK | GBR6_HAS_TPS));
        if (!hdr.levelName.empty())
            hdr.flags |= GBR6_HAS_LEVELNAME;

        auto actions = m.actions;
        toPlayedOrder(actions, &gb::Action::m_frame, &gb::Action::m_subtick);
        std::vector<GBR6Input> p1, p2;
        for (auto const& a : actions) {
            if (!a.isInput())
                continue;
            GBR6Input in;
            in.frame = a.m_frame;
            in.button = static_cast<uint8_t>(a.m_type);
            in.pressed = a.m_holding;
            in.player2 = a.m_player2;
            (a.m_player2 ? p2 : p1).push_back(in);
        }
        auto f = GBR6File::fromInputs(hdr, std::move(p1), std::move(p2));

        for (auto const& a : actions) {
            if (macrocheck::isReset(a))
                f.deaths.push_back({a.m_frame, static_cast<uint8_t>(a.m_type)});
            else if (a.m_type == gb::ActionType::TPS && a.m_frame > 0 && validTps(a.m_tps))
                f.tpsChanges.push_back({a.m_frame, a.m_tps});
            else if (a.m_type == gb::ActionType::Player && a.m_box.valid())
                f.boxes.push_back({a.m_frame, a.m_player2, a.m_box});
            else if (a.isInput() && a.m_subtick > 0.0 && a.m_subtick < 1.0)
                f.subticks.push_back(
                    {a.m_frame, static_cast<uint8_t>(a.m_type), a.m_holding, a.m_player2, a.m_subtick});
        }
        if (!f.deaths.empty())
            f.header.flags |= GBR6_HAS_DEATHS;
        if (!f.subticks.empty())
            f.header.flags |= GBR6_HAS_SUBTICK;
        if (!f.tpsChanges.empty())
            f.header.flags |= GBR6_HAS_TPS;
        return f;
    }

    std::optional<Macro> load(fs::path const& path, std::string* error) {
        auto fail = [&](std::string why) -> std::optional<Macro> {
            if (error)
                *error = std::move(why);
            return std::nullopt;
        };
        std::error_code ec;
        if (!fs::exists(path, ec))
            return fail("The file isn't there any more.");
        auto f = GBR6File::loadFromPath(path);
        if (!f)
            return fail("It isn't a GucciBot (GBR6) macro, or the file is damaged.");
        return fromFile(*f);
    }

    bool save(Macro const& m, fs::path const& path, std::string* error) {
        auto const bytes = toFile(m).serialize();
        fs::path tmp = path;
        tmp += ".tmp";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            if (out)
                out.write(reinterpret_cast<char const*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            out.close();
            if (!out) {
                std::error_code ec;
                fs::remove(tmp, ec);
                if (error)
                    *error = "Couldn't write " + pathToString(tmp.filename()) + ".";
                return false;
            }
        }
        std::error_code ec;
        fs::rename(tmp, path, ec);
        if (ec) {
            fs::remove(tmp, ec);
            if (error)
                *error = "Couldn't replace " + pathToString(path.filename()) + ".";
            return false;
        }
        return true;
    }

    // ------------------------------------------------------------------ facts

    Stats stats(Macro const& m) {
        Stats s;
        for (auto const& a : m.actions) {
            if (a.isInput()) {
                s.inputs++;
                s.subticks += (a.m_subtick > 0.0 && a.m_subtick < 1.0) ? 1 : 0;
                s.player2 |= a.m_player2;
            } else if (macrocheck::isReset(a)) {
                s.resets++;
            } else if (a.m_type == gb::ActionType::TPS) {
                s.tpsChanges++;
            } else if (a.m_type == gb::ActionType::Player) {
                s.boxes++;
            }
            s.lastFrame = std::max(s.lastFrame, a.m_frame);
        }
        auto const r = macrocheck::check(m.actions);
        s.clicks = r.clicks;
        s.problems = static_cast<uint32_t>(r.findings.size());
        return s;
    }

    double tpsBefore(Macro const& m, uint32_t frame) {
        double tps = m.header.tps > 0.f ? static_cast<double>(m.header.tps) : 240.0;
        for (auto const& a : m.actions) {
            if (a.m_frame >= frame)
                break;
            if (a.m_type == gb::ActionType::TPS && validTps(a.m_tps))
                tps = a.m_tps;
        }
        return tps;
    }

    std::vector<TpsChange> tpsChanges(Macro const& m) {
        std::vector<TpsChange> out;
        for (auto const& a : m.actions)
            if (a.m_type == gb::ActionType::TPS)
                out.push_back({a.m_frame, a.m_tps});
        return out;
    }

    bool setTpsChange(Macro& m, uint32_t frame, double tps, std::string* error) {
        if (frame < kFirstFrame) {
            if (error)
                *error = "Frame 0 is the start: change the starting TPS in Metadata instead.";
            return false;
        }
        if (!validTps(tps)) {
            if (error)
                *error = "The TPS has to be a number above 0.";
            return false;
        }
        for (auto& a : m.actions) {
            if (a.m_type == gb::ActionType::TPS && a.m_frame == frame) {
                a.m_tps = tps;
                return true;
            }
        }
        auto at = std::upper_bound(m.actions.begin(), m.actions.end(), frame,
                                   [](uint32_t f, gb::Action const& a) { return f < a.m_frame; });
        m.actions.insert(at, tpsAction(frame, tps));
        return true;
    }

    static constexpr char const* kOwnBox =
        "The 2.1 physics have their own hitbox, so a macro can't have them and hitbox changes.";

    bool setOldPhysics(Macro& m, bool old, std::string* error) {
        if (old && std::any_of(m.actions.begin(), m.actions.end(), [](gb::Action const& a) {
                return a.m_type == gb::ActionType::Player;
            })) {
            if (error)
                *error = kOwnBox;
            return false;
        }
        m.header.physics = old ? 21 : 0;
        return true;
    }

    bool fromOldGame(Macro& m, int later, std::string* error) {
        auto const no = [&](char const* why) {
            if (error)
                *error = why;
            return false;
        };
        if (m.header.physics)
            return no("It's marked as a 2.1 macro already.");
        for (auto const& a : m.actions) {
            if (a.m_type == gb::ActionType::Player)
                return no("It changes the hitbox, so it wasn't made in 2.1.");
            if (a.m_subtick > 0.0)
                return no("It has clicks inside ticks, so it wasn't made in 2.1.");
            if (a.m_frame > 1'000'000'000)
                return no("It's too long.");
        }
        for (auto& a : m.actions) {
            int64_t const old = static_cast<int64_t>(a.m_frame) - kFirstFrame + later;
            a.m_frame = static_cast<uint32_t>(std::max<int64_t>(0, old) * 4 + kFirstFrame);
            if (a.m_type == gb::ActionType::TPS)
                a.m_tps *= 4;
        }
        m.header.tps *= 4;
        m.header.physics = 21;
        return true;
    }

    bool removeTpsChange(Macro& m, uint32_t frame) {
        auto it = std::find_if(m.actions.begin(), m.actions.end(), [frame](gb::Action const& a) {
            return a.m_type == gb::ActionType::TPS && a.m_frame == frame;
        });
        if (it == m.actions.end())
            return false;
        m.actions.erase(it);
        return true;
    }

    gb::PlayerBox boxBefore(Macro const& m, uint32_t frame, bool player2) {
        gb::PlayerBox box;
        for (auto const& a : m.actions) {
            if (a.m_frame >= frame)
                break;
            if (a.m_type == gb::ActionType::Player && a.m_player2 == player2)
                box = a.m_box;
        }
        return box;
    }

    std::vector<BoxChange> boxChanges(Macro const& m) {
        std::vector<BoxChange> out;
        for (auto const& a : m.actions)
            if (a.m_type == gb::ActionType::Player)
                out.push_back({a.m_frame, a.m_player2, a.m_box});
        return out;
    }

    bool setBox(Macro& m, uint32_t frame, bool player2, gb::PlayerBox const& box, std::string* error) {
        if (frame < kFirstFrame || !box.valid()) {
            if (error)
                *error = frame < kFirstFrame
                             ? "The first frame a macro can change something on is frame 1."
                             : "The width and the height have to be between " + num(gb::PlayerBox::kMin) + " and " +
                                   num(gb::PlayerBox::kMax) + ".";
            return false;
        }
        if (m.header.physics) {
            if (error)
                *error = kOwnBox;
            return false;
        }
        for (auto& a : m.actions) {
            if (isBox(a, frame, player2)) {
                a.m_box = box;
                return true;
            }
        }
        auto at = std::upper_bound(m.actions.begin(), m.actions.end(), frame,
                                   [](uint32_t f, gb::Action const& a) { return f < a.m_frame; });
        m.actions.insert(at, boxAction(frame, player2, box));
        return true;
    }

    bool removeBox(Macro& m, uint32_t frame, bool player2) {
        auto it = std::find_if(m.actions.begin(), m.actions.end(),
                               [&](gb::Action const& a) { return isBox(a, frame, player2); });
        if (it == m.actions.end())
            return false;
        m.actions.erase(it);
        return true;
    }

    // ------------------------------------------------------------------ trim

    Outcome trim(Macro const& src, uint32_t start, uint32_t end, bool rebase) {
        Outcome o;
        if (end < start) {
            o.message = "The end frame is before the start frame.";
            return o;
        }
        // end + 1 has to fit: a hold carried past the end is let go of there.
        end = std::min<uint32_t>(end, 0xFFFFFFFDu);
        Actions const& a = src.actions;

        auto const first = std::lower_bound(a.begin(), a.end(), start,
                                            [](gb::Action const& x, uint32_t f) { return x.m_frame < f; });
        auto const last = std::upper_bound(a.begin(), a.end(), end,
                                           [](uint32_t f, gb::Action const& x) { return f < x.m_frame; });
        size_t const i0 = static_cast<size_t>(first - a.begin());
        size_t const i1 = static_cast<size_t>(last - a.begin());

        bool anyInput = false;
        for (size_t i = i0; i < i1 && !anyInput; ++i)
            anyInput = a[i].isInput();
        auto const inherited = heldBefore(a, i0);
        bool const anyInherited = std::find(inherited.begin(), inherited.end(), true) != inherited.end();
        if (!anyInput && !anyInherited) {
            o.message = "There are no inputs between those frames.";
            return o;
        }

        Actions out;
        out.reserve(i1 - i0 + 12);
        // A button held into the range is pressed again where it starts. It
        // goes before the range's own actions on that frame, so a release
        // there still ends it.
        for (int lane = 0; lane < 6; ++lane)
            if (inherited[lane])
                out.push_back(input(start, lane, true));
        // So is a box changed before it.
        bool boxed = false;
        for (bool p2 : {false, true}) {
            auto const box = boxBefore(src, start, p2);
            if (box.plain() ||
                std::any_of(a.begin() + i0, a.begin() + i1, [&](gb::Action const& x) { return isBox(x, start, p2); }))
                continue;
            out.push_back(boxAction(start, p2, box));
            boxed = true;
        }

        // The recorder writes a release after a respawn let go of a button
        // (Check Macro's ReleaseAfterReset). Cut away from the death before
        // it, it would be a release with nothing to end, so it is left out.
        // A release the source itself has no press for stays: that problem
        // is the source's, and is counted as carried over.
        auto const srcReport = macrocheck::check(a);
        std::vector<bool> srcOrphan(a.size(), false);
        for (auto const& f : srcReport.findings)
            if (f.problem == macrocheck::Problem::OrphanRelease && f.index < a.size())
                srcOrphan[f.index] = true;
        auto held = inherited;
        uint32_t dropped = 0;
        for (size_t i = i0; i < i1; ++i) {
            auto const& x = a[i];
            if (macrocheck::isReset(x)) {
                held.fill(false);
            } else if (int const lane = macrocheck::laneOf(x); lane >= 0) {
                if (!x.m_holding && !held[lane] && !srcOrphan[i]) {
                    dropped++;
                    continue;
                }
                held[lane] = x.m_holding;
            }
            out.push_back(x);
        }

        // A button still held at the end is let go of on end + 1 -- if the
        // source lets go of it later (or a death or restart does). One the
        // source holds to its very end stays held, as it was.
        for (int lane = 0; lane < 6; ++lane) {
            if (!held[lane])
                continue;
            bool endsLater = false;
            for (size_t i = i1; i < a.size() && !endsLater; ++i)
                endsLater = macrocheck::isReset(a[i]) || (macrocheck::laneOf(a[i]) == lane && !a[i].m_holding);
            if (endsLater)
                out.push_back(input(end + 1, lane, false));
        }

        o.macro.header = src.header;
        o.macro.header.tps = static_cast<float>(tpsBefore(src, start));
        if (rebase && start > kFirstFrame) {
            uint32_t const shift = start - kFirstFrame;
            for (auto& x : out)
                x.m_frame -= shift;
        }
        o.macro.actions = std::move(out);
        sortByFrame(o.macro.actions);

        judge(o, problemsIn(srcReport, start, end));
        if (!o.ok)
            return o;
        std::string notes;
        if (anyInherited)
            notes += "A button held into the range is pressed again on its first frame. ";
        if (boxed)
            notes += "The player's hitbox is what it was there. ";
        if (dropped)
            notes += std::to_string(dropped) + " release(s) that only followed a death before the range were left out. ";
        if (rebase && start > kFirstFrame)
            notes += "Frame " + std::to_string(start) + " is now frame 1. ";
        if (o.carriedProblems)
            notes += std::to_string(o.carriedProblems) + " problem(s) in that range came from the source. ";
        o.message = notes;
        return o;
    }

    // ------------------------------------------------------------------ merge

    Outcome merge(Macro const& a, Macro const& b, uint32_t gap) {
        Outcome o;
        bool aInputs = std::any_of(a.actions.begin(), a.actions.end(), isInput);
        bool bInputs = std::any_of(b.actions.begin(), b.actions.end(), isInput);
        if (!aInputs || !bInputs) {
            o.message = !aInputs ? "Macro A has no inputs." : "Macro B has no inputs.";
            return o;
        }
        if (a.header.physics != b.header.physics) {
            o.message = "One of them plays with the 2.1 physics and the other doesn't.";
            return o;
        }

        uint32_t const lastA = a.actions.back().m_frame;
        uint32_t const lastB = b.actions.back().m_frame;
        uint64_t const base64 = static_cast<uint64_t>(lastA) + gap;
        if (base64 + lastB + 2 > 0xFFFFFFFEull) {
            o.message = "The two together run past the last frame a macro can hold.";
            return o;
        }
        uint32_t const base = static_cast<uint32_t>(base64);

        Actions out = a.actions;
        out.reserve(a.actions.size() + b.actions.size() + 8);

        // A's open holds end where B begins, before any of B's actions there.
        // B's frame 0 is `base`, and nothing of B's sits there (playback
        // never asks for frame 0), but with no gap that is also A's last
        // frame -- then the release goes one frame later, still ahead of B's
        // own actions on that frame.
        auto const held = heldBefore(a.actions, a.actions.size());
        bool const anyHeld = std::find(held.begin(), held.end(), true) != held.end();
        uint32_t const releaseAt = std::max(base, lastA + 1);
        for (int lane = 0; lane < 6; ++lane)
            if (held[lane])
                out.push_back(input(releaseAt, lane, false));

        // B ran at its own header's TPS from its first frame; A may end at
        // another. The change is handed over with B's frame 1 (on the tick
        // that was B's first), so that tick already runs at B's rate.
        double const endA = tpsBefore(a, 0xFFFFFFFFu);
        double const startB = b.header.tps > 0.f ? static_cast<double>(b.header.tps) : 240.0;
        bool const tpsJoin = std::fabs(endA - startB) > 1e-9;
        if (tpsJoin)
            out.push_back(tpsAction(base + kFirstFrame, startB));
        // B started with the player as GD has it.
        bool boxJoin = false;
        for (bool p2 : {false, true}) {
            if (boxBefore(a, 0xFFFFFFFFu, p2).plain() ||
                std::any_of(b.actions.begin(), b.actions.end(),
                            [&](gb::Action const& x) { return isBox(x, kFirstFrame, p2); }))
                continue;
            out.push_back(boxAction(base + kFirstFrame, p2, {}));
            boxJoin = true;
        }

        for (auto x : b.actions) {
            x.m_frame += base;
            out.push_back(x);
        }

        o.macro.header = a.header;
        o.macro.actions = std::move(out);
        sortByFrame(o.macro.actions);

        uint32_t const srcProblems = static_cast<uint32_t>(macrocheck::check(a.actions).findings.size() +
                                                           macrocheck::check(b.actions).findings.size());
        judge(o, srcProblems);
        if (!o.ok)
            return o;

        std::string notes = "B starts at frame " + std::to_string(base) + ". ";
        if (anyHeld)
            notes += "A ended holding a button; it's let go of before B starts. ";
        if (tpsJoin)
            notes += "TPS changes from " + num(endA) + " to " + num(startB) + " where B starts. ";
        if (boxJoin)
            notes += "The player's hitbox is back to normal where B starts. ";
        notes += headerNotes(a, b);
        if (o.carriedProblems)
            notes += std::to_string(o.carriedProblems) + " problem(s) came from the sources. ";
        o.message = notes;
        return o;
    }

    Outcome join(Macro const& a, Macro const& b, uint32_t at) {
        Outcome o;
        bool const aInputs = std::any_of(a.actions.begin(), a.actions.end(), isInput);
        bool const bInputs = std::any_of(b.actions.begin(), b.actions.end(), isInput);
        if (!aInputs || !bInputs) {
            o.message = !aInputs ? "Macro A has no inputs." : "Macro B has no inputs.";
            return o;
        }
        if (a.header.physics != b.header.physics) {
            o.message = "One of them plays with the 2.1 physics and the other doesn't.";
            return o;
        }

        if (at == 0) {
            at = std::max(b.actions.front().m_frame, kFirstFrame);
            // All A may still do by then is let go of a button right there
            // (Trim ends a hold on the frame after its stretch).
            for (auto const& x : a.actions) {
                if (x.m_frame < at || (x.m_frame == at && isInput(x) && !x.m_holding))
                    continue;
                o.message = "A still does something after B's first action (frame " + std::to_string(at) +
                            "). Set the frame where B takes over.";
                return o;
            }
        }

        auto const indexAt = [at](Actions const& v) {
            return static_cast<size_t>(
                std::lower_bound(v.begin(), v.end(), at,
                                 [](gb::Action const& x, uint32_t f) { return x.m_frame < f; }) -
                v.begin());
        };
        size_t const endA = indexAt(a.actions);
        size_t const startB = indexAt(b.actions);
        uint32_t const leftOutA = static_cast<uint32_t>(std::count_if(a.actions.begin() + endA, a.actions.end(), isInput));
        uint32_t const leftOutB = static_cast<uint32_t>(std::count_if(b.actions.begin(), b.actions.begin() + startB, isInput));
        std::string const frame = std::to_string(at);

        auto const heldA = heldBefore(a.actions, endA);
        auto heldB = heldBefore(b.actions, startB);
        if (!std::any_of(a.actions.begin(), a.actions.begin() + endA, isInput)) {
            o.message = "A has no inputs before frame " + frame + ".";
            return o;
        }
        if (!std::any_of(b.actions.begin() + startB, b.actions.end(), isInput) &&
            std::find(heldB.begin(), heldB.end(), true) == heldB.end()) {
            o.message = "B has no inputs from frame " + frame + " on.";
            return o;
        }

        // One with nothing before `at` was cut there, or only starts there:
        // its header may hold just the rate it had at the cut, so its time
        // can't be told.
        double const rateA = tpsBefore(a, at);
        double const rateB = tpsBefore(b, at);
        double const timeA = timeAt(a, at);
        double const timeB = timeAt(b, at);
        if (startB > 0 && std::fabs(timeA - timeB) > 0.5 * std::max(1.0 / rateA, 1.0 / rateB)) {
            o.message = "Frame " + frame + " isn't the same moment in both: A gets there after " + num(timeA) +
                        " s and B after " + num(timeB) + " s, since their TPS differ before it.";
            return o;
        }

        std::vector<bool> skip(b.actions.size(), false);
        bool stays = false, letGo = false, pressed = false;
        Actions out(a.actions.begin(), a.actions.begin() + endA);
        out.reserve(endA + b.actions.size() - startB + 8);
        for (int lane = 0; lane < 6; ++lane) {
            if (startB == 0 && heldA[lane]) {
                for (size_t i = 0; i < b.actions.size() && b.actions[i].m_frame == at; ++i) {
                    if (macrocheck::isReset(b.actions[i]))
                        break;
                    if (macrocheck::laneOf(b.actions[i]) != lane)
                        continue;
                    skip[i] = heldB[lane] = b.actions[i].m_holding;
                    break;
                }
            }
            stays |= heldA[lane] && heldB[lane];
            if (heldA[lane] == heldB[lane])
                continue;
            (heldB[lane] ? pressed : letGo) = true;
            out.push_back(input(at, lane, heldB[lane]));
        }

        bool const tpsJoin = std::fabs(rateA - rateB) > 1e-9;
        bool const bSetsTps = std::any_of(b.actions.begin() + startB, b.actions.end(), [at](gb::Action const& x) {
            return x.m_frame == at && x.m_type == gb::ActionType::TPS;
        });
        if (tpsJoin && !bSetsTps)
            out.push_back(tpsAction(at, rateB));
        // A player's box: how B has it there. (A change on `at` that says what
        // A has already is the one Trim puts at a stretch's start.)
        bool boxJoin = false;
        for (bool p2 : {false, true}) {
            auto const boxA = boxBefore(a, at, p2);
            auto const own = std::find_if(b.actions.begin() + startB, b.actions.end(),
                                          [&](gb::Action const& x) { return isBox(x, at, p2); });
            if (own != b.actions.end()) {
                if (startB == 0 && own->m_box == boxA)
                    skip[static_cast<size_t>(own - b.actions.begin())] = true;
                continue;
            }
            auto const boxB = boxBefore(b, at, p2);
            if (boxA == boxB)
                continue;
            out.push_back(boxAction(at, p2, boxB));
            boxJoin = true;
        }

        std::vector<size_t> fromB;  // where in B each action from outB on came from
        size_t const outB = out.size();
        for (size_t i = startB; i < b.actions.size(); ++i) {
            if (skip[i])
                continue;
            fromB.push_back(i);
            out.push_back(b.actions[i]);
        }

        // As in trim: the release the recorder writes after a respawn has
        // nothing to end once the death before it is left out. One B itself
        // has no press for is B's own problem, and stays.
        auto const reportA = macrocheck::check(a.actions);
        auto const reportB = macrocheck::check(b.actions);
        std::vector<bool> ownOrphan(b.actions.size(), false);
        for (auto const& f : reportB.findings)
            if (f.problem == macrocheck::Problem::OrphanRelease && f.index < b.actions.size())
                ownOrphan[f.index] = true;
        auto const joined = macrocheck::check(out);
        uint32_t dropped = 0;
        for (auto f = joined.findings.rbegin(); f != joined.findings.rend(); ++f) {
            if (f->problem != macrocheck::Problem::OrphanRelease || f->index < outB ||
                ownOrphan[fromB[f->index - outB]])
                continue;
            out.erase(out.begin() + f->index);
            dropped++;
        }

        o.macro.header = a.header;
        o.macro.actions = std::move(out);
        sortByFrame(o.macro.actions);

        judge(o, problemsIn(reportA, 0, at - 1) + problemsIn(reportB, at, 0xFFFFFFFFu));
        if (!o.ok)
            return o;

        std::string notes = "B takes over at frame " + frame + ". ";
        if (leftOutA || leftOutB)
            notes += "Left out: " + std::to_string(leftOutA) + " input(s) A has from there on and " +
                     std::to_string(leftOutB) + " B has before it. ";
        if (stays)
            notes += "A button both hold there stays held. ";
        if (letGo)
            notes += "A button only A holds there is let go of. ";
        if (pressed)
            notes += "A button only B holds there is pressed. ";
        if (tpsJoin)
            notes += "TPS changes from " + num(rateA) + " to " + num(rateB) +
                     " there; if B ran at that rate from the start of the level, the frame isn't the same moment "
                     "in both. ";
        if (boxJoin)
            notes += "The player's hitbox goes from A's to B's there. ";
        if (dropped)
            notes += std::to_string(dropped) + " release(s) that only followed a death in B before it were left out. ";
        notes += headerNotes(a, b);
        if (o.carriedProblems)
            notes += std::to_string(o.carriedProblems) + " problem(s) came from the sources. ";
        o.message = notes;
        return o;
    }

    // ------------------------------------------------------------------ diff

    Diff diff(Macro const& a, Macro const& b, uint32_t moveWindow) {
        Diff d;
        d.startTpsDiffers = a.header.tps != b.header.tps;
        d.levelDiffers = a.header.levelName != b.header.levelName;
        d.seedDiffers = a.header.rngSeed != b.header.rngSeed;

        // Inputs, one group per lane and direction.
        for (int lane = 0; lane < 6; ++lane) {
            for (int dir = 0; dir < 2; ++dir) {
                bool const press = dir == 0;
                auto pick = [&](Actions const& src) {
                    std::vector<gb::Action const*> v;
                    for (auto const& x : src)
                        if (macrocheck::laneOf(x) == lane && x.m_holding == press)
                            v.push_back(&x);
                    std::stable_sort(v.begin(), v.end(), [](auto* x, auto* y) { return x->m_frame < y->m_frame; });
                    return v;
                };
                auto const A = pick(a.actions);
                auto const B = pick(b.actions);

                std::vector<gb::Action const*> ua, ub;
                size_t i = 0, j = 0;
                while (i < A.size() && j < B.size()) {
                    if (A[i]->m_frame == B[j]->m_frame) {
                        d.matched++;
                        if (A[i]->m_subtick != B[j]->m_subtick) {
                            DiffItem it;
                            it.kind = DiffKind::SubtickDiffers;
                            it.type = A[i]->m_type;
                            it.lane = lane;
                            it.press = press;
                            it.frameA = it.frameB = A[i]->m_frame;
                            it.valueA = A[i]->m_subtick;
                            it.valueB = B[j]->m_subtick;
                            d.items.push_back(it);
                            d.subtick++;
                        }
                        ++i, ++j;
                    } else if (A[i]->m_frame < B[j]->m_frame) {
                        ua.push_back(A[i++]);
                    } else {
                        ub.push_back(B[j++]);
                    }
                }
                ua.insert(ua.end(), A.begin() + i, A.end());
                ub.insert(ub.end(), B.begin() + j, B.end());

                auto only = [&](gb::Action const* x, bool inA) {
                    DiffItem it;
                    it.kind = inA ? DiffKind::OnlyA : DiffKind::OnlyB;
                    it.type = x->m_type;
                    it.lane = lane;
                    it.press = press;
                    (inA ? it.frameA : it.frameB) = x->m_frame;
                    d.items.push_back(it);
                    (inA ? d.onlyA : d.onlyB)++;
                };
                i = 0, j = 0;
                while (i < ua.size() && j < ub.size()) {
                    uint32_t const fa = ua[i]->m_frame, fb = ub[j]->m_frame;
                    uint32_t const dist = fa > fb ? fa - fb : fb - fa;
                    if (dist <= moveWindow) {
                        DiffItem it;
                        it.kind = DiffKind::Moved;
                        it.type = ua[i]->m_type;
                        it.lane = lane;
                        it.press = press;
                        it.frameA = fa;
                        it.frameB = fb;
                        d.items.push_back(it);
                        d.moved++;
                        ++i, ++j;
                    } else if (fa < fb) {
                        only(ua[i++], true);
                    } else {
                        only(ub[j++], false);
                    }
                }
                for (; i < ua.size(); ++i)
                    only(ua[i], true);
                for (; j < ub.size(); ++j)
                    only(ub[j], false);
            }
        }

        // Deaths, restarts, TPS changes and the players' boxes: the same type
        // on the same frame (and for the same player) is the same event.
        auto const order = [](gb::Action const* x) { return std::tuple(x->m_frame, x->m_type, x->m_player2); };
        auto events = [&order](Actions const& src) {
            std::vector<gb::Action const*> v;
            for (auto const& x : src)
                if (!x.isInput())
                    v.push_back(&x);
            std::stable_sort(v.begin(), v.end(), [&](auto* x, auto* y) { return order(x) < order(y); });
            return v;
        };
        auto const EA = events(a.actions);
        auto const EB = events(b.actions);
        auto onlyEvent = [&](gb::Action const* x, bool inA) {
            DiffItem it;
            it.kind = inA ? DiffKind::OnlyA : DiffKind::OnlyB;
            it.type = x->m_type;
            (inA ? it.frameA : it.frameB) = x->m_frame;
            (inA ? it.valueA : it.valueB) = x->m_tps;
            it.player2 = x->m_player2;
            (inA ? it.boxA : it.boxB) = x->m_box;
            d.items.push_back(it);
            (inA ? d.onlyA : d.onlyB)++;
        };
        size_t i = 0, j = 0;
        while (i < EA.size() && j < EB.size()) {
            auto const* x = EA[i];
            auto const* y = EB[j];
            if (order(x) == order(y)) {
                if (x->m_type == gb::ActionType::Player && !(x->m_box == y->m_box)) {
                    DiffItem it;
                    it.kind = DiffKind::BoxDiffers;
                    it.type = x->m_type;
                    it.frameA = it.frameB = x->m_frame;
                    it.player2 = x->m_player2;
                    it.boxA = x->m_box;
                    it.boxB = y->m_box;
                    d.items.push_back(it);
                }
                if (x->m_type == gb::ActionType::TPS && x->m_tps != y->m_tps) {
                    DiffItem it;
                    it.kind = DiffKind::TpsDiffers;
                    it.type = x->m_type;
                    it.frameA = it.frameB = x->m_frame;
                    it.valueA = x->m_tps;
                    it.valueB = y->m_tps;
                    d.items.push_back(it);
                    d.tps++;
                }
                ++i, ++j;
            } else if (order(x) < order(y)) {
                onlyEvent(EA[i++], true);
            } else {
                onlyEvent(EB[j++], false);
            }
        }
        for (; i < EA.size(); ++i)
            onlyEvent(EA[i], true);
        for (; j < EB.size(); ++j)
            onlyEvent(EB[j], false);

        std::stable_sort(d.items.begin(), d.items.end(), [](DiffItem const& x, DiffItem const& y) {
            uint32_t const fx = x.kind == DiffKind::Moved ? std::min(x.frameA, x.frameB) : x.frame();
            uint32_t const fy = y.kind == DiffKind::Moved ? std::min(y.frameA, y.frameB) : y.frame();
            return fx < fy;
        });
        return d;
    }

} // namespace gucci::macroops
