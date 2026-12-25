// The update checker, back (Nigel, 2026-10-19). The first one (1.6.5) crashed
// the game on launch: a geode::Task coroutine awaited an arc web future, and
// arc had no context to wake it in (engine_core.cpp keeps the post-mortem).
// This one awaits only inside an arc coroutine, spawned on Geode's arc runtime
// (the handle dropped, so it detaches and runs to the end), and hands the reply
// to the main thread. Not async::spawn / TaskHolder: this MSVC hits an internal
// compiler error instantiating them (C1001, arc Pollable.hpp:174; themes.cpp
// has the same note).
//
// Once per launch, when the main menu first shows, if "Check for updates" is
// on (Settings). The newest release on GitHub that has a file for this build's
// GD decides (core/update_files.hpp: a GD 2.2081 install looks for the 2208
// file, a GD 2.2091 install for the 2209 one), so a release this install can't
// use is never announced; pre-releases count when this build is one, or when
// the setting allows them. Found mid-level, the news waits for the main menu: a
// popup there could cost an attempt.

#include "core/GucciBot.hpp"
#include "core/geode_compat.hpp" // gucci::webTimeout
#include "core/update_files.hpp"
#include "hacks/safemode.hpp"
#include "ui/opening_video.hpp"
#include "ui/ui.hpp"

#include <Geode/Geode.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/web.hpp>

#include <chrono>
#include <optional>
#include <string>

using namespace geode::prelude;

namespace gucci::updates {

    namespace {
        constexpr const char* kReleasesApi = "https://api.github.com/repos/Nigelx1/GucciBot/releases?per_page=10";

        // The GD this build runs on, as its release file names it.
#if GB_GEODE6
        constexpr updatefiles::GdKeys kMyGd = updatefiles::kGd2091;
        constexpr const char* kMyGdName = "GD 2.2091";
#else
        constexpr updatefiles::GdKeys kMyGd = updatefiles::kGd2081;
        constexpr const char* kMyGdName = "GD 2.2081";
#endif

        bool g_checked = false;

        struct News {
            std::string version;
            std::string url;
        };
        std::optional<News> g_news;

        void showNews() {
            if (!g_news || PlayLayer::get() || LevelEditorLayer::get())
                return;
            News const n = *g_news;
            g_news.reset();
            // While disguised (GBot) it doesn't name the mod. Get It still
            // goes to the releases page.
            bool const plain = ui::disguised();
            std::string const mine = Mod::get()->getVersion().toVString();
            createQuickPopup(plain ? "Update available" : "GucciBot Update",
                             plain ? fmt::format("<cy>{}</c> is out. You have {}.", n.version, mine)
                                   : fmt::format("<cy>GucciBot {}</c> is out. You have {}.", n.version, mine),
                             "Later", "Get It", [url = n.url](auto, bool get) {
                                 if (get)
                                     web::openLinkInBrowser(url);
                             });
        }

        void onReleases(web::WebResponse res) {
            // Back safely: the guard set in checkOnce comes down, and on disk
            // right away. Left to the save at exit, a crash later in the
            // session left it up and the next launch switched the checker off
            // by mistake (2026-10-23, polish item 43).
            Mod::get()->setSavedValue("update_check_inflight", false);
            (void)Mod::get()->saveData();
            if (!res.ok()) {
                log::info("[GucciBot] update check: HTTP {}", res.code());
                return;
            }
            auto parsed = res.json();
            if (!parsed || !parsed.unwrap().isArray())
                return;
            auto const mine = Mod::get()->getVersion();
            bool const wantPre =
                mine.getTag().has_value() || Mod::get()->getSavedValue<bool>("update_prereleases", false);
            for (auto const& rel : parsed.unwrap()) {
                if (rel["draft"].asBool().unwrapOr(false))
                    continue;
                if (rel["prerelease"].asBool().unwrapOr(false) && !wantPre)
                    continue;
                std::string tag = rel["tag_name"].asString().unwrapOr("");
                if (!tag.empty() && (tag[0] == 'v' || tag[0] == 'V'))
                    tag.erase(0, 1);
                auto const ver = VersionInfo::parse(tag);
                if (!ver)
                    continue;  // a tag Geode can't read (2.alpha.3): the next one decides
                // Only a release with a file for this GD counts: once a release
                // is for one GD only, the other GD's installs look further back.
                std::vector<std::string> files;
                if (auto const& assets = rel["assets"]; assets.isArray())
                    for (auto const& a : assets)
                        files.push_back(a["name"].asString().unwrapOr(""));
                if (!updatefiles::releaseHasFileFor(files, kMyGd)) {
                    log::info("[GucciBot] update check: {} has no file for {}; looking further back", tag, kMyGdName);
                    continue;
                }
                if (mine < ver.unwrap()) {
                    g_news = News{ver.unwrap().toVString(),
                                  rel["html_url"].asString().unwrapOr("https://github.com/Nigelx1/GucciBot/releases")};
                    log::info("[GucciBot] update check: {} is out", g_news->version);
                    showNews();
                } else {
                    log::info("[GucciBot] update check: up to date ({})", mine.toVString());
                }
                return;
            }
            log::info("[GucciBot] update check: no recent release has a file for {}", kMyGdName);
        }
        arc::Future<int> checkTask() {
            web::WebRequest req;
            req.userAgent("GucciBot").header("Accept", "application/vnd.github+json");
            gucci::webTimeout(req, 15);
            web::WebResponse res = co_await req.get(kReleasesApi);
            geode::queueInMainThread([res = std::move(res)]() mutable { onReleases(std::move(res)); });
            co_return 0;
        }
    } // namespace

    void checkOnce() {
        if (g_checked)
            return;
        g_checked = true;
        // A test launch (tools/assist.py; several may run at once) writes
        // nothing of GucciBot's, and the check's crash guard is a write.
        if (gucci::safemode::testLaunch())
            return;
        auto* mod = Mod::get();
        if (!mod->getSavedValue<bool>("update_check", true))
            return;
        // A crash guard, for the first checker's sake: the flag goes to disk
        // before the request and comes down when the reply is back. Found still
        // up at launch, the last check never finished (it may have taken the
        // game down with it), so the checker switches itself off and says so
        // rather than risk it again. Quitting mid-check trips it too; the
        // switch in Settings puts it back.
        if (mod->getSavedValue<bool>("update_check_inflight", false)) {
            mod->setSavedValue("update_check_inflight", false);
            mod->setSavedValue("update_check", false);
            (void)mod->saveData();
            log::warn("[GucciBot] update check: the last one never finished; switched off");
            Notification::create(ui::branded("GucciBot's update check didn't finish last time, so it's off now "
                                             "(Settings > Check for updates)."),
                                 NotificationIcon::Warning, 6.f)
                ->show();
            return;
        }
        mod->setSavedValue("update_check_inflight", true);
        (void)mod->saveData();
        // The handle is a temporary: dropping it detaches the task.
        (void)geode::async::runtime().spawn(checkTask());
    }

    void menuShown() {
        checkOnce();
        showNews();
    }

} // namespace gucci::updates

class $modify(GBUpdateMenu, MenuLayer) {
    bool init() {
        if (!MenuLayer::init())
            return false;
        // After the opening video, if it plays.
        gucci::openingvideo::menuShown(this);
        gucci::openingvideo::whenOver([] { gucci::updates::menuShown(); });
        return true;
    }
};
