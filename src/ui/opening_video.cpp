// The opening video: the layer over the main menu, the decode thread, the
// sound and the saved switch. See opening_video.hpp for the shape of it.

#include "ui/opening_video.hpp"

#include "audio/bigbrrr.hpp"
#include "core/bot_switch.hpp"
#include "core/geode_compat.hpp"  // gucci::pathToString, gucci::stdPath
#include "core/mcp_only.hpp"
#include "core/standdown.hpp"
#include "hacks/safemode.hpp"
#include "render/renderer.hpp"
#include "render/saved_gl.hpp"
#include "render/video_decoder.hpp"
#include "ui/ui.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/FMODAudioEngine.hpp>
#include <Geode/utils/Keyboard.hpp>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace geode::prelude;

namespace gucci::openingvideo {

    namespace {

        namespace fs = std::filesystem;
        using Clock = std::chrono::steady_clock;

        constexpr char kVideoFile[] = "opening.mp4";
        constexpr char kSoundFile[] = "opening.ogg";

        constexpr char kKeyOn[] = "opening_video";               // the switch
        constexpr char kKeyRunning[] = "opening_video_running";  // up while it plays by itself (the crash guard)
        constexpr char kKeyPlayed[] = "opening_video_played";    // it has played by itself once
        constexpr char kKeyAsked[] = "opening_video_asked";      // the switch was the first thing in the menu once

        // A click or key before this is one meant for the loading screen.
        constexpr double kNoSkipSec = 0.6;
        // No picture by then: the main menu isn't kept waiting any longer.
        constexpr double kOpenLimitSec = 4.0;
        constexpr double kFadeSec = 0.4;
        // Before every popup (GD's take touches from -500 down): one that comes
        // up meanwhile waits under the video, its buttons out of reach.
        constexpr int kTouchPriority = -1000000;

        double since(Clock::time_point t) {
            return std::chrono::duration<double>(Clock::now() - t).count();
        }

        // ---- the decode thread. It opens the file, answers the newest time
        // asked for, and closes the file when told to stop. A finished picture
        // is swapped into `shared`, and the main thread swaps it out again.

        struct Worker {
            std::thread thread;
            std::mutex m;
            std::condition_variable cv;
            bool stop = false;
            bool hasRequest = false;
            double request = 0.0;

            bool open = false;
            std::string failure;
            int width = 0, height = 0;
            double duration = 0.0;

            bool fresh = false;
            std::vector<uint8_t> shared;
            double sharedPts = -1.0;
        };

        void decodeThread(Worker* w, fs::path path) {
            VideoDecoder decoder;
            std::string why;
            if (!SLRenderer::get()->isFFmpegLoaded())
                why = "FFmpeg didn't load";
            else if (!decoder.open(path, 1920))
                why = "FFmpeg couldn't open it";
            {
                std::lock_guard lock(w->m);
                w->failure = why;
                w->open = why.empty();
                w->width = decoder.width();
                w->height = decoder.height();
                w->duration = decoder.durationSec();
            }
            if (!why.empty())
                return;
            std::vector<uint8_t> local;
            for (;;) {
                double want = 0.0;
                {
                    std::unique_lock lock(w->m);
                    w->cv.wait(lock, [w] { return w->stop || w->hasRequest; });
                    if (w->stop)
                        break;
                    want = w->request;
                    w->hasRequest = false;
                }
                if (!decoder.getFrameAt(want, local))
                    continue;
                std::lock_guard lock(w->m);
                w->shared.swap(local);
                w->sharedPts = decoder.framePtsSec();
                w->fresh = true;
            }
            decoder.close();
        }

        // ---- what came of the last one, for the log and gucci_opening_video

        struct Report {
            int plays = 0;
            std::string last = "not played this launch";
            int pictures = 0;        // different pictures shown
            double picturesAt = 0;   // the last one's time in the video
            double worstOff = 0;     // the furthest a new picture was from the sound, s
            double longestStill = 0; // the longest one picture stayed, s
            double openSec = 0;      // from the menu to the first picture
            double played = 0;       // how far it got, s
            std::string sound = "none";
        };
        Report g_report;

        std::vector<std::function<void()>> g_waiting;

        FMOD::ChannelGroup* menuMusic() {
            auto* engine = FMODAudioEngine::sharedEngine();
            return engine ? engine->m_backgroundMusicChannel : nullptr;
        }

        // ---- the layer

        class Player;
        Player* g_player = nullptr;

        class Player final : public CCLayerColor {
            enum class Phase { Opening, Playing, Leaving };

            Phase m_phase = Phase::Opening;
            bool m_byItself = false;  // at launch, rather than Watch it again
            bool m_done = false;
            bool m_moving = false;    // from the menu's layer to its scene (stayOnTop)
            Clock::time_point m_began = Clock::now();
            Clock::time_point m_lastUpdate = Clock::now();
            Clock::time_point m_pictureAt = Clock::now();
            Clock::time_point m_leftAt = Clock::now();
            double m_clock = 0.0;  // where the video is, s

            Worker* m_worker = nullptr;
            std::vector<uint8_t> m_pixels;
            CCSprite* m_picture = nullptr;
            CCLabelBMFont* m_hint = nullptr;
            int m_width = 0, m_height = 0;
            double m_duration = 0.0;

            FMOD::System* m_system = nullptr;
            FMOD::Sound* m_sound = nullptr;
            FMOD::Channel* m_channel = nullptr;
            double m_soundLag = 0.0;  // what's heard is this far behind the channel's position
            bool m_holdsMusic = false;

        public:
            static Player* create(bool byItself) {
                auto* p = new Player();
                p->m_byItself = byItself;
                if (p->init()) {
                    p->autorelease();
                    return p;
                }
                delete p;
                return nullptr;
            }

            bool init() override {
                if (!CCLayerColor::initWithColor({0, 0, 0, 255}))
                    return false;
                this->setID("opening-video"_spr);
                m_worker = new Worker();
                m_worker->thread =
                    std::thread(decodeThread, m_worker, gucci::stdPath(Mod::get()->getResourcesDir()) / kVideoFile);
                openSound();
                holdMusic();
                this->setTouchEnabled(true);
                this->setKeypadEnabled(true);
                this->scheduleUpdateWithPriority(1000);  // after whatever else puts something up
                return true;
            }

            // Every way out: played to the end, skipped, or its scene went away
            // under it (another mod changing scenes).
            void onExit() override {
                if (!m_moving)
                    finish("its screen went away");
                CCLayerColor::onExit();
            }

            // Over everything there is, popups included: at launch GD, Geode or
            // another mod may put one up at any moment, and it's there to be
            // answered when the video is over. It starts inside the menu's layer
            // (there's no scene yet) and goes to the scene, where popups go.
            void stayOnTop() {
                auto* scene = CCDirector::get()->getRunningScene();
                if (!scene || typeinfo_cast<CCTransitionScene*>(scene))
                    return;
                CCNode* up = this->getParent();
                while (up && up != scene)
                    up = up->getParent();
                if (!up)
                    return;
                int top = INT_MIN;
                for (auto* child : CCArrayExt<CCNode*>(scene->getChildren()))
                    if (child != this)
                        top = std::max(top, child->getZOrder());
                int const above = std::min(top, INT_MAX - 1) + 1;
                if (this->getParent() != scene) {
                    m_moving = true;
                    this->retain();
                    this->removeFromParentAndCleanup(false);
                    scene->addChild(this, above);
                    this->release();
                    m_moving = false;
                } else if (this->getZOrder() < above) {
                    scene->reorderChild(this, above);
                }
            }

            void registerWithTouchDispatcher() override {
                CCTouchDispatcher::get()->addTargetedDelegate(this, kTouchPriority, true);
            }
            bool ccTouchBegan(CCTouch*, CCEvent*) override {
                return true;
            }
            void ccTouchEnded(CCTouch*, CCEvent*) override {
                trySkip("a click");
            }
            void keyBackClicked() override {
                trySkip("the back key");
            }

            bool canSkip() const {
                return m_phase != Phase::Leaving && since(m_began) >= kNoSkipSec;
            }
            void trySkip(const char* why) {
                if (canSkip())
                    leave(std::string("skipped with ") + why);
            }

            void leave(std::string why) {
                if (m_phase == Phase::Leaving)
                    return;
                g_report.last = std::move(why);
                m_phase = Phase::Leaving;
                m_leftAt = Clock::now();
                releaseMusic();
            }

            void update(float) override {
                double const dt = std::clamp(since(m_lastUpdate), 0.0, 0.25);
                m_lastUpdate = Clock::now();
                stayOnTop();
                poll();
                switch (m_phase) {
                    case Phase::Opening:
                        holdMusic();
                        if (!failure().empty()) {
                            leave("couldn't play: " + failure());
                        } else if (m_picture) {
                            g_report.openSec = since(m_began);
                            m_phase = Phase::Playing;
                            startSound();
                        } else if (since(m_began) > kOpenLimitSec) {
                            leave("couldn't play: no picture after a few seconds");
                        } else {
                            ask(0.0);
                        }
                        break;
                    case Phase::Playing:
                        holdMusic();
                        advance(dt);
                        g_report.played = m_clock;
                        if (m_clock >= m_duration)
                            leave("played to the end");
                        else
                            ask(std::max(0.0, m_clock));
                        fadeHint();
                        break;
                    case Phase::Leaving: {
                        float const left = 1.f - static_cast<float>(std::min(1.0, since(m_leftAt) / kFadeSec));
                        auto const opacity = static_cast<GLubyte>(std::lround(left * 255.f));
                        this->setOpacity(opacity);
                        if (m_picture)
                            m_picture->setOpacity(opacity);
                        if (m_hint)
                            m_hint->setVisible(false);
                        if (m_channel)
                            m_channel->setVolume(volume() * left);
                        if (left <= 0.f)
                            this->removeFromParent();  // onExit finishes it
                        break;
                    }
                }
            }

            matjson::Value live() {
                auto s = matjson::Value::object();
                s["phase"] = m_phase == Phase::Opening ? "opening" : m_phase == Phase::Playing ? "playing" : "leaving";
                s["seconds"] = m_clock;
                double heard = 0.0;
                if (soundAt(heard))
                    s["sound_seconds"] = heard;
                s["width"] = m_width;
                s["height"] = m_height;
                s["length"] = m_duration;
                s["volume"] = static_cast<double>(volume());
                bool paused = false;
                if (auto* music = menuMusic())
                    music->getPaused(&paused);
                s["menu_music_held"] = m_holdsMusic && paused;
                return s;
            }

        private:
            // ---- the picture

            std::string failure() {
                std::lock_guard lock(m_worker->m);
                return m_worker->failure;
            }

            void ask(double sec) {
                {
                    std::lock_guard lock(m_worker->m);
                    m_worker->request = sec;
                    m_worker->hasRequest = true;
                }
                m_worker->cv.notify_one();
            }

            // The newest finished picture, onto the screen.
            void poll() {
                double pts = -1.0;
                {
                    std::lock_guard lock(m_worker->m);
                    m_width = m_worker->width;
                    m_height = m_worker->height;
                    m_duration = m_worker->duration;
                    if (!m_worker->fresh)
                        return;
                    m_pixels.swap(m_worker->shared);
                    pts = m_worker->sharedPts;
                    m_worker->fresh = false;
                }
                if (m_width <= 0 || m_height <= 0 ||
                    m_pixels.size() < static_cast<size_t>(m_width) * static_cast<size_t>(m_height) * 4)
                    return;
                if (m_picture) {
                    SavedGl const saved;
                    glBindTexture(GL_TEXTURE_2D, m_picture->getTexture()->getName());
                    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, m_width, m_height, GL_RGBA, GL_UNSIGNED_BYTE,
                                    m_pixels.data());
                } else {
                    makePicture();
                }
                g_report.longestStill = g_report.pictures ? std::max(g_report.longestStill, since(m_pictureAt)) : 0.0;
                m_pictureAt = Clock::now();
                ++g_report.pictures;
                g_report.picturesAt = pts;
                if (m_phase == Phase::Playing)
                    g_report.worstOff = std::max(g_report.worstOff, std::abs(pts - m_clock));
            }

            void makePicture() {
                auto* texture = new CCTexture2D();
                bool made = false;
                {
                    SavedGl const saved;
                    made = texture->initWithData(m_pixels.data(), kCCTexture2DPixelFormat_RGBA8888,
                                                 static_cast<unsigned int>(m_width), static_cast<unsigned int>(m_height),
                                                 CCSize(static_cast<float>(m_width), static_cast<float>(m_height)));
                }
                if (made)
                    m_picture = CCSprite::createWithTexture(texture);
                texture->release();
                if (!m_picture)
                    return;
                // As big as fits, its shape kept: the rest of the screen is black.
                CCSize const screen = CCDirector::get()->getWinSize();
                CCSize const size = m_picture->getContentSize();
                m_picture->setScale(std::min(screen.width / size.width, screen.height / size.height));
                m_picture->setPosition(screen / 2.f);
                this->addChild(m_picture);
                m_hint = CCLabelBMFont::create("Click or Esc to skip", "chatFont.fnt");
                if (m_hint) {
                    m_hint->setScale(0.5f);
                    m_hint->setAnchorPoint({1.f, 0.f});
                    m_hint->setPosition({screen.width - 8.f, 6.f});
                    m_hint->setOpacity(150);
                    this->addChild(m_hint, 1);
                }
            }

            // The hint shows for the first seconds, then gets out of the way.
            void fadeHint() {
                if (m_hint)
                    m_hint->setOpacity(static_cast<GLubyte>(std::lround(150.0 * std::clamp(6.0 - m_clock, 0.0, 1.0))));
            }

            // ---- the sound

            float volume() const {
                auto* engine = FMODAudioEngine::sharedEngine();
                return engine ? std::clamp(engine->getBackgroundMusicVolume(), 0.f, 1.f) : 0.f;
            }

            void openSound() {
                auto* engine = FMODAudioEngine::sharedEngine();
                m_system = engine ? engine->m_system : nullptr;
                if (!m_system) {
                    g_report.sound = "the game's sound system isn't up";
                    return;
                }
                std::string const name =
                    gucci::pathToString(gucci::stdPath(Mod::get()->getResourcesDir()) / kSoundFile);
                FMOD_RESULT const opened =
                    m_system->createSound(name.c_str(), FMOD_DEFAULT | FMOD_CREATESTREAM | FMOD_LOOP_OFF, nullptr, &m_sound);
                if (opened != FMOD_OK) {
                    m_sound = nullptr;
                    g_report.sound = fmt::format("FMOD couldn't open it (error {})", static_cast<int>(opened));
                    log::warn("[opening video] no sound: {}", g_report.sound);
                    return;
                }
                // FMOD mixes this far ahead of what's heard; one picture less,
                // since a picture takes about that long to be seen.
                unsigned int block = 0;
                int blocks = 0, rate = 0;
                m_system->getDSPBufferSize(&block, &blocks);
                m_system->getSoftwareFormat(&rate, nullptr, nullptr);
                if (rate > 0 && blocks > 1)
                    m_soundLag = std::clamp(static_cast<double>(block) * (blocks - 1) / rate - 1.0 / 30.0, 0.0, 0.2);
                g_report.sound = "ready";
            }

            void startSound() {
                if (!m_sound)
                    return;
                // Paused until its volume is set, so it never starts loud.
                if (m_system->playSound(m_sound, nullptr, true, &m_channel) != FMOD_OK || !m_channel) {
                    m_channel = nullptr;
                    g_report.sound = "FMOD couldn't play it";
                    log::warn("[opening video] no sound: {}", g_report.sound);
                    return;
                }
                m_channel->setVolume(volume());
                m_channel->setPaused(false);
                g_report.sound = "playing";
            }

            // Where the sound is (what's heard now), while it plays.
            bool soundAt(double& sec) const {
                bool on = false;
                unsigned int ms = 0;
                if (!m_channel || m_channel->isPlaying(&on) != FMOD_OK || !on ||
                    m_channel->getPosition(&ms, FMOD_TIMEUNIT_MS) != FMOD_OK)
                    return false;
                sec = ms / 1000.0 - m_soundLag;
                return true;
            }

            // The video's clock runs by itself and is drawn to the sound's:
            // FMOD's position moves in steps, which would show as unevenness.
            void advance(double dt) {
                m_clock += dt;
                double heard = 0.0;
                if (soundAt(heard)) {
                    double const off = heard - m_clock;
                    m_clock += std::abs(off) > 0.15 ? off : off * std::min(1.0, dt * 3.0);
                }
                if (m_channel)
                    m_channel->setVolume(volume());
            }

            // The menu's own music stands still from its first note until the
            // video is over. GD starts it (and may start it again) by itself,
            // so this is seen to every frame.
            void holdMusic() {
                auto* music = menuMusic();
                if (!music)
                    return;
                bool paused = false;
                music->getPaused(&paused);
                if (!paused)
                    music->setPaused(true);
                m_holdsMusic = true;
            }
            void releaseMusic() {
                if (!std::exchange(m_holdsMusic, false))
                    return;
                if (auto* music = menuMusic())
                    music->setPaused(false);
            }

            // ---- the end of it, however it came

            void finish(const char* why) {
                if (std::exchange(m_done, true))
                    return;
                if (m_phase != Phase::Leaving)
                    g_report.last = why;
                g_player = nullptr;
                {
                    std::lock_guard lock(m_worker->m);
                    m_worker->stop = true;
                }
                m_worker->cv.notify_all();
                if (m_worker->thread.joinable())
                    m_worker->thread.join();
                delete std::exchange(m_worker, nullptr);
                this->unscheduleUpdate();
                std::vector<uint8_t>().swap(m_pixels);
                auto* engine = FMODAudioEngine::sharedEngine();
                if (engine && engine->m_system == m_system) {  // else it's gone, and its sounds with it
                    if (m_channel)
                        m_channel->stop();
                    if (m_sound)
                        m_sound->release();
                }
                m_channel = nullptr;
                m_sound = nullptr;
                releaseMusic();
                if (m_byItself) {
                    Mod::get()->setSavedValue(kKeyRunning, false);
                    (void)Mod::get()->saveData();
                }
                log::info("[opening video] {} at {:.1f} s of {:.1f}: {} pictures, first one after {:.2f} s, longest {:.0f} ms on "
                          "one, up to {:.0f} ms from the sound ({})",
                          g_report.last, g_report.played, m_duration, g_report.pictures, g_report.openSec,
                          g_report.longestStill * 1000.0, g_report.worstOff * 1000.0, g_report.sound);
                // What waited for it, once this layer is gone.
                if (!g_waiting.empty())
                    Loader::get()->queueInMainThread([waiting = std::exchange(g_waiting, {})] {
                        for (auto const& then : waiting)
                            then();
                    });
            }
        };

        // A test launch leaves it alone unless it's what is being tested.
        bool testAsksForIt() {
            static bool const s_on = [] {
                char const* v = std::getenv("GUCCIBOT_OPENING_VIDEO");
                return v && *v && std::string_view(v) != "0";
            }();
            return s_on;
        }
        bool leftAlone() {
            return !available() || (safemode::testLaunch() && !testAsksForIt());
        }

        bool g_seenMenu = false;
        bool g_asking = false;

        void play(CCNode* over, int z, bool byItself) {
            int const plays = g_report.plays + 1;
            g_report = Report{};
            g_report.plays = plays;
            g_report.last = "playing";
            auto* player = Player::create(byItself);
            if (!player)
                return;
            g_player = player;
            over->addChild(player, z);
        }

    } // namespace

    void menuShown(CCNode* menu) {
        if (std::exchange(g_seenMenu, true) || leftAlone() || !menu)
            return;
        auto* mod = Mod::get();
        // The last launch never got to the end of it, or to a normal exit: it
        // may be what took the game down, so it isn't risked again.
        if (mod->getSavedValue<bool>(kKeyRunning, false)) {
            mod->setSavedValue(kKeyRunning, false);
            mod->setSavedValue(kKeyOn, false);
            (void)mod->saveData();
            log::warn("[opening video] the game went down while it played last time: switched off");
            Notification::create("The opening video didn't finish last time, so it's off now (Settings > Opening video).",
                                 NotificationIcon::Warning, 6.f)
                ->show();
            return;
        }
        if (!on() || !botswitch::on() || standDownBot() || mcponly::launch() || ui::disguised()) {
            log::info("[opening video] not played: {}", !on() ? "switched off" : "GucciBot is off, stands down or is disguised");
            return;
        }
        // On disk before anything of it runs.
        mod->setSavedValue(kKeyRunning, true);
        mod->setSavedValue(kKeyPlayed, true);
        (void)mod->saveData();
        play(menu, 10000, true);
    }

    void whenOver(std::function<void()> then) {
        if (playing())
            g_waiting.push_back(std::move(then));
        else
            then();
    }

    bool playing() {
        return g_player != nullptr;
    }

    bool on() {
        return Mod::get()->getSavedValue<bool>(kKeyOn, true);
    }

    void setOn(bool on) {
        Mod::get()->setSavedValue(kKeyOn, on);
    }

    const char* whyNot() {
        if (PlayLayer::get() || LevelEditorLayer::get())
            return "Leave the level first.";
        return nullptr;
    }

    void watchAgain() {
        auto* scene = CCDirector::get()->getRunningScene();
        if (!available() || playing() || whyNot() || !scene || typeinfo_cast<CCTransitionScene*>(scene))
            return;
        // Never over BIG BRRRR (its switch lasts only this launch).
        auto* brrr = BigBrrrManager::get();
        if (brrr->enabled || brrr->playing())
            brrr->setEnabled(false);
        play(scene, scene->getHighestChildZ() + 1, false);
    }

    bool asking() {
        if (g_asking)
            return true;
        auto* mod = Mod::get();
        if (leftAlone() || !mod->getSavedValue<bool>(kKeyPlayed, false) || mod->getSavedValue<bool>(kKeyAsked, false))
            return false;
        // Seen is seen: closing the menu on it leaves it as it stands.
        mod->setSavedValue(kKeyAsked, true);
        return g_asking = true;
    }

    void answered() {
        g_asking = false;
    }

    void skip(const char* why) {
        if (g_player)
            g_player->trySkip(why);
    }

    void forget() {
        auto* mod = Mod::get();
        for (auto const* key : {kKeyRunning, kKeyPlayed, kKeyAsked})
            mod->setSavedValue(key, false);
        mod->setSavedValue(kKeyOn, true);
        (void)mod->saveData();
        g_asking = false;
    }

    matjson::Value state() {
        auto* mod = Mod::get();
        auto s = g_player ? g_player->live() : matjson::Value::object();
        s["playing"] = playing();
        s["on"] = on();
        s["asking"] = g_asking;
        s["saved_running"] = mod->getSavedValue<bool>(kKeyRunning, false);
        s["saved_played"] = mod->getSavedValue<bool>(kKeyPlayed, false);
        s["saved_asked"] = mod->getSavedValue<bool>(kKeyAsked, false);
        s["plays"] = g_report.plays;
        s["last"] = g_report.last;
        s["pictures"] = g_report.pictures;
        s["picture_seconds"] = g_report.picturesAt;
        s["worst_off_ms"] = g_report.worstOff * 1000.0;
        s["longest_still_ms"] = g_report.longestStill * 1000.0;
        s["open_seconds"] = g_report.openSec;
        s["played_seconds"] = g_report.played;
        s["sound"] = g_report.sound;
        s["waiting"] = static_cast<int64_t>(g_waiting.size());
        bool paused = false;
        if (auto* music = menuMusic())
            music->getPaused(&paused);
        s["menu_music_paused"] = paused;
        return s;
    }

} // namespace gucci::openingvideo

#if GB_FFMPEG
// Esc, Space, Enter and a click skip it, and the game doesn't see that press
// (Space on the main menu would open the levels, and a popup may be waiting
// under the video). Any other key goes where it always does, and so does
// everything while GucciBot's menu is open over it.
$execute {
    KeyboardInputEvent()
        .listen(
            [](KeyboardInputData& d) {
                using namespace gucci::openingvideo;
                if (!playing() || gucci::ui::isOpen() || d.action == KeyboardInputData::Action::Release)
                    return ListenerResult::Propagate;
                bool const skips = d.key == enumKeyCodes::KEY_Escape || d.key == enumKeyCodes::KEY_Space ||
                                   d.key == enumKeyCodes::KEY_Enter || d.key == enumKeyCodes::KEY_NumEnter;
                if (!skips)
                    return ListenerResult::Propagate;
                skip("a key");
                return ListenerResult::Stop;
            },
            -2000)
        .leak();
    MouseInputEvent()
        .listen(
            [](MouseInputData& d) {
                using namespace gucci::openingvideo;
                // A press it takes takes its release too; one from before the
                // video keeps its own.
                static unsigned s_taken = 0;
                unsigned const button = 1u << static_cast<unsigned>(d.button);
                if (d.action == MouseInputData::Action::Release) {
                    bool const mine = (s_taken & button) != 0;
                    s_taken &= ~button;
                    return mine ? ListenerResult::Stop : ListenerResult::Propagate;
                }
                if (!playing() || gucci::ui::isOpen())
                    return ListenerResult::Propagate;
                s_taken |= button;
                skip("a click");
                return ListenerResult::Stop;
            },
            -2000)
        .leak();
}

// Closing the game while it plays isn't the game going down.
$on_game(Exiting) {
    if (gucci::openingvideo::playing()) {
        geode::Mod::get()->setSavedValue("opening_video_running", false);
        (void)geode::Mod::get()->saveData();
    }
}
#endif
