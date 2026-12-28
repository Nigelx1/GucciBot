#include "game.hpp"

#include "core/GucciBot.hpp"
#include "core/geode_compat.hpp"
#include "hacks/player_box.hpp"
#include "move.hpp"

#if defined(GEODE_IS_WINDOWS) && GEODE_COMP_GD_VERSION >= 22090

#include <Geode/Geode.hpp>
#include <Geode/binding/DashRingObject.hpp>
#include <Geode/binding/EffectGameObject.hpp>
#include <Geode/binding/EnhancedGameObject.hpp>
#include <Geode/binding/GameObject.hpp>
#include <Geode/binding/LevelSettingsObject.hpp>
#include <Geode/binding/OBB2D.hpp>
#include <Geode/binding/PlayLayer.hpp>
#include <Geode/binding/PlayerObject.hpp>
#include <Geode/binding/RingObject.hpp>
#include <Geode/binding/TeleportPortalObject.hpp>

#include <list>

using namespace geode::prelude;

namespace gucci::legacy {

    namespace {

        // What a speed portal sets; 0 for anything else.
        // What moves an icon only since 2.2: the reverse, player control, time
        // warp, gravity, rotate gameplay and teleport triggers, the swing
        // portal, the force blocks.
        bool fromLater(int id) {
            switch (id) {
            case 1917:
            case 1932:
            case 1933:
            case 1935:
            case 2066:
            case 2069:
            case 2900:
            case 3022:
            case 3645:
                return true;
            default:
                return false;
            }
        }

        float speedOf(int id) {
            switch (id) {
            case 200:
                return 0.7f;
            case 201:
                return 0.9f;
            case 202:
                return 1.1f;
            case 203:
                return 1.3f;
            case 1334:
                return 1.6f;
            default:
                return 0;
            }
        }

        // The round saws GD has made a little smaller since. Everything else has the
        // box it had.
        float radiusOf(int id, float now) {
            switch (id) {
            case 98:
            case 1707:
                return 12.f;
            case 183:
                return 15.4800005f;
            case 185:
                return 3.f;
            case 187:
            case 741:
                return 21.960001f;
            case 398:
            case 1709:
                return 17.6000004f;
            case 676:
            case 1735:
                return 17.6800003f;
            case 679:
                return 18.7200012f;
            default:
                return now;
            }
        }

        Mode modeOf(PlayerObject* p) {
            return p->m_isShip     ? Mode::Ship
                   : p->m_isBird   ? Mode::Bird
                   : p->m_isBall   ? Mode::Ball
                   : p->m_isDart   ? Mode::Dart
                   : p->m_isRobot  ? Mode::Robot
                   : p->m_isSpider ? Mode::Spider
                                   : Mode::Cube;
        }

        // GD's own change of mode, for what it shows.
        void showMode(PlayerObject* p, Mode m) {
            switch (m) {
            case Mode::Ship:
                p->toggleFlyMode(true, false);
                break;
            case Mode::Bird:
                p->toggleBirdMode(true, false);
                break;
            case Mode::Ball:
                p->toggleRollMode(true, false);
                break;
            case Mode::Dart:
                p->toggleDartMode(true, false);
                break;
            case Mode::Robot:
                p->toggleRobotMode(true, false);
                break;
            case Mode::Spider:
                p->toggleSpiderMode(true, false);
                break;
            default:
                p->toggleFlyMode(false, false);
                p->toggleBirdMode(false, false);
                p->toggleRollMode(false, false);
                p->toggleDartMode(false, false);
                p->toggleRobotMode(false, false);
                p->toggleSpiderMode(false, false);
            }
        }

    } // namespace

    struct State {
        Body body[2];
        Lines lines;
        float clock = 0, pending = 0;
        uint64_t steps = 0;
        // Which reading of the level the things it points to are from.
        unsigned level = 0;
        bool both = false, begun = false;
    };

    namespace {

        class Game final : public World {
        public:
            PlayLayer* layer = nullptr;
            State now;
            unsigned opened = 0; // times a level was read
            // For tests: what the clock says after the first frame, and another screen.
            float firstClock = 0, screenHeight = 0;

            // --- The level ---

            void open(PlayLayer* pl) {
                layer = pl;
                opened++;
                things.clear();
                objects.clear();
                byId.clear();
                rows.clear();
                rowsNow.clear();
                starts.clear();
                std::vector<GameObject*> all;
                int most = 0;
                bool newer = false;
                entries.clear();
                for (auto* o : CCArrayExt<GameObject*>(pl->m_objects)) {
                    int const type = static_cast<int>(o->m_objectType);
                    newer |= fromLater(o->m_objectID);
                    // The triggers that say how things slide in and out.
                    if (int const way = entryOf(o->m_objectID))
                        if (auto* e = typeinfo_cast<EffectGameObject*>(o);
                            e && !e->m_isTouchTriggered && !e->m_isSpawnTriggered)
                            entries.push_back({o->getPositionX(), way});
                    // Decoration, what came later, a teleport's exit, and the spike GD
                    // puts on the start (only its own destroyPlayer knows that one
                    // doesn't kill).
                    if (type == 7 || (type > 40 && type != 47) || o->m_objectID == 749 ||
                        o == pl->m_anticheatSpike)
                        continue;
                    all.push_back(o);
                    most = std::max(most, o->m_uniqueID);
                }
                if (newer)
                    Notification::create(
                        "This level moves the icon in ways 2.1 didn't have: the 2.1 "
                        "physics leave those out",
                        NotificationIcon::Warning,
                        NOTIFICATION_LONG_TIME)
                        ->show();
                std::stable_sort(entries.begin(), entries.end(), [](Entry const& a, Entry const& b) {
                    return a.x < b.x;
                });
                things.resize(all.size());
                objects = std::move(all);
                byId.assign(static_cast<size_t>(most) + 1, -1);
                for (size_t i = 0; i < objects.size(); i++) {
                    auto* o = objects[i];
                    byId[static_cast<size_t>(o->m_uniqueID)] = static_cast<int>(i);
                    Thing& t = things[i];
                    t.object = o;
                    t.uid = o->m_uniqueID;
                    t.id = o->m_objectID;
                    t.type = o->m_objectType == GameObjectType::AnimatedHazard
                                 ? 2
                                 : static_cast<int>(o->m_objectType);
                    t.grouped = o->m_groupCount > 0;
                    if (auto* e = typeinfo_cast<EnhancedGameObject*>(o))
                        t.many = e->m_isMultiActivate;
                    if (auto* e = typeinfo_cast<EffectGameObject*>(o))
                        t.touch = e->m_isTouchTriggered;
                    if (auto* e = typeinfo_cast<TeleportPortalObject*>(o))
                        t.lift = e->m_teleportYOffset;
                    if (speedOf(t.id) > 0)
                        t.touch = true;
                    t.stays = o->m_isDontEnter;
                }
            }

            // Where an object is now, and whether it's there.
            void read(Thing& t) {
                auto* o = static_cast<GameObject*>(t.object);
                t.off = gone(o);
                auto const at = o->getPosition(), real = o->getRealPosition();
                t.at = {at.x, at.y};
                t.real = {real.x, real.y};
                t.last = {o->m_lastPosition.x, o->m_lastPosition.y};
                t.turned = o->m_shouldUseOuterOb;
                if (auto* q = t.turned ? o->getOrientedBox() : nullptr) {
                    for (int i = 0; i < 4; i++)
                        t.shape.corner[i] = {q->m_corners[i].x, q->m_corners[i].y};
                    for (int i = 0; i < 2; i++) {
                        t.shape.side[i] = {q->m_edges[i].x, q->m_edges[i].y};
                        t.shape.from[i] = q->m_projections[i];
                    }
                }
                auto const& r = o->getObjectRect();
                t.box = {r.origin.x, r.origin.y, r.size.width, r.size.height};
                if (t.type == 37 || t.type == 38) {
                    // A dash orb's box never turned further than it can send you.
                    float const turn = std::clamp(o->getRotation(), -70.f, 70.f);
                    t.turned = turn != 0;
                    if (t.turned) {
                        float const side = 36.f * o->m_scaleX;
                        t.shape = Turned::of(t.real, side, side, -turn * 0.0174532924f);
                        auto const [x0, x1] = std::minmax({t.shape.corner[0].x,
                                                           t.shape.corner[1].x,
                                                           t.shape.corner[2].x,
                                                           t.shape.corner[3].x});
                        auto const [y0, y1] = std::minmax({t.shape.corner[0].y,
                                                           t.shape.corner[1].y,
                                                           t.shape.corner[2].y,
                                                           t.shape.corner[3].y});
                        t.box = {x0, y0, x1 - x0, y1 - y0};
                    }
                }
                t.rot = o->getRotation();
                t.radius = radiusOf(t.id, o->m_objectRadius);
                t.scale = o->m_scaleX;
                t.side = o->m_isRotationAligned;
                t.facesDown = t.type == 10 && o->isFacingDown();
                if (t.type == 25) {
                    t.up = o->m_slopeUphill;
                    t.slope = o->m_slopeDirection;
                    t.hazard = o->m_slopeIsHazard;
                    t.angle = static_cast<float>(std::atan(static_cast<double>(t.box.h / t.box.w)));
                }
                t.known = true;
            }
            static bool gone(GameObject* o) {
                return o->m_isGroupDisabled || o->m_isDisabled;
            }

            int strips() override {
                return static_cast<int>(layer->m_nonEffectObjects.size());
            }
            // GD keeps the level in the same strips.
            std::vector<Thing const*> const& strip(int i) override {
                static std::vector<Thing const*> const none;
                if (i < 0 || i >= strips())
                    return none;
                if (rows.size() < static_cast<size_t>(strips())) {
                    rows.resize(strips());
                }
                auto& row = rows[i];
                if (row.stamp == stamp)
                    return row.things;
                row.stamp = stamp;
                row.things.clear();
                rowsNow.push_back(i);
                auto* column = layer->m_nonEffectObjects[i];
                auto* sizes = static_cast<size_t>(i) < layer->m_nonEffectObjectsSizes.size()
                                  ? layer->m_nonEffectObjectsSizes[i]
                                  : nullptr;
                if (!column || !sizes)
                    return row.things;
                for (size_t y = 0; y < column->size() && y < sizes->size(); y++) {
                    auto* bucket = (*column)[y];
                    for (int k = 0;
                         bucket && k < (*sizes)[y] && k < static_cast<int>(bucket->size());
                         k++) {
                        auto* o = (*bucket)[k];
                        if (!o || o->m_uniqueID < 0 ||
                            static_cast<size_t>(o->m_uniqueID) >= byId.size() ||
                            byId[o->m_uniqueID] < 0)
                            continue;
                        Thing& t = things[byId[o->m_uniqueID]];
                        if (t.grouped || !t.known)
                            read(t);
                        else
                            t.off = gone(o);
                        row.things.push_back(&t);
                    }
                }
                return row.things;
            }
            // From here on the level is read again: things have moved, or been switched
            // on or off.
            void look() {
                stamp++;
                rowsNow.clear();
            }
            // Something was switched on or off in the middle of a tick.
            void readAgain() {
                for (int i : rowsNow)
                    for (Thing const* t : rows[i].things)
                        const_cast<Thing*>(t)->off = gone(static_cast<GameObject*>(t->object));
            }

            template <class F> std::vector<Thing const*> in(Rect const& r, F ok) {
                std::vector<Thing const*> v;
                int const from = std::max(static_cast<int>(r.x / 100.f), 0),
                          to = std::max(static_cast<int>((r.w + r.x) / 100.f), 0);
                for (int i = std::max(from - 1, 0); i <= to + 1; i++)
                    for (Thing const* t : strip(i))
                        if (!t->off && ok(*t) && (t->radius > 0 || r.hits(t->box)))
                            v.push_back(t);
                return v;
            }
            std::vector<Thing const*> solidsIn(Rect const& r) override {
                return in(r, [](Thing const& t) {
                    return t.type == 0 || t.type == 25 || t.type == 21;
                });
            }
            std::vector<Thing const*> spikesIn(Rect const& r) override {
                Turned const q = Turned::of({r.x + r.w * 0.5f, r.y + r.h * 0.5f}, r.w, r.h, 0);
                return in(r, [&](Thing const& t) {
                    return t.type == 2 &&
                           (t.radius > 0 ? inCircle(r, t, true) : !t.turned || t.shape.hits(q));
                });
            }

            // --- The players ---

            PlayerObject* player(Body const& b) const {
                return b.second ? layer->m_player2 : layer->m_player1;
            }
            Body* other(Body const& b) override {
                return now.both ? &now.body[b.second ? 0 : 1] : nullptr;
            }
            Body* partner(Body const& b) override {
                return now.both || twoPlayers() ? &now.body[b.second ? 0 : 1] : nullptr;
            }
            bool twoPlayers() override {
                return layer->m_levelSettings && layer->m_levelSettings->m_twoPlayerMode;
            }

            void take(Body& b, PlayerObject* p, bool second) {
                b = Body{};
                b.second = second;
                b.slopeId = -1;
                b.down = p->m_isUpsideDown;
                if (Mode const m = modeOf(p); m != Mode::Cube)
                    setMode(b, m);
                setSize(b, p->m_vehicleSize != 1);
                setSpeed(b, p->m_playerSpeed);
                auto const at = p->getPosition();
                b.move(at.x, at.y);
                b.last = b.begunAt = b.at;
                b.rot = p->getRotation();
                b.roll.on = b.flick.on = false; // no turn is running yet
                b.ySpeed = p->m_yVelocity;
                b.holding = p->m_jumpBuffered;
                b.ground = p->m_isOnGround;
                b.sliding = p->m_touchingGround;
                b.rising = p->m_isRising;
                b.dead = p->m_isDead;
                b.locked = p->m_isLocked;
                b.modeTime = 0;
                b.flipTime = 0;
            }

            // Writes a body over its player; GD's own functions make the changes that show.
            void show(Body const& b) {
                auto* p = player(b);
                if (Mode const m = b.mode(); modeOf(p) != m)
                    showMode(p, m);
                if (p->m_isUpsideDown != b.down)
                    p->flipGravity(b.down, true);
                if (std::fabs(p->m_vehicleSize - b.size) > 0.001f)
                    p->togglePlayerScale(b.size != 1, false);
                if (p->m_playerSpeed != b.speed)
                    p->updateTimeMod(b.speed, false);
                if (p->m_isDashing && !b.dashing)
                    p->stopDashing();
                place(b);
                p->m_jumpBuffered = b.holding;
                p->m_stateRingJump = b.justHeld;
                p->m_yVelocity = b.ySpeed;
                p->m_isOnGround = b.ground;
                p->m_touchingGround = b.sliding;
                p->m_isRising = b.rising;
                p->m_isOnSlope = b.onSlope;
                p->m_wasOnSlope = b.wasOnSlope;
                p->m_isAccelerating = b.accelerating;
            }
            std::string list() {
                std::string out;
                for (int i = 0; i < strips(); i++)
                    for (Thing const* t : strip(i))
                        out += fmt::format("{} {} {} {} | {:.9g} {:.9g} | {:.9g} {:.9g} | {:.9g} "
                                           "{:.9g} | {:.9g} {:.9g} {:.9g} {:.9g} | {} {} {:.9g} {} "
                                           "| {:.9g} {:.9g} {:.9g} | {} {} {} {} {} {:.9g}\n",
                                           i,
                                           t->uid,
                                           t->id,
                                           t->type,
                                           t->at.x,
                                           t->at.y,
                                           t->real.x,
                                           t->real.y,
                                           t->last.x,
                                           t->last.y,
                                           t->box.x,
                                           t->box.y,
                                           t->box.w,
                                           t->box.h,
                                           int(t->up),
                                           t->slope,
                                           t->angle,
                                           int(t->hazard),
                                           t->radius,
                                           t->rot,
                                           t->scale,
                                           int(t->turned),
                                           int(t->off),
                                           int(t->many),
                                           int(t->touch),
                                           int(t->facesDown),
                                           t->lift);
                return out;
            }
            // What anything but these rules did to the player since they wrote it:
            // buttons let go of at a restart, a mod that moves it, a step back.
            void heed(Body& b) {
                auto* p = player(b);
                if (p->m_jumpBuffered != b.holding) {
                    b.holding = p->m_jumpBuffered;
                    if (!b.holding)
                        b.justHeld = false;
                }
                if (auto const at = p->getPosition(); at.x != b.at.x || at.y != b.at.y) {
                    note("moved", b);
                    b.move(at.x, at.y);
                }
                if (p->m_yVelocity != b.ySpeed) {
                    note("speed", b);
                    b.ySpeed = p->m_yVelocity;
                }
                if (p->m_isUpsideDown != b.down) {
                    note("gravity", b);
                    legacy::flipGravity(b, p->m_isUpsideDown);
                }
            }
            void note(char const* what, Body const& b) {
                if (notes++ < 8)
                    log::info("[GucciBot] 2.1 physics: {} changed from outside at step {} (player "
                              "{}: y {} speed {} -> y {} speed {})",
                              what,
                              now.steps,
                              b.second ? 2 : 1,
                              b.at.y,
                              b.ySpeed,
                              player(b)->getPosition().y,
                              player(b)->m_yVelocity);
            }
            int notes = 0;
            void place(Body const& b) {
                auto* p = player(b);
                if (auto const at = p->getPosition(); at.x != b.at.x || at.y != b.at.y)
                    p->setPosition({b.at.x, b.at.y});
            }

            // --- What happens on the way ---

            float lowLine() override {
                return now.lines.low;
            }
            float highLine() override {
                return now.lines.high;
            }
            float lowEdge() override {
                return now.lines.lowEdge();
            }
            float highEdge() override {
                return now.lines.highEdge();
            }

            static bool once(Thing const& t) {
                return !t.many;
            }
            bool used(Body const& b, Thing const& t) override {
                return static_cast<GameObject*>(t.object)->hasBeenActivatedByPlayer(player(b));
            }
            void mark(Body const& b, Thing const& t) {
                auto* o = static_cast<GameObject*>(t.object);
                auto* p = player(b);
                if (once(t) && !o->hasBeenActivatedByPlayer(p))
                    o->activatedByPlayer(p);
            }
            // The rules have decided already, so GD's own checks have to say yes.
            static void ring(PlayerObject* p, GameObject* o) {
                p->m_jumpBuffered = p->m_statePreJump = true;
                // Used by the click itself, GD's own pushButton hasn't set this yet.
                p->m_stateJumpBuffered = 1;
                p->m_usedRings.erase(o->m_uniqueID);
                p->m_isDashing = p->m_touchedRing = p->m_touchedCustomRing =
                    p->m_touchedGravityPortal = false;
                p->ringJump(static_cast<RingObject*>(o), true);
            }
            void flip(Body& b, bool down) override {
                bool const was = b.down;
                World::flip(b, down);
                if (was != b.down) {
                    place(b);
                    layer->flipGravity(player(b), down, false);
                }
            }
            void use(Body const& b, Thing const& t) override {
                auto* o = static_cast<GameObject*>(t.object);
                auto* p = player(b);
                place(b);
                switch (t.type) {
                case 8:
                case 9:
                case 10:
                case 34:
                    layer->bumpPlayer(p, static_cast<EffectGameObject*>(o));
                    break;
                case 11:
                case 12:
                case 13:
                case 29:
                case 32:
                case 35:
                case 37:
                case 38:
                    ring(p, o);
                    break;
                case 28:
                    layer->teleportPlayer(static_cast<TeleportPortalObject*>(o), p);
                    now.lines.teleported(b, static_cast<TeleportPortalObject*>(o)->m_teleportEase);
                    break;
                default:
                    o->playShineEffect();
                }
                mark(b, t);
            }
            void trigger(Body& b, Thing const& t) override {
                auto* o = static_cast<GameObject*>(t.object);
                auto* p = player(b);
                if (float const speed = speedOf(t.id); speed > 0) {
                    if (o->hasBeenActivatedByPlayer(layer->m_player1) ||
                        o->hasBeenActivatedByPlayer(layer->m_player2))
                        return;
                    now.pending = speed; // once for both icons, from the next step on
                    o->playShineEffect();
                    o->activatedByPlayer(p);
                    return;
                }
                if (once(t) && used(b, t))
                    return;
                place(b);
                switch (t.type) {
                case 36:
                    ring(p, o);
                    break;
                case 20:
                    layer->playerTouchedTrigger(p, static_cast<EffectGameObject*>(o));
                    break;
                default:
                    layer->pickupItem(static_cast<EffectGameObject*>(o));
                }
                if (t.type != 20)
                    mark(b, t);
                readAgain();
            }
            void breakBlock(Thing const& t) override {
                layer->destroyObject(static_cast<GameObject*>(t.object));
                const_cast<Thing&>(t).off = true;
            }
            void die(Body& b, int why) override {
                auto* p = player(b);
                b.why = why;
                place(b);
                layer->destroyPlayer(p, nullptr);
                b.dead = p->m_isDead;
                if (b.dead)
                    log::info("[GucciBot] 2.1 physics: player {} died at step {}, x {:.3f} y "
                              "{:.3f} (reason {})",
                              b.second ? 2 : 1,
                              now.steps,
                              b.at.x,
                              b.at.y,
                              why);
            }
            Thing const* lines(Body& b, Thing const& t) override {
                Thing const* counts = now.lines.touch(t, other(b));
                place(b);
                layer->playerWillSwitchMode(player(b), static_cast<GameObject*>(t.object));
                return counts;
            }
            Point drawn(Thing const& t) override {
                return drawnAt(t, now.lines, entries);
            }
            // The view turns over the way GD does it itself.
            void mirror(Body& b, Thing const& t, bool on) override {
                now.lines.mirror(on);
                if (used(b, t))
                    return;
                auto* o = static_cast<GameObject*>(t.object);
                place(b);
                layer->toggleFlipped(on, o->m_hasNoEffects);
                o->playShineEffect();
                mark(b, t);
            }
            void dual(Body& b, Thing const& t, bool on) override {
                if (on == now.both)
                    return;
                Body &one = now.body[0], &two = now.body[1];
                now.both = one.paired = two.paired = on;
                now.lines.pair = on ? &t : nullptr;
                if (on) {
                    now.lines.last = &t;
                    second(two, one);
                    if (twoPlayers())
                        release(two);
                    now.lines.set(t.type, other(b));
                } else {
                    if (&b == &two)
                        copy(one, two);
                    now.lines.set(typeOf(one.mode()), nullptr);
                }
                place(b);
                auto* o = static_cast<GameObject*>(t.object);
                layer->toggleDualMode(o, on, player(b), false);
                o->playShineEffect();
            }

            // --- A tick ---

            // Four steps make one of the old game's frames.
            void begin() {
                if (now.begun)
                    return;
                now.begun = true;
                if (now.steps % 4) {
                    speedUp();
                    return;
                }
                if (now.steps == 0)
                    return;
                endFrame(now.body[0], frame() * 60.f);
                if (now.both)
                    endFrame(now.body[1], frame() * 60.f);
                if (now.both && !twoPlayers())
                    bounce(now.body[0], now.body[1]);
                now.lines.end(now.body[0], now.both, frame());
                // The old game's clock ran on from one attempt to the next, so how long
                // a level had been open changed the last digits of a slope's launch.
                // Here every attempt starts at 0 and comes out the same.
                now.clock = now.steps == 4 && firstClock > 0 ? firstClock : now.clock + frame();
                now.body[0].time = now.body[1].time = now.clock;
            }
            void speedUp() {
                if (now.pending == 0)
                    return;
                setSpeed(now.body[0], now.pending);
                setSpeed(now.body[1], now.pending);
                now.pending = 0;
            }
            double tps() const {
                double const t = GucciEngine::get()->updater.m_tps;
                return t > 1 ? t : 240.0;
            }
            // Below 240 a tick is several steps, so they never get longer than the old game's.
            int perTick() const {
                return tps() < 239.0 ? std::max(1, static_cast<int>(std::lround(240.0 / tps())))
                                     : 1;
            }
            float frame() const {
                return static_cast<float>(4.0 / (tps() * perTick()));
            }

            void tick() {
                float const dt = frame() * 60.f / 4.f;
                for (int k = 0, n = perTick(); k < n; k++) {
                    begin();
                    Body &one = now.body[0], &two = now.body[1];
                    if (one.dead || (now.both && two.dead))
                        return;
                    if (now.steps % 4 == 0) {
                        legacy::frame(one);
                        legacy::frame(two);
                        now.lines.begin(frame());
                        beginFrame(one, frame());
                        beginFrame(two, frame());
                        speedUp();
                    }
                    look();
                    bool const pair = now.both;
                    if (!one.dead) {
                        step(one, dt, *this);
                        if (!one.dead)
                            collide(one, dt, *this);
                    }
                    if (pair && now.both && !one.dead) {
                        step(two, dt, *this);
                        if (!two.dead)
                            collide(two, dt, *this);
                    }
                    now.steps++;
                    now.begun = false;
                }
                show(now.body[0]);
                if (now.both)
                    show(now.body[1]);
            }

            void start(PlayLayer* pl, bool midway = false) {
                if (pl != layer)
                    open(pl);
                now = State{};
                now.level = opened;
                look();
                take(now.body[0], pl->m_player1, false);
                take(now.body[1], pl->m_player2, true);
                now.both = pl->m_gameState.m_isDualMode;
                now.body[0].paired = now.body[1].paired = now.both;
                // The floor and the ceiling of the mode it starts in, already in their place.
                auto const window = CCDirector::get()->getWinSize();
                now.lines.screen = screenHeight > 0 ? screenHeight : window.height;
                now.lines.wide = screenHeight > 0 ? screenHeight * 4.f / 3.f : window.width;
                Body& one = now.body[0];
                bool const between = now.both || one.flying() || one.ball || one.spider;
                Thing const* from = nullptr;
                if (midway && between) // halfway between GD's own floor and ceiling (the half: never just below it)
                    from = startFrom({0, (pl->getMinPortalY() + pl->getMaxPortalY()) * 0.5f + 0.5f});
                else if (auto* o = pl->m_startPosObject; o && !midway)
                    from = startFrom({o->getPositionX(), o->getPositionY()});
                if (from) {
                    now.lines.last = from;
                    if (now.both)
                        now.lines.pair = from;
                }
                if (between)
                    now.lines.set(typeOf(one.mode()), now.both ? &now.body[1] : nullptr);
                if (now.both || now.lines.last || now.lines.in)
                    now.lines.settle(one, now.both);
            }

        private:
            struct Row {
                uint64_t stamp = 0;
                std::vector<Thing const*> things;
            };
            std::vector<Thing> things;
            std::vector<GameObject*> objects;
            std::vector<Entry> entries;
            std::vector<int> byId;
            std::vector<Row> rows;
            std::vector<int> rowsNow;
            uint64_t stamp = 1;
            std::list<Thing> starts; // where attempts began, for `last` (saved states point there too)
            Thing const* startFrom(Point at) {
                for (Thing const& t : starts)
                    if (t.at.x == at.x && t.at.y == at.y)
                        return &t;
                Thing& t = starts.emplace_back();
                t.real = t.at = at;
                return &t;
            }
        };

        bool s_on = false, s_byMacro = false;
        Game s_game;

        Body* bodyOf(PlayerObject* p) {
            if (!s_on || !p || !s_game.layer || s_game.layer != PlayLayer::get())
                return nullptr;
            return p == s_game.layer->m_player1   ? &s_game.now.body[0]
                   : p == s_game.layer->m_player2 ? &s_game.now.body[1]
                                                  : nullptr;
        }

    } // namespace

    bool possible() {
        return true;
    }
    bool on() {
        return s_on;
    }
    static void turn(bool on) {
        if (on == s_on)
            return;
        s_on = on;
        if (auto* pl = PlayLayer::get(); on && pl)
            startOver(pl, GucciEngine::get()->updater.getFrame() > 0);
        if (!on)
            levelClosed();
    }
    void forMacro(bool needed) {
        if (needed == s_on || (!needed && !s_byMacro))
            return;
        turn(needed); // the player's own hitbox waits: a macro that plays goes by its own
        s_byMacro = needed;
    }
    void setOn(bool on) {
        s_byMacro = false;
        if (on) { // these have boxes of their own
            playerbox::setSizeOn(false);
            playerbox::setHoldOn(false);
        }
        turn(on);
    }
    bool moves(PlayerObject* player) {
        return bodyOf(player) != nullptr;
    }
    std::string list() {
        return s_game.layer ? s_game.list() : std::string();
    }
    void setFirstClock(float clock) {
        s_game.firstClock = clock;
    }
    void setScreen(float height) {
        s_game.screenHeight = height;
    }

    static std::shared_ptr<State const> s_wentBack;
    void levelClosed() {
        s_game.layer = nullptr;
        s_wentBack.reset();
    }
    void startOver(PlayLayer* layer, bool midway) {
        // Not while the level still loads: only a part of it is there, and the
        // first attempt comes here again.
        if (!s_on || !layer || !layer->m_player1 || !layer->m_player2 || layer->m_isPlatformer ||
            layer->m_loadingProgress < 1.0f) {
            levelClosed();
            return;
        }
        s_game.start(layer, midway);
    }

    void update(PlayerObject* player, std::function<void()> const& draw) {
        Body* b = bodyOf(player);
        if (b && !b->second) {
            s_game.heed(*b);
            if (s_game.now.both)
                s_game.heed(s_game.now.body[1]);
        }
        draw();
        if (b = bodyOf(player); b) {
            if (!b->second)
                s_game.tick();
            else
                show(player);
        }
    }
    void click(PlayerObject* player, bool down) {
        Body* b = bodyOf(player);
        if (!b || b->dead)
            return;
        s_game.heed(*b);
        s_game.look();
        s_game.begin();
        if (down)
            press(*b, s_game);
        else
            release(*b);
    }
    void show(PlayerObject* player) {
        if (!bodyOf(player))
            return;
        s_game.show(s_game.now.body[0]); // GD's own click can turn the other icon too
        if (s_game.now.both)
            s_game.show(s_game.now.body[1]);
    }

    std::shared_ptr<State const> keep() {
        return s_on && s_game.layer ? std::make_shared<State const>(s_game.now) : nullptr;
    }
    void goBackAgain() {
        goBackTo(s_wentBack);
    }
    void goBackTo(std::shared_ptr<State const> const& state) {
        s_wentBack = state;
        if (!s_on)
            return;
        if (!s_game.layer) { // the bot was off for a while
            startOver(PlayLayer::get(), true);
            return;
        }
        // Saved while this was off, or before the level was read again.
        if (!state || state->level != s_game.opened) {
            s_game.start(s_game.layer, true);
            return;
        }
        s_game.now = *state;
        s_game.show(s_game.now.body[0]);
        if (s_game.now.both)
            s_game.show(s_game.now.body[1]);
    }

} // namespace gucci::legacy

#else

namespace gucci::legacy {
    struct State {};
    bool possible() {
        return false;
    }
    bool on() {
        return false;
    }
    void setOn(bool) {}
    void forMacro(bool) {}
    bool moves(PlayerObject*) {
        return false;
    }
    std::string list() {
        return {};
    }
    void setFirstClock(float) {}
    void setScreen(float) {}
    void levelClosed() {}
    void startOver(PlayLayer*, bool) {}
    void update(PlayerObject*, std::function<void()> const& draw) {
        draw();
    }
    void click(PlayerObject*, bool) {}
    void show(PlayerObject*) {}
    std::shared_ptr<State const> keep() {
        return nullptr;
    }
    void goBackTo(std::shared_ptr<State const> const&) {}
    void goBackAgain() {}
} // namespace gucci::legacy

#endif
