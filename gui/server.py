#!/usr/bin/env python3
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import threading
import time
import urllib.parse
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
GUI = os.path.join(ROOT, "gui")
BUILD = os.path.join(ROOT, "build")
IMAGES = os.path.join(ROOT, "images")
OUT = os.path.join(ROOT, "out", "gui")
RESULTS = os.path.join(ROOT, "bench", "results")
HISTORY_CSV = os.path.join(RESULTS, "gui_runs.csv")
NCPU = os.cpu_count() or 1

lock = threading.Lock()
jobs = {}
runs = []
job_counter = [0]


def cpu_model():
    try:
        with open("/proc/cpuinfo") as f:
            for line in f:
                if line.startswith("model name"):
                    return line.split(":", 1)[1].strip()
    except OSError:
        pass
    return "unknown CPU"


def physical_cores():
    try:
        out = subprocess.run(["lscpu", "-p=CORE,SOCKET"], capture_output=True, text=True).stdout
        cores = {l for l in out.splitlines() if l and not l.startswith("#")}
        return len(cores) or NCPU
    except OSError:
        return NCPU


def read_cpu_times():
    times = []
    try:
        with open("/proc/stat") as f:
            for line in f:
                if re.match(r"cpu\d+ ", line):
                    v = [int(x) for x in line.split()[1:]]
                    idle = v[3] + (v[4] if len(v) > 4 else 0)
                    times.append((sum(v), idle))
    except OSError:
        pass
    return times


cpu_state = {"prev": read_cpu_times(), "usage": []}


def cpu_sampler():
    while True:
        time.sleep(0.5)
        cur = read_cpu_times()
        prev = cpu_state["prev"]
        usage = []
        for (t1, i1), (t0, i0) in zip(cur, prev):
            dt = t1 - t0
            usage.append(0.0 if dt <= 0 else round(100.0 * (1 - (i1 - i0) / dt), 1))
        cpu_state["usage"] = usage
        cpu_state["prev"] = cur


def list_images():
    imgs = []
    if os.path.isdir(IMAGES):
        for name in sorted(os.listdir(IMAGES)):
            m = re.match(r"bench_(\d+)\.dd$", name)
            if m and os.path.exists(os.path.join(IMAGES, f"bench_{m.group(1)}.truth.json")):
                imgs.append(int(m.group(1)))
    return sorted(imgs)


def mpi_env(threads=1):
    env = dict(os.environ)
    env["OMPI_MCA_mpi_yield_when_idle"] = "1"
    env["OMPI_MCA_btl_vader_single_copy_mechanism"] = "none"
    env["OMP_NUM_THREADS"] = str(threads)
    if os.geteuid() == 0:
        env["OMPI_ALLOW_RUN_AS_ROOT"] = "1"
        env["OMPI_ALLOW_RUN_AS_ROOT_CONFIRM"] = "1"
    return env


def warm_cache(path):
    with open(path, "rb") as f:
        while f.read(16 << 20):
            pass


MODE_NAMES = {"seq": "Sequential", "omp": "OpenMP", "mpi": "MPI", "hybrid": "Hybrid MPI+OpenMP"}


def build_command(spec, img, outdir):
    mode = spec["mode"]
    mpirun = ["mpirun", "--oversubscribe", "--bind-to", "none"]
    if mode == "seq":
        return [os.path.join(BUILD, "paracarve-seq"), "-i", img, "-o", outdir], dict(os.environ), 1, "Sequential, 1 core"
    if mode == "omp":
        t = int(spec.get("threads", NCPU))
        cmd = [os.path.join(BUILD, "paracarve-omp"), "-t", str(t), "-s", spec.get("schedule", "dynamic"), "-i", img, "-o", outdir]
        return cmd, dict(os.environ), t, f"OpenMP, {t} thread{'s' if t > 1 else ''} ({spec.get('schedule', 'dynamic')})"
    if mode == "mpi":
        p = int(spec.get("procs", NCPU))
        cmd = mpirun + ["-np", str(p), os.path.join(BUILD, "paracarve-mpi"), "-s", spec.get("distribution", "dynamic"), "-i", img, "-o", outdir]
        return cmd, mpi_env(1), p, f"MPI, {p} process{'es' if p > 1 else ''} ({spec.get('distribution', 'dynamic')})"
    if mode == "hybrid":
        p = int(spec.get("procs", 2))
        t = int(spec.get("threads", max(1, NCPU // 2)))
        cmd = mpirun + ["-np", str(p), os.path.join(BUILD, "paracarve-hybrid"), "-i", img, "-o", outdir]
        return cmd, mpi_env(t), p * t, f"Hybrid, {p} process{'es' if p > 1 else ''} x {t} thread{'s' if t > 1 else ''}"
    raise ValueError("unknown mode")


def latest_seq(size):
    for r in reversed(runs):
        if r["mode"] == "seq" and r["size"] == size and r["ok"]:
            return r
    return None


def parse_json_line(prefix, text):
    for line in text.splitlines():
        if line.startswith(prefix):
            try:
                return json.loads(line[len(prefix):].strip())
            except ValueError:
                return None
    return None


def run_tool(args):
    return subprocess.run([sys.executable] + args, capture_output=True, text=True, cwd=ROOT)


class Job:
    def __init__(self, kind, spec):
        job_counter[0] += 1
        self.id = job_counter[0]
        self.kind = kind
        self.spec = spec
        self.log = []
        self.state = "queued"
        self.started = None
        self.finished = None
        self.results = []
        self.error = None
        self.step = ""

    def write(self, text):
        for line in text.rstrip("\n").splitlines():
            self.log.append(line)
        if len(self.log) > 2000:
            del self.log[:-2000]

    def as_dict(self, since=0):
        return {
            "id": self.id, "kind": self.kind, "state": self.state, "step": self.step,
            "elapsed": round((self.finished or time.time()) - self.started, 2) if self.started else 0,
            "log": self.log[since:], "log_len": len(self.log),
            "results": self.results, "error": self.error, "spec": self.spec,
        }


def stream(job, cmd, env):
    job.write("$ " + " ".join(os.path.relpath(c, ROOT) if c.startswith(ROOT) else c for c in cmd))
    p = subprocess.Popen(cmd, cwd=ROOT, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1)
    text = []
    for line in p.stdout:
        text.append(line)
        job.write(line)
    p.wait()
    return p.returncode, "".join(text)


def execute_run(job, spec):
    size = int(spec["size"])
    img = os.path.join(IMAGES, f"bench_{size}.dd")
    truth = os.path.join(IMAGES, f"bench_{size}.truth.json")
    if not os.path.exists(img):
        raise RuntimeError(f"test image {size} MB not found; create it first")
    tag = spec["mode"]
    if spec["mode"] == "omp":
        tag += f"_t{spec.get('threads')}"
    elif spec["mode"] == "mpi":
        tag += f"_p{spec.get('procs')}"
    elif spec["mode"] == "hybrid":
        tag += f"_p{spec.get('procs')}x{spec.get('threads')}"
    outdir = os.path.join(OUT, f"{size}", tag)
    shutil.rmtree(outdir, ignore_errors=True)
    os.makedirs(os.path.dirname(outdir), exist_ok=True)
    cmd, env, cores, label = build_command(spec, img, outdir)
    job.step = f"Loading the {size} MB image into memory"
    warm_cache(img)
    job.step = f"Running: {label}"
    job.write("")
    job.write(f"== {label} on the {size} MB disk image ==")
    t0 = time.time()
    rc, text = stream(job, cmd, env)
    wall = time.time() - t0
    timing = parse_json_line("PC_TIMING", text)
    mpi = parse_json_line("PC_MPI", text)
    rec = {
        "run": len(runs) + 1, "time_of_day": time.strftime("%H:%M:%S"), "mode": spec["mode"],
        "mode_name": MODE_NAMES[spec["mode"]], "label": label, "cores": cores, "size": size,
        "outdir": os.path.relpath(outdir, ROOT), "ok": rc == 0 and timing is not None, "wall": round(wall, 3),
    }
    if not rec["ok"]:
        rec["error"] = f"program exited with code {rc}"
        runs.append(rec)
        return rec
    rec["time"] = timing["total"]
    rec["stages"] = {k: timing.get(k, 0) for k in ("scan", "validate", "gap", "extract", "entropy")}
    rec["files"] = timing["files"]
    rec["fragmented"] = timing["fragmented"]
    if mpi:
        rec["comm_s"] = mpi.get("comm_max")
        rec["comm_kib"] = round(mpi.get("comm_bytes", 0) / 1024, 1)
    job.step = "Checking accuracy against the ground truth"
    ev = run_tool([os.path.join(ROOT, "tools", "eval.py"), truth, os.path.join(outdir, "report.json"), "--json", os.path.join(outdir, "eval.json")])
    try:
        with open(os.path.join(outdir, "eval.json")) as f:
            e = json.load(f)
        rec["accuracy"] = {k: e[k] for k in ("truth_files", "reported", "true_pos", "false_pos", "false_neg", "precision", "recall", "fragmented_truth", "fragmented_recovered")}
        rec["by_type"] = e.get("by_type", {})
        job.write("accuracy: " + ev.stdout.splitlines()[0] if ev.stdout else "")
    except (OSError, ValueError, KeyError):
        pass
    if spec["mode"] == "seq":
        rec["identical"] = "reference"
        rec["speedup"] = 1.0
        rec["efficiency"] = 100.0
        rec["seq_time"] = rec["time"]
    else:
        ref = latest_seq(size)
        if ref:
            job.step = "Comparing the output with the sequential run"
            cmp_ = run_tool([os.path.join(ROOT, "tools", "compare.py"), os.path.join(ROOT, ref["outdir"]), outdir, "--check-disk"])
            rec["identical"] = "IDENTICAL" if cmp_.returncode == 0 else "MISMATCH"
            job.write("compare with sequential: " + (cmp_.stdout.strip().splitlines() or [""])[-1])
            rec["seq_time"] = ref["time"]
            rec["speedup"] = round(ref["time"] / rec["time"], 3)
            rec["efficiency"] = round(100 * rec["speedup"] / cores, 1)
        else:
            rec["identical"] = "no sequential run yet"
    runs.append(rec)
    save_history(rec)
    return rec


def save_history(rec):
    os.makedirs(RESULTS, exist_ok=True)
    new = not os.path.exists(HISTORY_CSV)
    with open(HISTORY_CSV, "a") as f:
        if new:
            f.write("date,host,cpu,size_mb,mode,label,cores,time_s,speedup,efficiency_pct,files,precision,recall,output\n")
        a = rec.get("accuracy", {})
        f.write(",".join(str(x) for x in [
            time.strftime("%Y-%m-%d %H:%M:%S"), socket.gethostname(), '"' + cpu_model() + '"', rec["size"], rec["mode"],
            '"' + rec["label"] + '"', rec["cores"], rec.get("time", ""), rec.get("speedup", ""), rec.get("efficiency", ""),
            rec.get("files", ""), a.get("precision", ""), a.get("recall", ""), rec.get("identical", ""),
        ]) + "\n")


def worker(job):
    with lock:
        job.state = "running"
        job.started = time.time()
        try:
            if job.kind == "run":
                job.results.append(execute_run(job, job.spec))
            elif job.kind == "compare":
                size = job.spec["size"]
                p = int(job.spec.get("cores", NCPU))
                half = max(1, p // 2)
                plan = [
                    {"mode": "seq", "size": size},
                    {"mode": "omp", "size": size, "threads": p},
                    {"mode": "mpi", "size": size, "procs": p},
                    {"mode": "hybrid", "size": size, "procs": 2 if p >= 2 else 1, "threads": half},
                ]
                for s in plan:
                    job.results.append(execute_run(job, s))
            elif job.kind == "scaling":
                size = job.spec["size"]
                mode = job.spec.get("mode", "omp")
                maxp = int(job.spec.get("max", NCPU))
                counts = [1]
                c = 2
                while c <= maxp:
                    counts.append(c)
                    c *= 2
                if counts[-1] != maxp:
                    counts.append(maxp)
                job.results.append(execute_run(job, {"mode": "seq", "size": size}))
                for n in counts:
                    s = {"mode": mode, "size": size}
                    s["threads" if mode == "omp" else "procs"] = n
                    job.results.append(execute_run(job, s))
            elif job.kind == "generate":
                size = int(job.spec["size"])
                job.step = f"Creating a {size} MB test disk image"
                os.makedirs(IMAGES, exist_ok=True)
                rc, _ = stream(job, [sys.executable, os.path.join(ROOT, "tools", "imagegen", "imagegen.py"), "--size-mb", str(size),
                                     "--seed", str(size), "--frag-rate", "0.2", "--out", os.path.join(IMAGES, f"bench_{size}.dd"),
                                     "--truth", os.path.join(IMAGES, f"bench_{size}.truth.json")], dict(os.environ))
                if rc != 0:
                    raise RuntimeError("image generator failed")
            elif job.kind == "build":
                job.step = "Compiling (make)"
                rc, _ = stream(job, ["make"], dict(os.environ))
                if rc != 0:
                    raise RuntimeError("build failed")
            elif job.kind == "test":
                job.step = "Running the correctness tests (make test)"
                rc, _ = stream(job, ["make", "test"], dict(os.environ))
                if rc != 0:
                    raise RuntimeError("tests failed")
            job.state = "done"
        except Exception as ex:
            job.state = "error"
            job.error = str(ex)
            job.write("ERROR: " + str(ex))
        finally:
            job.finished = time.time()
            job.step = ""


def file_listing(outdir):
    base = os.path.join(ROOT, outdir)
    if not os.path.abspath(base).startswith(os.path.join(ROOT, "out")) or not os.path.isdir(base):
        return {}
    res = {}
    for t in ("jpg", "png", "gif", "pdf", "zip"):
        d = os.path.join(base, t)
        if os.path.isdir(d):
            res[t] = sorted(os.listdir(d))
    return res


CTYPES = {".html": "text/html; charset=utf-8", ".js": "application/javascript", ".css": "text/css", ".jpg": "image/jpeg",
          ".png": "image/png", ".gif": "image/gif", ".pdf": "application/pdf", ".zip": "application/zip", ".json": "application/json"}


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def send(self, code, body, ctype="application/json"):
        if isinstance(body, (dict, list)):
            body = json.dumps(body).encode()
        elif isinstance(body, str):
            body = body.encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def send_file(self, path):
        if not os.path.isfile(path):
            return self.send(404, {"error": "not found"})
        with open(path, "rb") as f:
            data = f.read()
        self.send(200, data, CTYPES.get(os.path.splitext(path)[1].lower(), "application/octet-stream"))

    def do_GET(self):
        u = urllib.parse.urlparse(self.path)
        q = urllib.parse.parse_qs(u.query)
        if u.path in ("/", "/index.html"):
            return self.send_file(os.path.join(GUI, "index.html"))
        if u.path == "/api/info":
            binaries = {m: os.path.exists(os.path.join(BUILD, f"paracarve-{m}")) for m in ("seq", "omp", "mpi", "hybrid")}
            busy = any(j.state in ("queued", "running") for j in jobs.values())
            return self.send(200, {"cpu": cpu_model(), "threads": NCPU, "cores": physical_cores(), "host": socket.gethostname(),
                                   "images": list_images(), "binaries": binaries, "mpirun": shutil.which("mpirun") is not None,
                                   "busy": busy})
        if u.path == "/api/cpu":
            return self.send(200, {"usage": cpu_state["usage"]})
        if u.path == "/api/runs":
            return self.send(200, runs)
        if u.path.startswith("/api/job/"):
            j = jobs.get(int(u.path.rsplit("/", 1)[1]))
            if not j:
                return self.send(404, {"error": "no such job"})
            return self.send(200, j.as_dict(int(q.get("since", ["0"])[0])))
        if u.path == "/api/files":
            return self.send(200, file_listing(q.get("dir", [""])[0]))
        if u.path.startswith("/out/"):
            path = os.path.abspath(os.path.join(ROOT, urllib.parse.unquote(u.path.lstrip("/"))))
            if not path.startswith(os.path.join(ROOT, "out") + os.sep):
                return self.send(403, {"error": "forbidden"})
            return self.send_file(path)
        if u.path.startswith("/results/"):
            path = os.path.abspath(os.path.join(RESULTS, urllib.parse.unquote(u.path[len("/results/"):])))
            if not path.startswith(RESULTS + os.sep):
                return self.send(403, {"error": "forbidden"})
            return self.send_file(path)
        self.send(404, {"error": "not found"})

    def do_POST(self):
        u = urllib.parse.urlparse(self.path)
        n = int(self.headers.get("Content-Length", 0) or 0)
        try:
            spec = json.loads(self.rfile.read(n) or b"{}")
        except ValueError:
            return self.send(400, {"error": "bad json"})
        kind = u.path.rsplit("/", 1)[-1]
        if kind not in ("run", "compare", "scaling", "generate", "build", "test"):
            return self.send(404, {"error": "unknown action"})
        if any(j.state in ("queued", "running") for j in jobs.values()):
            return self.send(409, {"error": "another run is still in progress; wait for it to finish"})
        j = Job(kind, spec)
        jobs[j.id] = j
        threading.Thread(target=worker, args=(j,), daemon=True).start()
        self.send(200, {"job": j.id})


def main():
    nums = [a for a in sys.argv[1:] if a.isdigit()]
    port = int(nums[0]) if nums else 8080
    threading.Thread(target=cpu_sampler, daemon=True).start()
    server = None
    for p in range(port, port + 20):
        try:
            server = ThreadingHTTPServer(("127.0.0.1", p), Handler)
            port = p
            break
        except OSError:
            continue
    if server is None:
        sys.exit("no free port found")
    url = f"http://localhost:{port}"
    print(f"ParaCarve dashboard running at {url}")
    print("Open that address in a web browser. Press Ctrl+C here to stop the dashboard.")
    if "--no-browser" not in sys.argv:
        threading.Timer(1.0, lambda: webbrowser.open(url)).start()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nDashboard stopped.")


if __name__ == "__main__":
    main()
