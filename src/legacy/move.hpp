// How a player moves under older rules: our own code, checked step by step against what it stands
// for. It works on a plain body and plain things, so the same code runs in the game, in the copies
// the previews and the Pathfinder make, and in the offline test.
#pragma once
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <vector>

namespace gucci::legacy {

    struct Rect {
        float x = 0, y = 0, w = 0, h = 0;
        float minX() const {
            return x;
        }
        float maxX() const {
            return x + w;
        }
        float minY() const {
            return y;
        }
        float maxY() const {
            return y + h;
        }
        bool zero() const {
            return x == 0 && y == 0 && w == 0 && h == 0;
        }
        bool hits(Rect const& o) const {
            return !(maxX() < o.minX() || o.maxX() < minX() || maxY() < o.minY() ||
                     o.maxY() < minY());
        }
    };
    struct Point {
        float x = 0, y = 0;
        bool operator==(Point const& o) const {
            return x == o.x && y == o.y;
        }
    };

    // A turned box: its corners, its two sides as directions, and where it starts along each.
    struct Turned {
        Point corner[4], side[2];
        double from[2] = {0, 0};
        static Turned of(Point center, float w, float h, float angle);
        bool past(Turned const& o)
            const; // seen along its own two sides, is there a gap to the other one?
        bool hits(Turned const& o) const {
            return !past(o) && !o.past(*this);
        }
    };
    enum class Mode { Cube, Ship, Bird, Ball, Dart, Robot, Spider };

    // What the movement code needs to know about an object. The types are the game's own numbers (0
    // a block, 2 a spike, 25 a slope, ...).
    struct Thing {
        int uid = 0, type = 0;
        Rect box;
        Point at, real, last; // where it's drawn, where it is, where it was before this step
        bool up = false, side = false, hazard = false;
        int slope = 0;
        float angle = 0;
        int id = 0;
        float rot = 0, radius = 0, scale = 1,
              lift = 0; // radius: a round one; lift: how far up a teleport's exit is
        bool off = false, grouped = false, many = false, facesDown = false, touch = false,
             turned = false, stays = false; // off: switched off right now; many: works more than
                                            // once; stays: it doesn't slide in and out
        Turned shape;                       // its box when it's turned (only with `turned`)
        void* object = nullptr;
        // a slope whose solid side faces down
        bool ceiling() const {
            return slope == 1 || slope == 3 || slope == 5 || slope == 6;
        }
        bool moved() const {
            return !(real == last);
        }
        Rect scaled(float sx, float sy) const {
            if (side)
                std::swap(sx, sy);
            float const w = box.w * sx, h = box.h * sy, cx = box.x + box.w * 0.5f,
                        cy = box.y + box.h * 0.5f;
            return {cx - w * 0.5f, cy - h * 0.5f, w, h};
        }
        // the height of its slanted side at px, also past its ends; a deadly one counts from 4
        // units further out
        float surface(float px) const {
            float const rise = box.h / box.w;
            float y;
            if (box.minX() >= px) {
                float const d = box.minX() - px;
                y = up ? box.minY() - d * rise : d * rise + box.maxY();
            } else {
                float const d = px - box.maxX();
                y = up ? d * rise + box.maxY() : box.minY() - d * rise;
            }
            return !hazard ? y : ceiling() ? y - 4.f : y + 4.f;
        }
        float surface(Rect const& r) const {
            return surface(up != ceiling() ? r.minX() : r.maxX());
        }
        bool known = false; // read from the game already (the caller's business)
    };

    // A turn that runs by itself, moved on once a frame before anything else: a cube's half turn, a
    // ball rolling, a ball's quick turn after an orb.
    struct Turn {
        bool on = false, first = false, again = false;
        float time = 0, elapsed = 0, from = 0, angle = 0, ease = 0;
        void begin(float now, float seconds, float by, bool forever, float power = 0) {
            *this = {true, true, forever, seconds, 0, now, by, power};
        }
        float step(float now, float seconds); // -> how it's turned now
    };

    struct Body {
        Point at, last;  // where it is, where it was before this step
        float side = 30; // of its square: 30, the spider's 27, the wave's 10
        mutable float width = 30;
        mutable bool stale =
            true; // how wide its box is: measured again only after it has moved or turned
        double ySpeed = 0, xSpeed = 5.77000189, jump = 11.1800318, gravity = 0.958199024, time = 0;
        float speed = 0.9f, size = 1;
        bool ship = false, bird = false, ball = false, dart = false, robot = false, spider = false,
             down = false, dead = false, dashing = false,
             locked = false; // down: gravity is turned around
        bool ground = false, sliding = false, rising = false, holding = false, justHeld = false,
             canRobotJump = false;
        bool onSlope = false, wasOnSlope = false, accelerating = false;
        float robotTimer = 0, dashSlope = 0, dy = 0;
        // the slope it's on
        float slopeSpeed = 0, slopeAngle = 0, slopeRise = 0, slopeY = 0, slopeDrop = 0;
        double slopeSince = 0;
        bool slopeCapped = false, slopeFloored = false, slopeCeiling = false, slopeDown = false,
             slopeSeen = false;
        int slopeId = 0;
        // objects: by number, what they are is the caller's business (0 = none)
        Thing const* slopeStood = nullptr;
        Thing const* slopeNear = nullptr;
        Thing const* slopeOn = nullptr;
        Thing const* stood = nullptr;
        Thing const* stood2 = nullptr;
        Thing const* snapped = nullptr;
        float push = 0, lastPush = 0;
        bool pushing = false;
        float stoodY = 0, portalY = 0; // how high it last stood or jumped (or the portal that
                                       // turned it over): the camera goes by it
        double snapGap = 0, flipTime = 0, spiderTime = 0;
        float modeTime = 0;
        float ceilY = 0, floorY = 0;
        int floorId = 0, ceilId = 0;
        std::vector<int> floors, ceils;
        int c9c8 = 0, c9d0 = 0, waveSlides = 0, headHits = 0;
        int why = 0;
        bool ringSince = false;        // an orb was used since the last press
        float rot = 0, groundBox = 30; // how it's turned, and the box it stands on the ground with
        Point begunAt{}; // where it was when the frame began: a ship points along that way
        Turn roll, flick, whirl;
        float inner = 0, dashAngle = 0;
        bool slopeRoll = false; // whirl: the icon's picture spins inside a dash (inner), and the
                                // player goes on from there
        bool second = false, paired = false, holding2 = false, justHeld2 = false, usedOrb = false,
             usedCustom = false;
        std::vector<Thing const*>
            rings; // what was held at the end of the last step; orbs it touches

        bool flying() const {
            return ship || bird || dart;
        }
        bool cubeLike() const {
            return !ship && !bird && !ball && !dart && !robot && !spider;
        }
        float sign() const {
            return down ? -1.f : 1.f;
        }
        void move(float x, float y) {
            at = {x, y};
            stale = true;
        }
        void turn(float r) {
            if (rot != r) {
                rot = r;
                stale = true;
            }
        }
        Rect box() const {
            if (stale) {
                width = side * size;
                stale = false;
            }
            float const w = width;
            return {at.x - w * 0.5f, at.y - w * 0.5f, w, w};
        }
        // what a block crushes: as big for a small player as for a big one
        Turned turned() const {
            float const w = side * size;
            return Turned::of(at, w, w, -rot * 0.0174532924f);
        }
        Mode mode() const {
            return ship     ? Mode::Ship
                   : bird   ? Mode::Bird
                   : ball   ? Mode::Ball
                   : dart   ? Mode::Dart
                   : robot  ? Mode::Robot
                   : spider ? Mode::Spider
                            : Mode::Cube;
        }
        Rect core() const {
            float const w = side * 0.300000012f;
            return {at.x - w * 0.5f, at.y - w * 0.5f, w, w};
        }
        bool falling() const {
            return down ? ySpeed > gravity * 2
                        : static_cast<double>(static_cast<float>(paired ? -gravity : gravity) *
                                              2.f) > ySpeed;
        } // alone, one on the ground counts as falling too
    };

    // What the movement code asks of the world around it.
    struct World {
        virtual void die(Body& b, int why = 0) {
            b.dead = true;
            b.why = why;
        }
        virtual void breakBlock(Thing const&) {}
        virtual void flip(Body& b, bool down);
        // the lowest and the highest line a flying player may reach
        virtual float lowLine() {
            return 90;
        }
        virtual float highLine() {
            return 390;
        }
        // the edges of the ground and the ceiling as they're drawn: how far a spider looks
        virtual float lowEdge() {
            return lowLine();
        }
        virtual float highEdge() {
            return highLine();
        }
        // where a thing is drawn: what leaves the screen slides away, and a block that did isn't
        // snapped to
        virtual Point drawn(Thing const& t) {
            return t.at;
        }
        // what a rect touches: blocks, slopes and blocks that break, or what kills
        virtual std::vector<Thing const*> solidsIn(Rect const&) {
            return {};
        }
        virtual std::vector<Thing const*> spikesIn(Rect const&) {
            return {};
        }
        // the level in strips of 100 units, each in the order the game holds them
        virtual int strips() {
            return 0;
        }
        virtual std::vector<Thing const*> const& strip(int) {
            static std::vector<Thing const*> const none;
            return none;
        }
        // what works once per player
        virtual bool used(Body const&, Thing const&) {
            return false;
        }
        virtual void use(Body const&, Thing const&) {}
        // two icons: the other one, if there are two right now
        virtual Body* other(Body const&) {
            return nullptr;
        }
        virtual Body* partner(Body const& b) {
            return other(b);
        } // the same, also while it's hidden in a level for two players
        virtual bool twoPlayers() {
            return false;
        }
        virtual void dual(Body&, Thing const&, bool) {}
        virtual Thing const* lines(Body&, Thing const& t) {
            return &t;
        } // a mode portal moves the level's floor and ceiling lines; answers the portal that counts
          // for them from now on
        virtual void mirror(Body&, Thing const&, bool) {} // a mirror portal
        virtual void trigger(Body&, Thing const&) {
        } // an object that only starts something: a touch trigger, a coin, a toggle orb
        virtual ~World() = default;
    };

    void step(Body& b, float dt, World& w); // PlayerObject::update: the jump, then the move
    void jump(Body& b, float d, World& w);  // updateJump
    void press(Body& b, World& w);
    void release(Body& b);
    void flipGravity(Body& b, bool down);
    void hitGround(Body& b, bool flying);
    void launch(Body& b, float force); // a pad or an orb
    void boost(Body& b, float v);
    void addFloor(Body& b, float y, int id);
    void addCeil(Body& b, float y, int id);
    void touchSide(Body& b, bool floor, int id);
    bool
    hitBlock(Body& b, Thing const* t, Rect const& part, float dt, World& w); // collidedWithObject
    bool beforeSlope(Body& b, Thing const& t, float dt, World& w);
    void hitSlope(Body& b, Thing const& t, float dt, bool again, World& w);
    void afterCollisions(Body& b, float dt, World& w);
    void snap(Body& b, Thing const* t);
    void spiderJump(Body& b, World& w, bool again = false);
    bool
    inCircle(Rect const& r, Thing const& t, bool sides); // a round object and a box; sides: also
                                                         // when only the middle of a side is inside
    void setMode(Body& b, Mode m);
    void setSize(Body& b, bool mini);
    void setSpeed(Body& b, float speed);
    void orb(Body& b, Thing const& t, World& w);
    void pad(Body& b, Thing const& t, World& w);
    void dash(Body& b, Thing const& t);
    void
    touch(Body& b, Thing const& t, float dt, World& w); // everything that isn't a block or a spike
    void collide(Body& b, float dt, World& w);          // PlayLayer::checkCollisions, all of it
    // The floor and the ceiling for modes that fly, roll or crawl, and for two icons: which portal
    // they hang on, and how far apart they are. A value easing from one place to another; the game
    // moves it on once a frame.
    struct Slide {
        bool on = false, first = false;
        float elapsed = 0, time = 0, rate = 0, from = 0, delta = 0, to = 0, last = 0;
        void begin(float now, float target, float seconds, float power) {
            *this = {true, true, 0, seconds, power, now, target - now, target, now};
        }
        void step(float& value, float seconds, bool tween);
    };
    struct Lines {
        float low = 90, high = 0;
        Thing const *last = nullptr,
                    *pair = nullptr; // the last portal, and the one that made it two
        Thing const* touch(Thing const& t, Body const* other) {
            last = &t;
            set(t.type, other);
            if (t.type != 6 && pair)
                last = pair;
            return last;
        } // with two icons the portal that made them two counts
        void set(int type, Body const* other); // for the mode of that portal's type; other = the
                                               // other icon while there are two
        // Where they're drawn. They slide there, and the camera with them; a spider's jump and two
        // icons go by what's drawn.
        float camera = 0, floor = 1, ceiling = 91, center = 0, heldAt = 0, floorTo = 0;
        bool in = false, held = false, floorSlides = false;
        Slide look, floorSlide, ceilingSlide;
        float lowEdge() const {
            return kGround + floor + camera - 1.f;
        }
        float highEdge() const {
            return camera + screen - (kGround - ceiling) + 1.f;
        }
        void begin(float seconds); // a frame begins: what slides moves on
        void end(Body const& first, bool two, float seconds); // and ends: the camera follows
        void
        settle(Body const& first,
               bool two); // everything at its place at once: an attempt that begins in the middle
        void teleported(Body const& b,
                        bool eases); // the camera follows slowly, or jumps when it's far
        float slow = 0;
        bool jumps = false;
        float screen = 320; // how high the screen is: 320 unless the window is narrower than 3:2
        float wide = 0;     // how wide it is; 0: things are always drawn where they are
        struct {
            float left = 0, camera = 0, turn = 0;
            bool back = false;
        } drawn; // how the last frame was drawn
        // A mirror portal turns the level over in half a second, and what's drawn moves with it.
        float turn = 0;
        bool mirrored = false;
        Slide turning;
        void mirror(bool on);
        static constexpr float kGround = 90;
    };
    struct Entry {
        float x = 0;
        int way = 1;
    };                   // from there on, things come and go this way
    int entryOf(int id); // the way an enter effect trigger sets, or 0
    Point drawnAt(Thing const& t, Lines const& l, std::vector<Entry> const& entries);
    int typeOf(Mode m);
    void beginFrame(Body& b, float seconds); // a frame begins: the turns move on
    void endFrame(Body& b, float dt); // and ends: it eases toward flat, its slope or its flight
                                      // (dt: 1 at 60 frames a second)
    void second(Body& b, Body const& first); // the second icon appears next to the first
    void
    copy(Body& b,
         Body const& a); // the first icon goes on as the second one, when that one ended the dual
    void bounce(Body& a,
                Body& b); // once a frame: two balls that fall the same way push each other off
    inline void frame(Body& b) {
        b.floors.clear();
        b.ceils.clear();
        b.floorId = b.ceilId = 0;
        b.rings.clear();
    } // once a frame, after the clicks
} // namespace gucci::legacy
