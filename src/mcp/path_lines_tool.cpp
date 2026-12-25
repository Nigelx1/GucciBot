// GucciBot (2026-12-22): gucci_path_lines, Show Trajectory's lines read out.
//
// The path preview could only be looked at. gucci_sim_vs_real and
// gucci_abs_simulate play a script in the pathfinder's simulation, whose ticks
// are code of their own (Trajectory::Sim), so a line that only goes wrong when
// it is drawn passes both. This draws the lines the way the game's frame does
// (TrajectoryPredictionService::updatePreview), notes where each line has the
// copies after every tick (Trajectory::m_readLines), and can play each line's
// input for real from the same tick (absense/judge.hpp, which puts the game
// back) to say where line and player part, for either player.

#include "mcp_server.hpp"

#include "absense/compat/bot.hpp"
#include "absense/judge.hpp"
#include "absense/trajectory/trajectory.hpp"
#include "absense/world/world.hpp"
#include "analysis/ac/shim.hpp"
#include "analysis/trajectory.hpp"
#include "core/GucciBot.hpp"

#include <Geode/Geode.hpp>
#include <fmt/format.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

using namespace geode::prelude;

namespace gucci::mcp {

    namespace {

        using Mode = SLSettings::TrajectorySettings::Mode;

        // The tool's settings for one reading; what was set comes back after.
        struct PreviewSettings {
            GucciEngine* gb = GucciEngine::get();
            bool preview = gb->pathPreview;
            bool moving = gb->pathMovingObjects;
            int every = gb->pathMoveStepInterval;
            int length = gb->pathLength;
            ~PreviewSettings() {
                gb->pathPreview = preview;
                gb->pathMovingObjects = moving;
                gb->pathMoveStepInterval = every;
                gb->pathLength = length;
            }
        };

        // The trigger model (absense/world) off for one drawing: what a phone or
        // a Mac draws, where it never turns on.
        struct WithoutWorld {
            bool const was = world::World::disabled;
            explicit WithoutWorld(bool off) {
                if (off) world::World::disabled = true;
            }
            ~WithoutWorld() { world::World::disabled = was; }
        };

        char const* kindOf(int mode) {
            switch (mode & Trajectory::CLICK_MASK) {
                case Mode::Hold: return "hold";
                case Mode::Swift: return "swift";
                case Mode::Release: return "release";
                case Mode::Double: return "double";
                case Mode::Tap: return "tap";
                case Mode::DoubleHeld: return "double held";
                default: return "?";
            }
        }

        // The line's input as a script (what runPrediction gives its copy). The
        // last entry repeats, so a press is never the last one.
        std::vector<TickInput> inputsOf(int mode, bool down) {
            switch (mode & Trajectory::CLICK_MASK) {
                case Mode::Hold: return {{(uint8_t)(down ? 0 : 1), true}, {0, true}};
                case Mode::Swift: return {{1, false}, {0, false}};
                case Mode::Double: return {{2, false}, {0, false}};
                case Mode::Tap: return {{1, true}, {0, false}};
                case Mode::DoubleHeld: return {{2, true}, {0, false}};
                default: return {{0, false}};
            }
        }

        bool jumpHeld(PlayerObject* p) {
            if (!p) return false;
            auto const it = p->m_holdingButtons.find(static_cast<int>(PlayerButton::Jump));
            return it != p->m_holdingButtons.end() && it->second;
        }

        TraceSample realSample(PlayerObject* p, int tick) {
            TraceSample s;
            auto const& at = p->getPosition();
            s.tick = tick;
            s.x = at.x;
            s.y = at.y;
            s.yVel = static_cast<float>(p->m_yVelocity);
            s.rotation = p->getRotation();
            s.onGround = p->m_isOnGround;
            s.upsideDown = p->m_isUpsideDown;
            s.held = jumpHeld(p);
            s.mode = (int8_t)Trajectory::modeOf(p);
            s.mini = p->m_vehicleSize != 1.0f;
            s.speed = p->m_playerSpeed;
            return s;
        }

        std::string stateOf(TraceSample const& s) {
            static constexpr char const* kKinds[] = {"cube", "ship", "ball", "UFO", "wave", "robot", "spider", "swing"};
            return fmt::format("{}{} s{:.2f}{}", s.mode >= 0 && s.mode < 8 ? kKinds[s.mode] : "?",
                               s.mini ? " mini" : "", s.speed, s.upsideDown ? " UD" : "");
        }

        std::string textOf(TraceSample const& s) {
            return fmt::format("{:.3f},{:.3f} vy {:.3f} {}{}{}{}", s.x, s.y, s.yVel, stateOf(s), s.held ? " H" : "",
                               s.onGround ? " G" : "", s.dead ? " DEAD" : "");
        }

        TraceSample const* at(std::vector<TraceSample> const& v, int tick) {
            // In the order of the ticks, with gaps: player 2 comes with a dual portal and goes with a solo one.
            auto const it = std::lower_bound(v.begin(), v.end(), tick, [](TraceSample const& s, int t) { return s.tick < t; });
            return it != v.end() && it->tick == tick ? &*it : nullptr;
        }

        uint64_t fnv(uint64_t h, void const* data, size_t n) {
            auto const* b = static_cast<uint8_t const*>(data);
            for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
            return h;
        }

        // Where each line changes state: "<tick> <state>".
        matjson::Value changesOf(std::vector<TraceSample> const& v) {
            auto out = matjson::Value::array();
            std::string last;
            for (auto const& s : v) {
                auto const now = stateOf(s);
                if (now == last) continue;
                last = now;
                out.push(fmt::format("{} {} at {:.1f},{:.1f}", s.tick, now, s.x, s.y));
                if (out.size() >= 40) break;
            }
            return out;
        }

        matjson::Value schema() {
            auto props = matjson::Value::object();
            auto field = [&](char const* k, char const* type, char const* desc) {
                auto v = matjson::Value::object();
                v["type"] = type;
                v["description"] = desc;
                props[k] = v;
            };
            field("ticks", "integer", "the lines' length for this reading (default: as set)");
            field("moving", "boolean", "Moving objects for this reading (default: as set)");
            field("move_every", "integer", "Move them every N ticks for this reading (default: as set)");
            field("world", "boolean",
                  "false: draw them as they are where the trigger model is off (phones, Mac)");
            field("real", "boolean",
                  "play each line's input for real too, from the same tick (the death is caught, the game put back), and "
                  "report the first tick line and player part");
            field("every", "integer", "list the paths every N ticks (default 0: not at all)");
            field("repeat", "integer", "draw the lines N times more and report what one drawing takes");
            auto s = matjson::Value::object();
            s["type"] = "object";
            s["properties"] = props;
            return s;
        }

        int64_t intArg(matjson::Value const& a, char const* key, int64_t def) {
            if (!a.contains(key)) return def;
            if (auto i = a[key].asInt()) return *i;
            if (auto d = a[key].asDouble()) return (int64_t)*d;
            return def;
        }

        // One line against the real player playing its input from the same tick.
        void compareWithReal(PlayLayer* pl, Trajectory::LineRead const& line, int length, int every, matjson::Value& out) {
            std::vector<TraceSample> real[2];
            // In the dual part of a two-player level each player has lines of its own: a line says nothing about the
            // other one until that one has left, and player 2's says nothing past the solo portal that takes it out.
            bool const ownLines = pl->m_gameState.m_isDualMode && pl->m_levelSettings && pl->m_levelSettings->m_twoPlayerMode;
            absense::judge::Options opt;
            opt.player2 = !line.p1;
            opt.perTick = [&](int tick) {
                real[0].push_back(realSample(pl->m_player1, tick));
                if (pl->m_gameState.m_isDualMode && pl->m_player2) real[1].push_back(realSample(pl->m_player2, tick));
            };
            auto const inputs = inputsOf(line.mode, jumpHeld(line.p1 ? pl->m_player1 : pl->m_player2));
            auto const r = absense::judge::run(inputs, length, nullptr, opt);
            auto j = matjson::Value::object();
            if (!r.ran) {
                j["error"] = r.error;
                out["real"] = j;
                return;
            }
            j["survived"] = (int64_t)r.survived;
            j["died"] = r.died;
            j["complete"] = r.complete;
            if (r.died) j["killer"] = fmt::format("id {} uid {} at {:.1f},{:.1f}", r.killerId, r.killerUid, r.killerX, r.killerY);
            int const ran = (int)real[0].size();
            for (int k = 0; k < 2; k++) {
                auto const& mine = line.copy[k];
                auto const name = std::string(k == 0 ? "p1" : "p2");
                if (mine.empty() && real[k].empty()) continue;
                int from = 1;
                int to = ran;
                if (ownLines) {
                    int left = 1;
                    while (left <= ran && at(real[k], left)) left++;
                    if (k != (line.p1 ? 0 : 1)) from = left;
                    else if (!line.p1) to = std::min(ran, left);
                }
                j[name + "_ticks"] = real[k].empty() ? std::string("none")
                                                     : fmt::format("{}-{}", real[k].front().tick, real[k].back().tick);
                j[name + "_changes"] = changesOf(real[k]);
                int first = -1;
                std::string why;
                float worst = 0.0f;
                // Up to where the real run ended.
                for (int tick = from; tick <= to; tick++) {
                    TraceSample const* a = at(mine, tick);
                    TraceSample const* b = at(real[k], tick);
                    bool const deadBefore = !mine.empty() && !a && mine.back().dead && tick > mine.back().tick;
                    std::string what;
                    if (!a && !b) continue;
                    if (a && !b) what = "only the line has the player";
                    else if (!a && b) what = deadBefore ? "the line ended in a death" : "the line has no such player";
                    else {
                        float const d = std::max(std::fabs(a->x - b->x), std::fabs(a->y - b->y));
                        worst = std::max(worst, d);
                        if (d > 0.01f) what = fmt::format("{:.3f} apart", d);
                        else if (stateOf(*a) != stateOf(*b)) what = "another state";
                        else if (a->dead && !(r.died && tick == ran)) what = "the line dies here";
                    }
                    if (!what.empty() && first < 0) {
                        first = tick;
                        why = what;
                    }
                }
                j[name + "_first_difference"] = (int64_t)first;
                j[name + "_worst"] = worst;
                if (first > 0) {
                    j[name + "_why"] = why;
                    auto around = matjson::Value::array();
                    for (int tick = std::max(1, first - 2); tick <= first + 2; tick++) {
                        TraceSample const* a = at(mine, tick);
                        TraceSample const* b = at(real[k], tick);
                        around.push(fmt::format("{} line {}", tick, a ? textOf(*a) : "-"));
                        around.push(fmt::format("{} real {}", tick, b ? textOf(*b) : "-"));
                    }
                    j[name + "_around"] = around;
                }
                if (every > 0) {
                    auto path = matjson::Value::array();
                    for (auto const& s : real[k])
                        if (s.tick % every == 0) path.push(fmt::format("{} {}", s.tick, textOf(s)));
                    j[name + "_path"] = path;
                }
            }
            // The death itself: the line's own copy ends on the tick the real player dies on, or neither does.
            bool lineDied = false;
            int lineTick = 0;
            for (auto const& v : line.copy)
                if (!v.empty() && v.back().dead && (!lineDied || v.back().tick < lineTick)) {
                    lineDied = true;
                    lineTick = v.back().tick;
                }
            j["death"] = lineDied == r.died && (!lineDied || lineTick == r.survived + 1)
                             ? std::string("the same")
                             : fmt::format("line {}, real {}", lineDied ? fmt::format("dies on tick {}", lineTick) : "lives",
                                           r.died ? fmt::format("dies on tick {}", r.survived + 1) : "lives");
            out["real"] = j;
        }

    }  // namespace

    void registerPathLinesTools(Server& server) {
        server.addTool({
            "gucci_path_lines",
            "Read Show Trajectory's lines as they are drawn from this moment, tick by tick for each player (with the "
            "switch off, as they would be). Each line gives its click kind, the ticks each player's copy was stepped, "
            "where it ends, whether it died and where it changed kind, size, speed or gravity. `real` also plays "
            "each line's input for real from the same tick and says where the two part (not while a macro plays). "
            "`drawing` is a hash of everything drawn: the same number is the same picture to the bit. The settings "
            "you pass are put back.",
            schema(),
            [](matjson::Value const& a) {
                auto* pl = PlayLayer::get();
                if (!pl) throw ToolError("not in a level");
                if (auto const who = runOwner(); !who.empty())
                    throw ToolError(who + " currently owns the run; cancel it first");
                auto& service = TrajectoryPredictionService::get();
                PreviewSettings settings;
                auto* gb = settings.gb;
                gb->pathPreview = true;
                if (a.contains("moving")) gb->pathMovingObjects = a["moving"].asBool().unwrapOr(gb->pathMovingObjects);
                gb->pathMoveStepInterval = (int)std::clamp<int64_t>(intArg(a, "move_every", gb->pathMoveStepInterval), 1, 30);
                gb->pathLength = (int)std::clamp<int64_t>(intArg(a, "ticks", gb->pathLength), 10, 2000);
                int const every = (int)std::clamp<int64_t>(intArg(a, "every", 0), 0, 2000);

                service.attach(pl);
                auto* t = ::Bot::get()->trajectory().unsafeInner();
                if (!t) throw ToolError("the copies of the player could not be made");
                bool const worldOff = a.contains("world") && !a["world"].asBool().unwrapOr(true);
                std::vector<Trajectory::LineRead> lines;
                {
                    WithoutWorld const without(worldOff);
                    struct Reading {
                        Trajectory* t;
                        ~Reading() { t->m_readLines = nullptr; }
                    } reading{t};
                    t->m_readLines = &lines;
                    service.markDirty();
                    service.updatePreview(pl);
                }

                auto out = matjson::Value::object();
                out["frame"] = (int64_t)gb->updater.getFrame();
                out["world_on"] = !world::World::disabled;
                if (world::World::disabled && world::World::disabledReason)
                    out["world_off_reason"] = std::string(world::World::disabledReason);
                if (worldOff) out["drawn_without_world"] = true;
                out["moving_objects"] = gb->pathMovingObjects;
                out["move_every"] = gb->pathMoveStepInterval;
                int const length = t->getPredictionLength();
                out["length"] = (int64_t)length;
                out["two_player"] = pl->m_levelSettings && pl->m_levelSettings->m_twoPlayerMode;
                out["dual_now"] = (bool)pl->m_gameState.m_isDualMode;
                auto const* node = t->lineNode();
                uint64_t h = 1469598103934665603ull;
                if (node && node->m_pBuffer && node->m_nBufferCount > 0)
                    h = fnv(h, node->m_pBuffer, (size_t)node->m_nBufferCount * sizeof(*node->m_pBuffer));
                out["drawing"] = fmt::format("{:016x}", h);
                out["vertices"] = (int64_t)(node ? node->m_nBufferCount : 0);

                if (int64_t const n = std::clamp<int64_t>(intArg(a, "repeat", 0), 0, 500); n > 0) {
                    WithoutWorld const without(worldOff);
                    std::vector<double> us;
                    for (int64_t i = 0; i < n; i++) {
                        service.markDirty();
                        auto const t0 = std::chrono::steady_clock::now();
                        service.updatePreview(pl);
                        us.push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count());
                    }
                    std::sort(us.begin(), us.end());
                    double sum = 0.0;
                    for (double u : us) sum += u;
                    out["draw_us_mean"] = sum / (double)us.size();
                    out["draw_us_median"] = us[us.size() / 2];
                    out["draw_us_min"] = us.front();
                }

                bool const manual = !::Bot::get()->isPlaying();
                bool const real = a.contains("real") && a["real"].asBool().unwrapOr(false);
                auto list = matjson::Value::array();
                for (auto const& line : lines) {
                    auto j = matjson::Value::object();
                    j["kind"] = std::string(kindOf(line.mode));
                    j["player"] = line.p1 ? 1 : 2;
                    uint64_t lh = 1469598103934665603ull;
                    for (int k = 0; k < 2; k++) {
                        auto const& v = line.copy[k];
                        for (auto const& s : v) {
                            lh = fnv(lh, &s.tick, sizeof s.tick);
                            lh = fnv(lh, &s.x, sizeof s.x);
                            lh = fnv(lh, &s.y, sizeof s.y);
                            lh = fnv(lh, &s.dead, sizeof s.dead);
                        }
                        if (v.empty()) continue;
                        auto const name = std::string(k == 0 ? "p1" : "p2");
                        j[name + "_ticks"] = fmt::format("{}-{}", v.front().tick, v.back().tick);
                        j[name + "_end"] = textOf(v.back());
                        j[name + "_died"] = v.back().dead;
                        j[name + "_changes"] = changesOf(v);
                        if (every > 0) {
                            auto path = matjson::Value::array();
                            for (auto const& s : v)
                                if (s.tick % every == 0 || &s == &v.back()) path.push(fmt::format("{} {}", s.tick, textOf(s)));
                            j[name + "_path"] = path;
                        }
                    }
                    j["hash"] = fmt::format("{:016x}", lh);
                    if (real && manual) compareWithReal(pl, line, length, every, j);
                    list.push(j);
                }
                out["lines"] = list;
                return out;
            },
        });
    }

}  // namespace gucci::mcp
