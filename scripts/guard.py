#!/usr/bin/env python3
"""The process guard: runs beside a test's app and stops the app when its process
count or memory grows past absolute limits. Its offline test is scripts/guard_test.py.

    python3 -I scripts/guard.py --pid PID --out FILE [--max-processes 60] [--max-gb 3]
        [--grace 5] [--every 1] [--app-name ass]

The harness starts the guard itself, with `&`, so that the guard's parent is the
harness. PID is either the app the harness started (app mode) or the harness itself,
the guard's own parent (harness mode). The guard watches PID and every process below
it, found by pid and parent pid; the guard and what it starts are not counted. It
asks ps for two things only: `pid,ppid,rss,stat,lstart` of every process, and
`pid,ucomm` (the short program name, never a path) of the processes in that tree.
Never a command line, an environment or a path: those of other programs can carry their
secrets and the names of their folders, and they are not the test's to read.

Memory is each process's physical footprint: `ri_phys_footprint` from
`proc_pid_rusage` in the system's libproc, asked for the processes of the tree only.
It is the total that footprint(1) prints for a process, and by that page it counts
the process's dirty memory, compressed or swapped included; rss leaves those pages
out, so it falls when the system is short of memory, which is when a limit matters
most. A process gone before its reading counts nothing. When the figure cannot be read
for a living process, or libproc cannot be loaded, that process's rss counts instead,
and the summary says how many readings that was.

It samples at once and then every --every seconds, and writes one line per sample to
FILE: the time, the number of processes in the tree, their memory in MB. At the end
one line:
    summary: N samples; at most P processes and M MB; memory as physical footprint:
    K readings, R of them by rss, G gone before they were read; rss at most S MB;
    limit reached: no
or "limit reached: <which>". The rss figure is printed beside, never checked. A limit
is reached by more than --max-processes processes, or more than --max-gb GB of memory
between them. Absolute limits only: none on the load, on time, or relative to the start.
The defaults clear what a test app needs by physical footprint (under ~2 GB and
45 processes under normal multi-tab loads). The one exception is a 50-tab
stress test, which allocates an explicit higher process limit. The process
ceiling stops runaway renderer spawning within seconds, and the memory limit
prevents macOS swap exhaustion.

Past a limit, from the moment it is seen:
  1. a line "stop: <which>";
  2. the app is asked to quit through AppKit by PID: in app mode PID itself, in harness
     mode every process of the tree whose short program name is --app-name;
  3. up to --grace seconds for those processes, and what was below them, to end;
  4. SIGKILL for what is left of them, and for anything that appeared below them since.
     Each is known by pid, start time and name, so a helper whose browser died during
     the grace is still ended. In harness mode only the app's processes are ended:
     PID itself, the probe and the harness's servers are never signalled.
Then exit code 75.

Exit codes: 0 the tree ended, or SIGTERM, SIGHUP or SIGINT came, with no limit
reached; 75 stopped by the guard, which a harness reports as "stopped by the guard"
and never as a pass; 64 refused (bad arguments; PID not running, PID 1, the guard
itself or below it; PID neither the guard's parent nor below it; a process of another
user). Any other code is a failure of the guard. A signal that comes during a stop is
noted and the stop finishes.
"""
import argparse
import ctypes
import errno
import os
import signal
import subprocess
import sys
import time

LIBPROC = "/usr/lib/libproc.dylib"
RUSAGE_INFO_V0 = 0  # <sys/resource.h>
PS = "/bin/ps"
OSASCRIPT = "/usr/bin/osascript"
PS_ENV = {"LC_ALL": "C", "PATH": "/usr/bin:/bin"}
STOPPED, REFUSED, BROKEN = 75, 64, 70
STATE = {"ending": None}


class Refused(Exception):
    pass


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise Refused("arguments: %s" % message)


def table():
    """{pid: (ppid, rss in KB, zombie, start time)} for every process; no names."""
    out = subprocess.run([PS, "-axo", "pid=,ppid=,rss=,stat=,lstart="], capture_output=True, text=True,
                         env=PS_ENV, timeout=10, check=True).stdout
    rows = {}
    for line in out.splitlines():
        f = line.split()
        if len(f) >= 9 and f[0].isdigit() and f[1].isdigit() and f[2].isdigit():
            rows[int(f[0])] = (int(f[1]), int(f[2]), f[3].startswith("Z"), " ".join(f[4:9]))
    return rows


def names(pids):
    """{pid: short program name} for these processes only: ucomm, never a path."""
    if not pids:
        return {}
    out = subprocess.run([PS, "-o", "pid=,ucomm=", "-p", ",".join(str(p) for p in sorted(pids))],
                         capture_output=True, text=True, env=PS_ENV, timeout=10).stdout
    found = {}
    for line in out.splitlines():
        pid, _, name = line.strip().partition(" ")
        if pid.isdigit():
            found[int(pid)] = name.strip()
    return found


class RusageInfoV0(ctypes.Structure):
    """struct rusage_info_v0 of <sys/resource.h>: 96 bytes, ri_phys_footprint at byte 72."""
    _fields_ = [("ri_uuid", ctypes.c_uint8 * 16)] + [(field, ctypes.c_uint64) for field in (
        "ri_user_time", "ri_system_time", "ri_pkg_idle_wkups", "ri_interrupt_wkups", "ri_pageins",
        "ri_wired_size", "ri_resident_size", "ri_phys_footprint", "ri_proc_start_abstime",
        "ri_proc_exit_abstime")]


def footprint_reader():
    """pid -> bytes of physical footprint, or None for a process that is gone (ESRCH);
    OSError when the figure cannot be read for another reason. None if libproc does not load."""
    try:
        call = ctypes.CDLL(LIBPROC, use_errno=True).proc_pid_rusage
    except (OSError, AttributeError):
        return None
    call.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_void_p]
    call.restype = ctypes.c_int

    def read(pid):
        info = RusageInfoV0()
        if call(pid, RUSAGE_INFO_V0, ctypes.byref(info)) == 0:
            return info.ri_phys_footprint
        number = ctypes.get_errno()
        if number == errno.ESRCH:
            return None
        raise OSError(number, os.strerror(number))
    return read


def measure(rows, members, read, counts):
    """Bytes held by `members`, the tree's processes and no other: each one's physical
    footprint; its rss from the table when that cannot be read; nothing when it is gone."""
    total = 0
    for pid in members:
        counts["readings"] += 1
        try:
            if read is None:
                raise OSError("libproc could not be loaded")
            held = read(pid)
        except OSError:
            counts["rss"] += 1
            total += rows[pid][1] * 1024
            continue
        if held is None:
            counts["gone"] += 1
        else:
            total += held
    return total


def children_of(rows):
    kids = {}
    for pid, (ppid, _, zombie, _) in rows.items():
        if not zombie:
            kids.setdefault(ppid, []).append(pid)
    return kids


def below(rows, tops, kids=None):
    """The living processes below `tops`, shallowest first (tops not included)."""
    kids = children_of(rows) if kids is None else kids
    found, todo, seen = [], list(tops), set(tops)
    while todo:
        nxt = []
        for pid in todo:
            for child in kids.get(pid, []):
                if child not in seen:
                    seen.add(child)
                    found.append(child)
                    nxt.append(child)
        todo = nxt
    return found


def living(rows, pid, start):
    row = rows.get(pid)
    return row is not None and not row[2] and row[3] == start


def tree(rows, root, me):
    """The root and every living process below it, without the guard and what it started."""
    kids = children_of(rows)
    mine = {me} | set(below(rows, [me], kids))
    members = [root] + below(rows, [root], kids)
    return [p for p in members if p not in mine]


def appkit_quit(pid):
    script = ("ObjC.import('AppKit');"
              " var app = $.NSRunningApplication.runningApplicationWithProcessIdentifier(%d);"
              " app.isNil() ? 'no such app' : String(app.terminate)" % pid)
    try:
        done = subprocess.run([OSASCRIPT, "-l", "JavaScript", "-e", script], capture_output=True,
                              text=True, timeout=5)
        return (done.stdout.strip() or done.stderr.strip() or "no reply")[:200]
    except subprocess.TimeoutExpired:
        return "no reply within 5 s"


def on_signal(number, _frame):
    if STATE["ending"] is None:
        STATE["ending"] = signal.Signals(number).name


def checked(args, rows, me, parent):
    """Refuses a PID that is not this guard's to watch; returns True in harness mode."""
    root = args.pid
    if root in (0, 1) or root < 0:
        raise Refused("pid %d is not a process a harness started" % root)
    if root == me:
        raise Refused("pid %d is the guard itself" % root)
    if root not in rows or rows[root][2]:
        raise Refused("pid %d is not running" % root)
    if parent == 1:
        raise Refused("the guard's parent has gone")
    if root in below(rows, [me]):
        raise Refused("pid %d was started by the guard" % root)
    chain, pid = [], root
    while pid in rows and pid not in (0, 1) and pid not in chain:
        chain.append(pid)
        pid = rows[pid][0]
    if parent not in chain:
        raise Refused("pid %d is neither the guard's parent (pid %d) nor below it" % (root, parent))
    try:
        os.kill(root, 0)
    except PermissionError:
        raise Refused("pid %d belongs to another user" % root)
    except ProcessLookupError:
        raise Refused("pid %d is not running" % root)
    return root == parent


def stop(args, out, rows, root, harness, me, members, seen_at):
    """Steps 1 to 4 of the docstring. Returns a short account for the summary. A process
    is known by pid and start time; its name is compared too whenever it can be read, so
    a failed read of names or of the table never leaves the app running."""
    try:
        known = names(members)
    except Exception as error:  # noqa: BLE001
        out.write("stop: the names could not be read (%s); pid and start time only\n" % error)
        known = {}
    snapshot = {p: (rows[p][3], known.get(p)) for p in members}
    if harness:
        snapshot.pop(root, None)
        apps = [p for p in members if p in snapshot and snapshot[p][1] == args.app_name]
        tops = apps + below(rows, apps)
        snapshot = {p: snapshot[p] for p in tops if p in snapshot}
    else:
        apps = [root]
    if not apps:
        out.write("quit: no process of the app in the tree; nothing is signalled\n")
        return "no process of the app in the tree, nothing signalled"
    deadline = seen_at + args.grace
    for p in apps:
        try:
            reply = appkit_quit(p)
        except Exception as error:  # noqa: BLE001
            reply = "not asked: %s" % error
        out.write("quit: pid %d through AppKit: %s\n" % (p, reply))
    while time.monotonic() < deadline:
        try:
            rows = table()
        except Exception:  # noqa: BLE001 - the grace runs out and the kill below follows
            time.sleep(0.2)
            continue
        if not any(living(rows, p, start) for p, (start, _) in snapshot.items()):
            break
        time.sleep(0.2)
    ended = 0
    for _ in range(5):
        try:
            rows = table()
        except Exception as error:  # noqa: BLE001 - kill by the last table read
            out.write("kill: the table could not be read (%s); the last one is used\n" % error)
        left = [p for p, (start, _) in snapshot.items() if living(rows, p, start)]
        new = [p for p in below(rows, left) if p not in snapshot and p not in (root, me)]
        for p in new:
            snapshot[p] = (rows[p][3], None)
        left += new
        try:
            now = names(left)
        except Exception:  # noqa: BLE001
            now = {}
        left = [p for p in left if now.get(p) is None or snapshot[p][1] is None or now[p] == snapshot[p][1]]
        if not left:
            break
        for p in left:
            try:
                os.kill(p, signal.SIGKILL)
                ended += 1
                out.write("kill: pid %d (%s) with SIGKILL\n" % (p, now.get(p) or snapshot[p][1] or "name not read"))
            except OSError as error:
                out.write("kill: pid %d: %s\n" % (p, error))
        time.sleep(0.2)
    return "%d asked to quit through AppKit, %d ended with SIGKILL, %.1f s after the limit was seen" % (
        len(apps), ended, time.monotonic() - seen_at)


def run(args, out):
    me, parent = os.getpid(), os.getppid()
    rows = table()
    harness = checked(args, rows, me, parent)
    root = args.pid
    root_start = rows[root][3]
    limit = args.max_gb * (1 << 30)
    read = footprint_reader()
    out.write("# guard: pid %d (%s); limits %d processes and %g GB; a sample every %g s; "
              "columns: time, processes, MB of physical footprint%s\n"
              % (root, "the harness, harness mode" if harness else "the app, app mode",
                 args.max_processes, args.max_gb, args.every,
                 "" if read else "; libproc could not be loaded, so rss is counted instead"))
    samples = most = most_bytes = most_kb = 0
    counts = {"readings": 0, "rss": 0, "gone": 0}
    reached, account = None, ""
    due = time.monotonic()
    while True:
        if samples:
            rows = table()
        if not living(rows, root, root_start):
            break
        members = tree(rows, root, me)
        held = measure(rows, members, read, counts)
        samples += 1
        most, most_bytes = max(most, len(members)), max(most_bytes, held)
        most_kb = max(most_kb, sum(rows[p][1] for p in members))
        out.write("%.3f\t%d\t%d\n" % (time.time(), len(members), held >> 20))
        if len(members) > args.max_processes:
            reached = "processes, %d over the limit of %d" % (len(members), args.max_processes)
        elif held > limit:
            reached = "memory, %d MB over the limit of %g GB" % (held >> 20, args.max_gb)
        if reached:
            seen_at = time.monotonic()
            out.write("stop: %s\n" % reached)
            account = stop(args, out, rows, root, harness, me, members, seen_at)
            break
        if STATE["ending"]:
            break
        due += args.every
        while time.monotonic() < due and not STATE["ending"]:
            time.sleep(min(0.05, max(0.0, due - time.monotonic())))
        if time.monotonic() > due + args.every:
            due = time.monotonic()
    line = ("summary: %d samples; at most %d processes and %d MB; memory as physical footprint: "
            "%d readings, %d of them by rss, %d gone before they were read; rss at most %d MB; "
            "limit reached: %s") % (
        samples, most, most_bytes >> 20, counts["readings"], counts["rss"], counts["gone"], most_kb // 1024,
        reached or "no")
    if account:
        line += "; %s" % account
    if STATE["ending"]:
        line += "; %s came" % STATE["ending"]
    out.write(line + "\n")
    return STOPPED if reached else 0


def main(argv):
    for number in (signal.SIGTERM, signal.SIGHUP, signal.SIGINT):
        signal.signal(number, on_signal)
    parser = Parser(prog="guard.py", add_help=False)
    parser.add_argument("--pid", type=int, required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--max-processes", type=int, default=60)
    parser.add_argument("--max-gb", type=float, default=3.0)
    parser.add_argument("--grace", type=float, default=5.0)
    parser.add_argument("--every", type=float, default=1.0)
    parser.add_argument("--app-name", default="ass")
    out = None
    try:
        args = parser.parse_args(argv)
        if args.max_processes < 1 or not 0 < args.max_gb < 1024 or not 0 < args.every <= 10 \
                or not 0 <= args.grace <= 60 or not args.app_name:
            raise Refused("arguments: a limit, the interval or the grace is out of range")
        out = open(args.out, "a", buffering=1)
        return run(args, out)
    except Refused as why:
        if out is None and "--out" in argv[:-1]:
            try:
                out = open(argv[argv.index("--out") + 1], "a", buffering=1)
            except OSError:
                out = None
        (out or sys.stderr).write("refused: %s\nsummary: 0 samples; refused\n" % why)
        return REFUSED
    except Exception as error:  # noqa: BLE001 - any failure of the guard is reported, never a pass
        (out or sys.stderr).write("summary: the guard failed: %s: %s\n" % (type(error).__name__, error))
        return BROKEN


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
