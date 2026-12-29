// The fork service on Absense's simulation (absense/trajectory). See the
// header for what asks it what. Written 2026-10-03; the questions it answers
// are the ones the callers already asked, the answers come from Absense's
// copies of the player (Absent, GPL-3 via Silicate):
//   - the drawn path preview is Absense's own (Trajectory::update), with
//     GucciBot's length and moving-object settings handed to it;
//   - every survival question and Frame Extrapolation's next position are
//     Absense scripted runs (Trajectory::run), which step the copies with
//     the hooks holding the real level off and put the game back after;
//   - the sub-tick preview's two questions are anticroom's, ported onto the
//     same copies (Trajectory::subtickPose / subtickBranch).

#include "core/platform.hpp"
#include "analysis/trajectory.hpp"

#include "absense/compat/bot.hpp"
#include "absense/judge.hpp"
#include "absense/pathfinder/pathfinder.hpp"
#include "absense/trajectory/trajectory.hpp"
#include "analysis/ac/shim.hpp"
#include "core/GucciBot.hpp"
#include "visual/meter.hpp"

#include <algorithm>
#include <cmath>
#include <span>

using namespace geode::prelude;

namespace gucci {

    namespace {

        // The path preview's length, in ticks at the game's speed: what the
        // Length slider sets, and what the sub-tick branches run for too.
        constexpr int kMinPathTicks = 10;
        constexpr int kMaxPathTicks = 2000;
        // Two paths closer than this everywhere are the same path.
        constexpr float kAgencyGap = 0.01f;

        TrajectoryManager& copies() {
            return ::Bot::get()->trajectory();
        }

        bool jumpHeld(PlayerObject* p) {
            auto const it = p->m_holdingButtons.find(static_cast<int>(PlayerButton::Jump));
            return it != p->m_holdingButtons.end() && it->second;
        }

        // A run that reached the end of the level lived as long as it could.
        int livedFor(RunResult const& r, int maxTicks) {
            if (r.complete && !r.died)
                return maxTicks;
            return r.survived;
        }

        int pathTicks(PlayLayer* pl) {
            int const ticks = std::clamp(GucciEngine::get()->pathLength, kMinPathTicks, kMaxPathTicks);
            float const warp = pl ? pl->m_gameState.m_timeWarp : 1.f;
            // A slowed-down level takes longer to cover the same ground, as
            // Absense's own length does (it divides by the time warp too).
            return std::max(1, (int)std::lround(ticks / std::max(warp, 0.05f)));
        }

        int g_lastKiller = -1;

        void rememberKiller() {
            auto const k = copies().lastKiller();
            g_lastKiller = k.valid ? k.id : -1;
        }

    } // namespace

    TrajectoryPredictionService& TrajectoryPredictionService::get() {
        static TrajectoryPredictionService s_service;
        return s_service;
    }

    bool TrajectoryPredictionService::isActiveSimulation() const {
        auto& m = copies();
        return m.drawing() || m.simulating();
    }

    bool TrajectoryPredictionService::ownsPreviewPlayer(PlayerObject* player) const {
        return player && copies().isFakePlayer(player);
    }

    // ------------------------------------------------------------ the copies

    namespace {
        // Absense's Trajectory puts its line node beside the debug draw node and
        // its copies into the object layer; neither exists before the level is.
        // Only for a level on screen: while a level is being left (onQuit has
        // already taken the copies down) the fade out of it is the running
        // scene, and copies made then would belong to a layer about to go.
        bool canMake(PlayLayer* pl) {
            // Off Windows the copies run too (multiplatform, 2026-10-05), but
            // without Absense's World: it reads GD's Windows memory layout, so
            // World::init keeps it off there and moving objects are carried at
            // the speed they had (absense/world/selftest.cpp).
            if (!pl || pl != PlayLayer::get() || !pl->m_player1 || !pl->m_levelSettings || !pl->m_objectLayer ||
                !pl->m_debugDrawNode || !pl->m_debugDrawNode->getParent())
                return false;
            auto* scene = cocos2d::CCDirector::sharedDirector()->getRunningScene();
            return scene && pl->getParent() == scene;
        }
    } // namespace

    void TrajectoryPredictionService::attach(PlayLayer* pl) {
        if (!copies().exists() && canMake(pl))
            copies().init();
    }

    void TrajectoryPredictionService::markDirty() {
        if (auto* t = copies().unsafeInner())
            t->invalidateCache();
    }

    void TrajectoryPredictionService::sync(PlayLayer* pl, bool force) {
        // GJBaseGameLayer::update moves m_currentProgress on every tick, and a
        // reset (respawn, restart, step back) moves the reset count: between
        // them they say whether the real player is the one the copies last
        // took. The frame counter does not - it moves in the frame midhook,
        // after the tick, so a question asked before it would match the last
        // tick's.
        Key const key{static_cast<uint32_t>(pl->m_gameState.m_currentProgress),
                      GucciEngine::get()->updater.m_resetCount, pl};
        if (!force && m_haveSync && key == m_synced)
            return;
        // Drops Absense's cached copy of the real player, and samples where the
        // moving objects are (their speed is told from two samples a tick apart).
        copies().realStateChanged();
        m_synced = key;
        m_haveSync = true;
    }

    void TrajectoryPredictionService::onRealTick() {
        auto* pl = PlayLayer::get();
        if (pl && GucciEngine::get()->pathSpam)
            for (int i = 0; i < 2; i++) {
                auto* p = i ? pl->m_player2 : pl->m_player1;
                bool const down = p && jumpHeld(p);
                m_spam.since[i] = down == m_spam.down[i] ? std::min(m_spam.since[i] + 1, 1 << 20) : 1;
                m_spam.down[i] = down;
            }
        // Nothing made yet, nothing to keep fresh. Absense's pathfinder keeps
        // its own copies fresh while it runs.
        // Nor while the AI pilot's session has them (src/ai/sim.hpp).
        if (!pl || !copies().exists() || ::Bot::get()->pathfinder().drivesGame())
            return;
        if (auto* t = copies().unsafeInner(); t && t->episodeOpen())
            return;
        sync(pl, true);
    }

    bool TrajectoryPredictionService::ready(PlayLayer* pl, PlayerObject* player) {
        if (!pl || pl != PlayLayer::get() || !player || !pl->m_levelSettings)
            return false;
        if (player != pl->m_player1 && player != pl->m_player2)
            return false;
        if (player->m_isDead)
            return false;
        // The judge plays a script for real and puts it back; Absense's
        // pathfinder owns the copies while it drives the game (and may have a
        // kept start in use, which every run would begin from instead).
        if (absense::judge::active() || ::Bot::get()->pathfinder().drivesGame())
            return false;
        if (!copies().exists()) {
            if (!canMake(pl))
                return false;
            copies().init();
        }
        auto* t = copies().unsafeInner();
        // (episodeOpen: the AI pilot's session, src/ai/sim.hpp, has the copies.)
        if (!t || t->searching() || t->legActive() || t->usingStart() || t->drawing() || t->simulating() ||
            t->episodeOpen())
            return false;
        sync(pl, false);
        return true;
    }

    // ------------------------------------------------------------ the path preview

    void TrajectoryPredictionService::applySettings() {
        auto* gb = GucciEngine::get();
        auto* t = copies().unsafeInner();
        auto& ts = SLSettings::get()->trajectory;
        // Absense measures its line in seconds at 240 TPS or more and draws
        // length * max(tps, 240) / timeWarp ticks; GucciBot's slider is in
        // ticks, so the seconds are worked back from them.
        int const ticks = std::clamp(gb->pathLength, kMinPathTicks, kMaxPathTicks);
        ts.length = ticks / std::max(gb->updater.getTps(), 240.0);
        int const every = std::clamp(gb->pathMoveStepInterval, 1, 30);
        if (t) {
            t->m_displayMovers.on = gb->pathMovingObjects;
            t->m_displayMovers.every = every;
            // The line's cache only knows the settings Absense has; these two
            // are GucciBot's, so a change of either redraws it here.
            if (m_appliedMoving != gb->pathMovingObjects || m_appliedEvery != every)
                t->invalidateCache();
        }
        m_appliedMoving = gb->pathMovingObjects;
        m_appliedEvery = every;
    }

    void TrajectoryPredictionService::setOverlaySuppressed(bool suppressed) {
        m_suppressed = suppressed;
    }

    void TrajectoryPredictionService::updatePreview(PlayLayer* pl) {
        if (!pl) {
            // The level is going (onQuit takes the copies down with it).
            m_haveSync = false;
            m_step[0].valid = m_step[1].valid = false;
            m_suppressed = false;
            m_spam = {};
            return;
        }
        auto* gb = GucciEngine::get();
        auto& m = copies();
        auto& ts = SLSettings::get()->trajectory;
        // Not while Calculate or the Classic pathfinder replay the level (the
        // lines would be redrawn on every one of their ticks), nor while the
        // judge plays a script it will take back.
        // Nor in the pictures the level's difficulty is measured from.
        bool const want = gb->enabled && gb->pathPreview && !m_suppressed && !gb->fwAnalyzing &&
                          !absense::judge::active() && !visual::Meter::get().playing();
        if (!want) {
            ts.enabled = false;
            // Hides the line and the copies (Absense's update returns right
            // after that when it is off).
            if (m.exists())
                m.update(pl);
            hideSpam(pl);
            return;
        }
        if (!m.exists()) {
            if (!canMake(pl))
                return;
            m.init();
        }
        ts.enabled = true;
        applySettings();
        m.update(pl);
        if (gb->pathSpam)
            drawSpam(pl);
        else
            hideSpam(pl);
    }

    namespace {
        // Its own node, one layer above the path preview's.
        cocos2d::CCDrawNode* spamNode(PlayLayer* pl, bool create) {
            auto* parent = pl->m_objectLayer;
            if (!parent)
                return nullptr;
            auto* node = static_cast<cocos2d::CCDrawNode*>(parent->getChildByID("spam-line"_spr));
            if (node || !create)
                return node;
            node = cocos2d::CCDrawNode::create();
            node->setID("spam-line"_spr);
            node->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
            parent->addChild(node, 10000);
            return node;
        }
    } // namespace

    void TrajectoryPredictionService::hideSpam(PlayLayer* pl) {
        if (!m_spam.drawn)
            return;
        m_spam.drawn = false;
        if (auto* node = spamNode(pl, false))
            node->clear();
    }

    void TrajectoryPredictionService::drawSpam(PlayLayer* pl) {
        auto* gb = GucciEngine::get();
        if (!pl->m_player1 || pl->m_player1->m_isDead) {
            hideSpam(pl);
            return;
        }
        int const hold = std::clamp(gb->pathSpamHold, 1, 120), up = std::clamp(gb->pathSpamRelease, 1, 120);
        int const ticks = pathTicks(pl);
        // Once a tick is enough: nothing moves between two of them.
        Key const key{static_cast<uint32_t>(pl->m_gameState.m_currentProgress), gb->updater.m_resetCount, pl};
        if (m_spam.drawn && key == m_spam.key && hold == m_spam.hold && up == m_spam.up && ticks == m_spam.ticks)
            return;
        if (!ready(pl, pl->m_player1))
            return;  // the copies are taken: the last line a little longer
        auto* node = spamNode(pl, true);
        if (!node)
            return;
        node->clear();
        m_spam.key = key;
        m_spam.hold = hold;
        m_spam.up = up;
        m_spam.ticks = ticks;
        m_spam.drawn = true;
        float const width = (float)SLSettings::get()->trajectory.width / std::max(0.05f, pl->m_gameState.m_cameraZoom);
        for (int i = 0; i < 2; i++) {
            auto* p = i ? pl->m_player2 : pl->m_player1;
            if (!p || (i && !pl->m_gameState.m_isDualMode))
                continue;
            // The rhythm goes on from how the button is: the rest of its part of
            // it, or a change right away when it has been like that for longer.
            bool const down = jumpHeld(p);
            int const since = down == m_spam.down[i] ? m_spam.since[i] : 0;
            std::vector<std::pair<int, bool>> events;
            int at = 1 + std::max(0, (down ? hold : up) - since);
            for (bool next = !down; at <= ticks; next = !next) {
                events.emplace_back(at, next);
                at += next ? hold : up;
            }
            std::vector<cocos2d::CCPoint> path;
            if (survivesScript(pl, p, ticks, events, &path) < 0)
                continue;
            cocos2d::ccColor4F const color = i ? cocos2d::ccColor4F{1.f, 0.55f, 0.15f, 1.f} : cocos2d::ccColor4F{1.f, 0.85f, 0.2f, 1.f};
            cocos2d::CCPoint last = p->getPosition();
            for (auto const& to : path) {
                if (last.getDistance(to) < 90.f)  // not across a teleport
                    node->drawSegment(last, to, width, color);
                last = to;
            }
        }
    }

    // ------------------------------------------------------------ survival

    int TrajectoryPredictionService::survivesFor(PlayLayer* pl, PlayerObject* player, int maxTicks, int input) {
        if (!ready(pl, player))
            return -1;
        if (maxTicks <= 0)
            return 0;
        bool const down = jumpHeld(player);
        TickInput const in{0, input > 0 ? true : input < 0 ? false : down};
        RunResult const r =
            copies().run(pl, player == pl->m_player1, std::span<const TickInput>(&in, 1), maxTicks, down);
        rememberKiller();
        if (r.simulated == 0)
            return -1;
        return livedFor(r, maxTicks);
    }

    int TrajectoryPredictionService::survivesScript(PlayLayer* pl, PlayerObject* player, int maxTicks,
                                                    std::vector<std::pair<int, bool>> const& events,
                                                    std::vector<cocos2d::CCPoint>* path) {
        if (path)
            path->clear();
        if (!ready(pl, player))
            return -1;
        if (maxTicks <= 0)
            return 0;

        // One input per tick. GucciBot plays an input stamped frame F on the
        // tick that ends at F, so offset k (F = now + k) is tick k, index
        // k - 1. Offset 0 has no tick of its own left and goes on the first.
        // Several events on one tick: a press after a release in it is a press
        // of its own (Absense lets go first when the button is down), a press
        // while held and a release while up change nothing.
        bool const down = jumpHeld(player);
        std::vector<TickInput> inputs((size_t)maxTicks);
        bool held = down;
        size_t next = 0;
        for (int tick = 0; tick < maxTicks; tick++) {
            TickInput in{0, held};
            while (next < events.size() && std::max(events[next].first, 1) - 1 <= tick) {
                if (events[next].second) {
                    if (!in.held)
                        in.presses++;
                    in.held = true;
                } else {
                    in.held = false;
                }
                next++;
            }
            inputs[(size_t)tick] = in;
            held = in.held;
        }

        std::vector<TraceSample> trace;
        RunResult const r = copies().run(pl, player == pl->m_player1, inputs, maxTicks, down,
                                         path ? &trace : nullptr);
        rememberKiller();
        if (r.simulated == 0)
            return -1;
        if (path) {
            path->reserve(trace.size());
            for (auto const& s : trace)
                path->push_back(cocos2d::CCPoint(s.x, s.y));
        }
        return livedFor(r, maxTicks);
    }

    int TrajectoryPredictionService::lastForkKillerId() const {
        return g_lastKiller;
    }

    void TrajectoryPredictionService::noteSimulatedDeath(PlayerObject* player, GameObject* object) {
        // A copy: what Absense's own destroyPlayer branch does
        // (hook_playlayer.cpp), for a hook that reached it first. A real
        // player dying while a copy runs is not a copy's death.
        auto& m = copies();
        if (!player || !m.isFakePlayer(player))
            return;
        m.noteKiller(player, object);
        m.hasDied(player);
    }

    // ------------------------------------------------------------ Frame Extrapolation

    bool TrajectoryPredictionService::predictStep(PlayLayer* pl, PlayerObject* player, bool hold,
                                                  cocos2d::CCPoint& position, float& rotation) {
        if (!pl || !player)
            return false;
        bool const second = player == pl->m_player2;
        // Player 2 is hidden outside the dual part: nothing to draw ahead.
        if (second && !pl->m_gameState.m_isDualMode)
            return false;
        Step& cached = m_step[second ? 1 : 0];
        Key const now{static_cast<uint32_t>(pl->m_gameState.m_currentProgress),
                      GucciEngine::get()->updater.m_resetCount, pl};
        // Every drawn frame between two ticks asks the same question.
        if (cached.valid && cached.key == now && cached.hold == hold) {
            position = cached.position;
            rotation = cached.rotation;
            return true;
        }
        if (!ready(pl, player))
            return false;

        bool const down = jumpHeld(player);
        TickInput const in{0, hold};
        std::vector<TraceSample> trace;
        trace.reserve(1);
        copies().run(pl, !second, std::span<const TickInput>(&in, 1), 1, down, &trace);
        if (trace.empty())
            return false;
        cached.valid = true;
        cached.key = now;
        cached.hold = hold;
        cached.position = cocos2d::CCPoint(trace.front().x, trace.front().y);
        cached.rotation = trace.front().rotation;
        position = cached.position;
        rotation = cached.rotation;
        return true;
    }

    // ------------------------------------------------------------ agency

    bool TrajectoryPredictionService::probeAgency(PlayLayer* pl, PlayerObject* player, AgencyResult& out,
                                                  int frames) {
        auto* gb = GucciEngine::get();
        gb->pfAgencyValid = false;
        if (!ready(pl, player) || frames <= 0)
            return false;

        bool const p1 = player == pl->m_player1;
        bool const down = jumpHeld(player);
        TickInput const hold{0, true};
        TickInput const release{0, false};
        std::vector<TraceSample> held, let;
        held.reserve((size_t)frames);
        let.reserve((size_t)frames);
        RunResult const rh = copies().run(pl, p1, std::span<const TickInput>(&hold, 1), frames, down, &held);
        RunResult const rr = copies().run(pl, p1, std::span<const TickInput>(&release, 1), frames, down, &let);
        if (rh.simulated == 0 || rr.simulated == 0)
            return false;

        float gap = 0.f;
        size_t const n = std::min(held.size(), let.size());
        for (size_t i = 0; i < n; i++)
            gap = std::max(gap, std::hypot(held[i].x - let[i].x, held[i].y - let[i].y));

        out.divergence = gap;
        out.holdSurvived = livedFor(rh, frames);
        out.releaseSurvived = livedFor(rr, frames);
        out.matters = gap > kAgencyGap || out.holdSurvived != out.releaseSurvived;

        // The agency map (pathfinder.cpp's AgencyOverlay) draws from these.
        gb->pfAgencyValid = true;
        gb->pfAgencyMatters = out.matters;
        gb->pfAgencyDivergence = out.divergence;
        gb->pfAgencyHoldSurvived = out.holdSurvived;
        gb->pfAgencyReleaseSurvived = out.releaseSurvived;
        return true;
    }

    // ------------------------------------------------------------ the sub-tick preview

    bool TrajectoryPredictionService::extrapolateSubtick(PlayLayer* pl, PlayerObject* player, float fraction,
                                                         SubtickPose& out) {
        if (!ready(pl, player))
            return false;
        TrajectoryPlayerData data{};
        bool died = false;
        if (!copies().unsafeInner()->subtickPose(pl, player == pl->m_player1, fraction, data, died))
            return false;
        out.position = data.position;
        out.hitbox = data.hitbox;
        out.innerHitbox = data.innerHitbox;
        out.rotation = data.rotation;
        out.died = died;
        return true;
    }

    void TrajectoryPredictionService::traceSubtickBranch(PlayLayer* pl, PlayerObject* player, float fraction,
                                                         bool hold, cocos2d::CCDrawNode* node,
                                                         cocos2d::ccColor4F color, float width) {
        if (!node || !ready(pl, player))
            return;
        // The branches meet moving objects as the path preview does.
        applySettings();
        std::vector<cocos2d::CCPoint> path;
        if (!copies().unsafeInner()->subtickBranch(pl, player == pl->m_player1, fraction, hold, pathTicks(pl),
                                                   path))
            return;
        for (size_t i = 1; i < path.size(); i++)
            node->drawSegment(path[i - 1], path[i], width, color);
    }

} // namespace gucci
