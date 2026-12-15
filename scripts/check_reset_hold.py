#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""A1 check: a ctl scenario reset makes the host sim HOLD the new world at
tick 0 until the first wheel sample (no DRIVER_STALE / Q1 at tick 0).

    scripts/check_reset_hold.py [--port-input 17001] [--port-telem 17002]

Starts build/host/mw_hostsim on the given ports, drives it with wheel samples
for 1 s, sends {"t":"ctl","cmd":"scenario","arg":"curve"}, sends NO wheel for
1.5 s and checks every state line of the new world says tick 0 and no event
fires; then one wheel sample must start the world. Exit 0 = PASS."""
import json, socket, subprocess, sys, time, pathlib

ROOT = pathlib.Path(__file__).resolve().parent.parent
pi = int(sys.argv[sys.argv.index("--port-input") + 1]) if "--port-input" in sys.argv else 17001
pt = int(sys.argv[sys.argv.index("--port-telem") + 1]) if "--port-telem" in sys.argv else 17002


def lines(sock, secs):
    out, buf, end = [], b"", time.time() + secs
    while time.time() < end:
        try:
            buf += sock.recv(1 << 20)
        except socket.timeout:
            pass
        *done, buf = buf.split(b"\n")
        out += [json.loads(l) for l in done if l.strip()]
    return out


sim = subprocess.Popen([str(ROOT / "build/host/mw_hostsim"), "--scenario", "straight", "--seed", "7",
                        "--port-input", str(pi), "--port-telem", str(pt)],
                       stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
ok = True
try:
    time.sleep(0.4)
    tel = socket.create_connection(("127.0.0.1", pt)); tel.settimeout(0.05)
    whl = socket.create_connection(("127.0.0.1", pi))
    seq = 0
    def wheel():
        global seq
        seq += 1
        whl.sendall(json.dumps({"t": "wheel", "v": 1, "seq": seq, "t_host_ms": seq * 16, "wheel_mrad": 0,
                                "src": "mouse"}).encode() + b"\n")
    t0 = time.time()
    while time.time() - t0 < 1.0:
        wheel(); lines(tel, 1 / 60)
    pre = [m["tick"] for m in lines(tel, 0.1) if m.get("t") == "state"]
    tel.sendall(b'{"t":"ctl","v":1,"cmd":"scenario","arg":"curve"}\n')
    held = lines(tel, 1.5)                                   # no wheel input at all
    st = [m for m in held if m.get("t") == "state" and m.get("scenario") == "curve"]
    ev = [m for m in held if m.get("t") == "event"]
    ticks = sorted({m["tick"] for m in st})
    print(f"before reset: world running, last tick {pre[-1] if pre else None}")
    print(f"after ctl scenario curve, 1.5 s without wheel: {len(st)} state lines, ticks {ticks}, events {len(ev)}")
    if not st or ticks != [0] or ev:
        ok = False
        print("FAIL: the new world did not hold at tick 0" + (f"; events {ev[:3]}" if ev else ""))
    wheel()
    after = lines(tel, 0.3)
    t_after = [m["tick"] for m in after if m.get("t") == "state"]
    print(f"after one wheel sample: ticks {t_after[0] if t_after else None}..{t_after[-1] if t_after else None}")
    if not t_after or t_after[-1] == 0:
        ok = False
        print("FAIL: the first wheel sample did not start the world")
finally:
    sim.terminate()
    err = sim.communicate(timeout=5)[1].decode(errors="replace")
dropped = err.count("dropped a line")
print(f"sim stderr 'dropped a line': {dropped}")
ok &= dropped == 0
print("RESULT:", "PASS" if ok else "FAIL")
sys.exit(0 if ok else 1)
