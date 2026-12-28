// GBR6 sub-tick section round trip (SCBF offsets, 2026-09-27), the TPS
// section (Macro Tools, 2026-10-03), the encoder keeping each input's
// button, and autoclick runs past 65,535 clicks (2026-10-28). Run by
// run_tests.bat, outside the game. Built /O2 /MD like the mod: with cl's
// defaults (static CRT, no optimisation) this toolchain fast-fails inside the
// very first vector::insert in serialize(), which the mod runs on every save.
#include "core/gbr6_format.hpp"
#include "core/running_tick.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

using namespace gucci;

static int fails = 0;
#define CHECK(c)                                                  \
    do {                                                          \
        if (!(c)) {                                               \
            std::printf("FAIL line %d: %s\n", __LINE__, #c);      \
            fails++;                                              \
        }                                                         \
    } while (0)

static GBR6File make(bool deaths, bool subticks) {
    GBR6Header hdr;
    hdr.tps = 240.f;
    hdr.name = "t";
    std::vector<GBR6Input> p1 = {{10, 1, true}, {20, 1, false}, {30, 1, true}, {31, 1, false}};
    std::vector<GBR6Input> p2 = {{15, 1, true, true}, {25, 1, false, true}};
    auto f = GBR6File::fromInputs(hdr, p1, p2);
    if (deaths) {
        f.deaths.push_back({40, 10});
        f.header.flags |= GBR6_HAS_DEATHS;
    }
    if (subticks) {
        f.subticks.push_back({10, 1, true, false, 0.25});
        f.subticks.push_back({25, 1, false, true, 0.8125});
        f.subticks.push_back({31, 1, false, false, 0.5});
        f.header.flags |= GBR6_HAS_SUBTICK;
    }
    return f;
}

// A macro's inputs, in words: "20:P" a press on tick 20's edge, "20:R.3" a
// release 0.3 into it, the second player's in small letters.
using Actions = std::vector<gb::Action>;
static std::string shown(Actions const& all) {
    std::string out;
    for (auto const& a : all) {
        char text[48];
        std::snprintf(text, sizeof text, "%s%u:%c", out.empty() ? "" : " ", a.m_frame,
                      a.m_player2 ? (a.m_holding ? 'p' : 'r') : (a.m_holding ? 'P' : 'R'));
        out += text;
        if (a.m_subtick > 0.0) {
            std::snprintf(text, sizeof text, "%g", a.m_subtick);
            out += text + 1;
        }
    }
    return out;
}
static Actions inputs(char const* words) {
    Actions out;
    for (char const* w = words; *w; w = std::strchr(w, ' ') ? std::strchr(w, ' ') + 1 : w + std::strlen(w)) {
        gb::Action a;
        a.m_frame = static_cast<uint32_t>(std::strtoul(w, nullptr, 10));
        char const* what = std::strchr(w, ':') + 1;
        a.m_holding = *what == 'P' || *what == 'p';
        a.m_player2 = *what == 'p' || *what == 'r';
        a.m_subtick = what[1] == '.' ? std::strtod(what + 1, nullptr) : 0.0;
        out.push_back(a);
    }
    return out;
}
// What a file has of these inputs. `now`: saved as we do, each tick in the
// order it plays. Otherwise as they stand, as it was before that.
static std::vector<uint8_t> file(Actions actions, bool now) {
    if (now)
        toPlayedOrder(actions, &gb::Action::m_frame, &gb::Action::m_subtick);
    std::vector<GBR6Input> p1, p2;
    std::vector<GBR6Subtick> subticks;
    for (auto const& a : actions) {
        (a.m_player2 ? p2 : p1).push_back({a.m_frame, 1, a.m_holding, a.m_player2});
        if (a.m_subtick > 0.0)
            subticks.push_back({a.m_frame, 1, a.m_holding, a.m_player2, a.m_subtick});
    }
    GBR6Header hdr;
    hdr.tps = 240.f;
    auto f = GBR6File::fromInputs(hdr, p1, p2);
    f.subticks = subticks;
    f.header.flags |= GBR6_HAS_SUBTICK;
    return f.serialize();
}
// The macro a file loads as (GucciReplaySystem::load).
static std::string loaded(std::vector<uint8_t> const& bytes) {
    auto const f = GBR6File::deserialize(bytes.data(), bytes.size());
    if (!f)
        return "no file";
    size_t placed = 0;
    gb::ActionAtom atom;
    for (auto const& a : f->inputs(&placed))
        atom.addAction(a.m_frame, a.m_type, a.m_holding, a.m_player2, a.m_subtick);
    return placed == f->subticks.size() ? shown(atom.m_actions) : "an offset without an input";
}
static bool is(std::string const& got, std::string const& want) {
    if (got != want)
        std::printf("  got    %s\n  wanted %s\n", got.c_str(), want.c_str());
    return got == want;
}
// Saved and loaded again it's the same.
static bool comesBack(char const* words) {
    return is(loaded(file(inputs(words), true)), words);
}
// What a recording makes of a tick's clicks: the ones inside it first.
static std::string recorded(char const* words) {
    gb::ActionAtom atom;
    for (auto const& a : inputs(words))
        atom.addAction(a.m_frame, a.m_type, a.m_holding, a.m_player2, a.m_subtick);
    return shown(atom.m_actions);
}

int main() {
    // several inputs in one tick keep their own offsets (2026-12-27)
    CHECK(comesBack(""));
    CHECK(comesBack("5:P.9 7:R 20:P.37 20:R.37 20:P.37"));
    CHECK(comesBack("20:P 20:R 20:P.37"));
    CHECK(comesBack("20:P 20:R.1 20:P.37 21:R.1"));
    CHECK(comesBack("20:R 20:P 20:R.2 20:P.2 20:R.2"));
    CHECK(comesBack("20:P 20:R 20:P 20:R.4"));
    CHECK(comesBack("20:P 20:R 20:R.4"));  // let go of on the edge, and again inside: it's played in two parts
    // both players, and the next tick
    CHECK(comesBack("20:P.4 20:R.4 21:R 20:p 20:r.4 20:p.4 21:r.6"));
    // a recording hears of the ones inside a tick first
    CHECK(is(recorded("20:R.4 20:P 20:R 20:P"), "20:P 20:R 20:P 20:R.4"));
    CHECK(is(recorded("20:R.4 20:R"), "20:R 20:R.4"));
    CHECK(is(recorded("20:P.5 20:p.5 20:P 20:R 21:R"), "20:P 20:R 20:P.5 20:p.5 21:R"));
    // the same again says nothing new
    CHECK(is(recorded("20:P 20:P 20:R.4 20:R.4 21:R"), "20:P 20:R.4 21:R"));
    // and it's what a file from before that has them in
    CHECK(is(loaded(file(inputs("20:R.4 20:P 20:R 20:P"), false)), "20:P 20:R 20:P 20:R.4"));
    CHECK(is(loaded(file(inputs("20:R.1 20:P.37 20:P"), false)), "20:P 20:R.1 20:P.37"));
    CHECK(is(loaded(file(inputs("20:P.2 20:R.2 20:P.2 20:R 21:R"), false)), "20:R 20:P.2 20:R.2 20:P.2 21:R"));
    // more offsets than inputs: the ones there are, no crash
    {
        auto f = make(false, true);
        for (int i = 0; i < 3; ++i)
            f.subticks.push_back({10, 1, true, false, 0.3 + 0.1 * i});
        f.subticks.push_back({10, 9, true, false, 0.3});
        f.subticks.push_back({4000, 1, true, true, 0.3});
        size_t placed = 0;
        auto const all = f.inputs(&placed);
        CHECK(placed == 3 && all.size() == 6 && all[0].m_subtick == 0.5);
    }
    // offsets + deaths survive a round trip, and the inputs are untouched
    {
        auto f = make(true, true);
        auto bytes = f.serialize();
        auto g = GBR6File::deserialize(bytes.data(), bytes.size());
        CHECK(g.has_value());
        CHECK(g->p1Inputs.size() == 4 && g->p2Inputs.size() == 2);
        CHECK(g->deaths.size() == 1 && g->deaths[0].frame == 40);
        CHECK(g->subticks.size() == 3);
        CHECK(g->subticks[0].frame == 10 && g->subticks[0].pressed && !g->subticks[0].player2 &&
              g->subticks[0].offset == 0.25);
        CHECK(g->subticks[1].frame == 25 && !g->subticks[1].pressed && g->subticks[1].player2 &&
              g->subticks[1].offset == 0.8125);
        CHECK(g->subticks[2].offset == 0.5);
    }
    // offsets with NO deaths: the empty deaths block keeps the layout findable
    {
        auto f = make(false, true);
        auto bytes = f.serialize();
        auto g = GBR6File::deserialize(bytes.data(), bytes.size());
        CHECK(g.has_value());
        CHECK(g->deaths.empty());
        CHECK(g->subticks.size() == 3);
    }
    // a file from before the section loads exactly as before
    {
        auto f = make(true, false);
        auto bytes = f.serialize();
        auto g = GBR6File::deserialize(bytes.data(), bytes.size());
        CHECK(g.has_value());
        CHECK(g->deaths.size() == 1);
        CHECK(g->subticks.empty());
    }
    // an OLD reader: simulate one by clearing the flag bit and reading the
    // same bytes -- it must load the inputs and deaths and ignore the tail
    {
        auto f = make(true, true);
        auto bytes = f.serialize();
        bytes[5] &= (uint8_t)~GBR6_HAS_SUBTICK;  // flags byte: magic(4) + version(1)
        auto g = GBR6File::deserialize(bytes.data(), bytes.size());
        CHECK(g.has_value());
        CHECK(g->p1Inputs.size() == 4 && g->deaths.size() == 1);
        CHECK(g->subticks.empty());
    }
    // out-of-range offsets are dropped on load, not trusted
    {
        auto f = make(false, true);
        f.subticks[0].offset = 1.0;
        f.subticks[1].offset = -0.1;
        auto bytes = f.serialize();
        auto g = GBR6File::deserialize(bytes.data(), bytes.size());
        CHECK(g.has_value() && g->subticks.size() == 1);
    }
    // TPS changes, alone and after deaths and offsets
    for (int variant = 0; variant < 4; ++variant) {
        auto f = make(variant & 1, variant & 2);
        f.tpsChanges.push_back({12, 480.0});
        f.tpsChanges.push_back({28, 120.0});
        f.header.flags |= GBR6_HAS_TPS;
        auto bytes = f.serialize();
        auto g = GBR6File::deserialize(bytes.data(), bytes.size());
        CHECK(g.has_value());
        CHECK(g->tpsChanges.size() == 2 && g->tpsChanges[0].frame == 12 && g->tpsChanges[1].tps == 120.0);
        CHECK(g->deaths.size() == (variant & 1 ? 1u : 0u));
        CHECK(g->subticks.size() == (variant & 2 ? 3u : 0u));
        CHECK(g->p1Inputs.size() == 4 && g->p2Inputs.size() == 2);
        // a reader from before the TPS section: same bytes, flag cleared
        bytes[5] &= (uint8_t)~GBR6_HAS_TPS;
        auto old = GBR6File::deserialize(bytes.data(), bytes.size());
        CHECK(old.has_value() && old->tpsChanges.empty() && old->p1Inputs.size() == 4);
        CHECK(old->subticks.size() == (variant & 2 ? 3u : 0u));
    }
    // The players' boxes, in the extension tail: alone, with the others, and
    // for a reader that doesn't know them.
    for (int variant = 0; variant < 8; ++variant) {
        auto f = make(variant & 1, variant & 2);
        if (variant & 4) {
            f.header.gdVersion = "2.2091";
            f.header.startKind = startkind::Free;
        }
        auto const without = f.serialize();
        f.boxes.push_back({1, false, {0.5f, 0.1f}});
        f.boxes.push_back({12, true, {1.f, 1.f, true, 315.25f}});
        f.boxes.push_back({28, false, {}});
        auto bytes = f.serialize();
        CHECK(bytes.size() == without.size() + (variant & 4 ? 0 : 4) + 8 + 4 + 3 * 17);
        auto g = GBR6File::deserialize(bytes.data(), bytes.size());
        CHECK(g.has_value() && g->boxes.size() == 3);
        CHECK(g->boxes[0].frame == 1 && !g->boxes[0].player2 && g->boxes[0].box == (gb::PlayerBox{0.5f, 0.1f}));
        CHECK(g->boxes[1].player2 && g->boxes[1].box == (gb::PlayerBox{1.f, 1.f, true, 315.25f}));
        CHECK(g->boxes[2].box.plain());
        CHECK(g->header.gdVersion == f.header.gdVersion && g->header.startKind == f.header.startKind);
        CHECK(g->p1Inputs.size() == 4 && g->p2Inputs.size() == 2);
        // cut off in the middle of a change: the whole ones before it stay
        for (size_t cut = 1; cut < 3 * 17; ++cut) {
            auto h = GBR6File::deserialize(bytes.data(), bytes.size() - cut);
            CHECK(h.has_value() && h->p1Inputs.size() == 4);
        }
        // another tag, as a reader from before them sees it
        auto const tag = std::search(bytes.begin(), bytes.end(), GBR6_CHUNK_BOXES, GBR6_CHUNK_BOXES + 4);
        CHECK(tag != bytes.end());
        *tag = 'X';
        auto old = GBR6File::deserialize(bytes.data(), bytes.size());
        CHECK(old.has_value() && old->boxes.empty() && old->p1Inputs.size() == 4 &&
              old->header.gdVersion == f.header.gdVersion);
    }
    // The physics it was made with: a byte in the same tail, alone, next to
    // the others, and unknown to a reader from before it.
    for (int variant = 0; variant < 8; ++variant) {
        auto f = make(variant & 1, variant & 2);
        if (variant & 4) {
            f.header.gdVersion = "2.2091";
            f.boxes.push_back({12, true, {1.f, 1.f, true, 315.25f}});
        }
        auto const without = f.serialize();
        auto plain = GBR6File::deserialize(without.data(), without.size());
        CHECK(plain.has_value() && plain->header.physics == 0);
        f.header.physics = 21;
        auto bytes = f.serialize();
        CHECK(bytes.size() == without.size() + (variant & 4 ? 0 : 4) + 8 + 1);
        auto g = GBR6File::deserialize(bytes.data(), bytes.size());
        CHECK(g.has_value() && g->header.physics == 21 && g->header.gdVersion == f.header.gdVersion);
        CHECK(g->boxes.size() == f.boxes.size() && g->p1Inputs.size() == 4 && g->p2Inputs.size() == 2);
        auto const tag = std::search(bytes.begin(), bytes.end(), GBR6_CHUNK_PHYSICS, GBR6_CHUNK_PHYSICS + 4);
        CHECK(tag != bytes.end());
        *tag = 'X';
        auto old = GBR6File::deserialize(bytes.data(), bytes.size());
        CHECK(old.has_value() && old->header.physics == 0 && old->p1Inputs.size() == 4 &&
              old->boxes.size() == f.boxes.size() && old->header.gdVersion == f.header.gdVersion);
    }
    // a hitbox no player can have is dropped on load
    {
        auto f = make(false, false);
        f.boxes.push_back({5, false, {0.f, 1.f}});
        f.boxes.push_back({6, false, {1.f, std::numeric_limits<float>::quiet_NaN()}});
        f.boxes.push_back({7, false, {1.f, 1.f, true, std::numeric_limits<float>::infinity()}});
        f.boxes.push_back({8, false, {100.f, 1.f}});
        f.boxes.push_back({9, false, {0.3f, 1.f}});
        auto bytes = f.serialize();
        auto g = GBR6File::deserialize(bytes.data(), bytes.size());
        CHECK(g.has_value() && g->boxes.size() == 1 && g->boxes[0].frame == 9);
    }
    // a rate that is not a positive number is dropped on load
    {
        auto f = make(false, false);
        f.tpsChanges.push_back({12, 0.0});
        f.tpsChanges.push_back({13, -5.0});
        f.tpsChanges.push_back({14, 360.0});
        f.header.flags |= GBR6_HAS_TPS;
        auto bytes = f.serialize();
        auto g = GBR6File::deserialize(bytes.data(), bytes.size());
        CHECK(g.has_value() && g->tpsChanges.size() == 1 && g->tpsChanges[0].frame == 14);
    }
    // platformer left/right taps and runs keep their button (the tap and
    // autoclick forms read back as jump, so they are only used for jump)
    {
        GBR6Header hdr;
        std::vector<GBR6Input> p1;
        for (uint32_t c = 0; c < 10; ++c) {  // a run long enough for the autoclick form
            p1.push_back({100 + c * 4, 2, true});
            p1.push_back({102 + c * 4, 2, false});
        }
        p1.push_back({200, 3, true});
        p1.push_back({205, 3, false});
        p1.push_back({300, 1, true});
        p1.push_back({305, 1, false});
        auto f = GBR6File::fromInputs(hdr, p1);
        auto bytes = f.serialize();
        auto g = GBR6File::deserialize(bytes.data(), bytes.size());
        CHECK(g.has_value() && g->p1Inputs.size() == p1.size());
        bool sameAll = g.has_value() && g->p1Inputs.size() == p1.size();
        for (size_t i = 0; sameAll && i < p1.size(); ++i)
            sameAll = g->p1Inputs[i].frame == p1[i].frame && g->p1Inputs[i].button == p1[i].button &&
                      g->p1Inputs[i].pressed == p1[i].pressed;
        CHECK(sameAll);
    }
    // An autoclick run with a Left or Right press inside its trailing gap
    // (review 2026-10-20): the run used to end `rel` frames past its last
    // release regardless, so the Right press needed a negative delta, which
    // wrapped and wrote ~33 MB. It must round-trip, small.
    {
        GBR6Header hdr;
        hdr.tps = 240.f;
        std::vector<GBR6Input> p1;
        for (uint32_t c = 0; c < 8; c++) {
            p1.push_back({c * 5, 1, true});
            p1.push_back({c * 5 + 2, 1, false});
        }
        p1.push_back({38, 3, true});  // one frame after the last release; the run's gap is 3
        p1.push_back({50, 3, false});
        auto f = GBR6File::fromInputs(hdr, p1);
        auto bytes = f.serialize();
        CHECK(bytes.size() < 1024);
        auto g = GBR6File::deserialize(bytes.data(), bytes.size());
        bool same = g.has_value() && g->p1Inputs.size() == p1.size();
        for (size_t i = 0; same && i < p1.size(); ++i)
            same = g->p1Inputs[i].frame == p1[i].frame && g->p1Inputs[i].button == p1[i].button &&
                   g->p1Inputs[i].pressed == p1[i].pressed;
        CHECK(same);
    }
    // Autoclick runs on jump, followed by a press 50 frames after the run's
    // last release and its release 5 frames later. A Type C entry stores its
    // count in 16 bits, and a run past 65,535 clicks used to be cut short on
    // save, with every later input landing early (polish sweep 2026-10-28,
    // af3fbc0). Now a long run goes on in further entries: every frame must
    // come back, and the run must still be stored as entries, not click by
    // click (a few bytes, where 70,000 taps would take 140,000).
    {
        struct Run {
            uint32_t cycles, hold, rel;
        };
        Run const runs[] = {{20, 2, 3}, {65535, 1, 1}, {65536, 1, 1}, {70000, 1, 1}, {140000, 1, 1}};
        for (auto const& run : runs) {
            GBR6Header hdr;
            hdr.tps = 240.f;
            std::vector<GBR6Input> p1;
            uint32_t f = 7;
            for (uint32_t c = 0; c < run.cycles; c++) {
                p1.push_back({f, 1, true});
                p1.push_back({f + run.hold, 1, false});
                f += run.hold + run.rel;
            }
            uint32_t const lastRelease = p1.back().frame;
            p1.push_back({lastRelease + 50, 1, true});
            p1.push_back({lastRelease + 55, 1, false});
            auto bytes = GBR6File::fromInputs(hdr, p1).serialize();
            CHECK(bytes.size() < 1024);
            auto g = GBR6File::deserialize(bytes.data(), bytes.size());
            bool same = g.has_value() && g->p1Inputs.size() == p1.size();
            for (size_t i = 0; same && i < p1.size(); ++i)
                same = g->p1Inputs[i].frame == p1[i].frame && g->p1Inputs[i].button == p1[i].button &&
                       g->p1Inputs[i].pressed == p1[i].pressed;
            if (!same)
                std::printf("  autoclick run of %u clicks (hold %u, release %u) did not round-trip\n",
                            run.cycles, run.hold, run.rel);
            CHECK(same);
        }
    }
    // What the macro was made on (2026-11-17): GD's and GucciBot's
    // versions in the extension tail, after every flagged block.
    for (int variant = 0; variant < 8; ++variant) {
        auto f = make(variant & 1, variant & 2);
        if (variant & 4) {
            f.tpsChanges.push_back({12, 480.0});
            f.header.flags |= GBR6_HAS_TPS;
        }
        auto const plain = f.serialize();
        f.header.gdVersion = "2.2081";
        f.header.gbVersion = "2.0.0";
        auto const bytes = f.serialize();
        // Old bytes first, the tail after: a reader from before the tail
        // (which never looks past the last flagged block) reads the same
        // macro as from the old bytes.
        CHECK(bytes.size() > plain.size());
        CHECK(std::memcmp(bytes.data(), plain.data(), plain.size()) == 0);
        CHECK(std::memcmp(bytes.data() + plain.size(), GBR6_EXT_MAGIC, 4) == 0);
        auto g = GBR6File::deserialize(bytes.data(), bytes.size());
        CHECK(g.has_value());
        CHECK(g->header.gdVersion == "2.2081" && g->header.gbVersion == "2.0.0");
        CHECK(g->p1Inputs.size() == 4 && g->p2Inputs.size() == 2);
        CHECK(g->deaths.size() == (variant & 1 ? 1u : 0u));
        CHECK(g->subticks.size() == (variant & 2 ? 3u : 0u));
        CHECK(g->tpsChanges.size() == (variant & 4 ? 1u : 0u));
        CHECK(g->serialize() == bytes);
        // a macro from before the tail: no version, loads as before
        auto o = GBR6File::deserialize(plain.data(), plain.size());
        CHECK(o.has_value() && o->header.gdVersion.empty() && o->header.gbVersion.empty());
        CHECK(o->serialize() == plain);
    }
    // the tail is skipped by tag: an unknown chunk before GVER, and a damaged
    // tail (a length past the end) loads the macro with no version
    {
        auto f = make(true, false);
        auto bytes = f.serialize();
        size_t const base = bytes.size();
        bytes.insert(bytes.end(), GBR6_EXT_MAGIC, GBR6_EXT_MAGIC + 4);
        const char unk[] = {'Z', 'Z', 'Z', 'Z', 3, 0, 0, 0, 'a', 'b', 'c'};
        bytes.insert(bytes.end(), unk, unk + sizeof(unk));
        const char ver[] = {'G', 'V', 'E', 'R', 10, 0, 0, 0, 3, 0, '2', '.', '9', 3, 0, '9', '.', '9'};
        bytes.insert(bytes.end(), ver, ver + sizeof(ver));
        auto g = GBR6File::deserialize(bytes.data(), bytes.size());
        CHECK(g.has_value() && g->header.gdVersion == "2.9" && g->header.gbVersion == "9.9");
        CHECK(g->p1Inputs.size() == 4 && g->deaths.size() == 1);
        bytes.resize(base + 4 + 11 + 8);  // GVER's length says 10, none are left
        auto h = GBR6File::deserialize(bytes.data(), bytes.size());
        CHECK(h.has_value() && h->header.gdVersion.empty() && h->p1Inputs.size() == 4);
    }
    // How the run started (2026-12-22): the chunk after GVER, and on its own.
    for (int variant = 0; variant < 4; ++variant) {
        auto f = make(variant & 1, true);
        if (variant & 2) {
            f.header.gdVersion = "2.2081";
            f.header.gbVersion = "2.1.0";
        }
        auto const without = f.serialize();
        CHECK(GBR6File::deserialize(without.data(), without.size())->header.startKind == startkind::Unknown);
        f.header.startKind = variant & 1 ? startkind::Held : startkind::Free;
        f.header.startRules = startkind::kRules;
        auto const bytes = f.serialize();
        // What an older GucciBot reads (up to and with GVER) is unchanged.
        CHECK(bytes.size() > without.size());
        CHECK(std::memcmp(bytes.data(), without.data(), without.size()) == 0);
        auto g = GBR6File::deserialize(bytes.data(), bytes.size());
        CHECK(g.has_value());
        CHECK(g->header.startKind == f.header.startKind && g->header.startRules == startkind::kRules);
        CHECK(g->header.gdVersion == f.header.gdVersion && g->header.gbVersion == f.header.gbVersion);
        CHECK(g->p1Inputs.size() == 4 && g->p2Inputs.size() == 2 && g->subticks.size() == 3);
        CHECK(g->serialize() == bytes);
        // cut short: the macro still loads, without its start
        auto h = GBR6File::deserialize(bytes.data(), bytes.size() - 1);
        CHECK(h.has_value() && h->header.startKind == startkind::Unknown && h->header.startRules == 0 &&
              h->p1Inputs.size() == 4);
        // a kind nobody knows is no kind; rules from a later GucciBot are the ones this one has
        auto odd = bytes;
        odd[odd.size() - 2] = 7;
        odd[odd.size() - 1] = 200;
        auto o = GBR6File::deserialize(odd.data(), odd.size());
        CHECK(o.has_value() && o->header.startKind == startkind::Unknown && o->header.startRules == startkind::kRules);
    }
    // A macro that doesn't say how it started learns it from its own runs.
    {
        using namespace startkind;
        Learned l;
        CHECK(!l.note(Unknown, true) && l.kind == Unknown);
        // the reported one: dies on every first attempt, plays on the next
        CHECK(!l.note(Held, false) && l.kind == Unknown);
        CHECK(l.note(Free, true) && l.kind == Free);
        CHECK(!l.note(Free, true) && l.kind == Free);
        // a death on the pick takes it back, and it takes a new pair to pick again
        CHECK(l.note(Free, false) && l.kind == Unknown);
        CHECK(!l.note(Free, true) && l.kind == Unknown);
        CHECK(l.note(Held, false) && l.kind == Free);
        // the other way round: plays on the first attempt only
        Learned m;
        CHECK(!m.note(Held, true) && !m.note(Held, true) && m.kind == Unknown);
        CHECK(m.note(Free, false) && m.kind == Held);
        // plays on both, or on neither: nothing to pick
        Learned both, none;
        CHECK(!both.note(Held, true) && !both.note(Free, true) && both.kind == Unknown);
        CHECK(!none.note(Held, false) && !none.note(Free, false) && !none.note(Held, false) && none.kind == Unknown);
        // the pick was wrong (it died there after all), and the other kind plays: that one
        Learned n;
        CHECK(!n.note(Held, false) && n.note(Free, true) && n.note(Free, false) && n.note(Held, true) && n.kind == Held);
    }
    // The running tick's number (2026-12-22): the Windows engine counts a tick
    // at its end, the others in the middle of it, and a trigger must read the
    // same number on both, wherever in the tick it fires. GD's tick in its own
    // order: the clock, the delayed spawns, processCommands, the triggers the
    // player reaches. A restart the macro makes comes inside processCommands.
    {
        struct Read { uint32_t spawn, reached; };
        auto run = [](bool windows, std::vector<Read>& out) {
            RunningTick tick;
            double clock = 0.0;
            uint32_t frame = 0, offset = 0;
            auto counter = [&] { return frame + offset; };
            auto reset = [&](uint32_t at) {
                tick.forget();
                frame = 0;
                offset = at;
                CHECK(tick.number(clock, counter()) == at);  // a trigger GD's reset fires
                tick.note(clock, counter());
            };
            reset(0);
            for (int i = 0; i < 40; ++i) {
                clock += 1.0 / 240.0;
                Read r{};
                r.spawn = tick.number(clock, counter());
                tick.note(clock, counter());
                if (i == 20)
                    reset(77);  // the macro's own restart
                if (!windows)
                    ++frame;
                r.reached = tick.number(clock, counter());
                if (windows)
                    ++frame;
                out.push_back(r);
                if (i == 30) {  // back to a checkpoint, between two ticks: the clock and the frame go back
                    clock = 25.0 / 240.0;
                    reset(82);
                }
            }
        };
        std::vector<Read> win, other;
        run(true, win);
        run(false, other);
        for (size_t i = 0; i < win.size(); ++i) {
            uint32_t const want = i < 20 ? (uint32_t)i : i <= 30 ? 77 + (uint32_t)i - 20 : 82 + (uint32_t)i - 31;
            CHECK(win[i].reached == want && other[i].reached == want);
            CHECK(win[i].spawn == other[i].spawn && win[i].spawn == (i == 20 ? 20u : want));
        }
    }
    // the warning: only for a known, different version
    {
        CHECK(gdVersionWarning("2.2081", "2.2081").empty());
        CHECK(gdVersionWarning("", "2.2091").empty());
        CHECK(gdVersionWarning("2.2081", "2.2091") ==
              "This macro was made on GD 2.2081. It should play the same on GD 2.2091; double-check frame-perfect "
              "slope parts.");
        CHECK(gdVersionWarning("2.2091", "2.2081") ==
              "This macro was made on GD 2.2091. It should play the same on GD 2.2081; double-check frame-perfect "
              "slope parts.");
    }
    std::printf(fails ? "gbr6 sub-tick: %d FAILED\n" : "gbr6 sub-tick: all passed\n", fails);
    return fails ? 1 : 0;
}
