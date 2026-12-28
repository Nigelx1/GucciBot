#include "ui/step_buttons.hpp"

#include "core/GucciBot.hpp"
#include "core/bot_switch.hpp"
#include "hacks/legit.hpp"
#include "hacks/safemode.hpp"
#include "render/renderer.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/PlayLayer.hpp>
#include <Geode/binding/UILayer.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <initializer_list>
#include <utility>
#include <vector>

using namespace geode::prelude;

namespace gucci::ui::stepbuttons {

    namespace {

        using Clock = std::chrono::steady_clock;
        using namespace std::chrono_literals;

        constexpr char const* kSaveOn = "step_buttons";
        constexpr char const* kSaveX = "step_buttons_x";
        constexpr char const* kSaveY = "step_buttons_y";

        constexpr float kRadius = 18.f; // a finger's width across
        constexpr float kApart = 44.f;  // from one's middle to the next one's
        constexpr float kReach = 21.f;  // a touch this near still counts
        constexpr float kNearEdge = 10.f;
        constexpr int kTouchPriority = -100000; // before the level's own touches
        constexpr auto kFirstRepeat = 400ms, kRepeat = 50ms;

        enum Which { Back, Pause, Forward, kCount };

        bool saved(char const* key) {
            return Mod::get()->getSavedValue<bool>(key, false);
        }
        bool& isOn() {
            static bool s_on = saved(kSaveOn);
            return s_on;
        }
        bool g_moving = false;

        class Pad final : public CCLayer {
        public:
            static inline Pad* s_now = nullptr;

            static Pad* make() {
                auto* pad = new Pad;
                if (pad->init()) {
                    pad->autorelease();
                    return pad;
                }
                delete pad;
                return nullptr;
            }
            ~Pad() override {
                if (s_now == this)
                    s_now = nullptr;
            }

            // Every drawn frame.
            void tick(PlayLayer* pl) {
                this->setVisible(!pl->m_isPaused && !pl->m_hasCompletedLevel);
                if (!this->isVisible())
                    letGo();
                auto const now = Clock::now();
                for (int const b : {Back, Forward})
                    if (m_finger[b] && now >= m_again[b]) {
                        m_again[b] = now + kRepeat;
                        press(b, true);
                    }
                redraw();
            }

        private:
            bool init() override {
                if (!CCLayer::init())
                    return false;
                s_now = this;
                this->setID("step-buttons"_spr);
                m_face = CCDrawNode::create();
                // Its own way of mixing takes see-through white as white.
                m_face->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
                this->addChild(m_face);
                m_at = place({static_cast<float>(Mod::get()->getSavedValue<double>(kSaveX, 1.0)),
                              static_cast<float>(Mod::get()->getSavedValue<double>(kSaveY, 0.0))});
                this->setTouchEnabled(true);
                return true;
            }
            void registerWithTouchDispatcher() override {
                CCTouchDispatcher::get()->addTargetedDelegate(this, kTouchPriority, true);
            }

            // Where the middle one can be: all three inside the notch and the
            // rounded corners.
            static CCRect room() {
                CCRect r = geode::utils::getSafeAreaRect();
                if (r.size.width < 100.f || r.size.height < 100.f)
                    r = CCRect(CCPoint(0.f, 0.f), CCDirector::get()->getWinSize());
                float const x = kApart + kRadius + kNearEdge, y = kRadius + kNearEdge;
                return {r.origin.x + x,
                        r.origin.y + y,
                        r.size.width - 2.f * x,
                        r.size.height - 2.f * y};
            }
            // Saved as a part of that, so it fits any screen.
            static CCPoint place(CCPoint part) {
                CCRect const r = room();
                return {r.origin.x + std::clamp(part.x, 0.f, 1.f) * r.size.width,
                        r.origin.y + std::clamp(part.y, 0.f, 1.f) * r.size.height};
            }
            void keepPlace() const {
                CCRect const r = room();
                Mod::get()->setSavedValue<double>(kSaveX, (m_at.x - r.origin.x) / r.size.width);
                Mod::get()->setSavedValue<double>(kSaveY, (m_at.y - r.origin.y) / r.size.height);
            }
            CCPoint middle(int b) const {
                return {m_at.x + (b - Pause) * kApart, m_at.y};
            }
            int under(CCPoint at) const {
                for (int b = 0; b < kCount; ++b)
                    if (ccpDistance(at, middle(b)) <= kReach)
                        return b;
                return -1;
            }

            static bool works(int b) {
                auto const& upd = GucciEngine::get()->updater;
                return b == Pause || (upd.m_paused && (b == Forward || upd.m_backwardsStepping));
            }
            void press(int b, bool again) {
                auto& upd = GucciEngine::get()->updater;
                if (!works(b)) {
                    if (!again && b == Back && upd.m_paused)
                        Notification::create("Turn on Backwards stepping first (Frame stepper)",
                                             NotificationIcon::Info)
                            ->show();
                    return;
                }
                if (legit::blockKey())
                    return;
                if (b == Pause)
                    upd.togglePaused();
                else if (b == Forward)
                    upd.userStepForward();
                else
                    (void)upd.userStepBack();
            }
            void letGo() {
                m_finger.fill(nullptr);
                m_drag = nullptr;
            }

            bool ccTouchBegan(CCTouch* touch, CCEvent*) override {
                int const b = this->isVisible() ? under(touch->getLocation()) : -1;
                if (b < 0)
                    return false;
                if (g_moving) {
                    if (!m_drag) {
                        m_drag = touch;
                        m_from = touch->getLocation();
                        m_wasAt = m_at;
                        m_moved = false;
                    }
                    return true;
                }
                m_finger[b] = touch;
                m_again[b] = Clock::now() + kFirstRepeat;
                press(b, false);
                return true;
            }
            void ccTouchMoved(CCTouch* touch, CCEvent*) override {
                if (touch != m_drag)
                    return;
                CCPoint const by = ccpSub(touch->getLocation(), m_from);
                m_moved = m_moved || ccpLength(by) > 6.f;
                if (!m_moved)
                    return;
                CCRect const r = room();
                m_at = CCPoint(std::clamp(m_wasAt.x + by.x, r.getMinX(), r.getMaxX()),
                               std::clamp(m_wasAt.y + by.y, r.getMinY(), r.getMaxY()));
            }
            void ccTouchEnded(CCTouch* touch, CCEvent*) override {
                for (auto& finger : m_finger)
                    if (finger == touch)
                        finger = nullptr;
                if (touch != m_drag)
                    return;
                m_drag = nullptr;
                if (m_moved)
                    return keepPlace();
                g_moving = false;
                Notification::create("The step buttons stay here now", NotificationIcon::Success)
                    ->show();
            }
            void ccTouchCancelled(CCTouch* touch, CCEvent*) override {
                for (auto& finger : m_finger)
                    if (finger == touch)
                        finger = nullptr;
                if (touch == m_drag)
                    m_drag = nullptr;
            }

            // Drawn again only when something about it changed.
            struct Look {
                CCPoint at;
                bool paused = false, back = false, moving = false;
                std::array<bool, kCount> down{};
                bool operator==(Look const& o) const {
                    return at.x == o.at.x && at.y == o.at.y && paused == o.paused &&
                           back == o.back && moving == o.moving && down == o.down;
                }
            };
            void shape(CCPoint at, std::initializer_list<CCPoint> corners, ccColor4F color) {
                std::vector<CCPoint> v;
                for (auto const& c : corners)
                    v.push_back(ccpAdd(at, c));
                m_face->drawPolygon(
                    v.data(), static_cast<unsigned>(v.size()), color, 0.f, {0.f, 0.f, 0.f, 0.f});
            }
            void redraw() {
                auto const& upd = GucciEngine::get()->updater;
                Look look{m_at, upd.m_paused, works(Back), g_moving};
                for (int b = 0; b < kCount; ++b)
                    look.down[b] = m_finger[b] != nullptr;
                if (m_drawn && look == m_look)
                    return;
                m_look = look;
                m_drawn = true;
                m_face->clear();
                for (int b = 0; b < kCount; ++b) {
                    CCPoint const at = middle(b);
                    std::array<CCPoint, 40> ring;
                    for (size_t i = 0; i < ring.size(); ++i) {
                        float const a =
                            6.2831853f * static_cast<float>(i) / static_cast<float>(ring.size());
                        ring[i] =
                            CCPoint(at.x + kRadius * std::cos(a), at.y + kRadius * std::sin(a));
                    }
                    m_face->drawPolygon(ring.data(),
                                        static_cast<unsigned>(ring.size()),
                                        {0.f, 0.f, 0.f, look.down[b] ? 0.75f : 0.45f},
                                        0.7f,
                                        g_moving ? ccColor4F{1.f, 0.9f, 0.2f, 0.9f}
                                                 : ccColor4F{1.f, 1.f, 1.f, 0.6f});
                    ccColor4F const ink = g_moving || works(b)
                                              ? ccColor4F{1.f, 1.f, 1.f, 1.f}
                                              : ccColor4F{0.38f, 0.43f, 0.52f, 1.f};
                    if (b == Pause && !look.paused) {
                        shape(at, {{-6.f, -7.f}, {-2.f, -7.f}, {-2.f, 7.f}, {-6.f, 7.f}}, ink);
                        shape(at, {{2.f, -7.f}, {6.f, -7.f}, {6.f, 7.f}, {2.f, 7.f}}, ink);
                    } else if (b == Pause) {
                        shape(at, {{-5.f, -8.f}, {8.f, 0.f}, {-5.f, 8.f}}, ink);
                    } else {
                        float const s = b == Forward ? 1.f : -1.f;
                        shape(at, {{-7.f * s, -7.f}, {4.f * s, 0.f}, {-7.f * s, 7.f}}, ink);
                        shape(at,
                              {{5.f * s, -7.f}, {8.f * s, -7.f}, {8.f * s, 7.f}, {5.f * s, 7.f}},
                              ink);
                    }
                }
            }

            CCDrawNode* m_face = nullptr;
            CCPoint m_at;
            std::array<CCTouch*, kCount> m_finger{}; // whose finger is on it; only compared
            std::array<Clock::time_point, kCount> m_again{};
            CCTouch* m_drag = nullptr;
            CCPoint m_from, m_wasAt;
            bool m_moved = false;
            Look m_look;
            bool m_drawn = false;
        };

    } // namespace

    bool possible() {
#if defined(GEODE_IS_MOBILE)
        return true;
#else
        return safemode::testLaunch();
#endif
    }
    bool on() {
        return isOn();
    }
    void setOn(bool on, bool save) {
        isOn() = on;
        if (save)
            Mod::get()->setSavedValue(kSaveOn, on);
    }
    bool moving() {
        return g_moving;
    }
    void startMoving() {
        g_moving = true;
    }

    void service() {
        auto* pl = PlayLayer::get();
        // Not in a rendered video.
        bool const want = isOn() && possible() && pl && pl->m_uiLayer && botswitch::on() &&
                          !SLRenderer::get()->isRecording();
        // The one in a level that's closing goes too.
        if (Pad::s_now && (!want || Pad::s_now->getParent() != pl->m_uiLayer))
            std::exchange(Pad::s_now, nullptr)->removeFromParent();
        if (!want) {
            g_moving = false;
            return;
        }
        if (!Pad::s_now) {
            if (auto* pad = Pad::make())
                pl->m_uiLayer->addChild(pad, 10000);
        }
        if (Pad::s_now)
            Pad::s_now->tick(pl);
    }

} // namespace gucci::ui::stepbuttons
