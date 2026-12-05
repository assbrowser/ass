#!/usr/bin/env python3
"""Offline test of scripts/install.sh: when it refuses because the app runs, and what it looks at
to tell.

It never touches the installed app and never starts ass. A copy of install.sh runs in a scratch
tree of its own, always with a FOLDER in the scratch folder as its destination, so it never
installs into target/release. The programs it has to find are stand-ins: a small program that
only sleeps, started from the stand-in destination, from a hard link to it in a folder named
like Chromium's clone of our app, from the scratch tree's target/ folder, and from a folder of
no interest. Every `stat` install.sh makes goes through a stand-in on PATH that writes the path
it was given to a list and then runs /usr/bin/stat, so the test shows which paths were looked at.
The process list is the system's (`ps -axo comm=`, read by install.sh only); this test prints no
line of it, and asks `ps` only about the pids it started.

    python3 -I -B scripts/install_test.py
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
RESULTS = []

SLEEPER_C = "#include <unistd.h>\nint main(void) { sleep(60); return 0; }\n"
STAT_SHIM = '#!/bin/sh\nfor last in "$@"; do :; done\nprintf \'%%s\\n\' "$last" >> "%s"\nexec /usr/bin/stat "$@"\n'


def check(name, ok, detail=""):
    RESULTS.append(bool(ok))
    print("%s  %s%s" % ("PASS" if ok else "FAIL", name, "" if ok else ": %s" % (detail,)))
    return ok


def write(path, text, mode=0o755):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)
    os.chmod(path, mode)
    return path


class Scratch:
    def __init__(self, top):
        self.top = top
        self.sleeper = os.path.join(top, "sleeper")
        source = write(os.path.join(top, "sleeper.c"), SLEEPER_C, 0o644)
        subprocess.run(["cc", "-O", "-o", self.sleeper, source], check=True)
        self.tree = os.path.join(top, "tree")
        self.install = os.path.join(self.tree, "scripts", "install.sh")
        os.makedirs(os.path.dirname(self.install))
        shutil.copy2(os.path.join(HERE, "install.sh"), self.install)
        self.place(os.path.join(self.tree, "target", "release", "app.noindex", "ass.app"), sign=True)
        self.folder = os.path.join(top, "dest")
        os.makedirs(self.folder)
        self.dest = os.path.join(self.folder, "ass.app")
        self.log = os.path.join(top, "stat.log")
        write(os.path.join(top, "shim", "stat"), STAT_SHIM % self.log)
        self.started = []

    def place(self, bundle, sign=False, binary="ass"):
        """A stand-in bundle at bundle, its main binary a copy of the sleeper."""
        main = os.path.join(bundle, "Contents", "MacOS", binary)
        os.makedirs(os.path.dirname(main), exist_ok=True)
        shutil.copy2(self.sleeper, main)
        if sign:
            plist = os.path.join(bundle, "Contents", "Info.plist")
            write(
                plist,
                '<?xml version="1.0" encoding="UTF-8"?>\n'
                '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" '
                '"http://www.apple.com/DTDs/PropertyList-1.0.dtd">\n'
                '<plist version="1.0"><dict>\n'
                '  <key>CFBundleExecutable</key><string>%s</string>\n'
                '  <key>CFBundleIdentifier</key><string>dev.ass.browser.test</string>\n'
                '  <key>LSFileQuarantineEnabled</key><true/>\n'
                '</dict></plist>\n' % binary,
                0o644,
            )
            subprocess.run(["/usr/bin/codesign", "--force", "--deep", "--sign", "-", bundle],
                           check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        return main

    def start(self, path):
        process = subprocess.Popen([path], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                                   stderr=subprocess.DEVNULL)
        self.started.append(process)
        until = time.time() + 5  # until it runs as that path, not as this test in the moment before exec
        while time.time() < until and comm(process.pid) != path:
            time.sleep(0.05)
        if comm(process.pid) != path:
            raise RuntimeError("a stand-in did not start as %s" % path)
        return process

    def stop_all(self):
        for process in self.started:
            if process.poll() is None:
                process.kill()
                process.wait()
        self.started = []

    def run(self, shims=()):
        """install.sh FOLDER, with the stat stand-in (and any other) first on PATH. Returns its
        exit code, its output, and the paths it stat'ed."""
        if os.path.exists(self.log):
            os.remove(self.log)
        path = os.pathsep.join(list(shims) + [os.path.join(self.top, "shim"), "/usr/bin", "/bin", "/usr/sbin", "/sbin"])
        out = subprocess.run(["/bin/sh", self.install, self.folder], capture_output=True, text=True, timeout=60,
                             env={"PATH": path, "HOME": self.top, "LC_ALL": "C"})
        looked = open(self.log).read().splitlines() if os.path.exists(self.log) else []
        return out.returncode, (out.stdout + out.stderr).strip(), looked

    def inode(self, path):
        st = os.stat(path)
        return st.st_dev, st.st_ino


def comm(pid):
    """What `ps -o comm=` says for one pid this test started."""
    return subprocess.run(["/bin/ps", "-o", "comm=", "-p", str(pid)], capture_output=True, text=True).stdout.strip()


def only_ours(lines):
    """install.sh prints only its own lines: no line of the process list."""
    return all(line.startswith(("install:", "installed:", "program:")) for line in lines.splitlines())


def shown(s, looked):
    return [p.replace(s.top, "<scratch>") for p in looked]


def main():
    top = tempfile.mkdtemp(prefix="install-test-", suffix=".noindex")
    s = unrelated = None
    try:
        s = Scratch(top)
        os.makedirs(os.path.join(top, "unrelated"))
        far = shutil.copy2(s.sleeper, os.path.join(top, "unrelated", "sleeper"))
        unrelated = s.start(far)
        s.started.remove(unrelated)  # it runs through every case
        main_bin = os.path.join(s.dest, "Contents", "MacOS", "ass")
        every = []

        # 1. Nothing of ours runs; one unrelated program does. The install goes through.
        code, said, looked = s.run()
        every += looked
        check("1: with only an unrelated program running and no app at the destination, it installs",
              code == 0 and "installed: " + s.dest in said, said)
        check("1: with no app at the destination, it stat'ed only the destination's main binary",
              set(looked) == {main_bin}, shown(s, looked))
        s.place(s.dest)  # a stand-in installed app of its own, so that a running copy can be compared
        code, said, looked = s.run()
        every += looked
        check("1: again, over the stand-in app at the destination, it installs", code == 0, said)
        check("1: the unrelated program's path was never stat'ed", far not in looked, shown(s, looked))
        print("      paths stat'ed in 1: %s" % shown(s, looked))
        check("1: every path it stat'ed is the destination's main binary, under the tree's target/ or a clone folder",
              all(p == main_bin or p.startswith(s.tree + "/target/") or "/dev.ass.browser.code_sign_clone/" in p
                  for p in looked), shown(s, looked))
        check("1: it printed only its own lines", only_ours(said), said)

        # 2. The stand-in runs from the destination: refused by the path's text.
        s.place(s.dest)
        before = s.inode(main_bin)
        p = s.start(main_bin)
        code, said, looked = s.run()
        every += looked
        check("2: a program running from the destination: refused, nothing changed",
              code == 1 and "ass is running from " + s.dest in said and s.inode(main_bin) == before, said)
        print("      ps -o comm= for the stand-in's pid: %s" % comm(p.pid).replace(top, "<scratch>"))
        check("2: it printed only its own lines", only_ours(said), said)
        s.stop_all()

        # 3. A hard link to the destination's main binary, in a folder named like Chromium's clone.
        clone = os.path.join(top, "X", "dev.ass.browser.code_sign_clone", "code_sign_clone.T1", "ass.app",
                             "Contents", "MacOS", "ass")
        os.makedirs(os.path.dirname(clone))
        os.link(main_bin, clone)
        before = s.inode(main_bin)
        p = s.start(clone)
        reported = comm(p.pid)
        code, said, looked = s.run()
        every += looked
        check("3: a hard link to the main binary running from a clone folder: refused, nothing changed",
              code == 1 and "ass is running from " + s.dest in said and s.inode(main_bin) == before, said)
        branch = ("by device and inode (its clone path was stat'ed)" if clone in looked else
                  "by the destination's path (the system named the process by it)" if reported.startswith(s.dest + "/")
                  else "by neither: not shown")
        print("      ps -o comm= for the clone's pid: %s; the refusal came %s"
              % (reported.replace(top, "<scratch>"), branch))
        check("3: the refusal came by device and inode, from the clone folder's path", clone in looked, branch)
        check("3: it printed only its own lines", only_ours(said), said)
        s.stop_all()
        os.remove(clone)

        # 4. Another program under the tree's target/: stat'ed, another inode, the install goes on.
        other = s.place(os.path.join(s.tree, "target", "debug", "app.noindex", "ass.app"))
        p = s.start(other)
        code, said, looked = s.run()
        every += looked
        check("4: another build under target/ running: compared, not the same file, it installs",
              code == 0 and other in looked, (said, shown(s, looked)))
        s.stop_all()

        # 5. A program under target/ that cannot be stat'ed: its folder is locked after it started.
        # So it cannot be compared, and nothing is installed. (A removed file is not used for this:
        # the system itself often ends a program whose file is removed right after its start,
        # with SIGKILL, in 7 of 30 trials on 2026-11-25. Nothing then runs, and install.sh
        # rightly installs.)
        locked = os.path.join(s.tree, "target", "locked")
        os.makedirs(locked)
        held = shutil.copy2(s.sleeper, os.path.join(locked, "sleeper"))
        p = s.start(held)
        os.chmod(locked, 0)
        try:
            before = s.inode(main_bin)
            code, said, looked = s.run()
            every += looked
            named = comm(p.pid)
        finally:
            os.chmod(locked, 0o755)
        check("5: the system names it by its path in the locked folder", named == held, named.replace(top, "<scratch>"))
        check("5: a candidate that cannot be compared: refused, said so, nothing changed",
              code == 1 and "could not be compared" in said and s.inode(main_bin) == before and held in looked,
              (said, shown(s, looked)))
        check("5: it printed only its own lines, and not that path", only_ours(said) and held not in said, said)
        s.stop_all()

        # 6. The process list cannot be read, or is empty.
        for label, body in (("ps fails", "#!/bin/sh\nexit 1\n"), ("ps prints nothing", "#!/bin/sh\nexit 0\n")):
            shim = os.path.join(top, "ps-" + label.replace(" ", "-"))
            write(os.path.join(shim, "ps"), body)
            before = s.inode(main_bin)
            code, said, looked = s.run(shims=[shim])
            every += looked
            check("6: %s: refused, said so, nothing changed" % label,
                  code == 1 and "process list could not be read" in said and s.inode(main_bin) == before, said)

        # 7. Legacy uppercase Ass.app at the destination: refused if running, renamed to lowercase ass.app otherwise.
        legacy_bundle = os.path.join(s.folder, "Ass.app")
        shutil.rmtree(s.dest, ignore_errors=True)
        shutil.rmtree(legacy_bundle, ignore_errors=True)
        legacy_bin = s.place(legacy_bundle, binary="Ass")
        p = s.start(legacy_bin)
        code, said, looked = s.run()
        every += looked
        check("7: legacy Ass.app running from destination: refused",
              code == 1 and "ass is running from " + s.dest in said, said)
        s.stop_all()
        code, said, looked = s.run()
        every += looked
        check("7: legacy Ass.app not running: replaced cleanly with lowercase ass.app",
              code == 0 and "ass.app" in os.listdir(s.folder) and "Ass.app" not in os.listdir(s.folder),
              (said, os.listdir(s.folder)))

        check("the unrelated program ran through every case and its path was never stat'ed in any",
              unrelated.poll() is None and far not in every, (unrelated.returncode, len(every)))
    finally:
        if s is not None:
            s.stop_all()
        if unrelated is not None and unrelated.poll() is None:
            unrelated.kill()
            unrelated.wait()
        shutil.rmtree(top, ignore_errors=True)
    print("%d of %d checks passed" % (sum(RESULTS), len(RESULTS)))
    return 0 if all(RESULTS) else 1


if __name__ == "__main__":
    sys.exit(main())
