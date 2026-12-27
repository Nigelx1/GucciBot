#pragma once

// What the "GD 2.209 safety" block in Settings > Diagnostics says, as text
// (GucciBot, 2026-12-22). hacks/safemode_2209.cpp gives the facts,
// ui/pages/safety_card.cpp draws it.
//
// On Windows those guards are tested through Assistant Access. A phone or a
// Mac is tested by someone playing on it and reading this before and after, so
// it is short, in plain words, and can be copied whole. Nothing in it says who
// plays or what they did: what GD keeps about a level is shown as fingerprints
// (a hash of the values), and what matters is only whether they changed.
//
// Pure text work, no GD, Geode or ImGui: tools/run_safety_report_tests.cpp.

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace gucci::safereport {

    // How a line is meant.
    enum class Mark { Plain, Good, Wait, Bad };

    struct Line {
        std::string text;
        Mark mark = Mark::Plain;
    };

    struct Section {
        std::string title;
        std::vector<Line> lines;
        bool details = false;  // the long lists, folded away on the screen
    };

    struct Report {
        std::string about;    // which GucciBot, which GD, which platform
        std::string verdict;  // a few words
        Mark mark = Mark::Plain;
        std::string why;      // what the verdict means, if it isn't good
        std::vector<Section> sections;
    };

    // ---- the facts

    enum class State { NotKnown, Failed, Passed };

    // One byte check: GD's code found where it should be.
    struct Check {
        std::string name;
        State state = State::NotKnown;
    };

    // One guard: is it in the game, and does it have what it works through?
    enum class GuardIs {
        In,
        InForNow,       // it has another way until its byte check is known
        AnotherWay,     // GD's own function for it has no known address: done from around it
        Waiting,        // for a byte check or an address nobody has read yet
        CheckFailed,    // its byte check failed, so it stays off
        Missing,        // a hook of it isn't in
        NothingToHook,  // this GD has no such function
    };

    struct Guard {
        std::string name;
        GuardIs is = GuardIs::Missing;
    };

    struct Count {
        std::string name;
        int count = 0;
    };

    struct Prints {
        uint32_t deaths = 0;
        uint32_t playtime = 0;
        uint32_t progress = 0;  // attempts, jumps, percent, times, GD's stats and achievements
    };

    struct Level {
        bool watched = true;   // GD's records of one are read (not before its button was pressed, on a Mac or phone)
        bool seen = false;     // one was opened in this launch
        bool open = false;     // and it still is
        int id = 0;
        std::string kind;      // "main level", ...
        Prints start;          // when it started
        Prints now;            // now, or as it was left
        bool counted = false;  // a run that counts was played in it: its numbers are meant to move
        bool speedKnown = false;
        float gdSpeed = 1.f;
        bool ignoreKnown = false;
        bool ignoreDamage = false;
    };

    struct Facts {
        std::string about;
        bool off = false;  // GucciBot is switched off or stands down for another bot
        bool deathsHeld = true;  // GD's death data isn't sent while a check isn't known (it can't be held on iPhone)
        std::vector<Check> checks;
        std::vector<Guard> guards;
        std::vector<Count> counts;
        Level level;
    };

    // A fingerprint of some values, written out as text first (FNV-1a).
    inline uint32_t fingerprint(std::string const& values) {
        uint32_t h = 2166136261u;
        for (unsigned char c : values)
            h = (h ^ c) * 16777619u;
        return h;
    }

    // ---- the words

    inline std::string hex(uint32_t v) {
        char s[16];
        std::snprintf(s, sizeof(s), "%08x", static_cast<unsigned>(v));
        return s;
    }

    inline std::string number(float v) {
        char s[32];
        std::snprintf(s, sizeof(s), "%.2f", static_cast<double>(v));
        std::string out = s;
        while (out.back() == '0')
            out.pop_back();
        if (out.back() == '.')
            out.pop_back();
        return out;
    }

    // One fingerprint: whether it moved is what counts.
    inline Line printLine(std::string const& what, uint32_t start, uint32_t now, bool counted) {
        if (start == now)
            return {what + ": same as at the start (" + hex(now) + ")", Mark::Good};
        std::string const change = " (" + hex(start) + " to " + hex(now) + ")";
        if (counted)
            return {what + ": changed" + change + ", as it should: a run that counts was played", Mark::Plain};
        return {what + ": CHANGED" + change, Mark::Bad};
    }

    inline Line guardLine(Guard const& g) {
        switch (g.is) {
            case GuardIs::In:
                return {g.name + ": in", Mark::Good};
            case GuardIs::InForNow:
                return {g.name + ": in, another way until GD's file is read", Mark::Good};
            case GuardIs::AnotherWay:
                return {g.name + ": in, another way", Mark::Good};
            case GuardIs::Waiting:
                return {g.name + ": waiting for GD's file", Mark::Wait};
            case GuardIs::CheckFailed:
                return {g.name + ": OFF, its byte check failed", Mark::Bad};
            case GuardIs::NothingToHook:
                return {g.name + ": nothing to hook in this GD", Mark::Plain};
            case GuardIs::Missing:
                break;
        }
        return {g.name + ": NOT in", Mark::Bad};
    }

    inline Report write(Facts const& f) {
        Report r;
        r.about = f.about;

        int passed = 0, failed = 0, unknown = 0;
        for (auto const& c : f.checks)
            ++(c.state == State::Passed ? passed : c.state == State::Failed ? failed : unknown);
        int in = 0, out = 0, waiting = 0;
        for (auto const& g : f.guards) {
            in += g.is == GuardIs::In || g.is == GuardIs::InForNow || g.is == GuardIs::AnotherWay;
            out += g.is == GuardIs::Missing || g.is == GuardIs::CheckFailed;
            waiting += g.is == GuardIs::Waiting;
        }
        auto const& l = f.level;
        bool const moved = l.seen && !l.counted &&
                           (l.start.deaths != l.now.deaths || l.start.playtime != l.now.playtime ||
                            l.start.progress != l.now.progress);

        if (f.off) {
            r.verdict = "Off";
            r.mark = Mark::Wait;
            r.why = "GucciBot is switched off, so its guards are out of the game too.";
        } else if (failed || out) {
            r.verdict = "Something is wrong";
            r.mark = Mark::Bad;
            r.why = failed ? "GD's code isn't what GucciBot expects, so some of its guards are off. Every run counts as "
                             "a cheat."
                           : "Not every guard is in the game. Don't trust safe mode here until this is fixed.";
        } else if (moved) {
            r.verdict = "GD's records moved";
            r.mark = Mark::Bad;
            r.why = "A run that shouldn't count changed what GD keeps about this level.";
        } else if (unknown || waiting) {
            r.verdict = "Waiting for GD's file";
            r.mark = Mark::Wait;
            r.why = std::string("Safe mode works here, with ") + (f.deathsHeld ? "two differences" : "one difference") +
                    " from Windows until this GD's file has been read. Once the "
                    "bot or a cheat was on in a platformer level, your checkpoints there aren't saved for that visit." +
                    (f.deathsHeld ? " And your deaths aren't sent to GD's servers." : "");
        } else {
            r.verdict = "Everything is in";
            r.mark = Mark::Good;
        }

        Section level{"This level", {}};
        if (!l.seen) {
            level.lines.push_back({std::string("Nothing to show yet. ") +
                                   (l.watched ? "Play" : "Press \"Check this level's records\" first, then play") +
                                   " a level, then look here again: this shows whether GD's records of it moved."});
        } else {
            level.lines.push_back({"Level " + std::to_string(l.id) + " (" + l.kind + "), " +
                                   (l.open ? "open" : "closed: as you left it")});
            level.lines.push_back(printLine("Deaths", l.start.deaths, l.now.deaths, l.counted));
            level.lines.push_back(printLine("Playtime", l.start.playtime, l.now.playtime, l.counted));
            level.lines.push_back(
                printLine("Attempts, percent, stats, achievements", l.start.progress, l.now.progress, l.counted));
            if (l.open) {
                bool const own = l.speedKnown && l.gdSpeed != 1.f;
                level.lines.push_back({"GD's own speed: " + (l.speedKnown ? number(l.gdSpeed) + "x" : "not known yet"),
                                       own ? Mark::Bad : Mark::Plain});
                level.lines.push_back({std::string("GD's Ignore Damage: ") +
                                       (!l.ignoreKnown ? "not known yet" : l.ignoreDamage ? "on (a cheat)" : "off")});
            }
        }
        r.sections.push_back(std::move(level));

        Section counts{"This launch", {}};
        for (auto const& c : f.counts)
            counts.lines.push_back({c.name + ": " + std::to_string(c.count)});
        r.sections.push_back(std::move(counts));

        Section checks{"Byte checks: " + std::to_string(passed) + " of " + std::to_string(f.checks.size()) + " passed",
                       {}, true};
        for (auto const& c : f.checks)
            checks.lines.push_back({c.name + ": " +
                                        (c.state == State::Passed   ? "passed"
                                         : c.state == State::Failed ? "FAILED"
                                                                    : "not known yet"),
                                    c.state == State::Passed   ? Mark::Good
                                    : c.state == State::Failed ? Mark::Bad
                                                               : Mark::Wait});
        r.sections.push_back(std::move(checks));

        Section guards{"Guards: " + std::to_string(in) + " of " + std::to_string(in + out + waiting) + " in", {}, true};
        for (auto const& g : f.guards)
            guards.lines.push_back(guardLine(g));
        r.sections.push_back(std::move(guards));
        return r;
    }

    // All of it, to paste into a message.
    inline std::string plainText(Report const& r) {
        std::string out = "GD 2.209 safety: " + r.verdict + "\n" + r.about + "\n";
        if (!r.why.empty())
            out += r.why + "\n";
        for (auto const& s : r.sections) {
            out += "\n" + s.title + "\n";
            for (auto const& l : s.lines)
                out += "- " + l.text + "\n";
        }
        return out;
    }

}  // namespace gucci::safereport
