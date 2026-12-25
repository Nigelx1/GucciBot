#pragma once

// GucciBot's in-game MCP server.
//
// Ported in concept from Absense, which runs a Model Context Protocol server
// inside Geometry Dash so an assistant can look at the level, step it, drive
// the tools and read the logs. Their transport and protocol layers are a
// reasonable design and this follows their shape -- a socket thread, a
// JSON-RPC layer, and tools that run on the MAIN thread -- without copying
// their code.
//
// Why it is worth having here specifically: nearly every hard bug this
// project has had was diagnosed by asking Nigel to run something, then
// reading a log after the fact. A Calculate run that dies at frame 398 takes
// a round trip to see. With this, the thing doing the diagnosing can start
// the run, read the state and step the game itself.
//
// Safety, deliberately narrow:
//   - binds 127.0.0.1 only, never a routable address
//   - off by default, started explicitly from the Settings tab
//   - every tool runs on the game's main thread, so nothing touches GD state
//     from the socket thread
//   - tools that would drive the game refuse while a render or an analyzer
//     run owns it, rather than fighting for control

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <matjson.hpp>

namespace gucci::mcp {

    // Thrown by a tool to return a clean error to the caller instead of a
    // crash or an empty result.
    struct ToolError {
        std::string message;
        explicit ToolError(std::string m) : message(std::move(m)) {}
    };

    // GucciBot (2026-11-01): thrown by a tool's run instead of returning,
    // for a tool that needs frames to pass (the menu captured, a scroll, a
    // shot written). pump() keeps the call and runs `poll` at the start of
    // every later frame; the first value it returns is the answer, and it may
    // throw ToolError. No other call starts meanwhile (there is one at a time
    // anyway). `cancel` puts back anything half done when the socket thread
    // stops waiting (its 10 s) or the server stops, and after `maxFrames`
    // frames the call ends with an error.
    struct Defer {
        std::function<std::optional<matjson::Value>()> poll;
        std::function<void()> cancel;
        int maxFrames = 300;
    };

    struct Tool {
        std::string name;
        std::string description;
        matjson::Value schema;
        std::function<matjson::Value(matjson::Value const&)> run;
    };

    class Server {
    public:
        static Server* get() {
            static Server inst;
            return &inst;
        }

        // GucciBot (2026-11-17): the game closing with Assistant Access on.
        // Nothing stops the server at exit, and by the time this static is
        // destroyed (the DLL's atexit, inside ExitProcess) Windows has already
        // ended the socket thread, so m_thread is still joinable and
        // std::thread's destructor called std::terminate: an abort on every
        // exit (0xc0000409 in ucrtbase, in Windows' event log; Geode 6 also
        // writes a crash log for it). Let go of the handle instead. Ported
        // from the 2.2091 branch (c730662).
        ~Server() {
            m_running = false;
            if (m_thread.joinable())
                m_thread.detach();
        }

        bool start(int port);
        void stop();
        bool running() const {
            return m_running.load();
        }
        int port() const {
            return m_port;
        }

        // Called every frame from the game's own update, on the main thread.
        // Anything a socket thread queued is executed here and only here.
        void pump();

        // GucciBot (2026-11-15): a tool runs only where nothing is half done.
        // GD's own update calls the scheduler, but so does GucciBot from
        // inside other work: the checkpoint refresh in the middle of a level
        // reset, Calculate's and the Pathfinder's ticks, a tool's own steps.
        // A tool that resets the level from there (Calculate's cancel did)
        // reset it inside a reset, and GD crashed loading a checkpoint. Each
        // of those places holds the pump; a call waits for the next frame.
        struct Hold {
            Hold() {
                ++Server::get()->m_hold;
            }
            ~Hold() {
                --Server::get()->m_hold;
            }
            Hold(Hold const&) = delete;
            Hold& operator=(Hold const&) = delete;
        };
        bool held() const {
            return m_hold > 0;
        }

        // GucciBot (2026-11-18): inside a level reset or the menu's frame
        // (where Calculate's tick steps and resets the level), which Hold
        // covers too. Hold also covers every scheduler update, the place GD
        // runs the main-thread queue from, so it can't tell work queued for
        // later (gucci_quit_level's leave) whether this is a safe place; this
        // can. A reset runs the scheduler for its checkpoint refresh, so a
        // queued leave ran inside a Calculate test's reset, the run's Cancel
        // then reset the level inside that reset, and GD crashed loading a
        // checkpoint (2026-11-18 test pass, S5; crash log 18-44-15).
        struct Busy {
            Busy() {
                ++Server::get()->m_busy;
            }
            ~Busy() {
                --Server::get()->m_busy;
            }
            Busy(Busy const&) = delete;
            Busy& operator=(Busy const&) = delete;
        };
        bool busy() const {
            return m_busy > 0;
        }

        void addTool(Tool t);
        std::vector<Tool> const& tools() const {
            return m_tools;
        }

    private:
        Server() = default;
        int m_hold = 0;  // Hold; the game thread only
        int m_busy = 0;  // Busy; the game thread only
        void listenLoop();
        std::string handleRequest(std::string const& body);
        matjson::Value callToolOnMainThread(std::string const& name, matjson::Value const& args);

        // 0 = the listen thread has not reported yet, 1 = bound and listening,
        // 2 = it failed. start() used to return true the instant the thread was
        // spawned, before bind() had been attempted, so a port clash left the
        // toggle switched on, the log claiming success, and nothing listening.
        std::atomic<int> m_bindState{0};

        std::atomic<bool> m_running{false};
        int m_port = 0;
        std::thread m_thread;
        std::vector<Tool> m_tools;

        // One in-flight main-thread call at a time: the socket thread parks
        // here until pump() has run the tool and filled in the result. Each
        // call's state is its own and shared with pump(): a call the socket
        // thread has given up on (the 10 s wait) can still be running on the
        // main thread, and it needs somewhere to write that is still there.
        struct Call {
            std::string name;
            matjson::Value args;
            matjson::Value result;
            std::string error;
            bool done = false;       // pump() has run it (under m_callMutex)
            bool abandoned = false;  // the socket thread stopped waiting (under m_callMutex)
        };
        std::mutex m_callMutex;
        std::condition_variable m_callCv;
        std::shared_ptr<Call> m_call;  // queued for pump(), not yet taken

        // A call whose tool threw Defer, polled at the start of each pump
        // until it answers. Main thread only.
        struct Waiting {
            std::shared_ptr<Call> call;
            Defer defer;
            int frames = 0;
        };
        std::optional<Waiting> m_waiting;
        // The answer, into the call the socket thread also holds.
        void finish(std::shared_ptr<Call> const& call, matjson::Value result, std::string error);
        // A waiting call let go of: its cancel, then (unless the socket thread
        // already gave up) `why` as its answer.
        void dropWaiting(std::string const& why);
    };

    // Everything the server does, written to guccibot_mcp.log in the mod's
    // save dir: a fresh file each launch (the last launch's kept as
    // guccibot_mcp.old.log), every line flushed, at most 50 MB a launch, after
    // which only `important` lines (warnings and errors) go in. Any thread.
    void mcpFileLog(std::string const& line, bool important = false);

    // Registers GucciBot's own tools. Defined in mcp_tools.cpp.
    void registerTools(Server& server);
    // The AI pilot's tools (gucci_ai_*). Defined in ai_tools.cpp.
    void registerAiTools(Server& server);
    // gucci_open_level_string. Defined in level_string_tool.cpp.
    void registerLevelStringTools(Server& server);
    // gucci_song_time. Defined in song_time_tool.cpp.
    void registerSongTimeTools(Server& server);
    // gucci_trainer_lane: the Trainer's lane (trainer_lane_tool.cpp).
    void registerTrainerLaneTools(Server& server);
    // gucci_ui_tap. Defined in ui_tap_tool.cpp.
    void registerUiTapTools(Server& server);
    // gucci_ui_press: a GucciBot menu control pressed by its ID (ui_press_tool.cpp).
    void registerUiPressTools(Server& server);
    // gucci_search: the menu's search box, typed into and picked from (search_tool.cpp).
    void registerSearchTools(Server& server);
    // gucci_share: what Share my windows saved, or why it can't (share_tool.cpp).
    void registerShareTools(Server& server);
    // gucci_opening_video: the opening video, test launches only (opening_video_tool.cpp).
    void registerOpeningVideoTools(Server& server);
    // gucci_bands: the Bands card's files and sound packs (bands_tool.cpp).
    void registerBandsTools(Server& server);
    // gucci_layout: the menu's Windows layout, for tests (layout_tool.cpp).
    void registerLayoutTools(Server& server);
    // gucci_layout_census: what Layout mode did to the open level (layout_census_tool.cpp).
    void registerLayoutCensusTools(Server& server);
    // gucci_key (a key the way Geode hands one on) and gucci_editor (the Frame Editor), keys_tool.cpp.
    void registerKeysTools(Server& server);
    // gucci_path_lines: Show Trajectory's lines, read out (path_lines_tool.cpp).
    void registerPathLinesTools(Server& server);

    // Who owns the run right now: "render", "analyzer", "pathfinder", or ""
    // for nobody. The driving tools refuse while it isn't "". Defined in
    // mcp_tools.cpp.
    std::string runOwner();

} // namespace gucci::mcp
