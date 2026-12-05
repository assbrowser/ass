#!/usr/bin/env python3
# Run: python3 -I scripts/guard_test.py   (no app launch; needs cc)
"""Offline tests of scripts/guard.py. Every process the guard watches is a stand-in
started here: a C program that only sleeps, a C program named ass that forks
sleepers (it is no app, so AppKit answers "no such app"), a shell, and a python that
holds 100 MB.
  limits    A shell with 8 sleepers is 9 processes: at a limit of 9 no stop, and
            SIGTERM then ends the guard with exit 0 and its summary, nothing
            signalled; at 8 a stop, exit 75, the shell and its sleepers ended with
            SIGKILL, a sleeper outside the tree left running. A python holding
            100 MB below a shell: under 0.5 GB no stop; over 0.05 GB a stop. A
            python holding 100 MB of one repeated byte, and one holding 100 MB of
            random bytes: each seen as at least 100 MB, by footprint, none by rss.
            Each prints its rss beside, so a run in which the system compressed
            the bytes shows the two apart.
  measure   The guard's sum with a reader that fails for one process (its rss
            counts, and is counted as a reading by rss), one that finds a process
            gone (nothing counts), and no reader at all (rss for each); the real
            reader on this test's own process and on a child already reaped.
  quit      A root named like the app is asked to quit through AppKit, the default
            grace of 5 s passes, then SIGKILL. A browser that ends by itself during
            the grace: the helpers it leaves behind are still ended.
  harness   The guard watching its own parent (this test): the guard and what it
            starts are not counted; past the limit only the app's processes are
            asked to quit and ended; this test and a sibling "probe" are left alone.
            Then the same in /bin/sh with the lines the stall and leftover tests
            run: the header, the gate before a start, and the guard's exit code 75
            read by `wait` seconds after the guard ended. And the gate shut when
            the guard has died without a stop: no start.
  end       A tree that ends by itself: exit 0, the first sample at once, then one
            every second, the summary with "limit reached: no"; the default limits in
            the header, 60 processes and 3 GB.
  refuse    PID 1, a PID that cannot exist, the guard itself, this test's parent, a
            process not below the guard's parent, a limit of 0, no --out: exit 64,
            nothing signalled.
  ps        The guard runs ps twice: pid,ppid,rss,stat,lstart and pid,ucomm; never comm,
            command, args, -E or -ww. It loads one library, libproc, and calls one
            function of it, proc_pid_rusage, for the processes of the tree only.
Exit code 0 when every case passes. Time bounds are lower bounds, with wide upper
ones, because the machine may be loaded."""
import errno
import os
import re
import signal
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GUARD = os.path.join(ROOT, "scripts", "guard.py")
SLEEPER_C = b"#include <stdlib.h>\n#include <unistd.h>\nint main(int c, char **v) { sleep(c > 1 ? atoi(v[1]) : 1); return 0; }\n"
# stand-in browser: N children exec the sleeper (CHILD seconds), their pids go to
# PIDFILE, then it sleeps OWN seconds and exits 0.  args: N SLEEPER CHILD OWN PIDFILE
APP_C = b"""#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
int main(int c, char **v) {
    char tmp[1024];
    FILE *f;
    int i, n;
    if (c < 6) return 2;
    n = atoi(v[1]);
    snprintf(tmp, sizeof tmp, "%s.tmp", v[5]);
    if (!(f = fopen(tmp, "w"))) return 2;
    for (i = 0; i < n; i++) {
        pid_t p = fork();
        if (p == 0) { execl(v[2], v[2], v[3], (char *)0); _exit(127); }
        fprintf(f, "%d\\n", (int)p);
    }
    fclose(f);
    rename(tmp, v[5]);
    sleep(atoi(v[4]));
    return 0;
}
"""
# holds 100 MB, of one repeated byte or of random bytes; args: READY-FILE repeated|random
HOLD_PY = ("import os, sys, time\n"
           "held = os.urandom(100 << 20) if sys.argv[2] == 'random' else b'\\x01' * (100 << 20)\n"
           "open(sys.argv[1], 'w').close()\ntime.sleep(30)\n")
SAMPLE = re.compile(r"^(\d+\.\d{3})\t(\d+)\t(\d+)$")
RESULTS = []
STARTED = []  # (pid, program name) of each stand-in, ended at the end if that one is still running


def check(name, ok, detail):
    RESULTS.append(bool(ok))
    print("%s  %s: %s" % ("PASS" if ok else "FAIL", name, detail), flush=True)


def alive(pid):
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    state = subprocess.run(["/bin/ps", "-o", "stat=", "-p", str(pid)], capture_output=True, text=True).stdout.strip()
    return bool(state) and not state.startswith("Z")


def still_alive(pids, seconds):
    end = time.monotonic() + seconds
    while time.monotonic() < end and any(alive(p) for p in pids):
        time.sleep(0.05)
    return [p for p in pids if alive(p)]


def name(pid):
    return subprocess.run(["/bin/ps", "-o", "ucomm=", "-p", str(pid)], capture_output=True, text=True).stdout.strip()


def pids_from(path, n):
    end = time.monotonic() + 10
    while time.monotonic() < end:
        if os.path.exists(path):
            pids = [int(x) for x in open(path).read().split()]
            if len(pids) >= n:
                STARTED.extend((p, name(p)) for p in pids)
                return pids
        time.sleep(0.02)
    sys.exit("the stand-in did not start its %d children: %s" % (n, path))


def start(argv):
    process = subprocess.Popen(argv)
    end = time.monotonic() + 2
    while name(process.pid) != os.path.basename(argv[0])[:16] and time.monotonic() < end:
        time.sleep(0.01)
    STARTED.append((process.pid, name(process.pid)))
    return process


def guard(pid, log, *extra):
    return subprocess.Popen([sys.executable, "-I", GUARD, "--pid", str(pid), "--out", log] + list(extra))


def finish(process, seconds=20):
    try:
        return process.wait(timeout=seconds)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait()
        return "still running after %d s" % seconds


def text(log):
    return open(log).read() if os.path.exists(log) else ""


def samples(log):
    return [(float(m.group(1)), int(m.group(2)), int(m.group(3)))
            for m in (SAMPLE.match(line) for line in text(log).splitlines()) if m]


def summary(log):
    found = [line for line in text(log).splitlines() if line.startswith("summary: ")]
    return found[-1] if found else "no summary"


def most_mb(log):
    m = re.search(r"at most \d+ processes and (\d+) MB", summary(log))
    return int(m.group(1)) if m else -1


def limits(folder, sleeper):
    pidfile = os.path.join(folder, "limits.pids")
    sibling = start([sleeper, "30"])
    shell = start(["/bin/sh", "-c", 'i=0; while [ $i -lt 8 ]; do "$1" 30 & echo $! >> "$2"; i=$((i + 1)); done; wait',
                   "sh", sleeper, pidfile])
    kids = pids_from(pidfile, 8)
    log = os.path.join(folder, "at-limit.log")
    g = guard(shell.pid, log, "--max-processes", "9")
    time.sleep(2.5)
    running = g.poll() is None
    g.send_signal(signal.SIGTERM)
    code = finish(g)
    counts = sorted({n for _, n, _ in samples(log)})
    check("limits, at the limit", running and code == 0 and "stop:" not in text(log) and counts == [9]
          and "limit reached: no" in summary(log) and "SIGTERM came" in summary(log),
          "9 processes at a limit of 9: no stop; SIGTERM: exit %s; counts %s; %s" % (code, counts, summary(log)))
    running = [k for k in kids if alive(k)]
    check("limits, SIGTERM signals nothing", alive(shell.pid) and len(running) == 8,
          "the shell %s, %d of its 8 sleepers running" % ("running" if alive(shell.pid) else "gone", len(running)))
    log = os.path.join(folder, "over.log")
    g = guard(shell.pid, log, "--max-processes", "8", "--grace", "1")
    code = finish(g)
    shell_code = finish(shell, 5)
    left = still_alive(kids, 3)
    check("limits, one over the process limit", code == 75 and "stop: processes, 9 over the limit of 8" in text(log)
          and "limit reached: processes, 9 over the limit of 8" in summary(log),
          "exit %s; %s" % (code, summary(log)))
    check("limits, the tree ended", shell_code == -signal.SIGKILL and not left,
          "the shell %s, its sleepers left: %s" % (shell_code, left or "none"))
    check("limits, a process outside the tree", alive(sibling.pid), "a sleeper beside the tree still running")
    sibling.kill()
    sibling.wait()

    shell, holder = hold(folder, "repeated", "hold")
    log = os.path.join(folder, "memory-under.log")
    g = guard(shell.pid, log, "--max-gb", "0.5")
    time.sleep(2.2)
    running = g.poll() is None
    g.send_signal(signal.SIGTERM)
    code = finish(g)
    check("limits, under the memory limit", running and code == 0 and "stop:" not in text(log) and most_mb(log) >= 100,
          "a python holding 100 MB, limit 0.5 GB: exit %s; %s" % (code, summary(log)))
    log = os.path.join(folder, "memory-over.log")
    g = guard(shell.pid, log, "--max-gb", "0.05", "--grace", "1")
    code = finish(g)
    shell_code = finish(shell, 5)
    left = still_alive([holder], 3)
    check("limits, over the memory limit", code == 75 and "limit reached: memory" in summary(log)
          and shell_code == -signal.SIGKILL and not left,
          "limit 0.05 GB: exit %s; the shell %s, the python %s; %s" % (
              code, shell_code, "left" if left else "gone", summary(log)))


def hold(folder, kind, label):
    """A shell with a python below it that holds 100 MB of `kind`; returns (shell, python's pid)."""
    ready, pidfile = os.path.join(folder, label + ".ready"), os.path.join(folder, label + ".pid")
    shell = start(["/bin/sh", "-c", '"$1" -I -c "$2" "$3" "$5" & echo $! > "$4"; wait', "sh", sys.executable, HOLD_PY,
                   ready, pidfile, kind])
    end = time.monotonic() + 15
    while not os.path.exists(ready) and time.monotonic() < end:
        time.sleep(0.05)
    return shell, pids_from(pidfile, 1)[0]


def rss_mb(pid):
    found = subprocess.run(["/bin/ps", "-o", "rss=", "-p", str(pid)], capture_output=True, text=True).stdout.strip()
    return int(found) // 1024 if found.isdigit() else -1


def held(folder):
    """The two holders of the task: what the guard sees of each, with its rss beside."""
    read = guard_module().footprint_reader()
    for kind in ("repeated", "random"):
        shell, holder = hold(folder, kind, "held-" + kind)
        log = os.path.join(folder, "held-%s.log" % kind)
        g = guard(holder, log, "--max-gb", "0.5")
        time.sleep(2.2)
        running = g.poll() is None
        rss, own = rss_mb(holder), read(holder) if read else None
        g.send_signal(signal.SIGTERM)
        code = finish(g)
        said = summary(log)
        check("limits, 100 MB of %s" % ("one repeated byte" if kind == "repeated" else "random bytes"),
              running and code == 0 and "stop:" not in text(log) and most_mb(log) >= 100
              and "memory as physical footprint: " in said and ", 0 of them by rss, " in said,
              "the guard saw at most %d MB; the python's rss now %d MB, its footprint %s MB; exit %s; %s" % (
                  most_mb(log), rss, own >> 20 if own is not None else "unread", code, said))
        shell.kill()
        shell.wait()
        try:
            os.kill(holder, signal.SIGKILL)
        except ProcessLookupError:
            pass


def guard_module():
    import importlib.util
    sys.dont_write_bytecode = True  # no __pycache__ left in scripts/
    spec = importlib.util.spec_from_file_location("guard_under_test", GUARD)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def measure_case(sleeper):
    g = guard_module()
    rows = {10: (1, 2048, False, "a"), 11: (1, 4096, False, "b"), 12: (1, 1024, False, "c")}

    def fake(pid):
        if pid == 11:
            raise OSError(errno.EPERM, os.strerror(errno.EPERM))
        return None if pid == 12 else 5 << 20
    counts = {"readings": 0, "rss": 0, "gone": 0}
    total = g.measure(rows, [10, 11, 12], fake, counts)
    check("measure, a reading that fails counts the rss", total == (5 << 20) + (4096 << 10)
          and counts == {"readings": 3, "rss": 1, "gone": 1},
          "%d bytes; %s" % (total, counts))
    counts = {"readings": 0, "rss": 0, "gone": 0}
    total = g.measure(rows, [10, 11, 12], None, counts)
    check("measure, no reader: rss for each", total == (2048 + 4096 + 1024) << 10
          and counts == {"readings": 3, "rss": 3, "gone": 0},
          "%d bytes; %s" % (total, counts))
    read = g.footprint_reader()
    child = subprocess.Popen([sleeper, "0"])
    child.wait()
    own = read(os.getpid()) if read else None
    gone = read(child.pid) if read else "unread"
    check("measure, the real reader", own is not None and own > (1 << 20) and gone is None,
          "this test's own footprint %s MB; a child already reaped: %s" % (
              own >> 20 if own else own, "gone" if gone is None else gone))


def quit_cases(folder, sleeper, app):
    pidfile = os.path.join(folder, "quit.pids")
    browser = start([app, "4", sleeper, "30", "30", pidfile])
    kids = pids_from(pidfile, 4)
    log = os.path.join(folder, "quit.log")
    began = time.monotonic()
    g = guard(browser.pid, log, "--max-processes", "3")
    code = finish(g)
    took = time.monotonic() - began
    browser_code = finish(browser, 5)
    left = still_alive(kids, 3)
    asked = "quit: pid %d through AppKit: no such app" % browser.pid in text(log)
    check("quit, the default grace", code == 75 and asked and 4.5 <= took < 20,
          "exit %s after %.1f s; AppKit asked: %s" % (code, took, asked))
    check("quit, then SIGKILL", browser_code == -signal.SIGKILL and not left,
          "the browser %s, its helpers left: %s" % (browser_code, left or "none"))

    pidfile = os.path.join(folder, "orphans.pids")
    browser = start([app, "4", sleeper, "30", "2", pidfile])
    kids = pids_from(pidfile, 4)
    log = os.path.join(folder, "orphans.log")
    g = guard(browser.pid, log, "--max-processes", "3", "--grace", "4")
    code = finish(g)
    browser_code = finish(browser, 5)
    left = still_alive(kids, 3)
    killed = [p for p in kids if "kill: pid %d " % p in text(log)]
    check("quit, helpers left behind during the grace", code == 75 and browser_code == 0 and not left
          and len(killed) == 4,
          "the browser ended by itself (%s); its 4 helpers ended by the guard: %d, left: %s" % (
              browser_code, len(killed), left or "none"))


def harness(folder, sleeper, app):
    # A limit of 3: this test alone is 1, with a probe beside it 2, and a ps this test
    # runs for a moment adds 1, so neither may stop the guard; the app makes it 5.
    log = os.path.join(folder, "harness.log")
    g = guard(os.getpid(), log, "--max-processes", "3", "--grace", "1")
    time.sleep(2.2)
    alone = [n for _, n, _ in samples(log)]
    probe = start([sleeper, "30"])
    since = time.time()
    time.sleep(3.2)
    # A sample's time is written after its ps has read the table, so the first one
    # after the start may have read it before the probe was there: it is not counted.
    with_probe = [n for t, n, _ in samples(log) if t > since][1:]
    quiet = g.poll() is None and "stop:" not in text(log)
    pidfile = os.path.join(folder, "harness.pids")
    browser = start([app, "2", sleeper, "30", "30", pidfile])
    kids = pids_from(pidfile, 2)
    code = finish(g)
    browser_code = finish(browser, 5)
    left = still_alive(kids, 3)
    check("harness, the guard is not counted", alone and set(alone) == {1} and quiet and set(with_probe) == {2}
          and "harness mode" in text(log).splitlines()[0],
          "samples with this test alone %s, with a probe beside it %s, at a limit of 3: no stop" % (alone, with_probe))
    check("harness, the app is stopped", code == 75
          and "quit: pid %d through AppKit: no such app" % browser.pid in text(log)
          and browser_code == -signal.SIGKILL and not left,
          "exit %s; the app %s, its helpers left: %s" % (code, browser_code, left or "none"))
    check("harness, the rest is left alone", alive(probe.pid) and "kill: pid %d " % probe.pid not in text(log)
          and "quit: pid %d " % probe.pid not in text(log),
          "the probe stand-in still running, this test too")
    probe.kill()
    probe.wait()


# Test harness snippet verifying the /bin/sh guard integration (its own $$,
# header wait, start gate, and exit cleanup).
GATE_SH = r"""
GUARD_PY=$1 RUN=$2 APP=$3 SLEEPER=$4
ours() { [ -n "$1" ] && [ "$(ps -o ppid= -p "$1" 2>/dev/null | tr -d ' ')" = "$$" ]; }
limits_running() {
  ours "$LIMITS_PID" || return 1
  case "$(ps -o stat= -p "$LIMITS_PID" 2>/dev/null | tr -d ' ')" in Z*|'') return 1 ;; esac
}
gate() {
  if [ -n "$LIMITS_LOG" ] && grep -q '^stop: ' "$LIMITS_LOG" 2>/dev/null; then
    echo "STOPPED  the process guard stopped the run ($(grep -m 1 '^stop: ' "$LIMITS_LOG")); the app was not started"
    return 1
  fi
  if ! limits_running; then
    echo "NOT RUN  the process guard is not running ($(tail -n 1 "$LIMITS_LOG" 2>/dev/null)); the app was not started"
    return 1
  fi
  echo "gate open"
}
LIMITS_PID= LIMITS_LOG= LIMITS_CODE=
LIMITS_LOG="$RUN/sh-limits-$5.log"
python3 -I "$GUARD_PY" --pid "$$" --out "$LIMITS_LOG" --max-processes 6 --grace 1 2>> "$LIMITS_LOG" &
LIMITS_PID=$!
n=0
until grep -q '^# guard: ' "$LIMITS_LOG" 2>/dev/null || [ $n -ge 20 ]; do n=$((n + 1)); sleep 0.25; done
grep -q '^# guard: ' "$LIMITS_LOG" 2>/dev/null || { echo "the process guard did not start"; exit 9; }
"""
HARNESS_SH = GATE_SH + r"""
"$SLEEPER" 30 &
PROBE_PID=$!
gate || exit 1
"$APP" 6 "$SLEEPER" 30 30 "$RUN/sh.pids" &
PID=$!
n=0
while ! grep -q '^stop: ' "$LIMITS_LOG" && [ $n -lt 40 ]; do n=$((n + 1)); sleep 0.25; done
wait "$PID"
echo "app $?"
sleep 3
gate && echo "a second start would be made"
if [ -n "$LIMITS_PID" ]; then
  ours "$LIMITS_PID" && kill -TERM "$LIMITS_PID"
  wait "$LIMITS_PID"
  LIMITS_CODE=$?
fi
echo "guard $LIMITS_CODE"
kill -0 "$PROBE_PID" && echo "probe alive"
kill -KILL "$PROBE_PID"
"""
# A guard that dies without a stop shuts the gate: no start after it.
DEAD_SH = GATE_SH + r"""
gate || exit 1
kill -KILL "$LIMITS_PID"
wait "$LIMITS_PID"
echo "guard $?"
gate && "$APP" 1 "$SLEEPER" 1 1 "$RUN/dead.pids" && echo "a start was made"
echo "done"
"""


def harness_sh(folder, sleeper, app):
    done = subprocess.run(["/bin/sh", "-c", HARNESS_SH, "sh", GUARD, folder, app, sleeper, "stop"], capture_output=True,
                          text=True, timeout=60)
    log = os.path.join(folder, "sh-limits-stop.log")
    said = done.stdout.splitlines()
    kids = [int(x) for x in open(os.path.join(folder, "sh.pids")).read().split()] if os.path.exists(
        os.path.join(folder, "sh.pids")) else []
    STARTED.extend((p, "sleeper") for p in kids)
    left = still_alive(kids, 3)
    check("harness in /bin/sh, as the stall and leftover tests run it", done.returncode == 0
          and "harness mode" in text(log).splitlines()[0] and said[:1] == ["gate open"] and "app 137" in said
          and any(line.startswith("STOPPED  the process guard stopped the run (stop: processes") for line in said)
          and "a second start would be made" not in said and "guard 75" in said and "probe alive" in said
          and len(kids) == 6 and not left,
          "exit %d; said %s; helpers left %s" % (done.returncode, said, left or "none"))
    done = subprocess.run(["/bin/sh", "-c", DEAD_SH, "sh", GUARD, folder, app, sleeper, "dead"], capture_output=True,
                          text=True, timeout=60)
    said = done.stdout.splitlines()
    check("harness in /bin/sh, a guard that died shuts the gate", done.returncode == 0
          and said[:1] == ["gate open"] and "guard 137" in said
          and any(line.startswith("NOT RUN  the process guard is not running") for line in said)
          and "a start was made" not in said and said[-1:] == ["done"]
          and not os.path.exists(os.path.join(folder, "dead.pids")),
          "exit %d; said %s" % (done.returncode, said))


def end_case(folder, sleeper):
    log = os.path.join(folder, "end.log")
    root = start([sleeper, "3"])
    began = time.time()
    g = guard(root.pid, log)
    code = finish(g)
    root.wait()
    times = [t for t, _, _ in samples(log)]
    gaps = [b - a for a, b in zip(times, times[1:])]
    check("end, a tree that ends by itself", code == 0 and "limit reached: no" in summary(log)
          and "stop:" not in text(log) and len(times) >= 2,
          "exit %s, %d samples; %s" % (code, len(times), summary(log)))
    check("end, sampled at once and every second", times and times[0] - began < 1.5
          and all(0.7 <= gap <= 1.8 for gap in gaps),
          "first sample %.2f s after the start; gaps %s" % ((times[0] - began) if times else -1,
                                                           ["%.2f" % gap for gap in gaps]))
    lines = text(log).splitlines()
    check("end, the default limits: 60 processes and 3 GB", lines[:1] and "; limits 60 processes and 3 GB; " in lines[0],
          lines[0] if lines else "no header")
    check("end, one line per sample", len(lines) == len(times) + 2 and lines[0].startswith("# guard: pid %d" % root.pid)
          and lines[-1].startswith("summary: %d samples; at most 1 processes and " % len(times)),
          "a header, %d sample lines, a summary" % len(times))
    m = re.search(r"memory as physical footprint: (\d+) readings, (\d+) of them by rss, (\d+) gone before they were "
                  r"read; rss at most \d+ MB; ", summary(log))
    check("end, the measure named", lines[:1] and lines[0].endswith("columns: time, processes, MB of physical footprint")
          and m and int(m.group(1)) == len(times) and m.group(2) == "0" and int(m.group(3)) <= 1,
          "header %s; %s" % (lines[0].split("; ")[-1] if lines else "none", summary(log)))


def refuse(folder, sleeper):
    target = start([sleeper, "30"])
    cases = [
        ("PID 1", [sys.executable, "-I", GUARD, "--pid", "1", "--out", "LOG"]),
        ("a PID that cannot exist", [sys.executable, "-I", GUARD, "--pid", "999999", "--out", "LOG"]),
        ("this test's parent", [sys.executable, "-I", GUARD, "--pid", str(os.getppid()), "--out", "LOG"]),
        ("the guard itself", ["/bin/sh", "-c", 'exec "$1" -I "$2" --pid $$ --out "$3"', "sh", sys.executable, GUARD, "LOG"]),
        ("not below the guard's parent", ["/bin/sh", "-c", '"$1" -I "$2" --pid "$3" --out "$4"; exit $?', "sh",
                                          sys.executable, GUARD, str(target.pid), "LOG"]),
        ("a limit of 0", [sys.executable, "-I", GUARD, "--pid", str(target.pid), "--out", "LOG", "--max-gb", "0"]),
        ("no --out", [sys.executable, "-I", GUARD, "--pid", str(target.pid)]),
    ]
    for i, (name, argv) in enumerate(cases):
        log = os.path.join(folder, "refuse-%d.log" % i)
        argv = [log if a == "LOG" else a for a in argv]
        done = subprocess.run(argv, capture_output=True, text=True, timeout=20)
        said = text(log) + done.stderr
        check("refuse, %s" % name, done.returncode == 64 and "refused: " in said and alive(target.pid)
              and "kill:" not in said and "quit:" not in said,
              "exit %d; %s" % (done.returncode, said.strip().splitlines()[0] if said.strip() else "nothing written"))
    target.kill()
    target.wait()


def rule8():
    source = open(GUARD).read()
    calls = re.findall(r'\[PS, "(-axo|-o)", "([^"]+)"', source)
    specs = sorted(spec for _, spec in calls)
    banned = [w for w in (',comm', '"comm', '"command', '"args', '"-E"', '"-ww"', "-wwo", "environ[") if w in source]
    check("the guard's ps columns (no command lines)", specs == ["pid=,ppid=,rss=,stat=,lstart=", "pid=,ucomm="]
          and source.count("[PS,") == 2 and not banned,
          "%d ps calls: %s; banned words %s" % (len(calls), specs, banned or "none"))
    loads = re.findall(r"CDLL\(([^)]*)\)\.(\w+)", source)
    reads = re.findall(r"\bread\((\w*)\)", source)
    check("the guard's one library call (no command lines)", loads == [("LIBPROC, use_errno=True", "proc_pid_rusage")]
          and source.count("CDLL(") == 1 and 'LIBPROC = "/usr/lib/libproc.dylib"' in source
          and reads == ["pid", "pid"] and "    for pid in members:\n" in source
          and source.count("members = tree(rows, root, me)") == 1
          and source.count("= measure(rows, members, read, counts)") == 1,
          "loads %s; the reader called on %s, inside the loop over the tree's members" % (loads, reads))


if __name__ == "__main__":
    print("guard test: load %s; swap %s" % tuple(subprocess.run(["/usr/sbin/sysctl", "-n", name], capture_output=True,
                                                                text=True).stdout.strip()
                                                 for name in ("vm.loadavg", "vm.swapusage")), flush=True)
    with tempfile.TemporaryDirectory() as folder:
        sleeper = os.path.join(folder, "sleeper")
        app = os.path.join(folder, "stand.noindex", "Contents", "MacOS", "ass")
        os.makedirs(os.path.dirname(app))
        subprocess.run(["cc", "-x", "c", "-o", sleeper, "-"], input=SLEEPER_C, check=True)
        subprocess.run(["cc", "-x", "c", "-o", app, "-"], input=APP_C, check=True)
        try:
            rule8()
            refuse(folder, sleeper)
            end_case(folder, sleeper)
            measure_case(sleeper)
            limits(folder, sleeper)
            held(folder)
            quit_cases(folder, sleeper, app)
            harness(folder, sleeper, app)
            harness_sh(folder, sleeper, app)
        finally:
            for pid, program in STARTED:
                if program and alive(pid) and name(pid) == program:
                    try:
                        os.kill(pid, signal.SIGKILL)
                    except OSError:
                        pass
    print("%d of %d passed" % (sum(RESULTS), len(RESULTS)))
    sys.exit(0 if all(RESULTS) else 1)
