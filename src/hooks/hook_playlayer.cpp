#include "core/platform.hpp"
#include "core/geode_compat.hpp" // GB_PLAYLAYER_INIT_PARAMS
#include "core/GucciBot.hpp"
#include "core/standdown.hpp"
#include "render/renderer.hpp"
#include "hacks/autoclicker.hpp"
#include "analysis/trajectory.hpp"
#include "hooks/respawn.hpp"
#include "hooks/level_exit.hpp"
#include "hooks/gd_checkpoints.hpp"
#include "hooks/pause_hold.hpp"
#include "analysis/pathfinder.hpp"
#include "analysis/ac/cbf.hpp"
#include "analysis/ac/framewindow.hpp"
#include "trailbuf/trailbuf.hpp"
#include "replay/scbf_input.hpp"
#include "absense/compat/bot.hpp"
#include "absense/glue.hpp"
#include "absense/pathfinder/pathfinder.hpp"
#include "absense/trajectory/trajectory.hpp"
#include "absense/route/atlas.hpp"
#include "absense/route/planner.hpp"
#include "absense/judge.hpp"
#include "ai/job.hpp"
#include "mcp/mcp_server.hpp"
#include "hacks/cps.hpp"
#include "hacks/death_tracker.hpp"
#include "hacks/hitboxes.hpp"
#include "hacks/hitborders.hpp"
#include "hacks/noclip_accuracy.hpp"
#include "hacks/player_box.hpp"
#include "legacy/game.hpp"
#include "hacks/safemode.hpp"
#include "trainers/jupiterghost.hpp"
#include "trainers/trainerghost.hpp"

#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/binding/EndLevelLayer.hpp>
#if GB_NATIVE_ENGINE
#include <safetyhook.hpp>
#else
#include <Geode/modify/UILayer.hpp>  // GBPortableCheckKey, at the end
#endif
#include <fmt/format.h>

#include <algorithm>
#include <chrono>
#include <unordered_set>
#include <vector>

using namespace geode::prelude;
using namespace gucci;

namespace {
    // Hacks > Visual > No death flash. The first version hid a PlayLayer
    // child by an ID nothing in GD sets, so it never did anything. GD's death
    // effect (PlayerObject::playDeathEffect, which destroyPlayer reaches
    // through playerDestroyed, read from the 2.2081 Windows binary) adds its
    // pieces to the object layer and the player's own layer while
    // destroyPlayer runs: the shattered icon and, in most of the effects, the
    // bright circles (CCCircleWave) that make the flash. Not yet checked in
    // the game: with the switch on, every death logs what it added and what
    // was hidden.
    using ChildSnapshot = std::vector<std::pair<CCNode*, std::unordered_set<CCNode*>>>;

    // The children each of these parents has now (a parent named twice, once).
    ChildSnapshot snapshotChildren(std::initializer_list<CCNode*> parents) {
        ChildSnapshot out;
        for (auto* parent : parents) {
            if (!parent || std::any_of(out.begin(), out.end(), [&](auto const& p) { return p.first == parent; }))
                continue;
            std::unordered_set<CCNode*> had;
            if (auto* children = parent->getChildren())
                for (unsigned i = 0; i < children->count(); ++i)
                    had.insert(static_cast<CCNode*>(children->objectAtIndex(i)));
            out.emplace_back(parent, std::move(had));
        }
        return out;
    }

    // Hides the circles the death added since the snapshot, and logs every
    // node it added, hidden or not.
    void hideDeathFlash(ChildSnapshot const& before) {
        std::string added;
        int hidden = 0;
        for (auto const& [parent, had] : before) {
            auto* children = parent->getChildren();
            if (!children)
                continue;
            for (unsigned i = 0; i < children->count(); ++i) {
                auto* child = static_cast<CCNode*>(children->objectAtIndex(i));
                if (!child || had.contains(child))
                    continue;
                auto* wave = typeinfo_cast<CCCircleWave*>(child);
                if (wave) {
                    wave->setVisible(false);
                    ++hidden;
                }
                if (!added.empty())
                    added += ", ";
                added += wave ? fmt::format("{} ({}, hidden)", geode::cocos::getObjectName(child),
                                            wave->m_circleMode == CircleMode::Filled ? "filled" : "outline")
                              : std::string(geode::cocos::getObjectName(child));
            }
        }
        log::info("[GucciBot] No death flash: the death added [{}]; {} hidden", added, hidden);
    }

    // Trainer stats (the Trainer's and the JMF Trainer's Attempts) count
    // exactly as GD's own attempt counter does (Nigel, 2026-11-15: "keep the
    // attempt stuff native"): one each time GD's counter (PlayLayer's
    // m_attempts, the "Attempt N" label) goes up. GD counts an attempt as it
    // starts: the first one as the level opens, then one at every reset (a
    // death's respawn, a restart, a restart from the end screen, a restart
    // with nothing played), so an attempt quit part way through was counted
    // when it began. Resets GucciBot makes for itself (a step back, Calculate,
    // a pathfinder, the judge, the AI pilot, engineReset) and attempts while a
    // macro plays aren't counted, though GD's counter may move with them.
    // Before (fc312fc), an attempt counted as it ended, and a restart with no
    // tick played and quitting alive part way through weren't counted.
    // g_attemptsSeen is GD's count as last read: what's past it is new.
    int g_attemptsSeen = 0;
    void countGdAttempts(PlayLayer* pl, bool counts) {
        int const now = pl->m_attempts;
        if (now > g_attemptsSeen && counts) {
            auto* gb = GucciEngine::get();
            int const added = now - g_attemptsSeen;
            if (gbju::isJupiterLevel(pl))
                gb->jupiterAttemptCount += added;
            if (gbtr::isTrainerLevel(pl))
                gb->trainerAttemptCount += added;
        }
        g_attemptsSeen = now;
    }

    // A reset GucciBot or one of its engines makes for itself (a step back,
    // a restored state, Calculate, a pathfinder, the judge, the AI pilot):
    // not the player restarting, and the attempt carries on through it.
    bool engineReset(GucciEngine* gb) {
        auto const& pf = gb->practiceFix;
        return pf.m_loadCheckpoint || pf.m_isBackstep || pf.m_forcedState || gb->fwAnalyzing ||
               ::Bot::get()->frameWindow().running() || ::Bot::get()->pathfinder().isRunning() ||
               Pathfinder::get()->active || absense::judge::active() || gucci::ai::job::holdsGame();
    }

    // True for the length of PlayLayer::resetLevelFromStart: a restart from
    // the start (the end screen's Replay and every full reset go through it,
    // as does leaving practice and the pause menu's full restart), never back
    // to a platformer checkpoint. Read by handleResetWithCheckpoints.
    bool g_resetFromStart = false;

    // The reset going on now came back to a state GucciBot still holds (its
    // newest checkpoint, or resetWithState's), which keepRestoredModes checks
    // the players against. Not a step back (its state is gone by then) or a
    // platformer checkpoint (GD's own). Set by loadFromCheckpoint.
    bool g_restoredOwnState = false;
    // The same for a step back, which goes to a stored tick instead.
    bool g_steppedBack = false;

#if !GB_NATIVE_ENGINE
    // The R / Ctrl+R restart keeping a held mouse or touch, off Windows
    // (GD's full restart is Ctrl+R: on 2.2081 handleKeypress checks the
    // dispatcher's Ctrl byte, +0x59, on R; 2.2091's loadDefaults binds
    // chord 0x10052, Ctrl+R, to action 10011 Full Reset. Shift+R is a plain
    // restart on 2.2081 and bound to nothing on 2.2091.)
    // (GBPortableRestartHold, at the end of this file; Windows does it with
    // the byte patch at UILayer::handleKeypress +0x12c, engine_updater.cpp, and
    // on 2.2091 with the ones in UILayer::handleAction, core/gd_addresses.hpp).
    // GD's restart key first forgets which touch holds each player's button
    // (m_p1TouchId = m_p2TouchId = -1), then resets the level. The hook keeps
    // the two IDs from before the key here, and resetLevel puts them back
    // before restoreHoldOnReset reads them.
#if GB_GEODE6 && !defined(GEODE_IS_WINDOWS)
#define GB_RESTART_KEY_FN "UILayer::handleAction"
#else
#define GB_RESTART_KEY_FN "UILayer::handleKeypress"
#endif
    struct RestartKeyHold {
        UILayer* ui = nullptr;  // set only while a key down is inside GB_RESTART_KEY_FN
        int p1 = -1;
        int p2 = -1;
        bool logged = false;
    } s_restartKeyHold;

    // From inside the restart key's GB_RESTART_KEY_FN: the touch IDs as they
    // were before the key. Nothing to do outside it, or when nothing was held.
    void putRestartKeyHoldBack(const char* where) {
        auto& h = s_restartKeyHold;
        if (!h.ui || (h.p1 == -1 && h.p2 == -1))
            return;
        if (h.ui->m_p1TouchId == h.p1 && h.ui->m_p2TouchId == h.p2)
            return;
        h.ui->m_p1TouchId = h.p1;
        h.ui->m_p2TouchId = h.p2;
        if (!h.logged) {
            h.logged = true;
            log::info("[GucciBot] Restart key: kept the held touch through " GB_RESTART_KEY_FN " ({}). "
                      "Logged once.",
                      where);
        }
    }
#endif
} // namespace

// The PlayLayer::onQuit hook's work, in its two halves (hooks/level_exit.hpp):
// GD's Edit exits run them too (hook_edit_exit.cpp).
namespace gucci::levelexit {

    void beforeQuit(PlayLayer* pl) {
        auto* gb = GucciEngine::get();
        // Absense's pathfinder stops on its own terms (it saves what it has),
        // and its look-ahead copies go before the PlayLayer does. A start
        // still waiting for this level goes too (absense/glue.hpp).
        absense::dropPendingStart();
        ::Bot::get()->pathfinder().onQuit();
        ::Bot::get()->trajectory().uninit();
        if (Pathfinder::get()->active)
            Pathfinder::get()->cancel();
        else if (gb->fwAnalyzing)
            gb->cancelAnalysis();
        // GucciBot (2026-11-24, 2.0.1): Calculate's walk back to where you
        // were stops here too, while the level is still current, as the
        // Calculate page's Stop does it (stopReturn): left in playback so the
        // macro isn't cut, with the prediction, the mute and the trail put
        // back. Left going, it ended on the next drawn frame with no level
        // (stepTrip), which put recording back on (an editor playtest then
        // started the recording over) and frame advance with it. A Calculate
        // run cancelled just above starts the walk back it had queued: that
        // one stops here as well.
        if (auto& fw = ::Bot::get()->frameWindow(); fw.returning())
            fw.stopReturn();
        if (gucci::SLRenderer::get()->isRecording())
            gucci::SLRenderer::get()->flushAndStop("the level was closed");
        // GD keeps this layer as PlayLayer::get() through the quit's fade: a
        // render started then (the Render page's Start) is refused.
        gucci::SLRenderer::get()->m_quittingLayer = pl;
        TrajectoryPredictionService::get().updatePreview(nullptr);
        // The agency map's nodes go with the level, as the other overlays'
        // do in their own onQuit hooks (it never had one).
        gbpf::detachAgencyDebug();
    }

    void afterQuit() {
        auto* gb = GucciEngine::get();
        gb->practiceFix.clearStoredFrames();
        gb->practiceFix.clearPlatformer(true);
        gb->practiceFix.removeAll();  // the level's objects are gone (see init)
        gb->practiceFix.m_advancedRandom.clear();
#if GB_GD_CHECKPOINT_POLL
        gucci::gdcheckpoints::clear();
#endif
        gb->replay.onExit();
        Autoclicker::get()->reset();
        playerbox::levelClosed();
        legacy::levelClosed();
    }

} // namespace gucci::levelexit

#if GB_GD_CHECKPOINT_POLL
// Practice checkpoints GD placed with its own code (hooks/gd_checkpoints.hpp).
namespace gucci::gdcheckpoints {

#if defined(GB_FORCE_PORTABLE)
    int g_bypass = 0;
#endif

    namespace {
        // The ones GucciBot took from GD's list, in the order it found them.
        // Each holds a reference of GucciBot's own, as storeCheckpoint's
        // retain does; GD's list keeps its own.
        std::vector<CheckpointObject*> s_adopted;
        bool s_loggedAdopt = false;
        bool s_loggedInTick = false;
        bool s_loggedDead = false;
        bool s_loggedDrop = false;

        bool adopted(CheckpointObject* cp) {
            return std::find(s_adopted.begin(), s_adopted.end(), cp) != s_adopted.end();
        }

        // GucciBot (2026-12-24): checkpoints GD made but hasn't stored as a
        // practice checkpoint yet, each with GucciBot's half from the moment
        // GD made it: its delayed auto checkpoint (m_pendingCheckpoint, stored
        // about 250 ticks later) and the platformer checkpoints touched before
        // practice mode went on. No reference is held; `made` (GD's count at
        // its making) tells a new one at a freed one's address apart.
        struct Early {
            SavedCheckpointState state;
            int made = 0;
        };
        std::vector<Early> s_early;

        // On one of GucciBot's lists already: its own checkpoints, and the
        // ones its resets hand GD for a moment (handleResetWithCheckpoints).
        bool known(GucciPracticeFix const& pf, CheckpointObject* cp) {
            if (adopted(cp))
                return true;
            if (pf.m_forcedState && pf.m_forcedState->m_checkpoint == cp)
                return true;
            for (auto const& s : pf.m_savedCheckpoints)
                if (s.m_checkpoint == cp)
                    return true;
            for (auto const& p : pf.m_platformerCheckpoints)
                if (p.first == cp)
                    return true;
            for (auto const& f : pf.m_storedFrames)
                if (f.state.m_checkpoint == cp)
                    return true;
            return false;
        }

        // One GD took out of its own list itself: out of GucciBot's too, so
        // no respawn goes back to it. Its object went with GD's delete; the
        // entry the backstep store keeps for it doesn't own it (saveCurrent),
        // and goes before GucciBot's reference does, as in removeCheckpoint.
        void dropRemoved(CCArray* gdList, GucciPracticeFix& pf) {
            for (size_t i = s_adopted.size(); i-- > 0;) {
                auto* cp = s_adopted[i];
                if (gdList->containsObject(cp))
                    continue;
                s_adopted.erase(s_adopted.begin() + static_cast<std::ptrdiff_t>(i));
                std::erase_if(pf.m_storedFrames,
                              [cp](StoredFrame const& f) { return !f.owned && f.state.m_checkpoint == cp; });
                std::erase_if(pf.m_savedCheckpoints,
                              [cp](SavedCheckpointState const& s) { return s.m_checkpoint == cp; });
                cp->release();
                if (!s_loggedDrop) {
                    s_loggedDrop = true;
                    log::info("[GucciBot] Checkpoint: GD removed one of its own checkpoints, so GucciBot did too. "
                              "Logged once.");
                }
            }
        }

        // One GD placed takes it back out of the level and GD's list, the way
        // GucciBot's removeCheckpoint takes one of its own out.
        void takeOut(PlayLayer* pl, CheckpointObject* cp) {
            if (auto* obj = cp->m_physicalCheckpointObject) {
                pl->removeObjectFromSection(obj);
                if (obj->m_glowSprite) {
                    obj->m_glowSprite->removeMeAndCleanup();
                    obj->m_glowSprite = nullptr;
                }
                obj->removeMeAndCleanup();
            }
            pl->m_checkpointArray->removeObject(cp); // GD's own reference goes with it
        }

        // Inside GD's update the node is where the player is and m_position
        // is a tick behind (gd_checkpoints.hpp): the saved player comes back
        // from m_position, so it gets the node's. Not for a locked player,
        // whose m_position GD doesn't copy over.
        void nodePosition(SavedPlayerCheckpoint& p) {
            if (!p.m_isLocked)
                p.m_position = p.m_ccPosition;
        }

        enum class Moment {
            Between, // between two updates: exact
            InTick,  // inside an update, at the start of the next tick: the net
        };

        Early* earlyOne(CheckpointObject* cp) {
            for (auto& e : s_early)
                if (e.state.m_checkpoint == cp && e.made == cp->m_commandIndex)
                    return &e;
            return nullptr;
        }

        // GucciBot (2026-12-24): GD makes these at the end of a tick too (the
        // 2.2081 Windows binary: update calls tryPlaceCheckpoint right before
        // processCheckpoints), so the look that saves a stored one is also the
        // right moment to keep GucciBot's half of one that isn't stored yet.
        void keepEarly(PlayLayer* pl, GucciPracticeFix& pf, Moment when) {
            auto* gdList = pl->m_checkpointArray;
            auto* pending = pl->m_player1->m_pendingCheckpoint;
            std::erase_if(s_early, [&](Early const& e) {
                auto* cp = e.state.m_checkpoint;
                return (cp != pending && !gdList->containsObject(cp)) || e.made != cp->m_commandIndex;
            });
            auto const keep = [&](CheckpointObject* cp) {
                if (!cp || earlyOne(cp) || known(pf, cp))
                    return;
                Early e;
                e.state = pf.createCheckpoint(cp, GucciEngine::get()->updater.getFrame());
                e.made = cp->m_commandIndex;
                if (when == Moment::InTick) {
                    nodePosition(e.state.m_player1);
                    nodePosition(e.state.m_player2);
                }
                s_early.push_back(e);
            };
            keep(pending);
            if (!pl->m_isPracticeMode)
                for (unsigned i = 0; i < gdList->count(); ++i)
                    keep(static_cast<CheckpointObject*>(gdList->objectAtIndex(i)));
        }

        void save(PlayLayer* pl, CheckpointObject* cp, Moment when) {
            auto* gb = GucciEngine::get();
            auto& pf = gb->practiceFix;
            // Made earlier than GD stored it: with the player and the frame of
            // then, as its level is. Not in the step-back store, which goes by
            // frame and is past that one.
            if (auto* e = earlyOne(cp)) {
                static bool s_logged = false;
                if (!s_logged) {
                    s_logged = true;
                    log::info("[GucciBot] Checkpoint: GD stored one it made earlier, at frame {} (now {}): saved "
                              "from that frame. Logged once.",
                              e->state.m_frameOffset, gb->updater.getFrame());
                }
                pf.m_savedCheckpoints.push_back(e->state);
                s_early.erase(s_early.begin() + (e - s_early.data()));
                return;
            }
            uint32_t const frame = gb->updater.getFrame();
            pf.saveCurrent(cp, frame);
            if (when == Moment::InTick) {
                // saveCurrent left this one last in both lists.
                for (auto* s : {pf.m_savedCheckpoints.empty() ? nullptr : &pf.m_savedCheckpoints.back(),
                                pf.m_storedFrames.empty() ? nullptr : &pf.m_storedFrames.back().state}) {
                    if (s && s->m_checkpoint == cp) {
                        nodePosition(s->m_player1);
                        nodePosition(s->m_player2);
                    }
                }
            }
            if (when == Moment::InTick && !s_loggedInTick) {
                s_loggedInTick = true;
                log::warn("[GucciBot] Checkpoint: GD placed one inside an update that ran on for more ticks (Lock "
                          "delta off?): saved at the start of the next tick (frame {}), with the player's node "
                          "position. Logged once.",
                          frame);
            }
            if (!s_loggedAdopt) {
                s_loggedAdopt = true;
                log::warn("[GucciBot] Checkpoint: GD placed one with its own code, past GucciBot's checkpoint "
                          "hooks: saved it from GD's list instead (frame {}), so respawns keep the frame. Logged "
                          "once.",
                          frame);
            }
        }

        // The ones in GD's list GucciBot hasn't got: saved now, or taken back
        // out for a dead player.
        void adopt(PlayLayer* pl, Moment when) {
            auto* gb = GucciEngine::get();
            if (!gb->enabled || !pl || !pl->m_checkpointArray || !pl->m_player1 || !pl->m_player2)
                return;
            // The level is closing (its onQuit or an Edit exit ran beforeQuit):
            // GucciBot emptied its lists there, but GD keeps this layer as
            // PlayLayer::get(), with its checkpoint list and practice mode, and
            // goes on updating it through the quit's fade. A checkpoint saved
            // from it then could never be used, and its reference was never
            // given back (2.0.2 lane's quit probes).
            if (pl == gucci::SLRenderer::get()->m_quittingLayer)
                return;
            auto* gdList = pl->m_checkpointArray;
            keepEarly(pl, gb->practiceFix, when);
            // Nothing new: GD's list is the adopted ones, in order (GD adds at
            // the end and takes from either end). Always so where the hooks
            // see every checkpoint: both are empty there.
            if (gdList->count() == s_adopted.size()) {
                unsigned i = 0;
                while (i < s_adopted.size() && gdList->objectAtIndex(i) == s_adopted[i])
                    ++i;
                if (i == s_adopted.size())
                    return;
            }
            auto& pf = gb->practiceFix;
            dropRemoved(gdList, pf);
            if (!pl->m_isPracticeMode)
                return;
            for (unsigned i = 0; i < gdList->count();) {
                auto* cp = static_cast<CheckpointObject*>(gdList->objectAtIndex(i));
                if (!cp || known(pf, cp)) {
                    ++i;
                    continue;
                }
                // GucciBot's markCheckpoint places none for a dead player, nor
                // inside GD's end animation; GD's checks player 1's death
                // only. Taken back out of GD's list as well, so a respawn goes
                // where GucciBot's list says.
                if (pl->m_player1->m_isDead || pl->m_player2->m_isDead || pl->m_levelEndAnimationStarted) {
                    takeOut(pl, cp);
                    if (!s_loggedDead) {
                        s_loggedDead = true;
                        log::info("[GucciBot] Checkpoint: GD placed one for a player who is dead or done with the "
                                  "level; GucciBot doesn't save those, so it went from GD's list too. Logged once.");
                    }
                    continue;
                }
                cp->retain();
                s_adopted.push_back(cp);
                save(pl, cp, when);
                ++i;
            }
        }
    } // namespace

    void sync(PlayLayer* pl) {
        adopt(pl, Moment::Between);
    }

    void syncInTick(PlayLayer* pl) {
        adopt(pl, Moment::InTick);
    }

    void forget(PlayLayer* pl, CheckpointObject* cp) {
        auto const it = std::find(s_adopted.begin(), s_adopted.end(), cp);
        if (it == s_adopted.end())
            return;
        s_adopted.erase(it);
        if (pl && pl->m_checkpointArray)
            pl->m_checkpointArray->removeObject(cp); // GD's own reference goes with it
    }

    void clear() {
        s_adopted.clear();
        s_early.clear();
    }

} // namespace gucci::gdcheckpoints
#endif // GB_GD_CHECKPOINT_POLL

// GucciBot (2026-12-27): GD's end animation is a set of actions on the players
// that ends by calling levelComplete, and GD's reset leaves them running. In GD
// nothing starts over while it plays (the restart key does nothing without the
// pause button on screen), but the pathfinder going back and Step back do. The
// animation then went on in an attempt after it and completed that one, a real
// 100% if the bot was off by then. So it ends with the attempt it belongs to,
// also with the bot switched off in between. (GD raises this flag as the
// animation starts, a platformer level's too, and clears it in its reset.)
static void stopEndAnimation(PlayLayer* pl) {
    if (!pl->m_levelEndAnimationStarted)
        return;
    for (auto* player : {pl->m_player1, pl->m_player2})
        if (player)
            player->stopAllActions();
}

class $modify(GB7PlayLayer, PlayLayer) {
    // GucciBot (2026-12-22): GucciBot's reset goes around every other mod's.
    // Its checkpoints stay out of GD's own list (m_checkpointArray); the one a
    // respawn goes back to is only in there while resetLevel below runs GD's
    // reset. A mod whose reset hook went around this one found no checkpoint
    // there, before or after, so a practice respawn looked like a start from
    // the start position (see keepRestoredModes, engine_core.cpp). Inside this
    // one it finds the checkpoint, as it does without GucciBot. With no number
    // of its own, this hook was level with most mods' and their order was
    // down to how they loaded.
    static void onModify(auto& self) {
        (void)self.setHookPriorityPre("PlayLayer::resetLevel", Priority::First - 1);
    }

    struct Fields {
        // Hide percentage took GD's percentage label down, so switching it
        // off puts the label back (and only then: GD's own option decides).
        bool m_hidPercent = false;
        // ...and Hide attempts the same way: off left the label hidden until
        // the next reset (in-game check, 2026-11-15).
        bool m_hidAttempts = false;
        // No reset yet: the next one is the level opening.
        bool m_opening = true;
    };

    CheckpointObject* markCheckpoint() {
        if (!GucciEngine::get()->enabled || gucci::gdcheckpoints::bypassPlacing())
            return PlayLayer::markCheckpoint();
        // Silicate's guards: no checkpoint for a player who is already dead,
        // and the checkpoint's own object is activated like GD's would be.
        // Nor inside GD's end animation, where nothing goes on from one (see
        // tickStartWork, engine_updater.cpp).
        if (m_player1->m_isDead || m_player2->m_isDead || m_levelEndAnimationStarted)
            return nullptr;
        auto* cp = createCheckpoint();
        storeCheckpoint(cp);
        if (cp && cp->m_physicalCheckpointObject)
            cp->m_physicalCheckpointObject->activateObject();
        return cp;
    }

    void storeCheckpoint(CheckpointObject* obj) {
        if (!GucciEngine::get()->enabled || gucci::gdcheckpoints::bypassPlacing())
            return PlayLayer::storeCheckpoint(obj);
        auto* gb = GucciEngine::get();
        obj->retain();
        addToSection(obj->m_physicalCheckpointObject);
        if (this->m_activatedCheckpoint) {
            gb->practiceFix.m_platformerCheckpoints.push_back(
                std::make_pair(obj, this->m_activatedCheckpoint));
            return;
        }
        // Captured here, in the same instant GD built `obj`, and labelled with
        // the current frame -- exactly what Calculate's snapshots do, and those
        // restore exactly. The checkpoint key reaches this through
        // queueCheckpointHook (below), which places it in the frozen tick
        // between physics steps, so the state is settled.
        //
        // This used to capture the player two ticks AFTER GD built its
        // checkpoint (a deferral that compensated for GD placing it mid-tick).
        // GD's checkpoint holds the level -- moving objects, triggers -- so a
        // respawn put the level back at one moment and the player at another.
        // Macros recorded through such a respawn broke a little after it:
        // Supersonic (the dual), Solar Flare (the ship), Silent Clubstep (the
        // drop), 79 to 164 frames past the checkpoint each time.
        gb->practiceFix.saveCurrent(obj, gb->updater.getFrame());
    }

    void loadFromCheckpoint(CheckpointObject* obj) {
        if (!GucciEngine::get()->enabled)
            return PlayLayer::loadFromCheckpoint(obj);
        auto& pf = GucciEngine::get()->practiceFix;
        // Checked before everything else: when m_forcedState is set, a caller
        // (resetWithState) has named the exact state to come back to, so any
        // other branch winning here would restore the wrong one. Silicate
        // checks it first in this function too.
        if (pf.m_forcedState) {
            PlayLayer::loadFromCheckpoint(pf.m_forcedState->m_checkpoint);
            pf.applyCheckpoint(*pf.m_forcedState);
            g_restoredOwnState = true;
            return;
        }
        if (pf.m_loadCheckpoint) {
            pf.restorePreviousFrame([this](auto* cp) {
                this->PlayLayer::loadFromCheckpoint(cp);
            });
            g_steppedBack = true;
            pf.m_hasDiedNormally = false;
            return;
        }
        if (pf.m_savedCheckpoints.empty()) {
            PlayLayer::loadFromCheckpoint(obj);
            return;
        }
        if (pf.m_shouldLoadPlatformer) {
            PlayLayer::loadFromCheckpoint(pf.m_platformerCheckpoints.back().first);
            return;
        }
        auto cp = pf.m_savedCheckpoints.back();
        pf.clearStoredFrames();
        // Belt and braces after issue #7: a saved checkpoint should always
        // carry a live object, but handing GD a null one crashes inside its
        // own loadFromCheckpoint where the cause is invisible. Fall back to
        // the checkpoint GD passed instead.
        if (!cp.m_checkpoint) {
            log::warn("[GucciBot] checkpoint restore: saved checkpoint had no object, "
                      "falling back to the one GD supplied");
            PlayLayer::loadFromCheckpoint(obj);
            return;
        }
        PlayLayer::loadFromCheckpoint(cp.m_checkpoint);
        pf.applyLatest();
        g_restoredOwnState = true;
    }

    void removeCheckpoint(bool p0) {
        if (!GucciEngine::get()->enabled || gucci::gdcheckpoints::bypassRemoving())
            return PlayLayer::removeCheckpoint(p0);
        auto& pf = GucciEngine::get()->practiceFix;
        if (pf.m_savedCheckpoints.empty())
            return;
        auto& cp = pf.m_savedCheckpoints.back();
        auto* gone = cp.m_checkpoint;
        if (!gone) {
            pf.m_savedCheckpoints.pop_back();
            return;
        }
        // saveCurrent also filed this checkpoint in the backstep store, as an
        // entry that doesn't own it. The release below frees the object, so
        // that entry goes too: left in, a step back onto it handed GD a freed
        // checkpoint. The store keeps a one-tick gap there, which only means
        // one step back moves two ticks at that spot.
        std::erase_if(pf.m_storedFrames, [gone](StoredFrame const& f) {
            return !f.owned && f.state.m_checkpoint == gone;
        });
        auto* obj = gone->m_physicalCheckpointObject;
        removeObjectFromSection(obj);
        if (obj->m_glowSprite) {
            obj->m_glowSprite->removeMeAndCleanup();
            obj->m_glowSprite = nullptr;
        }
        obj->removeMeAndCleanup();

#if GB_GD_CHECKPOINT_POLL
        // One GucciBot took from GD's own list comes out of it too
        // (hooks/gd_checkpoints.hpp).
        gucci::gdcheckpoints::forget(this, gone);
#endif
        gone->release();
        pf.m_savedCheckpoints.pop_back();
    }

    void removeAllCheckpoints() {
        if (!GucciEngine::get()->enabled || gucci::gdcheckpoints::bypassRemoving())
            return PlayLayer::removeAllCheckpoints();
        if (GucciEngine::get()->updater.m_fullReset)
            return;
        while (!GucciEngine::get()->practiceFix.m_savedCheckpoints.empty())
            removeCheckpoint(false);
    }

    bool init(GB_PLAYLAYER_INIT_PARAMS) {
        auto* gb = GucciEngine::get();
        // GucciBot (2026-10-23): Silicate's PlayLayer::init and onQuit both
        // clear the practice fix's lists of the level's objects (removeAll);
        // the port never called it. Every advanced random trigger adds a
        // pointer into itself as a level loads (hook_randtriggergameobject.cpp),
        // so the next level's first reset wrote its seed through the last
        // level's freed triggers (updateRandomSeedOnReset) - the crash of
        // 2026-10-23 08:05 reopening ORBIT, and heap damage where it did not
        // crash. Before the enabled check: the triggers add themselves either
        // way.
        gb->practiceFix.removeAll();
        gb->practiceFix.m_advancedRandom.clear();
#if GB_GD_CHECKPOINT_POLL
        gucci::gdcheckpoints::clear();
#endif
        gucci::SLRenderer::get()->m_quittingLayer = nullptr;  // a new level (see onQuit)
        ++gucci::SLRenderer::get()->m_levelGen;  // and a new one for drawScene's check
        // Layout mode takes the levels opened with it on, for as long as
        // they're open (GucciBot.hpp, layoutLevel). Before the enabled check:
        // a level opened with the bot switched off isn't one.
        gb->layoutLevel = gb->enabled && gb->layoutMode;
        if (!gb->enabled)
            return PlayLayer::init(GB_PLAYLAYER_INIT_ARGS);

        gb->practiceFix.clearStoredFrames();
        gb->practiceFix.clearPlatformer(false);
        // Absense's look-ahead copies belong to the last level's scene.
        if (::Bot::get()->trajectory().exists())
            ::Bot::get()->trajectory().uninit();

        // A new level's attempts start from none (countGdAttempts); GD's
        // first one, if it counts it during init, is counted just below.
        g_attemptsSeen = 0;
        if (!PlayLayer::init(GB_PLAYLAYER_INIT_ARGS))
            return false;
        countGdAttempts(this, !gb->isPlaying());

        m_clickOnSteps = false;
        m_clickBetweenSteps = false;

        // Force platformer: the level plays as a platformer level. GD settles
        // this once, while the level loads, so it takes the levels opened with
        // the switch on. Safe mode counts it as a cheat (forcedPlatformer).
        gb->forcedPlatformer = false;
        if (gb->hackForcePlatformer && !m_isPlatformer) {
            m_isPlatformer = true;
            if (m_player1)
                m_player1->togglePlatformerMode(true);
            if (m_player2)
                m_player2->togglePlatformerMode(true);
            if (m_uiLayer)
                m_uiLayer->togglePlatformerMode(true);
            gb->forcedPlatformer = true;
        }

        TrajectoryPredictionService::get().updatePreview(this);
        gb->updater.m_frameOnLastAttempt = 0;
        gb->updater.m_lastTfp = 0.0f;
        gb->m_levelLength = m_levelLength;

        return true;
    }

    void onQuit() {
        gucci::levelexit::beforeQuit(this);
        PlayLayer::onQuit();
        gucci::levelexit::afterQuit();
    }

    void delayedResetLevel() {
        auto* gb = GucciEngine::get();
        if (gb->updater.m_canDie)
            gb->updater.m_inputIsDeath = true;
        PlayLayer::delayedResetLevel();
    }

    void fullReset() {
        auto* gb = GucciEngine::get();
        if (!gb->enabled)
            return PlayLayer::fullReset();
        auto& upd = gb->updater;
        if (upd.m_canDie) {
            upd.m_fullReset = true;
            m_gameState.m_totalTime = 0.0;
            m_gameState.m_levelTime = 0.0;
            m_player1->m_totalTime = 0.0;
            m_player2->m_totalTime = 0.0;
            m_attempts = 0;
            m_jumps = 0;
            m_objectsDeactivated = true;
            m_freezeStartCamera = true;
            gb->practiceFix.clearPlatformer(true);
            resetLevel();
        } else if (upd.m_expectsDeath) {
            if (auto* ell = getChildByType<EndLevelLayer>(0))  // see resetLevel
                ell->removeFromParent();
            m_gameState.m_totalTime = 0.0;
            m_gameState.m_levelTime = 0.0;
            m_player1->m_totalTime = 0.0;
            m_player2->m_totalTime = 0.0;
            m_attempts = 0;
            m_jumps = 0;
            m_objectsDeactivated = true;
            m_freezeStartCamera = true;
            gb->practiceFix.clearPlatformer(true);
            resetLevel();
        } else {
            // A full reset is a restart from the start. GD's fullReset calls
            // resetLevelFromStart (hooked below) on Windows 2.2081; set here as
            // well in case a build of GD inlines that call into fullReset, where
            // the hook would never run and the reset could land on a platformer
            // checkpoint.
            bool const was = g_resetFromStart;
            g_resetFromStart = true;
            PlayLayer::fullReset();
            g_resetFromStart = was;
            gb->practiceFix.clearPlatformer(true);
            upd.m_frameOnLastAttempt = 0;
        }
    }

    void checkIfResetWasExpected(uint64_t deathFrame) {
        auto* gb = GucciEngine::get();
        while (auto input = gb->replay.getNextInput((uint32_t)deathFrame)) {
            if (input->m_type == gb::ActionType::Death)
                gb->updater.m_expectsDeath = true;
            else
                break;
        }
    }

    bool handleResetWithCheckpoints(uint64_t deathFrame) {
        auto* gb = GucciEngine::get();
        auto& pf = gb->practiceFix;
        auto& upd = gb->updater;

        if (gb->isRecording())
            log::info("[IDEATH] rec death @{} canDie={} expectsDeath={} inputIsDeath={} "
                      "fullReset={} hasCK={} stored={}",
                      deathFrame,
                      upd.m_canDie,
                      upd.m_expectsDeath,
                      upd.m_inputIsDeath,
                      upd.m_fullReset,
                      !pf.m_savedCheckpoints.empty(),
                      pf.m_storedFrames.size());

        // The other half of the m_forcedState mechanism (see
        // GucciPracticeFix::resetWithState). First for the same reason it is
        // first in loadFromCheckpoint: a named state beats every heuristic
        // below it. Note this function's branch order is load-bearing -- it is
        // where the 233->107 bug lived, CLAUDE.md section 4 -- so this goes in
        // front of the existing chain rather than somewhere inside it, and
        // changes nothing about the order of what follows.
        if (pf.m_forcedState && pf.m_forcedState->m_checkpoint) {
            upd.m_frameOnLastAttempt = pf.m_forcedState->m_frameOffset;
            m_checkpointArray->addObject(pf.m_forcedState->m_checkpoint);
            return true;
        }
        if (!pf.m_savedCheckpoints.empty() && !pf.m_isBackstep && !upd.m_canDie) {
            upd.m_frameOnLastAttempt = pf.m_savedCheckpoints.back().m_frameOffset;
            m_checkpointArray->addObject(pf.m_savedCheckpoints.back().m_checkpoint);
            return true;
        }
        if (upd.m_canDie || (upd.m_expectsDeath && !gb->isRecording())) {
            if (!pf.m_platformerCheckpoints.empty()) {
                upd.m_frameOnLastAttempt = deathFrame + 1;
                m_checkpointArray->addObject(pf.m_platformerCheckpoints.back().first);
                pf.m_shouldLoadPlatformer = true;
                return true;
            }
            upd.m_frameOnLastAttempt = deathFrame + 1;
            return false;
        }
        if (pf.m_loadCheckpoint && !pf.m_storedFrames.empty()) {
            // The entry restorePreviousFrame is about to apply.
            upd.m_frameOnLastAttempt = pf.m_storedFrames.back().frame;
            m_checkpointArray->addObject(pf.m_storedFrames.back().state.m_checkpoint);
            return true;
        }
        // Plain play (no recording, no macro playing, nothing of GucciBot's
        // own resetting): a death or a restart after a platformer checkpoint
        // goes back to that checkpoint, as plain GD does. GucciBot's
        // storeCheckpoint keeps platformer checkpoints out of GD's own list
        // (m_checkpointArray), so before this every death in plain play went
        // back to the level start. Recording and playback are untouched:
        // there a plain death is a restart from the start, as in Silicate.
        // A restart from the start (resetLevelFromStart) still is one.
        // Last on purpose: the order of the branches above is load-bearing
        // (CLAUDE.md section 4), and this one only takes what none of them
        // took. Safe mode keeps the attempt's cheat mark through this respawn
        // (noteCheckpointRespawn in resetLevel).
        if (!pf.m_platformerCheckpoints.empty() && !g_resetFromStart && !gb->isRecording() &&
            !gb->isPlaying() && !engineReset(gb)) {
            // The frame carries on from the death, as the intentional path
            // does; nothing records in plain play.
            upd.m_frameOnLastAttempt = deathFrame + 1;
            m_checkpointArray->addObject(pf.m_platformerCheckpoints.back().first);
            pf.m_shouldLoadPlatformer = true;
            return true;
        }
        upd.m_frameOnLastAttempt = 0;
        pf.clearPlatformer(true);
        return false;
    }

    // See g_resetFromStart.
    void resetLevelFromStart() {
        if (!GucciEngine::get()->enabled)
            return PlayLayer::resetLevelFromStart();
        bool const was = g_resetFromStart;
        g_resetFromStart = true;
        PlayLayer::resetLevelFromStart();
        g_resetFromStart = was;
    }

    void updateRandomSeedOnReset() {
        auto* gb = GucciEngine::get();
        auto& rs = gb->replay;
        // GD's fast-rand state, worked on here and written back at the end
        // (core/platform.hpp: the global on Windows, GD's own get/set
        // functions elsewhere).
        uint64_t state = readGdRandom();

        // Plain play (no macro recording or playing, no Calculate run): GD's
        // own random, as without GucciBot (Nigel, 2026-11-02). Pinning the
        // stored seed here made every Random trigger, shake and random teleport
        // pick the same way on every attempt: the Demonlist's "Random Seed" /
        // "Seed Master", both Not Allowed. GD's random state and its variance
        // table are left alone, and GucciBot's own random sources (the Random
        // trigger, shake and teleport hooks draw from them) get a fresh seed
        // each attempt, from GD's random and the clock. A reset to a kept
        // state (the judge, the pathfinder's step back) is not a new attempt
        // and keeps the old handling below.
        if (gb->isIdle() && !gb->analyzerOwnsRun() && !gb->practiceFix.m_forcedState) {
            uint64_t const fresh =
                (state ^ static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count())) *
                0x9E3779B97F4A7C15ull;
            rs.m_startingSeedThisAttempt = fresh >> 16;
            rs.m_shakeRandomState = rs.m_startingSeedThisAttempt & 0x7FFF;
            rs.m_teleportRandomState = rs.m_startingSeedThisAttempt & 0x7FFF;
            gb->practiceFix.reseedAdvancedRandom(rs.m_startingSeedThisAttempt);
            rs.m_seedsNotMacros = true;  // playback starting in this attempt puts the macro's in
            return;
        }
        rs.m_seedsNotMacros = false;

        // GucciBot (2026-12-22): m_expectsDeath is a playback at a death or
        // restart that's part of the macro, and at a death the seed was
        // replaced with GD's random state of that moment (processReplayAction).
        // The recording never did that: its next attempt had the macro's seed
        // again. So an Advanced Random trigger, a random teleport or a shake
        // after such a death went another way than recorded. Under the start
        // rules the macro's seed it is, for both.
        bool const underRules = rs.m_startRules > 0;
        if (!gb->updater.m_expectsDeath || underRules)
            rs.m_startingSeedThisAttempt = rs.m_startingSeed;

        // Every random source this attempt will consume is re-derived from the
        // attempt seed here, so two runs of the same macro take the same
        // branches through Random triggers and the same teleport/shake draws.
        rs.m_shakeRandomState = rs.m_startingSeedThisAttempt & 0x7FFF;
        rs.m_teleportRandomState = rs.m_startingSeedThisAttempt & 0x7FFF;
        gb->practiceFix.reseedAdvancedRandom(rs.m_startingSeedThisAttempt);

        // GD's per-object variance table (what move/rotate/scale triggers with
        // variance read through m_varianceIndex), refilled from the seed.
        // Silicate does this on every fresh recorded attempt and on every
        // playback reset; GucciBot's port hashed each object's index from the
        // seed (processMoveActionsStep) but never refilled the table it
        // indexes, so the values themselves were whatever GD last left there
        // -- not tied to the macro's seed at all.
        auto const seedVariance = [this](uint64_t varianceState) {
            for (auto& v : m_varianceValues) {
                v = (float)(varianceState & 0xFFFF) / 32768.0 - 1.0;
                varianceState = 214013 * varianceState + 2531011;
            }
        };

        if (gb->isRecording()) {
            // RNG Lock -- Silicate's Override Seed. The card and its seed box
            // were in the GUI but nothing ever read them; this is where
            // Silicate applies it.
            if (gb->rngLocked)
                state = gb->rngSeedVal;

            rs.m_startingSeedThisAttempt = state;
            // A reset that forces a kept state (PracticeFix::resetWithState, the
            // Absense pathfinder's kept-state restore) is a step back inside the
            // same attempt, not a fresh one: reseeding there gave the macro a
            // seed its earlier ticks were not played under, and a cold replay
            // of a level with random triggers or variance went another way.
            if (gb->practiceFix.m_savedCheckpoints.empty() && !gb->practiceFix.m_loadCheckpoint &&
                !gb->practiceFix.m_forcedState && !gb->updater.m_canDie) {
                state = 214013 * state + 2531011;
                rs.m_startingSeed = state;
                rs.m_startingSeedThisAttempt = state;
                // Shake, teleport and Advanced Random were seeded above from
                // the previous seed; playback seeds them from this one, the
                // seed the macro saves, so they're seeded again from it here.
                rs.m_shakeRandomState = state & 0x7FFF;
                rs.m_teleportRandomState = state & 0x7FFF;
                gb->practiceFix.reseedAdvancedRandom(state);
                seedVariance(state);
            } else if (gb->updater.m_canDie && underRules) {
                // GucciBot (2026-12-22): an intentional death or restart, the
                // recording's side of the above: what its playback does here.
                state = rs.m_startingSeed;
                rs.m_startingSeedThisAttempt = state;
                seedVariance(state);
            }
        } else {
            state = rs.m_startingSeedThisAttempt;
            seedVariance(state);
        }
        writeGdRandom(state);
    }

    void restoreHoldOnReset(uint64_t deathFrame) {
        auto* gb = GucciEngine::get();
        auto& rs = gb->replay;
        auto& upd = gb->updater;

        m_queuedButtons.clear();
        // GucciBot (2026-11-01): the judge (gucci_sim_vs_real) putting the
        // game back to the state it saved, which already holds the button as
        // it was (SavedPlayerCheckpoint keeps m_holdingButtons and the
        // buffered press). The judge runs idle, so this synced the button to
        // the mouse below and let go of it: every script after the first at a
        // spot started with the button up. Nothing else calls judge::run.
        if (absense::judge::active())
            return;

        if (gb->isPlaying()) {
            // Not after a step back: the stored tick put back what the macro
            // held then, and its next input is the release. Let go of here, a
            // ship stepped back into the middle of a hold flew on without it.
            if (gb->practiceFix.m_savedCheckpoints.empty() && !gb->practiceFix.m_isBackstep) {
                m_player1->releaseAllButtons();
                m_player2->releaseAllButtons();
            }
            if (upd.m_expectsDeath) {
                while (auto inp = rs.getCurrentQueuedInput()) {
                    if (inp->m_frame == (uint32_t)deathFrame)
                        rs.advanceInputIndex();
                    else
                        break;
                }
            }
            upd.m_canDie = false;
            upd.m_inputIsDeath = false;
            upd.m_expectsDeath = false;
            // Not while anticroom's analyzer is mid-restore: it is putting the
            // player back to a captured state, and replaying queued buttons on
            // top of that would apply inputs it did not ask for.
            if (!::Bot::get()->frameWindow().isRestoring())
                processQueuedButtons(0.0, true);
            upd.m_tpsOverflow = 0.0;
            return;
        }

        if (gb->isRecording()) {
            // Absense's pathfinder going back (its backwards step or a kept
            // state): the loaded frame already put back exactly what was held,
            // and the replay was cut at that tick with it. Syncing to the mouse
            // here would release the hold (recording it) and the next input
            // would press again -- a fresh click that re-arms the jump buffer
            // next to an orb. (Absense's hooks/PlayLayer.cpp.)
            if (::Bot::get()->pathfinder().drivesGame() &&
                (gb->practiceFix.m_loadCheckpoint || gb->practiceFix.m_forcedState)) {
                rs.m_lastInputs.clear();
                return;
            }
            if (upd.m_canDie) {
                m_player1->releaseAllButtons();
                m_player2->releaseAllButtons();
                return;
            }

            if (m_player1->m_isDead || m_player2->m_isDead) {
                m_player1->releaseAllButtons();
                m_player2->releaseAllButtons();
                return;
            }

            bool p1H = m_uiLayer->m_p1Jumping || m_uiLayer->m_p1TouchId != -1;
            bool p2H = m_uiLayer->m_p2Jumping || m_uiLayer->m_p2TouchId != -1;
            // GucciBot (2026-10-23): UILayer keeps these by button side, and GD
            // hands a side to the other player under Flip 2-Player Controls
            // only outside platformer (see sideFor). In a 1-player level the
            // swap changes nothing: both sides are player 1's.
            if (rs.hasFlippedControls() && !m_isPlatformer)
                std::swap(p1H, p2H);
            p1H |= p2H && !m_levelSettings->m_twoPlayerMode;

            // Each player is put back on the side that moves it: sideFor in a
            // 2-player level (playerFlipped outside platformer, the player's
            // own side in one, where playerFlipped reached the other player),
            // and as before in a 1-player level.
            auto check = [&](bool held, int button, bool p2) {
                int idx = p2 ? 2 : 1;
                auto* p = (idx == 1) ? m_player1 : m_player2;
                bool const side = m_levelSettings->m_twoPlayerMode ? rs.sideFor(this, p2)
                                                                   : rs.playerFlipped(p2);
                if (held != (bool)p->m_holdingButtons[button]) {
                    // GucciBot (2026-11-10): player 2 outside the dual. GD's
                    // handleButton doesn't reach it there, so a queued release
                    // never landed and a hold a playback left on player 2
                    // outlived the reset (Record from Off then recorded it at
                    // frame 1). Not recorded, so only where playback does
                    // the same: its reset releases both players only with no
                    // saved practice checkpoints (the playing branch above).
                    if (p2 && !held && !m_gameState.m_isDualMode && gb->practiceFix.m_savedCheckpoints.empty())
                        p->releaseButton(static_cast<PlayerButton>(button));
                    else
                        queueButton(button, held, side, 0.0);
                }
            };
            check(p1H, 1, false);
            // Platformer also has to put the held DIRECTION back, not just the
            // jump. Ported from Silicate 2026-09-22 along with the state that
            // feeds it -- updatePlatformerInputs was a no-op stub, so these
            // were never tracked and a restore left the player standing still.
            // updatePlatformerInputs keeps them by button side, which in a
            // platformer is the player's own: GD doesn't flip sides there.
            if (m_isPlatformer) {
                auto& pf = gb->practiceFix;
                check(pf.m_p1Left, 2, false);
                check(pf.m_p1Right, 3, false);
            }
            if (m_levelSettings->m_twoPlayerMode) {
                check(p2H, 1, true);
                if (m_isPlatformer) {
                    auto& pf = gb->practiceFix;
                    check(pf.m_p2Left, 2, true);
                    check(pf.m_p2Right, 3, true);
                }
            }
            rs.m_lastInputs.clear();
        }

        if (!gb->isRecording() && !gb->isPlaying()) {
            bool p1H = m_uiLayer->m_p1Jumping || m_uiLayer->m_p1TouchId != -1;
            bool p2H = m_uiLayer->m_p2Jumping || m_uiLayer->m_p2TouchId != -1;
            // By button side, swapped only where GD flips sides (see the
            // recording branch above).
            if (rs.hasFlippedControls() && !m_isPlatformer)
                std::swap(p1H, p2H);
            p1H |= p2H && !m_levelSettings->m_twoPlayerMode;

            // On the side that moves each player, as in the recording branch.
            auto check = [&](bool held, int button, bool p2) {
                int idx = p2 ? 2 : 1;
                auto* p = (idx == 1) ? m_player1 : m_player2;
                bool const side = m_levelSettings->m_twoPlayerMode ? rs.sideFor(this, p2)
                                                                   : rs.playerFlipped(p2);
                if (held != (bool)p->m_holdingButtons[button]) {
                    // GucciBot (2026-11-10): player 2 outside the dual. GD's
                    // handleButton doesn't reach it there, so a queued release
                    // never landed and a hold a playback left on player 2
                    // outlived the reset (Record from Off then recorded it at
                    // frame 1). Not recorded: playback's reset releases both.
                    if (p2 && !held && !m_gameState.m_isDualMode)
                        p->releaseButton(static_cast<PlayerButton>(button));
                    else
                        queueButton(button, held, side, 0.0);
                }
            };
            check(p1H, 1, false);
            // Platformer also has to put the held DIRECTION back, not just the
            // jump. Ported from Silicate 2026-09-22 along with the state that
            // feeds it -- updatePlatformerInputs was a no-op stub, so these
            // were never tracked and a restore left the player standing still.
            // By button side, which in a platformer is the player's own.
            if (m_isPlatformer) {
                auto& pf = gb->practiceFix;
                check(pf.m_p1Left, 2, false);
                check(pf.m_p1Right, 3, false);
            }
            if (m_levelSettings->m_twoPlayerMode) {
                check(p2H, 1, true);
                if (m_isPlatformer) {
                    auto& pf = gb->practiceFix;
                    check(pf.m_p2Left, 2, true);
                    check(pf.m_p2Right, 3, true);
                }
            }
        }
    }

    void addDeathInput(uint64_t deathFrame) {
        auto* gb = GucciEngine::get();
        if (!gb->updater.m_canDie)
            return;
        auto type = gb->updater.m_inputIsDeath ? gb::ActionType::Death
                    : gb->updater.m_fullReset  ? gb::ActionType::RestartFull
                                               : gb::ActionType::Restart;
        gb->replay.m_actionAtom.addAction((uint32_t)deathFrame, type, false, false);
    }

    void intentionalResetDone() {
        auto& upd = GucciEngine::get()->updater;
        upd.m_canDie = false;
        upd.m_inputIsDeath = false;
        upd.m_expectsDeath = false;
        upd.m_fullReset = false;
        upd.m_tpsOverflow = 0.0;
    }

    void resetLevel() {
        // No Assistant Access tool runs inside a reset: the checkpoint refresh
        // below runs the scheduler, and a tool that reset the level from there
        // crashed GD (mcp::Server::Hold).
        gucci::mcp::Server::Hold mcpHold;
        gucci::mcp::Server::Busy mcpBusy;  // and nothing queued for later ends the level here
        stopEndAnimation(this);
        GucciEngine::get()->updater.m_resetCount++;
        GucciEngine::get()->updater.m_runningTick.forget();
        // Presses still waiting for their tick belong to the attempt that
        // just ended.
        scbf::LiveRecorder::get().reset();
        // anticroom: a reset starts a new attempt, so any input the CBF engine
        // was holding for a split belongs to the old one. Not during analysis,
        // which resets constantly and owns the engine's state itself.
        if (!::Bot::get()->frameWindow().running())
            cbf::Engine::get()->reset();
        auto* gb = GucciEngine::get();
        if (!gb->enabled) {
            m_player1->releaseAllButtons();
            m_player2->releaseAllButtons();
            return PlayLayer::resetLevel();
        }
        pausehold::beforeReset(this);
#if !GB_NATIVE_ENGINE
        // The R key's restart: GD has just forgotten the held touches
        // (GBPortableRestartHold). Windows never forgets them (its byte patch).
        putRestartKeyHoldBack("PlayLayer::resetLevel");
#endif
#if GB_GD_CHECKPOINT_POLL
        // One GD placed with its own code since the last update (a press it
        // took itself, then the restart key) is saved before the reset
        // changes anything (hooks/gd_checkpoints.hpp).
        gucci::gdcheckpoints::sync(this);
#endif

        // GD's end screen, by its type: the ID "EndLevelLayer" is only there
        // when the geode.node-ids mod is installed, so without it a macro's
        // restart after a completion left the end screen over the level.
        // (Silicate's 2.2091 release finds it by type too.)
        if (auto* ell = getChildByType<EndLevelLayer>(0))
            ell->removeFromParent();

        m_practiceMusicSync = true;
        gb->replay.m_restartToPlay = false;  // this one serves
        auto& upd = gb->updater;
        // The attempt GD's counter starts in this reset is counted after it
        // (countGdAttempts), unless GucciBot made the reset for itself.
        bool const countsAttempt = !engineReset(gb) && !gb->isPlaying();
        upd.m_tpsOverflow = 0.0;
        upd.m_drawnTime = {};
        upd.m_respawnTimer = gb->hackRespawnInstant ? 0 : 2;
        upd.incrementFrame();
        if (upd.m_logFrameIncrements)
            logFrameIncrement("resetLevel", upd.getFrame());
        uint64_t deathFrame = upd.getFrame();
#if !GB_NATIVE_ENGINE
        // GucciBot (2026-12-22): the tick a player dies in has been counted by
        // now here (tickSettledWork runs before its collisions), and on
        // Windows it hasn't. So a death that's part of a macro was saved one
        // frame later here, and after it a macro from the other build played
        // a tick off. Under the start rules it's the frame Windows gives it.
        if (m_playerDied && gb->replay.m_startRules > 0)
            deathFrame = upd.m_deathTick + 1;
#endif

        checkIfResetWasExpected(deathFrame);
        // GucciBot (2026-12-22): a playback of the whole macro ends here in a
        // death the macro doesn't have: what startkind::Learned goes by.
        if (gb->isPlaying() && !upd.m_expectsDeath && !engineReset(gb) &&
            (m_player1->m_isDead || m_player2->m_isDead))
            gb->replay.noteRunEnd(false);
        bool hasAddedCheckpoint = handleResetWithCheckpoints(deathFrame);
        // Safe mode's taint (hacks/safemode.cpp) is kept through a respawn at
        // a checkpoint, which this tells it. Its resetLevel hook goes around
        // this one and decides last: a new attempt starts marked only if a
        // cheat is still on once the end of this reset has put a macro's TPS
        // back and stopped the pathfinder.
        if (hasAddedCheckpoint)
            gucci::safemode::noteCheckpointRespawn();
        upd.resetFrame();
        cps::clear();

        HitboxOverlay::get()->clearTrail();
        HitborderOverlay::get()->clearPath();
        // Only the attempt that gets through should shape a generated trail,
        // so each reset starts it again. Calculate and its walk-back save and
        // restore the trail around their own resets.
        ::Bot::get()->trailBuffer().clear();

        updateRandomSeedOnReset();
        // GucciBot (2026-12-22): a macro's run starts the way it was recorded
        // (core/start_kind.hpp), here for playback and Calculate: the kind it
        // says goes to GD in resetLevelVariables, which GD's reset calls once
        // it has dealt with the music (hook_gjbasegamelayer.cpp). A respawn, a
        // restore and a restart the macro itself makes aren't the run's start
        // (their frame isn't 0) and stay GD's. A new recording keeps GD's own
        // kind too, and says which it was (stampStart, from onReset). It runs
        // under the start rules from here on: GD's reset already fires the
        // triggers at the very start.
        auto& replay = gb->replay;
        bool const runStart = !hasAddedCheckpoint && upd.m_frameOnLastAttempt == 0;
        bool const newRecording = runStart && gb->isRecording() && !gb->fwAnalyzing;
        // The Classic search's first run has no clicks yet, and its states are
        // what the later ones go back to.
        bool const macroRun = runStart && !newRecording &&
                              (Pathfinder::get()->active ||
                               (!replay.m_actionAtom.empty() && (gb->isPlaying() || gb->analyzerOwnsRun())));
        if (newRecording)
            replay.m_startRules = startkind::kRules;
        // One that doesn't say gets what its own playbacks showed, if they
        // did (startkind::Learned). Held is then the start of a level that
        // just opened, so what the last attempt left goes there as well. The
        // same for one from before the rules that Record carried on: it says
        // how that run started (beginResumeRecording).
        upd.m_forceStart = macroRun ? replay.startToPlay() : startkind::Unknown;
        bool const olderHeld =
            macroRun && replay.m_startRules == 0 && replay.startToPlay() == startkind::Held;
        bool const opening = std::exchange(m_fields->m_opening, false);
        // A death or restart inside the macro (handleResetWithCheckpoints'
        // intentional branch): its run goes on in the new attempt, from the
        // level's start or a platformer checkpoint. Only its random numbers
        // are the rules' business there: what the attempt before leaves is
        // the macro's own.
        bool const goesOn = upd.m_frameOnLastAttempt != 0 &&
                            (!hasAddedCheckpoint || gb->practiceFix.m_shouldLoadPlatformer) &&
                            (gb->isRecording() || gb->isPlaying() || gb->analyzerOwnsRun());
        upd.m_ruledReset = (newRecording || macroRun || goesOn) && replay.m_startRules > 0;
        // GD's end state before its reset, for the playback log line below.
        bool const wasComplete = m_hasCompletedLevel;
        bool const wasEnding = m_levelEndAnimationStarted;
        // Read before onReset and restoreHoldOnReset change them.
        bool const canDieBefore = upd.m_canDie;
        bool const expectsDeathBefore = upd.m_expectsDeath;
        // Maintain gravity's player-2 upright starts over with the attempt; a
        // checkpoint respawn puts its own back (applyCheckpoint, from inside
        // PlayLayer::resetLevel).
        gb->practiceFix.m_p2DualGravity = -1;
        // GD's counter as it stands before its reset (a full reset sets it
        // to 0 first), so what the reset adds is what's new.
        g_attemptsSeen = m_attempts;
        g_restoredOwnState = g_steppedBack = false;
        PlayLayer::resetLevel();
        if (g_restoredOwnState || g_steppedBack)
            legacy::goBackAgain();
        else
            legacy::startOver(this);
        // The spawn effect GD plays at a respawn, but not while the camera
        // waits at the start, which applyCheckpoint just put back.
        if (std::exchange(gb->practiceFix.m_heldPutBack, false)) {
            m_player1->playSpawnEffect();
            if (m_gameState.m_isDualMode)
                m_player2->playSpawnEffect();
        }
        upd.m_forceStart = startkind::Unknown;
        bool const ruledReset = std::exchange(upd.m_ruledReset, false);
        bool const ruled = ruledReset && runStart;
        replay.m_hasLeftovers = !opening;
        if (ruled || olderHeld)
            replay.forgetLastAttempt(this);
        // Again for the first tick: a recording that starts from Off at frame 0
        // begins with it too (takeRunningAttempt), whatever GD's reset drew,
        // and a reset inside a tick (processReplayAction) leaves the rest of
        // it to run.
        if (ruledReset)
            replay.seedGdRandom(static_cast<uint32_t>(upd.m_frameOnLastAttempt));
        // What this run's end will say about the macro (noteRunEnd). GD's own
        // full restart is neither kind: held, but with the last attempt's
        // camera step still in it (forgetLastAttempt).
        replay.m_runStart = !macroRun || engineReset(gb) ? startkind::Unknown
                            : !m_unk322a                 ? startkind::Free
                            : !replay.m_hasLeftovers     ? startkind::Held
                                                         : startkind::Unknown;
        countGdAttempts(this, countsAttempt);

        if (hasAddedCheckpoint) {
            // First, before the preview, a held button or the next tick goes
            // by what the players are now.
            auto& pf = gb->practiceFix;
            if (g_restoredOwnState && (pf.m_forcedState || !pf.m_savedCheckpoints.empty()))
                pf.keepRestoredModes(pf.m_forcedState ? *pf.m_forcedState
                                                      : pf.m_savedCheckpoints.back());
            gb->practiceFix.m_shouldLoadPlatformer = false;
            m_checkpointArray->removeLastObject();
            upd.m_onlyRefresh = true;
            m_extraDelta = 0.0f;
            CCScheduler::get()->update(0.0f);
            upd.m_onlyRefresh = false;
            // GucciBot (2026-12-22): back before the attempt's first tick. GD
            // makes the camera's first step at a start only: its reset drops
            // it once it has loaded a checkpoint. So on a free start, a move
            // locked to the camera from the very start carried its objects
            // somewhere else than a playback does, and Calculate couldn't
            // measure a click there.
            if (std::exchange(gb->practiceFix.m_firstStepPutBack, false))
                m_unk3251 = true;
        }

        uint32_t respawnFrame = (uint32_t)upd.m_frameOnLastAttempt;
        gb->replay.onReset(respawnFrame, (uint32_t)deathFrame);
        // GucciBot (2026-11-10): one line per reset during playback (never
        // under Calculate), to catch the restart-after-a-finished-replay desync
        // if it comes back (docs/ROAD_TO_2_0.md): compare the line before a bad
        // attempt with one before a good attempt.
        if (gb->isPlaying() && !gb->fwAnalyzing)
            log::info("[GucciBot] Playback reset: attempt {} start {} (macro {}, learned {}, rules {}) died@{} respawn@{} "
                      "next input {}/{} seed {} "
                      "completed {}->{} end animation {}->{} checkpoints {} canDie {} expectsDeath {}",
                      m_attempts,
                      startkind::word(m_unk322a ? startkind::Held : startkind::Free),
                      startkind::word(gb->replay.m_startKind),
                      startkind::word(gb->replay.m_startLearned.kind),
                      gb->replay.m_startRules,
                      deathFrame,
                      respawnFrame,
                      gb->replay.m_inputIndex,
                      gb->replay.m_actionAtom.length(),
                      gb->replay.m_startingSeedThisAttempt,
                      wasComplete,
                      (bool)m_hasCompletedLevel,
                      wasEnding,
                      (bool)m_levelEndAnimationStarted,
                      gb->practiceFix.m_savedCheckpoints.size(),
                      canDieBefore,
                      expectsDeathBefore);
        Autoclicker::get()->reset();
        TrajectoryPredictionService::get().updatePreview(this);

        restoreHoldOnReset(deathFrame);
        addDeathInput(deathFrame);

        if (!upd.m_canDie && !::Bot::get()->frameWindow().isRestoring()) {
            gb->replay.m_flipProcessingInputs = true;
            processQueuedButtons(0.0, true);
            gb->replay.m_flipProcessingInputs = false;
        }

        intentionalResetDone();
        gb->practiceFix.m_hasDiedNormally = false;
        gb->practiceFix.m_isBackstep = false;
        upd.breakLoop();
        // A restart the macro makes can come inside a tick (playOwnRestart says
        // when), whose rest is then the new attempt's first.
        upd.m_runningTick.note(m_gameState.m_totalTime, upd.getFrame());

        // A reset Absense's pathfinder asked for is its way back; any other
        // stops it.
        ::Bot::get()->pathfinder().onForeignReset();
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        auto* gb = GucciEngine::get();
        if (m_attemptLabel) {
            if (gb->hackHideAttempts) {
                if (m_attemptLabel->isVisible()) {
                    m_attemptLabel->setVisible(false);
                    m_fields->m_hidAttempts = true;
                }
            } else if (m_fields->m_hidAttempts) {
                m_fields->m_hidAttempts = false;
                m_attemptLabel->setVisible(true);
            }
        }
        // Hacks > Visual > Hide percentage: GD's percentage label, next to the
        // progress bar.
        if (m_percentageLabel) {
            if (gb->hackHidePercentage) {
                if (m_percentageLabel->isVisible()) {
                    m_percentageLabel->setVisible(false);
                    m_fields->m_hidPercent = true;
                }
            } else if (m_fields->m_hidPercent) {
                m_fields->m_hidPercent = false;
                m_percentageLabel->setVisible(true);
            }
        }
        // The AI pathfinder's level map: its ghost run, a slice a frame, and the
        // drawing over the level when it is switched on.
        // Not while Calculate or a render runs. Their drawScene branches have
        // counted frames since -au (for hitborders), and the ghost runs a slice
        // per counted frame: before, it stood still through both, and nothing
        // has checked it stepping while Calculate puts states back or eating a
        // render's frame time.
        if (!gb->fwAnalyzing && !gucci::SLRenderer::get()->isRecording())
            absense::route::tickGhost(this);
        absense::route::tickOverlay(this);
        absense::route::tickRoute(this);
    }

    // GD asks this before treating a reset as a real death. The analyzer and
    // the intentional-death path both set these flags and we never answered
    // the question, so GD counted our deliberate resets as genuine deaths.
    // Ported from Silicate 2026-09-22.
    bool isResetIntentional() {
        auto& upd = GucciEngine::get()->updater;
        return upd.m_canDie || upd.m_expectsDeath;
    }

    // Restart the attempt counters and clocks without tearing down the
    // checkpoints. GD calls this itself; we were leaving it to vanilla, which
    // does not know about the practice fix's platformer state.
    void fakeFullReset() {
        auto winSize = CCDirector::sharedDirector()->getWinSize();
        m_gameState.m_totalTime = 0.0;
        m_gameState.GB_FIELD(m_unkDouble3, m_bestTime) = 0.0;
        m_gameState.m_levelTime = 0.0;
        if (m_player1)
            m_player1->m_totalTime = 0.0;
        if (m_player2)
            m_player2->m_totalTime = 0.0;
        m_attempts = 0;
        m_jumps = 0;
        m_objectsDeactivated = true;
        m_freezeStartCamera = true;

        GucciEngine::get()->practiceFix.clearPlatformer(true);
        this->resetLevel();
        if (m_attemptLabel)
            m_attemptLabel->setPosition(
                CCPoint{winSize.width,
                        winSize.width * 0.5f + (float)m_gameState.m_cameraPosition.x});
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        auto* gb = GucciEngine::get();
        auto& upd = gb->updater;

        // Copies, and the deaths Calculate, a pathfinder and the judge cause
        // themselves, never get here (GBBotAttemptPlayLayer, below).

        // A trajectory fork dying is not the player dying. The trajectory's own
        // destroyPlayer hook (TrajectoryPreviewPlayLayer) records it and stops
        // there -- but Geode does not define which of two hooks on the same
        // function runs first. If this one ran first, a fork clipping a spike
        // fell through to the noclip branch below, which has no preview guard:
        // the real player flashed, noclip accuracy dropped, and with a threshold
        // set noclip could switch itself off. Frame Extrapolation steps a fork
        // on every drawn frame, which makes that far more likely. Pass it down
        // the chain untouched instead; the trajectory hook handles it wherever
        // it sits.
        if (auto& traj = TrajectoryPredictionService::get();
            traj.isActiveSimulation() || traj.ownsPreviewPlayer(player))
            return PlayLayer::destroyPlayer(player, obj);

        // Absense's pathfinder driving: GD getting its anticheat spike, handed
        // over after a rewind or met in a collision pass (counted and logged
        // per run there; docs/ROUTE_ENGINE_PLAN.md step 1a).
        if (obj == m_anticheatSpike && player == m_player1 && ::Bot::get()->pathfinder().isRunning())
            ::Bot::get()->pathfinder().noteSpike(gb->updater.getFrame());

        // The anticheat spike always goes to GD, whoever owns the run, as in
        // Silicate's conditionalDestroyPlayer. Until GD's destroyPlayer has
        // handled it, every collision pass that touches it returns before
        // PlayerObject::postCollision -- which is where GD launches the player
        // off the top of a slope. Normal play clears it within the first six
        // ticks. The two branches below used to swallow it, so under Calculate
        // and Pathfinder it was never cleared and no slope launched all level:
        // Congregation's capture went 42,460 frames without one.
        if (obj == m_anticheatSpike && (Pathfinder::get()->active || gb->fwAnalyzing))
            return PlayLayer::destroyPlayer(player, obj);

        // Noclip accuracy counts the tick (hacks/noclip_accuracy.hpp); a hit
        // that would take the attempt under its "die below" line is not
        // blocked, and the death goes ahead as if noclip were off.
        if (gb->noclipEnabled && obj != m_anticheatSpike && noclipacc::onBlockedDeath()) {
            gb->noclipDeathBlocked = true;
            if (gb->noclipDeathFlash) {
                player->runAction(
                    CCSequence::create(CCTintTo::create(0.1f,
                                                        (GLubyte)(gb->noclipDeathColorR * 255),
                                                        (GLubyte)(gb->noclipDeathColorG * 255),
                                                        (GLubyte)(gb->noclipDeathColorB * 255)),
                                       CCTintTo::create(0.1f, 255, 255, 255),
                                       nullptr));
            }
            return;
        }

        // No death flash: what GD's death effect adds is found by comparing
        // the layers' children before and after (hideDeathFlash, above).
        bool const noFlash = gb->hackNoSpikeFlash && obj != m_anticheatSpike;
        auto const beforeDeath =
            noFlash ? snapshotChildren({this, m_objectLayer, player ? player->getParent() : nullptr}) : ChildSnapshot{};

        bool const wasDead = m_playerDied;
        PlayLayer::destroyPlayer(player, obj);
        if (m_playerDied && !wasDead)
            upd.m_deathTick = upd.getRunningTick();

        if (noFlash)
            hideDeathFlash(beforeDeath);

        // A death is counted in Deaths; its attempt was counted as it began,
        // and the respawn's is counted at the reset (countGdAttempts).
        if (obj != m_anticheatSpike && !gb->isPlaying() && gbju::isJupiterLevel(this)) {
            float xp = player ? player->m_position.x : -1.f;
            if (m_levelLength > 0.f && xp >= 0.f) {
                float pct = std::clamp(xp / m_levelLength * 100.f, 0.f, 100.f);
                gb->jupiterDeathPcts.push_back(pct);
                if (pct > gb->jupiterSessionBestPct)
                    gb->jupiterSessionBestPct = pct;
            }
            gbju::notifyJupiterAttemptEnded();
        }

        if (obj != m_anticheatSpike && !gb->isPlaying() && gbtr::isTrainerLevel(this)) {
            float xp = player ? player->m_position.x : -1.f;
            if (m_levelLength > 0.f && xp >= 0.f) {
                float pct = std::clamp(xp / m_levelLength * 100.f, 0.f, 100.f);
                gb->trainerDeathPcts.push_back(pct);
                if (pct > gb->trainerSessionBestPct)
                    gb->trainerSessionBestPct = pct;
            }
            gbtr::notifyTrainerAttemptEnded();
        }

        // Auto Retry: replace GD's own queued respawn with one on our delay, so
        // the level resets exactly once (Absense's retime). It used to count
        // down separately and call resetLevel() while GD's respawn was still
        // pending, and whichever fired second reset the level again.
        // Instant respawn is the same retime with no delay at all; it used to
        // only skip the engine's two-tick step clamp after the reset, so GD's
        // own wait of about a second stayed.
        if ((gb->hackRespawnInstant || gb->hackAutoRetry) && obj != m_anticheatSpike && !gb->isPlaying() &&
            player && player->m_isDead)
            gucci::respawn::retime(this, gb->hackRespawnInstant ? 0.f : gb->hackAutoRetryDelay);

        if (upd.m_preventDeath && obj != m_anticheatSpike) {
            upd.backwardsStep();
            processQueuedButtons(0.0, true);
            if (upd.m_autoFlipOnDeath) {
                // The side that moves the player who died (see sideFor): the
                // raw p2 flipped the other player under Flip 2-Player
                // Controls outside platformer.
                bool p2 = (player == m_player2);
                queueButton(1, !player->m_jumpBuffered, gb->replay.sideFor(this, p2), 0.0);
                upd.setPaused(false);
            }
        }

        if (!gb->practiceFix.m_loadCheckpoint)
            gb->practiceFix.m_hasDiedNormally = true;
    }

    void levelComplete() {
        auto* gb = GucciEngine::get();
        if (::Bot::get()->pathfinder().isRunning()) {
            PlayLayer::levelComplete();
            ::Bot::get()->pathfinder().onLevelComplete();
            return;
        }

        PlayLayer::levelComplete();
        // A finish with noclip on says nothing about the macro.
        if (gb->isPlaying() && !gb->noclipEnabled)
            gb->replay.noteRunEnd(true);
        // A finished run's attempt was counted as it began (countGdAttempts),
        // as GD's own counter has it.
        if (!gb->isPlaying() && gbju::isJupiterLevel(this)) {
            gb->jupiterSessionBestPct = 100.f;
            gbju::notifyJupiterAttemptEnded();
        }
        if (!gb->isPlaying() && gbtr::isTrainerLevel(this)) {
            gb->trainerSessionBestPct = 100.f;
            gbtr::notifyTrainerAttemptEnded();
        }
        if (!gb->autosaveAtLevelEnd)
            return;
        // A macro with no name isn't saved until it gets one: it would be
        // written as a file named only by its extension.
        if (!gb->isRecording() || gb->replay.m_actionAtom.empty() || gb->replayName.empty())
            return;
        // Over the macro's own file, or as "<name> 2" when the name is
        // another macro's (a fresh recording): GucciEngine::autosaveMacro.
        gb->autosaveMacro();
    }

    void setupHasCompleted() {
        auto* gb = GucciEngine::get();
        // A render queued from outside a level starts here, as in Silicate
        // (PlayLayer::setupHasCompleted -> startIfQueued): the level has
        // finished loading, and nothing has been played yet.
        if (auto* sl = gucci::SLRenderer::get(); gb->enabled && sl->m_startOnNextLevel) {
            sl->m_startOnNextLevel = false;
            sl->loadSettingsFromGeode();
            sl->queueStart();
            sl->startIfQueued();
        }
        PlayLayer::setupHasCompleted();
    }

    // GucciBot (2026-12-21): a pause ends every hold (hooks/pause_hold.hpp).
    void pauseGame(bool p0) {
        m_gameState.m_pauseCounter = 0;
        pausehold::beforePause(this);
        {
            pausehold::InGdPause inPause;
            PlayLayer::pauseGame(p0);
        }
        // Not paused: GD turned it down, the level is over.
        pausehold::afterPause(this, m_isPaused);
    }

    void resume() {
        {
            pausehold::InGdPause inPause;
            PlayLayer::resume();
        }
        pausehold::afterPause(this, true);
    }

    void updateAttempts() {
        if (GucciEngine::get()->practiceFix.m_isBackstep)
            return;
        PlayLayer::updateAttempts();
    }

    void updateVisibility(float dt) {
        auto* gb = GucciEngine::get();
        auto& upd = gb->updater;
        // GucciBot (2026-12-21): Frame extrapolation gave GD the drawn frame's
        // wall-clock time here, on every call. But GD calls this once per
        // update, and Lock delta runs an update per tick: at 2,000 TPS and 60
        // FPS a saw turned 33 frames' worth every frame. Game speed and a
        // render's fixed step weren't in that time either. Now it's the level
        // time that passed, plus, on a frame between two ticks (Lock delta
        // off), the part of the next one it's drawn ahead (drawn_time.hpp).
        auto& index = m_gameState.m_commandIndex;
        auto const tickIndex = index;
        if (gb->enabled && upd.m_extrapolateFrames) {
            // GucciBot (2026-12-22): GD makes every object on screen fully
            // visible in here and then lays its area fades on, but not twice
            // on one object while the command index stays the same (GameObject::
            // setAreaOpacity), and only a tick moves that. So on a frame
            // between two ticks (dt 0) faded objects blinked at full opacity.
            // Such a frame gets an index of its own: ticks count up from 0 and
            // never come this far. Only for GD: the overlays' predictions below
            // count on from the last tick's.
            static uint32_t s_between = 0;
            if (dt == 0.0f)
                index = 0x80000000u | s_between++;
            dt = static_cast<float>(upd.m_drawnTime.advance(
                dt, upd.isLockDelta() ? 0.0 : upd.m_tpsOverflow, upd.getTickTime()));
        }
        PlayLayer::updateVisibility(dt);
        index = tickIndex;
        HitboxOverlay::get()->draw(this);
        HitborderOverlay::get()->draw(this);
    }

    // Layout mode: the ground and ceiling show even while the level hides them
    // (the options trigger; GucciBot, 2026-12-22): you still land on them, and
    // the decoration a level draws in their place is gone. Only what's drawn.
    void toggleGroundVisibility(bool visible) {
        if (!visible && GucciEngine::get()->inLayoutLevel())
            return;
        PlayLayer::toggleGroundVisibility(visible);
    }

    // Layout mode: the parts GD leaves out of a portal its creator hid, the sign
    // and the far half of the ring (GucciBot, 2026-12-22). Creators hide GD's
    // portals all the time and draw their own, and half a ring looks broken. GD
    // makes the far half an object: it takes a unique ID and joins the portal's
    // groups, which the real level doesn't have. Here it's a picture on the
    // portal, so nothing a level plays by changes. Its name comes from the
    // front's, the way GD's addGuideArt finds the sign's.
    void completeHiddenPortal(GameObject* portal) {
        std::string frame = ObjectToolbox::sharedState()->intKeyToFrame(portal->m_objectID);
        auto const at = frame.find("_front_");
        if (at == std::string::npos)
            return;
        addGuideArt(portal);
        auto* back = CCSprite::createWithSpriteFrameName(frame.replace(at, 7, "_back_").c_str());
        if (!back)
            return;
        back->setPosition(portal->getContentSize() / 2);
        portal->addChild(back, -1);  // flips with it too: GD flips an object by a negative scale
    }

    // Layout mode, as each object of the level is added: the decoration goes,
    // everything else stays. GucciBot (2026-12-21): this is where Silicate's
    // GameObject::addGlow hook hides it (by peony, GPL-3), moved here because
    // GD has settled every object's type by now. After addGlow it still makes
    // some objects Decoration (setupCustomSprites, 580 for one; and
    // saveActiveColors, those with No Touch), and those stayed on screen.
    //
    // Decoration is the type GD's collision pass skips, so nothing hidden here
    // can kill, carry or block the player. By type alone: Silicate also hides
    // the IDs 506-640 and a list of 38 more, and a list can take away a
    // platform. A teleport's exit is Decoration too and stays, it shows where
    // the portal takes you.
    //
    // Hidden objects stay in the level: their sections, groups and hitboxes are
    // as before, so the game plays the same, and the Pathfinder, Calculate and
    // the hitbox overlays see the same level.
    void addObject(GameObject* obj) {
        // (GD adds its own anticheat spike through here too and never draws it.)
        if (!obj || obj == m_anticheatSpike || !GucciEngine::get()->inLayoutLevel())
            return PlayLayer::addObject(obj);

        bool const hide = obj->m_objectType == GameObjectType::Decoration &&
                          (obj->m_isNoTouch || !typeinfo_cast<TeleportPortalObject*>(obj));
        if (!hide) {
            // What stays, in the colors a new object has in the editor: the
            // level's color IDs and HSV off, no glow, full opacity. (Silicate
            // sets both active color IDs to -1 here, which is white; GD's own
            // defaults keep a block's dark inside dark.) saveActiveColors
            // works out the drawn colors from these: GD ran it once already,
            // as the object loaded. GameObject's own, because
            // EnhancedGameObject's also rolls a random number.
            obj->m_hasNoGlow = true;
            obj->setOpacity(255);
            for (auto* color : {obj->m_baseColor, obj->m_detailColor})
                if (color) {
                    color->m_colorID = 0;
                    color->m_usesHSV = false;
                }
            obj->GameObject::saveActiveColors();
            // GD's "invisible" blocks and spikes fade out near the player.
            obj->m_isInvisibleBlock = false;
            // Hidden by the level's creator, and by nothing else (the addGlow
            // hook, hook_gameobject.cpp): it shows. The Hide flag itself stays,
            // so GD adds the same parts to a portal as in the real level.
            if (obj->m_isHide)
                obj->m_isInvisible = false;
        }
        // An Enter Tint trigger (3021) recolors everything that comes near the
        // screen's edges, whatever the object's own flags say: a pink portal came
        // in blue, a yellow orb black (GucciBot, 2026-12-22). Here its strength is
        // 0, and the trigger itself still runs: in GD a new enter effect ends the
        // one that has the same effect ID, so a level can end an enter move with
        // a tint, and GD plays by where things are drawn (hook_gameobject.cpp).
        // The trigger is the only place GD takes the strength from.
        if (auto* tint = obj->m_objectID == 3021 ? typeinfo_cast<EnterEffectObject*>(obj) : nullptr) {
            tint->m_areaTint = 0.f;
            tint->m_hsvEnabled = false;
        }
        unsigned int const first = m_objects->count();
        PlayLayer::addObject(obj);
        // The object, and what GD added with it (a pulsing rod's ball is an
        // object of its own): GameObject::activateObject shows nothing of one
        // that has m_isInvisible.
        for (unsigned int i = first; hide && i < m_objects->count(); ++i)
            static_cast<GameObject*>(m_objects->objectAtIndex(i))->m_isInvisible = true;
        if (!hide && obj->m_isHide)
            completeHiddenPortal(obj);
    }
};

// GucciBot (2026-12-25): the bot's own attempts, taken out before any other mod
// sees them. A tester lost a level's history in Death Tracker while botting.
// Its hooks go around GucciBot's (destroyPlayer at Priority::First,
// levelComplete at -9999), so it got every call GucciBot then swallowed:
//   - a path preview's copy touching a spike was "noclip" to it (a hit, and the
//     player alive), and the player's real death after it wasn't tracked;
//   - Calculate or the Classic search reaching the end was a 100% to it.
// These hooks go around everybody's. What's left (a macro's deaths and finishes
// while safe mode holds the run, and every reset) other mods still get, since
// GD does it for real; Death Tracker's own switch is on for that long.
namespace {
    // The attempt being played has been the bot's at some point: a macro stopped
    // half way leaves the player where the macro got to.
    bool g_botsAttempt = false;

    bool botsAttempt() {
        auto* gb = GucciEngine::get();
        if (gb->fwAnalyzing || ::Bot::get()->frameWindow().running() || ::Bot::get()->pathfinder().isRunning() ||
            Pathfinder::get()->active || absense::judge::active() || gucci::ai::job::holdsGame() ||
            (gb->isPlaying() && gucci::safemode::runHeldNow()))
            g_botsAttempt = true;
        return g_botsAttempt;
    }
} // namespace

class $modify(GBBotAttemptPlayLayer, PlayLayer) {
    static void onModify(auto& self) {
        (void)self.setHookPriorityPre("PlayLayer::destroyPlayer", kAroundEveryMod);
        (void)self.setHookPriorityPre("PlayLayer::levelComplete", kAroundEveryMod);
        (void)self.setHookPriorityPre("PlayLayer::resetLevel", kAroundEveryMod);
    }

    // True for a death that isn't one: a copy's, or one the bot caused itself
    // and goes on from.
    bool takeBotsDeath(PlayerObject* player, GameObject* obj) {
        // A copy in Absense's look-ahead died: remember what got it and mark
        // it dead (hasDied), and nothing else -- it is not the player.
        if (auto& abst = ::Bot::get()->trajectory(); abst.isFakePlayer(player)) {
            // A killer the real game has shown the simulation to be wrong
            // about (absense/judge.hpp): the copy carries on through it.
            // Not for the AI pilot's session (src/ai/sim.hpp): the search's
            // verdicts are never the AI's.
            if (obj && absense::judge::distrusted(obj->m_uniqueID) &&
                !(abst.unsafeInner() && abst.unsafeInner()->episodeOpen()))
                return true;
            abst.noteKiller(player, obj);
            abst.hasDied(player);
            return true;
        }
        // The judge playing a script for real (gucci_sim_vs_real): the death
        // is noted and the run ends there, the player does not die.
        if (absense::judge::active() && obj != m_anticheatSpike &&
            (player == m_player1 || player == m_player2)) {
            absense::judge::noteDeath(obj);
            return true;
        }
        // While Absense's pathfinder drives the game a death is a dead end it
        // goes back from, not an actual death.
        if (obj != m_anticheatSpike && player && !m_player1->m_isDead && !m_player2->m_isDead &&
            ::Bot::get()->pathfinder().onWouldDie(player, obj))
            return true;

        // A look-ahead is running and it's the real player who dies: GD's.
        if (auto& traj = TrajectoryPredictionService::get();
            traj.isActiveSimulation() || traj.ownsPreviewPlayer(player))
            return false;

        // Records it when one of the objects the trail buffer generated is
        // what killed you -- how you find out a built structure is too tight.
        if (obj && obj != m_anticheatSpike)
            ::Bot::get()->trailBuffer().reportKill(player, obj);

        // The anticheat spike always goes to GD (GB7PlayLayer::destroyPlayer).
        if (obj == m_anticheatSpike)
            return false;

        // Same GD-native death signal Calculate relies on -- native death path
        // suppressed so the search keeps driving the same PlayLayer.
        if (Pathfinder::get()->active) {
            Pathfinder::get()->noteDeath(GucciEngine::get()->updater.getFrame(),
                                         player ? player->m_position.x : 0.f, obj ? obj->m_objectID : -1);
            return true;
        }

        // anticroom's analyzer swallows deaths it caused itself, the same way
        // the Pathfinder branch above does.
        return ::Bot::get()->frameWindow().onSuppressedDeath(player, obj);
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        if (takeBotsDeath(player, obj))
            return;
        deathtracker::Hold hold(botsAttempt());
        PlayLayer::destroyPlayer(player, obj);
    }

    void levelComplete() {
        if (absense::judge::active()) {
            absense::judge::noteComplete();
            return;
        }
        if (!::Bot::get()->pathfinder().isRunning()) {
            if (Pathfinder::get()->active) {
                Pathfinder::get()->noteLevelComplete();
                return;
            }
            if (GucciEngine::get()->fwAnalyzing || ::Bot::get()->frameWindow().running())
                return;
        }
        deathtracker::Hold hold(botsAttempt());
        PlayLayer::levelComplete();
    }

    void resetLevel() {
        {
            // The attempt that ends here: Death Tracker can count a restart
            // as a death.
            deathtracker::Hold hold(botsAttempt());
            PlayLayer::resetLevel();
        }
        g_botsAttempt = false;  // a new one
        botsAttempt();
    }
};

// GD's checkpoint key/button handler (2.2081 Windows): if practice mode is on,
// it sets m_tryPlaceCheckpoint and GD places the checkpoint later, part-way
// through a tick. Silicate replaces it so the checkpoint is placed in the
// frozen tick instead, between physics steps -- "this basically removes the one
// frame delay with placing checkpoints". GucciBot never had this half; it let
// GD place the checkpoint mid-tick and captured the player two ticks later to
// make up for it, which left a respawn's level and player at different moments.
static constexpr uintptr_t kQueueCheckpointOffset = 0x4ce060;

static void queueCheckpointHook(void* unk, void* unk2) {
    if (!GucciEngine::get()->enabled) {
        return reinterpret_cast<void (*)(void*, void*)>(geode::base::get() +
                                                        kQueueCheckpointOffset)(unk, unk2);
    }

    auto* pl = PlayLayer::get();
    if (!pl || !pl->m_isPracticeMode)
        return;  // GD's own gate
    // While Calculate walks you back after a Test it places your checkpoints
    // itself; a key press in the middle of that would throw its count off.
    if (::Bot::get()->frameWindow().returning())
        return;
    if (pl->m_player1->m_isDead || pl->m_player2->m_isDead)
        return;

    GucciEngine::get()->updater.scheduleFrozenFunction([](float) {
        if (auto* p = PlayLayer::get())
            p->markCheckpoint();
    });
}

#if GB_NATIVE_ENGINE // Windows midhooks and raw addresses (core/platform.hpp)
$execute {
    // Standing down for another bot: no address hooks (core/standdown.hpp).
    if (standDownBot())
        return;
    (void)Mod::get()->hook(reinterpret_cast<void*>(geode::base::get() + kQueueCheckpointOffset),
                           &queueCheckpointHook,
                           "PlayLayer::queueCheckpoint",
                           tulip::hook::TulipConvention::Default);
}
#endif

#if !GB_NATIVE_ENGINE
// The same on macOS, iOS and Android, where there is no address hook.
//
// What the Windows hook above stands in for, read from the 2.2081 Windows
// binary: UILayer::onCheck (0x4ce060) sets m_tryPlaceCheckpoint if practice
// mode is on (PlayLayer::queueCheckpoint, inline there), the only place GD
// sets it, and PlayLayer::processCheckpoints (0x3b4910) clears it and calls
// markCheckpoint part-way through the next tick. Off Windows onCheck,
// queueCheckpoint and processCheckpoints are all real, bound functions, so a
// request is taken at the first of them it reaches:
//  - UILayer::onCheck, hooked as on Windows. The checkpoint key, the button
//    and GucciBot's own tryPlaceCheckpoint (hook_playerobject.cpp) all go
//    through it.
//  - PlayLayer::queueCheckpoint, for a platform whose GD inlined onCheck into
//    a caller but still calls queueCheckpoint. GucciBot's own requests (the
//    Trainer's loop, Assistant Access) come in here too.
//  - PlayLayer::processCheckpoints, the net under both: a request that still
//    set m_tryPlaceCheckpoint (onCheck and queueCheckpoint both inlined) is
//    taken there instead of being placed mid-tick, and GD's own
//    processCheckpoints then runs for everything else it does.
// All three go through the Windows hook's gates to the same frozen-tick
// placement, and one press makes one checkpoint. Only the Windows binary was
// read; each path says in the log, once, that it took a request. Untested on
// a device.
namespace {
    // A checkpoint is waiting for the frozen tick.
    bool s_checkpointQueued = false;

    // The Windows hook's gates (queueCheckpointHook), then the frozen tick.
    // False when the request is dropped, where the Windows hook drops it.
    bool queueFrozenCheckpoint(PlayLayer* pl) {
        if (!pl || !pl->m_isPracticeMode)
            return false;  // UILayer::onCheck's gate
        // While Calculate walks you back after a Test it places your
        // checkpoints itself; a key press in the middle of that would throw
        // its count off.
        if (::Bot::get()->frameWindow().returning())
            return false;
        if (pl->m_player1->m_isDead || pl->m_player2->m_isDead)
            return false;
        // One is already waiting: a press that reached more than one of the
        // hooks below adds nothing.
        if (s_checkpointQueued)
            return true;
        s_checkpointQueued = true;
        GucciEngine::get()->updater.scheduleFrozenFunction([](float) {
            s_checkpointQueued = false;
            if (auto* p = PlayLayer::get())
                p->markCheckpoint();
        });
        return true;
    }

    void logRequestOnce(bool& logged, const char* via) {
        if (logged)
            return;
        logged = true;
        log::info("[GucciBot] Checkpoint request through {}: placed in the frozen tick. Logged once.", via);
    }
} // namespace

class $modify(GBPortableCheckKey, UILayer) {
    void onCheck(CCObject* sender) {
        if (!GucciEngine::get()->enabled || gucci::gdcheckpoints::bypassPlacing())
            return UILayer::onCheck(sender);
        static bool logged = false;
        if (queueFrozenCheckpoint(PlayLayer::get()))
            logRequestOnce(logged, "UILayer::onCheck");
    }
};

class $modify(GBPortableCheckpoint, PlayLayer) {
    // Inline on Windows: not in the GB_FORCE_PORTABLE test build (core/platform.hpp),
    // where onCheck and processCheckpoints still take every request. The same on
    // an iPhone's GD 2.2091, which has no known address for it.
#if !defined(GEODE_IS_WINDOWS) && !(defined(GEODE_IS_IOS) && GB_GEODE6)
    void queueCheckpoint() {
        if (!GucciEngine::get()->enabled)
            return PlayLayer::queueCheckpoint();
        static bool logged = false;
        if (queueFrozenCheckpoint(this))
            logRequestOnce(logged, "PlayLayer::queueCheckpoint");
    }
#endif

    void processCheckpoints() {
        if (GucciEngine::get()->enabled && !gucci::gdcheckpoints::bypassPlacing() && m_tryPlaceCheckpoint) {
            m_tryPlaceCheckpoint = false;
            static bool logged = false;
            if (queueFrozenCheckpoint(this) && !logged) {
                logged = true;
                log::warn("[GucciBot] A checkpoint request reached PlayLayer::processCheckpoints without "
                          "UILayer::onCheck or PlayLayer::queueCheckpoint seeing it: placed in the frozen tick "
                          "instead. Logged once.");
            }
        }
        PlayLayer::processCheckpoints();
    }
};

// The R / Ctrl+R restart keeping a held mouse or touch, as the Windows byte
// patch at UILayer::handleKeypress +0x12c does (Silicate's patch, the same in
// GucciBot's engine_updater.cpp; Silicate 1.1.2: "restart keybinds ... don't
// reset the held touches"). Read from the 2.2081 Windows binary: on a key down
// of the restart key (quick keys on, in a level), GD sets m_p1TouchId and
// m_p2TouchId to -1, calls resetUINodeState, then resetLevel or fullReset.
// Without this, holding the mouse through R started the new attempt with the
// button up (a recording got a release at its first frame), and GD had lost
// the touch, so letting go did nothing until the next click.
//
// It doesn't need to know which key is the restart key: the hook keeps the
// touch IDs from before the key, and the top of GucciBot's resetLevel hook puts
// them back, and in 2.2081 only the restart path in handleKeypress reaches
// resetLevel. The touch IDs go back there and nowhere else, so the pause key
// (handleKeypress -> onPause -> doPause, which also forgets the touches and is a
// real function off Windows) is left as GD has it. Unlike the Windows patch,
// GD's resetUINodeState still runs on the restart: it only resets the
// on-screen buttons' own touch and look (read from the Windows binary), never
// a player's button. A held key (Space, Up) was never affected: m_p1Jumping
// isn't cleared there. On Android this only matters with a hardware keyboard;
// iOS GD takes no keys. The log says once that it kept a hold. Untested on a
// device.
//
// GD 2.2091 has no UILayer::handleKeypress to hook: it's inline on every
// platform, and RobTop's new keybind system took its job
// (docs/PORT_2209_ASSESSMENT.md). There each restart key is an action that
// UILayer::handleAction carries out: Windows patches the spots in it that
// forget the touches (core/gd_addresses.hpp, kRestartKey and the four after
// it).
//
// GucciBot (2026-12-22): on macOS and Android, GD 2.2091's keys are kept the
// same way as 2.2081's, around handleAction. Read from the 2.2091 Windows
// binary: only these five actions set the two IDs to -1, each right before it
// resets the level itself (resetLevel, fullReset or resetLevelFromStart), so
// resetLevel's hook puts them back in time here too. Untested on a device.
#if GB_GEODE6 && !defined(GEODE_IS_WINDOWS)
class $modify(GBPortableRestartHold, UILayer) {
    static bool restarts(int action) {
        switch (static_cast<GJActionID>(action)) {
            case GJActionID::Retry:
            case GJActionID::FullReset:
            case GJActionID::StartPosPrev:
            case GJActionID::StartPosNext:
            case GJActionID::StartPosNone:
                return true;
            default:
                return false;
        }
    }

    bool handleAction(int action, bool down, double timestamp) {
        auto& h = s_restartKeyHold;
        if (!down || h.ui || !restarts(action) || !GucciEngine::get()->enabled)
            return UILayer::handleAction(action, down, timestamp);
        h.ui = this;
        h.p1 = m_p1TouchId;
        h.p2 = m_p2TouchId;
        bool const taken = UILayer::handleAction(action, down, timestamp);
        h.ui = nullptr;
        return taken;
    }
};
#elif !GB_GEODE6
class $modify(GBPortableRestartHold, UILayer) {
    void handleKeypress(cocos2d::enumKeyCodes key, bool down, double timestamp) {
        auto& h = s_restartKeyHold;
        if (!down || h.ui || !GucciEngine::get()->enabled)
            return UILayer::handleKeypress(key, down, timestamp);
        h.ui = this;
        h.p1 = m_p1TouchId;
        h.p2 = m_p2TouchId;
        UILayer::handleKeypress(key, down, timestamp);
        h.ui = nullptr;
    }
};
#endif // handleAction or handleKeypress
#endif

// See gd_checkpoints.hpp.
void gucci::gdcheckpoints::request(PlayLayer* pl) {
#if defined(GEODE_IS_IOS) && GB_GEODE6
    // No known address for PlayLayer::queueCheckpoint in an iPhone's GD 2.2091.
    // This is what it does in the Windows binary, where it is inline;
    // GBPortableCheckpoint::processCheckpoints takes the request.
    if (pl->m_isPracticeMode)
        pl->m_tryPlaceCheckpoint = true;
#else
    pl->queueCheckpoint();
#endif
}
