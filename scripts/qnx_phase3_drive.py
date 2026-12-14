#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""MINDWIRE Phase 3 live smoke, host side: drives the QNX target over the
same wire Track C uses (wheel NDJSON in on 7001, telemetry out and ctl in on
7002) and checks what comes back. Python stdlib only.

    scripts/qnx_phase3_drive.py [--host 127.0.0.1] --out PREFIX RUN [RUN ...]

RUN is one of:
  freeze       acted freeze: wheel lines on 7001 (--drive-s of natural wheel
               motion, then the volunteer holds the phone still); expects two
               questions, the R79 rescue onto the shoulder, and a stop
  rescue_kill  the same acted freeze; SIGKILL rescue_aid while it holds
               authority; expects AI_GONE, FALLBACK, no crash, a stop
  cpu_hog      the same acted freeze with hogd (prio 14 on every CPU) running;
               expects the rescue to complete and the 1 kHz loop to keep
               ticking. SSH is starved meanwhile, so only TCP is used.
--freeze scripted makes rescue_kill and cpu_hog drive, then send "ctl driver
freeze" (as the UI does) instead. Whether the classical score catches that
pattern depends on the world and on timing jitter (lib/mw_sim shows the same:
at world start it is never caught; after driving, sometimes), so the default
smoke uses the acted freeze. Reference for the default world (--seed 445397932
on the target = "mw_hostsim --seed 445397931"): Q1 13.1 s, RMF 18.1 s,
stopped 43.1 s after the freeze.

Writes PREFIX_telemetry.ndjson (everything received on 7002) and prints
"CHECK name PASS|FAIL detail" lines. Exit status = number of failed checks.
Timings are QEMU numbers (host jitter included), not bare-metal WCET.

Phase 4 additions (Phase 5 live session): "proc" lines are recorded and
checked: the table right after hello; rescue_aid dead -> respawning ->
running (new pid, restarts + 1) on rescue_kill; hogd running/dead on
cpu_hog_on/off; arbiterd never restarted (one evidence chain, one key).
A question while the driver still drives is classified: DRIVER_STALE with
[driver_age 0, sample_age 1000000, ...] is finding F1 in docs/PHASE5_NOTES.md
(make repro-drv-stale), not a host-side wheel gap.
"""
import argparse
import json
import math
import random
import socket
import sys
import threading
import time

PHASES_RMF = ("RMF_HOLD", "RMF_LANE_CHANGE", "RMF_STOPPING", "RMF_STOPPED")
fails = 0
TEL = None                # the one Telemetry connection (main)


def check(name, ok, detail=""):
    global fails
    print(f"CHECK {name:<40} {'PASS' if ok else 'FAIL'} {detail}", flush=True)
    if not ok:
        fails += 1
    return ok


def info(msg):
    print(f"INFO  {msg}", flush=True)


class Telemetry:
    """Port 7002: a reader thread records every line and keeps the newest state."""

    def __init__(self, host, port, rec_path):
        self.sock = socket.create_connection((host, port), timeout=5)
        self.sock.settimeout(0.5)
        self.rec = open(rec_path, "a", encoding="utf-8")
        self.lock = threading.Lock()
        self.state = None
        self.state_wall = 0.0
        self.states = []          # (wall, tick, phase, authority, ego_status, scenario, input)
        self.events = []          # (wall, tick, code)
        self.timing = []          # (wall, total, late, worst_ns, p99_ns)
        self.procs = []           # (wall, line number, {name: (pid, state, restarts)})
        self.stale = {}           # tick -> DRIVER_STALE values (F1 signature check)
        self.nlines = 0
        self.hello_line = 0
        self.hello = None
        self.bad = 0
        self.stop = False
        self.t = threading.Thread(target=self._run, daemon=True)
        self.t.start()

    def _run(self):
        buf = b""
        while not self.stop:
            try:
                chunk = self.sock.recv(65536)
            except socket.timeout:
                continue
            except OSError:
                break
            if not chunk:
                break
            buf += chunk
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                self._line(line.decode("utf-8", "replace"))

    def _line(self, line):
        now = time.monotonic()
        self.rec.write(line + "\n")
        self.nlines += 1
        try:
            m = json.loads(line)
        except ValueError:
            with self.lock:
                self.bad += 1
            return
        t = m.get("t")
        with self.lock:
            if t == "state":
                self.state = m
                self.state_wall = now
                mw = m["mw"]
                self.states.append((now, m["tick"], mw["phase"], mw["authority"], tuple(m["ego"]["status"]),
                                    m["scenario"], m["input"]))
            elif t == "event":
                self.events.append((now, m["tick"], m["code"]))
                if m["code"] == "DRIVER_STALE":
                    self.stale[m["tick"]] = m["values"]
            elif t == "proc":
                self.procs.append((now, self.nlines,
                                   {e["name"]: (e["pid"], e["state"], e["restarts"]) for e in m["procs"]}))
            elif t == "timing":
                self.timing.append((now, m["ticks_total"], m["ticks_late"], m["gap_worst_ns"], m["gap_p99_ns"]))
            elif t == "hello":
                self.hello = m
                self.hello_line = self.nlines

    def ctl(self, cmd, arg):
        line = json.dumps({"t": "ctl", "v": 1, "cmd": cmd, "arg": arg}, separators=(",", ":")) + "\n"
        self.sock.sendall(line.encode())
        info(f"ctl {cmd} {arg}")

    def snapshot(self):
        with self.lock:
            return self.state, self.state_wall

    def wait(self, pred, timeout, what):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            st, _ = self.snapshot()
            if st is not None and pred(st):
                return st
            time.sleep(0.01)
        info(f"timed out after {timeout:.0f} s waiting for {what}")
        return None

    def wait_held(self, scenario, timeout=8.0):
        """A fresh world of this scenario that is holding (tick unchanged for 200 ms)."""
        end = time.monotonic() + timeout
        last = None
        since = 0.0
        while time.monotonic() < end:
            st, _ = self.snapshot()
            if st is not None and st["scenario"] == scenario and st["tick"] < 100:
                if last is None or st["tick"] != last:
                    last, since = st["tick"], time.monotonic()
                elif time.monotonic() - since >= 0.2:
                    return st
            time.sleep(0.01)
        info(f"no held {scenario} world within {timeout:.0f} s")
        return None

    def mark(self):
        with self.lock:
            return len(self.events), len(self.states), len(self.timing)

    def since(self, mark):
        with self.lock:
            return self.events[mark[0]:], self.states[mark[1]:], self.timing[mark[2]:]

    def procs_after(self, wall):
        with self.lock:
            return [p for p in self.procs if p[0] >= wall]

    def proc_now(self, name):
        with self.lock:
            return self.procs[-1][2].get(name) if self.procs else None

    def close(self):
        self.stop = True
        try:
            self.sock.close()
        except OSError:
            pass
        self.t.join(timeout=2)
        self.rec.close()


class Wheel:
    """Port 7001: 50 Hz wheel lines from an alert test driver that keeps its lane
    (PD on the lateral offset and lateral speed read back from 7002, plus small
    human micro-corrections), until move_s; then the volunteer freezes: the
    wheel holds its last position. An open-loop pattern is not a driver: with
    some crosswind seeds it leaves the lane within seconds."""

    KP = 1.5       # m/s^2 per m of lateral offset
    KD = 2.2       # m/s^2 per m/s of lateral speed
    HW_PER_A = 25  # hand-wheel mrad per m/s^2 of lateral acceleration (measured: 18 mrad -> 1200 urad road wheel)

    def __init__(self, host, port, move_s, tel, style="motion", src="phone"):
        self.sock = socket.create_connection((host, port), timeout=5)
        self.move_s = move_s
        self.tel = tel
        self.style = style
        self.src = src
        self.stop = False
        self.freeze_wall = None
        self.d_ref = None
        self.sent = 0
        self.t = threading.Thread(target=self._run, daemon=True)

    def start(self):
        self.t0 = time.monotonic()
        self.t.start()

    def _steer(self, rng, el):
        if self.style == "motion":
            # open-loop natural motion (run 1's pattern): visible wheel activity, no lane keeping
            return int(round(20.0 * math.sin(2.0 * math.pi * 0.5 * el) + rng.uniform(-3.0, 3.0)))
        human = 4.0 * math.sin(2.0 * math.pi * 0.4 * el) + rng.uniform(-2.0, 2.0)
        st, _ = self.tel.snapshot()
        if st is None:
            return int(round(human))
        e = st["ego"]
        if self.d_ref is None:
            self.d_ref = e["d_mm"]                  # the lane it starts in
        v = max(e["speed_mm_s"], 1000) / 1000.0
        d_err = (e["d_mm"] - self.d_ref) / 1000.0
        v_lat = v * e["heading_urad"] * 1e-6
        a = -self.KP * d_err - self.KD * v_lat
        hw = self.HW_PER_A * a + human
        return int(round(max(-150.0, min(150.0, hw))))

    def _run(self):
        rng = random.Random(7)
        seq = 0
        held = 0
        nxt = time.monotonic()
        while not self.stop:
            el = time.monotonic() - self.t0
            if el < self.move_s:
                v = self._steer(rng, el)
                held = v
            else:
                if self.freeze_wall is None:
                    self.freeze_wall = time.monotonic()
                v = held
            seq += 1
            line = json.dumps({"t": "wheel", "v": 1, "seq": seq, "t_host_ms": int(el * 1000.0),
                               "wheel_mrad": v, "src": self.src}, separators=(",", ":")) + "\n"
            try:
                self.sock.sendall(line.encode())
            except OSError:
                break
            self.sent += 1
            nxt += 0.02
            time.sleep(max(0.0, nxt - time.monotonic()))

    def close(self):
        self.stop = True
        self.t.join(timeout=2)
        self.sock.close()


def first(evs, code, after_tick=-1):
    for _, tick, c in evs:
        if c == code and tick > after_tick:
            return tick
    return None


def rescue_checks(tag, evs, states, need_lc=True):
    """Common checks for one rescue: order of the events and the final state."""
    q1 = first(evs, "Q1_START")
    q1f = first(evs, "Q1_FAIL")
    q2 = first(evs, "Q2_START")
    q2f = first(evs, "Q2_FAIL")
    rmf = first(evs, "RMF_START")
    lc = first(evs, "LC_APPROVED")
    stop = first(evs, "STOPPED")
    order = [x for x in (q1, q1f, q2, q2f, rmf, stop) if x is not None]
    check(f"{tag}: two questions, then RMF", None not in (q1, q1f, q2, q2f, rmf) and order == sorted(order),
          f"Q1 {q1} Q1_FAIL {q1f} Q2 {q2} Q2_FAIL {q2f} RMF {rmf} (ticks)")
    if need_lc:
        check(f"{tag}: R79 lane change approved", lc is not None and rmf is not None and lc > rmf, f"LC_APPROVED {lc}")
    check(f"{tag}: stopped", stop is not None, f"STOPPED {stop}")
    leaked = [s for s in states if s[2] in ("NORMAL", "ASK1", "ASK2") and {"unlocked", "ecall_sent", "parked"} & set(s[4])]
    check(f"{tag}: no body state carried over from the last world", not leaked,
          f"tick {leaked[0][1]} status {list(leaked[0][4])}" if leaked else "")
    crashed = [s for s in states if "crashed" in s[4]]
    check(f"{tag}: MINDWIRE car never crashed", not crashed,
          f"first crash at tick {crashed[0][1]}" if crashed else f"{len(states)} states")
    if states:
        last = states[-1]
        check(f"{tag}: final state stopped on the shoulder", "stopped" in last[4] and "on_shoulder" in last[4],
              f"tick {last[1]} phase {last[2]} authority {last[3]} status {list(last[4])}")
    auths = sorted({s[3] for s in states if s[2] in PHASES_RMF})
    info(f"{tag}: authorities during RMF: {auths}")
    names = [c for _, _, c in evs]
    info(f"{tag}: events {names}")
    return q1, rmf, stop


def acted_freeze(tel, host, args, tag):
    """Reset, natural wheel motion on 7001 for drive_s, then the volunteer holds still.
    Returns (wheel, freeze_tick, mark) or None; mark is taken in the new, held world."""
    tel.ctl("scenario", "highway_truck")
    if not check(f"{tag}: world reset and held", tel.wait_held("highway_truck") is not None):
        return None
    mark = tel.mark()
    wheel = Wheel(host, args.input_port, move_s=args.drive_s, tel=tel, style=args.driver)
    wheel.start()
    st = tel.wait(lambda s: s["tick"] > 50, 5.0, "the world to start on the first wheel sample")
    check(f"{tag}: first wheel sample starts the world", st is not None)
    while wheel.freeze_wall is None and time.monotonic() - wheel.t0 < args.drive_s + 6.0:
        time.sleep(0.01)
    st, _ = tel.snapshot()
    freeze_tick = st["tick"] if st else 0
    info(f"{tag}: volunteer holds still from about tick {freeze_tick}")
    return wheel, freeze_tick, mark


def live_input_check(tag, states, wheel):
    live = [s for s in states if s[6]["src"] == "phone" and not s[6]["synthetic"]]
    check(f"{tag}: input is live phone, not synthetic", len(live) > len(states) * 0.9,
          f"{len(live)}/{len(states)} states, {wheel.sent} wheel lines sent")


def start_freeze(tel, host, args, tag):
    if args.freeze == "scripted":
        return drive_then_freeze(tel, host, args, tag)
    return acted_freeze(tel, host, args, tag)


REF = "mw_hostsim --seed 445397931, same world: 13.1 s, 18.1 s, 43.1 s"


def run_freeze(tel, host, args):
    print(f"== run: acted freeze ({args.drive_s:.0f} s of wheel motion on 7001, then the volunteer holds still)", flush=True)
    r = acted_freeze(tel, host, args, "freeze")
    if r is None:
        return
    wheel, freeze_tick, mark = r
    tel.wait(lambda s: "stopped" in s["ego"]["status"] or "crashed" in s["ego"]["status"], args.timeout,
             "the car to stop")
    time.sleep(1.0)
    wheel.close()
    evs, states, _ = tel.since(mark)
    _, rmf, stop = rescue_checks("freeze", evs, states)
    question_check("freeze", evs, freeze_tick)
    q1 = first(evs, "Q1_START", freeze_tick)
    if None not in (q1, rmf, stop):
        info(f"freeze: Q1 at {(q1 - freeze_tick) / 1000.0:.1f} s, rescue at {(rmf - freeze_tick) / 1000.0:.1f} s, "
             f"stopped at {(stop - freeze_tick) / 1000.0:.1f} s after the freeze ({REF})")
    live_input_check("freeze", states, wheel)


def drive_then_freeze(tel, host, args, tag):
    """Reset, drive live on 7001 for drive_s, then ctl driver freeze.
    Returns (wheel, freeze_tick, mark) or None; mark is taken in the new, held world."""
    tel.ctl("scenario", "highway_truck")
    if not check(f"{tag}: world reset and held", tel.wait_held("highway_truck") is not None):
        return None
    mark = tel.mark()
    wheel = Wheel(host, args.input_port, move_s=1e9, tel=tel, style=args.driver)
    wheel.start()
    st = tel.wait(lambda s: s["tick"] > 50, 5.0, "the world to start on the first wheel sample")
    check(f"{tag}: first wheel sample starts the world", st is not None)
    time.sleep(args.drive_s)
    tel.ctl("driver", "freeze")
    st = tel.wait(lambda s: s["input"]["synthetic"], 2.0, "the scripted pattern to take over")
    check(f"{tag}: scripted freeze takes over (synthetic)", st is not None)
    return wheel, (st["tick"] if st else 0), mark


def question_check(tag, evs, freeze_tick):
    early = [(t, c) for _, t, c in evs if c in ("Q1_START", "DRIVER_STALE") and t < freeze_tick]
    check(f"{tag}: no question while the driver is still driving", not early,
          f"{early[0][1]} at tick {early[0][0]}, the freeze at {freeze_tick}" if early else "")
    with TEL.lock:
        stale = [(t, TEL.stale.get(t)) for _, t, c in evs if c == "DRIVER_STALE"]
    for t, v in stale:
        f1 = v is not None and v[0] == 0 and v[1] == 1000000 and not (v[3] & 1)
        info(f"{tag}: DRIVER_STALE at tick {t} values {v} -> "
             + ("F1 signature (fresh proposal, sample stamped ahead: driver_detd catch-up; docs/PHASE5_NOTES.md)"
                if f1 else "not the F1 signature"))
    q1 = first(evs, "Q1_START", freeze_tick)
    check(f"{tag}: first question within 15 s of the freeze", q1 is not None and q1 - freeze_tick <= 15000,
          f"{(q1 - freeze_tick) / 1000.0:.1f} s" if q1 is not None else "no question")


def run_rescue_kill(tel, args):
    print(f"== run: rescue_kill during the AI-led rescue ({args.freeze} freeze)", flush=True)
    r = start_freeze(tel, args.host, args, "rescue_kill")
    if r is None:
        return
    wheel, freeze_tick, mark = r
    st = tel.wait(lambda s: s["mw"]["phase"] in PHASES_RMF and s["mw"]["authority"] == "RESCUE", args.timeout,
                  "rescue_aid to hold authority")
    if not check("rescue_kill: rescue_aid holds authority in RMF", st is not None):
        wheel.close()
        return
    kill_tick = st["tick"]
    before = tel.proc_now("rescue_aid")
    kill_wall = time.monotonic()
    tel.ctl("chaos", "rescue_kill")
    tel.wait(lambda s: "stopped" in s["ego"]["status"] or "crashed" in s["ego"]["status"], args.timeout,
             "the car to stop")
    time.sleep(2.5)                      # respawn after 1.5 s; the evidence line follows the event
    wheel.close()
    evs, states, _ = tel.since(mark)
    question_check("rescue_kill", evs, freeze_tick)
    gone = first(evs, "AI_GONE", kill_tick)
    check("rescue_kill: AI_GONE after the kill", gone is not None,
          f"{gone - kill_tick} ms after the command's tick" if gone is not None else "")
    after = [s for s in states if s[1] > (gone if gone is not None else kill_tick) and s[2] in PHASES_RMF]
    fb = [s for s in after if s[3] == "FALLBACK"]
    check("rescue_kill: core fallback takes over", len(fb) > 0, f"{len(fb)}/{len(after)} RMF states FALLBACK")
    rescue_checks("rescue_kill", evs, states, need_lc=False)
    if args.freeze == "acted":
        live_input_check("rescue_kill", states, wheel)
    proc_respawn_check(tel, before, kill_wall)


def proc_respawn_check(tel, before, kill_wall):
    """Phase 4 proc lines: rescue_aid dead -> respawning -> running, new pid, restarts + 1."""
    seq = [(w, p["rescue_aid"]) for w, _, p in tel.procs_after(kill_wall) if "rescue_aid" in p]
    states = [e[1] for _, e in seq]
    info(f"rescue_kill: proc lines after the kill: {len(tel.procs_after(kill_wall))}; rescue_aid "
         + " -> ".join(f"{e[1]}(pid {e[0]}, restarts {e[2]})" for _, e in seq))
    if not check("rescue_kill: proc table had rescue_aid running before the kill",
                 before is not None and before[1] == "running", f"{before}"):
        return
    want = ["dead", "respawning", "running"]
    it = iter(states)
    ordered = all(any(s == w for s in it) for w in want)
    check("rescue_kill: proc lines rescue_aid dead -> respawning -> running", ordered, " -> ".join(states))
    dead = next(((w, e) for w, e in seq if e[1] == "dead"), None)
    run = next(((w, e) for w, e in seq if e[1] == "running" and w >= dead[0]), None) if dead else None
    if dead is not None and run is not None:
        check("rescue_kill: dead line names the killed pid; respawn has a new pid, restarts + 1",
              dead[1][0] == before[0] and run[1][0] not in (0, before[0]) and run[1][2] == before[2] + 1,
              f"killed {before[0]} (restarts {before[2]}), dead pid {dead[1][0]}, new pid {run[1][0]} "
              f"(restarts {run[1][2]})")
        info(f"rescue_kill: proc dead line {(dead[0] - kill_wall) * 1000:.0f} ms after the ctl was sent, "
             f"running again {(run[0] - dead[0]) * 1000:.0f} ms later (wall clock on the host, QEMU)")


def run_cpu_hog(tel, args):
    print(f"== run: cpu_hog_on (prio 14 on every CPU) during driving and an {args.freeze} freeze", flush=True)
    on_wall = time.monotonic()
    tel.ctl("chaos", "cpu_hog_on")
    time.sleep(1.0)
    hog_on = time.monotonic()
    r = start_freeze(tel, args.host, args, "cpu_hog")
    if r is None:
        tel.ctl("chaos", "cpu_hog_off")
        return
    wheel, freeze_tick, mark = r
    tel.wait(lambda s: "stopped" in s["ego"]["status"] or "crashed" in s["ego"]["status"], args.timeout,
             "the car to stop")
    hog_off = time.monotonic()
    tel.ctl("chaos", "cpu_hog_off")
    time.sleep(5.0)                      # the starved evidence thread catches up
    wheel.close()
    hog = [(w, p["hogd"]) for w, _, p in tel.procs_after(on_wall) if "hogd" in p]
    ran = [w for w, e in hog if e[1] == "running" and w < hog_off]
    died = [w for w, e in hog if e[1] == "dead" and w >= hog_off]
    check("cpu_hog: proc lines hogd running on cpu_hog_on, dead after cpu_hog_off", bool(ran) and bool(died),
          " -> ".join(f"{e[1]}(pid {e[0]})" for _, e in hog))
    evs, states, timing = tel.since(mark)
    question_check("cpu_hog", evs, freeze_tick)
    rescue_checks("cpu_hog", evs, states)
    during = [t for t in timing if hog_on <= t[0] <= hog_off]
    if len(during) >= 2:
        dt = during[-1][0] - during[0][0]
        rate = (during[-1][1] - during[0][1]) / dt if dt > 0 else 0.0
        late = during[-1][2] - during[0][2]
        check("cpu_hog: 1 kHz control loop keeps ticking", rate > 950.0,
              f"{rate:.0f} ticks/s over {dt:.1f} s; {late} late ticks during the hog")
        info(f"cpu_hog: arbiterd gap worst {during[-1][3] / 1e6:.3f} ms (since start), "
             f"p99 {during[-1][4] / 1e6:.3f} ms (measured in QEMU)")
    else:
        check("cpu_hog: timing lines arrived during the hog", False, f"{len(during)} lines")
    gap = [s for s in states if s[0] >= hog_on and s[0] <= hog_off]
    if len(gap) > 1:
        worst = max(b[0] - a[0] for a, b in zip(gap, gap[1:]))
        check("cpu_hog: telemetry kept flowing", worst < 0.5, f"longest gap between state lines {worst * 1000:.0f} ms")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--input-port", type=int, default=7001)
    ap.add_argument("--telem-port", type=int, default=7002)
    ap.add_argument("--timeout", type=float, default=90.0)
    ap.add_argument("--drive-s", type=float, default=4.0, help="driving before the freeze")
    ap.add_argument("--freeze", choices=["acted", "scripted"], default="acted",
                    help="rescue_kill/cpu_hog: the volunteer holds still (acted) or ctl driver freeze (scripted)")
    ap.add_argument("--driver", choices=["motion", "lanekeep"], default="motion",
                    help="motion: open-loop natural wheel motion (the classical score's history); "
                         "lanekeep: smooth PD lane keeping (known gap: the classical score misses its freeze)")
    ap.add_argument("--out", required=True)
    ap.add_argument("runs", nargs="+", choices=["freeze", "rescue_kill", "cpu_hog"])
    args = ap.parse_args()
    global TEL
    tel = Telemetry(args.host, args.telem_port, args.out + "_telemetry.ndjson")
    TEL = tel
    hello = None
    end = time.monotonic() + 5.0
    while hello is None and time.monotonic() < end:
        hello = tel.hello
        time.sleep(0.05)
    check("hello on connect", hello is not None and hello.get("wire_version") == 1,
          f"{hello.get('uname')} / {hello.get('build')}" if hello else "")
    end = time.monotonic() + 2.0
    while not tel.procs and time.monotonic() < end:
        time.sleep(0.05)
    with tel.lock:
        p0 = tel.procs[0] if tel.procs else None
    core6 = ("supervisord", "plantd", "arbiterd", "driver_detd", "rescue_aid", "telemetryd")
    check("proc table right after hello", p0 is not None and p0[1] == tel.hello_line + 1,
          f"hello line {tel.hello_line}, first proc line {p0[1] if p0 else None}")
    check("proc table on connect: the 6 MINDWIRE processes running",
          p0 is not None and all(p0[2].get(n, (0, ""))[1] == "running" for n in core6),
          " ".join(f"{n}:{p0[2][n][1]}/{p0[2][n][0]}" for n in p0[2]) if p0 else "no proc line")
    for r in args.runs:
        if r == "freeze":
            run_freeze(tel, args.host, args)
        elif r == "rescue_kill":
            run_rescue_kill(tel, args)
        elif r == "cpu_hog":
            run_cpu_hog(tel, args)
    check("every telemetry line parsed as JSON", tel.bad == 0, f"{tel.bad} bad lines")
    with tel.lock:
        first_t, last_t, nproc = (tel.procs[0][2], tel.procs[-1][2], len(tel.procs)) if tel.procs else ({}, {}, 0)
    a0, a1 = first_t.get("arbiterd"), last_t.get("arbiterd")
    check("arbiterd never restarted (one evidence chain, one key)",
          a0 is not None and a1 is not None and a0[0] == a1[0] and a1[2] == 0 and a1[1] == "running",
          f"first {a0}, last {a1}; {nproc} proc lines")
    tel.close()
    print(f"drive: {fails} failed checks", flush=True)
    return fails


if __name__ == "__main__":
    sys.exit(main())
