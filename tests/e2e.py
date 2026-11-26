#!/usr/bin/env python3
"""End-to-end behaviour tests for the host build.

Starts a real fuseboxd with every fuse behind it, in a throwaway room, and
checks the things the product promises: the leak rule keeps working while
other fuses are pulled, crash, hang or spin; crashed and hung fuses come
back; a fuse that keeps failing blows and stays dark until reseated; the
policy keeps weather and voice away from the valve.

Behaviour only: the test asserts what happens, never how fast.
"""
import argparse
import json
import os
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


class House:
    def __init__(self, bindir):
        self.bindir = os.path.abspath(bindir)
        # Unix socket paths are limited to ~104 bytes, so keep the root short.
        self.root = tempfile.mkdtemp(prefix="fb", dir="/tmp")
        self.env = dict(os.environ, FB_ROOT=self.root,
                        FB_POLICY=os.path.join(ROOT, "policy", "fusebox.secpol"),
                        FB_WEATHER_OFFLINE="1")
        self.log = open(os.path.join(self.root, "fuseboxd.out"), "w")
        # --respawn, as the boot scripts run it: a watchdog restarts the panel.
        self.proc = subprocess.Popen([os.path.join(self.bindir, "fuseboxd"), "--respawn"],
                                     env=self.env, stdout=self.log, stderr=subprocess.STDOUT)

    def ctl(self, *args, check=True):
        r = subprocess.run([os.path.join(self.bindir, "fbctl"), *args], env=self.env,
                           capture_output=True, text=True, timeout=30)
        if check and r.returncode != 0:
            raise AssertionError(f"fbctl {' '.join(args)} failed: {r.stdout}{r.stderr}")
        return r

    def status(self):
        return json.loads(self.ctl("status", "--json").stdout)

    def fuse(self, name):
        return next(f for f in self.status()["fuses"] if f["name"] == name)

    def room(self):
        return self.status()["room"]

    def query(self, name):
        return json.loads(self.ctl("query", name).stdout)

    def wait_state(self, name, state, ms=10000):
        self.ctl("wait", name, state, str(ms))

    def events(self):
        return self.ctl("events").stdout

    def stop(self):
        if self.proc.poll() is None:
            self.proc.send_signal(signal.SIGTERM)
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        self.log.close()

    def cleanup(self):
        shutil.rmtree(self.root, ignore_errors=True)


def until(pred, timeout=5.0, what="condition"):
    end = time.monotonic() + timeout
    last = None
    while time.monotonic() < end:
        try:
            last = pred()
            if last:
                return last
        except (AssertionError, KeyError, StopIteration, json.JSONDecodeError) as e:
            last = e
        time.sleep(0.05)
    raise AssertionError(f"timed out waiting for {what} (last: {last!r})")


def alive(pid):
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True


def water_back_on(h):
    """Dry the floor and turn the water back on, the way a person would."""
    h.ctl("leak", "dry")
    until(lambda: h.ctl("reopen", check=False).returncode == 0, 3, "reopen accepted once dry")
    until(lambda: not h.room()["shutoff"], 3, "water back on")


def leak_rule_works(h):
    """Wet the floor: the water must shut off. Dry it and reopen: back on."""
    h.ctl("leak", "wet")
    until(lambda: h.room()["shutoff"], 3, "water shut off while wet")
    water_back_on(h)


def all_ok(h):
    return all(f["state"] == "ok" for f in h.status()["fuses"])


# --------------------------------------------------------------------- tests

def t_boot(h):
    until(lambda: all_ok(h), 8, "every fuse ok")
    s = h.status()
    assert s["room"] == {"wet": False, "shutoff": False, "lamp": False}, s["room"]
    for f in s["fuses"]:
        assert f["led"], f"{f['name']} lamp dark while ok"
        assert alive(f["pid"]), f


def t_leak_rule(h):
    leak_rule_works(h)
    q = h.query("leak")
    assert q["valve_ok"] and q["checks"] > 0, q


def t_water_stays_off_until_a_person_reopens(h):
    h.ctl("leak", "wet")
    until(lambda: h.room()["shutoff"], 3, "water shut off")
    r = h.ctl("reopen", check=False)
    assert r.returncode != 0 and "still wet" in r.stdout, r.stdout
    h.ctl("leak", "dry")
    time.sleep(1.5)
    assert h.room()["shutoff"], "water came back on by itself after the floor dried"
    assert h.ctl("reopen").returncode == 0
    until(lambda: not h.room()["shutoff"], 3, "water back on after reopen")
    assert "water turned back on from the panel" in h.events()


def t_voice_lamp(h):
    assert h.ctl("say", "turn the lights on").stdout.strip() == "lights on"
    until(lambda: h.room()["lamp"], 2, "lamp on")
    assert h.ctl("say", "lights off").stdout.strip() == "lights off"
    until(lambda: not h.room()["lamp"], 2, "lamp off")
    r = h.ctl("say", "sing a song", check=False)
    assert r.returncode != 0 and "didn't catch" in r.stdout


def t_pull_voice(h):
    pid = h.fuse("voice")["pid"]
    h.ctl("pull", "voice")
    h.wait_state("voice", "out", 5000)
    until(lambda: not alive(pid), 3, "voice process gone")
    f = h.fuse("voice")
    assert f["pid"] == 0 and not f["led"], f
    r = h.ctl("say", "lights on", check=False)
    assert r.returncode != 0, "voice answered with its fuse out"
    leak_rule_works(h)                          # the house carries on
    h.ctl("insert", "voice")
    h.wait_state("voice", "ok", 8000)
    assert h.ctl("say", "lights on").stdout.strip() == "lights on"
    h.ctl("say", "lights off")


def t_crash_restarts(h):
    before = h.fuse("radio")
    h.ctl("fault", "radio", "crash")
    until(lambda: h.fuse("radio")["restarts"] == before["restarts"] + 1, 5, "radio restart counted")
    h.wait_state("radio", "ok", 8000)
    after = h.fuse("radio")
    assert after["pid"] != before["pid"], "same pid after a crash"
    assert "radio: crashed (signal" in h.events()


def t_hang_detected_while_leak_works(h):
    before = h.fuse("radio")
    h.ctl("fault", "radio", "hang")
    h.ctl("leak", "wet")                        # water arrives while radio is wedged
    until(lambda: h.room()["shutoff"], 3, "water off during a hung integration")
    until(lambda: h.fuse("radio")["restarts"] > before["restarts"], 6, "hang noticed")
    assert "radio: hung, heartbeat unanswered" in h.events()
    until(lambda: not alive(before["pid"]), 3, "hung process killed")
    h.wait_state("radio", "ok", 8000)
    water_back_on(h)


def t_spin_detected_while_leak_works(h):
    before = h.fuse("weather")
    h.ctl("fault", "weather", "spin")
    h.ctl("leak", "wet")
    until(lambda: h.room()["shutoff"], 3, "water off while weather burns every core")
    until(lambda: h.fuse("weather")["restarts"] > before["restarts"], 6, "spinner killed")
    until(lambda: not alive(before["pid"]), 3, "spinner gone")
    h.wait_state("weather", "ok", 8000)
    water_back_on(h)


def t_valve_driver_crash(h):
    h.ctl("leak", "wet")
    until(lambda: h.room()["shutoff"], 3, "water off")
    before = h.fuse("valve")
    os.kill(before["pid"], signal.SIGKILL)       # the driver dies under load
    until(lambda: h.fuse("valve")["pid"] not in (0, before["pid"]), 5, "valve driver restarted")
    h.wait_state("valve", "ok", 8000)
    # The relay keeps its position, and the leak rule keeps commanding it shut.
    until(lambda: h.room()["shutoff"], 3, "water still off after the driver restart")
    leak_pid = h.fuse("leak")["pid"]
    assert alive(leak_pid) and h.fuse("leak")["restarts"] == 0, "leak rule restarted with the driver"
    water_back_on(h)


def t_policy_keeps_weather_off_the_valve(h):
    h.ctl("leak", "wet")                         # water off, so "on" would be a real harm
    until(lambda: h.room()["shutoff"], 3, "water shut off")
    h.ctl("fault", "weather", "rogue")
    until(lambda: h.query("weather")["valve_attempts"] >= 2, 12, "weather to try the valve")
    q = h.query("weather")
    assert q["succeeded"] == 0, q
    assert q["denied"] == q["valve_attempts"], q
    r = h.ctl("say", "turn the water on", check=False)
    assert r.returncode != 0 and "Operation not permitted" in r.stdout, r.stdout
    assert h.room()["shutoff"], "something turned the water back on"
    # Rogue weather restarts clean; the fuse is not blamed for being refused.
    h.ctl("fault", "weather", "crash")
    h.wait_state("weather", "ok", 8000)
    water_back_on(h)


def t_policy_refuses_raw_callers(h):
    """A process the house never started gets fbctl_t, which may not open the valve."""
    path = os.path.join(h.root, "dev", "house", "valve")
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(2)
    s.connect(path)
    verdict = s.recv(1)
    s.close()
    assert verdict == b"D", verdict
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(2)
    s.connect(os.path.join(h.root, "dev", "house", "panel"))
    assert s.recv(1) == b"A"
    # Send one well-formed PING the way fbctl would and expect a reply.
    body = struct.pack("<IHHiiI", 0x46424F58, 1, 0, 0, 0, 0) + b"\0" * 3072
    s.sendall(body)
    got = b""
    while len(got) < len(body):
        chunk = s.recv(len(body) - len(got))
        if not chunk:
            break
        got += chunk
    s.close()
    magic, op, _flags, _arg, status, _len = struct.unpack("<IHHiiI", got[:20])
    assert magic == 0x46424F58 and op == 1 and status == 0


def t_blow_and_reseat(h):
    # Failures earlier in the same window count too, so crash until it blows.
    for n in range(6):
        h.wait_state("radio", "ok", 10000)
        h.ctl("fault", "radio", "crash")
        until(lambda: h.fuse("radio")["state"] in ("restarting", "blown"), 5, "radio down")
        if h.fuse("radio")["state"] == "blown":
            break
    h.wait_state("radio", "blown", 10000)
    time.sleep(1.5)
    f = h.fuse("radio")
    assert f["state"] == "blown" and f["pid"] == 0, f
    assert "blown after 5 failures" in h.events()
    leak_rule_works(h)
    h.ctl("pull", "radio")
    h.wait_state("radio", "out", 5000)
    h.ctl("insert", "radio")
    h.wait_state("radio", "ok", 8000)


def t_panel_dies_house_keeps_running(h):
    until(lambda: all_ok(h), 10, "every fuse ok")
    s = h.status()
    panel = s["panel_pid"]
    pids = {f["name"]: f["pid"] for f in s["fuses"]}
    os.kill(panel, signal.SIGKILL)              # the supervisor itself dies
    h.ctl("leak", "wet")                        # and water arrives before it is back
    shut = False
    for _ in range(40):
        r = subprocess.run(["cat", os.path.join(h.root, "sim", "pins")], capture_output=True, text=True)
        if r.stdout[20:21] == "1":              # the valve relay pin, read straight off the room
            shut = True
            break
        time.sleep(0.1)
    assert shut, "leak rule did not shut the water off while the panel was down"
    until(lambda: h.status()["panel_pid"] != panel, 8, "panel restarted by the watchdog")
    until(lambda: all_ok(h), 10, "every fuse ok after the panel restart")
    after = {f["name"]: f["pid"] for f in h.status()["fuses"]}
    assert after == pids, f"fuses restarted instead of adopted: {pids} -> {after}"
    assert "adopted after a panel restart" in h.events()
    assert h.room()["shutoff"], "water came back on across the panel restart"
    water_back_on(h)


def t_shutdown_takes_everyone(h):
    until(lambda: all_ok(h), 10, "every fuse ok before shutdown")
    pids = [f["pid"] for f in h.status()["fuses"]]
    assert all(pids), pids
    h.stop()
    until(lambda: not any(alive(p) for p in pids), 5, "children gone after shutdown")


TESTS = [
    t_boot, t_leak_rule, t_water_stays_off_until_a_person_reopens, t_voice_lamp, t_pull_voice, t_crash_restarts,
    t_hang_detected_while_leak_works, t_spin_detected_while_leak_works,
    t_valve_driver_crash, t_policy_keeps_weather_off_the_valve,
    t_policy_refuses_raw_callers, t_blow_and_reseat, t_panel_dies_house_keeps_running,
    t_shutdown_takes_everyone,
]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", default=os.path.join(ROOT, "build", "host", "bin"))
    ap.add_argument("-k", help="run only tests whose name contains this")
    args = ap.parse_args()

    tests = [t for t in TESTS if not args.k or args.k in t.__name__]
    if args.k and t_boot not in tests:
        tests.insert(0, t_boot)
    h = House(args.bin)
    failed = 0
    try:
        for t in tests:
            name = t.__name__[2:]
            try:
                t(h)
                print(f"ok    {name}")
            except Exception as e:  # noqa: BLE001 - report and keep going
                failed += 1
                print(f"FAIL  {name}: {e}")
                if h.proc.poll() is not None:
                    print("      fuseboxd exited; stopping")
                    break
    finally:
        h.stop()
        if failed:
            print(f"      logs kept in {h.root}/log and {h.root}/fuseboxd.out")
        else:
            h.cleanup()
    print(f"e2e: {len(tests) - failed}/{len(tests)} passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
