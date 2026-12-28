#include "move.hpp"
#include <map>

namespace gucci::legacy {
    namespace {
        constexpr double kTenth = 0.10000000149011612; // the game's 0.1f, seen as a double
        constexpr double kFifth = 0.20000000298023224;
        float cosOf(float a) {
            return static_cast<float>(std::cos(static_cast<double>(a)));
        }
        float half_(float v) {
            return v * 0.5f;
        }
        float least(float a, float b) {
            return a > b ? b : a;
        }
        // the limit wins unless the value is truly past it, the way the game writes it
        double notAbove(double v, double lim) {
            return lim > v ? v : lim;
        }
        double notBelow(double v, double lim) {
            return v > lim ? v : lim;
        }
        // how much of a slope's speed counts right after landing on it
        double settle(Body const& b) {
            double t = b.time - b.slopeSince;
            if (!(kTenth > t))
                return 1.0;
            t *= 10.0;
            return 0.4000000059604645 > t ? 0.4000000059604645 : t;
        }
    } // namespace

    // turning one icon around turns the other the opposite way, as long as they play the same mode
    void World::flip(Body& b, bool down) {
        if (b.down == down)
            return;
        flipGravity(b, down);
        if (Body* o = other(b); o && !twoPlayers() && o->ship == b.ship && o->ball == b.ball &&
                                o->bird == b.bird && o->spider == b.spider && o->robot == b.robot)
            flipGravity(*o, !down);
    }

    Turned Turned::of(Point c, float w, float h, float a) {
        Turned t;
        float const s = static_cast<float>(std::sin(static_cast<double>(a))),
                    k = static_cast<float>(std::cos(static_cast<double>(a)));
        float const hw = w * 0.5f, hh = h * 0.5f;
        Point const x{k * hw, s * hw}, y{-s * hh, k * hh};
        t.corner[0] = {c.x - x.x - y.x, c.y - x.y - y.y};
        t.corner[1] = {c.x + x.x - y.x, c.y + x.y - y.y};
        t.corner[2] = {c.x + x.x + y.x, c.y + x.y + y.y};
        t.corner[3] = {c.x - x.x + y.x, c.y - x.y + y.y};
        for (int i = 0; i < 2; i++) {
            Point d{t.corner[i ? 3 : 1].x - t.corner[0].x, t.corner[i ? 3 : 1].y - t.corner[0].y};
            float const q = 1.f / (d.x * d.x + d.y * d.y);
            d = {d.x * q, d.y * q};
            t.side[i] = d;
            t.from[i] = static_cast<double>(d.x * t.corner[0].x + d.y * t.corner[0].y);
        }
        return t;
    }
    // its middle in the box, or a corner of the box in the circle
    bool inCircle(Rect const& p, Thing const& t, bool sides) {
        float const r = t.scale == 1 ? t.radius : t.scale * t.radius;
        Point const c = t.real;
        auto const far_ = [&](Point q) {
            float const dx = q.x - c.x, dy = q.y - c.y;
            return std::sqrt(dx * dx + dy * dy);
        };
        if (c.x >= p.minX() && p.maxX() >= c.x && c.y >= p.minY() && p.maxY() >= c.y)
            return true;
        for (Point const q : {Point{p.maxX(), p.maxY()},
                              Point{p.maxX(), p.minY()},
                              Point{p.minX(), p.minY()},
                              Point{p.minX(), p.maxY()}})
            if (r > far_(q))
                return true;
        return sides && r > far_({std::min(std::max(c.x, p.minX()), p.maxX()),
                                  std::min(std::max(c.y, p.minY()), p.maxY())});
    }
    bool Turned::past(Turned const& o) const {
        for (int i = 0; i < 2; i++) {
            double lo = 0, hi = 0;
            for (int k = 0; k < 4; k++) {
                double const v =
                    static_cast<double>(o.corner[k].x * side[i].x + o.corner[k].y * side[i].y);
                if (!k)
                    lo = hi = v;
                else if (lo > v)
                    lo = v;
                else if (v > hi)
                    hi = v;
            }
            if (lo > from[i] + 1.0 || from[i] > hi)
                return true;
        }
        return false;
    }

    // --- how it turns ---
    float Turn::step(float now, float seconds) {
        auto const go = [&](float dt) {
            if (first) {
                first = false;
                elapsed = 0;
            } else
                elapsed += dt;
            float k = elapsed / std::max(time, FLT_EPSILON);
            k = std::max(0.f, std::min(1.f, k));
            if (ease != 0)
                k = static_cast<float>(
                    std::pow(static_cast<double>(k), static_cast<double>(1 / ease)));
            return from + angle * k;
        };
        now = go(seconds);
        if (elapsed >= time) {
            if (!again)
                on = false;
            else {
                float const left = elapsed - time;
                from = now;
                first = true;
                go(0);
                now = go(left);
            }
        }
        return now;
    }
    namespace {
        constexpr float kToRad = 0.0174532924f, kToDeg = 57.2957802f;
        float sin_(float v) {
            return static_cast<float>(std::sin(static_cast<double>(v)));
        }
        float cos_(float v) {
            return static_cast<float>(std::cos(static_cast<double>(v)));
        }
        // from one angle toward another, the short way round
        float toward(float a, float b, float t) {
            a *= 0.5f;
            float const ca = cos_(a), sa = sin_(a);
            b *= 0.5f;
            float cb = cos_(b), sb = sin_(b), near_ = sb * sa + cb * ca;
            if (0 > near_) {
                near_ = -near_;
                sb = -sb;
                cb = -cb;
            }
            float wa = 1.f - t, wb = t;
            if (1.f - near_ > 9.99999975e-05f) {
                float const all = static_cast<float>(std::acos(static_cast<double>(near_))),
                            whole = sin_(all);
                wa = sin_((1.f - t) * all) / whole;
                wb = sin_(all * t) / whole;
            }
            float const y = sa * wa + wb * sb, x = wb * cb + wa * ca;
            return static_cast<float>(std::atan2(static_cast<double>(y), static_cast<double>(x))) *
                   2.f;
        }
        // of the four quarter turns from this angle, the one closest to how it's turned
        float nearest(Body const& b, float to) {
            if (b.flying() || b.robot || b.spider || b.dashing)
                return to;
            float const now = static_cast<float>(static_cast<int>(b.rot) % 360);
            float was = to;
            if (to > now)
                do {
                    was = to;
                    to -= 90.f;
                } while (to > now);
            else if (now > to)
                do {
                    was = to;
                    to += 90.f;
                } while (now > to);
            return std::fabs(now - was) > std::fabs(now - to) ? to : was;
        }
        void ease(Body& b, float dt, float to) {
            if (b.dashing)
                return;
            float f = b.speed * 0.174999997f;
            if (b.ship)
                f *= 0.5f;
            else if (!b.bird && !b.dart && !b.ball && b.sliding && !b.onSlope && !b.wasOnSlope)
                f *= 3.f;
            f *= dt;
            b.turn(toward(b.rot * kToRad, to * kToRad, f > dt ? dt : f) * kToDeg);
        }
        float pace(Body const& b) {
            float const v = b.speed;
            return v == 0.699999988f  ? 1.24056375f
                   : v == 1.10000002f ? 0.804243445f
                   : v == 1.29999995f ? 0.665769279f
                   : v == 1.60000002f ? 0.540937483f
                                      : 1.f;
        }
        void still(Body& b) {
            b.roll.on = b.flick.on = b.slopeRoll = false;
        }
        void rolling(Body& b, float by = 1) {
            if (b.dashing)
                return;
            b.slopeRoll = by != 1;
            b.roll.begin(b.rot,
                         (b.size == 1 ? 1.f : 0.800000012f) * 0.200000003f * pace(b),
                         b.sign() * 120.f * by,
                         true);
        }
        void quickTurn(Body& b) {
            if (!b.dashing)
                b.flick.begin(
                    b.rot,
                    static_cast<float>(static_cast<double>(b.size == 1 ? 1.f : 0.800000012f) * 0.8 *
                                       static_cast<double>(pace(b))),
                    b.sign() * -340.f,
                    false,
                    1.20000005f);
        }
        void turnOver(Body& b) {
            if (b.locked || b.dashing)
                return;
            still(b);
            if (b.ball)
                rolling(b);
            else if (!b.flying() && !b.robot && !b.spider)
                b.roll.begin(
                    b.rot, b.size == 1 ? 0.433333337f : 0.333333343f, b.sign() * 180.f, false);
        }
        void afterOrb(Body& b) {
            if (b.ball)
                quickTurn(b);
            else
                turnOver(b);
        }
        // inside a dash it points along it, and only its picture spins
        void dashLook(Body& b) {
            b.inner = 0;
            b.turn(-b.dashAngle);
            b.whirl.on = false;
            if (!b.flying() && !b.robot && !b.spider)
                b.whirl.begin(0, 0.300000012f, 288.f, true);
        }
        void endDash(Body& b) {
            if (!b.dashing)
                return;
            b.dashing = false;
            if (!b.flying() && !b.robot && !b.spider) {
                b.turn(b.inner);
                b.inner = 0;
                b.whirl.on = false;
            }
            if (b.ball)
                rolling(b);
        }
    } // namespace
    void beginFrame(Body& b, float seconds) {
        if (b.roll.on)
            b.turn(b.roll.step(b.rot, seconds));
        if (b.flick.on)
            b.turn(b.flick.step(b.rot, seconds));
        if (b.whirl.on)
            b.inner = b.whirl.step(b.inner, seconds);
        b.begunAt = b.at;
    }
    void endFrame(Body& b, float dt) {
        if (b.locked || b.dashing)
            return;
        if (b.onSlope)
            ease(b, dt, nearest(b, b.slopeAngle * kToDeg));
        else if (b.flying()) {
            float const dy = -(b.at.y - b.begunAt.y), dx = b.at.x - b.begunAt.x;
            if (dx * dx + dy * dy < dt * 1.20000005f)
                return;
            bool const pushed = b.pushing;
            float to = pushed ? 0.f
                              : static_cast<float>(
                                    std::atan2(static_cast<double>(dy), static_cast<double>(dx))),
                  f = 0.150000006f;
            if (b.bird) {
                to *= -0.400000006f;
                f = 0.0700000003f;
                if (-0.0799999982f > to)
                    to = -0.0799999982f;
            } else if (b.dart)
                f = b.size == 1 ? 0.25f : 0.400000006f;
            if (pushed)
                f *= 0.25f;
            f *= dt;
            b.turn(toward(b.rot * kToRad, to, f > dt ? dt : f) * kToDeg);
        } else if (!b.ball && b.sliding && !b.wasOnSlope)
            ease(b, dt, nearest(b, 0));
        else if ((b.robot || b.spider) && !b.wasOnSlope)
            ease(b, dt * 0.5f, 0);
    }

    void flipGravity(Body& b, bool down) {
        if (b.down == down)
            return;
        b.down = down;
        b.ground = false;
        b.stoodY = b.portalY;
        b.flipTime = b.time;
        b.floorY = b.ceilY = 0;
        if (b.wasOnSlope || b.onSlope)
            b.slopeDown = !b.slopeDown;
        b.floors.clear();
        b.ceils.clear();
        b.floorId = b.ceilId = 0;
        b.ySpeed *= 0.5;
        if (b.ball) {
            still(b);
            quickTurn(b);
        }
    }

    void hitGround(Body& b, bool) {
        b.ySpeed = 0;
        b.sliding = b.ground = true;
        b.c9c8 = 2;
        b.stoodY = b.at.y;
        if (b.ball) {
            if ((b.slopeRoll && !b.onSlope) || b.flick.on)
                still(b);
            if (!b.roll.on)
                turnOver(b);
        } else if (b.roll.on || b.wasOnSlope ||
                   (!b.flying() && !b.onSlope && static_cast<int>(b.rot) % 90 != 0))
            still(b);
    }

    void launch(Body& b, float force) {
        b.sliding = b.ground = false;
        b.rising = true;
        b.stoodY = b.at.y;
        b.ySpeed =
            static_cast<double>(force * 16.f * b.sign() * (b.size == 1 ? 1.f : 0.800000012f));
        if (b.ball || b.spider)
            b.ySpeed *= 0.6000000238418579;
        turnOver(b);
    }

    void boost(Body& b, float v) {
        b.sliding = b.ground = false;
        b.rising = b.accelerating = true;
        b.ySpeed = static_cast<double>(v);
        if (b.cubeLike()) {
            still(b);
            b.roll.begin(
                b.rot, b.size == 1 ? 0.866666675f : 0.666666687f, b.sign() * -180.f, false);
        }
    }

    void addFloor(Body& b, float y, int id) {
        if (b.floorY == 0)
            b.floorY = y;
        else if (b.down ? !(y > b.floorY) : !(b.floorY > y))
            b.floorY = y;
        if (id && id != b.floorId) {
            b.floorId = id;
            b.floors.push_back(id);
        }
    }
    void addCeil(Body& b, float y, int id) {
        if (b.ceilY == 0)
            b.ceilY = y;
        else if (b.down ? !(b.ceilY > y) : !(y > b.ceilY))
            b.ceilY = y;
        if (id && id != b.ceilId) {
            b.ceilId = id;
            b.ceils.push_back(id);
        }
    }
    // the player's own lower or upper side
    void touchSide(Body& b, bool floor, int id) {
        float const half = b.box().h * 0.5f;
        if (floor)
            addFloor(b, b.at.y - b.sign() * half, id);
        else
            addCeil(b, b.sign() * half + b.at.y, id);
    }

    void press(Body& b, World& w) {
        if (b.locked)
            return;
        b.holding = b.justHeld = b.holding2 = b.justHeld2 = true;
        b.ringSince = b.usedOrb = b.usedCustom = false;
        if (!b.rings.empty()) {
            for (auto const all = b.rings; Thing const* t : all)
                orb(b, *t, w);
            return;
        }
        if (b.flying())
            return;
        if (b.ground)
            jump(b, 0, w);
    }
    void release(Body& b) {
        b.holding = b.justHeld = false;
        b.canRobotJump = true;
        endDash(b);
    }

    void jump(Body& b, float d, World& w) {
        float const g = b.cubeLike() || b.robot ? static_cast<float>(b.gravity) : 0.958199024f,
                    sign = b.sign();
        if (!b.flying()) {
            float const kind = b.ball || b.spider ? 0.600000024f
                               : b.robot          ? 0.899999976f
                                                  : 1.f,
                        mini = b.size == 1 ? 1.f : 0.800000012f;
            bool const press = b.robot ? b.justHeld && b.holding : b.holding;
            if (press && b.ground && !b.dashing) {
                if (b.spider) {
                    spiderJump(b, w);
                    return;
                }
                b.sliding = b.ground = b.justHeld = b.canRobotJump = false;
                b.rising = true;
                b.robotTimer = 0;
                float v = static_cast<float>(b.jump);
                if (b.robot)
                    v *= 0.5f;
                b.ySpeed = static_cast<double>(sign * v * mini);
                if ((b.wasOnSlope || b.onSlope) && sign * b.slopeRise > 0) {
                    double const most =
                        static_cast<double>(static_cast<float>(b.ySpeed * 1.399999976158142));
                    float const extra =
                        b.ball ? b.slopeRise
                               : static_cast<float>(static_cast<double>(b.slopeRise) * settle(b));
                    double const s = static_cast<double>(extra * 0.25f) + b.ySpeed;
                    b.ySpeed = b.down ? notBelow(s, most) : notAbove(s, most);
                }
                if (b.ball) {
                    flipGravity(b, !b.down);
                    b.holding = false;
                    b.ySpeed *= 0.6000000238418579;
                } // its own flip never turns a second icon
                else if (!b.robot)
                    turnOver(b);
                return;
            }
            auto const fall = [&] {
                b.ySpeed -= static_cast<double>(g * d * sign * kind);
            };
            if (b.rising) {
                if (b.robot && !b.canRobotJump && b.robotTimer < 1.5f)
                    b.robotTimer = d * 0.1f + b.robotTimer;
                else
                    fall();
                if (b.falling())
                    b.sliding = b.rising = false;
                return;
            }
            if (b.falling())
                b.ground = false;
            fall();
            b.ySpeed = b.down ? notAbove(b.ySpeed, 15) : notBelow(b.ySpeed, -15);
            if (!b.falling())
                return;
            if (b.cubeLike() && !b.roll.on && !b.onSlope && !b.pushing)
                turnOver(b);
            if (b.down ? b.ySpeed > 4 : -4 > b.ySpeed)
                b.sliding = false;
            return;
        }
        float const mini = b.size == 1 ? 1.f : 0.850000024f, up = 8.f / mini,
                    dn = -6.4000001f / mini;
        if (!b.down ? (b.ySpeed >= 0 && static_cast<double>(up) > b.ySpeed) ||
                          (0 >= b.ySpeed && b.ySpeed > static_cast<double>(dn))
                    : (0 >= b.ySpeed && b.ySpeed > static_cast<double>(-up)) ||
                          (b.ySpeed >= 0 && static_cast<double>(-dn) > b.ySpeed))
            b.accelerating = false;
        if (b.ship) {
            float f = 0.800000012f;
            bool const back = b.down ? b.ySpeed > 0 : 0 > b.ySpeed;
            if (b.holding ? !b.accelerating || back : b.accelerating && back)
                f = -1.f;
            if (!b.holding && !b.falling())
                f = 1.20000005f;
            float const q = b.holding && b.falling() ? 0.5f : 0.400000006f;
            b.ySpeed -= static_cast<double>(g * d * sign * f * q / mini);
            if (b.holding)
                b.sliding = false;
        } else if (b.bird) {
            if (b.justHeld && b.holding) {
                b.justHeld = false;
                float const s = sign * (b.size == 1 ? 7.f : 8.f) * mini;
                if (b.down ? b.ySpeed > static_cast<double>(s)
                           : static_cast<double>(s) > b.ySpeed) {
                    b.ySpeed = s;
                    if ((b.wasOnSlope || b.onSlope) && b.slopeRise > 0)
                        b.ySpeed = notAbove(
                            static_cast<double>(b.slopeRise * 0.5f) + b.ySpeed,
                            static_cast<double>(static_cast<float>(b.ySpeed * 1.399999976158142)));
                }
            }
            float const f = b.falling() ? 0.800000012f : 1.20000005f;
            b.ySpeed -= static_cast<double>(g * d * sign * f * 0.5f / mini);
            if (b.holding)
                b.sliding = false;
        } else
            b.ySpeed = static_cast<double>(b.speed) * b.xSpeed * static_cast<double>(sign) *
                       (b.holding ? 1.0 : -1.0);
        if (!b.accelerating && !b.dart) {
            b.ySpeed = notBelow(b.ySpeed, static_cast<double>(b.down ? -8.f / mini : dn));
            b.ySpeed = notAbove(b.ySpeed, static_cast<double>(b.down ? 6.4000001f / mini : up));
        }
    }

    void step(Body& b, float dt, World& w) {
        if (b.dead)
            return;
        b.last = b.at;
        b.dy = 0;
        float const d = dt * 0.899999976f;
        if (!b.locked) {
            jump(b, d, w);
            if (b.dashing)
                b.ySpeed = 0;
            float const dx = static_cast<float>(static_cast<double>(dt) * b.xSpeed *
                                                static_cast<double>(b.speed));
            float dy = static_cast<float>(static_cast<double>(d) * b.ySpeed);
            if (b.dashing)
                dy = b.dashSlope * dx;
            else if (b.dart) {
                dy = (b.holding ? 1.f : -1.f) * (b.sign() * std::fabs(dx));
                if (b.size != 1)
                    dy *= 2.f;
            }
            b.dy = dy;
            b.move(b.at.x + dx, b.at.y + dy);
        }
        b.c9d0--;
        b.waveSlides--;
        b.headHits--;
        b.c9c8--;
        b.holding2 = b.holding;
        b.justHeld2 = b.justHeld;
        b.usedOrb = b.usedCustom = false;
    }

    // The spider goes to the first surface over it that has room for it; a spike on the way takes
    // it there instead.
    void spiderJump(Body& b, World& w, bool again) {
        if (b.dead || b.locked)
            return;
        Rect const p = b.box();
        float const half = p.h * 0.5f;
        Rect column = p;
        if (!b.down) {
            float const y = p.h - 2.f + p.y;
            column.h = w.highEdge() - y;
            column.y = y;
        } else {
            column.h = p.y - w.lowEdge() + 2.f;
            column.y = w.lowEdge();
        }
        Rect wide = column;
        wide.w = p.w + 4.f;
        wide.x = p.x;
        Rect narrow = column;
        narrow.w = b.size * 8.f;
        narrow.x = (column.w - narrow.w) * 0.5f + p.x;
        column.w = half_(p.w) + 1.f;
        column.x = half_(p.w) + column.x;
        auto solids = w.solidsIn(column), spikes = w.spikesIn(narrow);
        if ((solids.empty() && !spikes.empty()) || again) {
            again = true;
            solids = w.solidsIn(wide);
        }
        auto const near_ = [&](Thing const* x, Thing const* y) {
            return b.down ? x->box.maxY() > y->box.maxY() : x->box.minY() < y->box.minY();
        };
        std::stable_sort(solids.begin(), solids.end(), near_);
        std::stable_sort(spikes.begin(), spikes.end(), near_);
        float target = 0;
        bool spiked = false;
        for (Thing const* t : solids) {
            float const y = b.down ? t->box.maxY() + half : t->box.minY() - half;
            if (b.down ? b.at.y + 10.f < y : !(y >= b.at.y - 10.f))
                continue;
            bool room = true;
            if (t->box.minX() > b.at.x)
                for (Thing const* o : solids)
                    if (o != t) {
                        Rect q = o->box;
                        q.h -= 4.f;
                        q.y += 2.f;
                        if (q.hits({p.x, y - half, p.w, p.h})) {
                            room = false;
                            break;
                        }
                    }
            if (room) {
                target = y;
                break;
            }
        }
        if (solids.empty() && !spikes.empty()) {
            spiked = true;
            target = spikes[0]->real.y;
        }
        if (target == 0)
            target = b.down ? half + w.lowEdge() : w.highEdge() - half;
        if (!spiked && !spikes.empty())
            if (float const y = spikes[0]->real.y; b.down ? y > target : target > y) {
                if (!again) {
                    spiderJump(b, w, true);
                    return;
                }
                target = y;
            }
        b.move(b.at.x, target);
        flipGravity(b, !b.down);
        b.holding = false;
        b.ySpeed = static_cast<double>(-b.sign());
        b.floors.clear();
        b.ceils.clear();
        b.floorId = b.ceilId = 0;
        b.spiderTime = b.time;
    }

    // Close to a block of the same kind it last stood on, the player lands on the same spot of it
    // again.
    void snap(Body& b, Thing const* t, World& w) {
        if (!t)
            return;
        Point const to = w.drawn(*t);
        if (b.snapped && b.snapped->uid != t->uid && b.snapped->type == 0) {
            float wide = 150, one = 90, up = 120, slack = 1;
            float const s = b.speed;
            if (s == 0.699999988f) {
                wide = 120;
                one = 60;
                up = 90;
            } else if (s == 1.10000002f) {
                one = 120;
                wide = 195;
                slack = 2;
                up = 150;
            } else if (s == 1.29999995f) {
                wide = 225;
                one = 135;
                slack = 2;
                up = 180;
            }
            if (b.size != 1 && s != 0.699999988f)
                up = s == 1.29999995f || s == 1.10000002f || s == 0.899999976f ? 90 : up;
            Point const from = w.drawn(*b.snapped);
            float const sign = b.sign();
            auto const near_ = [&](float dx, float dy) {
                return slack >= std::fabs(to.x - (from.x + dx)) && slack >= std::fabs(to.y - dy);
            };
            if (near_(up, sign * 30.f + from.y) || near_(wide, from.y - sign * 30.f) ||
                near_(one, sign * 60.f + from.y)) {
                float x = static_cast<float>(static_cast<double>(to.x) + b.snapGap);
                if (!(slack >= std::fabs(x - b.at.x)))
                    x = x > b.at.x ? b.at.x + slack : b.at.x - slack;
                b.move(x, b.at.y);
            }
        }
        b.snapped = t;
        b.snapGap = static_cast<double>(b.at.x - to.x);
    }

    bool hitBlock(Body& b, Thing const* t, Rect const& part, float dt, World& w) {
        int const uid = t ? t->uid : 0;
        Thing const* const block = part.zero() ? t : nullptr;
        Rect const p = b.box(), r = block ? block->box : part;
        float const sign = b.sign(), half = p.h * 0.5f;
        double reach = static_cast<double>(sign * (b.flying() ? 6.f : 10.f));
        if (b.wasOnSlope)
            reach = static_cast<double>(sign * b.slopeDrop) + reach;
        bool fast = false, rises = false, sinks = false;
        if (t && t->moved()) {
            float const d = t->real.y - t->last.y;
            if (b.down ? 0 > d : d > 0) {
                b.push = d / dt;
                float const v = std::fabs(b.push);
                rises = true;
                fast = v > 5;
                reach = static_cast<double>(sign * v) + reach;
            } else if (b.down ? d > 0 : 0 > d)
                sinks = true;
        }
        double const low = static_cast<double>(b.at.y - sign * half) + reach,
                     lowWas = static_cast<double>(b.last.y - sign * half) + reach;
        double high = static_cast<double>(b.at.y - -sign * half) - reach,
               highWas = static_cast<double>(b.last.y - -sign * half) - reach;
        double const top = static_cast<double>(r.y) + static_cast<double>(r.h),
                     bottom = r.minY(); // the sum isn't rounded there
        bool const fragile = block && block->type == 21,
                   plain = b.down && !b.flying() &&
                           !b.ball; // plain: a cube, robot or spider on its head
        bool beyond = false, open = true, beside = false;
        Thing const* const ramp = b.slopeOn ? b.slopeOn : b.slopeNear;
        auto const moveTo = [&](double y) {
            b.move(b.at.x, static_cast<float>(y));
        };
        auto const inner = [&]() -> bool {
            Rect const in = b.core();
            if (!r.hits(in))
                return false;
            if (beyond && b.flipTime != 0 && kTenth > b.time - b.flipTime) {
                moveTo(b.down ? static_cast<double>(half) + top
                              : bottom - static_cast<double>(half));
                hitGround(b, true);
                b.sliding = false;
                return true;
            }
            if (b.spider && in.maxX() > r.maxX() && b.spiderTime != 0 &&
                0.03999999910593033 > b.time - b.spiderTime)
                return true;
            if (fragile) {
                w.breakBlock(*block);
                return true;
            }
            w.die(b, 1);
            return true;
        };
        if (b.dart && b.waveSlides <= 0)
            return inner();
        if (b.onSlope || b.wasOnSlope)
            beside = true;
        else if (b.slopeNear)
            beside = !block || (block->at.x > b.slopeNear->box.minX() &&
                                b.slopeNear->box.maxX() > block->at.x);
        beside = beside && ramp && r.hits(ramp->scaled(1.20000005f, 1.10000002f));
        if (!b.down) {
            beyond = bottom >= low || bottom >= lowWas;
            if (beyond && !fragile)
                addCeil(b, static_cast<float>(bottom), uid);
        } else {
            beyond = low >= top || lowWas >= top;
            if (beyond && !fragile)
                addCeil(b, static_cast<float>(top), uid);
        }
        if (!plain || b.headHits > 0) {
            bool const covered = beside && static_cast<double>(ramp->surface(r) + 2.f) >= top;
            if ((b.down ? high : low) >= top || (b.down ? highWas : lowWas) >= top) {
                if (b.down && b.bird && fragile) {
                    if (r.hits(b.core())) {
                        w.breakBlock(*block);
                        return true;
                    }
                    open = false;
                } else if (0 >= b.ySpeed || b.wasOnSlope || fast ? !covered : beside && !covered) {
                    moveTo(static_cast<double>(half) + top);
                    snap(b, block, w);
                    if (b.headHits > 0 && plain)
                        b.ySpeed = 0;
                    else
                        hitGround(b, b.down && b.flying());
                    if (!beyond) {
                        touchSide(b, true, uid);
                        if (t)
                            b.stood = t;
                    }
                    if (b.flying() && rises && beyond)
                        b.ySpeed = b.push;
                    if (b.cubeLike() && b.c9d0 > 0 && b.ringSince)
                        b.holding = false;
                    return true;
                } else {
                    bool const lift = b.down ? beyond && sinks : !beyond && rises;
                    if (lift && top > static_cast<double>(b.at.y - half)) {
                        float const v = static_cast<float>(b.ySpeed);
                        moveTo(static_cast<double>(half) + top);
                        hitGround(b, b.down && b.flying());
                        if (!b.down) {
                            touchSide(b, true, uid);
                            if (t)
                                b.stood = t;
                        }
                        b.ySpeed = notBelow(v, b.down ? b.push + 1.f : b.push);
                    }
                    open = false;
                }
            }
        }
        bool const upright = !b.down && !b.flying() && !b.ball;
        if (upright && b.headHits <= 0)
            return open && inner();
        if (!open)
            return false;
        if (b.down) {
            high = low;
            highWas = lowWas;
        }
        bool const covered = beside && bottom >= static_cast<double>(ramp->surface(r) - 2.f);
        if (!(bottom >= high || bottom >= highWas))
            return inner();
        if (!b.down && b.bird && fragile) {
            if (!r.hits(b.core()))
                return false;
            w.breakBlock(*block);
            return true;
        }
        if (!(b.ySpeed >= 0 || b.wasOnSlope || fast ? !covered : beside && !covered)) {
            bool const lift = b.down ? !beyond && rises : beyond && sinks;
            if (lift && static_cast<double>(b.at.y + half) > bottom) {
                float const v = static_cast<float>(b.ySpeed);
                moveTo(bottom - static_cast<double>(half));
                hitGround(b, b.down && b.flying());
                if (b.down) {
                    touchSide(b, true, uid);
                    if (t)
                        b.stood = t;
                }
                b.ySpeed = notAbove(v, b.down ? b.push : b.push - 1.f);
            }
            return false;
        }
        moveTo(bottom - static_cast<double>(half));
        snap(b, block, w);
        if (b.headHits > 0 && upright)
            b.ySpeed = 0;
        else
            hitGround(b, !b.down && b.flying());
        if (!beyond) {
            touchSide(b, true, uid);
            if (t)
                b.stood = t;
        }
        if (b.cubeLike() && b.c9d0 > 0)
            b.holding = false;
        if (b.flying() && rises && beyond)
            b.ySpeed = b.push;
        return true;
    }

    // The upright side of a slope and its flat side are walls and floors; true = nothing left for
    // the slanted side.
    bool beforeSlope(Body& b, Thing const& t, float dt, World& w) {
        if (t.uid == b.slopeId)
            return false;
        Rect const r = t.box, p = b.box();
        bool const c = t.ceiling(),
                   left = t.slope == 2 || t.slope == 3 || t.slope == 4 || t.slope == 6;
        float edge = 0;
        bool done = false;
        auto const wall = [&](Rect const& e) {
            done = true;
            if (p.hits(e))
                hitBlock(b, &t, e, dt, w);
        };
        if (left) {
            if (r.x > b.at.x)
                wall({r.x, r.y, 1.f, r.h});
        } else if (t.real.x - t.last.x > static_cast<float>(static_cast<double>(b.speed) *
                                                            b.xSpeed * static_cast<double>(dt)) &&
                   b.at.x > r.maxX()) {
            edge = 1;
            wall({r.w + r.x - 1.f, r.y + 1.f, 1.f, r.h - 2.f});
        }
        Rect const e{r.x + edge, c ? r.y + r.h - 1.f : r.y, r.w - edge * 2.f, 1.f};
        if (c ? b.at.y >= e.y + e.h : e.y + e.h >= b.at.y)
            wall(e);
        else if (!done) {
            b.slopeSeen = false;
            if (!b.onSlope) {
                Thing const* const n = b.slopeNear;
                bool const climbs = n && n->up && !n->ceiling();
                if (!n || (!climbs && !(t.up && !t.ceiling()) && n->at.x > t.at.x) ||
                    (climbs && t.at.x > n->at.x))
                    b.slopeNear = &t;
            }
        }
        return r.hits(p) ? done : true;
    }

    void hitSlope(Body& b, Thing const& t, float dt, bool again, World& w) {
        if (!again && beforeSlope(b, t, dt, w))
            return;
        Rect const p = b.box(), r = t.box;
        bool const c = t.ceiling();
        bool falls = !t.up, turned = false, carried = false;
        double const run = static_cast<double>(b.speed) * b.xSpeed;
        if (static_cast<double>(t.real.x - t.last.x) > run * static_cast<double>(dt)) {
            turned = b.down ? !falls : falls;
            carried = true;
        }
        float const moved = t.real.y - t.last.y, sign = b.sign();
        if (carried)
            falls = !falls;
        if (b.down)
            falls = !falls;
        if (b.wasOnSlope && sign * b.slopeRise > 0 && falls && b.slopeCeiling == c &&
            b.slopeCeiling == b.down)
            return;
        float const rise = r.h / static_cast<float>(static_cast<double>(r.w) / run);
        if (b.wasOnSlope && sign * b.slopeRise > 0 && b.slopeSpeed > rise)
            return;
        float reach = static_cast<float>(b.wasOnSlope ? falls << 2 : falls);
        float const away = t.last.y - t.real.y;
        bool const leaves = b.down ? 0 > away : away > 0;
        if (again || leaves)
            reach = least(std::fabs(away), dt * 5.f) + reach;
        float const tip = p.h * 0.5f / cosOf(b.slopeAngle),
                    side = b.down ? b.at.y + tip + reach : b.at.y - tip - reach;
        if (b.wasOnSlope) {
            if (b.down ? r.y > side : side > r.y + r.h)
                return;
        } else if (!p.hits({r.x, r.y + 1.f, r.w, r.h - 2.f}))
            return;
        float const diag = p.h / cosOf(t.angle) * 0.5f, half = p.h * 0.5f, py = b.at.y;
        float gap = 0;
        bool other = false;
        if (b.wasOnSlope && b.slopeId != t.uid && b.slopeCeiling != c) {
            other = true;
            gap = b.size * 20.f;
        }
        float y = t.surface(b.at.x);
        bool capped = false, floored = false;
        if (!c) {
            y = y + diag - gap;
            float const m = half + r.maxY() - gap;
            if (y >= m) {
                y = m;
                capped = true;
            }
            if (r.minY() >= y) {
                y = r.minY();
                floored = true;
            }
        } else {
            y = y - diag + gap;
            float const m = r.minY() - half + gap;
            if (m >= y) {
                y = m;
                capped = true;
            }
            if (y >= r.maxY()) {
                y = r.maxY();
                floored = true;
            }
        }
        bool touch, skip = false, press = false, slow = false, die = false;
        bool const stands = b.down == c;
        if (stands) {
            bool near_ = !other && falls && !b.onSlope && (!b.rising || b.flying()) &&
                         (!b.ship || !b.holding);
            if (!falls && (again || leaves))
                near_ = true;
            if (!b.down)
                touch = y > py || (near_ && y + reach > py && (!b.bird || 0 >= b.ySpeed));
            else
                touch = py > y || (near_ && py > y - reach && (!b.bird || b.ySpeed >= 0));
            skip = press = b.holding && b.flying() && !falls;
            die = touch && (other || t.hazard || (b.dart && b.waveSlides <= 0));
        } else {
            float const tol = falls ? 0.f
                              : b.flying() && b.holding
                                  ? static_cast<float>((b.wasOnSlope ? 1 : 0) + 1)
                                  : reach;
            bool const near_ = !other && !(b.flying() && falls) && !b.onSlope;
            touch = !b.down ? py > y || (near_ && py > y - tol) : y > py || (near_ && y + tol > py);
            skip = !b.holding && (b.flying() || b.ball) && falls && b.wasOnSlope;
            slow = !b.holding && b.flying() && falls;
            if (touch) {
                if (b.flying() || b.ball)
                    die = other || t.hazard || (b.dart && b.waveSlides <= 0);
                else {
                    bool const fresh =
                        (b.modeTime != 0 && kTenth > b.time - static_cast<double>(b.modeTime)) ||
                        (b.flipTime != 0 && kTenth > b.time - b.flipTime);
                    if (fresh) {
                        b.move(b.at.x, y);
                        b.ySpeed = b.down ? notBelow(b.ySpeed, 2) : notAbove(b.ySpeed, -2);
                    }
                    if (fresh || (b.down ? !(y > py + 2.f) : !(py - 2.f > y))) {
                        b.ground = b.sliding = false;
                        return;
                    }
                    die = true;
                }
            }
        }
        if (die) {
            w.die(b, 2);
            return;
        }
        if (b.wasOnSlope && (b.slopeY == y || (moved != 0 && ((capped && b.slopeCapped) ||
                                                              (floored && b.slopeFloored)))))
            return;
        if (!touch)
            return;
        b.slopeOn = b.slopeNear = &t;
        b.slopeCeiling = c;
        b.slopeY = y;
        b.slopeDrop = diag - half;
        b.slopeId = t.uid;
        b.slopeFloored = floored;
        b.slopeCapped = capped;
        b.slopeDown = falls;
        float turn = b.down ? -1.f : 1.f;
        if (!falls)
            turn = -turn;
        if (carried)
            turn = -turn;
        float const before = b.slopeAngle;
        b.slopeAngle = t.angle * 57.2957802f * turn * 0.0174532924f;
        b.move(b.at.x, y);
        b.onSlope = true;
        if (!b.wasOnSlope)
            b.slopeSince = b.time;
        if (!skip) {
            if (stands) {
                hitGround(b, false);
                touchSide(b, true, t.uid);
                b.slopeStood = &t;
                if (t.moved() && (b.down ? t.last.y > t.real.y : t.real.y > t.last.y))
                    b.push = (t.real.y - t.last.y) / dt;
            } else {
                b.ySpeed = b.down ? notBelow(b.ySpeed, 0) : notAbove(b.ySpeed, 0);
                b.ground = b.sliding = false;
                touchSide(b, false, t.uid);
            }
        }
        if (slow && (b.down ? 2 > b.ySpeed : b.ySpeed > -2))
            b.ySpeed = static_cast<double>(sign) * -2.0;
        if (press && (b.down ? b.ySpeed > -2 : 2 > b.ySpeed))
            b.ySpeed = static_cast<double>(sign) * 2.0;
        b.slopeSpeed = rise;
        float v = rise * 1.39999998f * least(0.800000012f / t.angle, 1.10000002f);
        if (falls && !turned)
            v *= -1.f;
        v = sign * v;
        if (b.flying() || b.ball)
            v *= 0.75f;
        b.slopeRise = v;
        if (!b.ball)
            ease(b, dt, nearest(b, b.slopeAngle * kToDeg));
        else if (before != b.slopeAngle) {
            still(b);
            rolling(b, (1.f / cos_(b.slopeAngle) - 1.f) * 0.699999988f + 1.f);
        } // the way is longer there
    }

    void afterCollisions(Body& b, float dt, World& w) {
        if (b.onSlope != b.wasOnSlope && !b.onSlope) {
            float const v = b.slopeRise;
            bool const off = (0 > v && b.ySpeed > static_cast<double>(v) && b.slopeCeiling) ||
                             (v > 0 && static_cast<double>(v) > b.ySpeed && !b.slopeCeiling);
            if (off && (!b.rising || b.flying() || b.ball)) {
                float const s = static_cast<float>(static_cast<double>(v) * settle(b));
                bool const ok =
                    !b.down ? !b.slopeCeiling || !b.slopeDown || b.ySpeed > static_cast<double>(s)
                            : b.slopeCeiling || !b.slopeDown || static_cast<double>(s) > b.ySpeed;
                if (ok)
                    boost(b, s);
            } else if ((b.down ? v > 0 : 0 > v) && !b.rising && !b.holding && !b.justHeld &&
                       b.slopeCeiling == b.down) {
                b.sliding = b.ground = false;
                b.ySpeed = static_cast<double>(-(b.sign() * b.slopeSpeed));
                turnOver(b);
            }
            b.slopeSpeed = b.slopeRise = b.slopeAngle = 0;
            b.slopeOn = nullptr;
        }
        if (b.ceilY != 0 && b.floorY != 0) {
            float const d = std::fabs(b.ceilY - b.floorY);
            bool const beyond = b.down ? b.floorY > b.at.y && b.floorY > b.last.y
                                       : b.at.y > b.ceilY && b.last.y > b.ceilY;
            if (d != 0 && !beyond && b.box().h * 0.800000012f > d) {
                w.die(b, 3);
                if (b.dead)
                    b.move(b.last.x, b.last.y);
            } // with noclip it isn't put back: it would stay there for good
        }
        for (int const id : b.ceils)
            if (std::find(b.floors.begin(), b.floors.end(), id) != b.floors.end()) {
                w.die(b, 4);
                if (b.dead) {
                    b.move(b.last.x, b.last.y);
                    return;
                }
                break;
            }
        auto const sank = [&](Thing const* t) {
            return t && t->moved() && (b.down ? t->real.y > t->last.y : t->last.y > t->real.y);
        };
        bool gone = !b.slopeStood && sank(b.stood);
        if (b.floors.empty() || gone) {
            b.pushing = false;
            Thing const* t = b.stood;
            b.stood = nullptr;
            if (t && gone) {
                float const more = dt * 5.f;
                Rect const r = t->box, p = b.box();
                Rect q = r;
                q.h += more;
                float gap;
                if (!b.down)
                    gap = p.minY() - r.maxY();
                else {
                    gap = r.minY() - p.maxY();
                    q.y -= more;
                }
                bool touch = p.hits(q);
                if (!touch && b.stood2) {
                    touch = true;
                    t = b.stood2;
                }
                if (more > gap && touch) {
                    b.pushing = true;
                    hitBlock(b, t, {}, dt, w);
                }
            }
        }
        gone = sank(b.slopeStood);
        if (b.floors.empty() || gone) {
            b.pushing = false;
            Thing const* t = b.slopeStood;
            b.slopeStood = nullptr;
            if (t && gone) {
                b.pushing = true;
                hitSlope(b, *t, 0, true, w);
            }
        }
        if (float v = b.lastPush; v != 0 && std::fabs(v - b.push) > 0.5f &&
                                  (b.down ? -5.f > v && b.push > v : v > 5.f && v > b.push)) {
            v = 20.f > v ? v : 20.f;
            v = v > -20.f ? v : -20.f;
            b.lastPush = v;
            if (b.down ? b.ySpeed >= static_cast<double>(v) : static_cast<double>(v) >= b.ySpeed)
                boost(b, v);
            b.slopeStood = nullptr;
            b.stood = nullptr;
        }
        b.stood2 = nullptr;
        b.lastPush = b.push;
        b.push = 0;
    }

    // --- modes, sizes, speeds ---
    namespace {
        void leave(Body& b, bool& mode, bool flies) {
            if (!mode)
                return;
            mode = false;
            b.modeTime = static_cast<float>(b.time);
            if (flies) {
                b.ySpeed *= 0.5;
                b.sliding = b.ground = false;
            }
            still(b);
            if (flies) {
                b.turn(0);
                turnOver(b);
            } else if (&mode == &b.ball)
                b.turn(b.down ? 180.f : 0.f);
            if (b.dashing)
                dashLook(b);
            if (&mode == &b.dart || &mode == &b.spider) {
                b.side = 30;
                b.groundBox = 30;
            }
        }
    } // namespace
    void setMode(Body& b, Mode m) {
        if (m != Mode::Ship)
            leave(b, b.ship, true);
        if (m != Mode::Ball)
            leave(b, b.ball, false);
        if (m != Mode::Bird)
            leave(b, b.bird, true);
        if (m != Mode::Dart)
            leave(b, b.dart, true);
        if (m != Mode::Robot)
            leave(b, b.robot, false);
        if (m != Mode::Spider)
            leave(b, b.spider, false);
        if (m == Mode::Cube || b.mode() == m)
            return;
        b.modeTime = static_cast<float>(b.time);
        if (m == Mode::Ship)
            b.ship = true;
        else if (m == Mode::Bird)
            b.bird = true;
        else if (m == Mode::Dart)
            b.dart = true;
        else if (m == Mode::Ball)
            b.ball = true;
        else if (m == Mode::Robot)
            b.robot = true;
        else
            b.spider = true;
        if (b.flying()) {
            b.ySpeed *= 0.5;
            b.sliding = b.ground = false;
        }
        if (b.robot || b.spider)
            b.robotTimer = 1.5f;
        still(b);
        if (!b.ball)
            b.turn(0);
        if (b.dashing)
            dashLook(b);
        if (b.dart) {
            b.side = 10;
            b.groundBox = 20;
        } else if (b.spider)
            b.side = b.groundBox = 27;
    }
    void setSize(Body& b, bool mini) {
        b.size = mini ? 0.600000024f : 1.f;
        if (b.ball && b.roll.on)
            turnOver(b);
    }
    void setSpeed(Body& b, float v) {
        b.speed = v;
        b.xSpeed = 5.7700018882751465;
        b.jump = 11.180031776428223;
        b.gravity = 0.9581990242004395;
        if (v == 0.699999988f) {
            b.xSpeed = 5.980002;
            b.jump = 10.620032;
            b.gravity = 0.940199;
        } else if (v == 1.10000002f) {
            b.xSpeed = 5.870002;
            b.jump = 11.420032;
            b.gravity = 0.957199;
        } else if (v == 1.29999995f || v == 1.60000002f) {
            b.xSpeed = 6.000002;
            b.jump = 11.230032;
            b.gravity = 0.961199;
        }
        if (b.ball)
            turnOver(b); // also when the speed was the same
    }
    int typeOf(Mode m) {
        switch (m) {
        case Mode::Ship:
            return 5;
        case Mode::Bird:
            return 19;
        case Mode::Ball:
            return 16;
        case Mode::Dart:
            return 26;
        case Mode::Robot:
            return 27;
        case Mode::Spider:
            return 33;
        default:
            return 6;
        }
    }

    void Lines::set(int type, Body const* other) {
        float height = type == 5 || type == 19 || type == 26 ? 320.f : type == 16 ? 260.f : 290.f;
        if (other) {
            if (height == 260)
                height = 290;
            height = std::max(height, other->flying() ? 320.f : other->ball ? 290.f : 260.f);
        } else if (height == 290 && type != 33) { // back to the plain ground
            low = 90;
            in = held = false;
            look.on = false;
            floorSlides = floor != -kGround - 1.f;
            floorSlide.on = false;
            if (floorSlides)
                floorSlide.begin(floor, -kGround - 1.f, 0.400000006f, 1.5f);
            ceilingSlide.begin(ceiling, kGround + 1.f, 0.400000006f, 1.5f);
            return;
        }
        Thing const* t = other && pair ? pair : last;
        float const y = t ? t->real.y : 0;
        low = std::max(static_cast<float>(std::floor((y - height * 0.5f + 10.f) / 30.f)) * 30.f,
                       90.f);
        high = low + height - 20.f;
        float const half = height * 0.5f, middle = screen * 0.5f,
                    floorAt = middle - half + 10.f - kGround + 1.f,
                    ceilingAt = half + middle - 10.f - (screen - kGround) - 1.f,
                    seconds = other || in ? 0.400000006f : 0.5f;
        center = half + low - 10.f;
        if (!in || !floorSlides || floorTo != floorAt) {
            floorTo = floorAt;
            if (-kGround - 1.f > floor)
                floor = -kGround - 1.f;
            floorSlides = low > 90 || in;
            floorSlide.on = false;
            if (floorSlides)
                floorSlide.begin(floor, floorAt, seconds, 2.f);
            ceilingSlide.begin(ceiling, ceilingAt, seconds, 2.f);
            in = true;
        }
        if (float const to = center - middle; !held || heldAt != to) {
            heldAt = to;
            held = true;
            look.begin(camera, to, seconds, 1.39999998f);
        }
    }
    void Slide::step(float& value, float seconds, bool tween) {
        if (!on)
            return;
        if (first) {
            first = false;
            elapsed = 0;
        } else
            elapsed += seconds;
        // The old game's power is a double's, rounded.
        auto const power = [](float v, float e) {
            return static_cast<float>(std::pow(static_cast<double>(v), static_cast<double>(e)));
        };
        float t = std::max(0.f, std::min(1.f, elapsed / time)) * 2.f;
        t = t < 1.f ? 0.5f * power(t, rate) : 1.f - 0.5f * power(2.f - t, rate);
        if (tween)
            value = to - delta * (1.f - t);
        else {
            from = from + (value - last);
            value = from + delta * t;
            last = value;
        }
        if (elapsed >= time)
            on = false;
    }
    void Lines::teleported(Body const& b, bool eases) {
        if (eases)
            slow = 0.5f;
        float const away = eases ? 180.f : 60.f;
        if (b.at.y > screen + camera + away || camera - away > b.at.y)
            jumps = true;
    }
    void Lines::settle(Body const& b, bool two) {
        if (held)
            camera = heldAt;
        if (in) {
            if (floorSlides)
                floor = floorTo;
            ceiling = ceilingSlide.to;
        } else
            ceiling = kGround + 1.f;
        look.on = floorSlide.on = ceilingSlide.on = false;
        jumps = !held;
        end(b, two, 0);
    }
    void Lines::begin(float seconds) {
        bool const out = ceilingSlide.on && !in;
        floorSlide.step(floor, seconds, false);
        ceilingSlide.step(ceiling, seconds, false);
        look.step(camera, seconds, true);
        turning.step(turn, seconds, true);
        if (out && !ceilingSlide.on)
            floorSlides = floorSlide.on = false; // it's out: the ground is the level's again
    }
    int entryOf(int id) {
        static std::map<int, int> const ways = {{22, 1},
                                                {23, 5},
                                                {24, 4},
                                                {25, 6},
                                                {26, 7},
                                                {27, 2},
                                                {28, 3},
                                                {55, 10},
                                                {56, 9},
                                                {57, 8},
                                                {58, 11},
                                                {59, 12}};
        auto const it = ways.find(id);
        return it == ways.end() ? 0 : it->second;
    }
    void Lines::mirror(bool on) {
        if (mirrored == on)
            return;
        mirrored = on;
        if (turn == 0 || turn == 1)
            turn = on ? 9.99999975e-06f : 0.999989986f;
        turning.begin(turn, on ? 1.f : 0.f, 0.5f, 1.20000005f);
    }
    namespace {
        Point entering(Thing const& t, Lines const& l, std::vector<Entry> const& entries) {
            if (entries.empty() || t.stays)
                return t.at;
            constexpr float kPer = 0.0170000009f;
            float const half = l.wide * 0.5f, center = l.drawn.left + half,
                        off = t.at.x > center ? t.at.x - l.drawn.left - half : center - t.at.x,
                        in = (half - off) * kPer;
            if (in >= 1)
                return t.at;
            // the way that was on when it got near the edge, or the one that's on now once it's out
            float const when = in <= 0 ? center - 75.f : t.at.x - 1 / kPer + half - 75.f,
                        shift = (1.f - std::max(in, 0.f)) * 100.f;
            int way = 1;
            for (Entry const& e : entries)
                if (e.x <= when)
                    way = e.way;
            bool const high = t.at.y > l.screen * 0.5f + l.drawn.camera;
            float angle = 0;
            switch (way) {
            case 4:
                return {t.at.x, t.at.y + shift};
            case 5:
                return {t.at.x, t.at.y - shift};
            case 6:
                return {t.at.x - shift, t.at.y};
            case 7:
                return {t.at.x + shift, t.at.y};
            case 8:
                angle = high ? 135.f : 45.f;
                break;
            case 9:
                angle = high ? -135.f : -45.f;
                break;
            case 10:
                break; // any way at all: down will do
            case 11:
                angle = high ? 180.f : 0.f;
                break;
            case 12:
                angle = high ? 0.f : 180.f;
                break;
            default:
                return t.at;
            }
            float const a = (angle - 90.f) * 0.0174532924f;
            return {t.at.x + cosOf(a) * shift,
                    t.at.y + static_cast<float>(std::sin(static_cast<double>(a))) * shift};
        }
    } // namespace
    Point drawnAt(Thing const& t, Lines const& l, std::vector<Entry> const& entries) {
        if (l.wide <= 0)
            return t.at;
        Point p = entering(t, l, entries);
        if (auto const& d = l.drawn; d.turn != 0 && d.turn != 1)
            p.x = (l.wide - (p.x - d.left) * 2.f) * (d.back ? 1.f - d.turn : d.turn) + p.x;
        return p;
    }
    void Lines::end(Body const& b, bool two, float seconds) {
        float target = camera;
        float const y = b.at.y, middle = screen * 0.5f, dt = seconds * 60.f;
        if (b.flying() || b.ball || b.spider || two)
            target = 0 <= center - middle ? center - middle : 0;
        else {
            float const over = b.down ? 120.f : 90.f, under = b.down ? 90.f : 120.f;
            if (y > screen + camera - over)
                target = y - screen + over;
            else if (under + camera > y)
                target = y - under;
            if (!b.down && b.stoodY == 105 && screen + camera - over >= y)
                target = 0;
        } // it stood on the plain ground: back down
        float rate = 10;
        if (slow > 0) {
            slow -= seconds;
            rate = 30;
        }
        if (!held)
            camera =
                std::min(std::max(jumps ? target : (target - camera) / (rate / dt) + camera, 0.f),
                         2640.f - screen);
        jumps = false;
        drawn = {75.f - wide * 0.5f + b.at.x, camera, turn, turn == 1 || (turn != 0 && drawn.back)};
        float const at = 1.f - camera; // the plain ground stays where it is in the level
        if ((in || floorSlides) && ((at <= floor && floorSlides) || low > 90))
            return;
        floorSlides = floorSlide.on = false;
        floor = at;
    }

    void copy(Body& b, Body const& a) {
        b.time = a.time;
        b.move(a.at.x, a.at.y);
        b.begunAt = a.begunAt;
        flipGravity(b, a.down);
        auto const take = [&](bool& mode, bool on, Mode m, bool flies) {
            if (mode == on)
                return;
            if (on)
                setMode(b, m);
            else
                leave(b, mode, flies);
        };
        take(b.ship, a.ship, Mode::Ship, true);
        take(b.bird, a.bird, Mode::Bird, true);
        take(b.ball, a.ball, Mode::Ball, false);
        take(b.dart, a.dart, Mode::Dart, true);
        take(b.robot, a.robot, Mode::Robot, false);
        take(b.spider, a.spider, Mode::Spider, false);
        setSpeed(b, a.speed);
        setSize(b, a.size != 1);
        b.ySpeed = a.ySpeed;
        b.holding = a.holding;
        b.justHeld = a.justHeld;
    }
    void second(Body& b, Body const& a) {
        // it starts afresh, but for a few things nobody clears
        Body const old = b;
        b = Body{};
        b.second = b.paired = true;
        b.slopeId = -1;
        b.last = a.last;
        b.dy = old.dy;
        b.holding2 = old.holding2;
        b.justHeld2 = old.justHeld2;
        b.robotTimer = old.robotTimer;
        b.ringSince = old.ringSince;
        b.slopeDrop = old.slopeDrop;
        b.dashSlope = old.dashSlope;
        b.snapGap = old.snapGap;
        copy(b, a);
        flipGravity(b, !a.down);
        b.ySpeed = -a.ySpeed;
        b.ground = b.sliding = false;
        b.stoodY = b.portalY = 0;
    }
    void bounce(Body& a, Body& b) {
        if (!a.ball || !b.ball || a.down != b.down)
            return;
        float const ha = a.size * 30.f * 0.5f, hb = b.size * 30.f * 0.5f;
        if (hb + ha + 5.f <= std::fabs(a.at.y - b.at.y) || (!a.sliding && !b.sliding))
            return;
        Body& q = a.sliding ? b : a;
        flipGravity(q, !q.down);
        q.ySpeed = static_cast<double>(q.sign()) * -2.0;
    }

    // --- orbs and pads ---
    void dash(Body& b, Thing const& t) {
        b.stoodY = 0;
        if (b.dashing)
            return;
        b.dashing = true;
        still(b);
        float a = -t.rot;
        constexpr float kRad = 0.0174532924f;
        auto const tan_ = [](float v) {
            return static_cast<float>(std::tan(static_cast<double>(v)));
        };
        if (a > 70.f)
            a = 180.f > a ? 70.f : -70.f;
        else if (-70.f > a)
            a = a > -180.f ? -70.f : 70.f;
        b.dashSlope = t.rot == 0 ? 0.f : t.rot == -45.f ? 1.f / tan_(a * kRad) : tan_(a * kRad);
        b.dashAngle = a;
        dashLook(b);
    }

    void orb(Body& b, Thing const& t, World& w) {
        bool const toggles = t.type == 36;
        if (b.dead || !b.justHeld2 || b.dashing || !b.holding2 ||
            (toggles ? b.usedCustom : b.usedOrb))
            return;
        (toggles ? b.usedCustom : b.usedOrb) = true;
        std::erase(b.rings, &t);
        if (!toggles)
            b.ringSince = true;
        float const sign = b.sign();
        if (toggles) {
            w.trigger(b, t);
            b.justHeld = false;
        } else if (t.type == 37)
            dash(b, t);
        else if (t.type == 38) {
            w.flip(b, !b.down);
            dash(b, t);
        } else if (t.type == 32) {
            b.justHeld = false;
            float v = sign * -15.f;
            if (b.flying()) {
                v = sign * -14.f;
                if (b.bird)
                    v *= 0.800000012f;
            } else if (!b.robot && b.spider)
                v *= 1.10000002f;
            b.ySpeed = static_cast<double>(v);
            b.accelerating = true;
            if (b.ball)
                b.holding = false;
            afterOrb(b);
        } else {
            b.justHeld = b.sliding = b.ground = false;
            b.rising = true;
            bool const full = b.size == 1;
            float v = static_cast<float>(b.jump), k = 1;
            if (t.type == 13)
                k = 0.800000012f;
            else if (t.type == 29)
                k = b.ship ? 0.699999988f : 1.f;
            else if (t.type == 12)
                k = b.ship   ? 0.370000005f
                    : b.bird ? 0.419999987f
                    : b.ball ? 0.769999981f
                             : 0.720000029f;
            else if (t.type == 35)
                k = b.ship     ? (full ? 1.f : 1.39999998f)
                    : b.bird   ? (full ? 1.01999998f : 1.36000001f)
                    : b.ball   ? 1.34000003f
                    : b.robot  ? 1.27999997f
                    : b.spider ? 1.34000003f
                               : 1.38f;
            else if (b.robot)
                k = 0.899999976f;
            v *= k;
            if (t.type == 29)
                w.flip(b, !b.down);
            b.ySpeed = static_cast<double>(b.sign() * v * (full ? 1.f : 0.800000012f));
            if (b.ball || b.spider) {
                b.holding = false;
                b.ySpeed *= 0.699999988079071;
            }
            afterOrb(b);
            b.stoodY = b.at.y;
            if (t.type == 13)
                w.flip(b, !b.down);
            if (t.type == 35) {
                b.accelerating = true;
                b.stoodY = 0;
            }
        }
        w.use(b, t);
    }

    void pad(Body& b, Thing const& t, World& w) {
        w.use(b, t);
        bool const full = b.size >= 1;
        float f = 1;
        if (t.type == 9)
            f = b.ship               ? 0.349999994f
                : b.bird             ? 0.400000006f
                : b.ball || b.spider ? 0.699999988f
                                     : 0.649999976f;
        else if (t.type == 34)
            f = b.ship   ? (full ? 0.629999995f : 0.949999988f)
                : b.bird ? (full ? 0.600000024f : 0.980000019f)
                         : 1.25f;
        launch(b, f);
        b.accelerating = t.type == 34;
        if (b.accelerating)
            b.stoodY = 0;
    }

    // --- everything else the player can touch ---
    void touch(Body& b, Thing const& t, float dt, World& w) {
        auto const portal = [&](Mode m) {
            Thing const* const now = w.lines(b, t);
            if (m != Mode::Cube)
                b.portalY = now->at.y;
            // two icons in one mode fall in opposite directions (in a level for two players even
            // one that isn't there counts)
            if (Body* o = w.partner(b);
                o && m != Mode::Dart && (m == Mode::Cube ? o->cubeLike() : o->mode() == m))
                flipGravity(b, !o->down);
            setMode(b, m);
            w.use(b, t);
        };
        switch (t.type) {
        case 3:
            b.portalY = t.at.y;
            w.flip(b, true);
            w.use(b, t);
            break;
        case 4:
            b.portalY = t.at.y;
            w.flip(b, false);
            w.use(b, t);
            break;
        case 5:
            portal(Mode::Ship);
            break;
        case 6:
            portal(Mode::Cube);
            b.portalY = t.at.y;
            break;
        case 16:
            portal(Mode::Ball);
            break;
        case 19:
            portal(Mode::Bird);
            break;
        case 26:
            portal(Mode::Dart);
            break;
        case 27:
            portal(Mode::Robot);
            break;
        case 33:
            portal(Mode::Spider);
            break;
        case 8:
        case 9:
        case 34:
            pad(b, t, w);
            break;
        case 10:
            if (bool const down = !t.facesDown; b.down != down) {
                w.use(b, t);
                b.portalY = t.at.y;
                launch(b, 0.800000012f);
                w.flip(b, down);
                b.ringSince = true;
            }
            break;
        case 11:
        case 12:
        case 13:
        case 29:
        case 32:
        case 35:
        case 36:
        case 37:
        case 38:
            if (std::find(b.rings.begin(), b.rings.end(), &t) == b.rings.end())
                b.rings.push_back(&t);
            if (!b.flying())
                orb(b, t, w);
            break;
        case 14:
        case 15:
            b.portalY = t.at.y;
            w.mirror(b, t, t.id == 45);
            break;
        case 17:
        case 18:
            b.portalY = t.at.y;
            setSize(b, t.type == 18);
            w.use(b, t);
            break;
        case 20:
            if (t.touch)
                w.trigger(b, t);
            break;
        case 22:
        case 30:
        case 31:
            w.trigger(b, t);
            break;
        case 23:
        case 24:
            if ((t.type == 23) != (w.other(b) != nullptr))
                b.portalY = t.at.y;
            w.dual(b, t, t.type == 23);
            break;
        case 25:
            hitSlope(b, t, dt, false, w);
            break;
        case 28:
            b.stoodY = 0;
            b.portalY = t.real.y + t.lift;
            b.move(b.at.x, t.real.y + t.lift);
            b.sliding = false;
            w.use(b, t);
            break;
        case 40:
            if (t.id == 1755)
                b.waveSlides = 2;
            else if (t.id == 1813)
                b.c9d0 = 2;
            else if (t.id == 1859)
                b.headHits = 2;
            else if (t.id == 1829 && b.dashing)
                b.dashing = b.holding = false;
            break;
        default:
            break;
        }
    }

    namespace {
        // the block it stood on is moving away: still within reach?
        bool follows(Body& b, Thing const& t, float dt) {
            if (!t.moved() || (b.down ? !(t.real.y > t.last.y) : !(t.last.y > t.real.y)))
                return false;
            Rect q = t.box;
            float const more = dt * 5.f;
            q.h += more;
            if (b.down)
                q.y -= more;
            if (!b.box().hits(q))
                return false;
            b.stood2 = &t;
            return true;
        }
    } // namespace

    void collide(Body& b, float dt, World& w) {
        b.ceilY = b.floorY = 0;
        b.wasOnSlope = b.onSlope;
        b.onSlope = false;
        if (b.slopeSeen)
            b.slopeNear = nullptr;
        else
            b.slopeSeen = true;
        float const half = b.groundBox * 0.5f,
                    cut = b.size == 1 ? 0.f : (1.f - b.size) * b.groundBox * 0.5f,
                    line = half + 90.f - cut;
        bool const dual = w.other(b), legs = !b.flying() && !b.ball;
        if (line > b.at.y && legs && !dual && !b.spider) {
            if (b.down) {
                if (b.flipTime == 0 || kTenth <= b.time - b.flipTime) {
                    w.die(b, 101);
                    return;
                }
                b.move(b.at.x, line);
                hitGround(b, true);
                touchSide(b, false, 0);
                b.sliding = b.wasOnSlope = false;
                return;
            }
            if (!b.rising) {
                b.move(b.at.x, line);
                hitGround(b, false);
                touchSide(b, true, 0);
                b.wasOnSlope = false;
            }
        } else if (b.at.y > cut + 2790.f) {
            w.die(b, 102);
            return;
        }
        if (!legs || b.spider || dual) {
            // with two icons the edges count as they're drawn, and they may still be on their way
            // to their place: an edge that moves in pushes
            float const hi = dual ? w.highEdge() : w.highLine(),
                        lo = dual ? w.lowEdge() : w.lowLine(), over = hi - w.highLine(),
                        under = lo - w.lowLine(), top = hi - half + cut, low = half + lo - cut;
            // there, one on legs only lives through hitting its head for a moment after it was
            // turned over or changed
            auto const land = [&](bool head, bool on) {
                bool const bump = legs && dual && head,
                           fresh = (b.flipTime != 0 && kFifth > b.time - b.flipTime) ||
                                   (b.modeTime != 0 &&
                                    kFifth > b.time - static_cast<double>(b.modeTime));
                if (bump && !fresh) {
                    w.die(b, 106);
                    return false;
                }
                b.move(b.at.x, on ? top : low);
                if (bump) {
                    b.sliding = b.ground = false;
                    b.ySpeed = 0;
                } else if (!on || b.ySpeed > 0)
                    hitGround(b, head || (on ? over < -0.5f : under > 0.5f));
                touchSide(b, on ? b.down : !b.down, 0);
                if (on ? over < -0.5f && !(b.ySpeed < 0) : under > 0.5f && !(b.ySpeed > 0))
                    b.ySpeed = b.sign() * -5;
                b.wasOnSlope = false;
                return true;
            };
            if (b.at.y > top) {
                if (b.wasOnSlope && b.at.y > half + top) {
                    w.die(b, 103);
                    return;
                }
                if (!land(!b.down, true))
                    return;
            } else if (low > b.at.y) {
                if (b.wasOnSlope && low - half > b.at.y) {
                    w.die(b, 104);
                    return;
                }
                if (!land(b.down, false))
                    return;
            }
        }
        // what it touches is measured once, and again only after a slope or a teleport has moved it
        Rect p = b.box();
        std::vector<Thing const*> solids, spikes;
        int at = static_cast<int>(b.at.x / 100.f);
        if (at < 0)
            at = 0;
        auto const meets = [&](Thing const& t, Rect const& r) {
            if (t.radius > 0) {
                if (!inCircle(b.box(), t, false))
                    return false;
            } else if (r.minX() > p.maxX() || p.minX() > r.maxX() || r.minY() > p.maxY() ||
                       p.minY() > r.maxY())
                return false;
            return !t.turned || t.shape.hits(b.turned());
        };
        for (int i = at - 1; i <= at + 1; i++)
            if (i >= 0 && i < w.strips())
                for (Thing const* t : w.strip(i)) {
                    if (t->type == 7 || t->type == 39 || t->off)
                        continue;
                    if (t->type == 0 || t->type == 21) {
                        solids.push_back(t);
                        continue;
                    }
                    if (t->type == 2) {
                        spikes.push_back(t);
                        continue;
                    }
                    if (w.used(b, *t) || !meets(*t, t->type == 25 ? t->scaled(2, 2) : t->box))
                        continue;
                    touch(b, *t, dt, w);
                    if (t->type == 25 || t->type == 28)
                        p = b.box();
                }
        bool look = b.stood && b.pushing;
        p = b.box();
        for (size_t i = solids.size(); i--;) {
            Thing const& t = *solids[i];
            if (t.off)
                continue;
            if (look && t.grouped)
                look = !follows(b, t, dt);
            Rect const& r = t.box;
            if (r.minX() > p.maxX() || p.minX() > r.maxX() || r.minY() > p.maxY() ||
                p.minY() > r.maxY())
                continue;
            hitBlock(b, &t, {}, dt, w);
            p = b.box();
        }
        p = b.box();
        for (Thing const* t : spikes)
            if (!t->off && meets(*t, t->box)) {
                w.die(b, 105);
                return;
            }
        afterCollisions(b, dt, w);
    }
} // namespace gucci::legacy
