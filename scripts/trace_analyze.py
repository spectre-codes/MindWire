#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""MINDWIRE Phase 5 item 4D: per-thread run/ready time and worst 1 kHz loop gaps from traceprinter text.

    scripts/trace_analyze.py [--pidin FILE] TRACE.txt [TRACE.txt ...]

TRACE.txt = `traceprinter -f X.kev` output of a `tracelogger -w` file (scripts/qnx_trace_ab.sh). Thread states come
from the THREAD class events (THRUNNING, THREADY, THRECEIVE, ...), names from PROCCREATE_NAME / PROCTHREAD_NAME.
Time is unwrapped from the 32-bit cycle stamps (t:0x........) with TRACE_CYCLES_PER_SEC from the header.

Steady window: from the first tick of the arbiterd control loop + 1 s, to the last event.
- run / ready: time each thread spent RUNNING / READY in the window (state held until the thread's next state event).
- 1 kHz loops (plantd and arbiterd control threads): a "wake" = RUNNING after RECEIVE (the timer pulse). The gap
  between consecutive wakes; for the worst gap of each loop: when the thread left RECEIVE (pulse delivered -> READY
  or RUNNING), how long it was READY before RUNNING, and the longest stretch in the gap in which its CPU logged no
  event at all (no interrupt, no kernel call, no thread state).
  Classification (as measured): "READY, not running" if READY time > half of (gap - 1 ms);
  "no events on its CPU" if the CPU's longest silent stretch > half of (gap - 1 ms) (a vCPU that did not run:
  hypervisor steal, or the guest timer interrupt was not delivered); otherwise "other" (details printed).
QEMU/KVM numbers, not WCET.
"""
import argparse
import collections
import re
import sys

EV = re.compile(r"^t:0x([0-9a-fA-F]+)\s+CPU:\s*(\d+)\s+([A-Z_]+)\s*:\s*(\S+)\s*(.*)$")
KV = re.compile(r"(\w+):(\"[^\"]*\"|\S+)")
STATES = {"THRUNNING": "RUNNING", "THREADY": "READY", "THRECEIVE": "RECEIVE", "THREPLY": "REPLY", "THSEND": "SEND",
          "THNANOSLEEP": "NANOSLEEP", "THMUTEX": "MUTEX", "THCONDVAR": "CONDVAR", "THSEM": "SEM", "THSTOPPED": "STOPPED",
          "THINTR": "INTR", "THWAITPAGE": "WAITPAGE", "THDEAD": "DEAD", "THSIGWAITINFO": "SIGWAITINFO",
          "THJOIN": "JOIN", "THWAITTHREAD": "WAITTHREAD", "THSTACK": "STACK", "THSIGSUSPEND": "SIGSUSPEND",
          "THNET_SEND": "NET_SEND", "THNET_REPLY": "NET_REPLY", "THWAITCTX": "WAITCTX"}
WATCH = ("plantd", "arbiterd", "rescue_aid", "driver_detd", "telemetryd", "supervisord", "hogd")


def parse(path):
    hdr = {}
    cps = None
    ncpu = 0
    names = {}          # pid -> name
    tnames = {}         # (pid, tid) -> name
    evs = []            # (t_cycles, cpu, cls, ev, rest)
    first_cpu_ev = {}
    hi = 0
    prev = None
    wide64 = None
    with open(path, errors="replace") as f:
        for line in f:
            m = EV.match(line)
            if not m:
                if "::" in line and not evs:
                    k, _, v = line.partition("::")
                    hdr[k.strip()] = v.strip()
                elif evs and line[:1].isspace() and ":" in line:
                    # traceprinter prints the fields of name events on continuation lines ("   pid:1234")
                    t_, c_, cl_, e_, r_ = evs[-1]
                    evs[-1] = (t_, c_, cl_, e_, r_ + " " + line.strip())
                continue
            raw, cpu, cls, ev, rest = m.groups()
            if wide64 is None:
                wide64 = len(raw) > 8
            t = int(raw, 16)
            if not wide64:
                if prev is not None and t + hi < prev - (1 << 31):
                    hi += 1 << 32
                t += hi
            prev = t
            cpu = int(cpu)
            evs.append((t, cpu, cls, ev, rest))
    for t, cpu, cls, ev, rest in evs:
        if ev in ("PROCCREATE_NAME", "PROCTHREAD_NAME"):
            kv = dict(KV.findall(rest))
            if "pid" in kv and "name" in kv:
                nm = kv["name"].strip('"')
                if "tid" in kv:
                    tnames[(int(kv["pid"]), int(kv["tid"]))] = nm
                else:
                    names[int(kv["pid"])] = nm.rsplit("/", 1)[-1]
    cps = int(hdr.get("TRACE_CYCLES_PER_SEC", "0") or 0)
    ncpu = int(hdr.get("TRACE_CPU_NUM", "0") or 0)
    return hdr, cps, ncpu, names, tnames, evs


def analyse(path, pidin_txt):
    hdr, cps, ncpu, names, tnames, evs = parse(path)
    print(f"=== {path}")
    if not evs or not cps:
        print(f"no events ({len(evs)}) or no TRACE_CYCLES_PER_SEC ({cps})")
        return
    ms = lambda c: c * 1000.0 / cps
    t0 = evs[0][0]
    print(f"events {len(evs)}, CPUs {ncpu}, cycles/s {cps}, span {ms(evs[-1][0] - t0):.1f} ms; "
          f"out-of-order stamps (t < previous): {sum(1 for a, b in zip(evs, evs[1:]) if b[0] < a[0])}")
    cls_count = collections.Counter(e[2] for e in evs)
    print("events by class: " + ", ".join(f"{k} {v}" for k, v in cls_count.most_common()))
    drops = [(t, cpu, int(dict(re.findall(r"(\w+) = (\d+)", rest)).get("dropped_events", "0")))
             for t, cpu, cls, ev, rest in evs if cls == "CONTROL" and ev == "DROPPED"]
    if drops:
        print(f"TRACE INCOMPLETE: {len(drops)} DROPPED records, {sum(d[2] for d in drops)} events dropped by the kernel; "
              f"first at {ms(drops[0][0] - t0):.1f} ms. Numbers below cover only what was logged and are not valid "
              f"for the stretches that were dropped.")
    else:
        print("no DROPPED records: the kernel logged every event of the enabled classes")
    # thread state timelines
    st = {}                                   # (pid,tid) -> (state, t, cpu, prio)
    acc = collections.defaultdict(lambda: collections.Counter())
    prio = collections.defaultdict(collections.Counter)
    cpus = collections.defaultdict(collections.Counter)
    trans = collections.defaultdict(list)     # (pid,tid) -> [(t, state, cpu)]
    per_cpu = collections.defaultdict(list)   # cpu -> [t]
    run_on = collections.defaultdict(list)    # cpu -> [(t, (pid,tid))] from THRUNNING
    ints = collections.defaultdict(list)      # cpu -> [t] interrupt entries/deliveries
    last_snd = {}                             # cpu -> (t, server pid) of the last SND_MESSAGE
    blk_open = {}                             # (pid,tid) -> (t, state, server pid)
    blocks = collections.defaultdict(list)    # (pid,tid) -> [(t, state, server pid, duration)]
    for t, cpu, cls, ev, rest in evs:
        per_cpu[cpu].append(t)
        if cls == "COMM" and ev == "SND_MESSAGE":
            kvs = dict(KV.findall(rest))
            if "pid" in kvs:
                last_snd[cpu] = (t, int(kvs["pid"]))
        if cls == "INTERRUPT" and ev in ("INT_ENTR", "INT_DELIVER"):
            ints[cpu].append(t)
        if cls != "THREAD" or ev not in STATES:
            continue
        kv = dict(KV.findall(rest))
        try:
            key = (int(kv["pid"]), int(kv["tid"]))
        except (KeyError, ValueError):
            continue
        s = STATES[ev]
        if key in blk_open:
            bt, bs, bp = blk_open.pop(key)
            blocks[key].append((bt, bs, bp, t - bt))
        if s in ("REPLY", "SEND"):
            ls = last_snd.get(cpu)
            blk_open[key] = (t, s, ls[1] if ls and t - ls[0] < cps // 10000 else -1)
        if key in st:
            ps, pt, pc, pp = st[key]
            acc[key][ps] += t - pt
        p = int(kv.get("priority", "-1")) if kv.get("priority", "-1").lstrip("-").isdigit() else -1
        st[key] = (s, t, cpu, p)
        if s == "RUNNING":
            prio[key][p] += 1
            cpus[key][cpu] += 1
            run_on[cpu].append((t, key))
        trans[key].append((t, s, cpu))
    tend = evs[-1][0]

    def pname(pid):
        return names.get(pid, f"pid{pid}")

    def tname(key):
        return tnames.get(key) or f"{pname(key[0])}/{key[1]}"

    def running_at(cpu, x):
        lst = run_on[cpu]
        lo, hi = 0, len(lst)
        while lo < hi:
            mid = (lo + hi) // 2
            if lst[mid][0] <= x:
                lo = mid + 1
            else:
                hi = mid
        return tname(lst[lo - 1][1]) if lo else "?"

    # control threads: per process, the thread with the most RECEIVE->RUNNING wakes
    def wakes(key):
        w = []
        last = None
        left_recv = None
        ready_at = None
        for t, s, cpu in trans[key]:
            if last == "RECEIVE" and s != "RECEIVE":
                left_recv = t
                ready_at = t if s == "READY" else None
                if s == "RUNNING":
                    w.append((t, left_recv, None, cpu))
            elif last == "READY" and s == "RUNNING" and left_recv is not None and (not w or w[-1][1] != left_recv):
                w.append((t, left_recv, ready_at, cpu))
            last = s
        return w

    ctl = {}
    for proc in ("plantd", "arbiterd"):
        keys = [k for k in trans if pname(k[0]) == proc]
        if keys:
            best = max(keys, key=lambda k: len(wakes(k)))
            ctl[proc] = best
    if "arbiterd" not in ctl:
        print("arbiterd control thread not found in the trace (names: " +
              ", ".join(sorted(set(pname(k[0]) for k in trans))[:30]) + ")")
        return
    aw = wakes(ctl["arbiterd"])
    win0 = aw[0][0] + cps if aw else t0
    print(f"steady window: {ms(win0 - t0):.1f} .. {ms(tend - t0):.1f} ms after the first event ({ms(tend - win0):.1f} ms)")

    # run/ready in the window
    acc_w = collections.defaultdict(collections.Counter)
    cpus_w = collections.defaultdict(collections.Counter)
    maxready = collections.Counter()
    nrun = collections.Counter()
    for key, tr in trans.items():
        for (t, s, cpu), nxt in zip(tr, tr[1:] + [(tend, None, None)]):
            a, b = max(t, win0), min(nxt[0], tend)
            if b > a:
                acc_w[key][s] += b - a
            if s == "READY" and t >= win0:
                maxready[key] = max(maxready[key], nxt[0] - t)
            if s == "RUNNING" and t >= win0:
                nrun[key] += 1
                cpus_w[key][cpu] += 1
    W = tend - win0
    print(f"\nper-thread time in the steady window ({ms(W):.0f} ms): run / ready (ms and % of the window), "
          f"runs, longest single READY wait; prio and CPU as seen in RUNNING events")
    print(f"{'process':<12} {'tid':>4} {'role':<22} {'prio':>5} {'cpus':<10} {'run ms':>9} {'run %':>6} {'ready ms':>9} "
          f"{'ready %':>7} {'runs':>7} {'max ready ms':>12}  (cpus = CPUs it ran on in the window; all = over the whole trace, incl. before pinning)")
    rows = []
    for key in trans:
        pn = pname(key[0])
        if pn not in WATCH:
            continue
        pr = prio[key].most_common(1)[0][0] if prio[key] else -1
        role = ""
        if ctl.get(pn) == key:
            role = f"{pn} control (1 kHz)"
        elif pn == "arbiterd" and pr == 20:
            role = "arbiterd IPC pool"
        elif pn == "plantd" and pr == 20:
            role = "plantd grant pool"
        elif pn == "rescue_aid":
            role = "rescue_aid"
        rows.append((pn, key[1], role, pr, key))
    rows.sort(key=lambda r: (WATCH.index(r[0]), r[1]))
    for pn, tid, role, pr, key in rows:
        if acc_w[key]["RUNNING"] == 0 and acc_w[key]["READY"] == 0 and not role:
            continue
        cs = ",".join(str(c) for c, _ in sorted(cpus_w[key].items())) or "-"
        cs_all = ",".join(str(c) for c, _ in sorted(cpus[key].items()))
        print(f"{pn:<12} {tid:>4} {role:<22} {pr:>5} {cs:<10} {ms(acc_w[key]['RUNNING']):>9.1f} "
              f"{100.0 * acc_w[key]['RUNNING'] / W:>6.2f} {ms(acc_w[key]['READY']):>9.1f} {100.0 * acc_w[key]['READY'] / W:>7.3f} "
              f"{nrun[key]:>7} {ms(maxready[key]):>12.3f}  all {cs_all}")
    hog = [k for k in trans if pname(k[0]) == "hogd"]
    if hog:
        print(f"hogd threads: {len(hog)}, run ms total {sum(ms(acc_w[k]['RUNNING']) for k in hog):.0f}")

    # per-CPU silence
    for c in sorted(per_cpu):
        per_cpu[c].sort()

    def silence(cpu, a, b):
        ts = [t for t in per_cpu[cpu] if a <= t <= b]
        pts = [a] + ts + [b]
        best = max(((y - x), x) for x, y in zip(pts, pts[1:]))
        return best

    print("\nlongest stretch without any event, per CPU, in the steady window:")
    for c in sorted(per_cpu):
        d, at = silence(c, win0, tend)
        print(f"  CPU {c}: {ms(d):.3f} ms at {ms(at - t0):.1f} ms; events in window {sum(1 for t in per_cpu[c] if t >= win0)}")

    print("\nblocking message passing by the 1 kHz control threads in the steady window "
          "(SEND/REPLY-blocked stretches, by server process; server = the SND_MESSAGE just before on the same CPU):")
    for proc, key in ctl.items():
        per = collections.defaultdict(list)
        for bt, bs, bp, d in blocks[key]:
            if bt >= win0:
                per[(pname(bp) if bp >= 0 else "?", bs)].append((d, bt))
        for (srv, bs), lst in sorted(per.items(), key=lambda kv: -max(kv[1])[0]):
            d_max, t_max = max(lst)
            print(f"  {proc} -> {srv:<22} {bs:<5} n {len(lst):>6}, total {ms(sum(d for d, _ in lst)):9.3f} ms, "
                  f"p50 {ms(sorted(d for d, _ in lst)[len(lst) // 2]):.4f} ms, max {ms(d_max):.3f} ms at {ms(t_max - t0):.1f} ms"
                  + ("; > 0.5 ms at: " + ", ".join(f"{ms(b - t0):.1f} ({ms(d):.3f})" for d, b in sorted(lst, key=lambda x: x[1]) if ms(d) > 0.5)
                     if any(ms(d) > 0.5 for d, _ in lst) else ""))

    print("\n1 kHz loops: wake = RUNNING after RECEIVE (timer pulse); gaps between consecutive wakes in the steady window")
    for proc, key in ctl.items():
        w = [x for x in wakes(key) if x[0] >= win0]
        if len(w) < 2:
            print(f"  {proc}: {len(w)} wakes")
            continue
        gaps = sorted(((b[0] - a[0], a, b) for a, b in zip(w, w[1:])), key=lambda g: -g[0])
        allg = sorted(g[0] for g in gaps)
        p99 = allg[int(0.99 * (len(allg) - 1))]
        print(f"  {proc} (pid {key[0]} tid {key[1]}): wakes {len(w)} ({len(w) / (ms(W) / 1000.0):.1f}/s), "
              f"gap p50 {ms(allg[len(allg) // 2]):.3f} ms, p99 {ms(p99):.3f} ms, worst {ms(gaps[0][0]):.3f} ms, "
              f"> 2 ms: {sum(1 for g in allg if ms(g) > 2.0)}")
        for rank, (g, a, b) in enumerate(gaps[:3]):
            t_run, t_left, t_ready, cpu = b
            ready_ms = ms(t_run - t_ready) if t_ready is not None else 0.0
            sil, sil_at = silence(cpu, a[0], t_run)
            excess = ms(g) - 1.0
            on_cpu = running_at(cpu, sil_at)
            n_int = sum(1 for t in ints[cpu] if a[0] < t < t_run)
            if excess < 0.1:
                verdict = "on time (within 0.1 ms of the period)"
            elif ready_ms > excess / 2:
                verdict = "READY, not running (scheduling)"
            elif any(b0 >= a[0] and b0 < t_run and ms(dd) > excess / 2 for b0, bs0, bp0, dd in blocks[key]):
                b0, bs0, bp0, dd = max((x for x in blocks[key] if x[0] >= a[0] and x[0] < t_run), key=lambda x: x[3])
                verdict = (f"{bs0}-blocked on {pname(bp0) if bp0 >= 0 else '?'} for {ms(dd):.3f} ms from {ms(b0 - a[0]):.3f} ms "
                           f"(the thread's own blocking call; the timer pulses queued meanwhile)")
            elif ms(sil) > excess / 2:
                verdict = (f"no events on CPU {cpu} for {ms(sil):.3f} ms while '{on_cpu}' was current: "
                           + ("the vCPU was halted in the idle thread and the timer interrupt that ends the gap came late "
                              "(delivery by the hypervisor)" if on_cpu.startswith("idle") else
                              "a guest thread was current and the vCPU logged nothing (not run by the host = steal, "
                              "or a stretch with no kernel entry)"))
            else:
                verdict = "other"
            # who ran on that CPU while it was READY
            others = collections.Counter()
            if t_ready is not None:
                for k2, tr in trans.items():
                    for (t, s, c2), nxt in zip(tr, tr[1:] + [(tend, None, None)]):
                        if s == "RUNNING" and c2 == cpu:
                            ov = min(nxt[0], t_run) - max(t, t_ready)
                            if ov > 0:
                                others[f"{pname(k2[0])}/{k2[1]}"] += ov
            oth = ", ".join(f"{n} {ms(v):.3f} ms" for n, v in others.most_common(3))
            print(f"    #{rank + 1} gap {ms(g):.3f} ms ending at {ms(t_run - t0):.1f} ms on CPU {cpu}: pulse/left RECEIVE "
                  f"{ms(t_left - a[0]):.3f} ms after the previous wake; READY {ready_ms:.3f} ms; longest silence on CPU {cpu} "
                  f"in the gap {ms(sil):.3f} ms (at {ms(sil_at - a[0]):.3f}); events on CPU {cpu} in the gap "
                  f"{sum(1 for t in per_cpu[cpu] if a[0] < t < t_run)} (interrupts {n_int}) -> {verdict}" + (f"; ran on CPU {cpu} while READY: {oth}" if oth else ""))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--pidin")
    ap.add_argument("traces", nargs="+")
    a = ap.parse_args()
    pid_txt = open(a.pidin).read() if a.pidin else ""
    for p in a.traces:
        analyse(p, pid_txt)
        print()
    return 0


if __name__ == "__main__":
    sys.exit(main())
