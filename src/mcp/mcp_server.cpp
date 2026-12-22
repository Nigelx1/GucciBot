// Winsock MUST come before anything that reaches windows.h. Geode.hpp does,
// and windows.h pulls in the 1.1 winsock, which then collides with winsock2
// in ws2tcpip.h. Nothing subtle to debug here -- it is purely include order,
// so these two lines stay at the top of the file.
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
// Elsewhere it is BSD sockets, under Winsock's names so the server below
// stays one piece of code.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>

namespace {
    using SOCKET = int;
    using u_short = unsigned short;
    constexpr SOCKET INVALID_SOCKET = -1;
    constexpr int SOCKET_ERROR = -1;
    constexpr int WSAEADDRINUSE = EADDRINUSE;
    int closesocket(SOCKET s) { return ::close(s); }
    int WSAGetLastError() { return errno; }
} // namespace
#endif

#include "mcp_server.hpp"
#include "core/geode_compat.hpp" // gucci::stdPath
#include "events.hpp"
#include "core/log_rotate.hpp"
#include "tools/json_parse.hpp"

#include <Geode/Geode.hpp>

#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>

using namespace geode::prelude;

namespace gucci::mcp {

    namespace {
        std::ofstream g_mcpLog;
        std::mutex g_mcpLogMutex;  // the socket thread and the main thread both write
        // A failed open is tried again 5 s later, not every line (that was
        // the old cost) and not never (one locked moment, OneDrive or an
        // antivirus, lost the whole launch's log without a word).
        std::chrono::steady_clock::time_point g_mcpLogNextTry{};
        bool g_mcpLogWarned = false;
        std::uintmax_t g_mcpLogBytes = 0;
        bool g_mcpLogCapped = false;

        // guccibot_mcp.log, one file per launch (2026-11-10), as guccibot_fw.log
        // has been since -p/-v (src/analysis/ac/framewindow.cpp): it used to
        // append forever (127 MB in the test save).
        // - each launch starts it fresh, and the launch before's log is kept as
        //   guccibot_mcp.old.log, so a session that already happened is still
        //   readable after one relaunch;
        // - a launch writes at most kMcpLogCap. Past that only warnings and
        //   errors (a failed start or bind, a call let go) go in, up to
        //   kMcpLogHardCap;
        // - every line is flushed, so the lines before a crash are on disk;
        // - the file is opened to append. If the last log can't be moved aside
        //   (another game sharing this save folder has it open, see
        //   core/log_rotate.hpp), this launch appends to it after a banner
        //   saying why, so neither game's lines are lost.
        constexpr std::uintmax_t kMcpLogCap = 50ull << 20;
        constexpr std::uintmax_t kMcpLogHardCap = 55ull << 20;

        void mcpLogOpen() {
            auto const dir = gucci::stdPath(geode::Mod::get()->getSaveDir());
            auto const path = dir / "guccibot_mcp.log";
            auto const old = dir / "guccibot_mcp.old.log";
            auto const why = logrotate::rotate(path, old);
            g_mcpLog.open(path, std::ios::out | std::ios::app);
            // Only once it's open: when it isn't, mcpFileLog's "couldn't open"
            // line says so, and it's tried again.
            if (!why.empty() && g_mcpLog.is_open()) {
                geode::log::warn("[mcp] couldn't keep the last log as {} ({}): appending to it instead",
                                 old.string(),
                                 why);
                g_mcpLog << logrotate::banner(why) << std::flush;
            }
        }
    }

    void mcpFileLog(std::string const& line, bool important) {
        std::lock_guard lock(g_mcpLogMutex);
        if (!g_mcpLog.is_open()) {
            auto const now = std::chrono::steady_clock::now();
            if (now < g_mcpLogNextTry)
                return;
            mcpLogOpen();
            if (!g_mcpLog.is_open()) {
                g_mcpLog.clear();
                g_mcpLogNextTry = now + std::chrono::seconds(5);
                if (!g_mcpLogWarned) {
                    g_mcpLogWarned = true;
                    geode::log::warn("[mcp] couldn't open guccibot_mcp.log: trying again every 5 s, lines "
                                     "until then aren't in the file");
                }
                return;
            }
        }
        if (g_mcpLogBytes >= kMcpLogCap && !g_mcpLogCapped) {
            g_mcpLogCapped = true;
            g_mcpLog << "===== this launch's log reached " << (kMcpLogCap >> 20)
                     << " MB: from here on only warnings and errors =====\n"
                     << std::flush;
            geode::log::warn("[mcp] guccibot_mcp.log reached {} MB this launch: only warnings and errors are "
                             "written from here on",
                             kMcpLogCap >> 20);
        }
        if (g_mcpLogCapped && (!important || g_mcpLogBytes >= kMcpLogHardCap))
            return;
        g_mcpLog << line << '\n' << std::flush;
        g_mcpLogBytes += line.size() + 1;
    }

    namespace {
        // GucciBot (2026-12-22): programs on this PC may ask, web pages may not.
        // 127.0.0.1 keeps other computers out, but a page open in the player's
        // browser runs here too and can send a request to it: the browser then
        // names the page's site in Origin. A site can also point its own
        // address at 127.0.0.1 (DNS rebinding), and Host still has that
        // address. So either one, when it's there, must be this PC, as MCP asks
        // of every server. No program that isn't a browser sends Origin.
        // `head` is the request's head in lower case. Empty when it may ask,
        // or the header that says otherwise.
        std::string webPage(std::string const& head) {
            for (std::string const name : {"\r\norigin:", "\r\nhost:"}) {
                for (size_t at = head.find(name); at != std::string::npos; at = head.find(name, at + 1)) {
                    size_t const from = at + name.size();
                    std::string value = head.substr(from, head.find("\r\n", from) - from);
                    std::erase_if(value, [](char c) { return c == ' ' || c == '\t'; });
                    std::string host = value;
                    for (std::string_view const scheme : {"http://", "https://"})
                        if (host.starts_with(scheme))
                            host.erase(0, scheme.size());
                    if (auto const port = host.rfind(':');
                        port != std::string::npos && host.find_first_not_of("0123456789", port + 1) == std::string::npos)
                        host.erase(port);
                    if (host != "127.0.0.1" && host != "localhost" && host != "[::1]")
                        return name.substr(2) + " " + value.substr(0, 120);
                }
            }
            return {};
        }

        // Smallest HTTP that serves the purpose: read a request, find the body
        // after the blank line, honour Content-Length. No keep-alive, no
        // chunking -- a local client on loopback needs neither, and every line
        // of protocol here is a line that can be wrong. `refused` is set, and
        // the body not waited for, when a web page is asking (webPage).
        std::string readRequest(SOCKET sock, std::string& refused) {
            std::string data;
            char buf[4096];
            size_t headerEnd = std::string::npos;
            long long contentLength = -1;

            while (true) {
                int got = recv(sock, buf, sizeof(buf), 0);
                if (got <= 0)
                    break;
                data.append(buf, (size_t)got);

                if (headerEnd == std::string::npos) {
                    headerEnd = data.find("\r\n\r\n");
                    if (headerEnd != std::string::npos) {
                        auto head = data.substr(0, headerEnd);
                        for (auto& c : head)
                            c = (char)std::tolower((unsigned char)c);
                        auto at = head.find("content-length:");
                        if (at != std::string::npos)
                            contentLength = std::strtoll(head.c_str() + at + 15, nullptr, 10);
                        if (refused = webPage(head); !refused.empty())
                            return "";
                    }
                }
                if (headerEnd != std::string::npos) {
                    size_t const have = data.size() - (headerEnd + 4);
                    if (contentLength < 0 || (long long)have >= contentLength)
                        break;
                }
            }
            if (headerEnd == std::string::npos)
                return "";
            return data.substr(headerEnd + 4);
        }

        void sendResponse(SOCKET sock, std::string const& body, char const* status = "200 OK") {
            auto const head = fmt::format(
                "HTTP/1.1 {}\r\nContent-Type: application/json\r\n"
                "Content-Length: {}\r\nConnection: close\r\n\r\n",
                status, body.size());
            send(sock, head.c_str(), (int)head.size(), 0);
            if (!body.empty())
                send(sock, body.c_str(), (int)body.size(), 0);
        }

        matjson::Value rpcError(matjson::Value const& id, int code, std::string const& msg) {
            auto err = matjson::Value::object();
            err["code"] = code;
            err["message"] = msg;
            auto out = matjson::Value::object();
            out["jsonrpc"] = "2.0";
            out["id"] = id;
            out["error"] = err;
            return out;
        }

        matjson::Value rpcOk(matjson::Value const& id, matjson::Value result) {
            auto out = matjson::Value::object();
            out["jsonrpc"] = "2.0";
            out["id"] = id;
            out["result"] = std::move(result);
            return out;
        }
    } // namespace

    void Server::addTool(Tool t) {
        for (auto& existing : m_tools) {
            if (existing.name == t.name) {
                existing = std::move(t);
                return;
            }
        }
        m_tools.push_back(std::move(t));
    }

    bool Server::start(int port) {
        if (m_running.load())
            return true;

#ifdef _WIN32
        WSADATA wsa{};
        if (int const e = WSAStartup(MAKEWORD(2, 2), &wsa); e != 0) {
            log::error("[GucciBot] MCP: WSAStartup failed ({})", e);
            mcpFileLog(fmt::format("[mcp] start FAILED: WSAStartup returned {}", e), true);
            return false;
        }
#endif

        m_port = port;
        m_bindState = 0;
        m_running = true;
        mcpFileLog(fmt::format("[mcp] starting on 127.0.0.1:{} ({} tool(s) registered)", port,
                               m_tools.size()));
        m_thread = std::thread(&Server::listenLoop, this);

        // Wait for the thread to actually bind before answering. Reporting
        // success the moment the thread was spawned is what let a port clash
        // leave the toggle on with nothing listening behind it.
        for (int i = 0; i < 200 && m_bindState.load() == 0; i++)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));

        if (m_bindState.load() != 1) {
            mcpFileLog("[mcp] start FAILED: see the bind error above", true);
            this->stop();
            return false;
        }

        log::info("[GucciBot] MCP server listening on 127.0.0.1:{}", port);
        mcpFileLog(fmt::format("[mcp] listening on 127.0.0.1:{}", port));
        return true;
    }

    void Server::stop() {
        if (!m_running.exchange(false))
            return;
        // GucciBot (2026-11-01): a call waiting for frames puts back what it
        // changed and answers now, so the socket thread isn't left waiting
        // for it (the join below would wait as long).
        if (m_waiting)
            this->dropWaiting("Assistant Access was switched off");
        // accept() below is behind a select() timeout, so the loop notices the
        // flag rather than needing its socket torn out from under it.
        if (m_thread.joinable())
            m_thread.join();
#ifdef _WIN32
        WSACleanup();
#endif
        log::info("[GucciBot] MCP server stopped");
        mcpFileLog("[mcp] stopped");
    }

    void Server::listenLoop() {
        SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener == INVALID_SOCKET) {
            mcpFileLog(fmt::format("[mcp] socket() failed, WSA error {}", WSAGetLastError()), true);
            m_bindState = 2;
            m_running = false;
            return;
        }

        int yes = 1;
        setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, (char const*)&yes, sizeof(yes));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons((u_short)m_port);
        // Loopback only. This is a debugging surface that can drive the game;
        // it has no business being reachable from the network.
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

        if (bind(listener, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR ||
            listen(listener, 4) == SOCKET_ERROR) {
            int const e = WSAGetLastError();
            log::error("[GucciBot] MCP: could not bind 127.0.0.1:{} (WSA error {})", m_port, e);
            mcpFileLog(fmt::format(
                "[mcp] could not bind 127.0.0.1:{} -- WSA error {}{}", m_port, e,
                e == WSAEADDRINUSE ? " (port already in use: close the program holding it, then switch Assistant "
                                     "Access off and on in Settings)"
                                   : ""),
                true);
            closesocket(listener);
            m_bindState = 2;
            m_running = false;
            return;
        }

        m_bindState = 1;

        while (m_running.load()) {
            fd_set set;
            FD_ZERO(&set);
            FD_SET(listener, &set);
            timeval tv{0, 200000}; // 200ms, so stopping stays responsive
            // Winsock ignores the first argument; BSD sockets need the
            // highest descriptor plus one.
            if (select(static_cast<int>(listener) + 1, &set, nullptr, nullptr, &tv) <= 0)
                continue;

            SOCKET client = accept(listener, nullptr, nullptr);
            if (client == INVALID_SOCKET)
                continue;

            std::string refused;
            auto const body = readRequest(client, refused);
            if (!refused.empty()) {
                mcpFileLog(fmt::format("[mcp] <- refused, a web page is asking ({})", refused), true);
                sendResponse(client, "{\"error\":\"Assistant Access only answers programs on this PC, not web pages\"}",
                             "403 Forbidden");
                closesocket(client);
                continue;
            }
            mcpFileLog(fmt::format("[mcp] <- {} byte request", body.size()));
            auto const reply = body.empty() ? std::string{} : this->handleRequest(body);
            mcpFileLog(fmt::format("[mcp] -> {} byte reply", reply.size()));
            sendResponse(client, reply);
            closesocket(client);
        }

        closesocket(listener);
    }

    // Runs a tool on the game's main thread and waits for it. Every tool
    // touches GD state, and GD is not thread safe -- running one from the
    // socket thread is the single mistake that would turn a debugging aid into
    // a crash generator.
    matjson::Value Server::callToolOnMainThread(std::string const& name,
                                                matjson::Value const& args) {
        // GucciBot (2026-10-23): the call's state is on the heap, shared with
        // pump(). It was this function's locals, captured by reference: a tool
        // the main thread took up just as the 10 s wait gave up (a pathfinder
        // decision freezing the game) wrote its result into a stack frame that
        // was gone - the crash of 2026-10-23 05:36 at the result's assignment -
        // and its finish set the shared done flag the next call was waiting on.
        auto call = std::make_shared<Call>();
        call->name = name;
        call->args = args;
        {
            std::lock_guard lock(m_callMutex);
            m_call = call;
        }

        {
            std::unique_lock lock(m_callMutex);
            // If the game is not pumping -- hard paused, or shutting down --
            // this must not park a socket thread forever.
            if (!m_callCv.wait_for(lock, std::chrono::seconds(10), [&call] { return call->done; })) {
                // Not run at all if pump() has not taken it yet; if it is
                // running, it finishes into the call, which it holds too.
                call->abandoned = true;
                if (m_call == call)
                    m_call.reset();
                throw ToolError("the game did not run the tool within 10s (is it frozen?)");
            }
        }

        if (!call->error.empty())
            throw ToolError(call->error);
        return call->result;
    }

    void Server::finish(std::shared_ptr<Call> const& call, matjson::Value result, std::string error) {
        {
            std::lock_guard lock(m_callMutex);
            call->result = std::move(result);
            call->error = std::move(error);
            call->done = true;
        }
        m_callCv.notify_all();
    }

    void Server::dropWaiting(std::string const& why) {
        auto waiting = std::move(*m_waiting);
        m_waiting.reset();
        if (waiting.defer.cancel) {
            try {
                waiting.defer.cancel();
            } catch (...) {
            }
        }
        mcpFileLog(fmt::format("[mcp]    {} let go after {} frame(s): {}", waiting.call->name, waiting.frames, why), true);
        this->finish(waiting.call, matjson::Value(), why);
    }

    void Server::pump() {
        // Not inside other work (Hold), and never inside itself: a tool that
        // steps the game runs the scheduler, which comes back here.
        if (m_hold > 0)
            return;
        Hold hold;
        // GucciBot (2026-11-01): what happened since the last frame, for
        // gucci_events (mcp/events.hpp). A frame's worth of reads; nothing
        // it does may stop the tools from running.
        try {
            events::tick();
        } catch (...) {
        }

        // GucciBot (2026-11-01): a call waiting for frames (a tool threw
        // Defer) goes first, and no new one starts until it has answered.
        if (m_waiting) {
            bool abandoned = false;
            {
                std::lock_guard lock(m_callMutex);
                abandoned = m_waiting->call->abandoned;
            }
            if (abandoned) {
                this->dropWaiting("the caller stopped waiting");
            } else {
                std::optional<matjson::Value> answer;
                std::string error;
                try {
                    answer = m_waiting->defer.poll();
                } catch (ToolError const& e) {
                    error = e.message;
                } catch (std::exception const& e) {
                    error = std::string("internal error: ") + e.what();
                } catch (...) {
                    error = "internal error";
                }
                if (!answer && error.empty() && ++m_waiting->frames > m_waiting->defer.maxFrames)
                    error = fmt::format("{} gave up after {} frames", m_waiting->call->name, m_waiting->defer.maxFrames);
                if (!error.empty()) {
                    this->dropWaiting(error);
                } else if (answer) {
                    auto const call = m_waiting->call;
                    m_waiting.reset();
                    this->finish(call, std::move(*answer), "");
                }
                if (m_waiting)
                    return;
            }
        }

        std::shared_ptr<Call> call;
        {
            std::lock_guard lock(m_callMutex);
            call = std::move(m_call);
            m_call.reset();
            if (!call || call->abandoned)
                return;
        }
        matjson::Value result;
        std::string error = "no tool called " + call->name;
        for (auto const& t : m_tools) {
            if (t.name != call->name)
                continue;
            error.clear();
            try {
                result = t.run(call->args);
            } catch (Defer& d) {
                // Answered over the next frames (above). The result is only
                // ever written into the call the socket thread holds too.
                m_waiting = Waiting{call, std::move(d), 0};
                return;
            } catch (ToolError const& e) {
                error = e.message;
            } catch (std::exception const& e) {
                error = std::string("internal error: ") + e.what();
            } catch (...) {
                error = "internal error";
            }
            break;
        }
        this->finish(call, std::move(result), std::move(error));
    }

    std::string Server::handleRequest(std::string const& body) {
        // Checked before matjson reads it (json_parse.hpp): only a program on
        // this computer can send one, but it shouldn't be able to end the game.
        auto parsed = gucci::jsonguard::parse(body);
        if (!parsed.isOk())
            return rpcError(matjson::Value(), -32700, "invalid JSON").dump();

        auto req = std::move(parsed).unwrap();
        auto id = req.contains("id") ? req["id"] : matjson::Value();
        auto const method = req.contains("method") ? req["method"].asString().unwrapOr("") : "";
        mcpFileLog("[mcp]    method=" + method);

        if (method == "initialize") {
            auto caps = matjson::Value::object();
            caps["tools"] = matjson::Value::object();
            auto info = matjson::Value::object();
            info["name"] = "GucciBot";
            info["version"] = MOD_VERSION;
            auto res = matjson::Value::object();
            res["protocolVersion"] = "2024-11-05";
            res["capabilities"] = caps;
            res["serverInfo"] = info;
            return rpcOk(id, res).dump();
        }

        if (method == "tools/list") {
            auto arr = matjson::Value::array();
            for (auto const& t : m_tools) {
                auto e = matjson::Value::object();
                e["name"] = t.name;
                e["description"] = t.description;
                e["inputSchema"] = t.schema;
                arr.push(e);
            }
            auto res = matjson::Value::object();
            res["tools"] = arr;
            return rpcOk(id, res).dump();
        }

        if (method == "tools/call") {
            auto params = req.contains("params") ? req["params"] : matjson::Value::object();
            auto const name =
                params.contains("name") ? params["name"].asString().unwrapOr("") : "";
            auto args =
                params.contains("arguments") ? params["arguments"] : matjson::Value::object();

            auto content = matjson::Value::array();
            auto block = matjson::Value::object();
            block["type"] = "text";
            auto res = matjson::Value::object();
            try {
                auto out = this->callToolOnMainThread(name, args);
                // MCP returns tool output as content blocks; one text block
                // holding the JSON is the least surprising shape.
                block["text"] = out.dump();
                content.push(block);
                res["content"] = content;
            } catch (ToolError const& e) {
                block["text"] = e.message;
                content.push(block);
                res["content"] = content;
                res["isError"] = true;
            }
            return rpcOk(id, res).dump();
        }

        return rpcError(id, -32601, "unknown method").dump();
    }

} // namespace gucci::mcp
