// Visual difficulty's scores (src/visual/scores.cpp), offline.
//   run_visual_tests            the made-up pictures below
//   run_visual_tests <folder>   the looks a game wrote (test key visual_dump)
//   run_visual_tests level <file> [name=number ...] [each] [why=<tick> ...]
//                               a level it measured (test key visual_measure)

#include "../src/visual/total.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using namespace gucci::visual;

static int g_fails = 0;
#define CHECK(cond, ...)                                   \
    do {                                                   \
        if (!(cond)) {                                     \
            ++g_fails;                                     \
            std::printf("FAIL line %d: %s   ", __LINE__, #cond); \
            std::printf(__VA_ARGS__);                      \
            std::printf("\n");                             \
        }                                                  \
    } while (0)

struct Color {
    int r, g, b;
};

// 640 x 360 at 1.125 pixels a unit: a cube icon at the left, a spike ahead.
static Shot picture(Color back, Color spike, Color icon, float covered = 0.f, bool checks = false) {
    Shot s;
    s.w = 640, s.h = 360;
    s.unit = 1.125f;
    s.iconX = 235.f, s.iconY = 230.f;
    s.rgba.assign(640 * 360 * 4, 255);
    s.ids.assign(640 * 360, 0);
    auto put = [&](int x, int y, Color c) {
        uint8_t* p = &s.rgba[(static_cast<size_t>(y) * 640 + x) * 4];
        p[0] = static_cast<uint8_t>(c.r), p[1] = static_cast<uint8_t>(c.g), p[2] = static_cast<uint8_t>(c.b);
    };
    for (int y = 0; y < 360; ++y)
        for (int x = 0; x < 640; ++x) {
            Color c = back;
            if (checks && ((x / 9 + y / 9) & 1))
                c = {255 - back.r, 255 - back.g, 255 - back.b};
            put(x, y, c);
        }
    s.things.push_back({-1, Kind::Icon, 0, 0, 30, 30});
    s.things.push_back({7, Kind::Hazard, 0, 0, 30, 30});
    for (int y = 214; y < 247; ++y)
        for (int x = 219; x < 252; ++x) {
            if (x > 230 && x < 240 && y > 225 && y < 235)
                continue;  // a hole: filled
            put(x, y, icon);
            s.ids[static_cast<size_t>(y) * 640 + x] = 1;
        }
    for (int y = 214; y < 247; ++y) {
        int const half = (y - 214) / 2;
        for (int x = 330 - half; x <= 330 + half; ++x) {
            if (y < 247 - covered * 33.f)
                put(x, y, spike);
            s.ids[static_cast<size_t>(y) * 640 + x] = 2;
        }
    }
    return s;
}

static Seen const* find(Scores const& r, Kind k) {
    for (auto const& t : r.things)
        if (t.kind == k)
            return &t;
    return nullptr;
}

static Scores once(Shot const& s, Model const& m = {}) {
    Before b;
    return score(s, m, b);
}

static bool load(std::string const& path, Shot& s) {
    std::ifstream f(path, std::ios::binary);
    std::string b((std::istreambuf_iterator<char>(f)), {});
    if (b.size() < 8 || b.compare(0, 4, "GBVS") != 0)
        return false;
    uint32_t n = 0;
    std::memcpy(&n, b.data() + 4, 4);
    std::string const head = b.substr(8, n);
    auto num = [&](char const* key) {
        auto at = head.find("\"" + std::string(key) + "\":");
        return at == std::string::npos ? 0.0 : std::atof(head.c_str() + at + std::strlen(key) + 3);
    };
    s = {};
    s.w = static_cast<int>(num("w")), s.h = static_cast<int>(num("h"));
    s.tick = static_cast<uint32_t>(num("tick"));
    s.percent = static_cast<float>(num("percent"));
    s.unit = static_cast<float>(num("unit"));
    s.iconX = static_cast<float>(num("iconX")), s.iconY = static_cast<float>(num("iconY"));
    s.speed = static_cast<float>(num("speed"));
    // [[uid,kind,x,y,w,h],...]
    for (size_t at = head.find("\"things\":[") + 10; at < head.size() && head[at] != ']';) {
        double v[6] = {};
        ++at;
        for (double& d : v) {
            char* end = nullptr;
            d = std::strtod(head.c_str() + at, &end);
            at = static_cast<size_t>(end - head.c_str()) + 1;
        }
        s.things.push_back({static_cast<int32_t>(v[0]), static_cast<Kind>(static_cast<int>(v[1]))});
        if (at < head.size() && head[at] == ',')
            ++at;
    }
    size_t const px = static_cast<size_t>(s.w) * s.h, o = 8 + n;
    if (b.size() < o + px * 6)
        return false;
    s.rgba.assign(b.begin() + o, b.begin() + o + px * 4);
    s.ids.resize(px);
    std::memcpy(s.ids.data(), b.data() + o + px * 4, px * 2);
    return true;
}

// The hours by the book: std::erfc over the whole level at each of very many
// moments, each a little further into the player's practice than the last.
static double bookHours(std::vector<lstar::Input> const& in, std::vector<ClickSeen> const& seen, double tps, Model const& m) {
    double const step = 1.003;
    double beaten = 0.0;
    for (double h = 1e-4; h < 1e5; h *= step) {
        double const off = 1.0 / (m.firstHour * std::pow(h * std::sqrt(step), m.practice));
        double pass = 1.0, lasts = 0.0, t = 0.0;
        for (size_t i = 0; i < in.size(); ++i) {
            double const half = in[i].m_frames / tps / 2.0;
            double const hit = seen[i].chance * std::erf(half / off / std::sqrt(2.0)) +
                               (1.0 - seen[i].chance) * std::erf(half / (off * m.blind) / std::sqrt(2.0));
            double const at = in[i].m_frame / tps;
            lasts += pass * (at - t);
            t = at, pass *= hit;
        }
        double const more = h * (step - 1.0) * 3600.0 / (lasts + m.respawn) * pass;
        if (beaten + more >= 1.0)
            return h * (1.0 + (step - 1.0) * (1.0 - beaten) / more);
        beaten += more;
    }
    return 1e5;
}

// "name=value": one of the model's numbers.
static bool set(Model& m, std::string const& a) {
    auto const eq = a.find('=');
    if (eq != std::string::npos)
        for (auto const& [name, at] : kModelNumbers)
            if (a.compare(0, eq, name) == 0 && std::strlen(name) == eq) {
                m.*at = std::strtof(a.c_str() + eq + 1, nullptr);
                return true;
            }
    return false;
}

// A level measured in the game (visual_measure "go <file>"): its looks, then
// Calculate's windows. Prints the total, and each click with a second name.
static int measured(char const* path, int argc, char** argv) {
    Model m;
    bool each = false;
    std::vector<uint32_t> why;
    for (int i = 3; i < argc; ++i) {
        std::string const a = argv[i];
        if (a.starts_with("why="))
            why.push_back(static_cast<uint32_t>(std::strtoul(a.c_str() + 4, nullptr, 10)));
        else if (!set(m, a))
            each = true;
    }
    std::ifstream f(path);
    std::vector<Look> looks;
    std::vector<lstar::Input> inputs;
    std::map<uint32_t, std::vector<Hit>> hits;
    double tps = 240.0;
    std::string line;
    while (std::getline(f, line)) {
        std::istringstream in(line.size() > 2 ? line.substr(2) : "");
        if (line[0] == 'L') {
            Look l;
            size_t tracks = 0, others = 0;
            in >> l.tick >> l.seconds >> l.percent >> l.dark >> l.flash;
            for (auto& i : l.icon)
                in >> i.x >> i.y >> i.there;
            in >> tracks >> others;
            l.tracks.resize(tracks), l.others.resize(others);
            for (auto& t : l.tracks) {
                int kind = 0, v = 0, o = 0, c = 0;
                f >> t.uid >> kind >> v >> o >> c >> t.x >> t.y >> t.w >> t.h;
                for (auto& side : t.side) {
                    int one = 0;
                    f >> one;
                    side = static_cast<uint8_t>(one);
                }
                t.kind = static_cast<Kind>(kind);
                t.visible = static_cast<uint8_t>(v), t.standsOut = static_cast<uint8_t>(o), t.clutter = static_cast<uint8_t>(c);
            }
            for (auto& u : l.others)
                f >> u;
            looks.push_back(std::move(l));
            f.ignore(1 << 20, '\n');
        } else if (line[0] == 'S') {
            in >> tps;
            inputs.clear(), hits.clear();
        } else if (line[0] == 'H') {
            uint32_t tick = 0;
            Hit h;
            in >> tick >> h.uid >> h.side >> h.tick;
            hits[tick].push_back(h);
        } else if (line[0] == 'I') {
            auto& i = inputs.emplace_back();
            in >> i.m_frame >> i.m_frames >> i.m_input >> i.m_ignored;
        }
    }
    std::vector<Asked> asked;
    for (auto const& i : inputs)
        asked.push_back({i.m_frame, hits[i.m_frame]});
    auto const seen = seenInTime(looks, asked, m);
    auto const level = levelOf(inputs, seen, tps, m);
    double mean = 0.0, low = 0.0;
    for (auto const& c : seen)
        mean += c.chance, low += c.chance < 0.5f;
    double const n = std::max<double>(1.0, static_cast<double>(seen.size()));
    std::printf("%s | looks %d clicks %d | hours %.3f plain %.3f attempts %.0f | seen: mean %.3f, under half %.0f%%\n", path,
                static_cast<int>(looks.size()), static_cast<int>(inputs.size()), level.hours, level.plain, level.attempts,
                mean / n, low / n * 100.0);
    if (each)
        for (auto const& c : level.clicks)
            std::printf("C %u seen %.3f covered %.2f blends %.2f clutter %.2f dark %.2f flash %.2f late %.2f hours %.3f "
                        "plain %.3f nats %.3f timing %.3f\n",
                        c.tick, c.seen.chance, c.seen.covered, c.seen.blends, c.seen.clutter, c.seen.dark, c.seen.flash,
                        c.seen.late, c.hours, c.plain, c.nats, c.timing);
    char const* const kinds[] = {"none", "spike", "block", "orb", "pad", "portal", "icon"};
    char const* const sides[] = {"up", "down", "left", "right", ""};
    for (uint32_t const tick : why) {
        auto causes = causesOf(looks, {tick, hits[tick]}, m);
        auto const costs = [](Cause const& c) { return c.weight * -std::log(std::max(c.chance, 1e-3f)); };
        std::sort(causes.begin(), causes.end(), [&](Cause const& a, Cause const& b) { return costs(a) > costs(b); });
        std::printf("click %u: %d things\n", tick, static_cast<int>(causes.size()));
        for (size_t i = 0; i < causes.size() && i < 9; ++i) {
            auto const& c = causes[i];
            Track one;
            for (auto const& l : looks)
                for (auto const& t : l.tracks)
                    if (t.uid == c.uid)
                        one = t;
            std::printf("  %6d %-6s %-5s at %8.1f %6.1f size %5.1f %5.1f | in %.2f s | chance %.3f "
                        "covered %.2f blends %.2f clutter %.2f dark %.2f flash %.2f late %.2f\n",
                        c.uid, static_cast<size_t>(one.kind) < std::size(kinds) ? kinds[static_cast<size_t>(one.kind)] : "?",
                        sides[c.side], one.x, one.y, one.w, one.h, c.when, c.chance, c.why.covered,
                        c.why.blends, c.why.clutter, c.why.dark, c.why.flash, c.why.late);
        }
    }
    return 0;
}

static Track track(int32_t uid, Kind kind, float x, float y, float size) {
    Track t;
    t.uid = uid, t.kind = kind, t.visible = 255, t.standsOut = 255;
    t.x = x, t.y = y, t.w = t.h = size;
    return t;
}

// Looks at a run to the right at 311.58 units a second over one spike.
static std::vector<Look> run(float shownFrom, bool scored = true) {
    std::vector<Look> out;
    for (int i = 0; i < 48; ++i) {
        Look l;
        l.tick = static_cast<uint32_t>(i * 20);
        l.seconds = i / 12.f;
        l.icon[0].x = l.seconds * 311.58f, l.icon[0].y = 105.f, l.icon[0].there = true;
        l.tracks.push_back(track(-1, Kind::Icon, l.icon[0].x, 105.f, 30.f));
        // The icon is at it after 2 seconds.
        if (l.seconds >= shownFrom && scored)
            l.tracks.push_back(track(7, Kind::Hazard, 623.f, 105.f, 10.f));
        else if (!scored)
            l.others.push_back(7);
        out.push_back(l);
    }
    for (auto& l : out)
        std::sort(l.tracks.begin(), l.tracks.end(), [](Track const& a, Track const& b) { return a.uid < b.uid; });
    return out;
}

// A platform of three blocks with one more under its middle, seen from above:
// the tops are bright, everything else is as dark as the background.
static void solids() {
    Color const night{20, 20, 40}, white{255, 255, 255};
    Shot s = picture(night, white, {60, 220, 60});
    s.speed = 311.58f * s.unit;
    s.things.clear();
    s.things.push_back({-1, Kind::Icon, 0, 0, 30, 30});
    for (auto& id : s.ids)
        id = id == 1 ? 1 : 0;
    int const side = 34;
    auto block = [&](int32_t uid, int x0, int y0, bool lit) {
        s.things.push_back({uid, Kind::Block, 0, 0, 30, 30});
        for (int y = y0; y < y0 + side; ++y)
            for (int x = x0; x < x0 + side; ++x) {
                Color const c = lit && y < y0 + 3 ? white : night;
                for (int k = 0; k < 3; ++k)
                    s.rgba[(static_cast<size_t>(y) * 640 + x) * 4 + k] = static_cast<uint8_t>(k == 0 ? c.r : k == 1 ? c.g : c.b);
                s.ids[static_cast<size_t>(y) * 640 + x] = static_cast<uint16_t>(s.things.size());
            }
    };
    for (int i = 0; i < 3; ++i)
        block(20 + i, 252 + i * side, 247, true);
    block(30, 252 + side, 247 + side, false);
    auto const r = once(s);
    auto const of = [&](int32_t uid) -> Track const* {
        for (auto const& t : r.tracks)
            if (t.uid == uid)
                return &t;
        return nullptr;
    };
    auto const* mid = of(21);
    CHECK(mid && of(20) && of(22), "the platform is scored");
    if (!mid || !of(20) || !of(22))
        return;
    CHECK(mid->side[Up] > 230 && mid->side[Up] != Track::kClosed, "its top shows: %d", mid->side[Up]);
    CHECK(mid->side[Down] == Track::kClosed && mid->side[Left] == Track::kClosed && mid->side[Right] == Track::kClosed,
          "what touches another block has no side: %d %d %d", mid->side[Down], mid->side[Left], mid->side[Right]);
    CHECK(of(20)->side[Left] != Track::kClosed && of(20)->side[Down] < 60, "the first one's front, its dark underside: %d %d",
          of(20)->side[Left], of(20)->side[Down]);
    for (auto const& [uid, i] : r.of)
        if (uid == 21 || uid == 22)
            CHECK(r.things[i].visible > 0.95f, "only the sides toward the icon count: %.2f", r.things[i].visible);
    // Into its top from above: nothing that's hard to see. Into the same
    // blocks from below: they're dark there.
    auto const into = [&](Hit hit) {
        std::vector<Look> out;
        for (int i = 0; i < 36; ++i) {
            Look l;
            l.tick = static_cast<uint32_t>(i * 20), l.seconds = i / 12.f;
            l.icon[0].x = l.seconds * 311.58f, l.icon[0].y = 135.f, l.icon[0].there = true;
            l.tracks.push_back(track(-1, Kind::Icon, l.icon[0].x, 135.f, 30.f));
            for (int k = 0; k < 3; ++k) {
                Track t = track(20 + k, Kind::Block, 600.f + k * 30.f, 105.f, 30.f);
                t.side[Up] = 254, t.side[Down] = k == 1 ? Track::kClosed : 10, t.side[Right] = k == 2 ? 10 : Track::kClosed;
                l.tracks.push_back(t);
            }
            out.push_back(l);
        }
        return seenInTime(out, {{460, {hit}}}, Model{})[0].chance;
    };
    CHECK(into({21, Up, 470}) > 0.95f, "its bright top: %.3f", into({21, Up, 470}));
    CHECK(into({20, Down, 470}) < 0.1f, "its dark underside: %.3f", into({20, Down, 470}));
    CHECK(into({21, Down, 470}) > 0.95f, "a side with something right against it isn't one: %.3f", into({21, Down, 470}));
    CHECK(into({20, Hit::kWhole, 470}) > 0.95f, "half of it shows, and that's enough: %.3f", into({20, Hit::kWhole, 470}));
}

static void totals() {
    Model m;
    m.glance = 0.25f;  // three of the looks here, a twelfth of a second apart
    float const clear = chanceOf(m, 1.f, 1.f, 0.f, 0.f, 0.f);
    // The click is at 1.75 seconds, what it hits a quarter of a second later:
    // it has to be seen by 1.6.
    auto const one = [&](std::vector<Look> const& looks, std::vector<Hit> hits, uint32_t tick = 420) {
        return seenInTime(looks, {{tick, std::move(hits)}}, m)[0];
    };
    Hit const spike{7, Hit::kWhole, 480};
    CHECK(std::abs(one(run(0.f), {spike}).chance - clear) < 0.02f, "in view all along: %.3f", one(run(0.f), {spike}).chance);
    CHECK(std::abs(one(run(1.4f), {spike}).chance - clear) < 0.02f, "long enough to take it in: %.3f",
          one(run(1.4f), {spike}).chance);
    float const late = one(run(1.55f), {spike}).chance;
    CHECK(late < 0.65f && late > 0.1f, "for a moment only: %.3f", late);
    CHECK(one(run(1.55f), {spike}).late > 0.4f, "and it says so");
    CHECK(one(run(1.65f), {spike}).chance < 0.1f, "there too late to see: %.3f", one(run(1.65f), {spike}).chance);
    CHECK(one(run(1.65f), {}).chance > clear - 0.02f, "a click that hits nothing isn't about it");
    CHECK(one(run(9.f), {spike}).chance > clear - 0.02f, "nor what's never in the picture: it can't be judged");
    CHECK(one(run(0.f, false), {spike}).chance > clear - 0.02f, "what couldn't be scored doesn't count");
    // In the picture from `from` on, but only scored from `scored` on.
    auto const partly = [&](float from, float scored) {
        auto looks = run(scored);
        for (auto& l : looks)
            if (l.seconds >= from && l.seconds < scored)
                l.others.push_back(7);
        return one(looks, {spike});
    };
    CHECK(partly(1.1f, 1.7f).chance > clear - 0.02f, "in the picture long enough, never scored: it can't be judged");
    CHECK(partly(1.1f, 1.55f).chance > clear - 0.02f && partly(1.1f, 1.55f).late < 0.05f,
          "in the picture long enough, scored for a moment: that's how it looks, and it isn't late: %.3f",
          partly(1.1f, 1.55f).chance);
    CHECK(partly(1.55f, 1.7f).chance < 0.65f && partly(1.55f, 1.7f).late > 0.4f, "never scored, but it came late: %.3f",
          partly(1.55f, 1.7f).chance);
    CHECK(one(run(1.1f), {spike}, 240).chance > clear - 0.02f, "hit a second later: it can still be seen after the click");
    CHECK(one(run(1.4f), {spike}, 240).chance < 0.1f, "but not any time after it");
    CHECK(one(run(1.9f), {{7, Hit::kWhole, 485}}, 0).chance > clear - 0.02f, "over two seconds later isn't about it");
    // With something else in every look (at the click the icon is at 545), or
    // the icon itself out of sight.
    auto const with = [](std::vector<Look> looks, Track more) {
        for (auto& l : looks) {
            l.tracks.push_back(more);
            std::sort(l.tracks.begin(), l.tracks.end(), [](Track const& a, Track const& b) { return a.uid < b.uid; });
        }
        return looks;
    };
    auto const hidden = [](Track t) {
        t.visible = 0;
        return t;
    };
    Track const orb = track(9, Kind::Orb, 545.f, 105.f, 36.f), second = track(8, Kind::Hazard, 623.f, 165.f, 10.f);
    Hit const other{8, Hit::kWhole, 484};
    float const noOrb = one(with(run(0.f), hidden(orb)), {spike}).chance;
    CHECK(noOrb > 0.05f && noOrb < 0.25f, "an orb it's for that doesn't show: %.3f", noOrb);
    CHECK(one(with(run(0.f), hidden(orb)), {spike}, 300).chance > clear - 0.02f, "but not one it's nowhere near");
    float const noSpike = one(with(with(run(0.f), orb), hidden(second)), {other}).chance;
    CHECK(noSpike > 0.75f && noSpike < 0.9f, "the orb shows, what it hits without it doesn't: %.3f", noSpike);
    float const half = one(with(run(0.f), hidden(second)), {spike, other}).chance;
    CHECK(half > 0.45f && half < 0.55f, "one of the two it's between: %.3f", half);
    CHECK(one(with(run(0.f), second), {spike, other}).chance > clear - 0.02f, "or both");
    auto dark = run(0.f);
    for (auto& l : dark)
        for (auto& t : l.tracks)
            if (t.kind == Kind::Icon)
                t.visible = 0;
    auto const lost = one(dark, {spike});
    CHECK(lost.chance < 0.05f && lost.covered > 0.9f, "nothing helps when the icon can't be seen: %.3f, covered %.2f",
          lost.chance, lost.covered);
    // In a 2-player level only the icon it's for.
    auto both = run(0.f);
    for (auto& l : both) {
        l.icon[1] = l.icon[0];
        l.tracks.push_back(hidden(track(-2, Kind::Icon, l.icon[0].x, 105.f, 30.f)));
        std::sort(l.tracks.begin(), l.tracks.end(), [](Track const& a, Track const& b) { return a.uid < b.uid; });
    }
    auto const whose = [&](int icon) { return seenInTime(both, {{420, {spike}, icon}}, m)[0].chance; };
    CHECK(whose(0) > clear - 0.02f && whose(1) < 0.05f && whose(-1) < 0.05f, "whose click it is: %.3f %.3f %.3f", whose(0),
          whose(1), whose(-1));
    CHECK(one(run(0.f), {spike}).blends < 0.05f && one(run(0.f), {spike}).clutter < 0.05f, "nothing's against what's seen");

    // How wide a window counts, whatever a run was told to look through.
    auto const frames = [](double n, int64_t low, int64_t high, bool early, bool late, bool stopped = false,
                           double tps = 240.0) {
        return countedFrames({n, low, high, early, late, stopped}, tps);
    };
    CHECK(frames(5, -2, 2, false, false) == 5.0, "as counted");
    CHECK(frames(17, -8, 8, true, true) == 29.0 && frames(29, -14, 14, true, true) == 29.0 &&
              frames(61, -30, 30, true, true) == 29.0,
          "good as far as it looked, however far that was");
    CHECK(frames(11, -2, 8, false, true) == 17.0 && frames(17, -2, 14, false, true) == 17.0, "one end of it found");
    CHECK(frames(12, 0, 11, false, false, true) == 29.0, "stopped at Max window");
    CHECK(frames(29, -14, 14, true, true, false, 480.0) == 57.0 && frames(10, -4, 5, false, false, false, 480.0) == 10.0 &&
              frames(13, -6, 6, true, true, false, 60.0) == 8.0,
          "as long at any TPS");

    // The hours a very good player needs, against the book.
    std::vector<lstar::Input> in;
    for (uint32_t i = 1; i <= 60; ++i)
        in.push_back({i * 97, 2.0 + (i * 7) % 11, i, false});
    std::vector<ClickSeen> all(in.size());
    auto const close = [](double a, double b, double part) { return std::abs(a - b) <= part * b; };
    auto const eyes = levelOf(in, all, 240.0, m);
    CHECK(close(eyes.hours, bookHours(in, all, 240.0, m), 0.01) && eyes.hours > 0.5f, "all in sight: %.3f, by the book %.3f",
          eyes.hours, bookHours(in, all, 240.0, m));
    CHECK(eyes.hours == eyes.plain && eyes.attempts > 100.f, "nothing hidden, nothing on top: %.4f %.4f", eyes.hours, eyes.plain);
    for (auto& c : all)
        c.chance = 0.f;
    auto const blind = levelOf(in, all, 240.0, m);
    Model shaky = m;
    shaky.firstHour /= m.blind;
    CHECK(close(blind.hours, levelOf(in, std::vector<ClickSeen>(in.size()), 240.0, shaky).hours, 0.001),
          "nothing in sight: as a player that much less precise");
    CHECK(blind.plain == eyes.plain && blind.hours > 1.5f * eyes.hours, "%.3f in plain sight, %.3f in none", blind.plain, blind.hours);
    float last = eyes.hours;
    for (float const p : {0.99f, 0.9f, 0.6f, 0.2f}) {
        for (auto& c : all)
            c.chance = p;
        auto const some = levelOf(in, all, 240.0, m);
        CHECK(some.hours > last, "worse to see is harder: %.3f after %.3f", some.hours, last);
        CHECK(close(some.hours, bookHours(in, all, 240.0, m), 0.01), "%.2f seen: %.3f, by the book %.3f", p, some.hours,
              bookHours(in, all, 240.0, m));
        float before = 0.f;
        for (auto const& c : some.clicks) {
            CHECK(c.nats >= c.timing - 1e-6f && c.hours >= c.plain && c.hours >= before,
                  "no click makes it easier: %.5f %.5f, %.4f %.4f after %.4f", c.nats, c.timing, c.hours, c.plain, before);
            before = c.hours;
        }
        CHECK(some.clicks.size() == in.size() && some.clicks.back().hours == some.hours, "every click has its share");
        last = some.hours;
    }
    // Twice, three times in a row: harder than as many times as hard. A
    // longer way there costs time, too, and one frame less room a lot.
    auto const again = [&](int times, uint32_t later, double less) {
        std::vector<lstar::Input> many;
        for (int k = 0; k < times; ++k)
            for (auto one : in) {
                one.m_frame += later + k * 6000u, one.m_input += k * 60u, one.m_frames -= less;
                many.push_back(one);
            }
        return levelOf(many, std::vector<ClickSeen>(many.size()), 240.0, m).hours;
    };
    CHECK(again(1, 0, 0) == eyes.hours, "the same twice is the same: %.5f %.5f", again(1, 0, 0), eyes.hours);
    CHECK(again(2, 0, 0) > 2.f * eyes.hours && again(3, 0, 0) > 1.5f * again(2, 0, 0), "in a row: %.2f %.2f %.2f", eyes.hours,
          again(2, 0, 0), again(3, 0, 0));
    CHECK(again(1, 4800, 0) > 1.2f * eyes.hours && again(1, 0, 1.0) > 1.5f * eyes.hours, "further, tighter: %.2f %.2f of %.2f",
          again(1, 4800, 0), again(1, 0, 1.0), eyes.hours);
    {   // One Calculate couldn't measure costs nothing.
        auto with = in;
        with.insert(with.begin() + 20, {in[19].m_frame + 10, 1.0, 20, true});
        CHECK(close(levelOf(with, std::vector<ClickSeen>(with.size()), 240.0, m).hours, eyes.hours, 1e-4), "one that doesn't count");
    }
    // A tenth of the frames can't be hit by anyone: no number, and no crash.
    std::vector<lstar::Input> machine;
    for (uint32_t i = 1; i <= 3000; ++i)
        machine.push_back({i * 20, 0.1, i, false});
    auto const never = levelOf(machine, std::vector<ClickSeen>(machine.size()), 240.0, m);
    CHECK(never.hours >= kNever && std::isfinite(never.hours) && std::isfinite(never.attempts), "nobody: %.1f", never.hours);
    CHECK(!levelOf({}, {}, 240.0, m), "nothing to add up");

    CHECK(inWords(0.f) == "under a minute" && inWords(0.017f) == "1 minute" && inWords(0.52f) == "31 minutes" &&
              inWords(1.6f) == "1.6 hours" && inWords(9.97f) == "10 hours" && inWords(131.6f) == "132 hours" && inWords(1480.f) == "1,480 hours" && inWords(20000.f) == "over 10,000 hours",
          "%s, %s, %s", inWords(0.f).c_str(), inWords(9.97f).c_str(), inWords(20000.f).c_str());
    CHECK(about(0.f) == "1" && about(7.4f) == "7" && about(125.f) == "130" && about(15136.f) == "15,000" && about(598341.f) == "600,000",
          "%s, %s, %s", about(125.f).c_str(), about(15136.f).c_str(), about(598341.f).c_str());
    CHECK(inShort(0.f) == "0 min" && inShort(0.52f) == "31 min" && inShort(8.44f) == "8.4 h" &&
              inShort(20000.f) == "10,000+ h", "%s", inShort(8.44f).c_str());

    // Over the level's time: all of every click's nats, and only where it is.
    for (size_t i = 0; i < all.size(); ++i)
        all[i].chance = i == 30 ? 0.1f : 1.f, all[i].percent = i * 100.f / all.size();
    auto const lone = levelOf(in, all, 240.0, m);
    auto const curve = curveOf(lone);
    double area = 0.0, seeing = 0.0, nats = 0.0, timing = 0.0;
    for (size_t i = 0; i < curve.timing.size(); ++i)
        area += (curve.timing[i] + curve.visuals[i]) / Curve::kPerSecond, seeing += curve.visuals[i] / Curve::kPerSecond;
    for (auto const& c : lone.clicks)
        nats += c.nats, timing += c.timing;
    CHECK(std::abs(area - nats) < nats * 0.02, "the curve holds every click: %.4f of %.4f", area, nats);
    CHECK(std::abs(seeing - (nats - timing)) < (nats - timing) * 0.02, "and how much is seeing: %.4f of %.4f", seeing,
          nats - timing);
    CHECK(curve.visualsAt[100] > 0.02f && curve.visualsAt[20] < 1e-6f && curve.visualsAt[180] < 1e-6f,
          "the one that can't be seen is in the middle: %.3f", curve.visualsAt[100]);
    CHECK(*std::max_element(curve.timingAt.begin(), curve.timingAt.end()) <= 1.f, "1 is the hardest spot");
    CHECK(!lone.at(0) && lone.at(in[4].m_frame) && lone.at(in[4].m_frame)->tick == in[4].m_frame &&
              lone.at(in[4].m_frame + 1)->tick == in[4].m_frame && lone.at(1000000)->hours == lone.hours,
          "where a run is in the level");
    CHECK(curveOf({}).timing.empty(), "nothing measured, nothing drawn");

    // What a number says next to levels everybody knows.
    Known const some[] = {{"Stereo Madness", 0.5f}, {"Bloodbath", 12.f}, {"Kenos", 132.f}};
    CHECK(comparedTo(0.2f, some) == "Easier than Stereo Madness (30 minutes)", "%s", comparedTo(0.2f, some).c_str());
    CHECK(comparedTo(30.f, some) == "Between Bloodbath (12 hours) and Kenos (132 hours)", "%s", comparedTo(30.f, some).c_str());
    CHECK(comparedTo(12.5f, some) == "About as hard as Bloodbath (12 hours)", "%s", comparedTo(12.5f, some).c_str());
    CHECK(comparedTo(400.f, some) == "Harder than Kenos (132 hours)", "%s", comparedTo(400.f, some).c_str());
    CHECK(comparedTo(0.f, some).empty() && comparedTo(100.f, {}).empty(), "nothing to say");
    auto const ours = knownLevels();
    CHECK(std::is_sorted(ours.begin(), ours.end(), [](Known const& a, Known const& b) { return a.hours < b.hours; }),
          "easiest first");
}

int main(int argc, char** argv) {
    if (argc > 2 && std::strcmp(argv[1], "level") == 0)
        return measured(argv[2], argc, argv);
    if (argc > 1) {
        std::vector<std::string> files;
        for (auto const& e : std::filesystem::directory_iterator(argv[1]))
            files.push_back(e.path().string());
        std::sort(files.begin(), files.end());
        Before b;
        double sum = 0.0, ms = 0.0, v = 0.0, so = 0.0, c = 0.0, d = 0.0, fl = 0.0;
        std::vector<float> all;
        Model m;
        for (int i = 2; i < argc; ++i)
            (void)set(m, argv[i]);
        for (auto const& f : files) {
            Shot s;
            if (!load(f, s))
                continue;
            auto const t0 = std::chrono::steady_clock::now();
            auto const r = score(s, m, b);
            ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            all.push_back(r.difficulty);
            sum += r.difficulty, v += r.visible, so += r.standsOut, c += r.clutter, d += r.dark, fl += r.flash;
            if (argc > 2 && std::strcmp(argv[2], "each") == 0)
                for (auto const& t : r.things)
                    std::printf("%u %d %d %d %d %d visible %.2f standsOut %.2f clutter %.2f dark %.2f chance %.3f weight %.2f\n", r.tick,
                                static_cast<int>(t.kind), t.x0, t.y0, t.x1, t.y1, t.visible, t.standsOut, t.clutter,
                                r.dark, t.chance, t.weight);
            if (argc > 2)
                std::printf("tick %u now %.3f visible %.2f stands out %.2f clutter %.2f dark %.2f flash %.2f\n", r.tick,
                            r.difficulty, r.visible, r.standsOut, r.clutter, r.dark, r.flash);
        }
        double const n = std::max<double>(1.0, static_cast<double>(all.size()));
        std::sort(all.begin(), all.end());
        std::printf("%s: %d looks, mean %.2f median %.2f p90 %.2f | visible %.2f stands out %.2f clutter %.2f dark %.2f "
                    "flash %.2f | %.1f ms a look\n",
                    argv[1], static_cast<int>(all.size()), sum / n, all.empty() ? 0.f : all[all.size() / 2],
                    all.empty() ? 0.f : all[static_cast<size_t>((all.size() - 1) * 0.9)], v / n, so / n, c / n, d / n, fl / n,
                    ms / n);
        return 0;
    }

    Color const night{20, 20, 40}, white{255, 255, 255}, green{60, 220, 60};
    auto const plain = once(picture(night, white, green));
    auto const* spike = find(plain, Kind::Hazard);
    auto const* icon = find(plain, Kind::Icon);
    CHECK(spike && icon, "both are found");
    if (!spike || !icon)
        return 1;
    CHECK(spike->visible > 0.95f && icon->visible > 0.95f, "%.2f %.2f", spike->visible, icon->visible);
    CHECK(spike->standsOut > 0.7f, "%.2f", spike->standsOut);
    CHECK(spike->chance > 0.9f, "%.2f", spike->chance);
    CHECK(spike->weight > 0.95f && icon->weight == Model{}.iconWeight, "%.2f %.2f", spike->weight, icon->weight);
    CHECK(icon->x0 == 219 && icon->x1 == 252 && icon->y0 == 214 && icon->y1 == 247, "the icon is one shape");
    CHECK(plain.difficulty < 0.15f, "%.2f", plain.difficulty);

    auto const hidden = once(picture(night, night, green));
    CHECK(find(hidden, Kind::Hazard)->visible < 0.02f, "%.2f", find(hidden, Kind::Hazard)->visible);
    CHECK(find(hidden, Kind::Hazard)->chance < 0.1f, "%.2f", find(hidden, Kind::Hazard)->chance);
    CHECK(hidden.difficulty > plain.difficulty * 5.f, "%.2f %.2f", hidden.difficulty, plain.difficulty);

    float const half = find(once(picture(night, white, green, 0.5f)), Kind::Hazard)->visible;
    CHECK(half > 0.15f && half < 0.75f, "half covered: %.2f", half);

    auto const busy = once(picture({130, 40, 160}, {150, 60, 170}, green, 0.f, true));
    CHECK(busy.clutter > plain.clutter + 0.3f, "%.2f %.2f", busy.clutter, plain.clutter);
    CHECK(busy.difficulty > plain.difficulty, "%.2f %.2f", busy.difficulty, plain.difficulty);

    auto const black = once(picture({2, 2, 2}, {30, 30, 30}, {28, 28, 28}));
    CHECK(black.dark > 0.7f && plain.dark > black.dark - 1.f, "%.2f", black.dark);
    CHECK(once(picture({200, 200, 200}, {20, 20, 20}, green)).dark == 0.f, "a bright level isn't dark");

    Before b;
    Model const m;
    (void)score(picture(night, white, green), m, b);
    CHECK(score(picture(night, white, green), m, b).flash < 0.001f, "nothing changed");
    CHECK(score(picture(white, night, green), m, b).flash > 0.9f, "night to white is a flash");

    auto const again = once(picture(night, white, green));
    CHECK(std::memcmp(&again.difficulty, &plain.difficulty, 4) == 0, "the same look gives the same number");
    Model off;
    off.clutter = 0.f;
    CHECK(once(picture({130, 40, 160}, {150, 60, 170}, green, 0.f, true), off).difficulty < busy.difficulty,
          "a score can be left out");
    Shot none;
    CHECK(once(none).things.empty() && once(none).difficulty == 0.f, "no picture");

    solids();
    totals();

    std::printf(g_fails ? "%d visual checks FAILED\n" : "All visual difficulty tests passed\n", g_fails);
    return g_fails ? 1 : 0;
}
