// See player_box.hpp.

#include "hacks/player_box.hpp"

#include "core/GucciBot.hpp"
#include "analysis/pathfinder.hpp"
#include "core/bot_switch.hpp"

#include <Geode/Geode.hpp>

#include <algorithm>
#include <cmath>

using namespace geode::prelude;

namespace gucci::playerbox {

    namespace {

        gb::PlayerBox g_own[2];     // what's set on the Hacks page
        gb::PlayerBox g_played[2];  // what the macro that plays has said so far
        gb::PlayerBox g_began[2];   // what the recording's run began with

        bool g_sizeOn = false;
        float g_width = 1.f, g_height = 1.f;
        bool g_loaded = false;

        // Nothing was ever changed: every call below returns at once.
        bool g_touched = false;
        // Recording: what's set may not be what the macro says yet.
        bool g_look = false;
        // Recording: the run hasn't had its first tick.
        bool g_fresh = true;
        // Recording: a restart keeps what's set.
        bool g_keep = true;
        // Recording: the frame the run began on. A checkpoint can be from
        // before it, when Record was pressed in the middle of an attempt.
        uint32_t g_beganAt = 0;

        // A run on the side is going (Pinned).
        bool g_pinned = false;
        gb::PlayerBox g_pin[2];

        float sane(float v) {
            return std::isfinite(v) ? std::clamp(v, gb::PlayerBox::kMin, gb::PlayerBox::kMax) : 1.f;
        }

        void load() {
            if (g_loaded)
                return;
            g_loaded = true;
            g_width = sane(static_cast<float>(Mod::get()->getSavedValue<double>("hack_hitbox_width", 1.0)));
            g_height = sane(static_cast<float>(Mod::get()->getSavedValue<double>("hack_hitbox_height", 1.0)));
        }

        bool live() {
            auto* gb = GucciEngine::get();
            return gb->enabled && !gb->standingDown && !botswitch::takenOut();
        }

        // GD's own width and height for what the player is now.
        float plainSize(PlayerObject* p) {
            return p->m_isDart ? 10.f : p->m_isSpider ? 27.f : 30.f;
        }

        void size(PlayerObject* p, gb::PlayerBox const& box) {
            float const w = plainSize(p) * box.x, h = plainSize(p) * box.y;
            if (p->m_width == w && p->m_height == h)
                return;
            p->m_width = w;
            p->m_height = h;
            // GD keeps the worked-out boxes until one of these says otherwise.
            p->m_isObjectRectDirty = true;
            p->m_isOrientedBoxDirty = true;
        }

        void fitBoth(GJBaseGameLayer* layer) {
            if (!layer)
                return;
            fit(layer->m_player1);
            fit(layer->m_player2);
        }

        // Something on the Hacks page changed.
        void ownChanged() {
            auto* gb = GucciEngine::get();
            g_touched |= !g_own[0].plain() || !g_own[1].plain();
            g_look = true;
            if (gb->isRecording()) {
                if (!gb->runGoing())
                    g_keep = true;
                else if (gb->updater.getFrame() == 0)
                    g_fresh = true;
            }
            fitBoth(GJBaseGameLayer::get());  // for the hitboxes drawn while the game is paused
        }

        void sizeChanged() {
            for (auto& box : g_own) {
                box.x = g_sizeOn ? g_width : 1.f;
                box.y = g_sizeOn ? g_height : 1.f;
            }
            ownChanged();
        }

        // A run's state, as the page has it from here on.
        void take(gb::PlayerBox const (&boxes)[2]) {
            load();
            g_own[0] = boxes[0];
            g_own[1] = boxes[1];
            // A macro can change player 2 alone (Macro Tools); the page's
            // switch is for both, so it's on for that too.
            g_sizeOn = boxes[0].sized() || boxes[1].sized();
            if (g_sizeOn) {
                auto const& b = boxes[0].sized() ? boxes[0] : boxes[1];
                g_width = b.x;
                g_height = b.y;
            }
            g_touched |= !g_own[0].plain() || !g_own[1].plain();
        }

        // What isn't in the macro yet goes in, on `frame`.
        void record(uint32_t frame) {
            auto& atom = GucciEngine::get()->replay.m_actionAtom;
            for (bool p2 : {false, true}) {
                auto const last = std::find_if(atom.m_actions.rbegin(), atom.m_actions.rend(), [p2](gb::Action const& a) {
                    return a.m_type == gb::ActionType::Player && a.m_player2 == p2;
                });
                gb::PlayerBox const said = last == atom.m_actions.rend() ? gb::PlayerBox{} : last->m_box;
                if (said == g_own[p2])
                    continue;
                atom.addBox(frame, p2, g_own[p2]);
                GucciEngine::get()->replay.stampMadeHere();
                auto const& b = g_own[p2];
                log::info("[GucciBot] Recorded player {}'s hitbox at frame {}: {:g} x {:g}{}", p2 ? 2 : 1, frame, b.x, b.y,
                          b.held ? fmt::format(", held at {:g}", b.height) : std::string());
            }
        }

    } // namespace

    bool sizeOn() {
        return g_sizeOn;
    }

    void setSizeOn(bool on) {
        load();
        if (g_sizeOn == on)
            return;
        g_sizeOn = on;
        sizeChanged();
    }

    float width() {
        load();
        return g_width;
    }

    float height() {
        load();
        return g_height;
    }

    void setSize(float width, float height) {
        load();
        g_width = sane(width);
        g_height = sane(height);
        Mod::get()->setSavedValue<double>("hack_hitbox_width", g_width);
        Mod::get()->setSavedValue<double>("hack_hitbox_height", g_height);
        if (g_sizeOn)
            sizeChanged();
    }

    bool holdOn() {
        return g_own[0].held || g_own[1].held;
    }

    void setHoldOn(bool on) {
        auto* layer = GJBaseGameLayer::get();
        if (on == holdOn() || (on && (!layer || !layer->m_player1)))
            return;
        g_own[0].held = on;
        g_own[1].held = on && layer->m_gameState.m_isDualMode && layer->m_player2;
        if (on) {
            g_own[0].height = layer->m_player1->getPosition().y;
            if (g_own[1].held)
                g_own[1].height = layer->m_player2->getPosition().y;
        }
        ownChanged();
    }

    bool bothHeld() {
        return g_own[0].held && g_own[1].held;
    }

    float heldAt(bool second) {
        return g_own[second || !g_own[0].held].height;
    }

    void setHeldAt(float height, bool second) {
        if (!(second ? bothHeld() : holdOn()) || !std::isfinite(height))
            return;
        g_own[second || !g_own[0].held].height = std::clamp(height, -1.0e6f, 1.0e6f);
        ownChanged();
    }

    bool macroDecides() {
        auto* gb = GucciEngine::get();
        return gb->isPlaying() && !gb->replay.m_actionAtom.empty();
    }

    gb::PlayerBox began() {
        return g_began[0];
    }

    bool keepsNow() {
        return g_keep;
    }

    void keepNow() {
        g_keep = true;
    }

    gb::PlayerBox now(bool player2) {
        if (!g_touched || !live())
            return {};
        if (g_pinned)
            return g_pin[player2];
        // The Classic pathfinder's macro can't say it, so it searches with
        // GD's own. (It plays its first run with no macro yet: that one had
        // the page's, and the later ones went on from its checkpoints.)
        if (Pathfinder::get()->active)
            return {};
        return (macroDecides() ? g_played : g_own)[player2];
    }

    bool changed() {
        return g_touched && (!now(false).plain() || !now(true).plain());
    }

    void startTick(GJBaseGameLayer* layer) {
        auto* gb = GucciEngine::get();
        if (gb->isRecording()) {
            uint32_t const frame = gb->updater.getFrame();
            if (g_fresh || frame == 0) {
                g_fresh = false;
                g_beganAt = frame;
                g_began[0] = g_own[0];
                g_began[1] = g_own[1];
            }
            if (g_look) {
                g_look = false;
                // On the tick that's starting, like an input: playback looks
                // one frame ahead.
                record(frame + 1);
            }
        }
        if (g_touched)
            fitBoth(layer);
    }

    void play(GJBaseGameLayer* layer, bool player2, gb::PlayerBox const& box) {
        if (!box.valid())
            return;
        g_played[player2] = box;
        g_touched |= !box.plain();
        if (g_touched)
            fitBoth(layer);
    }

    void fit(PlayerObject* player) {
        if (g_touched && player)
            size(player, now(player->m_isSecondPlayer));
    }

    void hold(PlayerObject* player) {
        if (!g_touched || !player || player->m_isDead)
            return;
        auto const box = now(player->m_isSecondPlayer);
        if (!box.held)
            return;
        // The node's position is the one that counts inside a tick; GD copies
        // it into m_position at the end of one.
        auto at = player->getPosition();
        if (at.y != box.height) {
            at.y = box.height;
            player->setPosition(at);
        }
        player->m_yVelocity = 0.0;
    }

    void recordingStarts(bool newRun) {
        if (g_pinned)
            return;
        g_look = true;
        if (newRun) {
            g_fresh = true;
            g_keep = true;
        }
    }

    void playingStarts(gb::PlayerBox const (&now)[2]) {
        if (g_pinned)
            return;
        g_played[0] = now[0];
        g_played[1] = now[1];
        g_touched |= !now[0].plain() || !now[1].plain();
    }

    void recordingGoesOn(gb::PlayerBox const (&now)[2], gb::PlayerBox const (&start)[2]) {
        if (g_pinned)
            return;
        take(now);
        g_began[0] = start[0];
        g_began[1] = start[1];
        g_beganAt = 0;
        g_fresh = false;
        g_keep = false;
        g_look = true;
    }

    void runBeginsHere() {
        g_fresh = true;
        g_keep = false;
    }

    void afterReset(uint32_t frame, gb::PlayerBox const (&handed)[2]) {
        if (g_pinned)
            return;
        auto* gb = GucciEngine::get();
        bool const fromStart = frame == 0;
        if (gb->isRecording()) {
            // Back to before the run began, or to the very frame it began on:
            // nothing it recorded is left, so it begins again from there.
            bool const again = fromStart || g_fresh || frame <= g_beganAt;
            // Two resets with no tick between them: the run in between never
            // began, and g_began is still an older one's.
            if (!again)
                take(handed);
            else if (!g_keep && !g_fresh)
                take(g_began);
            if (again)
                g_fresh = true;
            g_keep = false;
            g_look = true;
        } else if (macroDecides()) {
            playingStarts(handed);
        } else if (fromStart) {
            // Nobody asked to start the level at that height.
            g_own[0].held = g_own[1].held = false;
        }
    }

    void levelClosed() {
        // The next level's recording starts as this run began, as a restart
        // here would have, but not at this level's height. Now, so the page
        // says it before that level opens.
        if (GucciEngine::get()->isRecording() && !g_fresh && !g_keep)
            take(g_began);
        g_own[0].held = g_own[1].held = false;
        g_played[0] = g_played[1] = {};
        g_fresh = g_keep = true;
        g_look = true;
    }

    Pinned::Pinned() {
        g_pin[0] = now(false);
        g_pin[1] = now(true);
        g_pinned = true;
    }

    Pinned::~Pinned() {
        g_pinned = false;
    }

    void letGo() {
        if (auto* layer = GJBaseGameLayer::get(); layer && g_touched)
            for (auto* p : {layer->m_player1, layer->m_player2})
                if (p)
                    size(p, {});
    }

} // namespace gucci::playerbox
