#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace gucci {

    namespace gb {

        enum class ActionType : uint8_t {
            Jump = 1,
            Left = 2,
            Right = 3,
            Death = 10,
            Restart = 11,
            RestartFull = 12,
            TPS = 20,
            Player = 30,
        };

        // The size of a player's hitbox and a height it is held at
        // (hacks/player_box.hpp). As GD has the player: 1, 1, not held.
        struct PlayerBox {
            static constexpr float kMin = 0.01f, kMax = 5.f;

            float x = 1.f;       // the hitbox's width, times GD's own
            float y = 1.f;       // its height, the same way
            bool held = false;   // kept at `height`, whatever would move it
            float height = 0.f;  // of the player's middle, in GD's units

            bool sized() const { return x != 1.f || y != 1.f; }
            bool plain() const { return !sized() && !held; }
            bool valid() const {
                return x >= kMin && x <= kMax && y >= kMin && y <= kMax &&
                       (!held || std::abs(height) <= 1.0e6f);  // false for a NaN too
            }
            bool operator==(PlayerBox const& o) const {
                return x == o.x && y == o.y && held == o.held && (!held || height == o.height);
            }
        };

        struct Action {
            uint32_t m_frame = 0;
            ActionType m_type = ActionType::Jump;
            bool m_holding = false;
            bool m_player2 = false;
            double m_tps = 0.0;
            // Where inside its tick the input landed, 0 <= m_subtick < 1 --
            // anticroom's SCBF (sub-tick CBF). 0 is the tick edge, which is
            // what every input was before, and what every macro without the
            // GBR6 sub-tick section loads as. Playback arms the CBF engine
            // from it (processReplayAction), so the input fires this far into
            // the physics step instead of at its start. Last so every brace
            // initialiser in the codebase still means what it meant.
            double m_subtick = 0.0;
            // ActionType::Player: what m_player2's player has from this tick on.
            PlayerBox m_box{};

            bool operator<(const Action& o) const {
                return m_frame < o.m_frame;
            }
            bool operator>(const Action& o) const {
                return m_frame > o.m_frame;
            }
            bool isInput() const {
                return (uint8_t)m_type <= 3;
            }
        };

        struct ActionAtom {
            std::vector<Action> m_actions;

            size_t length() const {
                return m_actions.size();
            }
            bool empty() const {
                return m_actions.empty();
            }
            void clear() {
                m_actions.clear();
            }

            // `subtick`: where inside its tick it lands, 0 for the edge.
            //
            // GucciBot (2026-12-27): a tick's inputs are kept in the order it
            // plays them: the ones on its edge, then the ones inside it
            // (processReplayAction). A recording hears of the ones inside
            // first, so one on the edge goes in ahead of them.
            bool addAction(uint32_t frame, ActionType type, bool holding, bool player2, double subtick = 0.0) {
                if (!(subtick > 0.0 && subtick < 1.0))
                    subtick = 0.0;
                auto const inside = [](Action const& a) { return a.isInput() && a.m_subtick > 0.0; };
                auto at = m_actions.end();
                if ((uint8_t)type <= 3 && subtick == 0.0)
                    while (at != m_actions.begin() && (at - 1)->m_frame == frame && inside(*(at - 1)))
                        --at;
                // A button event that repeats that button's previous event on
                // the same frame says nothing new, and is dropped. Only the
                // previous one: this used to drop it if the same event was
                // anywhere on the frame, and release, press, release -- a tap
                // from a held button, which the Absense pathfinder plays all
                // the time (and its orb spam is press, release, press) -- lost
                // its last event. The game ended the tick with the button up,
                // the macro with it down, and the replay died (Zafari 2,
                // 2026-09-28: tick 1658, a replay death at 2154). Silicate
                // records every event. GucciBot (2026-12-27): one inside the
                // tick stays after the same one on its edge: the tick is played
                // in two parts then, and has to be again. One on the edge was
                // dropped after the same one inside, and played late.
                if ((uint8_t)type <= 3) {
                    for (auto it = at; it != m_actions.begin();) {
                        --it;
                        if (it->m_frame != frame || (subtick > 0.0 && !inside(*it)))
                            break;
                        if (it->m_type == type && it->m_player2 == player2) {
                            if (it->m_holding == holding)
                                return false;
                            break;
                        }
                    }
                }
                m_actions.insert(at, {frame, type, holding, player2, 0.0, subtick});
                return true;
            }
            void addTpsChange(uint32_t frame, double tps) {
                m_actions.push_back({frame, ActionType::TPS, false, false, tps});
            }
            // Changed twice before one tick, only the last one ever counts.
            void addBox(uint32_t frame, bool player2, PlayerBox const& box) {
                for (auto it = m_actions.rbegin(); it != m_actions.rend() && it->m_frame == frame; ++it)
                    if (it->m_type == ActionType::Player && it->m_player2 == player2) {
                        it->m_box = box;
                        return;
                    }
                Action a{frame, ActionType::Player, false, player2};
                a.m_box = box;
                m_actions.push_back(a);
            }
            void clipFrom(uint32_t frame) {
                m_actions.erase(std::remove_if(m_actions.begin(),
                                               m_actions.end(),
                                               [frame](const Action& a) {
                                                   return a.m_frame >= frame;
                                               }),
                                m_actions.end());
            }
        };

    } // namespace gb

} // namespace gucci
