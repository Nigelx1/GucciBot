"""Training a pilot that decides several ticks at once (2026-12-28).

The older pilot looks at the level and answers "hold or not" on every single
tick. This one (models.StepPilot) looks once every K ticks (4: 1/60 s at 240
TPS) and answers for all of them: keep the button as it is, or change it once,
at tick 0, 1, ... K-1. A quarter of the looking, deciding and learning for the
same playing time, and a change still lands on its exact tick.

    python tools/ai/steps.py imitate        # its start: what humans did (the
                                            # training levels' runs, exam levels left out)
    python tools/ai/steps.py update --files A.json B.json    # one PPO update
    python tools/ai/steps.py widen --hidden 512,512          # room for more, playing as before

step_loop.py plays and learns in a loop. Files under AI_ROOT\\<--name>\\:
start.pt (the imitation start), ppo.pt (both networks, both optimizers, the
counters), weights\\pilot.gbnn (what the mod plays).

What it learns from: 1 lost by dying, `finish` won by finishing, and nothing
else. A death counts less the further away it is (gamma 0.997 a tick: about a
third after 1.5 seconds), so living longer is always worth something.
"""
import argparse
import glob
import json
import math
import os
import sys
import time

import numpy as np
import torch
import torch.nn.functional as F

import background
import export
import gbai
import models
import rl_ppo

TICKS = 4


def defaults():
    return dict(gamma=0.997, lam=0.97, clip=0.2, epochs=2, minibatch=8192, lr_actor=1e-4, lr_critic=5e-4,
                lr_min=1e-5, lr_max=4e-4, target_kl=0.01, entropy=0.002, entropy_floor=0.08, entropy_cap=0.0,
                entropy_over=0.004, imitation=0.1, imitation_decay=0.99, imitation_least=0.0, imitation_off=0.004,
                finish=1.0, grad_clip=0.5, warmup_epochs=4, human_ticks=300000, reuse=1.0, reuse_updates=12, seed=0,
                line_steps=200, line_batch=2048, lr_lines=1e-4, line_rows=6000, flip_cost=0.0)


def folder(root, name, *parts):
    p = os.path.join(root, name, *parts)
    os.makedirs(p, exist_ok=True)
    return p


# ---- the data --------------------------------------------------------------------

def labels(act, ticks=TICKS):
    """For every tick t of a run: 0 when the button stays as it was for ticks t .. t+ticks-1, else 1 + how many
    ticks until it changes. `act` is the button on each tick; before the first one it's released."""
    a = np.asarray(act, np.uint8).reshape(-1)
    n = len(a)
    changes = np.flatnonzero(np.diff(np.concatenate([[0], a]).astype(np.int8)))
    t = np.arange(n)
    if len(changes) == 0:
        return np.zeros(n, np.int64)
    k = np.searchsorted(changes, t)
    gap = np.where(k < len(changes), changes[np.minimum(k, len(changes) - 1)] - t, ticks)
    return np.where(gap < ticks, gap + 1, 0).astype(np.int64)


class Rows:
    """Compact rows as torch tensors; batch(idx) expands them to what the networks see."""

    def __init__(self, state, scan, tok, geo):
        t = torch.from_numpy
        self.state, self.scan = t(np.ascontiguousarray(state)), t(np.ascontiguousarray(scan))
        self.tok, self.geo = t(np.ascontiguousarray(tok)), t(np.ascontiguousarray(geo))

    PARTS = ("state", "scan", "tok", "geo")

    def __len__(self):
        return len(self.state)

    def take(self, idx):
        """Those rows alone, copied."""
        out = Rows.__new__(Rows)
        for k in self.PARTS:
            setattr(out, k, getattr(self, k)[idx])
        return out

    @staticmethod
    def join(parts):
        out = Rows.__new__(Rows)
        for k in Rows.PARTS:
            setattr(out, k, torch.cat([getattr(p, k) for p in parts]))
        return out

    def batch(self, idx):
        return gbai.expand_torch(self.state[idx], self.scan[idx], self.tok[idx], self.geo[idx])


class Lines:
    """The furthest line Practice found on every level (<name>\\lines\\<level>.*, brought there by step_loop.py's
    players), as rows to learn from. Playing alone, the pilot dies at the same few places over and over; these go
    past them."""

    PARTS = (("state", ".state.f32", np.float32, gbai.STATE_DIM), ("scan", ".scan.u8", np.uint8, gbai.SCAN_DIM),
             ("tok", ".tok.u8", np.uint8, gbai.TOK_DIM), ("geo", ".geo.f32", np.float32, gbai.GEO_DIM))
    END = 240  # the last second before a death is what led to it

    def __init__(self, path, ticks, layout_hash, rows=6000, seed=0, log=print):
        self.path, self.ticks, self.layout_hash, self.rows, self.log = path, ticks, layout_hash, rows, log
        self.rng = np.random.default_rng(seed)
        self.have = {}  # level: (the file's time, Rows, labels, percent)

    def refresh(self):
        """Takes in what's new. How many levels changed."""
        new = 0
        for name in os.listdir(self.path) if os.path.isdir(self.path) else ():
            if not name.endswith(".json"):
                continue
            f, lid = os.path.join(self.path, name), name[:-5]
            try:
                at = os.path.getmtime(f)
                if lid in self.have and self.have[lid][0] == at:
                    continue
                got = self.read(f)
            except (OSError, ValueError, KeyError) as e:
                self.log(f"line {name}: {e}")
                continue
            self.have[lid] = (at, *got)
            new += 1
        return new

    def read(self, f):
        h = gbai.read_json(f)
        n = int(h["ticks"])
        if h["layout_hash"] != self.layout_hash:
            raise ValueError("made with another layout of what the pilot sees")
        use = n if h["completed"] else int(h["died_tick"] if h["died_tick"] is not None else n) - self.END
        if use < self.END:
            return None, None, float(h["percent"])
        idx = np.arange(use) if use <= self.rows else np.sort(self.rng.choice(use, self.rows, replace=False))
        d = {k: np.array(np.memmap(f[:-5] + ext, dt, "r", shape=(n, dim))[idx]) for k, ext, dt, dim in self.PARTS}
        gbai.clean_compact(d["state"], d["tok"], d["geo"])
        y = labels(np.fromfile(f[:-5] + ".act.u8", np.uint8), self.ticks)[idx]
        return Rows(d["state"], d["scan"], d["tok"], d["geo"]), torch.from_numpy(y), float(h["percent"])

    def batches(self, count, size):
        """Random ticks, every one as likely: (Rows, labels) at a time."""
        lines = [v for v in self.have.values() if v[1] is not None]
        if not lines:
            return
        share = np.array([len(v[2]) for v in lines], float)
        share /= share.sum()
        for _ in range(count):
            # a few levels a batch would pull it their way: many, a handful of ticks from each
            n = self.rng.multinomial(size, share)
            parts, ys = [], []
            for v, k in zip(lines, n):
                if k:
                    i = torch.from_numpy(self.rng.integers(0, len(v[2]), k))
                    parts.append(v[1].take(i))
                    ys.append(v[2][i])
            yield Rows.join(parts), torch.cat(ys)

    def percent(self):
        return float(np.mean([v[3] for v in self.have.values()])) if self.have else 0.0


def human_rows(root, ticks, count, fold=None, log=print, seed=0):
    """Random ticks of the training levels' human runs with their labels: (train Rows, y, val Rows, y, layout).
    fold (k, K): that share of the levels is kept out, to see how it does on levels it never saw."""
    runs, _ = gbai.list_runs(root, "human")
    runs, layout_hash = gbai.pick_layout(runs)
    split = gbai.make_split(runs, gbai.Showcase(), fold, seed, usable=lambda r: r.usable_ticks() > ticks)
    rng = np.random.default_rng(seed)
    out = []
    for which, share in (("train", 1.0), ("val", 0.15)):
        use = split[which] if fold or which == "train" else []
        total = sum(r.usable_ticks() - ticks for r in use)
        parts, ys = {k: [] for k in ("state", "scan", "tok", "geo")}, []
        for r in use:
            u = r.usable_ticks() - ticks
            k = min(u, max(1, int(round(count * share * u / max(1, total)))))
            idx = np.sort(rng.choice(u, k, replace=False))
            for key in parts:
                parts[key].append(np.array(getattr(r, key)[idx]))
            ys.append(labels(np.asarray(r.act), ticks)[idx])
            r.close()
        if not ys:
            out += [None, None]
            continue
        d = {k: np.concatenate(v) for k, v in parts.items()}
        gbai.clean_compact(d["state"], d["tok"], d["geo"])
        out += [Rows(d["state"], d["scan"], d["tok"], d["geo"]), torch.from_numpy(np.concatenate(ys))]
        log(f"{which}: {len(out[-1])} ticks of {len(use)} runs, the button changes within {ticks} ticks in "
            f"{100.0 * float((out[-1] > 0).float().mean()):.2f}%")
    return (*out, layout_hash)


# ---- the start: what humans did ----------------------------------------------------

def imitate(root, name, ticks=TICKS, hidden=(256, 256), count=1500000, epochs=6, batch=2048, lr=1e-3, fold=(0, 8),
            seed=0, log=print):
    """Learns the odds of what a human does next, plainly weighted, so that playing by those odds is playing like
    them. Keeps the epoch that does best on the levels left out."""
    models.set_seed(seed)
    X, y, Xv, yv, layout_hash = human_rows(root, ticks, count, fold, log, seed)
    n = len(y)
    mean, std = gbai.moments((X.batch(torch.arange(a, min(n, a + 16384))).numpy() for a in range(0, n, 16384)),
                             gbai.OBS_DIM)
    model = models.StepPilot(gbai.OBS_DIM, hidden, ticks)
    model.set_norm(mean, std)
    opt = torch.optim.AdamW(model.parameters(), lr=lr, weight_decay=1e-4)
    total, step, best = epochs * math.ceil(n / batch), 0, None

    def check():
        model.eval()
        loss, hit = 0.0, 0.0
        with torch.no_grad():
            for a in range(0, len(yv), 16384):
                idx = torch.arange(a, min(len(yv), a + 16384))
                z = model(Xv.batch(idx))
                loss += float(F.cross_entropy(z, yv[idx], reduction="sum"))
                hit += float(torch.softmax(z, 1)[torch.arange(len(idx)), yv[idx]][yv[idx] > 0].sum())
        model.train()
        return loss / len(yv), hit / max(1, int((yv > 0).sum()))

    for epoch in range(epochs):
        t0, losses = time.time(), []
        order = torch.randperm(n)
        for a in range(0, n, batch):
            for g in opt.param_groups:
                g["lr"] = models.lr_at(step, total, lr)
            idx = order[a:a + batch]
            loss = F.cross_entropy(model(X.batch(idx)), y[idx])
            opt.zero_grad()
            loss.backward()
            torch.nn.utils.clip_grad_norm_(model.parameters(), 1.0)
            opt.step()
            step += 1
            losses.append(loss.item())
        val, hit = check() if Xv is not None else (float(np.mean(losses)), float("nan"))
        log(f"epoch {epoch + 1}/{epochs}: loss {np.mean(losses):.4f}, on levels left out {val:.4f} (a human's change "
            f"got {100 * hit:.1f}% of the odds), {time.time() - t0:.0f} s")
        if best is None or val < best[0]:
            best = (val, {k: v.clone() for k, v in model.state_dict().items()}, epoch + 1)
    model.load_state_dict(best[1])
    model.eval()
    path = os.path.join(folder(root, name), "start.pt")
    models.save_checkpoint(path, {"model_config": model.config(), "model_state": model.state_dict(),
                                  "layout_hash": layout_hash, "epoch": best[2], "val_loss": float(best[0])})
    golden = X.batch(torch.linspace(0, n - 1, 6).long()).numpy()
    export.export_model(model, layout_hash, os.path.join(folder(root, name, "weights"), "pilot.gbnn"), golden,
                        note="the start: what humans did")
    log(f"kept epoch {best[2]} ({best[0]:.4f}) -> {path}")
    return path


# ---- learning from its own playing ---------------------------------------------------

def load_state(root, name, cfg, log=print):
    """(actor, critic, their optimizers, counters): from <name>\\ppo.pt, else the imitation start and a new critic."""
    path = os.path.join(folder(root, name), "ppo.pt")
    ck = None
    if os.path.exists(path):
        ck = models.load_checkpoint(path)
        actor = models.build(ck["actor_config"])
        actor.load_state_dict(ck["actor_state"])
        critic = rl_ppo.Value(ck["critic_config"]["n_in"], ck["critic_config"]["hidden"])
        critic.load_state_dict(ck["critic_state"])
        st = ck["state"]
    else:
        start = os.path.join(folder(root, name), "start.pt")
        actor, sk = models.from_checkpoint(start)
        critic = rl_ppo.Value(actor.n_in, (256, 256))
        with torch.no_grad():
            critic.in_mean.copy_(actor.in_mean)
            critic.in_std.copy_(actor.in_std)
        st = {"iteration": 0, "decisions": 0, "warm": False, "layout_hash": sk["layout_hash"], "lr": cfg["lr_actor"]}
        log(f"starts from {start} and a new critic")
    opt_a = torch.optim.Adam(actor.parameters(), lr=st["lr"])
    opt_c = torch.optim.Adam(critic.parameters(), lr=cfg["lr_critic"])
    if ck:
        opt_a.load_state_dict(ck["opt_actor"])
        opt_c.load_state_dict(ck["opt_critic"])
    return actor, critic, opt_a, opt_c, st


def widen(net, hidden, seed=0):
    """The same function in a wider network of the same kind: the old units as they are, the new ones listening to
    everything, and nothing listening to them yet (their outgoing weights start at 0)."""
    hidden = [int(h) for h in hidden]
    if len(hidden) != len(net.hidden) or any(a < b for a, b in zip(hidden, net.hidden)):
        raise gbai.DataError(f"{hidden} doesn't hold {net.hidden}")
    torch.manual_seed(seed)
    new = models.StepPilot(net.n_in, hidden, net.ticks) if isinstance(net, models.StepPilot) else \
        type(net)(net.n_in, hidden)
    with torch.no_grad():
        new.in_mean.copy_(net.in_mean)
        new.in_std.copy_(net.in_std)
        for a, b in zip(net.layers, new.layers):
            out, into = a.weight.shape
            b.weight[:out, into:] = 0.0
            b.weight[:out, :into] = a.weight
            b.bias[:out] = a.bias
    return new


def save_state(root, name, actor, critic, opt_a, opt_c, st):
    models.save_checkpoint(os.path.join(folder(root, name), "ppo.pt"), {
        "actor_config": actor.config(), "actor_state": actor.state_dict(),
        "critic_config": critic.config(), "critic_state": critic.state_dict(),
        "opt_actor": opt_a.state_dict(), "opt_critic": opt_c.state_dict(), "state": st})


def install(root, name, log=print):
    """<name>\\weights\\pilot.gbnn, checked, to <name>\\play\\pilot.gbnn: the folder the games play from."""
    src = os.path.join(folder(root, name, "weights"), "pilot.gbnn")
    ok, worst, _ = export.check_golden(src)
    if not ok:
        raise RuntimeError(f"{src} doesn't reproduce its golden vectors (worst {worst:.3g}); not installed")
    dst = os.path.join(folder(root, name, "play"), "pilot.gbnn")
    with open(src, "rb") as f:
        gbai.write_bytes_atomic(dst, f.read())
    return dst


def rewards(d, finish):
    """Dying -1, finishing +finish, nothing else (from the rollout's own reward, where a death took 1 and the end
    gave 2 on top of the way made)."""
    end = d["done"].astype(bool)
    died = end & (d["reward"] < 0.5)
    return np.where(died, -1.0, np.where(end, finish, 0.0)).astype(np.float32), died


class Learner:
    """Both networks in memory between updates, so a loop can call update() again and again."""

    def __init__(self, root, name, cfg=None, log=print):
        self.root, self.name, self.log = root, name, log
        self.cfg = dict(defaults(), **(cfg or {}))
        self.actor, self.critic, self.opt_a, self.opt_c, self.st = load_state(root, name, self.cfg, log)
        self.ticks = self.actor.ticks
        self.human = None
        self.past = []  # a sample of what the last updates learned from (not saved: a restart begins without)
        self.lines = Lines(os.path.join(root, name, "lines"), self.ticks, self.st["layout_hash"],
                           int(self.cfg["line_rows"]), int(self.cfg["seed"]), log)
        self.opt_l = torch.optim.AdamW(self.actor.parameters(), lr=self.cfg["lr_lines"], weight_decay=1e-4)

    def imitation(self):
        """(weight now, Rows, labels) of the human ticks it's still pulled toward."""
        c = self.cfg
        w = max(c["imitation_least"], c["imitation"] * c["imitation_decay"] ** self.st["iteration"])
        if w < c["imitation_off"]:
            self.human = None
            return 0.0, None, None
        if self.human is None:
            X, y, _, _, _ = human_rows(self.root, self.ticks, c["human_ticks"], None, self.log)
            self.human = (X, y)
        return w, *self.human

    def learn_lines(self):
        """What the lines from Practice did, plainly weighted: (levels, new ones, loss before, loss after)."""
        c, new, losses = self.cfg, self.lines.refresh(), []
        for g in self.opt_l.param_groups:
            g["lr"] = c["lr_lines"]
        for X, y in self.lines.batches(int(c["line_steps"]), int(c["line_batch"])):
            loss = F.cross_entropy(self.actor(X.batch(torch.arange(len(y)))), y)
            self.opt_l.zero_grad()
            loss.backward()
            torch.nn.utils.clip_grad_norm_(self.actor.parameters(), 1.0)
            self.opt_l.step()
            losses.append(loss.item())
        k = max(1, len(losses) // 10)
        return (len(self.lines.have), new, *((float(np.mean(losses[:k])), float(np.mean(losses[-k:]))) if losses
                                             else (0.0, 0.0)))

    def update(self, files):
        c, st, t0 = self.cfg, self.st, time.time()
        d, headers = rl_ppo.load_rollouts(files, st["layout_hash"])
        n = len(d["act"])
        if n == 0:
            raise gbai.DataError("the rollouts hold nothing")
        for h in headers:
            if int(h.get("window") or 0) != self.ticks:
                raise gbai.DataError(f"a rollout of {h.get('level_id')} was played by another kind of pilot")
        gamma = c["gamma"] ** self.ticks
        rew, died = rewards(d, c["finish"])
        # A change the click rules let nothing come of (marked by the game): nothing to learn there.
        counts = d["act"] < 128
        d["act"] = d["act"] & 127
        if c["flip_cost"]:
            # Most presses change nothing, so nothing ever told it to leave them out: it pressed more and more at
            # random (the entropy went from 0.2 to 0.45 in a day). A little lost for each says: only when it helps.
            rew = rew - np.float32(c["flip_cost"]) * ((d["act"] > 0) & counts)
        rows = Rows(d["state"], d["scan"], d["tok"], d["geo"])
        act, old, temp = (torch.from_numpy(d["act"].astype(np.int64)), torch.from_numpy(d["logp"]),
                          torch.from_numpy(d["temp"])[:, None])
        rng = np.random.default_rng([c["seed"], st["iteration"]])
        mb = int(c["minibatch"])

        def values():
            with torch.no_grad():
                return torch.cat([self.critic(rows.batch(torch.arange(a, min(n, a + 32768))))
                                  for a in range(0, n, 32768)]).numpy()

        def advantages():
            v = values()
            return v, *rl_ppo.gae(rew, v, d["done"], d["trunc"], d["ep"], gamma, c["lam"])

        def batches():
            order = torch.from_numpy(rng.permutation(n))
            return [order[a:a + mb] for a in range(0, n, mb)]

        v, adv, ret = advantages()
        if not st["warm"]:
            # A new critic knows nothing: it learns this batch before the pilot listens to it.
            for _ in range(int(c["warmup_epochs"])):
                rt = torch.from_numpy(ret)
                for idx in batches():
                    loss = F.mse_loss(self.critic(rows.batch(idx)), rt[idx])
                    self.opt_c.zero_grad()
                    loss.backward()
                    self.opt_c.step()
                v, adv, ret = advantages()
            st["warm"] = True
        A = torch.from_numpy((adv - adv.mean()) / (adv.std() + 1e-8))
        R = torch.from_numpy(ret)
        # One batch comes from a handful of levels. With a sample of the last
        # updates' play next to it, an update sees many: what helps in one
        # level only doesn't get to push the others out. The clipped ratio is
        # to the odds of the pilot that played them, so old play counts less
        # the more the pilot has changed since.
        W = torch.from_numpy(counts.astype(np.float32))
        new, mine = n, {"act": act, "old": old, "temp": temp, "A": A, "R": R, "W": W}
        fresh = rows
        if self.past:
            rows = Rows.join([rows] + [p["rows"] for p in self.past])
            act, old, temp, A, R, W = (torch.cat([v] + [p[k] for p in self.past]) for k, v in mine.items())
            n = len(act)
        w, Xh, yh = self.imitation()
        for g in self.opt_a.param_groups:
            g["lr"] = st["lr"]
        seen = {k: [] for k in ("pl", "vl", "ent", "kl", "clip", "il")}
        for epoch in range(int(c["epochs"])):
            kls = []
            for idx in batches():
                x = rows.batch(idx)
                logs = F.log_softmax(self.actor(x) / temp[idx], 1)
                logp = logs.gather(1, act[idx][:, None])[:, 0]
                diff = logp - old[idx]
                ratio = torch.exp(diff)
                pl = -(torch.min(ratio * A[idx], torch.clamp(ratio, 1 - c["clip"], 1 + c["clip"]) * A[idx]) *
                       W[idx]).sum() / W[idx].sum().clamp(min=1.0)
                ent = -(logs.exp() * logs).sum(1).mean()
                loss = pl
                if float(ent.detach()) < c["entropy_floor"]:
                    loss = loss - c["entropy"] * ent  # only when it stops trying anything
                elif c["entropy_cap"] and float(ent.detach()) > c["entropy_cap"]:
                    loss = loss + c["entropy_over"] * ent  # and only when it mostly guesses
                if w:
                    hi = torch.from_numpy(rng.integers(0, len(yh), max(256, len(idx) // 4)))
                    il = F.cross_entropy(self.actor(Xh.batch(hi)), yh[hi])
                    loss = loss + w * il
                    seen["il"].append(il.item())
                self.opt_a.zero_grad()
                loss.backward()
                torch.nn.utils.clip_grad_norm_(self.actor.parameters(), c["grad_clip"])
                self.opt_a.step()
                vl = F.mse_loss(self.critic(x), R[idx])
                self.opt_c.zero_grad()
                vl.backward()
                torch.nn.utils.clip_grad_norm_(self.critic.parameters(), c["grad_clip"])
                self.opt_c.step()
                with torch.no_grad():  # how far this update moved it: only the new play says that
                    now = idx < new
                    if bool(now.any()):
                        kls.append(float(((ratio - 1) - diff)[now].mean()))
                        seen["clip"].append(float(((ratio[now] - 1).abs() > c["clip"]).float().mean()))
                for k, t in (("pl", pl), ("vl", vl), ("ent", ent)):
                    seen[k].append(t.item())
            seen["kl"].append(float(np.mean(kls)))
            if seen["kl"][-1] > 2.0 * c["target_kl"]:
                break
        # The step size follows how far the pilot moved.
        if seen["kl"][-1] > 2.0 * c["target_kl"]:
            st["lr"] = max(c["lr_min"], st["lr"] / 1.5)
        elif seen["kl"][-1] < 0.5 * c["target_kl"]:
            st["lr"] = min(c["lr_max"], st["lr"] * 1.5)
        keep = int(new * c["reuse"] / max(1, c["reuse_updates"]))
        if keep:
            some = torch.from_numpy(np.sort(rng.choice(new, keep, replace=False)))
            self.past.append({"rows": fresh.take(some), **{k: v[some] for k, v in mine.items()}})
            del self.past[:-int(c["reuse_updates"])]
        lines = self.learn_lines()
        st["iteration"] += 1
        st["decisions"] += new
        golden = fresh.batch(torch.linspace(0, new - 1, 6).long()).numpy()
        self.actor.eval()
        export.export_model(self.actor, st["layout_hash"],
                            os.path.join(folder(self.root, self.name, "weights"), "pilot.gbnn"), golden, note="PPO")
        self.actor.train()
        save_state(self.root, self.name, self.actor, self.critic, self.opt_a, self.opt_c, st)
        m = {k: (float(np.mean(a)) if a else 0.0) for k, a in seen.items()}
        eps = int(d["done"].sum() + d["trunc"].sum())
        var = float(np.var(ret))
        return {"iteration": st["iteration"], "decisions": new, "episodes": eps, "deaths": int(died.sum()),
                "seconds_alive": new * self.ticks / 240.0 / max(1, eps), "entropy": m["ent"], "value_loss": m["vl"],
                "explained": 1.0 - float(np.var(ret - v)) / var if var > 1e-9 else 0.0, "kl": seen["kl"][-1],
                "epochs": len(seen["kl"]), "clip_share": m["clip"], "imitation_loss": m["il"], "imitation_weight": w,
                "lr": st["lr"], "seconds": round(time.time() - t0, 1),
                "lines": lines[0], "lines_new": lines[1], "lines_percent": self.lines.percent(),
                "lines_loss": lines[3]}  # (at the end: curve.csv keeps its columns)


def main(argv=None):
    ap = argparse.ArgumentParser(description="Train a pilot that decides several ticks at once.")
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("imitate")
    p.add_argument("--count", type=int, default=1500000, help="human ticks to learn from")
    p.add_argument("--epochs", type=int, default=6)
    p.add_argument("--ticks", type=int, default=TICKS, help="how many ticks it decides at once")
    p.add_argument("--hidden", default="256,256")
    u = sub.add_parser("update")
    u.add_argument("--files", nargs="+", required=True)
    v = sub.add_parser("widen")
    v.add_argument("--hidden", default="512,512", help="both networks of ppo.pt, wider, playing as before")
    for q in (p, u, v):
        q.add_argument("--root", default=None)
        q.add_argument("--name", default="steps", help="its folder under AI_ROOT")
        background.add_args(q)
    args = ap.parse_args(argv)
    background.setup(args)
    root = gbai.ai_root(args.root)
    if args.cmd == "imitate":
        imitate(root, args.name, args.ticks, models.parse_ints(args.hidden), args.count, args.epochs)
    elif args.cmd == "widen":
        actor, critic, _, _, st = load_state(root, args.name, defaults())
        actor, critic = (widen(n, models.parse_ints(args.hidden)) for n in (actor, critic))
        save_state(root, args.name, actor, critic, torch.optim.Adam(actor.parameters(), lr=st["lr"]),
                   torch.optim.Adam(critic.parameters(), lr=defaults()["lr_critic"]), st)
        print(f"{args.name}: {actor.config()}")
    else:
        files = [f for g in args.files for f in glob.glob(g)]
        print(json.dumps(Learner(root, args.name).update(files), indent=1))


if __name__ == "__main__":
    try:
        main()
    except gbai.DataError as e:
        sys.exit(f"steps: {e}")
