#include "discord_status.hpp"

#include "discord_say.hpp"

#include <Geode/Geode.hpp>

#ifdef GEODE_IS_DESKTOP

#include "bot_switch.hpp"
#include "core/GucciBot.hpp"
#include "hacks/safemode.hpp"
#include "mcp/mcp_server.hpp"
#include "ui/ui.hpp"

#include <Geode/binding/LevelEditorLayer.hpp>
#include <Geode/binding/PlayLayer.hpp>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <string_view>
#include <thread>

#ifndef GEODE_IS_WINDOWS
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

using namespace geode::prelude;

namespace gucci::discord {

    namespace {

        constexpr char const* kApplication = "1587219202102665428";
        constexpr char const* kSaveOn = "discord_status";
        constexpr char const* kSaveLevel = "discord_status_level";

        using Clock = std::chrono::steady_clock;
        using namespace std::chrono_literals;

        // The way to Discord's app. One end of a pipe on Windows, a socket on
        // a Mac; `discord-ipc-0`, or a higher number with more than one open.
        class Line {
        public:
            ~Line() {
                close();
            }
#ifdef GEODE_IS_WINDOWS
            bool isOpen() const {
                return m_pipe != INVALID_HANDLE_VALUE;
            }
            bool open() {
                auto const tryAt = [this](std::string const& name) {
                    m_pipe = CreateFileA(("\\\\.\\pipe\\" + name).c_str(),
                                         GENERIC_READ | GENERIC_WRITE,
                                         0,
                                         nullptr,
                                         OPEN_EXISTING,
                                         0,
                                         nullptr);
                    return isOpen();
                };
                // A test launch never gets to the player's own Discord: it has
                // a pretend one, or none.
                if (safemode::testLaunch()) {
                    char const* pretend = std::getenv("GUCCIBOT_DISCORD_PIPE");
                    return pretend && *pretend && tryAt(pretend);
                }
                for (int i = 0; i < 10; ++i)
                    if (tryAt("discord-ipc-" + std::to_string(i)))
                        return true;
                return false;
            }
            bool say(std::string const& bytes) {
                DWORD done = 0;
                return WriteFile(m_pipe,
                                 bytes.data(),
                                 static_cast<DWORD>(bytes.size()),
                                 &done,
                                 nullptr) &&
                       done == bytes.size();
            }
            // Takes in what came back; how much that was, or -1 when the other
            // side has hung up.
            int hear() {
                int all = 0;
                for (char bytes[1024];;) {
                    DWORD there = 0, got = 0;
                    if (!PeekNamedPipe(m_pipe, nullptr, 0, nullptr, &there, nullptr))
                        return -1;
                    if (!there)
                        return all;
                    if (!ReadFile(
                            m_pipe, bytes, std::min<DWORD>(there, sizeof bytes), &got, nullptr) ||
                        !got)
                        return -1;
                    look({bytes, got});
                    all += static_cast<int>(got);
                }
            }
            void close() {
                if (isOpen())
                    CloseHandle(m_pipe);
                m_pipe = INVALID_HANDLE_VALUE;
            }

        private:
            HANDLE m_pipe = INVALID_HANDLE_VALUE;
#else
            bool isOpen() const {
                return m_socket >= 0;
            }
            bool open() {
                if (safemode::testLaunch())
                    return false; // a test never gets to the player's own
                for (char const* where : {"XDG_RUNTIME_DIR", "TMPDIR", "TMP", "TEMP", ""}) {
                    char const* dir = *where ? std::getenv(where) : "/tmp";
                    for (int i = 0; dir && *dir && i < 10; ++i)
                        if (tryAt(std::string(dir) + "/discord-ipc-" + std::to_string(i)))
                            return true;
                }
                return false;
            }
            bool say(std::string const& bytes) {
                for (size_t at = 0; at < bytes.size();) {
                    auto const n = ::send(m_socket, bytes.data() + at, bytes.size() - at, 0);
                    if (n <= 0)
                        return false;
                    at += static_cast<size_t>(n);
                }
                return true;
            }
            int hear() {
                int all = 0;
                for (char bytes[1024];;) {
                    auto const n = ::recv(m_socket, bytes, sizeof bytes, MSG_DONTWAIT);
                    if (n > 0) {
                        look({bytes, static_cast<size_t>(n)});
                        all += static_cast<int>(n);
                    } else
                        return n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) ? all : -1;
                }
            }
            void close() {
                if (isOpen())
                    ::close(m_socket);
                m_socket = -1;
            }

        private:
            bool tryAt(std::string const& path) {
                sockaddr_un at{};
                at.sun_family = AF_UNIX;
                if (path.size() >= sizeof at.sun_path)
                    return false;
                std::copy(path.begin(), path.end(), at.sun_path);
                m_socket = ::socket(AF_UNIX, SOCK_STREAM, 0);
                if (!isOpen())
                    return false;
                // A Discord that closes must not end the game with it.
                int const yes = 1;
                ::setsockopt(m_socket, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof yes);
                if (::connect(m_socket, reinterpret_cast<sockaddr*>(&at), sizeof at) == 0)
                    return true;
                close();
                return false;
            }
            int m_socket = -1;
#endif
            // The answers only matter when one is a no: into the log, the
            // first few times.
            void look(std::string_view said) {
                if ((said.find("\"ERROR\"") != said.npos || said.find("\"code\":4") != said.npos) &&
                    m_noes++ < 3)
                    log::warn("[GucciBot] Discord: {}",
                              said.substr(said.find('{') == said.npos ? 0 : said.find('{'), 300));
            }
            int m_noes = 0;
        };

        // What the game's thread leaves for the other one.
        struct Desk {
            std::mutex mutex;
            std::condition_variable news;
            bool show = false, changed = false;
            Doing doing;
            std::atomic<bool> connected{false};
        };
        // Never freed: the thread may still look while the game shuts down.
        Desk& desk() {
            static auto* s_desk = new Desk;
            return *s_desk;
        }

        uint32_t thisProcess() {
#ifdef GEODE_IS_WINDOWS
            return GetCurrentProcessId();
#else
            return static_cast<uint32_t>(getpid());
#endif
        }

        void talk() {
            geode::utils::thread::setName("GucciBot Discord");
            auto& d = desk();
            Line line;
            Doing shown;      // what's on the profile
            bool any = false; // whether something is
            uint32_t number = 0;
            Clock::time_point again{}, last{};
            for (std::unique_lock lock(d.mutex);;) {
                // Every two seconds while it's on, else only when told.
                auto const told = [&] {
                    return d.changed;
                };
                if (d.show || line.isOpen())
                    d.news.wait_for(lock, 2s, told);
                else
                    d.news.wait(lock, told);
                d.changed = false;
                bool const show = d.show;
                Doing const doing = d.doing;
                lock.unlock();

                auto const now = Clock::now();
                if (show && !line.isOpen() && now >= again) {
                    again = now + 15s;
                    any = false;
                    if (line.open() && line.say(frame(0, hello(kApplication)))) {
                        // Its answer means it's ready. None comes from an app
                        // that doesn't know the application.
                        int heard = 0;
                        for (int i = 0; i < 40 && heard == 0; ++i) {
                            std::this_thread::sleep_for(100ms);
                            heard = line.hear();
                        }
                        if (heard <= 0)
                            line.close();
                    } else {
                        line.close();
                    }
                }
                if (line.isOpen() && line.hear() < 0)
                    line.close();
                if (line.isOpen()) {
                    // Five times in twenty seconds is as often as it listens.
                    bool const news = show ? !any || !(doing == shown) : any;
                    if (news && (!show || now - last >= 5s)) {
                        if (line.say(frame(
                                1, activity(show ? &doing : nullptr, thisProcess(), ++number)))) {
                            shown = doing, any = show, last = now;
                        } else {
                            line.close();
                        }
                    }
                    if (!show) {
                        // A moment to read it before the line goes.
                        std::this_thread::sleep_for(300ms);
                        line.close();
                    }
                }
                if (!line.isOpen())
                    any = false;
                d.connected = line.isOpen() && any;
                lock.lock();
            }
        }

        std::string whatNow() {
            auto* gb = GucciEngine::get();
            auto const owner = mcp::runOwner();
            if (owner == "render")
                return "Rendering a video";
            if (owner == "analyzer")
                return "Counting frame windows";
            if (owner == "pathfinder")
                return "Finding a way through a level";
            if (owner == "ai")
                return "Letting the AI play";
            auto* pl = PlayLayer::get();
            if (!pl)
                return LevelEditorLayer::get() ? "In the editor" : "In the menus";
            if (gb->isRecording())
                return "Recording a macro";
            if (gb->isPlaying())
                return "Playing a macro";
            return pl->m_isPracticeMode ? "Practicing a level" : "Playing a level";
        }
        std::string levelNow() {
            GJGameLevel* level = nullptr;
            if (auto* pl = PlayLayer::get())
                level = pl->m_level;
            else if (auto* editor = LevelEditorLayer::get())
                level = editor->m_level;
            return level ? std::string(level->m_levelName) : std::string();
        }

        bool saved(char const* key, bool otherwise) {
            return Mod::get()->getSavedValue<bool>(key, otherwise);
        }
        bool& isOn() {
            static bool s_on = saved(kSaveOn, false);
            return s_on;
        }
        bool& withLevel() {
            static bool s_level = saved(kSaveLevel, true);
            return s_level;
        }

        void leave(bool show, Doing doing) {
            // The thread starts with the first thing there is to show.
            static bool s_started = false;
            auto& d = desk();
            {
                std::lock_guard lock(d.mutex);
                if (d.show == show && d.doing == doing)
                    return;
                d.show = show;
                d.doing = std::move(doing);
                d.changed = true;
            }
            if (show && !std::exchange(s_started, true))
                std::thread(talk).detach();
            d.news.notify_one();
        }

    } // namespace

    bool on() {
        return isOn();
    }
    void setOn(bool on, bool save) {
        isOn() = on;
        if (save)
            Mod::get()->setSavedValue(kSaveOn, on);
        if (!on)
            leave(false, {});
    }
    bool showsLevel() {
        return withLevel();
    }
    void setShowsLevel(bool on, bool save) {
        withLevel() = on;
        if (save)
            Mod::get()->setSavedValue(kSaveLevel, on);
    }
    bool connected() {
        return desk().connected;
    }

    void service() {
        static int64_t const s_since = static_cast<int64_t>(std::time(nullptr));
        static Clock::time_point s_next{};
        if (!isOn() || Clock::now() < s_next)
            return;
        s_next = Clock::now() + 1s;
        if (!botswitch::on() || ui::disguised())
            leave(false, {});
        else
            leave(true, {whatNow(), withLevel() ? levelNow() : std::string(), s_since});
    }

} // namespace gucci::discord

#else

namespace gucci::discord {
    bool on() {
        return false;
    }
    void setOn(bool, bool) {}
    bool showsLevel() {
        return false;
    }
    void setShowsLevel(bool, bool) {}
    bool connected() {
        return false;
    }
    void service() {}
} // namespace gucci::discord

#endif
