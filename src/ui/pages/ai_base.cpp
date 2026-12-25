// The Pathfinder page's AI base: which AI a run starts from, and Import and
// Export for one someone trained (ai/base.hpp).

#include "ui/pages.hpp"

#include "ai/base.hpp"
#include "ai/pilot.hpp"
#include "core/geode_compat.hpp"  // gucci::stdPath
#include "ui/kit.hpp"
#include "ui/search.hpp"

#include <Geode/Geode.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/file.hpp>

#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace gucci::ui::pages {

    namespace {
        namespace fs = std::filesystem;
        namespace gfile = geode::utils::file;
        namespace base = gucci::ai::base;

        std::string g_note;
        Tone g_tone = Tone::Muted;

        // The picker, by the themes page's rules (after issue #1): awaited only
        // in an arc coroutine, never two at once, and what it brings back
        // reaches the page through a main-thread call.
        struct Picked {
            bool ready = false;
            std::optional<fs::path> path;  // nullopt: the dialog was cancelled
            std::string error;
        };
        Picked g_picked;
        bool g_picking = false;

        arc::Future<int> pickTask() {
            gfile::FilePickOptions options;
            options.filters.push_back({"GucciBot AI", {"*.gbnn"}});
            gfile::PickResult result = co_await gfile::pick(gfile::PickMode::OpenFile, std::move(options));
            Picked got;
            got.ready = true;
            if (result.isOk())
                got.path = gucci::stdPath(std::move(result).unwrap());
            else
                got.error = std::move(result).unwrapErr();
            geode::queueInMainThread([got = std::move(got)]() mutable {
                g_picked = std::move(got);
                g_picking = false;
            });
            co_return 0;
        }

        void show(base::Result const& r) {
            g_note = r.text;
            g_tone = r.ok ? Tone::Good : Tone::Bad;
        }

        void takePicked() {
            if (!g_picked.ready)
                return;
            Picked const got = std::move(g_picked);
            g_picked = Picked{};
            if (!got.error.empty()) {
#if defined(GEODE_IS_ANDROID)
                // Android's picker says the same when it was only cancelled
                // (pages/calculate.cpp, takePickedSettings).
                g_note = "No file came back from the picker (" + got.error + ").";
#else
                g_note = "The file picker failed: " + got.error + ".";
#endif
                g_tone = Tone::Bad;
            } else if (got.path) {
                show(base::importFile(*got.path));
            }
        }
    } // namespace

    void aiBaseRows(bool running) {
        // Not in the search's hidden pass over the page, nor in the middle of a
        // run: importing one picks it.
        if (!running && !search::indexing())
            takePicked();
        auto const all = base::entries();  // a copy: a press below can change them
        auto const now = base::picked();
        std::vector<std::string> names;
        // A pick that isn't there shows what plays instead, but as nothing picked,
        // so that one can be picked for good.
        bool const there = base::pickedId() == now.id;
        int index = -1;
        for (size_t i = 0; i < all.size(); ++i) {
            names.push_back(all[i].name);
            if (there && all[i].id == now.id)
                index = static_cast<int>(i);
        }
        kit::RowBegin("AI base", running ? "Stop the run first" : "The AI a run starts from");
        ImGui::BeginDisabled(running);
        if (kit::Dropdown("##ai-base", &index, names, now.name.c_str()) && index >= 0 && index < static_cast<int>(all.size())) {
            base::pick(all[index].id);
            g_note.clear();
        }
        ImGui::EndDisabled();
        kit::RowEnd();
        // The picked one's own line; a pick that isn't there (a level without a
        // self-trained AI, a deleted file) says what plays instead.
        if (auto const id = base::pickedId(); id != now.id)
            kit::Hint(id == "level" ? "This level has no self-trained AI yet, so the built-in one plays."
                                    : "The AI you picked isn't there anymore, so the built-in one plays.");
        else if (gucci::ai::pilot::ready())
            kit::Hint(now.detail.c_str());

        kit::RowBegin("Files", now.file.empty() ? "Import adds an AI someone sent you. Export and Delete are for the others in the list"
                                                : "Import adds an AI someone sent you. Export saves the picked one as a file to send");
        ImGui::BeginDisabled(running || g_picking);
        if (kit::Button(g_picking ? "Choosing..." : "Import")) {
            g_note.clear();
            g_picking = true;
            // The handle is a temporary: dropping it detaches the task.
            (void)geode::async::runtime().spawn(pickTask());
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(running || now.file.empty());
        if (kit::Button("Export")) {
            auto const r = base::exportPicked();
            show(r);
            if (r.ok)
                (void)gfile::openFolder(base::exportedDir());
        }
        ImGui::SameLine();
        static std::filesystem::path s_delete;  // the one asked about
        static std::string s_deleteName;
        bool const ask = kit::Button("Delete");
        if (ask) {
            s_delete = now.file;
            s_deleteName = base::called(now);
        }
        ImGui::EndDisabled();
        kit::RowEnd();
        constexpr const char* kDeleteId = "##delete-ai";
        if (ask)
            kit::OpenConfirm(kDeleteId);
        if (kit::Confirm(kDeleteId, "Delete this AI?",
                         fmt::format("This deletes {} for good. Export it first if you want to keep a copy.", s_deleteName).c_str(),
                         "Delete", Tone::Bad) == 1)
            show(base::remove(s_delete));
        if (!g_note.empty())
            kit::Note(g_note.c_str(), g_tone);
    }

} // namespace gucci::ui::pages
