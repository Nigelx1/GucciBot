// Offline tests for the words of Settings > Diagnostics' "GD 2.209 safety"
// block (src/hacks/safety_report.hpp): someone testing a phone or a Mac goes by
// them, so what's wrong has to look wrong and what's fine has to look fine.

#include "hacks/safety_report.hpp"

#include <algorithm>
#include <cstdio>
#include <string>

using namespace gucci::safereport;

namespace {
    int g_failed = 0;

    void check(char const* what, bool ok) {
        std::printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
        g_failed += !ok;
    }

    // Windows, everything found, five shielded deaths in level 1.
    Facts windows() {
        Facts f;
        f.about = "GucciBot 2.1.0 for GD 2.2091 (Geode 6), Windows";
        f.checks = {{"No-progress flags", State::Passed}, {"GD's speed", State::Passed}};
        f.guards = {{"Deaths", GuardIs::In}, {"Playtime", GuardIs::In}, {"Death markers", GuardIs::NothingToHook}};
        f.counts = {{"Deaths shielded", 5}, {"Uploads held back", 1}};
        f.level.seen = f.level.open = true;
        f.level.id = 1;
        f.level.kind = "main level";
        f.level.start = f.level.now = {0x1a2b3c4d, 2, 3};
        f.level.speedKnown = f.level.ignoreKnown = true;
        return f;
    }

    bool has(Report const& r, std::string const& text, Mark mark) {
        for (auto const& s : r.sections)
            for (auto const& l : s.lines)
                if (l.text.find(text) != std::string::npos)
                    return l.mark == mark;
        return false;
    }

    std::string title(Report const& r, char const* start) {
        for (auto const& s : r.sections)
            if (s.title.rfind(start, 0) == 0)
                return s.title;
        return "";
    }
}  // namespace

int main() {
    std::printf("The GD 2.209 safety block's words\n");
    {
        auto const r = write(windows());
        check("all found: good, and nothing to explain", r.mark == Mark::Good && r.why.empty());
        check("a level left alone says so", has(r, "Deaths: same as at the start (1a2b3c4d)", Mark::Good));
        check("the counts are the facts'", has(r, "Deaths shielded: 5", Mark::Plain));
        check("GD's own speed at 1x", has(r, "GD's own speed: 1x", Mark::Plain));
        check("Ignore Damage off", has(r, "GD's Ignore Damage: off", Mark::Plain));
        check("a function this GD doesn't have isn't counted as missing", title(r, "Guards") == "Guards: 2 of 2 in");
        auto const text = plainText(r);
        check("the copied text holds every line", [&] {
            for (auto const& s : r.sections)
                for (auto const& l : s.lines)
                    if (text.find(l.text) == std::string::npos)
                        return false;
            return text.find(r.about) != std::string::npos && text.find(r.verdict) != std::string::npos;
        }());
        check("no line is too long for a phone", [&] {
            for (auto const& s : r.sections)
                for (auto const& l : s.lines)
                    if (l.text.size() > 90)
                        return false;
            return true;
        }());
    }
    {
        // The Mac or Android before GD's file was read.
        auto f = windows();
        for (auto& c : f.checks)
            c.state = State::NotKnown;
        f.guards[0].is = GuardIs::InForNow;
        f.guards[1].is = GuardIs::Waiting;
        f.level.speedKnown = f.level.ignoreKnown = false;
        auto r = write(f);
        check("nothing read yet: it waits, it isn't broken", r.mark == Mark::Wait && r.verdict == "Waiting for GD's file");
        check("... it says what is different until then", r.why.find("your checkpoints there aren't saved") != std::string::npos &&
                                                              r.why.find("your deaths aren't sent") != std::string::npos);
        check("... a check says so", has(r, "No-progress flags: not known yet", Mark::Wait));
        check("... a guard with another way is in", has(r, "Deaths: in, another way until GD's file is read", Mark::Good));
        check("... one without says it waits", has(r, "Playtime: waiting for GD's file", Mark::Wait));
        check("... and only that one isn't counted as in", title(r, "Guards") == "Guards: 1 of 2 in");
        check("... GD's speed isn't made up", has(r, "GD's own speed: not known yet", Mark::Plain));
        // An iPhone: some of GD's functions can't be hooked, so what they do is
        // kept out from around them, and GD's death data can't be held back.
        f.guards[1].is = GuardIs::AnotherWay;
        f.deathsHeld = false;
        r = write(f);
        check("... an iPhone's guard from around is in", has(r, "Playtime: in, another way", Mark::Good) &&
                                                            title(r, "Guards") == "Guards: 2 of 2 in");
        check("... and it doesn't say the deaths aren't sent there",
              r.why.find("one difference") != std::string::npos && r.why.find("deaths aren't sent") == std::string::npos &&
                  r.why.find("your checkpoints there aren't saved") != std::string::npos);
        f.level.now.deaths = 7;
        r = write(f);
        check("... a death that got through is what it says first",
              r.verdict == "GD's records moved" && has(r, "Deaths: CHANGED (1a2b3c4d to 00000007)", Mark::Bad));
    }
    {
        auto f = windows();
        f.checks[1].state = State::Failed;
        auto const r = write(f);
        check("a failed check is bad", r.mark == Mark::Bad && has(r, "GD's speed: FAILED", Mark::Bad));
        check("... and the count says one is missing", title(r, "Byte checks") == "Byte checks: 1 of 2 passed");
    }
    {
        auto f = windows();
        f.guards[1].is = GuardIs::Missing;
        auto const r = write(f);
        check("a guard that isn't in is bad", r.mark == Mark::Bad && has(r, "Playtime: NOT in", Mark::Bad));
        check("... and counted", title(r, "Guards") == "Guards: 1 of 2 in");
    }
    {
        auto f = windows();
        f.level.now.playtime = 9;
        auto r = write(f);
        check("a run that shouldn't count moved something: bad",
              r.mark == Mark::Bad && has(r, "Playtime: CHANGED (00000002 to 00000009)", Mark::Bad));
        f.level.counted = true;
        r = write(f);
        check("a run that counts moved it: fine", r.mark == Mark::Good && has(r, "a run that counts was played", Mark::Plain));
    }
    {
        auto f = windows();
        f.level.gdSpeed = 0.9f;
        f.level.ignoreDamage = true;
        auto r = write(f);
        check("GD's own speed off 1x stands out", has(r, "GD's own speed: 0.9x", Mark::Bad));
        check("Ignore Damage on is named a cheat", has(r, "GD's Ignore Damage: on (a cheat)", Mark::Plain));
        f.level.open = false;
        r = write(f);
        check("a level that was left says so", has(r, "Level 1 (main level), closed", Mark::Plain));
        f.level = {};
        r = write(f);
        check("no level yet: what to do", has(r, "Nothing to show yet. Play a level", Mark::Plain));
        f.level.watched = false;
        r = write(f);
        check("... on a Mac or phone the button comes first",
              has(r, "Nothing to show yet. Press \"Check this level's records\" first, then play a level", Mark::Plain));
        f.off = true;
        r = write(f);
        check("GucciBot switched off", r.verdict == "Off" && r.mark == Mark::Wait);
    }
    check("fingerprints: FNV-1a's own values, and any change shows",
          fingerprint("") == 0x811c9dc5u && fingerprint("a") == 0xe40c292cu && fingerprint("1|2") != fingerprint("12|"));
    check("numbers", number(1.f) == "1" && number(0.1f) == "0.1" && number(2.f) == "2" && number(10.f) == "10" &&
                         number(1.25f) == "1.25");
    std::printf(g_failed ? "%d FAILED\n" : "All safety report tests passed\n", g_failed);
    return g_failed ? 1 : 0;
}
