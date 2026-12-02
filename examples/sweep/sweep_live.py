#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Live sweep demo: runs `sweep --stream` or `hop_sweep --stream` and serves a browser view.

    python3 sweep_live.py --open                       # then use http://127.0.0.1:8765
    python3 sweep_live.py --sweep build/examples/sweep --hop-sweep build/examples/hop_sweep --open

Python standard library only. The page (sweep_live.html, next to this file)
shows the spectrum, a scrolling waterfall and retune timing, and can change the
range, sample rate and gain; each change restarts the sweep. The "Hardware
hopping" switch selects the engine with the same range and FFT settings:

  off  sweep:      one och_configure (LO retune) per step, about 5 ms each
  on   hop_sweep:  FPGA hop engine with AD9361 fastlock, 10,000 hops/s

The page keeps the last time per sweep of each engine for the same range and
shows the ratio. Only one program runs, and it holds the device while the
demo is up.
"""
import argparse
import array
import base64
import json
import math
import os
import queue
import shutil
import signal
import subprocess
import sys
import threading
import time
import webbrowser
from collections import deque
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
DISPLAY_BINS = 4096  # rows are max-pooled to this many points: peaks survive
HISTORY_ROWS = 400
DEFAULTS = {"start": 70e6, "stop": 6e9, "rate": 61.44e6, "gain": 30.0, "usable": 0.6, "average": 16,
            "dwell_us": 100.0, "guard_us": 20.0, "hop": 0}
LIMITS = {"start": (70e6, 6e9), "stop": (70e6, 6e9), "rate": (2.5e6, 61.44e6), "gain": (0.0, 73.0),
          "usable": (0.3, 0.9), "average": (1, 64), "dwell_us": (50.0, 100000.0), "guard_us": (5.0, 1000.0),
          "hop": (0, 1)}
# Retune / hop time histogram: 40 log-spaced bins from 0.05 ms to 100 ms.
HIST_EDGES_MS = [0.05 * (2000 ** (i / 40)) for i in range(41)]


def downsample(row, n):
    """Max-pool a row to at most n points."""
    if len(row) <= n:
        return list(row)
    out, step = [], len(row) / n
    for i in range(n):
        a, b = int(i * step), int((i + 1) * step)
        out.append(max(row[a:b]))
    return out


def median(v):
    if not v:
        return None
    v = sorted(v)
    return v[len(v) // 2]


def histogram(values_ms):
    counts = [0] * 40
    for ms in values_ms:
        if ms >= HIST_EDGES_MS[0]:
            counts[min(39, int(40 * math.log(ms / HIST_EDGES_MS[0]) / math.log(2000)))] += 1
    return counts


class Hub:
    """Owns the sweep process and fans its output out to browser clients."""

    def __init__(self, sweep, hop_sweep, serial):
        self.programs = {0: sweep, 1: hop_sweep}
        self.serial = serial
        self.lock = threading.Lock()
        self.clients = []
        self.proc = None
        self.generation = 0
        self.config = dict(DEFAULTS)
        self.compare = {}  # range key -> {"retune": seconds per sweep, "hop": seconds per sweep}
        self.reset_state()

    def reset_state(self):
        self.meta = None
        self.rows = deque(maxlen=HISTORY_ROWS)
        self.steps = deque(maxlen=4000)
        self.stats = None
        self.status = {"type": "status", "state": "starting", "message": ""}
        self.last_progress = 0.0
        self.last_row = 0.0
        self.faults = (0, 0, 0)  # rx_gaps, host_dropped, restarts so far

    def range_key(self):
        c = self.config
        return (round(c["start"]), round(c["stop"]), round(c["rate"]), round(c["usable"], 3))

    # --- clients ---------------------------------------------------------
    def subscribe(self):
        q = queue.Queue(maxsize=2000)
        with self.lock:
            self.clients.append(q)
            snapshot = [self.status, {"type": "config", **self.config, "available": self.available()}]
            if self.meta:
                snapshot.append(self.meta)
            snapshot += list(self.rows)
            if self.stats:
                snapshot.append(self.stats)
        for item in snapshot:
            q.put(item)
        return q

    def unsubscribe(self, q):
        with self.lock:
            if q in self.clients:
                self.clients.remove(q)

    def broadcast(self, item):
        with self.lock:
            clients = list(self.clients)
        for q in clients:
            try:
                q.put_nowait(item)
            except queue.Full:  # a stalled tab loses updates, not the server
                pass

    def set_status(self, state, message=""):
        self.status = {"type": "status", "state": state, "message": message}
        self.broadcast(self.status)

    def available(self):
        return {"retune": bool(self.programs[0]), "hop": bool(self.programs[1])}

    # --- process ---------------------------------------------------------
    def start(self, config=None):
        if (config and self.proc and self.proc.poll() is None and getattr(self, "proc_hop", 0) == 1 and
                int(config["hop"]) == 1 and
                all(config[k] == self.config[k] for k in ("start", "stop", "rate", "gain", "usable", "hop"))):
            try:
                if self.proc.stdin:
                    self.proc.stdin.write(f"timing {config['dwell_us']:g} {config['guard_us']:g}\n")
                    self.proc.stdin.flush()
                    self.config = config
                    self.broadcast({"type": "config", **self.config, "available": self.available()})
                    return
            except OSError:
                pass
        self.stop()
        if config:
            self.config = config
        c = self.config
        hop = int(c["hop"])
        program = self.programs[hop]
        common = ["--stream", "--sweeps", "0", "--start", str(int(c["start"])), "--stop", str(int(c["stop"])),
                  "--rate", str(int(c["rate"])), "--gain", f"{c['gain']:g}", "--usable", f"{c['usable']:g}"]
        if hop:
            args = [program] + common + ["--dwell-us", f"{c['dwell_us']:g}", "--guard-us", f"{c['guard_us']:g}"]
        else:
            args = [program] + common + ["--no-bracket", "--average", str(int(c["average"]))]
        if self.serial:
            args += ["--serial", self.serial]
        with self.lock:
            self.generation += 1
            gen = self.generation
            self.reset_state()
        self.broadcast({"type": "reset"})
        self.broadcast({"type": "config", **c, "available": self.available()})
        if not program:
            self.set_status("error", ("hop_sweep" if hop else "sweep") + " executable not found; pass --hop-sweep / --sweep")
            return
        self.set_status("starting", " ".join(os.path.basename(a) if i == 0 else a for i, a in enumerate(args)))
        try:
            self.proc = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                         text=True, bufsize=1)
        except OSError as e:
            self.set_status("error", f"cannot start {program}: {e}")
            return
        self.proc_hop = hop
        threading.Thread(target=self.read_stdout, args=(self.proc, gen), daemon=True).start()
        threading.Thread(target=self.read_stderr, args=(self.proc, gen), daemon=True).start()

    def stop(self):
        p, self.proc = self.proc, None
        if not p or p.poll() is not None:
            return
        p.stopped_by_user = True  # a terminated sweep exits non-zero: not an error here
        # hop_sweep must stop the hop engine before it exits (it owns the AD9361 SPI while hopping):
        # ask it on stdin. sweep finishes its step and closes the device on SIGINT; Windows cannot
        # deliver SIGINT to a child without a console group, so it is terminated there.
        try:
            if p.stdin:
                p.stdin.write("quit\n")
                p.stdin.flush()
                p.stdin.close()
        except OSError:
            pass
        if not getattr(self, "proc_hop", 0):
            if os.name == "nt":
                p.terminate()
            else:
                p.send_signal(signal.SIGINT)
        try:
            p.wait(timeout=6)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()
        self.set_status("stopped")

    def read_stderr(self, proc, gen):
        for line in proc.stderr:
            line = line.rstrip()
            if line and gen == self.generation:
                self.broadcast({"type": "log", "line": line})

    def read_stdout(self, proc, gen):
        for line in proc.stdout:
            if gen != self.generation:
                break
            try:
                item = json.loads(line)
            except ValueError:
                continue
            kind = item.get("type")
            if kind == "meta":
                item.setdefault("mode", "retune")
                n = min(item["row_bins"], DISPLAY_BINS)
                last = item["first_bin_hz"] + item["bin_hz"] * (item["row_bins"] - 1)
                item.update(display_bins=n, display_first_hz=item["first_bin_hz"], display_last_hz=last)
                self.meta = item
                self.broadcast(item)
                self.set_status("running")
            elif kind == "step":
                self.steps.append(item)
                faults = (item["rx_gaps"], item["host_dropped"], self.faults[2] + item["restarts"])
                if faults != self.faults:  # say exactly when and where data went missing
                    self.broadcast({"type": "log", "line": f"Data gap: sweep {item['sweep'] + 1}, step {item['step'] + 1}, "
                                    f"LO {item['frequency'] / 1e6:.2f} MHz; total RX gaps {faults[0]}, "
                                    f"dropped {faults[1]}, re-captures {faults[2]}"})
                    self.faults = faults
                now = time.monotonic()
                if now - self.last_progress > 0.05:
                    self.last_progress = now
                    self.broadcast({"type": "progress", "sweep": item["sweep"], "step": item["step"],
                                    "frequency": item["frequency"]})
            elif kind == "row":
                self.on_row(item)
            elif kind == "timing":
                if self.meta:
                    for k in ("dwell_us", "guard_us", "hops_per_second", "sweep_seconds", "average"):
                        if k in item:
                            self.meta[k] = item[k]
                self.broadcast(item)
                self.broadcast({"type": "log",
                                "line": f"Hop timing switched live at hop {item.get('effective_hop_index', '?')}: "
                                        f"dwell {item.get('dwell_us', 0):.2f} us ({item.get('hops_per_second', 0):.0f} hops/s), "
                                        f"guard {item.get('guard_us', 0):.2f} us"})
            elif kind == "summary":
                self.broadcast(item)
                s = item.get("summary", {})
                self.broadcast({"type": "log", "line": "Stopped: " + ", ".join(f"{k} {v}" for k, v in s.items())})
        code = proc.wait()
        if gen == self.generation:
            if code == 0 or code == -signal.SIGINT or getattr(proc, "stopped_by_user", False):
                self.set_status("stopped")
            else:
                self.set_status("error", f"{os.path.basename(proc.args[0])} exited with code {code}")

    def on_row(self, item):
        # A range that fits in one step needs no retune and yields a row every
        # millisecond or so: keep the browser at a readable 25 rows/s.
        now = time.monotonic()
        if now - self.last_row < 0.04:
            return
        self.last_row = now
        raw = array.array("f")
        raw.frombytes(base64.b64decode(item["db"]))
        if sys.byteorder != "little":
            raw.byteswap()
        row = {"type": "row", "sweep": item["sweep"], "seconds": item["seconds"],
               "db": [round(v, 1) for v in downsample(raw, DISPLAY_BINS)]}
        self.rows.append(row)
        self.broadcast(row)
        if not self.meta:
            return
        m = self.meta
        hop = m.get("mode") == "hop"
        ghz = m["row_bins"] * m["bin_hz"] / 1e9
        steps = m["steps"]
        key = self.range_key()
        self.compare.setdefault(key, {})["hop" if hop else "retune"] = item["seconds"]
        common = {"type": "stats", "mode": m["mode"], "sweep": item["sweep"], "sweeps": item["sweep"] + 1,
                  "seconds": item["seconds"], "steps": steps,
                  "steps_per_second": steps / item["seconds"] if item["seconds"] else 0,
                  "ghz_per_second": ghz / item["seconds"] if item["seconds"] else 0,
                  "hist_edges_ms": HIST_EDGES_MS, "compare": self.compare[key]}
        if hop:
            # Every hop takes exactly dwell_us; the guard at its start covers PLL settling.
            self.stats = {**common,
                          "retune_ms": m["guard_us"] / 1e3, "retune_gain_table_ms": m["calibration_ms"],
                          "gain_table_steps": 0, "step_ms": m["dwell_us"] / 1e3,
                          "capture_ms": m["fft"] * m["average"] / m["sample_rate"] * 1e3,
                          "rx_gaps": item["rx_gaps"], "host_dropped": item["host_dropped"], "restarts": 0,
                          "sweeps_per_second": item["sweeps_per_second"], "completed_hops": item["completed_hops"],
                          "rx_unlocks": item["rx_unlocks"],
                          "underruns": item["spi_underruns"] + item["radio_underruns"],
                          "hops_per_second": m["hops_per_second"],
                          "hist_counts": histogram([m["dwell_us"] / 1e3] * steps)}
        else:
            sweep = item["sweep"]
            mine = [s for s in self.steps if s["sweep"] == sweep and not (s["sweep"] == 0 and s["step"] == 0)]
            recent = [s for s in self.steps if s["sweep"] >= sweep - 4 and not (s["sweep"] == 0 and s["step"] == 0)]
            same = [s["configure_us"] for s in mine if not s["gain_table"]]
            table = [s["configure_us"] for s in mine if s["gain_table"]]
            total = [s["total_us"] for s in mine]
            last = self.steps[-1] if self.steps else {}
            self.stats = {**common,
                          "retune_ms": (median(same) or 0) / 1e3, "retune_gain_table_ms": (median(table) or 0) / 1e3,
                          "gain_table_steps": len(table), "step_ms": (median(total) or 0) / 1e3,
                          "capture_ms": (median([s["capture_us"] for s in mine]) or 0) / 1e3,
                          "rx_gaps": last.get("rx_gaps", 0), "host_dropped": last.get("host_dropped", 0),
                          "restarts": sum(s["restarts"] for s in self.steps),
                          "hist_counts": histogram([s["configure_us"] / 1e3 for s in recent])}
        self.broadcast(self.stats)


def validate(body):
    c = dict(DEFAULTS)
    for key, (lo, hi) in LIMITS.items():
        if key in body:
            v = float(body[key])
            if not (lo <= v <= hi) or math.isnan(v):
                raise ValueError(f"{key} must be within {lo:g}..{hi:g}")
            c[key] = v
    c["hop"] = int(c["hop"])
    if c["stop"] <= c["start"]:
        raise ValueError("stop must be above start")
    if c["guard_us"] >= c["dwell_us"]:
        raise ValueError("guard_us must be less than dwell_us")
    return c


def make_handler(hub, default_lang="en"):
    page_en = os.path.join(HERE, "sweep_live.html")
    page_zh = os.path.join(HERE, "sweep_live.zh-CN.html")

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *args):  # keep the terminal quiet
            pass

        def send(self, code, body, kind="application/json"):
            data = body.encode() if isinstance(body, str) else body
            self.send_response(code)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(data)

        def do_GET(self):
            path = self.path.split("?", 1)[0]
            if path in ("/", "/index.html", "/en", "/zh", "/zh-CN", "/zh-cn"):
                if path == "/en" or self.path.endswith("lang=en"):
                    target = page_en
                elif path in ("/zh", "/zh-CN", "/zh-cn") or self.path.endswith(("lang=zh", "lang=zh-CN")):
                    target = page_zh
                else:
                    target = page_zh if default_lang == "zh" and os.path.isfile(page_zh) else page_en
                with open(target, "rb") as f:
                    self.send(200, f.read(), "text/html; charset=utf-8")
            elif path == "/events":
                self.events()
            else:
                self.send(404, '{"error":"not found"}')

        def do_POST(self):
            length = int(self.headers.get("Content-Length") or 0)
            try:
                body = json.loads(self.rfile.read(length) or b"{}")
                if self.path == "/config":
                    hub.start(validate(body))
                elif self.path == "/stop":
                    hub.stop()
                elif self.path == "/start":
                    hub.start()
                else:
                    return self.send(404, '{"error":"not found"}')
                self.send(200, '{"ok":true}')
            except ValueError as e:
                self.send(400, json.dumps({"error": str(e)}))

        def events(self):
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Connection", "keep-alive")
            self.end_headers()
            q = hub.subscribe()
            try:
                while True:
                    try:
                        item = q.get(timeout=15)
                        self.wfile.write(b"data: " + json.dumps(item, separators=(",", ":")).encode() + b"\n\n")
                    except queue.Empty:
                        self.wfile.write(b": keep-alive\n\n")
                    self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError, OSError):
                pass
            finally:
                hub.unsubscribe(q)
                self.close_connection = True

    return Handler


def find_program(given, name, near=None):
    """Explicit path, then next to the other program, PATH, this folder and the usual build trees."""
    exe = name + (".exe" if os.name == "nt" else "")
    root = os.path.normpath(os.path.join(HERE, "..", ".."))
    candidates = [given] if given else []
    if near:
        candidates.append(os.path.join(os.path.dirname(near), exe))
    candidates += [shutil.which(name), os.path.join(HERE, exe), os.path.join(root, "build", exe),
                   os.path.join(root, "build", "examples", exe), os.path.join(root, "bin", exe)]
    for c in candidates:
        if c and os.path.isfile(c) and os.access(c, os.X_OK):
            return os.path.abspath(c)
    if given:
        sys.exit(f"{name} executable not found at {given}")
    return None


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--sweep", help="path to the sweep example executable")
    p.add_argument("--hop-sweep", help="path to the hop_sweep example executable")
    p.add_argument("--hop", action="store_true", help="start with hardware hopping on")
    p.add_argument("--lang", choices=("en", "zh"), default="en", help="default UI language (en or zh)")
    p.add_argument("--zh", action="store_true", help="open the Chinese UI by default (shortcut for --lang zh)")
    p.add_argument("--serial", help="device serial")
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, default=8765)
    p.add_argument("--open", action="store_true", help="open the page in the default browser")
    a = p.parse_args()
    default_lang = "zh" if a.zh else a.lang

    # Ctrl+C and SIGTERM both shut down cleanly, so the program closes the device. A
    # shell's background job starts with SIGINT ignored: install it explicitly.
    def interrupt(*_):
        raise KeyboardInterrupt
    signal.signal(signal.SIGINT, interrupt)
    if hasattr(signal, "SIGTERM"):
        signal.signal(signal.SIGTERM, interrupt)

    sweep = find_program(a.sweep, "sweep", a.hop_sweep)
    hop_sweep = find_program(a.hop_sweep, "hop_sweep", sweep)
    if not sweep and not hop_sweep:
        sys.exit("sweep / hop_sweep executables not found; pass --sweep PATH and --hop-sweep PATH (built in examples/sweep)")
    hub = Hub(sweep, hop_sweep, a.serial)
    hub.config["hop"] = 1 if (a.hop and hop_sweep) or not sweep else 0
    server = ThreadingHTTPServer((a.host, a.port), make_handler(hub, default_lang=default_lang))
    server.daemon_threads = True
    base = f"http://{a.host}:{a.port}"
    url = f"{base}/zh" if default_lang == "zh" else f"{base}/"
    print(f"OmniCore sweep demo: EN {base}/en  |  中文 {base}/zh  (Ctrl+C to quit)", flush=True)
    hub.start()
    if a.open:
        webbrowser.open(url)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        hub.stop()
        server.server_close()


if __name__ == "__main__":
    main()
