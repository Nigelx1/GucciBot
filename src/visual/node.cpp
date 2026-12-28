#include "visual/node.hpp"
#include "visual/counter.hpp"
#include "visual/eyes.hpp"
#include "visual/meter.hpp"
#include "visual/overlay.hpp"

#include "core/GucciBot.hpp"
#include "core/geode_compat.hpp" // GB_PLAYLAYER_INIT_PARAMS
#include "render/renderer.hpp"

#include <Geode/Geode.hpp>
#include <Geode/modify/AppDelegate.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/utils/file.hpp>

#include <algorithm>
#include <chrono>

using namespace geode::prelude;

namespace gucci::visual {
    namespace {

        struct Dump {
            int left = 0;
            int every = 20;
            int written = 0;
            uint32_t last = UINT32_MAX;
            double lookMs = 0.0;
        };
        Dump g_dump;

        void writeLook(Shot const& shot) {
            auto const dir = Mod::get()->getSaveDir() / "visual_dump";
            (void)geode::utils::file::createDirectoryAll(dir);
            matjson::Value head = matjson::Value::object();
            head["tick"] = static_cast<int64_t>(shot.tick);
            head["seconds"] = shot.seconds;
            head["percent"] = static_cast<double>(shot.percent);
            head["w"] = shot.w;
            head["h"] = shot.h;
            head["unit"] = static_cast<double>(shot.unit);
            head["iconX"] = static_cast<double>(shot.iconX);
            head["iconY"] = static_cast<double>(shot.iconY);
            head["speed"] = static_cast<double>(shot.speed);
            auto things = matjson::Value::array();
            for (auto const& t : shot.things) {
                auto one = matjson::Value::array();
                one.push(t.uid);
                one.push(static_cast<int>(t.kind));
                one.push(static_cast<double>(t.x));
                one.push(static_cast<double>(t.y));
                one.push(static_cast<double>(t.w));
                one.push(static_cast<double>(t.h));
                things.push(one);
            }
            head["things"] = things;
            std::string const text = head.dump(matjson::NO_INDENTATION);
            geode::ByteVector bytes;
            auto put = [&](void const* p, size_t n) {
                auto const* b = static_cast<uint8_t const*>(p);
                bytes.insert(bytes.end(), b, b + n);
            };
            uint32_t const n = static_cast<uint32_t>(text.size());
            put("GBVS", 4);
            put(&n, 4);
            put(text.data(), text.size());
            put(shot.rgba.data(), shot.rgba.size());
            put(shot.ids.data(), shot.ids.size() * 2);
            (void)geode::utils::file::writeBinary(dir / fmt::format("{:06}.gbvs", shot.tick), bytes);
        }

        void dumpIfDue(PlayLayer* pl) {
            if (g_dump.left <= 0)
                return;
            uint32_t const tick = GucciEngine::get()->updater.getFrame();
            if (g_dump.last != UINT32_MAX && tick >= g_dump.last && tick < g_dump.last + g_dump.every)
                return;
            static Shot shot;
            auto const t0 = std::chrono::steady_clock::now();
            if (!eyes::look(pl, shot)) {
                g_dump.left = 0;
                return;
            }
            g_dump.lookMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            g_dump.last = tick;
            --g_dump.left;
            ++g_dump.written;
            writeLook(shot);
        }

        class VisualNode : public CCNode {
        public:
            static VisualNode* create() {
                auto* node = new VisualNode();
                if (node->init()) {
                    node->autorelease();
                    return node;
                }
                delete node;
                return nullptr;
            }
            void visit() override {
                if (auto* pl = PlayLayer::get(); pl && getParent() == pl) {
                    dumpIfDue(pl);
                    Counter::get().frame(pl);
                    bool const measuring = Meter::get().playing();
                    Meter::get().frame(pl);
                    if (!measuring)
                        Overlay::get().draw(pl);
                }
                CCNode::visit();
            }
        };

    } // namespace

    void dumpLooks(int count, int every) {
        g_dump = Dump{};
        g_dump.left = count;
        g_dump.every = std::max(every, 1);
    }

    std::string dumpState() {
        return fmt::format("left {}, written {}, last tick {}, one look {:.1f} ms", g_dump.left, g_dump.written,
                           g_dump.last == UINT32_MAX ? -1 : static_cast<int64_t>(g_dump.last), g_dump.lookMs);
    }

} // namespace gucci::visual

class $modify(GBVisualPlayLayerHook, PlayLayer) {
    bool init(GB_PLAYLAYER_INIT_PARAMS) {
        if (!PlayLayer::init(GB_PLAYLAYER_INIT_ARGS))
            return false;
        if (gucci::GucciEngine::get()->enabled) {
            gucci::visual::Counter::get().enter();
            if (auto* node = gucci::visual::VisualNode::create()) {
                node->setID("visual-difficulty"_spr);
                // Under GD's interface, over everything of the level.
                this->addChild(node, (m_uiLayer ? m_uiLayer->getZOrder() : 100) - 1);
            }
        }
        return true;
    }

    void onQuit() {
        gucci::visual::Meter::get().leave();
        gucci::visual::Counter::get().leave();
        PlayLayer::onQuit();
    }
};

class $modify(GBVisualAppHook, AppDelegate) {
    void applicationDidEnterBackground() {
        gucci::visual::eyes::release();
        gucci::visual::Overlay::get().release();
        AppDelegate::applicationDidEnterBackground();
    }
};
