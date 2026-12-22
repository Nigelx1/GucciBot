#pragma once

// GucciBot (2026-12-21): a pause ends every hold, as in plain GD (Nigel's
// call, from a report on GD 2.2081).
//
// GD lets go of the held buttons as it pauses and again as it resumes
// (PlayLayer::pauseGame and resume both call PlayerObject::releaseAllButtons),
// and UILayer forgets which keys and touches are down. GucciBot let that let-go
// through only in playback, so in Mode Off and while recording the icon held on
// through a pause. A button let go of while paused reaches the pause menu only,
// so nothing ever let go of it, and the next click was a second press.
//
//  - Mode Off: GD's own let-go runs.
//  - Recording: GucciBot lets go itself (afterPause). The let-go waits in the
//    game's queue for the next tick, like any click between two ticks, so it's
//    in the macro and playback lets go at the very same moment. (Done at the
//    pause itself, it came before the next tick's first steps, and a Spawn
//    trigger it set off through an Event trigger fired one tick earlier than
//    in playback.) GD's own stays out: it also touches the jump state of a
//    player that holds nothing and, on 2.2081, leaves player 2 of a dual held,
//    and a macro can't repeat either.
//  - Playback: the macro's holds go on through the pause, or every tick after
//    it goes another way than the macro's. A button only the player holds is
//    let go of (afterPause); with Block inputs during playback on, that's one
//    held since before Play was set.
//
// GucciBot's own freeze (GucciUpdater::m_paused: the frame stepper) is no GD
// pause: a hold goes on through it.
//
// What needs no game is here (tools/run_pausehold_tests.cpp tests it); the rest
// is in hooks/hook_gjbasegamelayer.cpp.

#include "core/action_types.hpp"

#include <cstddef>
#include <vector>

class GJBaseGameLayer;

namespace gucci::pausehold {

    // True while GD's own pauseGame or resume runs. GD also calls
    // releaseAllButtons from a reset, a checkpoint load, a dual portal and the
    // end screens; this is how its hook (hook_playerobject.cpp) knows the
    // pause's from those.
    inline bool g_inGdPause = false;

    struct InGdPause {
        InGdPause() { g_inGdPause = true; }
        ~InGdPause() { g_inGdPause = false; }
    };

    // Mirror Inputs: whether a click is answered on the other player's side,
    // and the other way around (Mirror inverted). 2-player levels only.
    enum class Mirror { Off, On, Inverted };

    // Which buttons are down: [button side][1 jump, 2 left, 3 right]. In a
    // 1-player level both sides move player 1, so there the two are one.
    struct Buttons {
        bool twoPlayer = false;
        bool down[2][4] = {};

        bool& at(bool side2, int button) { return down[twoPlayer && side2][button]; }

        // A click, as its tick will take it.
        void click(bool side2, int button, bool push, Mirror mirror) {
            at(side2, button) = push;
            if (twoPlayer && mirror != Mirror::Off)
                at(!side2, button) = push != (mirror == Mirror::Inverted);
        }
    };

    // The buttons a macro's first `count` actions leave down, by the side
    // playback queues each on (GucciReplaySystem::playerFlipped: the stored
    // player flag, turned around by Flip 2-Player Controls). A death or a
    // restart lets go of everything.
    inline Buttons heldByMacro(std::vector<gb::Action> const& actions, size_t count, bool twoPlayer, bool flipped) {
        Buttons held{twoPlayer};
        for (size_t i = 0; i < count && i < actions.size(); ++i) {
            auto const& a = actions[i];
            if (a.m_type == gb::ActionType::Death || a.m_type == gb::ActionType::Restart ||
                a.m_type == gb::ActionType::RestartFull)
                held = Buttons{twoPlayer};
            else if (a.isInput())
                held.at(a.m_player2 != flipped, static_cast<int>(a.m_type)) = a.m_holding;
        }
        return held;
    }

    // The key-ups still to come of keys that were down over a pause: held
    // through it, or the Space that pressed Resume. The pause already let go
    // of those buttons, so there's nothing left for them to let go of.
    struct LateKeyUps {
        bool due[2][4] = {};

        // A pause: any key may still be down.
        void afterPause() {
            for (auto& side : due)
                for (bool& d : side)
                    d = true;
        }
        // A key event from the queue: true for such a key-up. Once a side's
        // button is pressed again, its key-up is that press's.
        bool take(bool side2, int button, bool push) {
            bool& d = due[side2][button];
            if (push)
                d = false;
            return !push && d;
        }
        // Whether a tick's clicks, after the first `skip` of them, have such a
        // key-up among them. With none, the marks are now what take() makes of
        // these clicks and there's nothing more to do; with one, they're as
        // they were, for the caller to take the clicks one by one.
        template <class Clicks>
        bool anyIn(Clicks const& clicks, size_t skip) {
            LateKeyUps after = *this;
            bool any = false;
            for (auto const& cmd : clicks) {
                if (skip > 0)
                    --skip;
                else if (after.take(cmd.m_isPlayer2, static_cast<int>(cmd.m_button), cmd.m_isPush))
                    any = true;
            }
            if (!any)
                *this = after;
            return any;
        }
    };

    // Before GD pauses, which plays the clicks still waiting for their tick:
    // recording, they're kept for that tick, where they are recorded; in
    // playback that blocks the player's clicks, they're dropped.
    void beforePause(GJBaseGameLayer* layer);
    // After GD's pauseGame (paused: false if it turned the pause down) or
    // resume: what's still held is let go.
    void afterPause(GJBaseGameLayer* layer, bool paused);
    // Before a reset: a let-go still waiting for its tick ends with the attempt.
    void beforeReset(GJBaseGameLayer* layer);

} // namespace gucci::pausehold
