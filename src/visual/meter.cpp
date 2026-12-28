#include "visual/meter.hpp"

#include "absense/compat/bot.hpp"
#include "absense/pathfinder/pathfinder.hpp"
#include "ai/job.hpp"
#include "analysis/ac/framewindow.hpp"
#include "analysis/ac/fw_settings_store.hpp"
#include "analysis/ac/shim.hpp"
#include "analysis/pathfinder.hpp"
#include "core/GucciBot.hpp"
#include "hacks/legit.hpp"
#include "render/renderer.hpp"
#include "visual/counter.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/PauseLayer.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <iterator>
#include <map>
#include <thread>

using namespace geode::prelude;

namespace gucci::visual {
    namespace {

        bool isClick(gb::Action const& a) {
            return a.m_type == gb::ActionType::Jump || a.m_type == gb::ActionType::Left || a.m_type == gb::ActionType::Right;
        }

        // The ticks that have a window, each once, with what ends it.
        std::vector<Asked> asked() {
            auto* pl = PlayLayer::get();
            bool const two = pl && pl->m_levelSettings && pl->m_levelSettings->m_twoPlayerMode;
            std::map<uint32_t, Asked> out;
            for (auto const& mk : ::Bot::get()->frameWindow().results()) {
                int const icon = two ? static_cast<int>(mk.player2) : -1;
                auto const [at, first] = out.try_emplace(mk.frame);
                auto& one = at->second;
                one.tick = mk.frame;
                one.icon = first || one.icon == icon ? icon : -1;
                std::copy_if(mk.hits, mk.hits + 2, std::back_inserter(one.hits), [](Hit const& h) { return h.uid != 0; });
            }
            std::vector<Asked> list;
            for (auto& [tick, one] : out)
                list.push_back(std::move(one));
            return list;
        }

        uint64_t mix(uint64_t key, uint64_t v) {
            return (key ^ v) * 1099511628211ull;
        }
        template <class T>
        uint64_t bits(T v) {
            uint64_t out = 0;
            std::memcpy(&out, &v, std::min(sizeof(v), sizeof(out)));
            return out;
        }

        // The loaded macro, by its clicks, wherever a Calculate run has them for
        // a test.
        uint64_t macroKey(GucciEngine* gb) {
            uint64_t key = 1469598103934665603ull;
            auto const& live = gb->replay.m_actionAtom.m_actions;
            std::vector<slc::Action> own;
            auto const& fw = ::Bot::get()->frameWindow();
            bool const moved = fw.running() && (own = live, fw.unshiftedTiming(own));
            for (auto const& a : moved ? own : live)
                if (isClick(a))
                    key = mix(key, a.m_frame << 4 | static_cast<uint64_t>(a.m_type) << 2 & 12u | (a.m_holding ? 2u : 0u) |
                                       (a.m_player2 ? 1u : 0u));
            return key;
        }

        // Not at once: this is called while the level is being drawn.
        void restartSoon(PlayLayer* pl) {
            Loader::get()->queueInMainThread([pl = Ref<PlayLayer>(pl)] {
                if (PlayLayer::get() == pl.data())
                    pl->resetLevel();
            });
        }

        // The Precision card's settings.
        PauseLayer* pauseMenu() {
            auto* scene = CCDirector::get()->getRunningScene();
            return scene ? scene->getChildByType<PauseLayer>(0) : nullptr;
        }

        void write(std::ofstream& f, Look const& l) {
            f << "L " << l.tick << ' ' << l.seconds << ' ' << l.percent << ' ' << l.dark << ' ' << l.flash;
            for (auto const& i : l.icon)
                f << ' ' << i.x << ' ' << i.y << ' ' << i.there;
            f << ' ' << l.tracks.size() << ' ' << l.others.size() << '\n';
            for (auto const& t : l.tracks)
                f << t.uid << ' ' << int(t.kind) << ' ' << int(t.visible) << ' ' << int(t.standsOut) << ' ' << int(t.clutter)
                  << ' ' << t.x << ' ' << t.y << ' ' << t.w << ' ' << t.h << ' ' << int(t.side[0]) << ' ' << int(t.side[1])
                  << ' ' << int(t.side[2]) << ' ' << int(t.side[3]) << '\n';
            for (int32_t const u : l.others)
                f << u << ' ';
            f << '\n';
        }

    } // namespace

    Meter& Meter::get() {
        static Meter m;
        return m;
    }

    // A twelfth of a second at the rate the level runs at now.
    uint32_t Meter::step() const {
        double const tps = GucciEngine::get()->updater.m_tps;
        return static_cast<uint32_t>(std::max(1.0, std::round(tps / Counter::kLooks)));
    }

    int Meter::ticks(uint32_t at) const {
        return m_playing ? static_cast<int>(step() - at % step()) : 0;
    }

    bool levelInUse() {
        return ::Bot::get()->frameWindow().running() || Pathfinder::get()->active || ::Bot::get()->pathfinder().drivesGame() ||
               ai::job::holdsGame() || SLRenderer::get()->isRecording();
    }

    std::string Meter::missing() const {
        auto* gb = GucciEngine::get();
        auto* pl = PlayLayer::get();
        if (legit::on())
            return legit::kReason;
        if (!pl || !pl->m_player1)
            return "Open a level first.";
        auto const& all = gb->replay.m_actionAtom.m_actions;
        if (std::none_of(all.begin(), all.end(), isClick))
            return "Load a macro of this level first.";
        // Calculate counts windows in ticks of one length.
        if (std::any_of(all.begin(), all.end(), [](auto const& a) { return a.m_type == slc::ActionType::TPS; }))
            return "This macro changes its tick rate on the way. That can't be measured yet.";
        if (std::any_of(all.begin(), all.end(), [](auto const& a) { return a.m_type == slc::ActionType::Player; }))
            return "This macro changes the player's hitbox, so its number wouldn't be the level's.";
        if (gb->isRecording())
            return "Stop recording first.";
        if (pl->m_isPracticeMode)
            return "Leave practice mode first.";
        if (pl->m_isPlatformer)
            return "Platformer levels can't be measured yet.";
        if (gb->layoutLevel)
            return "This level was opened in Layout mode, without its decoration. Open it again without that.";
        if (levelInUse())
            return "Something else is using the level.";
        return "";
    }

    bool Meter::start() {
        if (m_playing || m_waiting)
            return true;
        m_says = this->missing();
        m_stopped = m_finished = false;
        if (!m_says.empty())
            return false;
        auto* gb = GucciEngine::get();
        auto& fw = ::Bot::get()->frameWindow();
        // A run that was stopped halfway is finished first: half the windows
        // would make half a number.
        bool const known = fw.hitsKnown(), rest = known && fw.resumePoint(PlayLayer::get()).valid;
        if (rest || !known || fw.results().empty()) {
            fwstore::holdForTotal(gb->updater.m_tps);  // until it's done (frame)
            gb->analyzeFrameWindows(rest);
            m_waiting = fw.running();
            if (!m_waiting) {
                m_says = gb->fwAcReport;
                m_stopped = true;
            }
            return m_waiting;
        }
        this->play();
        return true;
    }

    void Meter::play() {
        auto* gb = GucciEngine::get();
        auto& counter = Counter::get();
        auto* pl = PlayLayer::get();
        m_before = {static_cast<int>(gb->mode), counter.on(), gb->updater.m_lockDelta, gb->updater.m_paused, gb->holdMute()};
        gb->setMode(GucciEngine::Mode::Playing);
        gb->updater.m_lockDelta = true;  // the ticks of a frame are ours to count
        gb->updater.setPaused(false);
        counter.setOn(true);
        counter.forget();
        counter.setWait(true);
        m_clicks = asked();
        m_last = std::move(m_kept);
        m_kept = {model().version, macroKey(gb), pl->m_level ? std::string(pl->m_level->m_levelName) : "", {}};
        m_looks.clear();
        m_level = {};
        m_addedFrom = 0;
        ++m_round;
        m_adding = false;
        m_waited = 0;
        m_lastLook = m_lastAt = UINT32_MAX;
        m_restarted = false;
        m_file.reset();
        if (!m_saveTo.empty())
            m_file = std::make_unique<std::ofstream>(gucci::pathFromUtf8(m_saveTo));
        m_playing = true;
        this->hideOurs(pl);
        if (auto* menu = pauseMenu())
            menu->onRestartFull(nullptr);
        else
            pl->fullReset();
    }

    // What GucciBot itself draws in the level (the macro path, the trainers'
    // ghosts, the level map and the planned route) would be in the pictures.
    // Everything of ours there has an ID of ours.
    void Meter::hideOurs(PlayLayer* pl) {
        constexpr std::string_view kOurs = "nigelx1.guccibot/";
        for (CCNode* layer : {static_cast<CCNode*>(pl->m_objectLayer), static_cast<CCNode*>(pl->m_inShaderObjectLayer),
                              static_cast<CCNode*>(pl->m_aboveShaderObjectLayer)}) {
            if (!layer)
                continue;
            for (auto* node : CCArrayExt<CCNode*>(layer->getChildren()))
                if (node && node->isVisible() && std::string_view(node->getID()).starts_with(kOurs)) {
                    node->setVisible(false);
                    m_hidden.emplace_back(node);
                }
        }
    }

    void Meter::makeWay() {
        if (m_playing)
            this->stop("Stopped, because something else needed the level.", false);
    }

    void Meter::putBack() {
        auto* gb = GucciEngine::get();
        auto& counter = Counter::get();
        for (auto& node : m_hidden)
            node->setVisible(true);
        m_hidden.clear();
        m_playing = false;
        counter.setWait(false);
        counter.setOn(m_before.counter);
        gb->updater.m_lockDelta = m_before.lockDelta;
        gb->setMode(static_cast<GucciEngine::Mode>(m_before.mode));
        gb->updater.setPaused(m_before.paused);
        if (m_before.muted)
            gb->releaseMute();
    }

    void Meter::stop(std::string why, bool restart) {
        m_waiting = false;
        if (!m_playing)
            return;
        this->putBack();
        m_file.reset();
        m_looks.clear();
        m_kept = std::move(m_last);  // the numbers from before are still good
        m_says = std::move(why);
        m_stopped = true;
        geode::log::info("[difficulty] stopped: {}", m_says);
        if (auto* pl = PlayLayer::get(); pl && restart)
            restartSoon(pl);
    }

    void Meter::leave() {
        fwstore::putBack();
        this->stop("The level was closed.", false);
    }

    bool Meter::of(PlayLayer* pl) const {
        return pl && this->level() &&
               (GucciEngine::get()->isPlaying() || (pl->m_level && std::string(pl->m_level->m_levelName) == m_kept.level));
    }

    bool Meter::fits() const {
        return !m_kept.clicks.empty() && m_kept.macro == macroKey(GucciEngine::get());
    }

    void Meter::restore(Kept k) {
        if (m_playing)
            this->stop("Another macro was loaded.");
        m_kept = std::move(k);
        m_level = {};
        m_fits = false;
        m_addedFrom = 0;
        ++m_round;
        m_adding = false;
        m_stopped = m_finished = false;
        m_says.clear();
    }

    void Meter::feed(Scores const& s) {
        if (!m_playing)
            return;
        m_looks.push_back(keep(s));
        if (m_file)
            write(*m_file, m_looks.back());
        this->judge(false);
    }

    // The clicks whose time to look is over (or all the rest).
    void Meter::judge(bool rest) {
        if (m_looks.empty() || m_clicks.empty())
            return;
        auto const& model = visual::model();
        double const tps = GucciEngine::get()->updater.m_tps;
        auto const soon = static_cast<uint32_t>(std::ceil(0.2 * tps)), longest = static_cast<uint32_t>(std::ceil(kFarOff * tps));
        uint32_t const now = m_looks.back().tick;
        auto const over = [&](Asked const& c) {
            // What it hits may show up a moment after it's hit (causesOf).
            uint32_t last = c.tick;
            for (auto const& h : c.hits)
                if (h.tick <= c.tick + longest)
                    last = std::max(last, h.tick);
            return rest || last + soon <= now;
        };
        // Some at a time: the looks they share are gone through once.
        auto const n = std::count_if(m_clicks.begin(), m_clicks.end(), over);
        if (!n || (!rest && n < 24 && m_looks.size() < 256))
            return;
        auto const mid = std::stable_partition(m_clicks.begin(), m_clicks.end(), over);
        std::vector<Asked> const ready(std::make_move_iterator(m_clicks.begin()), std::make_move_iterator(mid));
        m_clicks.erase(m_clicks.begin(), mid);
        auto const got = seenInTime(m_looks, ready, model);
        for (size_t i = 0; i < ready.size(); ++i)
            m_kept.clicks.emplace_back(ready[i].tick, got[i]);
        // What no later click needs goes.
        uint32_t const next = m_clicks.empty() ? now : std::min(now, m_clicks.front().tick);
        auto const at = std::lower_bound(m_looks.begin(), m_looks.end() - 1, next,
                                         [](Look const& l, uint32_t t) { return l.tick < t; });
        float const until = at->seconds - model.seenFrom - 1.f;
        std::erase_if(m_looks, [&](Look const& l) { return l.seconds < until; });
    }

    void Meter::frame(PlayLayer* pl) {
        auto& fw = ::Bot::get()->frameWindow();
        bool const counting = fw.running() || fw.returning();
        if (!counting)
            fwstore::putBack();
        if (m_waiting) {
            if (counting)
                return;
            m_waiting = false;
            if (!fw.lastRunOk() || fw.results().empty()) {
                m_says = "Calculate didn't finish, so the level isn't measured.";
                m_stopped = true;  // (Calculate tells the player itself)
                return;
            }
            Loader::get()->queueInMainThread([this] {
                if (this->missing().empty() && !m_playing)
                    this->play();
            });
            return;
        }
        if (!m_playing) {
            this->add();
            return;
        }
        this->hideOurs(pl);  // (made anew on the way)
        uint32_t const at = GucciEngine::get()->updater.getFrame();
        if (m_restarted || (m_lastLook != UINT32_MAX && at < m_lastLook)) {
            // Restarted: the looks from here on would be mixed with the ones
            // before. Whoever pressed it wants to play.
            this->stop("Stopped, because the level was restarted.", false);
            m_news = "Total difficulty: " + m_says;
            return;
        }
        if (pl->m_playerDied || (pl->m_player1 && pl->m_player1->m_isDead)) {
            this->stop(fmt::format("The macro died at {:.1f}%, so the level isn't measured.", pl->getCurrentPercent()));
            m_news = "Total difficulty: " + m_says;
            return;
        }
        if (pl->m_levelEndAnimationStarted || pl->m_hasCompletedLevel) {
            this->finish(pl);
            return;
        }
        // Someone paused, or the level won't start: that isn't measuring.
        m_waited = at == m_lastAt ? m_waited + 1 : 0;
        m_lastAt = at;
        if (m_waited > 1800) {
            this->stop("The level stood still, so it isn't measured.");
            m_news = "Total difficulty: " + m_says;
        }
    }

    void Meter::finish(PlayLayer* pl) {
        Counter::get().drain();  // the last looks come in here (feed)
        this->judge(true);
        if (m_kept.clicks.empty()) {
            this->stop("The level's picture can't be read here, so it isn't measured.");
            m_news = "Total difficulty: " + m_says;
            return;
        }
        std::sort(m_kept.clicks.begin(), m_kept.clicks.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
        m_looks.clear();
        m_last = {};
        m_file.reset();
        m_finished = true;
        m_says = fmt::format("{} clicks looked at.", m_kept.clicks.size());
        geode::log::info("[difficulty] {}", m_says);
        this->putBack();
        // (Not into another macro's file, if the clicks were changed meanwhile.)
        if (!::Bot::get()->frameWindow().results().empty() && this->fits())
            GucciEngine::get()->saveAcFrameWindowResults();
        restartSoon(pl);
    }

    // The total, whenever what it's made of has changed: on its own thread, up
    // to a second for a long level.
    void Meter::add() {
        if (m_kept.clicks.empty() || m_adding || m_playing)
            return;
        auto& fw = ::Bot::get()->frameWindow();
        // fits() goes through the whole macro, so not on every drawn frame.
        auto const now = std::chrono::steady_clock::now();
        if (fw.running() || now < m_addNext)
            return;
        m_addNext = now + std::chrono::milliseconds(200);
        bool const did = m_fits;
        m_fits = this->fits();
        if (!m_fits) {
            if (did) {
                m_says.clear();  // that was about the other macro
                m_stopped = false;
            }
            return;
        }
        auto const noNumber = [this](std::string why) {
            m_level = {};
            m_addedFrom = 0;
            m_finished = false;
            if (!m_stopped)
                m_says = std::move(why);
        };
        if (m_kept.model != model().version)
            return noNumber("Measured with other numbers than this version's: measure it again.");
        if (!fw.hitsKnown())
            return noNumber("Calculate counted it with other settings since then: measure it again.");
        // Some of the clicks say nothing about the level: a few carry most of
        // the number. (Those Calculate couldn't measure never get a window.)
        if (auto const rp = fw.resumePoint(PlayLayer::get()); rp.valid && rp.left > fw.skippedCount())
            return noNumber(fmt::format("Calculate has counted {} of {} clicks. Measuring goes on from there.", rp.counted,
                                        rp.counted + rp.left));
        double const tps = fw.resultsTps();
        uint64_t const key = mix(mix(mix(m_kept.macro, fw.generation()), m_kept.clicks.size()), bits(tps));
        if (key == m_addedFrom)
            return;
        m_addedFrom = key;
        auto inputs = fw.precisionInputs(true, true);
        if (inputs.empty()) {
            m_level = {};
            return;
        }
        auto const& looked = m_kept.clicks;
        std::vector<ClickSeen> seen;
        for (auto const& in : inputs) {
            auto const at = std::lower_bound(looked.begin(), looked.end(), in.m_frame,
                                             [](auto const& a, uint32_t t) { return a.first < t; });
            bool const found = at != looked.end() && at->first == in.m_frame;
            if (!found && !in.m_ignored) {
                m_level = {};
                if (!m_stopped)
                    m_says = "More clicks have a window now: measure it again.";
                return;
            }
            seen.push_back(found ? at->second : ClickSeen{});
        }
        if (!m_saveTo.empty()) {
            std::ofstream f(gucci::pathFromUtf8(m_saveTo), std::ios::app);
            f << "S " << tps << '\n';
            for (auto const& in : inputs)
                f << "I " << in.m_frame << ' ' << in.m_frames << ' ' << in.m_input << ' ' << in.m_ignored << '\n';
            for (auto const& one : asked())
                for (auto const& h : one.hits)
                    f << "H " << one.tick << ' ' << h.uid << ' ' << h.side << ' ' << h.tick << '\n';
        }
        m_adding = true;
        std::thread([this, round = ++m_round, inputs = std::move(inputs), seen = std::move(seen), tps] {
            auto level = std::make_shared<Level>(levelOf(inputs, seen, tps, model()));
            auto curve = std::make_shared<Curve>(curveOf(*level));
            Loader::get()->queueInMainThread([this, round, level, curve] {
                if (round != m_round)
                    return;
                m_adding = false;
                m_level = std::move(*level);
                m_curve = std::move(*curve);
                auto const got = fmt::format("Difficulty: {}. With everything in plain sight: {}.", inWords(m_level.hours),
                                             inWords(m_level.plain));
                if (std::exchange(m_finished, false))
                    m_news = got;
                if (!m_stopped)
                    m_says = got;
                geode::log::info("[difficulty] {} ({:.3f}, {:.3f}, {:.0f} attempts)", got, m_level.hours, m_level.plain,
                                 m_level.attempts);
            });
        }).detach();
    }

} // namespace gucci::visual
