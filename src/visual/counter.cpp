#include "visual/counter.hpp"

#include "core/GucciBot.hpp"
#include "visual/eyes.hpp"
#include "visual/meter.hpp"
#include "visual/overlay.hpp"

#include <Geode/Geode.hpp>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

using namespace geode::prelude;

namespace gucci::visual {
    namespace {

        // The thread that scores. One look at a time: Flashing compares each
        // with the one before it.
        struct Worker {
            std::mutex lock;
            std::condition_variable wake, idle;
            std::deque<std::shared_ptr<Shot>> todo;
            std::vector<std::shared_ptr<Scores const>> done;
            std::vector<std::shared_ptr<Shot>> spare;
            Model model = visual::model();
            bool busy = false, started = false, fresh = true;
            unsigned round = 0;  // forget() starts a new one; older results are dropped

            void start() {
                if (started)
                    return;
                started = true;
                std::thread([this] { run(); }).detach();  // for the game's whole life
            }

            void run() {
                Before before;
                for (;;) {
                    std::shared_ptr<Shot> shot;
                    Model m;
                    unsigned mine = 0;
                    {
                        std::unique_lock l(lock);
                        wake.wait(l, [&] { return !todo.empty(); });
                        shot = std::move(todo.front());
                        todo.pop_front();
                        busy = true;
                        m = model;
                        mine = round;
                        if (fresh)
                            before = {};
                        fresh = false;
                    }
                    auto r = std::make_shared<Scores const>(score(*shot, m, before));
                    {
                        std::lock_guard l(lock);
                        busy = false;
                        if (mine == round)
                            done.push_back(std::move(r));
                        if (spare.size() < 3)
                            spare.push_back(std::move(shot));
                    }
                    idle.notify_all();
                }
            }
        };

        Worker& worker() {
            static auto* w = new Worker();  // never destroyed: its thread outlives everything
            return *w;
        }

    } // namespace

    Counter& Counter::get() {
        static Counter c;
        return c;
    }

    void Counter::setOn(bool on) {
        if (on == m_on)
            return;
        m_on = on;
        if (!on) {
            forget();
            eyes::release();
        }
    }

    void Counter::forget() {
        auto& w = worker();
        {
            std::lock_guard l(w.lock);
            ++w.round;
            w.todo.clear();
            w.done.clear();
            w.fresh = true;
        }
        m_samples.clear();
        m_latest.reset();
        m_lastLook = -1.0;
    }

    void Counter::enter() {
        forget();
        m_open = true;
    }

    void Counter::leave() {
        m_open = false;
        forget();
        eyes::release();
        Overlay::get().release();
    }

    void Counter::take() {
        auto& w = worker();
        std::vector<std::shared_ptr<Scores const>> got;
        {
            std::lock_guard l(w.lock);
            got.swap(w.done);
        }
        for (auto& s : got) {
            keep(*s);
            Meter::get().feed(*s);
            m_latest = std::move(s);
        }
    }

    void Counter::drain() {
        auto& w = worker();
        if (w.started) {
            std::unique_lock l(w.lock);
            w.idle.wait(l, [&] { return w.todo.empty() && !w.busy; });
        }
        this->take();
    }

    void Counter::keep(Scores const& s) {
        Sample one;
        one.tick = s.tick;
        one.seconds = static_cast<float>(s.seconds);
        one.percent = s.percent;
        one.difficulty = s.difficulty;
        one.visible = s.visible, one.standsOut = s.standsOut, one.clutter = s.clutter;
        one.dark = s.dark, one.flash = s.flash;
        auto const at = std::lower_bound(m_samples.begin(), m_samples.end(), one.tick,
                                         [](Sample const& a, uint32_t tick) { return a.tick < tick; });
        if (at != m_samples.end() && at->tick == one.tick)
            *at = one;
        else
            m_samples.insert(at, one);
    }

    bool Counter::looking() const {
        return m_on && m_open && (Meter::get().playing() || !levelInUse());
    }

    void Counter::frame(PlayLayer* pl) {
        if (!pl || !this->looking())
            return;
        take();
        double const t = pl->m_gameState.m_levelTime;
        // Measuring goes by ticks, so it's the same looks every time.
        auto& meter = Meter::get();
        uint32_t const tick = GucciEngine::get()->updater.getFrame();
        if (meter.playing() ? !meter.due(tick) : m_lastLook >= 0.0 && t >= m_lastLook && t < m_lastLook + 1.0 / kLooks)
            return;
        auto& w = worker();
        w.start();
        std::shared_ptr<Shot> shot;
        {
            std::unique_lock l(w.lock);
            // Back in time (a respawn, a restart, a step back): not a flash.
            if (t < m_lastLook)
                w.fresh = true;
            if (m_wait)
                w.idle.wait(l, [&] { return w.todo.empty() && !w.busy; });
            else if (!w.todo.empty())
                return;  // still behind: this one is left out
            if (!w.spare.empty()) {
                shot = std::move(w.spare.back());
                w.spare.pop_back();
            }
        }
        if (!shot)
            shot = std::make_shared<Shot>();
        if (!eyes::look(pl, *shot))
            return;
        m_lastLook = t;
        meter.took(tick);
        {
            std::lock_guard l(w.lock);
            w.todo.push_back(std::move(shot));
        }
        w.wake.notify_one();
    }

    float Counter::chance(uint32_t tick) const {
        auto at = std::upper_bound(m_samples.begin(), m_samples.end(), tick,
                                   [](uint32_t t, Sample const& s) { return t < s.tick; });
        float sum = 0.f;
        int n = 0;
        for (float const now = at == m_samples.begin() ? 0.f : (at - 1)->seconds;
             at != m_samples.begin() && (at - 1)->seconds >= now - 0.5f; --at)
            sum += (at - 1)->difficulty, ++n;
        return n ? std::exp(-sum / n) : 1.f;
    }

} // namespace gucci::visual
