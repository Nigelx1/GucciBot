"""Playing and learning at the same time (2026-12-28), for pilots that decide several ticks at once (steps.py).

One process learns, and one process per game plays; they only share files, so
the games never wait for the learning, and one that crashes comes back alone.

    python tools/ai/steps.py imitate --name steps          # once: the start
    python tools/ai/step_loop.py learn --name steps
    python tools/ai/step_loop.py play  --name steps --game 0 --port 8790
    python tools/ai/step_loop.py play  --name steps --game 1 --port 8791
    python tools/ai/step_loop.py show  --name steps        # how it's going

A game plays random TRAINING levels (never the exam levels, heldout.json) with
the newest pilot and sampled choices (gucci_ai_rollout), and hands its
episodes over through AI_ROOT\\<name>\\queue. The learner takes them once there
are --batch decisions, makes one PPO update (steps.Learner), and puts the new
pilot in AI_ROOT\\<name>\\play. A level where it lives longer gets more playing
time: there's more to learn than where every try ends within half a second.
With --group N a game works on N levels at a time, the easy ones first, until
the pilot beats them alone, and keeps coming back to those it has beaten
(2026-12-28: half an hour on four levels taught it to finish two of them;
the same time spread over 454 taught it nothing you could see).
Every --exam-minutes the first game plays a COLD EXAM instead: how far it gets
from the start in 30 attempts, no practice, on the easiest exam levels.

AI_ROOT\\<name>\\: levels.json (the pool and how long it lives on each),
curve.csv (one row an update), exams.csv, and a file named STOP stops all of
them after the step they are on. More levels for the pool, without a human
run to start from: extra_levels.json, [[id, "name"], ...].
"""
import argparse
import csv
import datetime
import json
import os
import random
import re
import shutil
import sys
import time

import background
import gbai
import orchestrate
import rl_ppo
import steps

EXAM_TIERS = (4, 5)
EXAM_ATTEMPTS = 30  # the best guess, then 29 sampled ones
# Where an episode starts: the level's start, a point of the human run, or a little before the furthest point
# reached in this visit.
START_HUMAN = {"start": 0.25, "human": 0.55, "frontier": 0.2}
START_ALONE = {"start": 0.4, "human": 0.0, "frontier": 0.6}
# A level's line from Practice is replaced by one that's further, or at most this many percent less far (it's
# from a newer pilot), or by any after this many seconds.
LINE_CLOSE, LINE_OLD = 3.0, 4 * 3600


# The stars of GD's own levels, for the order of --group; the other names end in "(N stars)".
MAIN_STARS = {1: 1, 2: 2, 3: 3, 4: 4, 5: 5, 6: 6, 7: 7, 8: 8, 9: 9, 10: 10, 11: 11, 12: 12, 13: 10, 14: 14, 15: 12,
              16: 12, 17: 10, 18: 14, 19: 10, 20: 15, 21: 12, 22: 12}
CHECK_EVERY = 4        # visits between two looks at how far it gets alone
CHECK_ATTEMPTS = 10    # the best guess, then sampled ones
LINE_EVERY = 24        # visits between two runs of Practice on a level it hasn't finished yet
BETTER = 2.0           # percent further than before counts as getting better
FORGOTTEN = 60.0       # a beaten level where it gets no further than this comes back


def stars(lid, name):
    if lid in MAIN_STARS:
        return MAIN_STARS[lid]
    m = re.search(r"\((\d+) stars?\)", name)
    return int(m.group(1)) if m else 20  # no stars in the name: other people's macros, mostly demons


class Group:
    """The levels a game works on now: a few at a time, easy ones first, until the pilot beats them alone."""

    def __init__(self, path, size, patience, rehearse, rng):
        self.path, self.size, self.patience, self.rehearse, self.rng = path, size, patience, rehearse, rng
        self.st = gbai.read_json(path) if os.path.exists(path) else {"now": {}, "beaten": {}, "later": {}}

    def save(self):
        gbai.write_json_atomic(self.path, self.st)

    def fill(self, order):
        """`order`: the levels it may use, the easy ones first. The forgotten come back first, then new ones, then
        those it was stuck on, the one waiting longest first."""
        st, may = self.st, {str(k) for k in order}
        for part in st.values():
            for k in [k for k in part if k not in may]:
                del part[k]
        waiting = sorted(st["later"], key=lambda k: st["later"][k]["since"])
        new = [str(k) for k in order if not any(str(k) in part for part in st.values())]
        for k in [k for k in waiting if st["later"][k].get("forgotten")] + new + \
                 [k for k in waiting if not st["later"][k].get("forgotten")]:
            if len(st["now"]) >= self.size:
                break
            st["later"].pop(k, None)
            st["now"][k] = {"visits": 0, "best": 0.0, "best_at": 0, "last": 0.0}

    def pick(self):
        st = self.st
        if st["beaten"] and (not st["now"] or self.rng.random() < self.rehearse):
            return int(self.rng.choice(sorted(st["beaten"])))
        return int(min(st["now"], key=lambda k: (st["now"][k]["last"], int(k))))

    def visited(self, lid, now):
        """A visit is over. True: time to look how far it gets alone."""
        lv = self.st["now"].get(str(lid)) or self.st["beaten"].get(str(lid))
        if lv is None:
            return False
        lv["visits"], lv["last"] = lv["visits"] + 1, now
        return lv["visits"] % CHECK_EVERY == 0

    def checked(self, lid, first, average, now):
        """How far its best guess got alone, and its attempts on average. Returns what that means for the level."""
        st, k = self.st, str(lid)
        if k in st["beaten"]:
            st["beaten"][k]["average"] = round(average, 1)
            if first < 100 and average < FORGOTTEN:
                st["beaten"].pop(k)
                st["later"][k] = {"since": now, "average": round(average, 1), "forgotten": True}
                return "forgotten"
            return ""
        lv = st["now"].get(k)
        if lv is None:
            return ""
        lv["average"] = round(average, 1)
        if first >= 100:
            st["now"].pop(k)
            st["beaten"][k] = {"visits": lv["visits"], "took": lv["visits"], "since": now, "last": now,
                               "average": round(average, 1)}
            return "beaten"
        if average > lv["best"] + BETTER:
            lv["best"], lv["best_at"] = round(average, 1), lv["visits"]
        elif lv["visits"] - lv["best_at"] >= self.patience:
            st["now"].pop(k)
            st["later"][k] = {"since": now, "average": round(average, 1)}
            return "later"
        return ""


class Folder:
    """The run's folder and the files both sides use."""

    def __init__(self, args, log):
        self.args, self.log = args, log
        self.root = gbai.ai_root(args.root)
        self.dir = steps.folder(self.root, args.name)
        self.queue = steps.folder(self.root, args.name, "queue")
        self.rollouts = os.path.join(self.root, "rl", "rollouts")  # where the mod writes them
        self.lines = steps.folder(self.root, args.name, "lines")  # Practice's furthest line on every level
        self.stop_file = os.path.join(self.dir, "STOP")
        self.levels_file = os.path.join(self.dir, "levels.json")
        self.end = datetime.datetime.strptime(args.end, "%Y-%m-%d %H:%M") if args.end else None

    def stopping(self):
        if os.path.exists(self.stop_file):
            return "STOP file"
        if self.end and datetime.datetime.now() >= self.end:
            return f"reached {self.args.end}"
        free = shutil.disk_usage(self.dir).free / 1e9
        if free < self.args.min_free_gb:
            return f"low disk space ({free:.0f} GB free)"
        return None

    def levels(self):
        """{id: {"name", "alive" (seconds an episode lasts, on average), "episodes"}}: the pool."""
        have = gbai.read_json(self.levels_file) if os.path.exists(self.levels_file) else {}
        return {int(k): v for k, v in have.items()}

    def make_pool(self):
        """The training levels with a human run, and extra_levels.json; the exam levels never."""
        have, show = self.levels(), gbai.Showcase()
        pool = dict(rl_ppo.training_levels(self.root))
        human = set(pool)  # their human runs give starting points all over the level
        extra = os.path.join(self.dir, "extra_levels.json")
        if os.path.exists(extra):
            for lid, name in gbai.read_json(extra):
                pool.setdefault(int(lid), name)
        only = {int(x) for x in self.args.only.split(",") if x}
        pool = {k: v for k, v in pool.items() if not show.reason(k, v) and (not only or k in only)}
        out = {k: dict(have.get(k) or {"name": v, "alive": 1.0, "episodes": 0}, human=k in human)
               for k, v in pool.items()}
        gbai.write_json_atomic(self.levels_file, {str(k): v for k, v in sorted(out.items())})
        self.log(f"{len(out)} training levels")
        return out

    def line_info(self):
        """{level: (percent, finished, seconds since)} of the lines there are."""
        out = {}
        for name in os.listdir(self.lines):
            if name.endswith(".json"):
                path = os.path.join(self.lines, name)
                try:
                    h = gbai.read_json(path)
                    out[int(name[:-5])] = (float(h["percent"]), bool(h["completed"]), time.time() - os.path.getmtime(path))
                except (OSError, ValueError, KeyError):
                    pass
        return out

    def keep_line(self, path):
        """A line a game wrote goes in among the others, unless the one there got further and isn't old."""
        if not path or not os.path.exists(path):
            return False
        h, base = gbai.read_json(path), path[:-len(".json")]
        to = os.path.join(self.lines, os.path.basename(base))
        old = self.line_info().get(int(h["level_id"]))
        take = not old or h["completed"] or h["percent"] >= old[0] - LINE_CLOSE or (not old[1] and old[2] > LINE_OLD)
        for ext in [x for _, x, _, _ in steps.Lines.PARTS] + [".act.u8", ".meta.f32", ".json"]:  # the header last
            if take:
                os.replace(base + ext, to + ext)
            else:
                os.remove(base + ext)
        return take

    def waiting(self):
        """The queue, oldest first: [(path, entry)]."""
        out = []
        for name in sorted(os.listdir(self.queue)):
            if name.endswith(".json"):
                try:
                    out.append((os.path.join(self.queue, name), gbai.read_json(os.path.join(self.queue, name))))
                except (OSError, ValueError):
                    pass
        return out

    def append(self, name, row):
        path = os.path.join(self.dir, name)
        new = not os.path.exists(path)
        with open(path, "a", newline="", encoding="utf-8") as f:
            w = csv.DictWriter(f, list(row))
            if new:
                w.writeheader()
            w.writerow(row)


# ---- playing ---------------------------------------------------------------------

class Player:
    def __init__(self, folder, args, log):
        self.f, self.args, self.log = folder, args, log
        self.game = None
        self.rng = random.Random(time.time() + args.game)
        self.seed = int(time.time()) % 1000000 * 100 + args.game
        self.lid, self.failed = None, {}  # the level it's on, and how often one didn't open
        self.group = Group(os.path.join(folder.dir, f"group_{args.game}.json"), args.group, args.patience,
                           args.rehearse, self.rng) if args.group else None
        self.spent = {"practice": 0.0, "rollout": 0.0}  # seconds on each

    def ensure(self):
        """The game is up, plays with the newest pilot, and hasn't grown too big."""
        g = self.game
        if g:
            rec = g.assist._recorded(self.args.port)
            mb = g.assist.memory_mb(rec[0]) if rec else None
            if not g.alive() or (mb and mb > self.args.max_game_mb):
                self.log(f"the game {'uses %.0f MB' % mb if mb else 'is gone'}: starting it again")
                self.close()
        if not self.game:
            g = orchestrate.AssistGame(self.log, check_saves=False, port=self.args.port)
            g.__enter__()
            self.game = g
        got = self.game.call("gucci_ai_reload", dir=os.path.join(self.f.dir, "play"))
        if not got.get("pilot_loaded"):
            raise RuntimeError(f"the game can't use the pilot: {got.get('summary')}")

    def close(self):
        g, self.game = self.game, None
        if g:
            try:
                g.__exit__(None, None, None)
            except Exception as e:  # noqa: BLE001 - closing must not stop the loop
                self.log(f"closing the game: {e}")

    def pick(self):
        """A level: one in four at random, else likelier the longer it lives there (up to 10 s). With --group:
        one of the group's, but --whole-pool of the visits go anywhere, so it keeps what it knows."""
        lv = [(k, v) for k, v in self.f.levels().items() if self.failed.get(k, 0) < 2]
        if self.group:
            order = [k for k, _ in sorted(lv, key=lambda x: (stars(x[0], x[1]["name"]), x[0]))]
            self.group.fill([k for n, k in enumerate(order) if n % self.args.games == self.args.game % self.args.games])
            if self.rng.random() >= self.args.whole_pool:
                lid = self.group.pick()
                return lid, dict(lv)[lid]
        if self.rng.random() < 0.25:
            return self.rng.choice(lv)
        return self.rng.choices(lv, [min(10.0, max(0.25, float(v["alive"]))) for _, v in lv])[0]

    def rules(self):
        """Clicking like a person (--clicks, --shortest-ms), for every way of playing."""
        a = self.args
        return {k: v for k, v in (("clicks_per_second", a.clicks), ("shortest_click_ms", a.shortest_ms)) if v}

    def practice(self, lid=None, info=None):
        """Practice on a level: its rules on top of the pilot get past where it dies alone. The furthest line gives
        starting points all over the level (--group), or is what the learner learns from (steps.Lines)."""
        have = self.f.line_info()
        if lid is None:
            lv = [(k, v) for k, v in self.f.levels().items() if self.failed.get(k, 0) < 2]
            new = [x for x in lv if x[0] not in have]
            lid, info = self.rng.choice(new) if new else self.rng.choices(
                lv, [have[k][2] * (0.3 if have[k][1] else 1.0) for k, _ in lv])[0]
        a, g = self.args, self.game
        try:
            orchestrate.open_level(g, lid, settle=0.5)
        except TimeoutError:
            self.failed[lid] = self.failed.get(lid, 0) + 1
            raise
        self.seed += 1
        job = g.call("gucci_ai_play", max_attempts=10 ** 6, max_seconds=a.practice_seconds, practice=True,
                     judge=False, log_line=True, seed=self.seed % 10 ** 6, slice_ms=a.slice_ms, **self.rules())["job"]
        st = orchestrate.wait_job(g, job, a.practice_seconds + 120, f"practice {lid}", lambda *_: None, poll=0.25)
        if st.get("state") != "done":
            raise RuntimeError(f"practice on {lid} {st.get('state')}: {st.get('error')}")
        r = st["result"]
        kept = self.f.keep_line(r.get("line"))
        self.log(f"practice, {info['name']}: {r['best_percent']:.1f}%{' FINISHED' if r.get('completed') else ''} in "
                 f"{r['attempts']} tries, {r['seconds']:.0f} s; before {have.get(lid, (0,))[0]:.1f}%"
                 f"{'' if kept else ', not kept'}; {r.get('line_changes')} -> {r.get('line_changes_tidy')} changes"
                 f"{'' if r.get('line_ends_the_same') else ', ENDS ANOTHER WAY'}")

    def rollout(self):
        lid, info = self.pick()
        a, g = self.args, self.game
        if a.line_seconds > 0 and not info.get("human"):
            lv = self.group.st["now"].get(str(lid)) if self.group else None
            have = self.f.line_info().get(lid)
            if have is None or (lv and lv["visits"] % LINE_EVERY == 0 and not have[1]):
                a.practice_seconds = a.line_seconds
                self.practice(lid, info)
        t0 = time.time()
        try:
            orchestrate.open_level(g, lid, settle=0.5)
        except TimeoutError:
            self.failed[lid] = self.failed.get(lid, 0) + 1  # taken off the servers, most likely
            raise
        self.seed += 1
        tag = f"{rl_name(a.name)}_g{a.game}_{self.seed}_"
        line = os.path.exists(os.path.join(self.f.lines, f"{lid}.json"))
        job = g.call("gucci_ai_rollout", level_id=lid, seconds=a.seconds, max_ticks=a.max_ticks,
                     temperature=1.0, seed=self.seed, max_episode_seconds=a.max_episode_seconds,
                     start_mix=START_HUMAN if info.get("human") or line else START_ALONE, tag=tag,
                     slice_ms=a.slice_ms, **self.rules(), **({"again": a.again} if a.again > 0 else {}), **({"run_dir": self.f.lines} if line else {}))["job"]
        st = orchestrate.wait_job(g, job, a.seconds + 300, f"level {lid}", lambda *_: None, poll=0.5)
        if st.get("state") != "done":
            raise RuntimeError(f"the rollout on {lid} {st.get('state')}: {st.get('error')}")
        r = st["result"]
        gbai.write_json_atomic(os.path.join(self.f.queue, f"{int(time.time() * 1000)}_g{a.game}.json"),
                               {"files": r.get("files") or [], "level_id": lid, "decisions": r.get("decisions"),
                                "ticks": r["ticks"], "episodes": r["episodes"], "completions": r["completions"],
                                "work_seconds": r["work_seconds"], "wall_seconds": time.time() - t0, "tps": r["tps"],
                                "best_percent": r["best_percent_from_start"]})
        self.log(f"{info['name']}: {r['ticks']} ticks in {r['episodes']} episodes "
                 f"({r['ticks'] / r['tps'] / max(1, r['episodes']):.2f} s each), {r['ticks_per_second']:.0f} ticks/s, "
                 f"{r['ticks'] / max(1e-9, time.time() - t0):.0f}/s with opening the level, "
                 f"{r['completions']} finished, from the start up to {r['best_percent_from_start']:.1f}%")
        if self.group:
            if self.group.visited(lid, time.time()):
                self.alone(lid, info["name"])
            self.group.save()

    def alone(self, lid, name):
        """How far it gets on the open level from the start, without Practice."""
        job = self.game.call("gucci_ai_play", max_attempts=CHECK_ATTEMPTS, max_seconds=20, practice=False,
                             judge=False, **self.rules())["job"]
        r = orchestrate.wait_job(self.game, job, 120, f"alone {lid}", lambda *_: None, poll=0.2).get("result") or {}
        got = [float(x["percent"]) for x in r.get("deaths") or []] + ([100.0] if r.get("completed") else [])
        if not got:
            return
        what = self.group.checked(lid, got[0], sum(got) / len(got), time.time())
        st = self.group.st
        self.log(f"alone, {name}: best guess {got[0]:.1f}%, on average {sum(got) / len(got):.1f}%"
                 f"{' -> ' + what if what else ''} ({len(st['beaten'])} beaten, {len(st['now'])} now, "
                 f"{len(st['later'])} later)")

    def exam(self):
        """How far it gets from the start, best of EXAM_ATTEMPTS, on the easiest exam levels (never trained on) and on
        the main levels it trains on."""
        done = gbai.read_json(self.exam_file()) if os.path.exists(self.exam_file()) else {}
        if time.time() - float(done.get("at") or 0) < self.args.exam_minutes * 60:
            return
        row = {"time": gbai.now_iso(), "iteration": self.iteration()}
        for x in exam_levels(self.f):
            try:
                orchestrate.open_level(self.game, x[0], settle=0.5)
                job = self.game.call("gucci_ai_play", max_attempts=EXAM_ATTEMPTS, max_seconds=60, practice=False,
                                     judge=False, **self.rules())["job"]
                st = orchestrate.wait_job(self.game, job, 400, f"exam {x[1]}", lambda *_: None, poll=0.5)
                pct = (st.get("result") or {}).get("best_percent")
                row[x[1]] = None if pct is None else round(float(pct), 1)
            except TimeoutError as e:
                self.log(f"exam {x[1]}: {e}")
                row[x[1]] = None
        self.f.append("exams.csv", row)
        gbai.write_json_atomic(self.exam_file(), {"at": time.time()})
        self.log("exam: " + json.dumps(row))

    def exam_file(self):
        return os.path.join(self.f.dir, "last_exam.json")

    def iteration(self):
        p = os.path.join(self.f.dir, "last.json")
        return gbai.read_json(p).get("iteration") if os.path.exists(p) else 0

    def run(self):
        bad = 0
        try:
            while not self.f.stopping():
                behind = sum(int(e.get("decisions") or 0) for _, e in self.f.waiting()) > 3 * self.args.batch
                share = self.args.practice_share
                practice = share > 0 and (behind or self.spent["practice"] * (1 - share) <= self.spent["rollout"] * share)
                if behind and not practice:
                    time.sleep(2)  # the learner is behind: play with a newer pilot instead
                    continue
                try:
                    self.ensure()
                    if self.args.game == 0:
                        self.exam()
                    t0 = time.time()
                    self.practice() if practice else self.rollout()
                    self.spent["practice" if practice else "rollout"] += time.time() - t0
                    bad = 0
                except Exception as e:  # noqa: BLE001 - one bad level or a crash never ends it
                    bad += 1
                    self.log(f"trouble ({bad} in a row): {e!r}")
                    if bad >= 2 or not (self.game and self.game.alive()):
                        self.close()
                    time.sleep(min(600, 5 * bad * bad))
        finally:
            self.close()
        self.log(f"stopped: {self.f.stopping()}")


def rl_name(name):
    return "".join(c if c.isalnum() or c in "-_" else "_" for c in name)


def exam_levels(folder):
    out = [(int(x["level_id"]), x["name"]) for x in gbai.read_json(gbai.HELDOUT_PATH)["levels"]
           if x.get("tier") in EXAM_TIERS]
    return out + [(k, v["name"]) for k, v in sorted(folder.levels().items()) if k <= 22]


# ---- learning --------------------------------------------------------------------

def learn(folder, args, log):
    if not os.path.exists(os.path.join(folder.dir, "play", "pilot.gbnn")):
        steps.install(folder.root, args.name, log)
    folder.make_pool()
    cfg = json.loads(args.settings) if args.settings else {}
    learner = steps.Learner(folder.root, args.name, cfg, log)
    t_last = time.time()
    while not folder.stopping():
        entries, n = [], 0
        for path, e in folder.waiting():
            entries.append((path, e))
            n += int(e.get("decisions") or 0)
            if n >= args.batch:
                break
        if n < args.batch:
            time.sleep(0.5)
            continue
        files = [f for _, e in entries for f in e["files"]]
        st = learner.update(files)
        steps.install(folder.root, args.name, log)
        levels = folder.levels()
        for _, e in entries:
            lv = levels.get(int(e["level_id"]))
            if lv and e["episodes"]:
                alive = e["ticks"] / e["tps"] / e["episodes"]
                lv["alive"] = round(alive if not lv["episodes"] else 0.7 * lv["alive"] + 0.3 * alive, 3)
                lv["episodes"] += e["episodes"]
                lv["finished"] = lv.get("finished", 0) + e["completions"]
                lv["best"] = max(lv.get("best", 0.0), e["best_percent"])
        gbai.write_json_atomic(folder.levels_file, {str(k): v for k, v in sorted(levels.items())})
        for path, e in entries:
            for f in e["files"]:
                base = f[:-len(".json")]
                for ext in [x for x, _, _ in rl_ppo.ROLLOUT_ARRAYS] + [".json"]:
                    if os.path.exists(base + ext):
                        os.remove(base + ext)
            os.remove(path)
        ticks, now = sum(e["ticks"] for _, e in entries), time.time()
        row = {"time": gbai.now_iso(), "iteration": st["iteration"], "ticks": ticks,
               "ticks_per_hour": round(ticks * 3600 / max(1e-9, now - t_last)),
               **{k: round(v, 5) if isinstance(v, float) else v for k, v in st.items() if k != "iteration"}}
        t_last = now
        folder.append("curve.csv", row)
        gbai.write_json_atomic(os.path.join(folder.dir, "last.json"), row)
        log(json.dumps(row))
    log(f"stopped: {folder.stopping()}")


def show(folder):
    for name, n in (("curve.csv", 6), ("exams.csv", 6)):
        p = os.path.join(folder.dir, name)
        if os.path.exists(p):
            with open(p, encoding="utf-8") as f:
                lines = f.read().splitlines()
            print("\n".join([lines[0]] + lines[1:][-n:]) + "\n")
    lv = sorted(folder.levels().items(), key=lambda x: -x[1]["alive"])
    for k, v in lv[:12] + lv[-5:]:
        print(f"{k:>10} {v['name'][:28]:<28} {v['alive']:6.2f} s an episode, {v['episodes']} episodes, "
              f"{v.get('finished', 0)} finished, best from the start {v.get('best', 0):.1f}%")


def main(argv=None):
    ap = argparse.ArgumentParser(description="Play and learn at the same time.")
    ap.add_argument("role", choices=["learn", "play", "show"])
    ap.add_argument("--root", default=None)
    ap.add_argument("--name", default="steps", help="the run's folder under AI_ROOT")
    ap.add_argument("--end", default="", help='stop at this local time, "2026-12-31 05:00"')
    ap.add_argument("--min-free-gb", type=float, default=8, help="stop when the drive has less room than this")
    ap.add_argument("--batch", type=int, default=750000, help="decisions an update")
    ap.add_argument("--settings", default="", help='learner settings as JSON, e.g. {"lr_actor": 1e-4}')
    ap.add_argument("--only", default="", help="learn: just these levels of the pool, by id: can it learn them at all?")
    ap.add_argument("--game", type=int, default=0, help="play: which game this is (0 also takes the exams)")
    ap.add_argument("--port", type=int, default=8790, help="play: its Assistant Access port")
    ap.add_argument("--seconds", type=float, default=60, help="play: time on a level")
    ap.add_argument("--max-ticks", type=int, default=250000,
                    help="play: ticks on a level, then the next one (short visits: more levels in an update)")
    ap.add_argument("--max-episode-seconds", type=float, default=20)
    ap.add_argument("--practice-share", type=float, default=0.0,
                    help="play: this share of the time goes to Practice, for lines to learn from (0: none, and 2026-12-28 "
                         "a pilot that learned from 52 of them played no better alone)")
    ap.add_argument("--practice-seconds", type=float, default=8, help="play: Practice on a level")
    ap.add_argument("--slice-ms", type=float, default=30, help="play: AI work per game frame")
    ap.add_argument("--max-game-mb", type=float, default=3000)
    ap.add_argument("--exam-minutes", type=float, default=90)
    ap.add_argument("--group", type=int, default=0,
                    help="play: this many levels at a time, easy ones first, until it beats them (0: the whole pool)")
    ap.add_argument("--line-seconds", type=float, default=0,
                    help="play: Practice first on a level without a human run or a line, for starting points along its "
                         "furthest line; with --group again now and then (0: none)")
    ap.add_argument("--games", type=int, default=1, help="play, with --group: how many games share the levels")
    ap.add_argument("--rehearse", type=float, default=0.25, help="play, with --group: visits to levels it has beaten")
    ap.add_argument("--clicks", type=int, default=0, help="play: at most this many clicks in any one second (0: any)")
    ap.add_argument("--shortest-ms", type=float, default=0, help="play: no press or pause shorter than this")
    ap.add_argument("--again", type=float, default=0, help="play: how often a death is followed by another try from shortly before it (0-1)")
    ap.add_argument("--whole-pool", type=float, default=0.0,
                    help="play, with --group: visits to any level of the pool, so it doesn't forget the others")
    ap.add_argument("--patience", type=int, default=48,
                    help="play, with --group: visits without getting further before another level takes its place")
    background.add_args(ap)
    args = ap.parse_args(argv)

    def log(*a):
        print(time.strftime("%m-%d %H:%M:%S"), *a, flush=True)

    folder = Folder(args, log)
    if args.role == "show":
        return show(folder)
    if args.role == "learn":
        background.setup(args, log)
        return learn(folder, args, log)
    if not os.path.exists(folder.levels_file):
        folder.make_pool()
    Player(folder, args, log).run()


if __name__ == "__main__":
    try:
        main()
    except gbai.DataError as e:
        sys.exit(f"step_loop: {e}")
