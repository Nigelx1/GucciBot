#include "ai/fixer.hpp"

#include "absense/glue.hpp"
#include "absense/judge.hpp"
#include "ai/sim.hpp"
#include "ai/start.hpp"
#include "core/GucciBot.hpp"
#include "legacy/game.hpp"
#include "tools/macro_fix.hpp"
#include "tools/macro_ops.hpp"

#include <Geode/Geode.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

using namespace geode::prelude;
namespace fs = std::filesystem;

namespace gucci::ai {

    namespace {

        namespace mo = gucci::macroops;
        using Clock = job::Clock;

        class Fix final : public job::Job {
        public:
            FixOptions opt;
            fs::path path;
            mo::Macro macro;

            char const* kind() const override { return "fix"; }

            bool slice(Clock::time_point until) override {
                if (m_t0 == Clock::time_point{}) m_t0 = Clock::now();
                switch (m_phase) {
                    case Phase::Start: return begin();
                    case Phase::Look: return look();
                    default: return search(until);
                }
            }

            void cancel() override { letGo(); }

        private:
            enum class Phase { Start, Look, Search };

            // How far a run gets.
            struct Run {
                int ticks = 0;  // played; the death is in the last one
                float x = 0.f;
                bool complete = false;
                bool same = false;  // it went back onto the run it was tried on: nothing gained
            };
            struct Found {
                fix::Events events;
                Run run;
            };
            // A macro, the place it dies at, and what got past that.
            struct Node {
                fix::Events events;
                Run run;
                fix::Tries tries;
                std::vector<Found> found;
                int budget = 0;
                int children = 0;
            };

            static constexpr int kMixes = 400;    // mixed tries before going on from the best find
            static constexpr int kPatience = 4000;  // tries at one place before going back
            static constexpr int kChildren = 4;
            static constexpr int kRefusals = 8;
            static constexpr int kChecks = 12;  // times the game is asked along the way
            static constexpr double kBack = 8.0;  // seconds before a death the saved states reach

            // ---------------------------------------------- start and first look

            bool begin() {
                std::string why;
                if (!m_start.requested()) {
                    progress = "going to the level's start";
                    m_start.request(macro.header.tps);
                    return false;
                }
                switch (m_start.service(why)) {
                    case LevelStart::Step::Waiting: return false;
                    case LevelStart::Step::Failed: return fail(why);
                    default: break;
                }
                auto* pl = PlayLayer::get();
                if (!sim::begin(pl, m_start.start(), why)) return fail(why);
                m_tps = GucciEngine::get()->updater.m_tps;
                m_first = sim::startFrame(*m_start.start()) + 1;
                sim::State st;
                sim::read(st);
                m_length = st.levelLength;
                for (auto const& a : macro.actions) {
                    if (a.m_type != gb::ActionType::Jump) continue;
                    int const t = std::max(0, (int)a.m_frame - m_first);
                    // Both players' recordings of one press are one here.
                    if (!m_original.empty() && m_original.back().tick == t && m_original.back().down == a.m_holding)
                        continue;
                    m_original.push_back({t, t, a.m_holding});
                }
                m_zero = sim::newSnapshot();
                sim::save(*m_zero);
                m_phase = Phase::Look;
                progress = "playing the macro";
                return false;
            }

            // Where it dies: in the game first, then in the copies, which have to agree.
            bool look() {
                m_from = m_best = fromStart(m_original);
                m_bestEvents = m_original;
                Real const real = inGame(m_original, m_from, 60000.0);
                if (real.through) return done("It gets through already, so there's nothing to fix.", true);
                if (!real.died)
                    return done("This level is too heavy to play the macro through once first, so it can't look for "
                                "a fix here.", false);
                float const x = m_from.x;
                m_from.x = m_best.x = real.x;
                if (m_from.complete || std::abs(real.ticks - m_from.ticks) > 2)
                    return done(fmt::format("It dies at {:.1f}% in the game{}, so it can't look for a fix here.",
                                            percent(real.x),
                                            m_from.complete
                                                ? std::string(", but not in the simulation this searches with")
                                                : fmt::format(" and at {:.1f}% in the simulation this searches with",
                                                              percent(x))),
                                false);
                m_checkedTo = m_from.ticks;
                push(m_original, m_from);
                m_phase = Phase::Search;
                return false;
            }

            // ---------------------------------------------- the search

            bool search(Clock::time_point until) {
                do {
                    if (seconds() >= opt.maxSeconds) return over("The time is up.");
                    if (m_nodes.empty()) return over("Nothing it tried gets further.");
                    if (Node& n = m_nodes.back(); n.tries.count() >= n.budget) {
                        Next const now = next(n);
                        if (now == Next::Over) return true;
                        if (now == Next::Changed) continue;
                    }
                    Node& at = m_nodes.back();
                    int first = 0;
                    fix::Events const events = at.tries.next(first);
                    Run const run = from(at, events, first);
                    m_tries++;
                    if (run.same) continue;
                    if (run.complete) {
                        better(events, run);
                        if (through(events, run)) return true;
                        continue;
                    }
                    if (run.ticks < at.run.ticks + (int)(0.15 * m_tps)) continue;
                    better(events, run);
                    keep(at, events, run);
                    // Ten more seconds on the macro's own clicks: it's back on track.
                    if (run.ticks > at.run.ticks + (int)(10.0 * m_tps)) at.budget = 0;
                } while (Clock::now() < until);
                say();
                return false;
            }

            // The place has had its tries: on from the best find, more tries, or
            // back to the place before.
            enum class Next { More, Changed, Over };
            Next next(Node& n) {
                if (n.children < kChildren && n.children < (int)n.found.size()) {
                    Found const f = n.found[(size_t)n.children++];
                    // The copies can die where the game doesn't, so after a real
                    // step forward the game says how far this one gets.
                    if (m_checks < kChecks && f.run.ticks > m_checkedTo + (int)(3.0 * m_tps)) {
                        m_checks++;
                        m_checkedTo = f.run.ticks;
                        Real const real = inGame(f.events, f.run, 30000.0);
                        if (real.through) {
                            better(f.events, f.run);
                            save(f.events, "The game played it to the end too.", "_fixed", true);
                            return Next::Over;
                        }
                        if (real.died && std::abs(real.ticks - f.run.ticks) > 2) return Next::Changed;
                    }
                    push(f.events, f.run);
                    return Next::Changed;
                }
                bool const root = m_nodes.size() == 1;
                if (root || !n.tries.random() || (n.found.empty() && n.tries.count() < kPatience)) {
                    n.budget = n.tries.count() + kMixes;
                    n.children = 0;
                    if (root) n.found.clear();  // those all led nowhere
                    return Next::More;
                }
                m_nodes.pop_back();
                return Next::Changed;
            }

            void push(fix::Events const& events, Run const& run) {
                Node n;
                n.events = events;
                n.run = run;
                n.tries = fix::Tries(events, run.ticks - 1, m_tps, ++m_seed);
                // The single moves (six sizes, four ways) and some mixes.
                int around = 0;
                for (auto const& e : events) around += e.tick < run.ticks && e.tick >= run.ticks - (int)(1.5 * m_tps);
                n.budget = around * 24 + kMixes;
                m_nodes.push_back(std::move(n));
                m_ready = nullptr;
            }

            void keep(Node& n, fix::Events const& events, Run const& run) {
                for (auto const& f : n.found)
                    if (std::abs(f.run.ticks - run.ticks) <= 2) return;  // the earlier one changed less
                auto const at = std::find_if(n.found.begin(), n.found.end(),
                                             [&](Found const& f) { return f.run.ticks < run.ticks; });
                n.found.insert(at, {events, run});
                if (n.found.size() > 12) n.found.pop_back();
            }

            void better(fix::Events const& events, Run const& run) {
                if (run.ticks <= m_best.ticks && !run.complete) return;
                m_best = run;
                m_bestEvents = events;
            }

            // It got to the end in the copies: the game has the last word.
            bool through(fix::Events const& events, Run const& run) {
                Real const real = inGame(events, run, 30000.0);
                if (real.through) return save(events, "The game played it to the end too.", "_fixed", true);
                if (!real.died)
                    return save(events, "The game couldn't check it, so play it once to be sure.", "_fixed", true);
                m_best = m_from;
                m_bestEvents = m_original;
                if (++m_refused < kRefusals) return false;
                return done(fmt::format("It found changes that get through in the simulation, but in the game they "
                                        "die at {:.1f}%.", percent(real.x)), false);
            }

            bool over(std::string const& why) {
                if (m_best.ticks > m_from.ticks + (int)(0.5 * m_tps)) {
                    Real const real = inGame(m_bestEvents, m_best, 30000.0);
                    if (real.through)
                        return save(m_bestEvents, "The game played it to the end too.", "_fixed", true);
                    if (real.died && real.ticks > m_from.ticks + (int)(0.5 * m_tps)) {
                        m_best.x = real.x;
                        return save(m_bestEvents,
                                    fmt::format("{} It dies at {:.1f}% now instead of {:.1f}%.", why, percent(real.x),
                                                percent(m_from.x)),
                                    "_further", false);
                    }
                }
                m_best = m_from;
                return done(fmt::format("{} It still dies at {:.1f}%.", why, percent(m_from.x)), false);
            }

            // ---------------------------------------------- playing

            Run fromStart(fix::Events const& events) {
                sim::restore(*m_zero);
                size_t next = 0;
                bool held = false;
                return go(events, next, 0, held, nullptr);
            }

            // Plays on until the death or the end.
            Run go(fix::Events const& events, size_t next, int t, bool held, Node const* base, int settled = 0) {
                Run run;
                int const limit = (int)(m_tps * 60.0 * 20.0);
                sim::State st;
                for (; t < limit; t++) {
                    uint8_t presses = 0;
                    fix::play(events, next, t, presses, held);
                    bool const dead = sim::step(presses, held);
                    sim::read(st);
                    if (dead || st.complete) {
                        t++;
                        break;
                    }
                    if (base && t >= settled && alike(st, t)) {
                        run.same = true;
                        return run;
                    }
                }
                run.ticks = t;
                run.x = st.p[0].x;
                run.complete = st.complete && !st.dead;
                return run;
            }

            // Whether a try stands exactly where the run it changes stood.
            bool alike(sim::State const& st, int t) const {
                size_t const i = (size_t)(t - m_pathFrom);
                if (t < m_pathFrom || i >= m_path.size()) return false;
                auto const& o = m_path[i];
                for (int p = 0; p < std::max(1, st.count); p++) {
                    auto const &a = st.p[p], &b = o.p[p];
                    if (a.x != b.x || a.y != b.y || a.yVel != b.yVel || a.mode != b.mode || a.held != b.held ||
                        a.onGround != b.onGround || a.upsideDown != b.upsideDown || a.dashing != b.dashing ||
                        a.mini != b.mini || a.rotation != b.rotation || a.button != b.button)
                        return false;
                }
                return st.count == o.count;
            }

            // Saved states over the last seconds before the node's death, and
            // the run itself there.
            void ready(Node const& n) {
                if (m_ready == &n && m_readyTicks == n.run.ticks) return;
                m_ready = &n;
                m_readyTicks = n.run.ticks;
                int const every = std::max(1, (int)std::lround(m_tps / 20.0));
                m_pathFrom = std::max(0, n.run.ticks - 1 - (int)(kBack * m_tps));
                m_path.clear();
                m_used = 0;
                sim::restore(*m_zero);
                size_t next = 0;
                bool held = false;
                sim::State st;
                for (int t = 0; t < n.run.ticks; t++) {
                    if (t >= m_pathFrom && (t - m_pathFrom) % every == 0) {
                        if (m_used == m_saved.size()) m_saved.push_back({sim::newSnapshot()});
                        auto& s = m_saved[m_used++];
                        sim::save(*s.state);
                        s.tick = t;
                        s.next = next;
                        s.held = held;
                    }
                    uint8_t presses = 0;
                    fix::play(n.events, next, t, presses, held);
                    bool const dead = sim::step(presses, held);
                    if (t >= m_pathFrom) {
                        sim::read(st);
                        m_path.push_back(st);
                    }
                    if (dead) break;
                }
            }

            Run from(Node const& n, fix::Events const& events, int first) {
                ready(n);
                // Where the changes end: from there on it may be the old run again.
                size_t i = events.size(), o = n.events.size();
                while (i > 0 && o > 0 && events[i - 1].tick == n.events[o - 1].tick &&
                       events[i - 1].down == n.events[o - 1].down)
                    i--, o--;
                int const settled = std::max(i ? events[i - 1].tick : 0, o ? n.events[o - 1].tick : 0);
                size_t k = m_used;
                while (k > 0 && m_saved[k - 1].tick > first) k--;
                if (k == 0) {
                    sim::restore(*m_zero);
                    return go(events, 0, 0, false, &n, settled);
                }
                auto& s = m_saved[k - 1];
                sim::restore(*s.state);
                return go(events, s.next, s.tick, s.held, &n, settled);
            }

            // The real game plays all of it, from the same start. Neither
            // through nor died: it took too long.
            struct Real {
                bool through = false, died = false;
                int ticks = 0;
                float x = 0.f;
            };
            Real inGame(fix::Events const& events, Run const& run, double mayTakeMs) {
                // The game notes the end a little after the copies do. A macro
                // that lives on for ten seconds after its last click is through.
                int const last = events.empty() ? 0 : events.back().tick;
                int const n = run.complete ? run.ticks + std::max(60, 2 * (int)m_tps)
                                           : std::max(run.ticks, last) + (int)(10.0 * m_tps);
                std::vector<TickInput> in((size_t)n);
                size_t next = 0;
                bool held = false;
                for (int t = 0; t < n; t++) {
                    fix::play(events, next, t, in[(size_t)t].presses, held);
                    in[(size_t)t].held = held;
                }
                absense::judge::Options jo;
                jo.maxMs = 8000.0;
                jo.mayTakeMs = mayTakeMs;
                std::vector<TraceSample> trace;
                sim::suspend();
                auto const r = absense::judge::run(in, n, &trace, jo);
                sim::resume();
                Real real;
                real.died = r.ran && r.died;
                real.through = r.ran && !r.died && (r.complete || !r.stoppedByClock);
                real.ticks = r.survived + 1;
                real.x = trace.empty() ? 0.f : trace.back().x;
                return real;
            }

            // ---------------------------------------------- the end

            bool save(fix::Events const& events, std::string const& words, char const* suffix, bool fixed) {
                mo::Macro out = macro;
                std::erase_if(out.actions, [](auto const& a) { return a.m_type == gb::ActionType::Jump; });
                int shifted = 0, most = 0, added = 0, kept = 0;
                for (auto const& e : events) {
                    typename std::decay_t<decltype(out.actions)>::value_type a{};
                    a.m_frame = (uint32_t)(e.tick + m_first);
                    a.m_type = gb::ActionType::Jump;
                    a.m_holding = e.down;
                    out.actions.push_back(a);
                    kept += !e.added;
                    added += e.added && e.down;
                    if (!e.added && fix::moved(e)) {
                        shifted++;
                        most = std::max(most, fix::moved(e));
                    }
                }
                std::stable_sort(out.actions.begin(), out.actions.end(),
                                 [](auto const& a, auto const& b) { return a.m_frame < b.m_frame; });
                int const gone = ((int)m_original.size() - kept) / 2;
                auto const saved = GucciEngine::get()->saveMacroNextTo(out, path, opt.name, suffix);
                std::string what;
                auto add = [&](std::string const& s) { what += (what.empty() ? "" : ", ") + s; };
                if (shifted)
                    add(fmt::format("{} press{} or release{} moved (by {} tick{} at most)", shifted,
                                    shifted == 1 ? "" : "es", shifted == 1 ? "" : "s", most,
                                    most == 1 ? "" : "s"));
                if (added) add(fmt::format("{} click{} added", added, added == 1 ? "" : "s"));
                if (gone) add(fmt::format("{} click{} left out", gone, gone == 1 ? "" : "s"));
                m_out["saved"] = saved.savedAs;
                m_out["moved"] = shifted;
                m_out["moved_most"] = most;
                m_out["added"] = added;
                m_out["left_out"] = gone;
                m_out["fixed"] = fixed;
                if (!saved.outcome.ok) return done("It couldn't be saved: " + saved.outcome.message, false);
                return done(fmt::format("{}: {}. {} Saved as '{}'.", fixed ? "Fixed" : "Changed", what, words,
                                        saved.savedAs),
                            fixed);
            }

            bool done(std::string const& text, bool good) {
                m_out["text"] = text;
                m_out["good"] = good;
                m_out["from_percent"] = (double)percent(m_from.x);
                m_out["to_percent"] = m_best.complete ? 100.0 : (double)percent(m_best.x);
                m_out["tries"] = m_tries;
                m_out["refused"] = m_refused;
                m_out["seconds"] = seconds();
                m_out["ticks"] = m_from.ticks;
                result = m_out;
                progress = text;
                letGo();
                return true;
            }

            bool fail(std::string const& why) {
                error = why;
                letGo();
                return true;
            }

            void letGo() {
                m_saved.clear();
                m_zero.reset();
                if (sim::open()) sim::end();
                m_start.release();
            }

            void say() {
                progress = fmt::format("It dies at {:.1f}%. {} changes tried", percent(m_from.x), m_tries);
                if (m_best.ticks > m_from.ticks + (int)(0.5 * m_tps))
                    progress += fmt::format(", the best gets to {:.1f}%", percent(m_best.x));
            }

            float percent(float x) const { return m_length > 0.f ? std::clamp(100.f * x / m_length, 0.f, 100.f) : 0.f; }
            double seconds() const { return std::chrono::duration<double>(Clock::now() - m_t0).count(); }

            struct Saved {
                sim::SnapshotPtr state;
                int tick = 0;
                size_t next = 0;
                bool held = false;
            };

            Phase m_phase = Phase::Start;
            Clock::time_point m_t0{};
            LevelStart m_start;
            sim::SnapshotPtr m_zero;
            double m_tps = 240.0;
            int m_first = 1;  // the frame of tick 0's input
            float m_length = 0.f;
            fix::Events m_original, m_bestEvents;
            Run m_from, m_best;
            std::vector<Node> m_nodes;
            Node const* m_ready = nullptr;  // the node m_saved and m_path are of
            int m_readyTicks = 0;
            std::vector<Saved> m_saved;
            size_t m_used = 0;
            std::vector<sim::State> m_path;
            int m_pathFrom = 0;
            uint64_t m_seed = 0;
            int m_tries = 0, m_refused = 0, m_checks = 0, m_checkedTo = 0;
            matjson::Value m_out = matjson::Value::object();
        };

    }  // namespace

    std::unique_ptr<job::Job> makeFix(FixOptions const& options, std::string& why) {
        auto* pl = PlayLayer::get();
        if (!pl || !pl->m_player1 || !pl->m_level || !pl->m_levelSettings) {
            why = "Open the level first.";
            return nullptr;
        }
        if (pl->m_levelSettings->m_platformerMode || pl->m_levelSettings->m_twoPlayerMode) {
            why = "It works on normal levels, not on platformer or two-player ones.";
            return nullptr;
        }
        auto* gb = GucciEngine::get();
        if (gb->isRecording() || gb->isPlaying()) {
            why = "Set the mode to Off first.";
            return nullptr;
        }
        if (legacy::on()) {
            why = "Turn the 2.1 physics off first.";
            return nullptr;
        }
        if (absense::status().running || absense::startPending() || job::busy()) {
            why = "The Pathfinder or another run is still going.";
            return nullptr;
        }
        auto job = std::make_unique<Fix>();
        job->opt = options;
        job->opt.maxSeconds = std::clamp(job->opt.maxSeconds, 1.0, 3600.0);
        job->path = gb->findMacroFile(options.name, options.ext);
        std::string err;
        auto m = job->path.empty() ? std::nullopt : mo::load(job->path, &err);
        if (!m) {
            why = job->path.empty() ? "There's no macro called '" + options.name + "'." : err;
            return nullptr;
        }
        if (m->header.physics) {
            why = "It was made with the 2.1 physics, which this can't play.";
            return nullptr;
        }
        for (auto const& a : m->actions) {
            if (a.isInput() && a.m_subtick != 0.0) why = "It has clicks inside a tick (CBF), which this can't move.";
            else if (a.m_type == gb::ActionType::Player) why = "It changes the hitbox, which this can't play.";
            else if (a.m_type == gb::ActionType::TPS) why = "Its TPS changes on the way, which this can't play.";
            else if (!a.isInput()) why = "It has deaths or restarts in it.";
            if (!why.empty()) return nullptr;
        }
        job->macro = std::move(*m);
        return job;
    }

} // namespace gucci::ai
