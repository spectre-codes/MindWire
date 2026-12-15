#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# MINDWIRE Phase 5 item 3: seed corpora for the fuzz targets, from recordings/*.jsonl and
# host/web/fixtures/ (plus a few constructed lines/programs, each named "c_*").
#   python3 fuzz/make_seeds.py OUTDIR      -> OUTDIR/<target>/<name>   (and a count per target on stdout)
# Targets: nj_parse, nj_evidence, replay, core_props (nn seeds come from fuzz/gen_nn_seeds.c).
# Deterministic: the same inputs give the same seed files.
import glob
import hashlib
import json
import os
import re
import struct
import sys

SRC = sorted(glob.glob("recordings/*.jsonl")) + sorted(glob.glob("host/web/fixtures/*"))
MAX_WHEEL_LINES = 300          # wheel lines are near-identical; keep a spread, not all 12k
REPLAY_WINDOW = 40
REP = [1, 1, 1, 1, 2, 3, 5, 8, 13, 21, 34, 55, 100, 200, 400, 1000]


def put(outdir, target, name, data):
    d = os.path.join(outdir, target)
    os.makedirs(d, exist_ok=True)
    if isinstance(data, str):
        data = data.encode()
    with open(os.path.join(d, name), "wb") as f:
        f.write(data)


def h(b):
    return hashlib.sha1(b.encode() if isinstance(b, str) else b).hexdigest()[:12]


def read_lines(path):
    with open(path, "rb") as f:
        return [ln.rstrip(b"\r\n").decode("utf-8", "replace") for ln in f]


def nj_seeds(outdir, files):
    wheel, other, evid = [], {}, []
    for path in files:
        for ln in read_lines(path):
            if ln.startswith('{"t":"wheel"'):
                wheel.append(ln)
            elif ln.startswith('{"t":"evidence"'):
                evid.append(ln)
            elif ln.startswith('{"t":"'):
                kind = ln[6:ln.find('"', 6)]
                other.setdefault(kind, [])
                if len(other[kind]) < 20:
                    other[kind].append(ln)
    step = max(1, len(wheel) // MAX_WHEEL_LINES)
    lines = wheel[::step][:MAX_WHEEL_LINES]
    lines += [re.sub(r',"rec_step":\d+', "", ln) for ln in lines[:100]]     # the schema line without rec_step
    for v in other.values():
        lines += v
        lines += [re.sub(r',"rec_step":\d+', "", ln) for ln in v]
    # constructed: every ctl command/argument ctl_arg_ok() names, plus the optional wheel keys
    for a in ["straight", "curve", "highway_truck", "volunteer_protocol"]:
        lines.append('{"t":"ctl","v":1,"cmd":"scenario","arg":"%s"}' % a)
    for a in ["rescue_kill", "rescue_stop", "rescue_cont", "rescue_nan", "rescue_hallucinate_gap", "cpu_hog_on",
              "cpu_hog_off", "breakout_probe", "driver_kill", "link_drop"]:
        lines.append('{"t":"ctl","v":1,"cmd":"chaos","arg":"%s"}' % a)
    for a in ["live", "freeze", "automatism", "clonic", "slow_drift", "stuck_throttle", "replay:rec_01.jsonl"]:
        lines.append('{"t":"ctl","v":1,"cmd":"driver","arg":"%s"}' % a)
    lines.append('{"t":"ctl","v":1,"cmd":"record","arg":"stop"}')
    lines.append('{"t":"ctl","v":1,"cmd":"record","arg":"start:session_1"}')
    lines.append('{"t":"wheel","v":1,"seq":7,"t_host_ms":123,"wheel_mrad":-250,"src":"phone","eyes_open":true,"face":false}')
    lines.append('{ "t" : "wheel" , "v" : 1 , "seq" : 0 , "t_host_ms" : 0 , "wheel_mrad" : 0 , "src" : "replay" }')
    n = 0
    for ln in sorted(set(lines)):
        put(outdir, "nj_parse", ("c_" if ln.startswith('{ "t"') else "") + h(ln), ln)
        n += 1
    m = 0
    for ln in sorted(set(evid)):
        put(outdir, "nj_evidence", h(ln), ln)
        m += 1
    return n, m


def replay_seeds(outdir, files):
    n = 0
    for path in files:
        lines = read_lines(path)
        if not lines:
            continue
        head = [ln for ln in lines if '"kind":"header"' in ln][:1]
        body = [ln for ln in lines if ln.startswith('{"t":"wheel"') or ln.startswith('{"t":"ctl"')]
        ends = [ln for ln in lines if '"kind":"end"' in ln][:1]
        chunks = [lines[:REPLAY_WINDOW]]
        if body:
            mids = sorted({0, len(body) // 3, len(body) // 2, (2 * len(body)) // 3, max(0, len(body) - REPLAY_WINDOW)})
            chunks += [head + body[i:i + REPLAY_WINDOW] + ends for i in mids]
            ctl = [i for i, ln in enumerate(body) if ln.startswith('{"t":"ctl"')]
            chunks += [head + body[max(0, i - 5):i + 10] + ends for i in ctl[:8]]
        for c in chunks:
            txt = "\n".join(c) + "\n"
            put(outdir, "replay", h(txt), txt)
            n += 1
    return n


def wheel_program(lines, mode):
    """A recording's wheel samples as a core_props program (op 2 = hand wheel + rate, held REP[i] ticks)."""
    out = bytearray(struct.pack("<BII", mode, 0x4D57, 1000))
    prev_t, prev_w, steps = None, None, 0
    for ln in lines:
        try:
            j = json.loads(re.sub(r',"rec_step":\d+', "", ln))
        except ValueError:
            continue
        if j.get("t") != "wheel":
            continue
        t, w = int(j["t_host_ms"]), int(j["wheel_mrad"])
        dt = 17 if prev_t is None else max(1, min(1000, t - prev_t))
        rate = 0 if prev_w is None else int((w - prev_w) * 1000 / dt)
        rep_i = min(range(16), key=lambda i: abs(REP[i] - dt))
        w16 = max(-32768, min(32767, w))
        r16 = max(-32768, min(32767, rate))
        out += struct.pack("<Bhh", (rep_i << 4) | 2, w16, r16)
        steps += REP[rep_i]
        prev_t, prev_w = t, w
        if steps >= 2000:
            break
    return bytes(out), steps


def core_seeds(outdir, files):
    n = 0
    for path in files:
        lines = [ln for ln in read_lines(path) if ln.startswith('{"t":"wheel"')]
        if len(lines) < 10:
            continue
        for start in (0, len(lines) // 2):
            for mode in (0, 3):
                prog, steps = wheel_program(lines[start:], mode)
                if steps > 0:
                    put(outdir, "core_props", "rec_%s_m%d" % (h(prog), mode), prog)
                    n += 1
    # constructed: driver input lost -> questions time out -> RMF (jump mode, physics on); rescue asks for the
    # shoulder; then a held wheel gesture for a handback. And a no-driver history-mode run of 2,000 ticks.
    def op(code, rep_i=0, fmt="", *vals):
        return struct.pack("<B" + fmt, (rep_i << 4) | code, *vals)
    deep = bytearray(struct.pack("<BII", 3, 7, 50000))
    deep += op(3, 0, "B", 0xE0)                          # driver: no flags, not alive, age NONE
    deep += op(0, 12)                                    # hold 100 ticks
    for _ in range(12):
        deep += op(12, 0, "H", 2500) + op(0, 12)         # jump 2.5 s, then hold 100 ticks
    deep += op(5, 0, "hhbB", 0, -2000, -1, 3)            # rescue: brake 2 m/s^2, LC to the shoulder, VALID|REQ_LC
    deep += op(0, 15)                                    # hold 1,000 ticks
    deep += op(3, 0, "B", 0x13)                          # driver back: valid, phone, alive, age 0
    deep += op(2, 14, "hh", 0, 400)                      # 400 mrad/s gesture, 400 ticks
    deep += op(2, 13, "hh", 0, -400)
    put(outdir, "core_props", "c_deep_rmf_handback", bytes(deep))
    hist = bytearray(struct.pack("<BII", 0, 9, 0xFFFFF000))   # history mode, tick wraps mid-run
    hist += op(3, 0, "B", 0xE0) + op(0, 15) + op(4, 0, "H", 150) + op(0, 15)
    put(outdir, "core_props", "c_hist_nodriver_wrap", bytes(hist))
    aeb = bytearray(struct.pack("<BII", 2, 11, 5))
    aeb += op(9, 0, "BhbH", 0, 5000, 0, 5000) + op(0, 15)    # a slow car 20 m ahead in the ego lane
    put(outdir, "core_props", "c_aeb_closing", bytes(aeb))
    return n + 3


def main():
    if len(sys.argv) != 2:
        sys.exit("usage: make_seeds.py OUTDIR")
    outdir = sys.argv[1]
    a, b = nj_seeds(outdir, SRC)
    c = replay_seeds(outdir, SRC)
    d = core_seeds(outdir, SRC)
    print("seeds from %d files: nj_parse %d, nj_evidence %d, replay %d, core_props %d" % (len(SRC), a, b, c, d))


if __name__ == "__main__":
    main()
