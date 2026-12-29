#include "core/gd_addresses.hpp"
#include "core/GucciBot.hpp"
#include "core/geode_compat.hpp" // gucci::pathToString, pathFromUtf8
#include "ai/job.hpp"
#include "hacks/legit.hpp"
#include "analysis/ac/framewindow.hpp"
#include "analysis/ac/fw_file.hpp"
#include "trainers/lane_rules.hpp"
#include "ui/ui.hpp"
#include <fmt/format.h>
#include "core/bot_switch.hpp"
#include "core/brr_format.hpp"
#include "core/gbr6_format.hpp"
#include "core/gd_version.hpp"
#include "core/mcp_only.hpp"
#include "core/platform.hpp"
#include "core/setup_check.hpp"
#include "core/standdown.hpp"
#include "hacks/hud.hpp"
#include "hacks/player_box.hpp"
#include "legacy/game.hpp"
#include "mcp/test_settings.hpp"
#include "tools/edit_core.hpp"
#include "tools/macro_convert.hpp"
#include "tools/macro_names.hpp"
#include "tools/preset_files.hpp"
#include "tools/save_target.hpp"
#include "tools/side_files.hpp"
#include "tools/json_parse.hpp"
#include "tools/selfcheck.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/PauseLayer.hpp>
#include <Geode/binding/FMODAudioEngine.hpp>
#include <Geode/utils/web.hpp>
#include <array>
#include <bit>
#include <set>
#include <tuple>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <cstring>
#include <numeric>

using namespace geode::prelude;

namespace gucci {

    namespace fs = std::filesystem;

    GucciScheduler::JobId GucciScheduler::schedule(double interval, std::function<void()> fn) {
        JobId id = m_nextId++;
        m_jobs[id] = {interval, 0.0, fn};
        return id;
    }
    void GucciScheduler::unschedule(JobId id) {
        m_jobs.erase(id);
    }
    void GucciScheduler::reschedule(JobId id, double interval) {
        auto it = m_jobs.find(id);
        if (it != m_jobs.end())
            it->second.interval = interval;
    }
    void GucciScheduler::update(float dt) {
        for (auto& [id, job] : m_jobs) {
            job.elapsed += dt;
            if (job.elapsed >= job.interval) {
                job.elapsed = 0.0;
                job.fn();
            }
        }
    }

    // Builds a checkpoint state and hands it back WITHOUT storing it, matching
    // Silicate's PracticeFix::createCheckpoint. saveCurrent below is the
    // storing version and is unchanged in behaviour -- this is a straight
    // extraction of the capture half, so that a caller can hold a private
    // state and restore to it (resetWithState) without it entering
    // m_savedCheckpoints and confusing the normal respawn path.
    //
    // Deliberately NOT touched while extracting: what and when this captures.
    // See the checkpoint-capture-drift work -- capture timing here is its own
    // open question and must not be quietly altered by a refactor.
    SavedCheckpointState GucciPracticeFix::createCheckpoint(CheckpointObject* cp,
                                                            uint64_t frameOffset) {
        SavedCheckpointState state;
        if (!cp)
            return state;
        auto* pl = PlayLayer::get();
        if (!pl)
            return state;

        state.m_checkpoint = cp;
        state.m_frameOffset = frameOffset;
        state.m_gameState = pl->m_gameState;

        auto* p1 = pl->m_player1;
        auto* p2 = pl->m_player2;

        state.m_player1 = SavedPlayerCheckpoint::create(p1);
        state.m_player2 = SavedPlayerCheckpoint::create(p2);

        state.m_brokenObjects = m_brokenObjects;

        // Same GD fast-rand global updateRandomSeedOnReset() rewinds on
        // every reset -- see the comment on SavedCheckpointState::m_rngState
        // for why this needs to be captured per-checkpoint now.
        state.m_rngState = readGdRandom();
        // Every other random source a replay depends on, captured with it.
        state.m_teleportRandomState = GucciEngine::get()->replay.m_teleportRandomState;
        state.m_advRandStates.clear();
        state.m_advRandStates.reserve(m_advancedRandom.size());
        for (auto const& r : m_advancedRandom)
            state.m_advRandStates.push_back(r.m_randomState ? *r.m_randomState : 0);

        // Level state, alongside the player state. Without these a restore
        // rewinds the player into a level that never rewound -- see the
        // comment on SavedCheckpointState.
        if (pl->m_effectManager)
            state.m_persistentItemMap = pl->m_effectManager->m_persistentItemCountMap;
        state.m_varianceValues = pl->m_varianceValues;
        // Captured but no longer restored -- see applyCheckpoint. Kept so the
        // data is there if the restore side is ever revisited.
        state.m_calcNonEffectObjects = pl->m_calcNonEffectObjects;
        state.m_calcNonEffectObjectsSize = pl->m_calcNonEffectObjectsSize;
        state.m_hasLevelState = true;
        state.m_heldCamera = pl->m_unk322a;
        state.m_firstCameraStep = pl->m_unk3251;
        state.m_p2DualGravity = m_p2DualGravity;
        state.m_legacy = legacy::keep();

        return state;
    }

    void GucciPracticeFix::saveCurrent(CheckpointObject* cp, uint64_t frameOffset) {
        if (!cp)
            return;
        auto* pl = PlayLayer::get();
        if (!pl)
            return;

        // Capture lives in createCheckpoint now -- one capture, one moment.
        SavedCheckpointState state = this->createCheckpoint(cp, frameOffset);

        // A checkpoint is saved twice: provisionally the instant it is placed
        // (storeCheckpoint), then again two ticks later once that frame's
        // physics have settled, which is the accurate one. The second save
        // REPLACES the first rather than stacking a second entry for the same
        // checkpoint -- otherwise one placement would leave two entries and
        // every respawn would be a checkpoint behind.
        if (!m_savedCheckpoints.empty() && m_savedCheckpoints.back().m_checkpoint == cp) {
            m_savedCheckpoints.back() = state;
            if (!m_storedFrames.empty() && m_storedFrames.back().state.m_checkpoint == cp) {
                m_storedFrames.back().state = state;
                m_storedFrames.back().frame = frameOffset;
            }
            return;
        }

        m_savedCheckpoints.push_back(state);

        StoredFrame sf;
        sf.state = state;
        sf.frame = frameOffset;
        m_storedFrames.push_back(sf);
    }

    void GucciPracticeFix::saveState(CheckpointObject* cp, uint64_t frameOffset) {
        saveCurrent(cp, frameOffset);
    }

    // Until 2026-09-27 the per-tick Backwards Stepping save went through
    // saveState, i.e. saveCurrent -- so every tick was ALSO filed as a
    // practice checkpoint. With Backwards Stepping on, a death respawned at
    // the last tick instead of restarting (handleResetWithCheckpoints takes
    // the newest saved checkpoint); after stepping back, the newer ticks
    // stayed in that list; neither list was capped, so a full level snapshot
    // piled up 240 times a second; and every tick's retained checkpoint object
    // leaked. The "Back Step Count" setting was read by nothing. This is
    // Silicate's PracticeFix::saveState: the store alone, deduped per frame,
    // capped at m_maxBackstepFrames (0 = store nothing), oldest out first.
    void GucciPracticeFix::saveBackstepFrame(CheckpointObject* cp, uint64_t frameOffset, bool inUpdate) {
        if (!cp)
            return;
        if (!PlayLayer::get()) {
            cp->release();
            return;
        }
        size_t const cap = GucciEngine::get()->updater.m_maxBackstepFrames;
        if (cap == 0 || (!m_storedFrames.empty() && m_storedFrames.back().frame == frameOffset)) {
            cp->release();
            return;
        }
        while (m_storedFrames.size() >= cap) {
            auto& oldest = m_storedFrames.front();
            if (oldest.owned && oldest.state.m_checkpoint)
                oldest.state.m_checkpoint->release();
            m_storedFrames.erase(m_storedFrames.begin());
        }

        StoredFrame sf;
        sf.state = this->createCheckpoint(cp, frameOffset);
        // GucciBot (2026-12-22): inside GD's update a player is where its node
        // is. m_position, which a step back puts it back from, still says where
        // the update began: GD copies the node over after the update's last
        // tick (2.2081, 0x238dbe). With Lock delta off an update holds several
        // ticks, and a step back to one of the later ones left the player that
        // many ticks behind the level. A locked player's isn't copied at all.
        if (inUpdate) {
            auto const whereItIs = [](SavedPlayerCheckpoint& p) {
                if (!p.m_isLocked)
                    p.m_position = p.m_ccPosition;
            };
            whereItIs(sf.state.m_player1);
            if (sf.state.m_gameState.m_isDualMode)
                whereItIs(sf.state.m_player2);
        }
        sf.frame = frameOffset;
        sf.owned = true;
        m_storedFrames.push_back(sf);
    }

    void GucciPracticeFix::clearStoredFrames() {
        for (auto& f : m_storedFrames)
            if (f.owned && f.state.m_checkpoint)
                f.state.m_checkpoint->release();
        m_storedFrames.clear();
    }

    // Silicate's restorePreviousFrame: the newest stored frame is applied and
    // taken off the store (the next tick stores it again).
    //
    // This used to drop the newest and apply the one behind it, as if the
    // newest were where the game already is. It isn't: a frame is stored at
    // the START of the tick after it (earlyUpdateMidhook), so while paused
    // the newest entry is already one tick back. Every step back went two
    // ticks the first time, Prevent Death landed a tick before the tick it
    // meant, and the best-tick search one before the best tick. The frame
    // counter came from the dropped entry, so it did not match the player
    // either (handleResetWithCheckpoints now reads the entry applied here).
    void GucciPracticeFix::restorePreviousFrame(std::function<void(CheckpointObject*)> loadFn) {
        if (m_storedFrames.empty())
            return;
        StoredFrame frame = m_storedFrames.back();
        m_storedFrames.pop_back();
        if (frame.state.m_checkpoint)
            loadFn(frame.state.m_checkpoint);
        applyCheckpoint(frame.state);
        if (frame.owned && frame.state.m_checkpoint)
            frame.state.m_checkpoint->release();
    }

    void GucciPracticeFix::applyLatest() {
        if (m_savedCheckpoints.empty())
            return;
        applyCheckpoint(m_savedCheckpoints.back());
    }

    void GucciPracticeFix::applyCheckpoint(SavedCheckpointState& state) {
        auto* pl = PlayLayer::get();
        if (!pl)
            return;

        pl->m_gameState = state.m_gameState;
        // Maintain gravity's player-2 upright, as it was at this checkpoint.
        m_p2DualGravity = state.m_p2DualGravity;

        auto* p1 = pl->m_player1;
        auto* p2 = pl->m_player2;
        if (p1)
            state.m_player1.apply(p1);
        if (p2)
            state.m_player2.apply(p2);

        // Rewind the level alongside the player. Guarded on m_hasLevelState so
        // a checkpoint captured before this existed -- one loaded from an old
        // save, or created by a path that does not fill it -- restores exactly
        // as it used to instead of stamping the level with a zeroed variance
        // table and an empty object list.
        if (state.m_hasLevelState) {
            if (pl->m_effectManager)
                pl->m_effectManager->m_persistentItemCountMap = state.m_persistentItemMap;
            pl->m_varianceValues = state.m_varianceValues;

            // m_calcNonEffectObjects is a list of RAW POINTERS into the level's
            // working set, and GD's own loadFromCheckpoint -- which runs just
            // before this -- has already rebuilt it for the frame being
            // restored to. Writing a captured copy over that replaces GD's
            // fresh list with a stale one.
            //
            // Silicate restores it, but Silicate's checkpoints are its own;
            // here GD's native restore has already done the work, so this was
            // undoing it. Suspected cause of the capture pass dying at frame
            // 193 in build -r where it previously reached 3943. The two
            // value-typed fields above are kept: they are plain data, GD does
            // not rebuild them, and they are what a restore genuinely loses.

            // GucciBot (2026-12-22): a held start's camera waits at the
            // level's start for the whole attempt (core/start_kind.hpp), and
            // GD drops that at every respawn. So a practice respawn in the
            // first 0.75 s of a held recording sent the camera on, and a move
            // locked to it carried its objects somewhere else than the
            // macro's playback does, which has no respawn there. Calculate's
            // test runs restore from there too. Put back here, inside GD's
            // reset and before it moves the camera. A respawn in plain play
            // stays GD's.
            auto* gb = GucciEngine::get();
            bool const plainRespawn = gb->isIdle() && !gb->analyzerOwnsRun() &&
                                      !m_forcedState && !m_loadCheckpoint;
            if (!plainRespawn) {
                m_heldPutBack = state.m_heldCamera && !pl->m_unk322a;
                pl->m_unk322a = state.m_heldCamera;
                m_firstStepPutBack = state.m_firstCameraStep;
            }
        }
        if (GucciEngine::get()->updater.m_logFrameIncrements) {
            logFrameIncrement(
                "applyCheckpoint(restored, label)", (uint32_t)state.m_frameOffset, p1);
        }

        m_brokenObjects = state.m_brokenObjects;
        for (auto* obj : m_brokenObjects) {
            if (!obj)
                continue;
            obj->m_isDisabled = true;
            obj->m_isDisabled2 = true;
            obj->setOpacity(0.f);
        }

        // Runs after updateRandomSeedOnReset() (hook_playlayer.cpp) has
        // already rewound this to the attempt-start value earlier in the
        // same resetLevel() call -- restoring the checkpoint's own captured
        // value here is what actually fixes the per-checkpoint RNG gap.
        writeGdRandom(state.m_rngState);
        GucciEngine::get()->replay.m_teleportRandomState = state.m_teleportRandomState;
        for (size_t i = 0;
             i < state.m_advRandStates.size() && i < m_advancedRandom.size(); i++)
            if (m_advancedRandom[i].m_randomState)
                *m_advancedRandom[i].m_randomState = state.m_advRandStates[i];
        legacy::goBackTo(state.m_legacy);
    }

    // GucciBot (2026-12-22): both players leave a respawn as the checkpoint
    // saved them. In a tester's recording (level 154083042, a dual) they came
    // back sharing ONE gamemode, the one of the last portal behind the
    // checkpoint: two cubes just before the ship and UFO portals, two UFOs just
    // past them. Neither GD nor GucciBot picks a gamemode that way, but a mod
    // that works one out for a start position does. The order of GB7PlayLayer's
    // reset hook lets such a mod see the checkpoint and leave the players
    // alone; if one changes them anyway, that is undone here, and logged.
    bool GucciPracticeFix::keepRestoredModes(SavedCheckpointState& state) {
        auto* pl = PlayLayer::get();
        if (!pl || !state.m_checkpoint)
            return false;

        static constexpr std::array<char const*, 8> kModes{"cube", "ship",  "UFO",    "ball",
                                                           "wave", "robot", "spider", "swing"};
        auto const modeOf = [](auto const& p) {
            return p.m_isShip     ? 1
                   : p.m_isBird   ? 2
                   : p.m_isBall   ? 3
                   : p.m_isDart   ? 4
                   : p.m_isRobot  ? 5
                   : p.m_isSpider ? 6
                   : p.m_isSwing  ? 7
                                  : 0;
        };
        auto const changed = [&](PlayerObject const* p, SavedPlayerCheckpoint const& s) {
            return p && (modeOf(*p) != modeOf(s) || p->m_isUpsideDown != s.m_isUpsideDown ||
                         p->m_vehicleSize != s.m_vehicleSize || p->m_playerSpeed != s.m_playerSpeed);
        };
        bool const p1 = changed(pl->m_player1, state.m_player1);
        bool const p2 = state.m_gameState.m_isDualMode && changed(pl->m_player2, state.m_player2);
        if (!p1 && !p2)
            return false;

        auto const words = [&](auto const& p) {
            return fmt::format("{}{}, size {:.2f}, speed {:.2f}", kModes[modeOf(p)],
                               p.m_isUpsideDown ? " upside down" : "", p.m_vehicleSize, p.m_playerSpeed);
        };
        // Calculate and the pathfinders restore thousands of times.
        static int s_logged = 0;
        bool const say = s_logged < 50;
        auto const putBack = [&](int which, PlayerObject* p, SavedPlayerCheckpoint const& s,
                                 PlayerCheckpoint* saved) {
            if (say)
                log::warn("[GucciBot] Respawn at frame {}: something outside GucciBot changed "
                          "player {} to {}; back to the checkpoint's {}",
                          state.m_frameOffset, which, words(*p), words(s));
            // GD's own restore, for the icon and all else that goes with a
            // gamemode. For a cube it turns no other gamemode off: GD's reset
            // has done that by the time it runs.
            if (modeOf(s) == 0)
                p->switchedToMode(GameObjectType::CubePortal);
            if (saved)
                p->loadFromCheckpoint(saved);
        };
        if (p1)
            putBack(1, pl->m_player1, state.m_player1, state.m_checkpoint->m_player1Checkpoint);
        if (p2)
            putBack(2, pl->m_player2, state.m_player2, state.m_checkpoint->m_player2Checkpoint);
        s_logged++;
        applyCheckpoint(state);
        return true;
    }

    void GucciPracticeFix::dropLastStoredFrame() {
        if (m_storedFrames.empty())
            return;
        if (auto& last = m_storedFrames.back(); last.owned && last.state.m_checkpoint)
            last.state.m_checkpoint->release();
        m_storedFrames.pop_back();
    }

    // Restore to one specific captured state rather than to whatever the
    // normal reset path would pick. m_forcedState is only non-null for the
    // duration of the resetLevel() call below; hook_playlayer.cpp's
    // loadFromCheckpoint and the checkpoint-array path both check it and use
    // that state instead of their usual choice. Ported from Silicate's
    // PracticeFix::resetWithState 2026-09-20 -- GucciBot had m_forcedState
    // declared but nothing ever set OR read it, so this whole mechanism was
    // dead code until now.
    void GucciPracticeFix::resetWithState(const SavedCheckpointState& state) {
        auto* pl = PlayLayer::get();
        if (!pl)
            return;
        m_forcedState = const_cast<SavedCheckpointState*>(&state);
        pl->resetLevel();
        m_forcedState = nullptr;
    }

    // Silicate also clears m_brokenOpacity, which GucciBot still does not have,
    // and m_advancedRandom. GucciBot (2026-12-22): not that one, not here.
    // Calculate calls this in the middle of a level, and only loading a level
    // fills that list: after one Calculate run no reset seeded the level's
    // Advanced Random triggers again, and every attempt from then on took
    // other branches until the level was opened again. The two places where
    // the level is gone clear it (hook_playlayer.cpp: init, afterQuit).
    void GucciPracticeFix::removeAll() {
        m_brokenObjects.clear();
        m_savedCheckpoints.clear();
    }

    void GucciPracticeFix::clearPlatformer(bool full) {
        // Silicate's clearPlatformer(true): each touched checkpoint is turned
        // off again (so it can be taken on the next attempt) and the
        // CheckpointObject storeCheckpoint retained is released. GucciBot's
        // port only emptied the list, so every touched platformer checkpoint
        // leaked and its flag could stay lit. Without `full` (a level loading,
        // Silicate's clearPlatformer(false)) the list is only forgotten.
        //
        // Before the release, the checkpoint's own object comes out of the
        // section storeCheckpoint put it in, the way removeCheckpoint does for
        // a practice checkpoint. Sections hold plain pointers: released while
        // still filed there, it was freed under GD's visibility pass, which
        // crashed (access violation in GJBaseGameLayer::preUpdateVisibility,
        // render test copy 2026-11-17, a platformer checkpoint cleared by a
        // restart from the start, then the level played on). Silicate 1.1.0's
        // clearPlatformer has the same gap.
        auto* pl = full ? PlayLayer::get() : nullptr;
        while (!m_platformerCheckpoints.empty()) {
            if (full) {
                auto& back = m_platformerCheckpoints.back();
                if (back.second) {
                    back.second->m_checkpointActivated = false;
                    back.second->resetCheckpoint();
                }
                if (back.first) {
                    if (auto* obj = back.first->m_physicalCheckpointObject; obj && pl) {
                        pl->removeObjectFromSection(obj);
                        if (obj->m_glowSprite) {
                            obj->m_glowSprite->removeMeAndCleanup();
                            obj->m_glowSprite = nullptr;
                        }
                        obj->removeMeAndCleanup();
                    }
                    back.first->release();
                }
            }
            m_platformerCheckpoints.pop_back();
        }
        m_shouldLoadPlatformer = false;
        if (full) {
            m_savedCheckpoints.clear();
            this->clearStoredFrames();
        }
    }

    std::optional<gb::Action> GucciReplaySystem::getCurrentQueuedInput() const {
        if (this->dispatchByOrder()) {
            if (m_dispatchCursor >= m_dispatchOrder.size())
                return std::nullopt;
            return m_actionAtom.m_actions[m_dispatchOrder[m_dispatchCursor]];
        }
        if (m_inputIndex >= m_actionAtom.length())
            return std::nullopt;
        return m_actionAtom.m_actions[m_inputIndex];
    }

    std::optional<gb::Action> GucciReplaySystem::getNextInput(uint32_t frame) {
        if (this->dispatchByOrder()) {
            if (m_dispatchCursor >= m_dispatchOrder.size())
                return std::nullopt;
            auto const& next = m_actionAtom.m_actions[m_dispatchOrder[m_dispatchCursor]];
            if (next.m_frame != frame)
                return std::nullopt;
            m_inputIndex = ++m_dispatchCursor;
            return next;
        }
        if (m_inputIndex >= m_actionAtom.length())
            return std::nullopt;
        auto& input = m_actionAtom.m_actions[m_inputIndex];
        if (input.m_frame == frame) {
            m_inputIndex++;
            return input;
        }
        return std::nullopt;
    }

    gb::Action const* GucciReplaySystem::upcoming(size_t i) const {
        auto const& acts = m_actionAtom.m_actions;
        bool const byOrder = this->dispatchByOrder();
        size_t const k = (byOrder ? m_dispatchCursor : m_inputIndex) + i;
        return k < acts.size() ? &acts[byOrder ? m_dispatchOrder[k] : k] : nullptr;
    }

    // Inputs on the same frame before the restart don't matter: the reset
    // throws them away. (Calculate's 2-player order keeps to the tick.)
    bool GucciReplaySystem::ownRestartAt(uint32_t frame) const {
        if (m_startRules == 0 || (this->dispatchByOrder() && ::Bot::get()->frameWindow().countsByPlayer()))
            return false;
        for (size_t i = 0; auto const* const act = this->upcoming(i); i++) {
            if (act->m_frame != frame)
                break;
            if (act->m_type == gb::ActionType::Restart || act->m_type == gb::ActionType::RestartFull)
                return true;
        }
        return false;
    }

    std::optional<tickplan::Change> GucciReplaySystem::tpsChangeIn(uint32_t next, uint32_t from, uint32_t last) const {
        return tickplan::firstChange(next, from, last, [this](size_t i) { return this->upcoming(i); });
    }

    // GucciBot (2026-10-23): Calculate's 2-player fixes; see m_dispatchOrder.
    // Only while Calculate owns the run with them on (fixed for the whole run
    // when it starts) and has set the order, for the actions the order was
    // made for. Otherwise false, and every caller takes the old path.
    // Since 2026-12-22 a macro with TPS changes is counted that way too.
    bool GucciReplaySystem::dispatchByOrder() const {
        if (m_dispatchOrder.empty() || m_dispatchOrder.size() != m_actionAtom.length())
            return false;
        return ::Bot::get()->frameWindow().dispatchesByFrame();
    }

    void GucciReplaySystem::seatDispatchOrder(uint32_t frame) {
        auto const& acts = m_actionAtom.m_actions;
        // Frame order; within a frame, the macro's own order (a stable sort by
        // frame, which is what the macro is in when it loads).
        auto const before = [&acts](size_t a, size_t b) {
            return acts[a].m_frame != acts[b].m_frame ? acts[a].m_frame < acts[b].m_frame : a < b;
        };
        bool current = m_dispatchOrder.size() == acts.size();
        for (size_t p = 1; current && p < m_dispatchOrder.size(); p++)
            current = before(m_dispatchOrder[p - 1], m_dispatchOrder[p]);
        if (!current && m_dispatchOrder.size() == acts.size()) {
            // A test moves a few inputs a few frames, so the order it had is
            // nearly right: insertion sort puts it right for little more than
            // the check above, where a full sort costs a lot more on every one
            // of a run's thousands of tests. Past a budget it gives up for the
            // full sort (the order stays a permutation of the actions at every
            // step, so either way it ends the same).
            size_t budget = acts.size() * 8 + 64;
            current = true;
            for (size_t p = 1; current && p < m_dispatchOrder.size(); p++) {
                size_t const v = m_dispatchOrder[p];
                size_t q = p;
                while (q > 0 && before(v, m_dispatchOrder[q - 1])) {
                    m_dispatchOrder[q] = m_dispatchOrder[q - 1];
                    q--;
                    if (--budget == 0) {
                        current = false;
                        break;
                    }
                }
                m_dispatchOrder[q] = v;
            }
        }
        if (!current) {
            m_dispatchOrder.resize(acts.size());
            std::iota(m_dispatchOrder.begin(), m_dispatchOrder.end(), size_t{0});
            std::sort(m_dispatchOrder.begin(), m_dispatchOrder.end(), before);
        }
        // The first action after `frame`: Calculate's rule in onReset (an
        // action on the frame itself was handed out on the frame before).
        m_dispatchCursor = this->dispatchDueBy(frame);
        m_inputIndex = m_dispatchCursor;
    }

    size_t GucciReplaySystem::dispatchDueBy(uint32_t frame) const {
        auto const& acts = m_actionAtom.m_actions;
        if (m_dispatchOrder.size() != acts.size())
            return 0;
        auto const at = std::partition_point(m_dispatchOrder.begin(), m_dispatchOrder.end(),
                                             [&acts, frame](size_t k) { return acts[k].m_frame <= frame; });
        return static_cast<size_t>(at - m_dispatchOrder.begin());
    }

    void GucciReplaySystem::clearDispatchOrder() {
        m_dispatchOrder.clear();
        m_dispatchOrder.shrink_to_fit();
        m_dispatchCursor = 0;
    }

    // The macro's buttons on the respawn tick are the ones the respawned
    // attempt starts with. A button the macro still holds (its last event
    // before the respawn a press) that the respawned player is not holding --
    // a checkpoint of GD's own keeps no buttons -- is released on this tick.
    void GucciReplaySystem::releaseButtonsNotHeldAfterRespawn(uint32_t frame) {
        auto* pl = PlayLayer::get();
        if (!pl)
            return;
        // One lane per button of each player, as Check Macro walks them; a
        // death or restart in the macro lets go of everything.
        std::array<bool, 6> held{};
        for (auto const& a : m_actionAtom.m_actions) {
            if (a.m_type == gb::ActionType::Death || a.m_type == gb::ActionType::Restart ||
                a.m_type == gb::ActionType::RestartFull) {
                held.fill(false);
                continue;
            }
            int const button = static_cast<int>(a.m_type);
            if (button < 1 || button > 3)
                continue;
            held[(a.m_player2 ? 3 : 0) + button - 1] = a.m_holding;
        }
        for (int lane = 0; lane < 6; lane++) {
            if (!held[lane])
                continue;
            bool const p2 = lane >= 3;
            int const button = lane % 3 + 1;
            // GucciBot (2026-10-23): the player a lane's flag moves when it is
            // played (flagMovesPlayer2): in a two-player level the flag itself
            // outside platformer, whatever Flip 2-Player Controls is set to,
            // and playerFlipped(flag) in a platformer, where GD doesn't flip
            // sides. playerFlipped(flag) everywhere picked the other player
            // outside platformer while the setting was on. In a one-player
            // level every lane moves player 1.
            auto* who = flagMovesPlayer2(pl, p2) ? pl->m_player2 : pl->m_player1;
            if (!who || (bool)who->m_holdingButtons[button])
                continue;
            m_actionAtom.addAction(frame, static_cast<gb::ActionType>(button), false, p2);
            log::info("[GucciBot] Recording: respawned without button {} held (lane p{}) -- "
                      "released @ frame {}",
                      button,
                      p2 ? 2 : 1,
                      frame);
        }
    }

    // A macro with TPS changes in it: after a reset the game has to run at
    // the rate those actions left it at, not at whichever one it last
    // reached. Everything before the input index has been handed over, so
    // the last TPS change among those (or the starting rate) is it. A macro
    // without any is left alone, so the TPS can still be changed by hand.
    static void applyTpsAtIndex(GucciReplaySystem& rs, bool hadTpsChanges) {
        if (!hadTpsChanges)
            return;
        auto& acts = rs.m_actionAtom.m_actions;
        double tps = rs.m_initialTPS;
        // GucciBot (2026-10-23): with Calculate's dispatch order (its 2-player
        // fixes), the actions handed over are the order's up to its cursor.
        bool const byOrder = rs.dispatchByOrder();
        size_t const handed = byOrder ? rs.m_dispatchCursor : rs.m_inputIndex;
        for (size_t i = 0; i < handed && i < acts.size(); ++i) {
            size_t const k = byOrder ? rs.m_dispatchOrder[i] : i;
            if (acts[k].m_type == gb::ActionType::TPS && acts[k].m_tps > 0.0)
                tps = acts[k].m_tps;
        }
        auto& upd = GucciEngine::get()->updater;
        if (upd.m_tps != tps) {
            upd.setTps(tps);
            upd.estimatedStepCount = 0;
            upd.totalStepCount = 0;
        }
    }

    // The players' hitboxes (hacks/player_box.hpp), the same way: what the
    // actions handed over say. A recording has just handed over all it kept.
    static void applyBoxesAtIndex(GucciReplaySystem& rs, uint32_t frame) {
        gb::PlayerBox at[2];
        auto& acts = rs.m_actionAtom.m_actions;
        bool const byOrder = rs.dispatchByOrder();
        size_t const handed = std::min(acts.size(), byOrder ? rs.m_dispatchCursor : rs.m_inputIndex);
        for (size_t i = 0; i < handed; ++i)
            if (auto const& a = acts[byOrder ? rs.m_dispatchOrder[i] : i]; a.m_type == gb::ActionType::Player)
                at[a.m_player2] = a.m_box;
        playerbox::afterReset(frame, at);
    }

    // What each player has once the macro has played up to `frame`.
    static void boxesAt(gb::ActionAtom const& atom, uint32_t frame, gb::PlayerBox (&at)[2]) {
        for (auto const& a : atom.m_actions) {
            if (a.m_frame > frame)
                break;
            if (a.m_type == gb::ActionType::Player)
                at[a.m_player2] = a.m_box;
        }
    }

    void GucciReplaySystem::onReset(uint32_t respawnFrame, uint32_t deathFrame) {
        auto* gb = GucciEngine::get();
        bool const hadTpsChanges =
            std::any_of(m_actionAtom.m_actions.begin(), m_actionAtom.m_actions.end(),
                        [](gb::Action const& a) { return a.m_type == gb::ActionType::TPS; });
        if (gb->isRecording() && !gb->fwAnalyzing) {
            size_t before = m_actionAtom.length();
            if (respawnFrame > 0) {
                m_nextRunTakesRate = false;  // the run goes on at the checkpoint's rate
                m_actionAtom.clipFrom(respawnFrame + 1);
                size_t after = m_actionAtom.length();
                // A press still held at the checkpoint is part of the path
                // there: every checkpoint GucciBot restores puts the held
                // buttons back (SavedPlayerCheckpoint keeps m_holdingButtons),
                // and what the player does after the respawn is recorded as
                // usual (restoreHoldOnReset). The 1.4 cleanup for dying
                // mid-click came from before that: it removed such a press as
                // "dangling" and suppressed one release, so the replay lost the
                // hold up to the checkpoint and every later attempt from it
                // recorded a release with no press before it (issue #14; the
                // log shows a press at 159 removed on a respawn at 408). Only a
                // button the respawned player is not holding is let go of, on
                // the respawn tick, as the attempt did. A restore to an exact
                // earlier state (a Backwards Stepping step, Absense's
                // pathfinder going back) puts everything back as it was.
                bool const exactRestore =
                    gb->practiceFix.m_loadCheckpoint || gb->practiceFix.m_forcedState != nullptr;
                if (!exactRestore)
                    releaseButtonsNotHeldAfterRespawn(respawnFrame + 1);
                m_inputIndex = m_actionAtom.length();
                if (m_pathSamples.size() > (size_t)respawnFrame + 1)
                    m_pathSamples.resize((size_t)respawnFrame + 1);
                // A drop of game time after the checkpoint was cut with it.
                if (gb->updater.m_droppedTimeFrame > respawnFrame)
                    gb->updater.m_droppedTimeFrame = UINT32_MAX;
                if (before != after)
                    log::info("[GucciBot] Recording: died@{}, respawn@{} (checkpoint) "
                              "— deleted {} stale input(s) after checkpoint (kept {})",
                              deathFrame,
                              respawnFrame,
                              before - after,
                              after);
                else
                    log::info("[GucciBot] Recording: died@{}, respawn@{} (checkpoint) "
                              "— nothing after checkpoint to delete (kept all {})",
                              deathFrame,
                              respawnFrame,
                              after);
            } else {
                m_actionAtom.m_actions.clear();
                m_pathSamples.clear();
                // A new recording, made on this game.
                stampMadeHere();
                stampStart();
                // GucciBot (2026-12-27): at the rate the game runs at. Only
                // Record pressed inside a level set it, so a recording that
                // began with the level (Record was on before it opened) went on
                // saying the last macro's rate, or 240: Calculate wouldn't
                // start ("recorded at 240"), and a rate change or a restart
                // brought that rate back. A recording that changed its own rate
                // on the way starts over at the one it began with
                // (applyTpsAtIndex, below).
                if (!hadTpsChanges || m_nextRunTakesRate)
                    m_initialTPS = gb->updater.m_tps;
                m_nextRunTakesRate = false;
                // The run starts over here, from the level's start or from a
                // start position; Save marks the file with which.
                auto* pl = PlayLayer::get();
                m_recordedFromStartPos = pl && pl->m_startPosObject;
                gb->updater.m_droppedTimeFrame = UINT32_MAX;
                // GucciBot (2026-11-16): Record stays on from one level to
                // the next, and the Name box keeps the last macro's name. A
                // run starting over on another level is a new macro: Save
                // (and the autosaves) keep the old one instead of writing
                // over it. The same level, recorded again, saves in place.
                if (pl && pl->m_level)
                    forgetSourceIfOtherLevel(pl->m_level->m_levelName);
                // GucciBot (2026-10-23): the clicks these windows were
                // measured on are gone: drop them from memory, or Save writes
                // them next to this new recording. The old macro's sidecar on
                // disk is not touched, and nothing measured from here on is
                // written to it until this recording is saved
                // (fwWindowsForgotten). (Not in setMode(Recording): Calculate's
                // Test at the playhead switches to recording right after
                // measuring, and Record switched on and off would lose them.)
                gb->forgetMacroWindows();
                m_inputIndex = 0;
                log::info("[GucciBot] Recording: died@{}, full restart (no checkpoint) "
                          "— cleared {} input(s), re-recording from frame 0",
                          deathFrame,
                          before);
            }
        } else {
            if (m_actionAtom.empty()) {
                m_inputIndex = 0;
                applyBoxesAtIndex(*this, respawnFrame);
                return;
            }
            // getNextInput matches the frame EXACTLY, and playback looks a
            // frame ahead (lookupFrame = frame + 1). So an action stored at
            // frame F is dispatched while the game is at F-1 -- meaning by the
            // time the game is AT F, that action has already been applied and
            // will never be matched again.
            //
            // Starting the index at ">= respawnFrame" therefore parks it on an
            // action it can never consume, and because the index only advances
            // on a match, it jams there and every later input is blocked too.
            // Restoring to a frame that happens to hold an input silently ends
            // the macro.
            //
            // It survived because a respawn rarely lands exactly on an input
            // -- but anticroom's analyzer restores to a click's own
            // neighbourhood hundreds of times, and in dense sections the branch
            // frame IS an input frame. That is why spam sections measured
            // nothing while sparse ones were fine.
            //
            // Normal playback had the same jam (a respawn or a step back onto
            // a click's frame ended the macro there) while this rule covered
            // the analyzer only. It now holds wherever playback looks a frame
            // ahead, which is every run but the Classic Pathfinder's: that one
            // looks inputs up on the frame itself (processQueuedButtons'
            // lookupFrame), so an action on the respawn frame is still to come
            // and the index starts on it, as it always did there.
            //
            // GucciBot (2026-10-23): with Calculate's 2-player fixes, the same
            // rule in the dispatch order (see m_dispatchOrder).
            if (this->dispatchByOrder()) {
                this->seatDispatchOrder(respawnFrame);
            } else {
                bool const exclusive = !(gb->fwAnalyzing && !gb->analyzerOwnsRun());
                m_inputIndex = static_cast<size_t>(std::distance(
                    m_actionAtom.m_actions.begin(),
                    std::find_if(m_actionAtom.m_actions.begin(),
                                 m_actionAtom.m_actions.end(),
                                 [respawnFrame, exclusive](const gb::Action& a) {
                                     return exclusive ? a.m_frame > respawnFrame
                                                      : a.m_frame >= respawnFrame;
                                 })));
            }
        }
        applyTpsAtIndex(*this, hadTpsChanges);
        applyBoxesAtIndex(*this, respawnFrame);
    }

    fs::path GucciReplaySystem::getCurrentPath() const {
        auto* gb = GucciEngine::get();
        auto dir = gb->getReplayDir();
        {
            std::error_code ec;
            if (!m_loadedPath.empty() && m_loadedPath.parent_path() == dir &&
                pathToString(m_loadedPath.stem()) == gb->replayName && fs::exists(m_loadedPath, ec))
                return m_loadedPath;
        }
        for (auto& ext : ui::knownMacroExtensions()) {
            std::error_code ec;
            auto candidate = dir / pathFromUtf8(gb->replayName + ext);
            if (fs::exists(candidate, ec))
                return candidate;
        }
        // Not saved yet: the name the menu's Save uses (the theme's
        // extension), so an autosave and the sidecars don't end up as .brrr.
        return dir / pathFromUtf8(gb->replayName + ui::macroExtension());
    }

    static fs::path sidecarPath(const fs::path& macroPath, const char* ext);

    void GucciReplaySystem::forgetSourceIfOtherLevel(std::string const& level) {
        if (m_savedFrom.empty() || level == m_savedFromLevel)
            return;
        log::info("[GucciBot] Recording on \"{}\", not \"{}\": a new macro, not {}",
                  level, m_savedFromLevel, pathToString(m_savedFrom.filename()));
        m_savedFrom.clear();
    }

    void GucciReplaySystem::backupExisting(const fs::path& path) {
        if (!fs::exists(path))
            return;
        // The file's own extension plus .bak (zz.juice -> zz.juice.bak).
        // Always .brrr.bak, whatever the theme, made backups of zz.juice and
        // zz.solar overwrite each other (test pass 2026-11-10, part 2 bug 5).
        auto backup = path;
        backup += ".bak";
        std::error_code ec;
        fs::copy_file(path, backup, fs::copy_options::overwrite_existing, ec);
        if (ec)
            return;
        // GucciBot (2026-10-23): the frame windows go with it, as the backup's
        // own sidecars (replays/sidecars/<file>.bak.fwac and .fw). A new
        // recording saved over a macro drops its windows (forgetMacroWindows),
        // typed ones included, and no Calculate run gives those back, so a
        // backup without them brought back the clicks alone. A macro with none
        // leaves its backup with none.
        for (char const* ext : {".fwac", ".fw"}) {
            auto const from = sidecarPath(path, ext);
            auto const to = sidecarPath(backup, ext);
            std::error_code sideEc;
            if (fs::exists(from, sideEc))
                fs::copy_file(from, to, fs::copy_options::overwrite_existing, sideEc);
            else
                fs::remove(to, sideEc);
        }
    }

    // Juice's file-organization ask: .fw/.path/.trainer sidecars used to sit
    // directly next to every macro in replays/ (macro.brrr, macro.brrr.fw,
    // macro.brrr.path, macro.brrr.trainer, times every macro you've ever
    // saved) -- "the macro folder looks atrocious". Sidecars now live in
    // their own replays/sidecars/ subfolder instead, named after the macro's
    // own filename. Scoped to relocating them, not merging the three
    // formats into one container -- Juice's own phrasing ("or at least put
    // them all in different folders") explicitly allows the lower-risk
    // version, and three independent binary formats getting merged is a lot
    // more surface area for a subtle bug than three path computations are.
    //
    // Migration is lazy and per-file: the first time a macro's sidecar is
    // touched after this update, if it's still sitting in the old flat
    // location and hasn't already been moved, it gets moved (renamed, or
    // copy+delete if rename can't cross whatever boundary is in the way)
    // into the new subfolder. No bulk migration step, no "did the migration
    // run" state to track -- every access path (save or load) goes through
    // this same function, so it self-heals the first time each macro is
    // touched.
    static fs::path sidecarPath(const fs::path& macroPath, const char* ext) {
        auto dir = macroPath.parent_path() / "sidecars";
        std::error_code ec;
        fs::create_directories(dir, ec);
        auto newPath = dir / macroPath.filename();
        newPath += ext;
        auto oldPath = macroPath;
        oldPath += ext;
        if (!fs::exists(newPath, ec) && fs::exists(oldPath, ec)) {
            fs::rename(oldPath, newPath, ec);
            if (ec) {
                ec.clear();
                fs::copy_file(oldPath, newPath, fs::copy_options::overwrite_existing, ec);
                if (!ec)
                    fs::remove(oldPath, ec);
            }
        }
        return newPath;
    }

    static fs::path fwSidecarPath(const fs::path& macroPath) {
        return sidecarPath(macroPath, ".fw");
    }

    // anticroom's analyzer stores results as JSON, so they get their own
    // extension rather than overwriting a 1.7.2 .fw sidecar. An old .fw stays
    // on disk untouched, which matters if this branch is ever rolled back.
    static fs::path fwAcSidecarPath(const fs::path& macroPath) {
        return sidecarPath(macroPath, ".fwac");
    }

    static fs::path pathSamplesSidecarPath(const fs::path& macroPath) {
        return sidecarPath(macroPath, ".path");
    }

    static void savePathSamples(const fs::path& macroPath,
                                const std::vector<MacroPathSample>& samples) {
        auto sc = pathSamplesSidecarPath(macroPath);
        std::error_code ec;
        if (samples.empty()) {
            fs::remove(sc, ec);
            return;
        }
        std::ofstream f(sc, std::ios::binary);
        if (!f)
            return;
        f.write("GBPS", 4);
        uint8_t ver = 3;
        f.write((const char*)&ver, 1);
        uint32_t n = (uint32_t)samples.size();
        f.write((const char*)&n, 4);
        for (auto const& s : samples) {
            f.write((const char*)&s.p1x, 4);
            f.write((const char*)&s.p1y, 4);
            f.write((const char*)&s.p1XVel, 4);
            f.write((const char*)&s.p1YVel, 4);
            f.write((const char*)&s.p1Rot, 4);
            uint8_t p1flags = (s.p1OnGround ? 1 : 0) | (s.p1UpsideDown ? 2 : 0) |
                              (s.p1Dashing ? 4 : 0) | (s.p1OrbDash ? 8 : 0) |
                              (s.p1OrbNonDash ? 16 : 0);
            f.write((const char*)&p1flags, 1);
            f.write(&s.gamemode1, 1);

            f.write((const char*)&s.p2x, 4);
            f.write((const char*)&s.p2y, 4);
            f.write((const char*)&s.p2XVel, 4);
            f.write((const char*)&s.p2YVel, 4);
            f.write((const char*)&s.p2Rot, 4);
            uint8_t p2flags = (s.p2OnGround ? 1 : 0) | (s.p2UpsideDown ? 2 : 0) |
                              (s.p2Dashing ? 4 : 0) | (s.hasP2 ? 8 : 0) | (s.p2OrbDash ? 16 : 0) |
                              (s.p2OrbNonDash ? 32 : 0);
            f.write((const char*)&p2flags, 1);
            f.write(&s.gamemode2, 1);
        }
    }

    static void loadPathSamples(const fs::path& macroPath, std::vector<MacroPathSample>& samples) {
        samples.clear();
        auto sc = pathSamplesSidecarPath(macroPath);
        if (!fs::exists(sc))
            return;
        std::ifstream f(sc, std::ios::binary);
        if (!f)
            return;
        char magic[4] = {};
        f.read(magic, 4);
        if (std::memcmp(magic, "GBPS", 4) != 0)
            return;
        uint8_t ver = 0;
        f.read((char*)&ver, 1);
        if (ver != 3)
            return;
        uint32_t n = 0;
        f.read((char*)&n, 4);
        {
            constexpr std::streamoff kRecordBytes = 44;
            auto curPos = f.tellg();
            f.seekg(0, std::ios::end);
            auto endPos = f.tellg();
            f.seekg(curPos);
            uint64_t maxRecords =
                (curPos >= 0 && endPos > curPos) ? (uint64_t)(endPos - curPos) / kRecordBytes : 0;
            samples.reserve(std::min<uint64_t>(n, maxRecords));
        }
        for (uint32_t i = 0; i < n; ++i) {
            MacroPathSample s;
            f.read((char*)&s.p1x, 4);
            f.read((char*)&s.p1y, 4);
            f.read((char*)&s.p1XVel, 4);
            f.read((char*)&s.p1YVel, 4);
            f.read((char*)&s.p1Rot, 4);
            uint8_t p1flags = 0;
            f.read((char*)&p1flags, 1);
            s.p1OnGround = p1flags & 1;
            s.p1UpsideDown = p1flags & 2;
            s.p1Dashing = p1flags & 4;
            s.p1OrbDash = p1flags & 8;
            s.p1OrbNonDash = p1flags & 16;
            f.read(&s.gamemode1, 1);

            f.read((char*)&s.p2x, 4);
            f.read((char*)&s.p2y, 4);
            f.read((char*)&s.p2XVel, 4);
            f.read((char*)&s.p2YVel, 4);
            f.read((char*)&s.p2Rot, 4);
            uint8_t p2flags = 0;
            f.read((char*)&p2flags, 1);
            s.p2OnGround = p2flags & 1;
            s.p2UpsideDown = p2flags & 2;
            s.p2Dashing = p2flags & 4;
            s.hasP2 = p2flags & 8;
            s.p2OrbDash = p2flags & 16;
            s.p2OrbNonDash = p2flags & 32;
            f.read(&s.gamemode2, 1);

            if (!f)
                break;
            samples.push_back(s);
        }
        log::info("[GucciBot] Macro path: loaded {} sample(s) from sidecar", samples.size());
    }

    // GucciBot (2026-11-17): the Trainer's lane draws each note by its window
    // (Juice's design: a small red note for a 1-frame window, bigger and
    // yellower as it gets more lenient), so the macro's windows file, when
    // Calculate has counted one, is read with its clicks. A window belongs to
    // the press (or release) on its frame, of its player; one counted under
    // the other player's flag (a 1-player level's dual fixes) still counts,
    // unless that player has a click of its own there that isn't this
    // click's double-flag twin (lanerules::pickWindow).
    static void attachTrainerWindows(const fs::path& macroPath, GucciEngine::TrainerMacroData& out) {
        static uint64_t s_generation = 0;
        out.generation = ++s_generation;
        out.windowsCounted = 0;
        if (out.clicks.size() != out.clickIntervalsSec.size()) {
            out.clicks.clear();
            return;
        }
        std::error_code ec;
        auto const file = fwAcSidecarPath(macroPath);
        if (!fs::exists(file, ec))
            return;
        std::vector<gucci::fwfile::Window> windows;
        double fileTps = 240.0;
        if (!gucci::fwfile::readWindows(file, windows, fileTps))
            return;
        // (frame, release, player2) -> the window there.
        auto keyOf = [](uint32_t frame, bool release, bool p2) {
            return (uint64_t)frame << 2 | (release ? 2u : 0u) | (p2 ? 1u : 0u);
        };
        std::unordered_map<uint64_t, gucci::fwfile::Window const*> byKey;
        for (auto const& w : windows) {
            if (w.hidden || w.desynced || (w.window <= 0 && w.subframe <= 0.f))
                continue;
            byKey.emplace(keyOf(w.frame, w.release, w.player2), &w);
        }
        // Who presses (or releases) on each key: the buttons of that player
        // there, and how many of its clicks. A window goes only to the click
        // it can belong to (lanerules::pickWindow; the file has no button).
        std::unordered_map<uint64_t, uint8_t> buttonsAt;  // bit per button
        std::unordered_map<uint64_t, int> clicksAt;
        // The macro's clicks by press, release, button and player: the other
        // player's exact twin of a click is a 1-player macro's double-flag copy.
        std::set<std::tuple<uint32_t, uint32_t, uint8_t, bool>> twins;
        for (auto const& c : out.clicks) {
            for (uint64_t const key : {keyOf(c.pressFrame, false, c.player2), keyOf(c.releaseFrame, true, c.player2)}) {
                buttonsAt[key] |= (uint8_t)(1u << (c.button & 7));
                ++clicksAt[key];
            }
            twins.emplace(c.pressFrame, c.releaseFrame, c.button, c.player2);
        }
        auto buttons = [&](uint64_t key) {
            auto const it = buttonsAt.find(key);
            return it == buttonsAt.end() ? 0 : std::popcount((unsigned)it->second);
        };
        auto clicks = [&](uint64_t key) {
            auto const it = clicksAt.find(key);
            return it == clicksAt.end() ? 0 : it->second;
        };
        auto find = [&](GucciEngine::TrainerMacroData::ClickInfo const& c, bool release) -> gucci::fwfile::Window const* {
            uint32_t const frame = release ? c.releaseFrame : c.pressFrame;
            uint64_t const own = keyOf(frame, release, c.player2), other = keyOf(frame, release, !c.player2);
            auto const ownIt = byKey.find(own), otherIt = byKey.find(other);
            int const twin = twins.count({c.pressFrame, c.releaseFrame, c.button, !c.player2}) ? 1 : 0;
            switch (gucci::lanerules::pickWindow(buttons(own), clicks(other) - twin, ownIt != byKey.end(),
                                                 otherIt != byKey.end())) {
                case gucci::lanerules::WindowPick::Own: return ownIt->second;
                case gucci::lanerules::WindowPick::Other: return otherIt->second;
                case gucci::lanerules::WindowPick::None: break;
            }
            return nullptr;
        };
        auto take = [&](gucci::fwfile::Window const* w, float& window, int& low, int& high, bool& isFree,
                        bool& subTick) {
            if (!w)
                return;
            subTick = w->cbf && w->subframe > 0.f;
            window = subTick ? w->subframe : (float)w->window;
            isFree = w->unbounded;
            // CBF counts' edges are in slots, not ticks: left at 0, so only
            // the tick itself is taken as in the window.
            low = subTick ? 0 : (int)std::clamp<int64_t>(w->low, -1000, 1000);
            high = subTick ? 0 : (int)std::clamp<int64_t>(w->high, -1000, 1000);
            ++out.windowsCounted;
        };
        for (auto& c : out.clicks) {
            take(find(c, false), c.pressWindow, c.pressLow, c.pressHigh, c.pressFree,
                 c.pressSubTick);
            take(find(c, true), c.releaseWindow, c.releaseLow, c.releaseHigh,
                 c.releaseFree, c.releaseSubTick);
        }
    }

    static void loadTrainerMacroData(const fs::path& path, GucciEngine::TrainerMacroData& out) {
        out = {};

        std::ifstream f(path, std::ios::binary | std::ios::ate);
        if (!f)
            return;
        auto sz = static_cast<size_t>(f.tellg());
        f.seekg(0);
        std::vector<uint8_t> bytes(sz);
        if (sz)
            f.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(sz));
        f.close();
        if (bytes.size() < 4)
            return;

        if (std::memcmp(bytes.data(), "GBR6", 4) == 0) {
            auto result = GBR6File::deserialize(bytes.data(), bytes.size());
            if (!result)
                return;
            double tps = result->header.tps > 0.f ? (double)result->header.tps : 240.0;
            out.levelName = result->header.levelName;

            std::unordered_map<int, uint32_t> openPress;
            auto pairUp = [&](std::vector<GBR6Input> const& inputs, bool p2) {
                for (auto const& inp : inputs) {
                    int key = (int)inp.button * 2 + (p2 ? 1 : 0);
                    if (inp.pressed) {
                        openPress[key] = inp.frame;
                    } else {
                        auto it = openPress.find(key);
                        if (it != openPress.end()) {
                            out.clickIntervalsSec.push_back(
                                {it->second / tps, (double)inp.frame / tps});
                            out.clicks.push_back({.pressFrame = it->second,
                                                  .releaseFrame = inp.frame,
                                                  .player2 = p2,
                                                  .button = inp.button});
                            openPress.erase(it);
                        }
                    }
                }
            };
            pairUp(result->p1Inputs, false);
            pairUp(result->p2Inputs, true);
            out.clickBarTps = tps;
        } else if (bytes.size() >= 4 && bytes[0] == 'B' && bytes[1] == 'R' && bytes[2] == 'R' &&
                   bytes[3] == '\0') {
            // GucciBot 1.x's old .brrr, through the macro converter's reader
            // (readBrr). The macro list converts these, but a trainer macro
            // picked in 1.x can still name one.
            auto const read = convert::read(bytes, gucci::pathToString(path.filename()));
            if (!read.ok() || read.macro.inputs.empty())
                return;

            double tps = read.macro.tps > 0.0 ? read.macro.tps : 240.0;
            out.levelName = read.macro.levelName;
            out.levelId = static_cast<int32_t>(read.macro.levelId);
            std::unordered_map<int, int64_t> openPress;
            for (auto const& inp : read.macro.inputs) {
                int key = (int)inp.button * 2 + (inp.player2 ? 1 : 0);
                if (inp.down) {
                    openPress[key] = inp.frame;
                } else {
                    auto it = openPress.find(key);
                    if (it != openPress.end()) {
                        out.clickIntervalsSec.push_back({it->second / tps, (double)inp.frame / tps});
                        out.clicks.push_back({.pressFrame = (uint32_t)it->second,
                                              .releaseFrame = (uint32_t)inp.frame,
                                              .player2 = inp.player2,
                                              .button = inp.button});
                        openPress.erase(it);
                    }
                }
            }
            out.clickBarTps = tps;
        } else {
            return;
        }

        loadPathSamples(path, out.pathSamples);
        attachTrainerWindows(path, out);
        out.loaded = !out.clickIntervalsSec.empty() || !out.pathSamples.empty();
        log::info(
            "[GucciBot] Trainer macro data: {} click interval(s), {} path sample(s), {} counted window(s), level='{}'",
            out.clickIntervalsSec.size(),
            out.pathSamples.size(),
            out.windowsCounted,
            out.levelName);
    }

    std::optional<int> GucciEngine::scoreRealClick(const std::vector<std::pair<double, double>>& intervals,
                                                   ClickIndicatorScore& score,
                                                   double clickTimeSec,
                                                   bool isPress,
                                                   double tps,
                                                   const std::vector<uint8_t>* flag2,
                                                   bool wantFlag2) {
        if (score.answeredPress.size() != intervals.size())
            score.reset(intervals.size());

        auto& answered = isPress ? score.answeredPress : score.answeredRelease;
        bool const perPlayer = flag2 && flag2->size() == intervals.size();
        double best = 0.0;
        int bestIdx = -1;
        for (size_t i = 0; i < intervals.size(); i++) {
            if (answered[i])
                continue;
            // The other player's click (2-player level; trainer_core's record).
            if (perPlayer && ((*flag2)[i] != 0) != wantFlag2)
                continue;
            double target = isPress ? intervals[i].first : intervals[i].second;
            double d = clickTimeSec - target;
            if (bestIdx < 0 || std::fabs(d) < std::fabs(best)) {
                best = d;
                bestIdx = (int)i;
            }
        }
        if (bestIdx < 0) {
            score.miss++;
            return std::nullopt;
        }
        answered[bestIdx] = true;

        double deltaMs = best * 1000.0;
        if (std::fabs(deltaMs) <= clickIndicatorPerfectMs)
            score.perfect++;
        else if (std::fabs(deltaMs) <= clickIndicatorOkMs)
            score.ok++;
        else
            score.miss++;

        int deltaFrames = (int)std::lround(best * tps);
        score.lastDeltaFrames = deltaFrames;
        score.hasLastReading = true;
        return deltaFrames;
    }

    // The Trainer page's picker lists every file with its theme tag and hands
    // over the file's extension (2026-11-15): one name saved under two themes
    // used to be two entries that both loaded the active theme's file. A pick
    // saved before then has no extension and still finds that one.
    bool GucciEngine::loadTrainerMacro(const std::string& stem, const std::string& ext) {
        auto found = findMacroFile(stem, ext);
        // The picked file was converted to another theme's extension (Convert
        // to .brrr renames it): the name alone still finds it, as it did
        // before the extension was saved.
        if (found.empty() && !ext.empty())
            found = findMacroFile(stem);
        if (found.empty())
            return false;

        loadTrainerMacroData(found, trainerMacro);
        if (!trainerMacro.loaded)
            return false;
        // The extension is what follows the name ("a.b" + ".brrr" is ".brrr").
        std::string const file = pathToString(found.filename());
        trainerMacroName = stem;
        trainerMacroExt = file.size() > stem.size() ? file.substr(stem.size()) : pathToString(found.extension());
        Mod::get()->setSavedValue("trainer_macro_name", stem);
        Mod::get()->setSavedValue("trainer_macro_ext", trainerMacroExt);
        log::info("[GucciBot] Trainer: loaded macro '{}{}'", stem, trainerMacroExt);
        return true;
    }

    void GucciReplaySystem::savePathSamplesNow() {
        savePathSamples(getCurrentPath(), m_pathSamples);
        log::info("[GucciBot] Macro path: backfilled {} sample(s) saved for '{}'",
                  m_pathSamples.size(),
                  m_replayName);
    }

    static fs::path trainerSidecarPath(const fs::path& macroPath) {
        return sidecarPath(macroPath, ".trainer");
    }

    static void saveTrainerProgress(const fs::path& macroPath, float bestX) {
        std::ofstream f(trainerSidecarPath(macroPath), std::ios::binary);
        if (!f)
            return;
        f.write("GBTP", 4);
        uint8_t ver = 1;
        f.write((const char*)&ver, 1);
        f.write((const char*)&bestX, 4);
    }

    static float loadTrainerProgress(const fs::path& macroPath) {
        auto sc = trainerSidecarPath(macroPath);
        if (!fs::exists(sc))
            return 0.f;
        std::ifstream f(sc, std::ios::binary);
        if (!f)
            return 0.f;
        char magic[4] = {};
        f.read(magic, 4);
        if (std::memcmp(magic, "GBTP", 4) != 0)
            return 0.f;
        uint8_t ver = 0;
        f.read((char*)&ver, 1);
        if (ver != 1)
            return 0.f;
        float bestX = 0.f;
        f.read((char*)&bestX, 4);
        return f ? bestX : 0.f;
    }

    // GucciBot (2026-12-22): the start a macro's playbacks showed it needs
    // (startkind::Learned): "GBST", a version, the kind, and the macro's
    // fingerprint. Only for the very inputs it was learned on: another macro
    // saved or copied over the file under the same name doesn't take it over.
    static void saveLearnedStart(const fs::path& macroPath, startkind::Kind kind,
                                 std::vector<gb::Action> const& actions) {
        auto const sc = sidecarPath(macroPath, ".start");
        std::error_code ec;
        if (kind == startkind::Unknown) {
            fs::remove(sc, ec);
            return;
        }
        std::ofstream f(sc, std::ios::binary);
        if (!f)
            return;
        uint8_t const head[2] = {1, kind};
        uint64_t const print = edit::fingerprint(actions);
        f.write("GBST", 4);
        f.write((const char*)head, 2);
        f.write((const char*)&print, 8);
    }

    static startkind::Kind loadLearnedStart(const fs::path& macroPath,
                                            std::vector<gb::Action> const& actions) {
        std::ifstream f(sidecarPath(macroPath, ".start"), std::ios::binary);
        char magic[4] = {};
        uint8_t head[2] = {};
        uint64_t print = 0;
        if (!f || !f.read(magic, 4) || std::memcmp(magic, "GBST", 4) != 0 || !f.read((char*)head, 2) ||
            head[0] != 1 || !f.read((char*)&print, 8) || print != edit::fingerprint(actions))
            return startkind::Unknown;
        return startkind::kindFromByte(head[1]);
    }

    void GucciReplaySystem::noteRunEnd(bool finished) {
        auto const run = std::exchange(m_runStart, startkind::Unknown);
        if (m_startKind != startkind::Unknown || !m_startLearned.note(run, finished))
            return;
        auto const kind = m_startLearned.kind;
        if (kind == startkind::Unknown)
            log::info("[GucciBot] \"{}\" died on the start it was given ({}): back to GD's own start",
                      m_replayName, startkind::word(run));
        else
            log::info("[GucciBot] \"{}\" doesn't say how its run started. It finished on a {} start and died on "
                      "the other kind: from now on it plays on a {} one (core/start_kind.hpp)",
                      m_replayName, startkind::word(kind), startkind::word(kind));
        // Beside its file, when what's in memory is what the file holds.
        if (!m_savedFrom.empty() && !hasUnsavedInputs())
            saveLearnedStart(m_savedFrom, kind, m_actionAtom.m_actions);
    }

    void GucciReplaySystem::saveTrainerProgressNow() {
        saveTrainerProgress(getCurrentPath(), m_trainerBestX);
    }

    // Results follow the macro. GucciBot's own analyzer wrote a sidecar on
    // every save and read it back on load; that went out with it in build -e,
    // so a measured macro came back blank. anticroom's analyzer has the same
    // pair -- they were simply never wired to anything.
    //
    // No windows left removes the file (Clear, the last window taken off by
    // hand, a new recording saved over the macro), unless allowDelete is false:
    // a Calculate run never deletes it (saveAcResultsAfterRun).
    // GucciBot (2026-11-15): the macro a running Calculate run's windows file
    // belongs to, taken as the run starts (keepRunningWindows) and moved only
    // by saving the macro under another name mid-run. The name field stays
    // editable while a run counts, and the two-minute writes, the write as the
    // game closes and the run's end followed it, so a run could write over
    // another macro's windows file.
    static fs::path g_fwRunMacro;

    static void saveAcResults(const fs::path& macroPath, bool allowDelete = true) {
        auto& acfw = ::Bot::get()->frameWindow();
        auto const sc = fwAcSidecarPath(macroPath);
        // GucciBot (2026-11-15): while a run counts, its results are only what
        // it has counted so far, so a save mid-run once replaced the file with
        // part of it (and then, for most of that day, skipped it: a user who
        // saved mid-run and shut his PC off lost the whole run). Now it writes
        // what the run would leave if it stopped there: what it counted, with
        // every older window it hasn't counted again (saveResults). Never a
        // delete mid-run, and nothing for a run whose capture died.
        if (acfw.running()) {
            if (acfw.saveResults(sc))
                log::info("[GucciBot] frame windows: saved the running count alongside {}",
                          pathToString(macroPath.filename()));
            return;
        }
        std::error_code ec;
        if (acfw.results().empty()) {
            if (allowDelete)
                fs::remove(sc, ec);
            return;
        }
        if (acfw.saveResults(sc))
            log::info("[GucciBot] frame windows: saved {} result(s) alongside {}",
                      acfw.results().size(),
                      pathToString(macroPath.filename()));
    }

    static void loadAcResults(const fs::path& macroPath) {
        auto& acfw = ::Bot::get()->frameWindow();
        acfw.clear();
        auto const sc = fwAcSidecarPath(macroPath);
        if (!fs::exists(sc))
            return;
        if (acfw.loadResults(sc))
            log::info("[GucciBot] frame windows: loaded {} result(s) alongside {}",
                      acfw.results().size(),
                      pathToString(macroPath.filename()));
        else
            log::warn("[GucciBot] frame windows: {} couldn't be read (damaged, or not a windows file), so the "
                      "macro shows no windows",
                      gucci::pathToString(sc.filename()));
    }

    static void saveFwMarks(const fs::path& macroPath) {
        auto* gb = GucciEngine::get();
        auto sc = fwSidecarPath(macroPath);
        std::error_code ec;
        if (gb->fwMarks.empty()) {
            fs::remove(sc, ec);
            return;
        }
        std::ofstream f(sc, std::ios::binary);
        if (!f)
            return;
        f.write("GBFW", 4);
        uint8_t ver = 3;
        f.write((const char*)&ver, 1);
        uint32_t n = (uint32_t)gb->fwMarks.size();
        f.write((const char*)&n, 4);
        for (auto const& mk : gb->fwMarks) {
            int32_t w = mk.window;
            uint8_t p2 = mk.player2 ? 1 : 0;
            uint8_t man = mk.manual ? 1 : 0;
            uint8_t rel = mk.isRelease ? 1 : 0;
            f.write((const char*)&mk.x, 4);
            f.write((const char*)&mk.y, 4);
            f.write((const char*)&w, 4);
            f.write((const char*)&p2, 1);
            f.write((const char*)&mk.frame, 4);
            f.write((const char*)&mk.percent, 4);
            f.write((const char*)&man, 1);
            f.write((const char*)&rel, 1);
        }
    }

    static void loadFwMarks(const fs::path& macroPath) {
        auto* gb = GucciEngine::get();
        gb->fwMarks.clear();
        auto sc = fwSidecarPath(macroPath);
        if (!fs::exists(sc))
            return;
        std::ifstream f(sc, std::ios::binary);
        if (!f)
            return;
        char magic[4] = {};
        f.read(magic, 4);
        if (std::memcmp(magic, "GBFW", 4) != 0)
            return;
        uint8_t ver = 0;
        f.read((char*)&ver, 1);
        if (ver < 1 || ver > 3)
            return;
        uint32_t n = 0;
        f.read((char*)&n, 4);
        for (uint32_t i = 0; i < n; ++i) {
            float x = 0, y = 0, pct = 0;
            int32_t w = 0;
            uint8_t p2 = 0;
            uint32_t fr = 0;
            uint8_t man = 0;
            uint8_t rel = 0;
            f.read((char*)&x, 4);
            f.read((char*)&y, 4);
            f.read((char*)&w, 4);
            f.read((char*)&p2, 1);
            f.read((char*)&fr, 4);
            f.read((char*)&pct, 4);
            if (ver >= 2)
                f.read((char*)&man, 1);
            if (ver >= 3)
                f.read((char*)&rel, 1);
            if (!f)
                break;
            gb->fwMarks.push_back({x, y, (int)w, p2 != 0, fr, pct, man != 0, rel != 0});
        }
        log::info("[GucciBot] Frame-window: loaded {} persisted mark(s) from sidecar",
                  gb->fwMarks.size());
    }

    bool GucciReplaySystem::save(const fs::path& path, bool noOverwrite) {
        if (noOverwrite && fs::exists(path))
            return false;

        auto* gb = GucciEngine::get();
        m_replayName = gb->replayName;

        // GucciBot (2026-11-15): mid-run, Calculate has the inputs moved to
        // test them; the file gets the macro's own timing (unshiftedTiming).
        decltype(m_actionAtom.m_actions) unshifted;
        auto& acfw = ::Bot::get()->frameWindow();
        bool const moved = acfw.running() && (unshifted = m_actionAtom.m_actions, acfw.unshiftedTiming(unshifted));
        auto actions = moved ? std::move(unshifted) : m_actionAtom.m_actions;
        toPlayedOrder(actions, &gb::Action::m_frame, &gb::Action::m_subtick);

        std::vector<GBR6Input> p1, p2;
        for (auto const& a : actions) {
            if (!a.isInput())
                continue;
            GBR6Input inp;
            inp.frame = a.m_frame;
            inp.button = static_cast<uint8_t>(a.m_type);
            inp.pressed = a.m_holding;
            inp.player2 = a.m_player2;
            if (a.m_player2)
                p2.push_back(inp);
            else
                p1.push_back(inp);
        }

        GBR6Header hdr;
        // GucciBot (2026-12-27): the rate the macro starts at, always. It was
        // the rate the game ran at when Save was pressed, but for a macro with
        // TPS changes in it: one recorded at 720 and saved after 240 was typed
        // in for something else said 240, and played at a third of its speed.
        // Macro Tools changes a macro's rate.
        hdr.tps = static_cast<float>(m_initialTPS);
        hdr.name = m_replayName;
        hdr.rngSeed = m_startingSeed;
        // What it was made on: the loaded file's, or this game's once
        // something recorded on top (stampMadeHere). Unknown stays unknown.
        hdr.gdVersion = m_madeOnGd;
        hdr.gbVersion = m_madeWithGb;
        hdr.startKind = m_startKind;
        hdr.startRules = m_startRules;
        hdr.physics = m_physics;
        if (m_recordedFromStartPos)
            hdr.flags |= GBR6_FROM_START_POS;
        hdr.timestamp = std::chrono::duration_cast<std::chrono::seconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
        if (auto* pl = PlayLayer::get()) {
            if (pl->m_level) {
                hdr.levelName = pl->m_level->m_levelName;
                hdr.flags |= GBR6_HAS_LEVELNAME;
            }
        }

        auto f = GBR6File::fromInputs(hdr, p1, p2);

        for (auto const& a : actions) {
            auto t = a.m_type;
            if (t == gb::ActionType::Death || t == gb::ActionType::Restart ||
                t == gb::ActionType::RestartFull) {
                f.deaths.push_back({a.m_frame, static_cast<uint8_t>(t)});
            }
        }
        if (!f.deaths.empty())
            f.header.flags |= GBR6_HAS_DEATHS;

        for (auto const& a : actions) {
            if (!a.isInput() || !(a.m_subtick > 0.0 && a.m_subtick < 1.0))
                continue;
            f.subticks.push_back({a.m_frame,
                                  static_cast<uint8_t>(a.m_type),
                                  a.m_holding,
                                  a.m_player2,
                                  a.m_subtick});
        }
        if (!f.subticks.empty())
            f.header.flags |= GBR6_HAS_SUBTICK;

        // Mid-macro TPS changes (Macro Tools adds them).
        for (auto const& a : actions)
            if (a.m_type == gb::ActionType::TPS && a.m_frame > 0 && std::isfinite(a.m_tps) && a.m_tps > 0.0)
                f.tpsChanges.push_back({a.m_frame, a.m_tps});
        if (!f.tpsChanges.empty())
            f.header.flags |= GBR6_HAS_TPS;

        for (auto const& a : actions)
            if (a.m_type == gb::ActionType::Player && a.m_frame > 0 && a.m_box.valid())
                f.boxes.push_back({a.m_frame, a.m_player2, a.m_box});

        bool const written = f.saveToPath(path);
        if (!written) {
            log::error("[GucciBot] Failed to save to {}", pathToString(path));
        } else {
            if (!f.deaths.empty())
                log::info("[GucciBot] Saved with {} intentional-death marker(s)", f.deaths.size());
            // The file just saved under the name in the name field is the
            // loaded one now: Save writes the theme's extension, which may not
            // be the one loaded (zz.solar loaded, zz.juice saved), and the
            // autosaves, sidecars and highlighted row follow getCurrentPath.
            if (path.parent_path() == gb->getReplayDir() && pathToString(path.stem()) == gb->replayName) {
                m_loadedPath = path;
                m_savedFrom = path;
                m_savedFromLevel = hdr.levelName;
                m_madeSinceSave = false;
            }
        }
        saveFwMarks(path);
        saveAcResults(path);
        savePathSamples(path, m_pathSamples);
        saveTrainerProgress(path, m_trainerBestX);
        saveLearnedStart(path, m_startKind == startkind::Unknown ? m_startLearned.kind : startkind::Unknown, actions);
        // GucciBot (2026-10-23): saved under the name in the name field, the
        // windows in memory are that file's now (see forgetMacroWindows). A
        // save elsewhere (Absense's furthest path) leaves them unattached.
        std::error_code sameEc;
        bool const asLoaded = fs::equivalent(path, getCurrentPath(), sameEc);
        if (gb->fwWindowsForgotten && asLoaded)
            gb->fwWindowsForgotten = false;
        // Saved mid-run under the name in the name field: the run's windows
        // file is that one's now (g_fwRunMacro).
        if (written && asLoaded && ::Bot::get()->frameWindow().running())
            g_fwRunMacro = path;
        return written;
    }

    void GucciReplaySystem::stampMadeHere() {
        m_madeSinceSave = true;
        if (m_madeOnGd != currentGdVersion())
            m_madeOnGd = currentGdVersion();
        if (m_madeWithGb != MOD_VERSION)
            m_madeWithGb = MOD_VERSION;
        m_physics = legacy::on() ? legacy::kPhysics : 0;
    }

    // GucciBot (2026-12-22): GD copies m_freezeStartCamera into m_unk322a in
    // every reset (resetLevelVariables), and that copy decides the camera for
    // the whole attempt.
    void GucciReplaySystem::stampStart() {
        auto* pl = PlayLayer::get();
        m_startKind = !pl ? startkind::Unknown : pl->m_unk322a ? startkind::Held : startkind::Free;
        m_startRules = startkind::kRules;
        m_physics = legacy::on() ? legacy::kPhysics : 0;
        m_startLearned = {};
        m_runStart = startkind::Unknown;
    }

    // GucciBot (2026-12-22): what GD's reset leaves as the last attempt had
    // it and the next one's first ticks read, each 0 on a level that just
    // opened (measured in GD 2.2081's memory, first attempt against later
    // ones):
    //  - the camera's last step, here its jump back to the start: a move
    //    locked to the camera from the first tick carried its objects by it
    //    (988 units in the test) when the camera waits at the start;
    //  - the height of the ceiling on the tick before (m_unkUint17, a float;
    //    the 2.2091 bindings call it m_maxPortalY): a level that starts as a
    //    ship or a swing, or in a dual, had no floor or ceiling for one tick
    //    on the first attempt only, and a press on frame 2 then flew another
    //    path;
    //  - the players' last position, which a flying start's first rotation is
    //    taken from;
    //  - whether the button was down on the tick before, and the height the
    //    last fall began at: Event triggers for letting go (a ship or wave
    //    start) and for how far the icon fell went off at the start of an
    //    attempt whose last one was cut off with the button held, or in the
    //    air, and never on the first;
    //  - the time of the last gravity flip: after an attempt that ended upside
    //    down, GD takes the icon to have flipped just now, and for up to 0.2 s
    //    it survives blocks and slopes that kill it on the first.
    void GucciReplaySystem::forgetLastAttempt(PlayLayer* pl) {
        if (!pl)
            return;
        m_hasLeftovers = false;
        pl->m_gameState.m_cameraStepDiff = cocos2d::CCPoint(0.f, 0.f);
        pl->m_gameState.m_unkUint17 = 0.f;
        for (auto* p : {pl->m_player1, pl->m_player2}) {
            if (!p)
                continue;
            p->m_shipRotation = cocos2d::CCPoint(0.f, 0.f);
            p->m_wasJumpBuffered = false;
            p->m_fallStartY = 0.f;
            p->m_lastFlipTime = 0.0;
        }
    }

    // GucciBot (2026-12-22): what a playback's reset does for a run, for one
    // that's already going. At frame 0 no tick has run yet, so the run is then
    // the one a playback plays. Later on, frames 0 to here weren't recorded,
    // so nothing can replay them anyway.
    void GucciReplaySystem::takeRunningAttempt(PlayLayer* pl) {
        stampStart();
        // This attempt's seed (the reset gave GucciBot's random sources a
        // fresh one in Off), not the old macro's. Its rate too: the
        // pathfinder's macro kept saying the last one's (2026-12-27).
        m_startingSeed = m_startingSeedThisAttempt;
        m_seedsNotMacros = false;
        m_initialTPS = GucciEngine::get()->updater.m_tps;
        m_nextRunTakesRate = false;
        if (!pl || GucciEngine::get()->updater.getFrame() != 0)
            return;
        forgetLastAttempt(pl);
        // Off's reset left GD's variance table and random state alone. The
        // table is the same fill as a playback reset's (hook_playlayer.cpp).
        uint64_t v = m_startingSeed;
        for (auto& x : pl->m_varianceValues) {
            x = (float)(v & 0xFFFF) / 32768.0 - 1.0;
            v = 214013 * v + 2531011;
        }
        seedGdRandom(0);
    }

    // Whether something in the level goes by where the camera is, and so another
    // way on the other kind of start (core/start_kind.hpp) or with the last
    // attempt's camera step in its first tick (forgetLastAttempt). GD (2.2081
    // and 2.2091) asks for the camera's place in these triggers only, looks and
    // sound apart. The two kinds differ in its X, that step has a Y as well.
    // `leftovers`: the attempt began with what the last one left, which can
    // set off an Event trigger too (letting go of the button, a fall).
    static bool goesByStart(PlayLayer* pl, bool leftovers) {
        for (auto* obj : CCArrayExt<GameObject*>(pl->m_objects)) {
            int const id = obj ? obj->m_objectID : 0;
            if (leftovers && id == 3604)
                return true;
            bool const move = id == 901;
            bool const area = id >= 3006 && id <= 3008;  // Move, Rotate, Scale; Fade and Tint are only looks
            bool const follow = id == 3016 || id == 3661;  // Advanced Follow, and the one that retargets it
            if (!move && !area && !follow)
                continue;
            auto* trigger = typeinfo_cast<EffectGameObject*>(obj);
            if (!trigger)
                continue;
            // An area's center: -1 and -2 are the players, from -3 on it's a
            // point of the screen.
            if ((move && (trigger->m_lockToCameraX || trigger->m_lockToCameraY)) ||
                (area && trigger->m_specialTarget <= -3) || (follow && trigger->m_followCPP))
                return true;
        }
        return false;
    }

    // GucciBot (2026-12-22): a level opened in Off, then a macro loaded or
    // Mode set to Play during its first attempt. That attempt kept the random
    // numbers Off had drawn for it, so its Advanced Random triggers, random
    // teleports and shake went their own way, and the macro broke there; from
    // the next reset on it played. They are the macro's from here on, as a
    // playback reset sets them (updateRandomSeedOnReset, hook_playlayer.cpp).
    // What a trigger already did before this can't be taken back.
    void GucciReplaySystem::seedRunningAttempt() {
        m_seedsNotMacros = false;
        auto* pl = PlayLayer::get();
        if (!pl)
            return;
        m_startingSeedThisAttempt = m_startingSeed;
        m_shakeRandomState = m_startingSeed & 0x7FFF;
        m_teleportRandomState = m_startingSeed & 0x7FFF;
        GucciEngine::get()->practiceFix.reseedAdvancedRandom(m_startingSeed);
        uint64_t v = m_startingSeed;
        for (auto& x : pl->m_varianceValues) {
            x = (float)(v & 0xFFFF) / 32768.0 - 1.0;
            v = 214013 * v + 2531011;
        }

        // Its start can't be changed any more, and a macro that says it needs
        // the other kind broke here just the same (core/start_kind.hpp). So
        // did one in a later attempt than the first: Off leaves the last
        // attempt's camera step in it, which the macro's own run never had
        // (forgetLastAttempt), so a move locked to the camera from the first
        // tick had carried its objects somewhere else, or an Event trigger had
        // gone off for the last attempt's fall. While none of the macro
        // has gone by, the attempt is its whole run: the level starts over
        // then, and what comes of it counts for an older macro that doesn't
        // say (noteRunEnd).
        auto* gb = GucciEngine::get();
        auto const& acts = m_actionAtom.m_actions;
        auto const here = pl->m_unk322a ? startkind::Held : startkind::Free;
        auto const wants = startToPlay();
        bool const whole = gb->updater.m_frameOnLastAttempt == 0 && !acts.empty() &&
                           gb->updater.getFrame() < acts.front().m_frame && !pl->m_player1->m_isDead &&
                           !pl->m_player2->m_isDead && !pl->m_hasCompletedLevel;
        // As at a reset (hook_playlayer.cpp): held with leftovers is neither
        // kind, and only a run under the rules, or an older macro's on a held
        // start its playbacks showed, is without them.
        if (whole)
            m_runStart = here == startkind::Held && m_hasLeftovers ? startkind::Unknown : here;
        bool const otherKind = wants != startkind::Unknown && wants != here;
        bool const leftovers = m_hasLeftovers && (m_startRules > 0 || wants == startkind::Held);
        m_restartToPlay = whole && (otherKind || leftovers) && gb->practiceFix.m_savedCheckpoints.empty() &&
                          goesByStart(pl, leftovers);
        log::info("[GucciBot] Playback began at frame {} of a running attempt (start {}, macro {}, learned {}): "
                  "the macro's seed {} is in use from here{}",
                  gb->updater.getFrame(), startkind::word(here), startkind::word(m_startKind),
                  startkind::word(m_startLearned.kind), m_startingSeed,
                  m_restartToPlay ? ". It needs its own start: the level starts over" : "");
    }

    void GucciReplaySystem::restartToPlay() {
        if (!m_restartToPlay)
            return;
        auto* gb = GucciEngine::get();
        auto* pl = PlayLayer::get();
        if (!pl || !gb->isPlaying() || gb->analyzerOwnsRun()) {
            m_restartToPlay = false;
            return;
        }
        if (pl->m_started && !pl->m_isPaused && pl->m_resumeTimer <= 0)
            pl->resetLevel();
    }

    std::string GucciReplaySystem::gdVersionWarning() const {
        return gucci::gdVersionWarning(m_madeOnGd, currentGdVersion());
    }

    void GucciReplaySystem::buildClickIntervals(double tps) {
        m_clickIntervalsSec.clear();
        m_clickBarTps = tps > 0.0 ? tps : 240.0;
        std::unordered_map<int, uint32_t> openPress;
        for (auto const& a : m_actionAtom.m_actions) {
            if (!a.isInput())
                continue;
            int key = (int)a.m_type * 2 + (a.m_player2 ? 1 : 0);
            if (a.m_holding) {
                openPress[key] = a.m_frame;
            } else {
                auto it = openPress.find(key);
                if (it != openPress.end()) {
                    m_clickIntervalsSec.push_back(
                        {it->second / m_clickBarTps, a.m_frame / m_clickBarTps});
                    openPress.erase(it);
                }
            }
        }
        log::info("[GucciBot] Click bar: built {} interval(s) at {} tps",
                  m_clickIntervalsSec.size(),
                  m_clickBarTps);
    }

    void GucciReplaySystem::load(const fs::path& path) {
        if (!fs::exists(path)) {
            log::error("[GucciBot] File not found: {}", pathToString(path));
            return;
        }

        auto* gb = GucciEngine::get();
        // Whatever the last recording dropped isn't this macro's.
        gb->updater.m_droppedTimeFrame = UINT32_MAX;

        char magic[4] = {};
        {
            std::ifstream f(path, std::ios::binary);
            f.read(magic, 4);
        }

        if (std::memcmp(magic, "GBR6", 4) == 0) {
            auto result = GBR6File::loadFromPath(path);
            if (!result) {
                log::error("[GucciBot] Failed to load GBR6: {}", pathToString(path));
                return;
            }
            auto& f = *result;
            // A TPS change on frame 0 is the starting rate: playback never
            // asks for frame 0, so as an action it would never be handed over.
            for (auto const& t : f.tpsChanges)
                if (t.frame == 0)
                    f.header.tps = static_cast<float>(t.tps);
            gb->updater.setTps(f.header.tps);
            m_initialTPS = f.header.tps;
            m_nextRunTakesRate = true;  // a recording over it is a new one
            m_startingSeed = f.header.rngSeed;
            // As an older version may have written it (tools/macro_names.hpp).
            m_replayName = macronames::fromSaved(f.header.name);
            gb->loadedMacroLevelName = f.header.levelName;
            // Shown on the Macro card: a macro recorded from a start position
            // only plays, and measures, from that one. Kept for a re-save.
            m_recordedFromStartPos = f.header.fromStartPos();
            m_madeOnGd = f.header.gdVersion;
            m_madeWithGb = f.header.gbVersion;
            m_startKind = f.header.startKind;
            m_startRules = f.header.startRules;
            m_physics = f.header.physics;
            m_seedsNotMacros = true;  // an attempt already running drew its own
            if (auto const warn = gdVersionWarning(); !warn.empty()) {
                // Never a reason not to play it: a note on the Macro card
                // (gdVersionWarning) and this one notification per load.
                log::warn("[GucciBot] {}", warn);
                geode::queueInMainThread([warn] { ui::warnNotice(warn); });
            }
            gb->startPosWarning = m_recordedFromStartPos
                                      ? "Recorded from a start position: play it, and Calculate it, from that "
                                        "same start position."
                                      : "";
            m_actionAtom.clear();
            m_inputIndex = 0;
            m_loadedPath = path;
            m_savedFrom = path;
            m_savedFromLevel = f.header.levelName;
            m_madeSinceSave = false;
            size_t placedSubticks = 0;
            for (auto const& a : f.inputs(&placedSubticks))
                m_actionAtom.addAction(a.m_frame, a.m_type, a.m_holding, a.m_player2, a.m_subtick);
            for (auto& d : f.deaths)
                m_actionAtom.addAction(d.frame, static_cast<gb::ActionType>(d.type), false, false);
            if (!f.subticks.empty())
                log::info("[GucciBot] Loaded {} sub-tick offset(s) ({} matched an input)",
                          f.subticks.size(), placedSubticks);
            for (auto const& t : f.tpsChanges)
                if (t.frame > 0)
                    m_actionAtom.addTpsChange(t.frame, t.tps);
            if (!f.tpsChanges.empty())
                log::info("[GucciBot] Loaded {} TPS change(s), starting at {} TPS", f.tpsChanges.size(),
                          f.header.tps);
            // One on frame 0 starts with the first tick, like the others there.
            for (auto const& b : f.boxes)
                m_actionAtom.addBox(std::max<uint32_t>(b.frame, 1), b.player2, b.box);
            if (!f.boxes.empty())
                log::info("[GucciBot] Loaded {} change(s) of a player's hitbox", f.boxes.size());
            std::stable_sort(m_actionAtom.m_actions.begin(), m_actionAtom.m_actions.end());
            m_startLearned = {};
            m_runStart = startkind::Unknown;
            if (m_startKind == startkind::Unknown)
                m_startLearned.kind = loadLearnedStart(path, m_actionAtom.m_actions);
            gb->setMode(GucciEngine::Mode::Playing);
            log::info("[GucciBot] Loaded GBR6: {} inputs, {} death marker(s)",
                      m_actionAtom.length(),
                      f.deaths.size());
            loadFwMarks(path);
            loadAcResults(path);
            gb->fwWindowsForgotten = false;
            loadPathSamples(path, m_pathSamples);
            m_trainerBestX = loadTrainerProgress(path);
            buildClickIntervals(gb->updater.m_tps);
            return;
        }

        // Only GBR6 loads here. GucciBot 1.x's old .brrr and other bots'
        // macros are converted to GBR6 first (Saved macros, macro_convert).
        log::error("[GucciBot] Unknown format: {}", pathToString(path));
    }

    void GucciEngine::setMode(Mode m) {
        // Legit only (hacks/legit.hpp): playing and recording are cheats.
        if (m != Mode::Idle && legit::on())
            return;
        if (fwAnalyzing && m != Mode::Playing) {
            cancelAnalysis();
        }
        Mode prev = mode;
        mode = m;
        // An attempt that didn't play the macro all the way through says
        // nothing about its start (noteRunEnd).
        if (m != prev)
            replay.m_runStart = startkind::Unknown;
        // Intentional death is armed only while recording (its key does
        // nothing otherwise) and lasts until the next reset. Left armed when
        // the recording stopped, the next death in plain play took the
        // intentional path (hook_playlayer.cpp, handleResetWithCheckpoints):
        // back to a platformer checkpoint the recording reached. Going idle
        // disarms it, and so does any other switch out of recording: straight
        // to playback, the first playback reset took the intentional path, so
        // the frame counter carried on from the death frame while the level
        // started over and that attempt played its inputs at the wrong
        // frames. Calculate's trip from a recording also switches to playback;
        // it keeps the armed key itself (framewindow.cpp, the trip).
        bool const leavesRecording = prev == Mode::Recording && m != Mode::Recording;
        if ((m == Mode::Idle || leavesRecording) && updater.m_canDie) {
            updater.m_canDie = false;
            updater.m_inputIsDeath = false;
        }
        // Recording or playback starting with something on that breaks it
        // (core/setup_check.hpp): a toast. Queued, since the MCP tools can get
        // here from their own thread.
        if (m != prev && m != Mode::Idle)
            Loader::get()->queueInMainThread([] { setupcheck::toastIfNeeded(); });
        // A recording starting has dropped no game time yet (see
        // GucciUpdater::noteDroppedTime).
        if (m == Mode::Recording && prev != Mode::Recording) {
            updater.m_droppedTimeFrame = UINT32_MAX;
            // GucciBot (2026-12-27): switched on from Off, or with no level
            // open, the macro in memory isn't this recording's, so its rate
            // isn't either. (Calculate's trip from a recording comes back from
            // Play, in the level.)
            if (prev == Mode::Idle || !PlayLayer::get())
                replay.m_nextRunTakesRate = true;
            // Carried on from a macro that plays (the menu's Record, a search
            // started there): the players keep the hitbox it left them with.
            auto const& acfw = ::Bot::get()->frameWindow();
            bool const trip = fwAnalyzing || acfw.running() || acfw.returning();
            if (prev == Mode::Playing && !trip && PlayLayer::get() && !replay.m_actionAtom.empty()) {
                gb::PlayerBox now[2], start[2];
                boxesAt(replay.m_actionAtom, updater.getFrame(), now);
                boxesAt(replay.m_actionAtom, 1, start);
                playerbox::recordingGoesOn(now, start);
            } else {
                playerbox::recordingStarts(prev == Mode::Idle || !PlayLayer::get() || replay.m_actionAtom.empty());
                // An attempt that goes on (back from Calculate's trip, or taken
                // over before the first input) keeps the rules it runs by.
                if (prev != Mode::Playing || !PlayLayer::get())
                    legacy::forMacro(false);
            }
        }
        if (m == Mode::Playing) {
            if (prev != Mode::Playing)
                userTpsSaved = updater.m_tps;
            replay.m_inputIndex = 0;
            gb::PlayerBox boxes[2];
            boxesAt(replay.m_actionAtom, updater.getFrame(), boxes);
            playerbox::playingStarts(boxes);
            legacy::forMacro(replay.m_physics == legacy::kPhysics);
            // Said, not changed: the switch was on already, and it's the
            // player's; or there are no such rules here (a phone, a Mac).
            // Short: a notice is one line, and a 4:3 screen shows about 55
            // letters of it.
            char const* note = nullptr;
            if (replay.m_physics && replay.m_physics != legacy::kPhysics)
                note = "This macro needs a newer GucciBot";
            else if (replay.m_physics && !legacy::on())
                note = "This macro needs the 2.1 physics (Windows only)";
            else if (legacy::on() && !replay.m_physics)
                note = "The 2.1 physics are on, and this macro is for 2.2";
            if (note && prev != m && !fwAnalyzing && !replay.m_actionAtom.empty())
                Loader::get()->queueInMainThread([note] {
                    Notification::create(note, NotificationIcon::Warning, NOTIFICATION_LONG_TIME)->show();
                });
            if (replay.m_seedsNotMacros && !fwAnalyzing)
                replay.seedRunningAttempt();
            // Diagnostic for the "calculated correctly, failed on playback" bug
            // -- confirms what's actually in the atom the instant playback
            // starts, before blaming timing/consumption logic further.
            auto& acts = replay.m_actionAtom.m_actions;
            std::string first5;
            for (size_t i = 0; i < acts.size() && i < 5; ++i)
                first5 += fmt::format("{}({},h={}) ", acts[i].m_frame, (int)acts[i].m_type,
                                      acts[i].m_holding ? 1 : 0);
            log::info("[PLAY-START] {} actions in atom, inputIndex reset to 0, first 5: {}",
                      acts.size(),
                      first5);
        } else {
            if (m == Mode::Idle)
                legacy::forMacro(false);
            if (prev == Mode::Playing && userTpsSaved > 0.0) {
                updater.setTps(userTpsSaved);
                userTpsSaved = 0.0;
            }
            // GucciBot (2026-12-27): nothing in the macro yet: what's recorded
            // from here on is at the rate the game runs at.
            if (m == Mode::Recording && prev != Mode::Recording && replay.m_actionAtom.empty())
                replay.m_initialTPS = updater.m_tps;
        }
    }

    bool GucciEngine::beginResumeRecording() {
        if (!isPlaying() || replay.m_actionAtom.empty())
            return false;
        auto* pl = PlayLayer::get();
        if (!pl)
            return false;

        // At frame `now` the inputs stored on `now` have already been played:
        // playback hands an action over on the tick before its frame (it looks
        // a frame ahead, lookupFrame = frame + 1), and the recording's first
        // input lands on now + 1 (addInputToReplay, getFrame() + 1). So the
        // macro keeps everything up to `now` and loses what comes after, as
        // onReset's checkpoint cut (clipFrom(respawnFrame + 1)) and Absense's
        // start (clipFrom(tick + 1)) do. clipFrom(now) cut the input just
        // played: a press there left the player holding a button the macro no
        // longer pressed, which nothing let go of; a release left the macro
        // holding one, let go of a frame late. The path sample for `now` is
        // where the player is (taken after the tick), so it stays too:
        // without it the next tick's sample left an empty one (all zeros) in
        // its place.
        uint32_t now = updater.getFrame();
        auto& atom = replay.m_actionAtom;
        bool const hadTpsChanges = std::any_of(atom.m_actions.begin(), atom.m_actions.end(),
                                               [](gb::Action const& a) { return a.m_type == gb::ActionType::TPS; });
        atom.clipFrom(now + 1);
        // GucciBot (2026-12-22): a reset hands over the next tick's actions, so
        // after a respawn, a restart or a step back right before a TPS change
        // the game runs at its rate already, and the cut took the change out
        // of the macro. Back to the rate the kept part says: the recording
        // went on at one the macro didn't know, and Save wrote it as the rate
        // the whole macro starts at.
        applyTpsAtIndex(replay, hadTpsChanges);
        // GucciBot (2026-12-27): with no change in the part that's kept, that
        // part ran at the rate the game runs at, which may have been typed over
        // the file's (one another bot's file didn't say). Save writes the
        // macro's own rate now, so it has to be this one.
        if (std::none_of(atom.m_actions.begin(), atom.m_actions.end(),
                         [](gb::Action const& a) { return a.m_type == gb::ActionType::TPS; }))
            replay.m_initialTPS = updater.m_tps;
        replay.m_nextRunTakesRate = false;
        if (replay.m_pathSamples.size() > (size_t)now + 1)
            replay.m_pathSamples.resize((size_t)now + 1);
        // Switched before the macro's first input: none of its clicks is
        // left, and its frame windows would be saved with the new recording
        // (Absense's start does the same).
        if (atom.empty())
            forgetMacroWindows();

        bool held[2][4] = {};
        for (auto const& a : atom.m_actions)
            if (a.isInput())
                held[a.m_player2 ? 1 : 0][(uint8_t)a.m_type] = a.m_holding;

        // The recording goes on at the tick rate the game runs at now, the one
        // the kept part of the macro left it at. Leaving playback, setMode
        // puts back the rate from before playback started (userTpsSaved): in
        // a macro with a TPS change before this frame, what's recorded next
        // would run at a rate the macro doesn't say, and play back at the
        // changed one.
        userTpsSaved = 0.0;
        setMode(Mode::Recording);
        // By the rules it runs by, whatever the file said.
        replay.m_physics = legacy::on() ? legacy::kPhysics : 0;
        // The players keep the hitbox that part left them with (setMode saw to
        // it), GD's own if the macro hadn't begun.
        if (atom.empty())
            playerbox::recordingGoesOn({}, {});

        // GucciBot (2026-12-22): and it says how this run started. That's the
        // macro's own way when the attempt was a playback of it, but one
        // loaded, or switched to Play, in a running attempt is on that
        // attempt's. The file went on saying the macro's, and every playback
        // of it then started the wrong way. An older macro that didn't say
        // does now.
        if (updater.m_frameOnLastAttempt == 0)
            replay.m_startKind = pl->m_unk322a ? startkind::Held : startkind::Free;

        // A lane is a stored flag: in a 2-player level each is released on
        // the side playback plays it on, playerFlipped(flag), which records
        // the release on the same lane (addInputToReplay flips the side back)
        // and lets go of the player that lane moves, platformer or not.
        // handleButton's last argument is "player 1's side". p == 0 took the
        // flag as the side, which under Flip 2-Player Controls let go of the
        // other player and recorded the release on the other player's lane.
        // In a 1-player level the side is the lane's, as before.
        bool const twoPlayer = pl->m_levelSettings && pl->m_levelSettings->m_twoPlayerMode;
        for (int p = 0; p < 2; ++p)
            for (int b = 1; b <= 3; ++b)
                if (held[p][b])
                    pl->handleButton(false, b, !(twoPlayer ? replay.playerFlipped(p == 1) : p == 1));

        log::info(
            "[GucciBot] Resume recording @ frame {} — {} actions kept", now, atom.m_actions.size());
        return true;
    }

    // Record from Off, in a level, with a macro still loaded (one just
    // played, or loaded, and the level restarted). The atom still held that
    // macro, and addInputToReplay drops an input that comes before its last
    // action, so nothing was recorded until a death or restart cleared it.
    // This is a fresh recording, from this frame: in Off nothing of the macro
    // was played, so frames 0 to here came from the player's own run, which
    // nothing recorded. Keeping the macro's part up to here (Play to Record's
    // rule, beginResumeRecording, where that part was played) spliced old
    // clicks onto a run that didn't make them. So the old macro goes, with
    // its frame windows, path samples, seed, starting TPS and start-position
    // mark, as a restart while recording does; at frame 0 that's the whole
    // run. A button the player holds at the switch is recorded as pressed on
    // the first recorded frame, so its release later has a press before it.
    //
    // With nothing loaded this runs too (2026-11-10). It used to go straight
    // to setMode, which kept the seed GucciBot started with (0) or the last
    // macro's, while Off's reset had seeded the Random triggers from a fresh
    // one: the macro saved a seed its run was not played under, and a cold
    // replay picked other groups at Advanced Random triggers.
    bool GucciEngine::beginRecordingFromOff() {
        if (mode != Mode::Idle || legit::on())
            return false;
        auto* pl = PlayLayer::get();
        if (!pl)
            return false;

        uint32_t const now = updater.getFrame();
        auto& rs = replay;
        size_t const before = rs.m_actionAtom.length();
        rs.m_actionAtom.m_actions.clear();
        rs.m_pathSamples.clear();
        rs.clearDispatchOrder();
        forgetMacroWindows();
        rs.m_recordedFromStartPos = pl->m_startPosObject != nullptr;
        rs.stampMadeHere();
        // The Macro card's note was the dropped file's ("Recorded from a
        // start position"), not this recording's.
        startPosWarning.clear();
        rs.takeRunningAttempt(pl);  // its rate too

        setMode(Mode::Recording);
        // This run has its rate (takeRunningAttempt); starting over goes back
        // to it, whatever is typed in between.
        rs.m_nextRunTakesRate = false;
        playerbox::runBeginsHere();

        bool const twoPlayer = pl->m_levelSettings && pl->m_levelSettings->m_twoPlayerMode;
        for (int lane = 0; lane < (twoPlayer ? 2 : 1); ++lane) {
            bool const p2 = lane == 1;
            auto* who = rs.flagMovesPlayer2(pl, p2) ? pl->m_player2 : pl->m_player1;
            if (!who)
                continue;
            for (int b = 1; b <= 3; ++b)
                if ((bool)who->m_holdingButtons[b])
                    // The flag addInputToReplay will give this button's
                    // release: in a 1-player level it stores the side
                    // flipped by Flip 2-Player Controls (playerFlipped), so a
                    // plain p2 put the press on one lane and the release on
                    // the other when the setting was on.
                    rs.m_actionAtom.addAction(
                        now + 1, static_cast<gb::ActionType>(b), true, twoPlayer ? p2 : rs.playerFlipped(false));
        }
        rs.m_inputIndex = rs.m_actionAtom.length();
        log::info("[GucciBot] Record from Off @ frame {} -- fresh recording, {} old actions dropped, "
                  "{} held button(s) recorded",
                  now,
                  before,
                  rs.m_actionAtom.length());
        return true;
    }

    void GucciEngine::setModeFromMenu(Mode m) {
        auto const& acfw = ::Bot::get()->frameWindow();
        bool const runPlaysMacro = fwAnalyzing || acfw.running() || acfw.returning();
        if (m == Mode::Recording && isPlaying() && !runPlaysMacro && beginResumeRecording())
            return;
        // GucciBot (2026-11-16): any other Record from the menu is a fresh
        // recording, not the file the Name box may still name: a Save over
        // that file asks first (tools/save_target.hpp). Carrying on from a
        // macro that plays (above) keeps its file, and saves over it.
        if (m == Mode::Recording && !isRecording() && !runPlaysMacro)
            replay.m_savedFrom.clear();
        if (m == Mode::Recording && !runPlaysMacro && beginRecordingFromOff())
            return;
        // GucciBot (2026-12-27): from Play with nothing loaded, in a level: the
        // run that's going is the recording's, at the rate it runs at
        // (beginResumeRecording does this for a macro that plays).
        if (m == Mode::Recording && isPlaying() && !runPlaysMacro && replay.m_actionAtom.empty() && PlayLayer::get())
            userTpsSaved = 0.0;
        setMode(m);
    }

    void GucciEngine::reloadMacroList() {
        storedMacros.clear();
        storedMacroFiles.clear();
        incompatibleMacros.clear();
        foreignMacros.clear();
        jaMacros.clear();
        giddeyMacros.clear();
        toosiiMacros.clear();
        bamMacros.clear();
        sexyyMacros.clear();
        juiceMacros.clear();
        butlerMacros.clear();
        saweetieMacros.clear();
        maybachMacros.clear();
        romoMacros.clear();
        grizzleyMacros.clear();
        redKingdomMacros.clear();
        lemonadeMacros.clear();
        brrrMacros.clear();
        wakaMacros.clear();
        youngstaMacros.clear();
        knockerzMacros.clear();
        rondoMacros.clear();
        solarMacros.clear();
        jupiterMacros.clear();
        gbotMacros.clear();
        customThemeMacrosByExt.clear();

        // GucciBot (2026-10-23): nothing in here may throw. It runs at launch
        // (from $on_mod(Loaded), where nothing up the stack catches) and from
        // the menu's draw, so one exception crashed GD, at every launch until
        // the file was renamed. The folder calls take an error_code, and each
        // file's names are read once, below.
        auto dir = getReplayDir();
        std::error_code ec;
        if (!fs::exists(dir, ec)) {
            fs::create_directories(dir, ec);
            return;
        }

        auto known = ui::knownMacroExtensions();
        for (fs::directory_iterator walk(dir, ec), end; !ec && walk != end; walk.increment(ec)) {
            auto const& it = *walk;
            std::error_code typeEc;
            if (!it.is_regular_file(typeEc))
                continue;
            // GucciBot (2026-12-22): UTF-8, as every path made from the list's
            // names is (tools/path_text.hpp). path::string() threw here for a
            // name the system code page can't spell (Japanese on an English
            // Windows, any emoji), and the list left that macro out.
            std::string const ext = pathToString(it.path().extension());
            std::string const stem = pathToString(it.path().stem());
            std::string const fileName = pathToString(it.path().filename());
            bool isKnown = std::find(known.begin(), known.end(), ext) != known.end();
            // GucciBot 1.x saved .brrr too, in its old format: that one gets
            // converted, not listed.
            if (isKnown && ext == ".brrr") {
                char magic[4] = {};
                std::ifstream f(it.path(), std::ios::binary);
                f.read(magic, 4);
                if (std::memcmp(magic, "BRR\0", 4) == 0)
                    isKnown = false;
            }
            if (isKnown) {
                storedMacros.push_back(stem);
                storedMacroFiles.emplace_back(stem, ext);
                if (ext == ".ja")
                    jaMacros.insert(stem);
                if (ext == ".giddey")
                    giddeyMacros.insert(stem);
                if (ext == ".toosii")
                    toosiiMacros.insert(stem);
                if (ext == ".bam")
                    bamMacros.insert(stem);
                if (ext == ".sexyy")
                    sexyyMacros.insert(stem);
                if (ext == ".juice")
                    juiceMacros.insert(stem);
                if (ext == ".butler")
                    butlerMacros.insert(stem);
                if (ext == ".saweetie")
                    saweetieMacros.insert(stem);
                if (ext == ".maybach")
                    maybachMacros.insert(stem);
                if (ext == ".romo")
                    romoMacros.insert(stem);
                if (ext == ".grizzley")
                    grizzleyMacros.insert(stem);
                if (ext == ".redkingdom")
                    redKingdomMacros.insert(stem);
                if (ext == ".lemonade")
                    lemonadeMacros.insert(stem);
                if (ext == ".icebrrr")
                    brrrMacros.insert(stem);
                if (ext == ".waka")
                    wakaMacros.insert(stem);
                if (ext == ".youngsta")
                    youngstaMacros.insert(stem);
                if (ext == ".knockerz")
                    knockerzMacros.insert(stem);
                if (ext == ".rondo")
                    rondoMacros.insert(stem);
                if (ext == ".solar")
                    solarMacros.insert(stem);
                if (ext == ".jupiter")
                    jupiterMacros.insert(stem);
                if (ext == ".gbot")
                    gbotMacros.insert(stem);
                if (!ext.empty()) {
                    std::string bare = ext.substr(1);
                    // This isBuiltin list is a SIXTH copy of the same set
                    // (customtheme.cpp's own comment on the class only
                    // names five) -- found while adding Waka/Youngsta/
                    // Knockerz, 2026-09-03. Missing this one specifically
                    // would silently register every macro saved under a
                    // new built-in extension as if it were a user custom
                    // theme instead.
                    bool isBuiltin = ext == ".brrr" || ext == ".toosii" || ext == ".ja" ||
                                     ext == ".giddey" || ext == ".bam" || ext == ".sexyy" ||
                                     ext == ".juice" || ext == ".butler" || ext == ".saweetie" ||
                                     ext == ".maybach" || ext == ".romo" || ext == ".grizzley" ||
                                     ext == ".redkingdom" || ext == ".lemonade" || ext == ".icebrrr" ||
                                     ext == ".waka" || ext == ".youngsta" || ext == ".knockerz" ||
                                     ext == ".rondo" || ext == ".solar" || ext == ".jupiter" || ext == ".gbot";
                    if (!isBuiltin)
                        customThemeMacrosByExt[bare].insert(stem);
                }
            } else if (convert::looksImportable(fileName)) {
                incompatibleMacros.insert(stem);
                foreignMacros.push_back(fileName);
            }
        }
        std::sort(storedMacros.begin(), storedMacros.end());
        std::sort(storedMacroFiles.begin(), storedMacroFiles.end());
        std::sort(foreignMacros.begin(), foreignMacros.end());
    }

    void GucciEngine::applyIntervalAutosave() {
        if (autosaveIntervalSec < 1.0)
            autosaveIntervalSec = 1.0;
        if (replay.m_autosaveJobId == 0) {
            replay.m_autosaveJobId = scheduler.schedule(autosaveIntervalSec, [this] {
                // Not without a name, as at the level's end (hook_playlayer.cpp).
                if (autosaveAtInterval && isRecording() && !replay.m_actionAtom.empty() && !replayName.empty())
                    autosaveMacro();
            });
        } else {
            scheduler.reschedule(replay.m_autosaveJobId, autosaveIntervalSec);
        }
    }

    void GucciEngine::autosaveMacro() {
        auto path = replay.getCurrentPath();
        std::error_code ec;
        bool const exists = fs::exists(path, ec);
        bool const own = !replay.m_savedFrom.empty() && fs::equivalent(path, replay.m_savedFrom, ec);
        if (savetarget::decide(exists, own) == savetarget::Decision::Ask) {
            // A fresh recording, and the Name box still names another macro:
            // an autosave can't ask, so both are kept (Nigel, 2026-11-16).
            std::string const taken = replayName;
            replayName = savetarget::nextFreeName(taken, [this](std::string const& n) {
                return !findMacroFile(n).empty();
            });
            path = getReplayDir() / pathFromUtf8(replayName + ui::macroExtension());
            log::info("[GucciBot] Autosave: \"{}\" is another macro; saved as \"{}\"", taken, replayName);
            Notification::create(
                fmt::format("Autosaved as \"{}\": there's already a macro called \"{}\".", replayName, taken),
                NotificationIcon::Info, 4.f)
                ->show();
        } else if (replayBackupsEnabled) {
            replay.backupExisting(path);
        }
        replay.save(path);
    }

    // Macro Tools. Everything here is file in, file out through
    // tools/macro_ops; the loaded macro is never read or changed.
    fs::path GucciEngine::findMacroFile(const std::string& name, const std::string& ext) const {
        auto dir = getReplayDir();
        std::error_code ec;
        if (!ext.empty()) {
            auto const exact = dir / pathFromUtf8(name + ext);
            return fs::exists(exact, ec) ? exact : fs::path();
        }
        for (auto const& ext : ui::knownMacroExtensions()) {
            auto candidate = dir / pathFromUtf8(name + ext);
            if (fs::exists(candidate, ec))
                return candidate;
        }
        return {};
    }

    // Rename a saved macro and/or give it another theme's extension (Convert
    // to .brrr), its sidecars with it: they are named after the whole file
    // name (replays/sidecars/<name><ext>.path ...). Empty on success, else
    // what went wrong, in words for the menu.
    std::string GucciEngine::moveMacro(const std::string& from, const std::string& toName, const std::string& toExt,
                                       const std::string& fromExt) {
        auto const src = findMacroFile(from, fromExt);
        if (src.empty())
            return fmt::format("\"{}\" isn't in the replays folder any more.", from);
        std::string name = toName;
        auto const notSpace = [](unsigned char c) { return !std::isspace(c); };
        name.erase(name.begin(), std::find_if(name.begin(), name.end(), notSpace));
        name.erase(std::find_if(name.rbegin(), name.rend(), notSpace).base(), name.end());
        if (name.empty())
            return "The name is empty.";
        if (name.find_first_of("\\/:*?\"<>|") != std::string::npos)
            return "A name can't have any of \\ / : * ? \" < > |";
        std::string const srcExt = pathToString(src.extension());
        std::string const ext = toExt.empty() ? srcExt : toExt;
        auto const lower = [](std::string s) {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
            return s;
        };
        // Only the case changing is the same file on Windows and macOS. The
        // folder is asked too: lower() knows plain letters only, and there an
        // accented or a Cyrillic letter is the same as its capital as well.
        std::error_code sameEc;
        bool const sameName = lower(name) == lower(from) ||
                              fs::equivalent(src, src.parent_path() / pathFromUtf8(name + srcExt), sameEc);
        if (name == from && ext == srcExt)
            return "";
        if (!sameName && !findMacroFile(name).empty())
            return fmt::format("There's already a macro called \"{}\".", name);
        auto const dst = src.parent_path() / pathFromUtf8(name + ext);
        std::error_code ec;
        // A case change on Windows or macOS is the same file; anything else
        // already there (the same name under the extension it's converted to)
        // would be replaced by the rename.
        if (fs::exists(dst, ec) && !fs::equivalent(src, dst, ec))
            return fmt::format("{} is already in the folder.", pathToString(dst.filename()));
        // The name field follows the rename only when this row is the loaded
        // file: with zz.juice loaded, renaming the zz.solar row leaves it be.
        std::error_code curEc;
        bool const wasCurrent = replayName == from && fs::equivalent(replay.getCurrentPath(), src, curEc);
        fs::rename(src, dst, ec);
        if (ec)
            return fmt::format("Couldn't rename it: {}", ec.message());
        for (auto const& side : sidefiles::of(src, ui::knownMacroExtensions())) {
            std::error_code ec2;
            fs::rename(side.path, side.path.parent_path() / (dst.filename().native() + side.rest), ec2);
        }
        if (wasCurrent)
            replayName = name;
        if (replay.m_loadedPath == src)
            replay.m_loadedPath = dst;
        if (replay.m_savedFrom == src)
            replay.m_savedFrom = dst;
        log::info("[GucciBot] macro {} -> {}", pathToString(src.filename()), pathToString(dst.filename()));
        reloadMacroList();
        return "";
    }

    // "<stem><suffix>", or with 2, 3... after it when any macro (of any
    // theme's extension) already has that name: the list shows names, not
    // files, so two macros may not share one.
    static std::string freeMacroName(GucciEngine const& gb, std::string const& stem, std::string const& suffix) {
        std::string name = stem + suffix;
        for (int n = 2; !gb.findMacroFile(name).empty(); ++n)
            name = stem + suffix + std::to_string(n);
        return name;
    }

    static GucciEngine::MacroToolResult writeToolResult(GucciEngine& gb,
                                                        macroops::Outcome outcome,
                                                        fs::path const& next_to,
                                                        std::string const& stem,
                                                        std::string const& suffix) {
        GucciEngine::MacroToolResult r;
        r.outcome = std::move(outcome);
        if (!r.outcome.ok)
            return r;
        std::string const name = freeMacroName(gb, stem, suffix);
        auto& m = r.outcome.macro;
        m.header.name = name;
        m.header.timestamp =
            std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
                .count();
        std::string err;
        auto const dst = next_to.parent_path() / pathFromUtf8(name + pathToString(next_to.extension()));
        if (!macroops::save(m, dst, &err)) {
            r.outcome.ok = false;
            r.outcome.message = err;
            return r;
        }
        r.savedAs = name;
        gb.reloadMacroList();
        return r;
    }

    GucciEngine::MacroToolResult GucciEngine::saveMacroNextTo(macroops::Macro const& m, fs::path const& next_to,
                                                              std::string const& stem, std::string const& suffix) {
        macroops::Outcome outcome;
        outcome.ok = true;
        outcome.macro = m;
        return writeToolResult(*this, std::move(outcome), next_to, stem, suffix);
    }

    GucciEngine::MacroToolResult GucciEngine::trimMacro(const std::string& name, int startTick, int endTick,
                                                        bool rebase, const std::string& ext) {
        MacroToolResult r;
        if (startTick < 0 || endTick < startTick) {
            r.outcome.message = "The end frame is before the start frame.";
            return r;
        }
        auto path = findMacroFile(name, ext);
        std::string err;
        auto m = path.empty() ? std::nullopt : macroops::load(path, &err);
        if (!m) {
            r.outcome.message = path.empty() ? "There's no macro called '" + name + "'." : err;
            return r;
        }
        r = writeToolResult(*this, macroops::trim(*m, (uint32_t)startTick, (uint32_t)endTick, rebase), path, name,
                            "_trim");
        if (r.outcome.ok)
            log::info("[GucciBot] Trimmed '{}' [{}..{}]{} -> '{}'", name, startTick, endTick,
                      rebase ? " rebased" : "", r.savedAs);
        return r;
    }

    GucciEngine::MacroToolResult GucciEngine::mergeMacros(const std::string& a, const std::string& b,
                                                          int gapTicks, const std::string& extA,
                                                          const std::string& extB, int joinAt) {
        MacroToolResult r;
        auto pa = findMacroFile(a, extA);
        auto pb = findMacroFile(b, extB);
        std::string err;
        auto ma = pa.empty() ? std::nullopt : macroops::load(pa, &err);
        if (!ma) {
            r.outcome.message = "Macro A: " + (pa.empty() ? "there's no macro called '" + a + "'." : err);
            return r;
        }
        auto mb = pb.empty() ? std::nullopt : macroops::load(pb, &err);
        if (!mb) {
            r.outcome.message = "Macro B: " + (pb.empty() ? "there's no macro called '" + b + "'." : err);
            return r;
        }
        r = writeToolResult(*this,
                            joinAt >= 0 ? macroops::join(*ma, *mb, (uint32_t)joinAt)
                                        : macroops::merge(*ma, *mb, (uint32_t)std::max(0, gapTicks)),
                            pa, a, "_merged");
        if (r.outcome.ok && joinAt >= 0)
            log::info("[GucciBot] Joined '{}' + '{}' (at {}) -> '{}'", a, b, joinAt, r.savedAs);
        else if (r.outcome.ok)
            log::info("[GucciBot] Merged '{}' + '{}' (gap {}) -> '{}'", a, b, gapTicks, r.savedAs);
        return r;
    }

    GucciEngine::MacroDiffResult GucciEngine::diffMacros(const std::string& a, const std::string& b,
                                                         int moveWindow, const std::string& extA,
                                                         const std::string& extB) {
        MacroDiffResult r;
        auto pa = findMacroFile(a, extA);
        auto pb = findMacroFile(b, extB);
        std::string err;
        auto ma = pa.empty() ? std::nullopt : macroops::load(pa, &err);
        if (!ma) {
            r.error = "Macro A: " + (pa.empty() ? "there's no macro called '" + a + "'." : err);
            return r;
        }
        auto mb = pb.empty() ? std::nullopt : macroops::load(pb, &err);
        if (!mb) {
            r.error = "Macro B: " + (pb.empty() ? "there's no macro called '" + b + "'." : err);
            return r;
        }
        r.diff = macroops::diff(*ma, *mb, (uint32_t)std::max(0, moveWindow));
        r.ok = true;
        return r;
    }

    bool GucciEngine::runGoing() const {
        auto* pl = PlayLayer::get();
        auto* editor = LevelEditorLayer::get();
        return pl ? !pl->m_hasCompletedLevel && (!pl->m_playerDied || pl->m_isPracticeMode || pl->m_isPlatformer)
                  : editor && editor->m_playbackMode == PlaybackMode::Playing;
    }

    void GucciEngine::recordTpsChange(double tps) {
        if (!isRecording()) {
            log::warn("[GucciBot] recordTpsChange: not recording, ignored");
            return;
        }
        // GucciBot (2026-12-27): typed while nothing of a run is going, it's
        // the next run's. As a change at the end of the old one it was cleared
        // with it, and the game went back to the rate before.
        if (!runGoing()) {
            replay.m_nextRunTakesRate = true;
            log::info("[GucciBot] TPS set to {} with no run going: the next recording starts at it", tps);
            return;
        }
        // Typed before the run's first tick, it's the rate the run starts at.
        if (updater.getFrame() == 0) {
            replay.m_initialTPS = updater.m_tps;
            log::info("[GucciBot] This recording starts at {} TPS", updater.m_tps);
            return;
        }
        // At frame + 1, like an input: playback looks actions up one frame
        // ahead, so the change lands on the tick it was typed before.
        uint32_t const at = updater.getFrame() + 1;
        replay.m_actionAtom.addTpsChange(at, tps);
        log::info("[GucciBot] Recorded TPS change to {} at frame {}", tps, at);
    }

    namespace {

        struct GdrJsonInput {
            long long frame = 0;
            int button = 1;
            bool player2 = false;
            bool down = false;
        };

        static bool
        gdrJsonExtract(const std::string& text, double& framerate, std::vector<GdrJsonInput>& out) {
            {
                auto p = text.find("\"framerate\"");
                if (p != std::string::npos) {
                    p = text.find(':', p);
                    if (p != std::string::npos) {
                        try {
                            double fr = std::stod(text.substr(p + 1, 32));
                            if (fr > 0)
                                framerate = fr;
                        } catch (...) {
                        }
                    }
                }
            }
            auto ip = text.find("\"inputs\"");
            if (ip == std::string::npos)
                return false;
            auto arrStart = text.find('[', ip);
            if (arrStart == std::string::npos)
                return false;

            size_t i = arrStart + 1;
            int depth = 1;
            while (i < text.size() && depth > 0) {
                char c = text[i];
                if (c == '[') {
                    depth++;
                    i++;
                    continue;
                }
                if (c == ']') {
                    depth--;
                    i++;
                    continue;
                }
                if (c == '{') {
                    size_t j = i + 1;
                    int od = 1;
                    while (j < text.size() && od > 0) {
                        if (text[j] == '{')
                            od++;
                        else if (text[j] == '}')
                            od--;
                        j++;
                    }
                    std::string obj = text.substr(i, j - i);
                    auto num = [&](const char* k, double& val) -> bool {
                        auto p = obj.find(std::string("\"") + k + "\"");
                        if (p == std::string::npos)
                            return false;
                        p = obj.find(':', p);
                        if (p == std::string::npos)
                            return false;
                        try {
                            val = std::stod(obj.substr(p + 1, 32));
                        } catch (...) {
                            return false;
                        }
                        return true;
                    };
                    auto boolean = [&](const char* k, bool& val) -> bool {
                        auto p = obj.find(std::string("\"") + k + "\"");
                        if (p == std::string::npos)
                            return false;
                        p = obj.find(':', p);
                        if (p == std::string::npos)
                            return false;
                        auto rest = obj.substr(p + 1, 8);
                        if (rest.find("true") != std::string::npos) {
                            val = true;
                            return true;
                        }
                        if (rest.find("false") != std::string::npos) {
                            val = false;
                            return true;
                        }
                        try {
                            val = std::stod(rest) != 0.0;
                        } catch (...) {
                            return false;
                        }
                        return true;
                    };
                    GdrJsonInput in;
                    double v = 0;
                    bool bv = false;
                    if (num("frame", v))
                        in.frame = static_cast<long long>(v);
                    if (num("btn", v) || num("button", v))
                        in.button = static_cast<int>(v);
                    if (boolean("2p", bv) || boolean("player2", bv))
                        in.player2 = bv;
                    if (boolean("down", bv) || boolean("hold", bv) || boolean("holding", bv))
                        in.down = bv;
                    out.push_back(in);
                    i = j;
                    continue;
                }
                i++;
            }
            return !out.empty();
        }

        namespace gdrmsgpack {

            static constexpr size_t kMaxDepth = 64;

            static bool skipValue(const std::vector<uint8_t>& b, size_t& i, size_t depth = 0);

            static bool skipN(const std::vector<uint8_t>& b, size_t& i, size_t n) {
                if (i + n > b.size())
                    return false;
                i += n;
                return true;
            }
            static bool skipContainer(
                const std::vector<uint8_t>& b, size_t& i, size_t count, bool isMap, size_t depth) {
                if (depth > kMaxDepth)
                    return false;
                size_t n = isMap ? count * 2 : count;
                for (size_t k = 0; k < n; k++)
                    if (!skipValue(b, i, depth + 1))
                        return false;
                return true;
            }
            static bool skipValue(const std::vector<uint8_t>& b, size_t& i, size_t depth) {
                if (depth > kMaxDepth)
                    return false;
                if (i >= b.size())
                    return false;
                uint8_t t = b[i++];
                if (t <= 0x7f)
                    return true;
                if (t >= 0xe0)
                    return true;
                if (t >= 0x80 && t <= 0x8f)
                    return skipContainer(b, i, t & 0x0f, true, depth + 1);
                if (t >= 0x90 && t <= 0x9f)
                    return skipContainer(b, i, t & 0x0f, false, depth + 1);
                if (t >= 0xa0 && t <= 0xbf)
                    return skipN(b, i, t & 0x1f);
                switch (t) {
                case 0xc0:
                case 0xc2:
                case 0xc3:
                    return true;
                case 0xc4: {
                    if (i >= b.size())
                        return false;
                    uint8_t n = b[i++];
                    return skipN(b, i, n);
                }
                case 0xc5: {
                    if (i + 2 > b.size())
                        return false;
                    uint16_t n = (uint16_t)((b[i] << 8) | b[i + 1]);
                    i += 2;
                    return skipN(b, i, n);
                }
                case 0xc6: {
                    if (i + 4 > b.size())
                        return false;
                    uint32_t n = ((uint32_t)b[i] << 24) | ((uint32_t)b[i + 1] << 16) |
                                 ((uint32_t)b[i + 2] << 8) | b[i + 3];
                    i += 4;
                    return skipN(b, i, n);
                }
                case 0xca:
                    return skipN(b, i, 4);
                case 0xcb:
                    return skipN(b, i, 8);
                case 0xcc:
                    return skipN(b, i, 1);
                case 0xcd:
                    return skipN(b, i, 2);
                case 0xce:
                    return skipN(b, i, 4);
                case 0xcf:
                    return skipN(b, i, 8);
                case 0xd0:
                    return skipN(b, i, 1);
                case 0xd1:
                    return skipN(b, i, 2);
                case 0xd2:
                    return skipN(b, i, 4);
                case 0xd3:
                    return skipN(b, i, 8);
                case 0xd9: {
                    if (i >= b.size())
                        return false;
                    uint8_t n = b[i++];
                    return skipN(b, i, n);
                }
                case 0xda: {
                    if (i + 2 > b.size())
                        return false;
                    uint16_t n = (uint16_t)((b[i] << 8) | b[i + 1]);
                    i += 2;
                    return skipN(b, i, n);
                }
                case 0xdb: {
                    if (i + 4 > b.size())
                        return false;
                    uint32_t n = ((uint32_t)b[i] << 24) | ((uint32_t)b[i + 1] << 16) |
                                 ((uint32_t)b[i + 2] << 8) | b[i + 3];
                    i += 4;
                    return skipN(b, i, n);
                }
                case 0xdc: {
                    if (i + 2 > b.size())
                        return false;
                    uint16_t n = (uint16_t)((b[i] << 8) | b[i + 1]);
                    i += 2;
                    return skipContainer(b, i, n, false, depth + 1);
                }
                case 0xdd: {
                    if (i + 4 > b.size())
                        return false;
                    uint32_t n = ((uint32_t)b[i] << 24) | ((uint32_t)b[i + 1] << 16) |
                                 ((uint32_t)b[i + 2] << 8) | b[i + 3];
                    i += 4;
                    return skipContainer(b, i, n, false, depth + 1);
                }
                case 0xde: {
                    if (i + 2 > b.size())
                        return false;
                    uint16_t n = (uint16_t)((b[i] << 8) | b[i + 1]);
                    i += 2;
                    return skipContainer(b, i, n, true, depth + 1);
                }
                case 0xdf: {
                    if (i + 4 > b.size())
                        return false;
                    uint32_t n = ((uint32_t)b[i] << 24) | ((uint32_t)b[i + 1] << 16) |
                                 ((uint32_t)b[i + 2] << 8) | b[i + 3];
                    i += 4;
                    return skipContainer(b, i, n, true, depth + 1);
                }
                default:
                    return false;
                }
            }

            struct Header {
                size_t count = SIZE_MAX;
                bool isMap = false;
            };
            static Header readContainerHeader(const std::vector<uint8_t>& b, size_t& i) {
                Header h;
                if (i >= b.size())
                    return h;
                uint8_t t = b[i];
                if (t >= 0x80 && t <= 0x8f) {
                    h.count = t & 0x0f;
                    h.isMap = true;
                    i++;
                    return h;
                }
                if (t >= 0x90 && t <= 0x9f) {
                    h.count = t & 0x0f;
                    h.isMap = false;
                    i++;
                    return h;
                }
                if (t == 0xdc) {
                    if (i + 3 > b.size())
                        return h;
                    h.count = (size_t)((b[i + 1] << 8) | b[i + 2]);
                    h.isMap = false;
                    i += 3;
                    return h;
                }
                if (t == 0xdd) {
                    if (i + 5 > b.size())
                        return h;
                    h.count = (size_t)(((uint32_t)b[i + 1] << 24) | ((uint32_t)b[i + 2] << 16) |
                                       ((uint32_t)b[i + 3] << 8) | b[i + 4]);
                    h.isMap = false;
                    i += 5;
                    return h;
                }
                if (t == 0xde) {
                    if (i + 3 > b.size())
                        return h;
                    h.count = (size_t)((b[i + 1] << 8) | b[i + 2]);
                    h.isMap = true;
                    i += 3;
                    return h;
                }
                if (t == 0xdf) {
                    if (i + 5 > b.size())
                        return h;
                    h.count = (size_t)(((uint32_t)b[i + 1] << 24) | ((uint32_t)b[i + 2] << 16) |
                                       ((uint32_t)b[i + 3] << 8) | b[i + 4]);
                    h.isMap = true;
                    i += 5;
                    return h;
                }
                return h;
            }

            static bool readString(const std::vector<uint8_t>& b, size_t& i, std::string& out) {
                if (i >= b.size())
                    return false;
                uint8_t t = b[i];
                size_t len;
                if (t >= 0xa0 && t <= 0xbf) {
                    len = t & 0x1f;
                    i++;
                } else if (t == 0xd9) {
                    if (i + 2 > b.size())
                        return false;
                    len = b[i + 1];
                    i += 2;
                } else if (t == 0xda) {
                    if (i + 3 > b.size())
                        return false;
                    len = (size_t)((b[i + 1] << 8) | b[i + 2]);
                    i += 3;
                } else if (t == 0xdb) {
                    if (i + 5 > b.size())
                        return false;
                    len = (size_t)(((uint32_t)b[i + 1] << 24) | ((uint32_t)b[i + 2] << 16) |
                                   ((uint32_t)b[i + 3] << 8) | b[i + 4]);
                    i += 5;
                } else
                    return false;
                if (i + len > b.size())
                    return false;
                out.assign((const char*)&b[i], len);
                i += len;
                return true;
            }

            static bool readNumber(const std::vector<uint8_t>& b, size_t& i, double& out) {
                if (i >= b.size())
                    return false;
                uint8_t t = b[i];
                if (t <= 0x7f) {
                    out = t;
                    i++;
                    return true;
                }
                if (t >= 0xe0) {
                    out = (double)(int8_t)t;
                    i++;
                    return true;
                }
                switch (t) {
                case 0xcc:
                    if (i + 2 > b.size())
                        return false;
                    out = b[i + 1];
                    i += 2;
                    return true;
                case 0xcd:
                    if (i + 3 > b.size())
                        return false;
                    out = (double)((b[i + 1] << 8) | b[i + 2]);
                    i += 3;
                    return true;
                case 0xce:
                    if (i + 5 > b.size())
                        return false;
                    out = (double)(((uint32_t)b[i + 1] << 24) | ((uint32_t)b[i + 2] << 16) |
                                   ((uint32_t)b[i + 3] << 8) | b[i + 4]);
                    i += 5;
                    return true;
                case 0xcf: {
                    if (i + 9 > b.size())
                        return false;
                    uint64_t v = 0;
                    for (int k = 0; k < 8; k++)
                        v = (v << 8) | b[i + 1 + k];
                    out = (double)v;
                    i += 9;
                    return true;
                }
                case 0xd0:
                    if (i + 2 > b.size())
                        return false;
                    out = (double)(int8_t)b[i + 1];
                    i += 2;
                    return true;
                case 0xd1:
                    if (i + 3 > b.size())
                        return false;
                    out = (double)(int16_t)((b[i + 1] << 8) | b[i + 2]);
                    i += 3;
                    return true;
                case 0xd2:
                    if (i + 5 > b.size())
                        return false;
                    out =
                        (double)(int32_t)(((uint32_t)b[i + 1] << 24) | ((uint32_t)b[i + 2] << 16) |
                                          ((uint32_t)b[i + 3] << 8) | b[i + 4]);
                    i += 5;
                    return true;
                case 0xd3: {
                    if (i + 9 > b.size())
                        return false;
                    uint64_t v = 0;
                    for (int k = 0; k < 8; k++)
                        v = (v << 8) | b[i + 1 + k];
                    out = (double)(int64_t)v;
                    i += 9;
                    return true;
                }
                case 0xca: {
                    if (i + 5 > b.size())
                        return false;
                    uint32_t u = ((uint32_t)b[i + 1] << 24) | ((uint32_t)b[i + 2] << 16) |
                                 ((uint32_t)b[i + 3] << 8) | b[i + 4];
                    float f;
                    std::memcpy(&f, &u, 4);
                    out = f;
                    i += 5;
                    return true;
                }
                case 0xcb: {
                    if (i + 9 > b.size())
                        return false;
                    uint64_t u = 0;
                    for (int k = 0; k < 8; k++)
                        u = (u << 8) | b[i + 1 + k];
                    double d;
                    std::memcpy(&d, &u, 8);
                    out = d;
                    i += 9;
                    return true;
                }
                default:
                    return false;
                }
            }

            static bool readBool(const std::vector<uint8_t>& b, size_t& i, bool& out) {
                if (i >= b.size())
                    return false;
                if (b[i] == 0xc2) {
                    out = false;
                    i++;
                    return true;
                }
                if (b[i] == 0xc3) {
                    out = true;
                    i++;
                    return true;
                }
                double n;
                size_t save = i;
                if (readNumber(b, i, n)) {
                    out = n != 0.0;
                    return true;
                }
                i = save;
                return false;
            }

        } // namespace gdrmsgpack

        static bool gdrBinaryExtract(const std::vector<uint8_t>& bytes,
                                     double& framerate,
                                     std::vector<GdrJsonInput>& out) {
            using namespace gdrmsgpack;
            size_t i = 0;
            auto top = readContainerHeader(bytes, i);
            if (top.count == SIZE_MAX || !top.isMap)
                return false;

            for (size_t k = 0; k < top.count; k++) {
                std::string key;
                if (!readString(bytes, i, key))
                    return false;

                if (key == "inputs") {
                    auto arr = readContainerHeader(bytes, i);
                    if (arr.count == SIZE_MAX || arr.isMap)
                        return false;
                    for (size_t e = 0; e < arr.count; e++) {
                        auto obj = readContainerHeader(bytes, i);
                        if (obj.count == SIZE_MAX || !obj.isMap)
                            return false;
                        GdrJsonInput in;
                        for (size_t f = 0; f < obj.count; f++) {
                            std::string fk;
                            if (!readString(bytes, i, fk))
                                return false;
                            if (fk == "frame") {
                                double v;
                                if (readNumber(bytes, i, v))
                                    in.frame = (long long)v;
                                else
                                    return false;
                            } else if (fk == "btn" || fk == "button") {
                                double v;
                                if (readNumber(bytes, i, v))
                                    in.button = (int)v;
                                else
                                    return false;
                            } else if (fk == "2p" || fk == "player2") {
                                bool v;
                                if (readBool(bytes, i, v))
                                    in.player2 = v;
                                else
                                    return false;
                            } else if (fk == "down" || fk == "hold" || fk == "holding") {
                                bool v;
                                if (readBool(bytes, i, v))
                                    in.down = v;
                                else
                                    return false;
                            } else {
                                if (!skipValue(bytes, i))
                                    return false;
                            }
                        }
                        out.push_back(in);
                    }
                } else if (key == "framerate" || key == "fps") {
                    double v;
                    size_t save = i;
                    if (readNumber(bytes, i, v)) {
                        if (v > 0)
                            framerate = v;
                    } else {
                        i = save;
                        if (!skipValue(bytes, i))
                            return false;
                    }
                } else {
                    if (!skipValue(bytes, i))
                        return false;
                }
            }
            return !out.empty();
        }

    } // namespace

    // ---- The JMF trainer's macro
    //
    // It ships as resources/jupiter_my_favourite.gdr and is read straight from
    // there with the GDR readers above: the trainer only needs its click/hold
    // windows. It used to be converted into a hidden legacy macro first, but
    // that writer left with the ToastyReplay code in build -bz, so the
    // conversion produced nothing and the JMF trainer came up empty.
    //
    // A .gdr carries inputs only, no positions, so the macro ghost's path is
    // kept in a sidecar of its own, named after this (never written) file in
    // the jupiter folder. The JMF page fills it from a played macro's path
    // (setJupiterMacroPath).
    static fs::path jupiterMacroAnchor() {
        return gucci::stdPath(Mod::get()->getSaveDir()) / "jupiter" / "jupiter_my_favourite.gdr";
    }

    static void loadBundledJupiterMacro(GucciEngine::TrainerMacroData& out) {
        out = {};
        auto const bundled = gucci::stdPath(Mod::get()->getResourcesDir()) / "jupiter_my_favourite.gdr";
        std::ifstream f(bundled, std::ios::binary | std::ios::ate);
        if (!f)
            return;
        auto const sz = static_cast<size_t>(f.tellg());
        f.seekg(0);
        std::vector<uint8_t> bytes(sz);
        if (sz)
            f.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(sz));
        f.close();

        double tps = 240.0;
        std::vector<GdrJsonInput> inputs;
        if (!gdrBinaryExtract(bytes, tps, inputs)) {
            inputs.clear();
            tps = 240.0;
            gdrJsonExtract(std::string(bytes.begin(), bytes.end()), tps, inputs);
        }
        if (tps <= 0.0)
            tps = 240.0;

        // Press and release pair up per button and player, as the GBR6 path
        // in loadTrainerMacroData does. A release with no press before it
        // (the file opens with one at frame 1) has no window and is skipped.
        std::unordered_map<int, long long> openPress;
        for (auto const& in : inputs) {
            int const key = in.button * 2 + (in.player2 ? 1 : 0);
            if (in.down) {
                openPress[key] = in.frame;
            } else if (auto it = openPress.find(key); it != openPress.end()) {
                out.clickIntervalsSec.push_back({(double)it->second / tps, (double)in.frame / tps});
                openPress.erase(it);
            }
        }
        out.clickBarTps = tps;
        loadPathSamples(jupiterMacroAnchor(), out.pathSamples);
        out.loaded = !out.clickIntervalsSec.empty();
        log::info("[GucciBot] Jupiter macro: {} click interval(s) at {} TPS, {} path sample(s)",
                  out.clickIntervalsSec.size(),
                  tps,
                  out.pathSamples.size());
    }

    void GucciEngine::setJupiterMacroPath(std::vector<MacroPathSample> const& samples) {
        jupiterMacro.pathSamples = samples;
        savePathSamples(jupiterMacroAnchor(), samples);
    }

    // Every preset field in one place, so saving, reading from disk and loading
    // can't drift apart again. They had: a preset captured 16 settings, wrote 8
    // to disk (lockDeltaMode among them, never captured, so always 0) and read
    // 5 back at launch, and loading set maintain gravity to false instead of
    // the preset's value and left 6 captured settings out.
    static BotSettingsPreset capturePreset(GucciEngine& e, std::string const& name) {
        BotSettingsPreset p;
        p.name = name;
        // Legit only's forced-off values are captured as the user left them.
        p.tps = legit::kept(e.updater.m_tps);
        p.speedhack = legit::kept(e.updater.m_speedhack);
        p.lockDelta = e.updater.m_lockDelta;
        p.lockDeltaMode = static_cast<int>(e.updater.m_lockDeltaMode);
        p.backwardsStepping = e.updater.m_backwardsStepping;
        p.maxBackstepFrames = e.updater.m_maxBackstepFrames;
        p.ssbFix = e.updater.m_ssbFix;
        p.extrapolateFrames = e.updater.m_extrapolateFrames;
        p.preventDeath = legit::kept(e.updater.m_preventDeath);
        p.autoFlipOnDeath = e.updater.m_autoFlipOnDeath;
        p.maintainGravity = e.replay.m_maintainGravity;
        p.mirrorInputs = e.replay.m_mirrorInputs;
        p.noclip = legit::kept(e.noclipEnabled);
        p.autosaveInterval = e.autosaveIntervalSec;
        p.autosaveAtInterval = e.autosaveAtInterval;
        p.autosaveAtLevelEnd = e.autosaveAtLevelEnd;
        return p;
    }

    // Version 2 files hold every field. Older ones hold a few, and their
    // lockDeltaMode was never captured (always 0), so it is ignored there.
    static matjson::Value presetToJson(BotSettingsPreset const& p) {
        return matjson::makeObject({
            {"version", 2},
            {"name", p.name},
            {"tps", p.tps},
            {"speedhack", p.speedhack},
            {"lockDelta", p.lockDelta},
            {"lockDeltaMode", p.lockDeltaMode},
            {"backwardsStepping", p.backwardsStepping},
            {"maxBackstepFrames", static_cast<int>(p.maxBackstepFrames)},
            {"ssbFix", p.ssbFix},
            {"extrapolateFrames", p.extrapolateFrames},
            {"preventDeath", p.preventDeath},
            {"autoFlipOnDeath", p.autoFlipOnDeath},
            {"maintainGravity", p.maintainGravity},
            {"mirrorInputs", p.mirrorInputs},
            {"noclip", p.noclip},
            {"autosaveInterval", p.autosaveInterval},
            {"autosaveAtInterval", p.autosaveAtInterval},
            {"autosaveAtLevelEnd", p.autosaveAtLevelEnd},
        });
    }

    // Fields the file lacks keep what `p` already holds.
    static void presetFromJson(matjson::Value const& v, BotSettingsPreset& p) {
        auto number = [&](const char* key, double& out) {
            if (auto n = v[key].asDouble())
                out = n.unwrap();
        };
        auto flag = [&](const char* key, bool& out) {
            if (auto b = v[key].asBool())
                out = b.unwrap();
        };
        number("tps", p.tps);
        number("speedhack", p.speedhack);
        flag("lockDelta", p.lockDelta);
        if (v["version"].asInt().unwrapOr(1) >= 2) {
            double mode = p.lockDeltaMode;
            number("lockDeltaMode", mode);
            p.lockDeltaMode = std::clamp(static_cast<int>(mode), 0, 1);
        }
        flag("backwardsStepping", p.backwardsStepping);
        double frames = p.maxBackstepFrames;
        number("maxBackstepFrames", frames);
        p.maxBackstepFrames = static_cast<uint32_t>(std::clamp(frames, 1.0, 100000.0));
        flag("ssbFix", p.ssbFix);
        flag("extrapolateFrames", p.extrapolateFrames);
        flag("preventDeath", p.preventDeath);
        flag("autoFlipOnDeath", p.autoFlipOnDeath);
        flag("maintainGravity", p.maintainGravity);
        flag("mirrorInputs", p.mirrorInputs);
        flag("noclip", p.noclip);
        number("autosaveInterval", p.autosaveInterval);
        flag("autosaveAtInterval", p.autosaveAtInterval);
        flag("autosaveAtLevelEnd", p.autosaveAtLevelEnd);
    }

    // The file first, and the list only once it's written. A preset whose
    // file couldn't be written went into the list anyway and was gone after
    // a restart: a name with \ / * ? " < > | in it, or a ':', which Windows
    // takes as a hidden stream of another file (written, but never found
    // again). The same characters the render presets refuse.
    bool GucciEngine::saveBotSettingsPreset(const std::string& name) {
        if (name.empty() || name.find_first_of("\\/:*?\"<>|") != std::string::npos) {
            log::warn("[GucciBot] Couldn't save preset \"{}\": a file can't have that name", name);
            return false;
        }
        BotSettingsPreset p = capturePreset(*this, name);
        auto dir = getPresetsDir();
        std::error_code ec;
        fs::create_directories(dir, ec);
        std::ofstream f(presetfiles::fileOf(dir, name));
        f << presetToJson(p).dump();
        f.close();
        if (!f) {
            log::warn("[GucciBot] Couldn't save preset \"{}\"", name);
            return false;
        }

        auto it = std::find_if(settingsPresets.begin(), settingsPresets.end(), [&](auto& x) {
            return x.name == name;
        });
        if (it != settingsPresets.end())
            *it = p;
        else
            settingsPresets.push_back(p);
        return true;
    }

    bool GucciEngine::loadBotSettingsPreset(const std::string& name) {
        auto it = std::find_if(settingsPresets.begin(), settingsPresets.end(), [&](auto& x) {
            return x.name == name;
        });
        if (it == settingsPresets.end())
            return false;
        auto const& p = *it;
        bool const newRate = p.tps != updater.m_tps;
        updater.setTps(p.tps);
        // GucciBot (2026-12-27): while recording, as if typed (the Tick rate row).
        if (newRate && isRecording())
            recordTpsChange(p.tps);
        updater.m_speedhack = p.speedhack;
        updater.m_lockDelta = p.lockDelta;
        updater.m_lockDeltaMode = GucciUpdater::LockDeltaMode::Accuracy;  // Accuracy only, whatever the preset saved
        updater.m_backwardsStepping = p.backwardsStepping;
        updater.m_maxBackstepFrames = p.maxBackstepFrames;
        updater.m_ssbFix = p.ssbFix;
        updater.m_extrapolateFrames = p.extrapolateFrames;
        updater.m_preventDeath = p.preventDeath;
        updater.m_autoFlipOnDeath = p.autoFlipOnDeath;
        replay.m_maintainGravity = p.maintainGravity;
        replay.m_mirrorInputs = p.mirrorInputs;
        noclipEnabled = p.noclip;
        autosaveIntervalSec = p.autosaveInterval;
        autosaveAtInterval = p.autosaveAtInterval;
        autosaveAtLevelEnd = p.autosaveAtLevelEnd;
        applyIntervalAutosave();

        // Saved under the keys loadEngineSettings reads, so a loaded preset is
        // still in force after a restart; it used to last only until then.
        auto* mod = Mod::get();
        mod->setSavedValue<float>("eng_tick_rate", static_cast<float>(updater.m_tps));
        mod->setSavedValue<float>("eng_speed", static_cast<float>(p.speedhack));
        mod->setSavedValue<bool>("feat_lock_delta", p.lockDelta);
        mod->setSavedValue<bool>("feat_backwards_step", p.backwardsStepping);
        mod->setSavedValue<int>("feat_back_step_count", static_cast<int>(p.maxBackstepFrames));
        mod->setSavedValue<bool>("feat_scroll_speed_fix", p.ssbFix);
        mod->setSavedValue<bool>("feat_frame_extrapolation", p.extrapolateFrames);
        mod->setSavedValue<bool>("feat_prevent_death", p.preventDeath);
        mod->setSavedValue<bool>("feat_auto_flip", p.autoFlipOnDeath);
        mod->setSavedValue<bool>("feat_maintain_gravity", p.maintainGravity);
        mod->setSavedValue<bool>("feat_mirror_inputs", p.mirrorInputs);
        mod->setSavedValue<bool>("hack_noclip", p.noclip);
        mod->setSavedValue<double>("feat_autosave_interval_sec", autosaveIntervalSec);
        mod->setSavedValue<bool>("feat_autosave_interval", p.autosaveAtInterval);
        mod->setSavedValue<bool>("feat_autosave_end", p.autosaveAtLevelEnd);
        return true;
    }

    void GucciEngine::deleteBotSettingsPreset(const std::string& name) {
        settingsPresets.erase(std::remove_if(settingsPresets.begin(),
                                             settingsPresets.end(),
                                             [&](auto& p) {
                                                 return p.name == name;
                                             }),
                              settingsPresets.end());
        std::error_code ec;
        fs::remove(presetfiles::fileOf(getPresetsDir(), name), ec);
    }

    // A popup rather than a Notification: the toast widget doesn't wrap, and
    // this is a paragraph (Nigel caught it cut off, 2026-09-06). Said as GBot
    // while disguised: at launch that's the saved theme (ui::disguised), as
    // this comes before the menu has loaded its settings.
    void GucciEngine::showStandDownNotification() {
        auto const* bot = standDownBot();
        if (!bot)
            return;
        createQuickPopup(
            ui::branded("GucciBot Is Standing Down").c_str(),
            ui::branded(fmt::format("<co>{}</c> is <cr>enabled</c>, {}", bot->name, bot->message)),
            "Got It", nullptr,
            [](auto, bool) {});
    }

    // The update checker is back since build -es, in core/update_check.cpp,
    // built so this can't happen again (an arc coroutine spawned on Geode's
    // arc runtime that hands the reply to the main thread; no geode::Task and
    // no TaskHolder, see the top of update_check.cpp).
    // The first one was removed in build 2026-09-13-b after it crashed the
    // game on launch for real users (v1.6.5 shipped with it):
    //
    // It was a `geode::Task<void>` coroutine doing
    // `co_await web::WebRequest().get(...)`. That mixes two different async
    // systems: `geode::Task<T>` (Task.hpp -- Handle/shared_ptr/Status) and
    // `arc` futures (`WebFuture` is an `arc::Pollable`). Awaiting an arc
    // pollable from inside a geode::Task coroutine leaves arc without a valid
    // Context/waker, and it blows up dereferencing it --
    // `arc::Context::cloneWaker` reading 0xFFFFFFFFFFFFFFFF.
    //
    // Note the crash signature is the SAME family as the file-picker crashes
    // in GitHub issues #1/#3 (`arc::Context::shouldCoopYield`, same garbage
    // pointer, same `Pollable::await_suspend` from a `geode::Task` coroutine's
    // resume). `importFwAssetFilesTask` and friends in gui.cpp are
    // `geode::Task<int>` doing `co_await file::pick/pickMany(...)`, which
    // return arc futures -- the identical mismatch. Strongly suggests the
    // re-entrancy guards shipped for those were treating a symptom.
    //
    // If an update checker comes back, don't re-await an arc future from a
    // geode::Task. Use an arc-native coroutine, the event-based
    // WebResponseEvent API, or a plain sync request off the main thread.

    // See the comment on the declaration in GucciBot.hpp for why this exists.
    //
    // `pick` prefers the canonical key and falls back to the legacy one only
    // when the canonical is absent, which is what makes this a migration rather
    // than a reset. Defaults match what MenuInterface::loadSettings() used,
    // because that loader is the one whose value actually won in the end --
    // keeping them means this change moves WHEN settings load, not what they
    // are. (Two defaults genuinely disagreed between the loaders: ssbFix
    // true/false and autosave-at-level-end false/true. The GUI's won before, so
    // the GUI's is kept here. Whether those are the RIGHT defaults is a
    // separate question and a separate change.)
    void GucciEngine::loadEngineSettings() {
        auto* mod = Mod::get();
        // A value found only under its old key is copied to the new one.
        // Geode's setSavedValue writes nothing when the value equals what the
        // key already reads as, and a missing key reads as false or 0: with
        // only the old key on, switching the setting off never reached the
        // save, and the old key turned it back on at the next launch.
        auto pick = [mod](auto def, const char* key, const char* legacy) {
            using T = decltype(def);
            if (!mod->hasSavedValue(key) && legacy && mod->hasSavedValue(legacy)) {
                T const v = mod->getSavedValue<T>(legacy, def);
                mod->getSaveContainer()[key] = matjson::Value(v);
                return v;
            }
            return mod->getSavedValue<T>(key, def);
        };

        // Timing. Saved values are JSON numbers, so float and double read back
        // the same.
        updater.m_tps = pick(240.f, "eng_tick_rate", "updater_tps");
#if !GB_NATIVE_ENGINE
        updater.setTps(updater.m_tps);  // 240 if GD can't run it here (core/portable_tps.hpp)
#endif
        updater.m_speedhack = pick(1.f, "eng_speed", "updater_speedhack");
        updater.m_lockDelta = pick(true, "feat_lock_delta", "updater_lockDelta");
        // Accuracy only (Nigel, 2026-10-18: "idk why theres still a performance
        // mode for lock delta"). A saved Performance from before is not read.
        updater.m_lockDeltaMode = GucciUpdater::LockDeltaMode::Accuracy;
        updater.m_highTpsPrecision = pick(false, "updater_highTpsPrecision", nullptr);
        // One switch for the audio pitch since 2026-10-29 (feat_audio_pitch).
        // There were two: Hacks > Engine's "Speedhack audio"
        // (feat_speedhack_audio) and Hacks > Visual's "Audio pitch follows
        // speed" (hack_audio_pitch), and the pitch followed the speed unless
        // both were off. The first launch with one switch keeps each player's
        // choice: off if either was switched off in the menu (a false under
        // one of those two keys can only come from its switch, since this
        // loader wrote their defaults as on), otherwise what they heard.
        bool audioPitchWas = true;
        if (!mod->hasSavedValue("feat_audio_pitch")) {
            auto const saved = [mod](const char* key, const char* legacy) {
                if (mod->hasSavedValue(key))
                    return mod->getSavedValue<bool>(key, true);
                return mod->hasSavedValue(legacy) ? mod->getSavedValue<bool>(legacy, true) : true;
            };
            auto const switchedOff = [mod](const char* key) {
                return mod->hasSavedValue(key) && !mod->getSavedValue<bool>(key, true);
            };
            bool const heard = saved("feat_speedhack_audio", "updater_speedhackAudio") ||
                               saved("hack_audio_pitch", "hack_audioPitch");
            audioPitchWas = heard && !switchedOff("feat_speedhack_audio") && !switchedOff("hack_audio_pitch");
        }
        // Writes the migrated value under the new key when it isn't there yet.
        updater.m_speedhackAudio = mod->getSavedValue<bool>("feat_audio_pitch", audioPitchWas);
        updater.m_inputFps = std::max(0.0, pick(0.0, "feat_input_fps", nullptr));
        // Frame pacing (Silicate's real_time / max_upr / dynamic_upr /
        // target_fps). These had no loader and no GUI -- fixed at their
        // defaults.
        updater.m_realTime = pick(false, "updater_real_time", nullptr);
        updater.m_maxUPR = (uint32_t)std::max(1, pick(10, "updater_max_upr", nullptr));
        // Silicate's use_visual_updates ("Scale with the tick rate"), on by
        // default since 2026-11-01 under updater_visual_updates2. Not through
        // pick: a missing key is on and isn't written, and the old key's off
        // (saved while the switch started off) is left unread.
        updater.m_useVisualUpdates = GucciUpdater::savedVisualUpdates();
        updater.m_dynamicUpr = pick(false, "updater_dynamic_upr", nullptr);
        updater.m_fpsTarget = std::max(1.0, pick(60.0, "updater_fps_target", nullptr));
        updater.m_logFrameIncrements = pick(false, "debug_tick_logs", nullptr);

        // Playback features.
        updater.m_ssbFix = pick(false, "feat_scroll_speed_fix", "updater_ssbFix");
        updater.m_backwardsStepping = pick(false, "feat_backwards_step", "updater_backwardsStepping");
        updater.m_maxBackstepFrames = (uint32_t)pick(120, "feat_back_step_count", nullptr);
        updater.m_extrapolateFrames =
            pick(false, "feat_frame_extrapolation", "updater_extrapolateFrames");
        updater.m_preventDeath = pick(false, "feat_prevent_death", "updater_preventDeath");
        updater.m_fullGamePrediction = pick(false, "feat_prevent_death_trajectory", nullptr);
        updater.m_acceptablePrediction =
            std::clamp(pick(0.9f, "feat_best_tick_threshold", nullptr), 0.f, 1.f);
        updater.m_autoFlipOnDeath = pick(false, "feat_auto_flip", "updater_autoFlipOnDeath");
        replay.m_mirrorInputs = pick(false, "feat_mirror_inputs", "replay_mirrorInputs");
        replay.m_mirrorInverted = pick(false, "feat_mirror_inverted", nullptr);
        replay.m_maintainGravity = pick(false, "feat_maintain_gravity", "replay_maintainGravity");
        replay.m_ignoreInputs = pick(true, "replay_block_inputs", nullptr);
        replay.m_scbfRecording = pick(false, "scbf_recording", nullptr);
        replay.m_scbfTickSplit = pick(true, "scbf_tick_split", nullptr);
        replay.m_subtickPreview = pick(false, "scbf_subtick_preview", nullptr);
        replay.m_subtickSplits = pick(24000, "scbf_subtick_splits", nullptr);

        // Hacks.
        noclipEnabled = pick(false, "hack_noclip", nullptr);
        // A floor for noclip accuracy (hacks/noclip_accuracy.hpp), 0..1. A new
        // key: the old hack_noclipThreshold switched noclip off past a share of
        // the level's time, a different meaning, so it is not read.
        noclipThreshold = std::clamp(pick(0.f, "hack_noclip_die_below", nullptr), 0.f, 1.f);
        noclipAccuracyVisible = pick(false, "hack_noclip_accuracy", nullptr);
        noclipDeathFlash = pick(true, "hack_noclip_flash", nullptr);
        showHitboxes = pick(false, "hack_hitboxes", nullptr);
        pathPreview = pick(false, "hack_trajectory", nullptr);
        pathLength = pick(312, "hack_trajectory_len", nullptr);
        // On by default since 2026-12-25 (Nigel), under a new key: Geode writes a
        // default it reads into the save, so the old one holds "off" for everyone.
        pathMovingObjects = pick(true, "hack_trajectory_moving2", nullptr);
        pathMoveStepInterval = std::clamp(pick(1, "hack_trajectory_move_interval", nullptr), 1, 30);
        pathSpam = pick(false, "hack_trajectory_spam", nullptr);
        pathSpamHold = std::clamp(pick(1, "hack_trajectory_spam_hold", nullptr), 1, 120);
        pathSpamRelease = std::clamp(pick(1, "hack_trajectory_spam_release", nullptr), 1, 120);
        layoutMode = pick(false, "hack_layout_mode", "hack_layoutMode");
        noMirrorEffect = pick(false, "hack_no_mirror", "hack_noMirror");
        // Default Look (analysis/ac/default_look.hpp), under 1.7's keys so a
        // 1.7 user gets their choice back. The Calculate page saves them.
        fwDefaultLook = pick(false, "fw_default_look", nullptr);
        fwDefaultLookBells = pick(false, "fw_default_look_bells", nullptr);
        practiceRangeEnabled = pick(false, "practice_range", nullptr);

        // Saving.
        autosaveAtLevelEnd = pick(true, "feat_autosave_end", "autosave_atLevelEnd");
        autosaveAtInterval = pick(false, "feat_autosave_interval", "autosave_atInterval");
        autosaveIntervalSec = pick(180.0, "feat_autosave_interval_sec", "autosave_interval");
        replayBackupsEnabled = pick(true, "feat_replay_backups", "replay_backups");

        // HUD. The readouts' keys come from hacks/hud.hpp's list, which the
        // HUD and its card use too; the defaults are HudConfig's.
        HudConfig const hudDefaults;
        hud.enabled = pick(hudDefaults.enabled, hud::kKeyEnabled, nullptr);
        for (auto const& r : hud::kReadouts)
            hud.*r.field = pick(hudDefaults.*r.field, r.key, r.legacy);
        hud.bigFont = pick(hudDefaults.bigFont, hud::kKeyBigFont, nullptr);
        hud.outline = pick(hudDefaults.outline, hud::kKeyOutline, nullptr);
        hud.scale = std::clamp(pick(hudDefaults.scale, hud::kKeyScale, nullptr), hud::kMinScale, hud::kMaxScale);
        hud.opacity =
            std::clamp(pick(hudDefaults.opacity, hud::kKeyOpacity, nullptr), hud::kMinOpacity, hud::kMaxOpacity);
        hud.anchor = std::clamp(pick(hudDefaults.anchor, hud::kKeyAnchor, nullptr), 0, hud::AnchorCount - 1);
    }

    void GucciEngine::initialize() {
        // GucciBot (2026-10-23): nothing here may throw either (see
        // reloadMacroList): the error_code forms.
        {
            std::error_code mkEc;
            fs::create_directories(getReplayDir(), mkEc);
            fs::create_directories(getPresetsDir(), mkEc);
        }

        {
            std::error_code dirEc;
            fs::create_directories(gucci::stdPath(Mod::get()->getSaveDir()) / "jupiter", dirEc);
            loadBundledJupiterMacro(jupiterMacro);

            // What the live game ended up with, in its own file: the JMF
            // trainer has come up empty before (2026-08-31, and again after
            // build -bz) with nothing else to say why.
            std::ofstream jmLog(gucci::stdPath(Mod::get()->getSaveDir()) / "guccibot_jupitermacro.log",
                                std::ios::trunc);
            if (jmLog) {
                jmLog << "source="
                      << gucci::pathToString(gucci::stdPath(Mod::get()->getResourcesDir()) /
                                                            "jupiter_my_favourite.gdr")
                      << "\n";
                jmLog << "jupiterMacro.loaded=" << (jupiterMacro.loaded ? 1 : 0) << "\n";
                jmLog << "jupiterMacro.clickBarTps=" << jupiterMacro.clickBarTps << "\n";
                jmLog << "jupiterMacro.clickIntervalsSec.size()="
                      << jupiterMacro.clickIntervalsSec.size() << "\n";
                jmLog << "jupiterMacro.pathSamples.size()=" << jupiterMacro.pathSamples.size()
                      << "\n";
            }
        }

        auto* mod = Mod::get();
        this->loadEngineSettings();

        // GucciBot (2026-12-22): any name, by tools/preset_files.hpp. One the
        // system code page can't spell was skipped here (2026-10-23).
        for (auto const& [presetName, file] : presetfiles::in(getPresetsDir())) {
            std::ifstream fin(file);
            std::string json((std::istreambuf_iterator<char>(fin)), {});
            // A file a player can drop in the folder, read at every launch:
            // checked before matjson reads it (json_parse.hpp).
            auto parsed = gucci::jsonguard::parse(json);
            if (!parsed)
                continue;
            // Anything an older preset file lacks keeps the settings this
            // launch started with, rather than the struct's defaults.
            BotSettingsPreset p = capturePreset(*this, presetName);
            presetFromJson(parsed.unwrap(), p);
            settingsPresets.push_back(p);
        }

        applyIntervalAutosave();

        // GucciBot (2026-12-22): macros an older version saved under a
        // garbled name get the right one, once, before the list is first read
        // (tools/macro_names.hpp).
        macronames::RepairOptions names;
        names.log = [](std::string const& line) { log::info("[GucciBot] {}", line); };
        macronames::repairOnce(getReplayDir(), getReplayDir().parent_path() / "macro_names.txt", names);

        reloadMacroList();

        // Another bot GucciBot can't run alongside is enabled -- see
        // standingDown's comment in GucciBot.hpp. Asked of the mod list, not of
        // what has loaded so far: this runs while GucciBot loads, which can be
        // before the other mod has (isModLoaded would miss it).
        if (auto const* bot = standDownBot()) {
            enabled = false;
            standingDown = true;
            log::warn("[GucciBot] Standing down -- {} ({}) is enabled. Turn it off to use GucciBot.",
                      bot->name, bot->id);
            showStandDownNotification();
        } else {
            // Off Windows the engine ticks through GJBaseGameLayer::processCommands
            // instead of its midhooks (engine_updater.cpp, core/platform.hpp).
            enabled = true;
            standingDown = false;
            if (!GB_NATIVE_ENGINE)
                log::info("[GucciBot] Portable engine: {:.0f} TPS; the Windows-only features stand aside.",
                          updater.m_tps);
        }
#ifdef GB_FORCE_PORTABLE
        log::warn("[GucciBot] TEST build (GB_FORCE_PORTABLE): Windows running the off-Windows engine. "
                  "Never ship it.");
#endif

        // Switched off from its own menu last time (core/bot_switch.hpp): no
        // midhook or patch went in, and the hooks come out here. Standing
        // down as well, this takes out the hooks a stand-down leaves in.
        botswitch::applyAtLaunch();

        log::info("[GucciBot] ========================================");
        log::info("[GucciBot] BUILD: {} | compiled {} {}", GB_BUILD_LABEL, __DATE__, __TIME__);
        log::info("[GucciBot] ========================================");
        log::info("[GucciBot] " MOD_VERSION " initialized — {} macros", storedMacros.size());

        runSelfCheck();
    }

    // The launch self-check (Settings > Diagnostics). bot_switch.cpp runs it
    // again when the bot is switched back on, so the card stops saying it
    // is off and expects the engine's midhooks and patches again.
    void GucciEngine::runSelfCheck() {
        // Standing down, or switched off, no midhooks or patches went in on
        // purpose (util_midhook, engine_updater.cpp): expect none. Otherwise
        // 12 midhooks: 5 in engine_updater.cpp, 6 in hook_gjbasegamelayer.cpp
        // and 1 in hook_playerobject.cpp. A literal, not midhookSites().size():
        // a site registers itself as it's placed, so one whose $execute never
        // ran would shrink both counts and still pass.
        // GD 2.2091 (Geode 6) places fewer: 10 midhooks (shake, teleport, GD's
        // speed keys, the editor's level flip, High TPS precision's two
        // y-velocity spots, the top of a tick's step) and 10 patches
        // (core/gd_addresses.hpp: 9 held-button patches and the tick loop's
        // step count).
        bool const noEngineCode = standingDown || botswitch::takenOut() || !GB_RAW_SITES;
#if GB_GD2091_SITES
        int const wantMidhooks = gdaddr::v2091::kExpectedMidhooks;
        int const wantPatches = gdaddr::v2091::kExpectedPatches;
#else
        int const wantMidhooks = 12;
        int const wantPatches = 4;
#endif
        gbcheck::g_engineSkippedWhy =
            !GB_RAW_SITES ? "this platform doesn't use the Windows engine"
            : standingDown    ? "GucciBot stood down for another bot this launch"
            : mcponly::launch() ? "this is an MCP-only test launch (GUCCIBOT_MCP_ONLY)"
            : botswitch::takenOut() ? "the bot is switched off (Disable bot)"
                                    : nullptr;
        gbcheck::run(noEngineCode ? 0 : wantMidhooks, noEngineCode ? 0 : wantPatches, GBR6_VERSION, BRR_FORMAT_VERSION,
                     MOD_VERSION);
    }

    static PauseLayer* findOpenPauseLayerRecursive(CCNode* node) {
        if (!node)
            return nullptr;
        if (auto* p = typeinfo_cast<PauseLayer*>(node))
            return p;
        if (auto* kids = node->getChildren()) {
            for (auto* child : CCArrayExt<CCNode*>(kids)) {
                if (!child)
                    continue;
                if (auto* found = findOpenPauseLayerRecursive(child))
                    return found;
            }
        }
        return nullptr;
    }
    static PauseLayer* findOpenPauseLayer() {
        return findOpenPauseLayerRecursive(CCDirector::sharedDirector()->getRunningScene());
    }

    // Kept from the removed analyzer: Pathfinder uses these to silence the
    // game while it runs a headless search. They are audio helpers rather
    // than analyzer logic -- the fw* names on their state are historical.
    void GucciEngine::muteAnalysisMusic() {
        if (fwMusicMuted)
            return;
        fwMusicMuted = holdMute();
    }

    void GucciEngine::unmuteAnalysisMusic() {
        if (!fwMusicMuted)
            return;
        fwMusicMuted = false;
        releaseMute();
    }

    // Every mute goes through these two (the analyzer's muteAudio too), so the
    // volumes saved are the player's, whichever mute comes first and in
    // whatever order they let go. holdMute says whether it counted the hold:
    // a caller calls releaseMute only for a hold that counted, or its release
    // would take one from another holder and unmute early.
    bool GucciEngine::holdMute() {
        if (fwMuteHolds > 0) {
            ++fwMuteHolds;
            return true;
        }
        // No audio engine, no mute: a hold counted here saved no volumes, and
        // its release would have put back whatever the saved ones last were.
        auto* fmod = FMODAudioEngine::sharedEngine();
        if (!fmod)
            return false;
        fwMuteHolds = 1;
        fwSavedMusicVolume = fmod->getBackgroundMusicVolume();
        fwSavedEffectsVolume = GB_EFFECTS_VOLUME(fmod);
        fmod->setBackgroundMusicVolume(0.f);
        fmod->setEffectsVolume(0.f);
        return true;
    }

    void GucciEngine::releaseMute() {
        if (fwMuteHolds <= 0 || --fwMuteHolds > 0)
            return;
        if (auto* fmod = FMODAudioEngine::sharedEngine()) {
            fmod->setBackgroundMusicVolume(fwSavedMusicVolume);
            fmod->setEffectsVolume(fwSavedEffectsVolume);
        }
    }

    // These two keep their names because their meaning is unchanged -- start
    // and cancel a frame-window analysis -- but the analysis they drive is now
    // anticroom's. Every existing caller (setMode, the pause/quit paths, the
    // UI) keeps working without knowing which analyzer is underneath.
    void GucciEngine::saveAcFrameWindowResults() {
        // GucciBot (2026-10-23): windows kept after the loaded macro's clicks
        // were dropped (fwWindowsForgotten) belong to no file yet. The name
        // field still names the old macro, and writing them there replaced
        // its saved windows, typed ones included, with this recording's.
        // They are written when the macro is saved.
        if (fwWindowsForgotten)
            return;
        // (Mid-run, the run's own macro: g_fwRunMacro.)
        auto const path = ::Bot::get()->frameWindow().running() && !g_fwRunMacro.empty()
                              ? g_fwRunMacro
                              : replay.getCurrentPath();
        if (path.empty())
            return;
        saveAcResults(path);
    }

    // GucciBot (2026-10-23): Save On Finish (anticroom's antics-counter beta.6
    // changelog) was always on here, but it saved whenever a run stopped, for
    // any reason. A full run clears the old windows as it starts, so canceling
    // one early deleted the saved file (nothing left to save), canceling it
    // midway replaced the file with the part it had done, and a failed capture
    // overwrote it with windows pinned to the sweep limit. Now a run that
    // didn't finish leaves a saved file alone and puts its windows back on
    // screen, so saving the macro afterwards writes them, not the partial set;
    // with no saved file yet, what it measured is kept as before. A run never
    // deletes the file. True when the windows saved before the run were kept.
    bool GucciEngine::saveAcResultsAfterRun(bool ok) {
        // Forgotten windows (see saveAcFrameWindowResults) have no saved file
        // yet: the sidecar the name field points at is the old macro's. Not
        // written there, and not read back from there after a run that didn't
        // finish either -- those windows were measured on clicks this
        // recording doesn't have, and its next save would write them next to
        // it. What the run measured stays, as with no saved file.
        // The run's own macro (g_fwRunMacro), not whatever the name field
        // says now: a run reloads or writes that one's windows file.
        fs::path path = g_fwRunMacro.empty() ? replay.getCurrentPath() : g_fwRunMacro;
        g_fwRunMacro.clear();
        if (fwWindowsForgotten)
            return false;
        if (path.empty())
            return false;
        std::error_code ec;
        if (!ok && fs::exists(fwAcSidecarPath(path), ec)) {
            loadAcResults(path);
            log::info("[GucciBot] frame windows: the run didn't finish, kept the windows saved alongside {}",
                      pathToString(path.filename()));
            return true;
        }
        saveAcResults(path, false);
        return false;
    }

    // GucciBot (2026-11-15): a user ran Calculate for 7 hours and shut his PC
    // off; nothing writes the windows file mid-run unless the macro is saved.
    // Now, while a run counts, the file is written about every two minutes,
    // the way a save mid-run writes it (what the run would leave if it
    // stopped then: FrameWindowAnalyzer::saveResults), and once more as the
    // game closes. Only when the macro has a saved file and the windows are
    // that file's (fwWindowsForgotten), only when the run has counted more
    // since the last write, and never for a run whose capture died.
    void GucciEngine::keepRunningWindows(bool closing) {
        using Clock = std::chrono::steady_clock;
        static bool s_tracking = false;
        static Clock::time_point s_next{};
        static uint64_t s_stamp = 0;
        constexpr auto kEvery = std::chrono::minutes(2);
        auto& acfw = ::Bot::get()->frameWindow();
        if (!acfw.running()) {
            s_tracking = false;
            return;
        }
        auto const now = Clock::now();
        if (!s_tracking) {
            // A run that just started has counted nothing new yet. Its macro
            // is the one loaded now (g_fwRunMacro; none for windows that
            // belong to no file yet).
            s_tracking = true;
            s_next = now + kEvery;
            s_stamp = acfw.runStamp();
            g_fwRunMacro = fwWindowsForgotten ? fs::path{} : replay.getCurrentPath();
        }
        // The middle path counts nothing new for its macro.
        if (acfw.middleRunning())
            return;
        if (!closing && now < s_next)
            return;
        s_next = now + kEvery;
        if (acfw.runStamp() == s_stamp || fwWindowsForgotten)
            return;
        auto const path = g_fwRunMacro;
        std::error_code ec;
        if (path.empty() || !fs::exists(path, ec))
            return;
        if (acfw.saveResults(fwAcSidecarPath(path))) {
            s_stamp = acfw.runStamp();
            log::info("[GucciBot] frame windows: {} the running count alongside {}",
                      closing ? "the game is closing, saved" : "saved", pathToString(path.filename()));
        }
    }

    // Loading a macro already swaps its windows in (loadAcResults clears
    // first). This is for the paths that drop a macro's clicks without
    // loading another -- a fresh recording (onReset's full restart), a
    // pathfinder's macro replacing it -- which used to leave the old macro's
    // windows drawn over the level and saved next to the new one. (Deleting
    // the loaded macro keeps it loaded, windows too: Save brings it back.)
    // What is measured after this stays off the old macro's sidecar until
    // the macro is saved or another is loaded (fwWindowsForgotten).
    void GucciEngine::forgetMacroWindows() {
        if (::Bot::get()->frameWindow().running())
            return;
        ::Bot::get()->frameWindow().clear();
        fwMarks.clear();
        fwWindowsForgotten = true;
    }

    bool GucciEngine::analyzerOwnsRun() const {
        return ::Bot::get()->frameWindow().running();
    }

    // GitHub issue #8: releases coming back as grey "?" markers. A "?" means
    // the analyzer could not measure that click at all -- replaying the macro
    // UNSHIFTED from the checkpoint died, so there was no baseline to compare
    // shifted runs against (framewindow.cpp, mk.desynced).
    //
    // The reporter's crash log from issue #7 lists, all enabled at once:
    // syzzi.click_between_frames, toastexgd.its-all-frame-perfects,
    // c0nscious.frame_window and claude.frame-window, on top of GucciBot 1.8.
    // Two of those show up in that crash's own stack hooking the very
    // functions the analyzer drives (its-all-frame-perfects sits directly
    // above us on PlayLayer::loadFromCheckpoint).
    //
    // That breaks the analyzer by construction. It works by replaying a macro
    // from a checkpoint and requiring the replay to reproduce the capture
    // exactly; that only holds if GucciBot alone decides how many physics
    // steps a frame gets and when inputs land in them. Click Between Frames
    // splits the step itself, which 1.8 also now does internally -- two
    // splitters do not compose, and the replay steps differently from the
    // capture it is being checked against. Releases on a wave show it first
    // because a wave flips direction on hold state every sub-step.
    //
    // This is a warning, not a refusal: it is not certain to be the whole
    // cause of #8, and refusing to run would break setups that are fine. But
    // a silent grey "?" gives the user nothing to act on, which is how this
    // was reported in the first place.
    // Silicate's "CBF fix" (bot/bot.cpp, also in Absense), made polite.
    //
    // Syzzi's Click Between Frames and chizz's Superb Input Precision both
    // apply inputs themselves, part-way through a tick, instead of through
    // GD's button queue -- which is where GucciBot records and replays them.
    // With either active, a macro can come out missing clicks or play them on
    // other ticks. Silicate sets CBF's soft toggle ("Disable CBF") and turns
    // its physics bypass off, and disables Superb Input Precision, at every
    // launch, for good.
    //
    // Here they are paused only while GucciBot is recording or playing, and
    // put back exactly as they were the moment it goes idle -- people play
    // with CBF and only sometimes use the bot. CBF applies both settings live
    // (listenForSettingChanges, and its toggleMod handles a mid-attempt
    // switch), so no restart is involved. What they were is kept in saved
    // values, so a crash mid-recording is undone on the next launch: the
    // first frame is idle, and idle restores.
    void GucciEngine::syncInputMods() {
        // The AI pilot's runs leave the mode alone (Idle), but restart the real
        // game, hold it and play a finished run in it to confirm it.
        bool const want = enabled && (mode != Mode::Idle || gucci::ai::job::busy());
        // The first call always runs, so a pause a crash left behind is
        // undone on the first frame.
        if (inputModsSynced && want == inputModsPausedState)
            return;
        inputModsSynced = true;
        inputModsPausedState = want;
        fwAcConflictsChecked = false;  // whether CBF counts as a conflict follows this

        auto* self = Mod::get();
        auto* cbfMod = Loader::get()->getInstalledMod("syzzi.click_between_frames");
        auto* sip = Loader::get()->getInstalledMod("chizz.superb-input-precision");
        bool const paused = self->getSavedValue<bool>("inputmods_paused", false);

        if (want && !paused) {
            // Whether the mod has a switch (a bool setting) of that name.
            // Geode's setSettingValue writes nothing when a mod has no setting
            // of that name and type, and getSettingValue gives false for one
            // it lacks (Mod.hpp, Geode 5.10.1 and 6.0.0-beta.1). So a Click
            // Between Frames or Superb Input Precision build that renamed a
            // switch would come out "paused" without being paused, with the
            // log and the Trainer page saying it was. Now the log says which
            // switch is missing, and a mod whose off switch is missing isn't
            // called paused. Checked 2026-11-23: Superb Input Precision's
            // Geode 6 build (1.0.0-prerelease.2) still has mod-enabled; Click
            // Between Frames has no Geode 6 build yet.
            auto const hasSwitch = [](Mod* mod, std::string_view key) {
                using Bool = geode::SettingTypeForValueType<bool>::SettingType;
                return geode::cast::typeinfo_pointer_cast<Bool>(mod->getSetting(key)) != nullptr;
            };
            std::string what;
            bool const cbfSoft = cbfMod && hasSwitch(cbfMod, "soft-toggle");
            if (cbfMod && !cbfSoft)
                log::warn("[GucciBot] Click Between Frames {} has no soft-toggle switch, so it isn't paused while "
                          "recording/playing",
                          cbfMod->getVersion().toVString());
            else if (cbfMod && !hasSwitch(cbfMod, "physics-bypass"))
                log::warn("[GucciBot] Click Between Frames {} has no physics-bypass switch: only its soft toggle "
                          "is set while recording/playing",
                          cbfMod->getVersion().toVString());
            if (cbfMod) {
                // Both switches as they are now, saved even when they're left
                // alone, so putting them back below gives each one its own
                // value: a physics-bypass kept beside a missing soft toggle
                // mustn't get what an earlier pause saved.
                bool const soft = cbfMod->getSettingValue<bool>("soft-toggle");
                bool const bypass = cbfMod->getSettingValue<bool>("physics-bypass");
                self->setSavedValue("inputmods_cbf_soft", soft);
                self->setSavedValue("inputmods_cbf_bypass", bypass);
                if (cbfSoft && (!soft || bypass)) {
                    cbfMod->setSettingValue<bool>("soft-toggle", true);
                    cbfMod->setSettingValue<bool>("physics-bypass", false);
                    what = "Click Between Frames";
                }
            }
            if (sip && !hasSwitch(sip, "mod-enabled")) {
                log::warn("[GucciBot] Superb Input Precision {} has no mod-enabled switch, so it isn't paused "
                          "while recording/playing",
                          sip->getVersion().toVString());
            } else if (sip) {
                bool const on = sip->getSettingValue<bool>("mod-enabled");
                self->setSavedValue("inputmods_sip_enabled", on);
                if (on) {
                    sip->setSettingValue<bool>("mod-enabled", false);
                    what += what.empty() ? "Superb Input Precision" : " and Superb Input Precision";
                }
            }
            self->setSavedValue("inputmods_paused", true);
            inputModsPaused = what;
            if (!what.empty())
                log::info("[GucciBot] paused {} while recording/playing", what);
        } else if (!want && paused) {
            if (cbfMod) {
                cbfMod->setSettingValue<bool>(
                    "soft-toggle", self->getSavedValue<bool>("inputmods_cbf_soft", false));
                cbfMod->setSettingValue<bool>(
                    "physics-bypass", self->getSavedValue<bool>("inputmods_cbf_bypass", false));
            }
            if (sip)
                sip->setSettingValue<bool>(
                    "mod-enabled", self->getSavedValue<bool>("inputmods_sip_enabled", true));
            self->setSavedValue("inputmods_paused", false);
            if (!inputModsPaused.empty())
                log::info("[GucciBot] put {} back as it was", inputModsPaused);
            inputModsPaused.clear();
        }
    }

    const std::string& GucciEngine::analyzerConflicts() {
        if (fwAcConflictsChecked) return fwAcConflicts;
        fwAcConflictsChecked = true;
        fwAcConflicts.clear();

        static constexpr const char* kCbf = "syzzi.click_between_frames";
        static constexpr std::pair<const char*, const char*> kKnown[] = {
            {kCbf,
             "splits the physics step, which GucciBot also does itself"},
            {"toastexgd.its-all-frame-perfects",
             "hooks the same checkpoint and reset path the analyzer drives"},
            {"c0nscious.frame_window", "is another frame-window analyzer"},
            {"claude.frame-window", "is another frame-window analyzer"},
            {"peony.silicate",
             "is the engine GucciBot is built from, hooking the same functions twice"},
            {"zilko.xdbot", "is another macro bot replaying inputs"},
        };

        // GucciBot (2026-10-23): Click Between Frames only while it would
        // really be splitting ticks under Calculate. syncInputMods pauses it
        // (soft toggle on, physics bypass off) for every recording and
        // playback, and Calculate only runs in playback, so listing it
        // whenever it was loaded told everyone with CBF to disable it for
        // nothing. It counts now only if it's live while GucciBot has it
        // paused: turned back on in CBF's own settings since. (anticroom's
        // antics-counter beta.7 changelog: "Fixed false flags that ticks were
        // modified by other mods".)
        auto const cbfLive = [&] {
            auto* cbf = Loader::get()->getLoadedMod(kCbf);
            return cbf && inputModsPausedState &&
                   (!cbf->getSettingValue<bool>("soft-toggle") || cbf->getSettingValue<bool>("physics-bypass"));
        };

        std::string out;
        for (auto const& [id, why] : kKnown) {
            if (!Loader::get()->isModLoaded(id)) continue;
            if (std::string_view(id) == kCbf && !cbfLive()) continue;
            if (!out.empty()) out += "\n";
            out += fmt::format("  - {} ({})", id, why);
        }
        // A test's extra id (gucci_test_set fwac_conflict_test_id), looked up
        // the same way, so the warning can be checked without a mod-list
        // change.
        if (auto const& testId = testset::conflictTestId();
            !testId.empty() && Loader::get()->isModLoaded(testId)) {
            if (!out.empty()) out += "\n";
            out += fmt::format("  - {} (a test's extra id)", testId);
        }
        if (!out.empty())
            fwAcConflicts = fmt::format(
                "These mods are enabled and change how frames are stepped, so "
                "Calculate's numbers may be wrong and some clicks may come back "
                "as a gray \"?\" it could not measure:\n{}\n"
                "Disable them before measuring.",
                out);
        return fwAcConflicts;
    }

    template <class Start>
    static void runCalculate(Start&& start) {
        // Off Windows Calculate runs too (multiplatform, untested on a device):
        // its batched steps go through getModifiedDelta instead of the
        // step-count midhooks (hook_gjbasegamelayer.cpp), the checkpoint
        // request through PlayLayer::queueCheckpoint (hook_playlayer.cpp), and
        // GD's random state through GameToolbox (core/platform.hpp).
        auto* pl = PlayLayer::get();
        if (!pl)
            return;

        // Starting a run from behind an open pause menu crashes: the analyzer
        // immediately resets the level and steps physics, which GD does not
        // expect while a PauseLayer is up holding references into the scene.
        // anticroom's start() checks six things but not this one. GucciBot's own
        // analyzer dismissed the menu first, and that handling was removed
        // along with it -- restored here, in front of that start(), so
        // Calculate works from the pause menu the way it always did.
        if (auto* pause = findOpenPauseLayer()) {
            pause->onResume(nullptr);
            log::info("[GucciBot] frame windows: dismissed the pause menu before analysis");
        }
        pl->m_isPaused = false;

        auto* gb = GucciEngine::get();
        FrameWindowAnalyzer::Report const r = start(::Bot::get()->frameWindow(), pl);
        gb->fwAcConflictsChecked = false;  // checked again for every run
        if (auto const& conflicts = gb->analyzerConflicts(); !conflicts.empty()) {
            log::warn("[GucciBot] frame windows: {}", conflicts);
            fwEngineLog(fmt::format("[fw][conflict] {}", conflicts));
        }
        gb->fwAcReport = r.message;
        gb->fwAcOk = r.ok;
        log::info("[GucciBot] frame windows: start ok={} msg={}", r.ok, r.message);
    }

    void GucciEngine::analyzeFrameWindows(bool resume) {
        runCalculate([resume](FrameWindowAnalyzer& fw, PlayLayer* pl) {
            return resume ? fw.startResume(pl) : fw.start(pl);
        });
    }

    void GucciEngine::findMiddlePath(bool counted) {
        middleNext = false;
        auto& fw = ::Bot::get()->frameWindow();
        auto* pl = PlayLayer::get();
        if (bool const rest = pl && fw.resumePoint(pl).valid; pl && !counted && (rest || fw.results().empty())) {
            this->analyzeFrameWindows(rest && !fw.results().empty());
            middleNext = fw.running();
            if (middleNext)
                fwAcReport = "Counting the macro's own windows first. The middle path comes after that.";
            return;
        }
        runCalculate([](FrameWindowAnalyzer& an, PlayLayer* layer) { return an.startMiddle(layer); });
    }

    void GucciEngine::cancelAnalysis() {
        auto& acfw = ::Bot::get()->frameWindow();
        if (!acfw.running())
            return;
        acfw.cancel();
        fwAcReport = acfw.status();
        fwAcOk = false;
    }

    // GucciBot's own frame-window analyzer lived here and was removed
    // 2026-09-20: anticroom's analyzer (src/analysis/ac/) replaces it
    // wholesale rather than sitting alongside it. See git history at
    // build 2026-09-20-d for the last version that had both.

} // namespace gucci

// GucciBot (2026-11-15): a Calculate run going as the game closes writes its
// windows file once more (GucciEngine::keepRunningWindows). Geode sends this
// on a normal close; a PC that shuts off or a crash may never get here, which
// is what the two-minute writes are for.
$on_game(Exiting) {
    gucci::GucciEngine::get()->keepRunningWindows(true);
    ::Bot::get()->frameWindow().letGo();
}
