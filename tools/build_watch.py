"""Build a game project; build a chunk that stalls the optimiser without it.

In most titles one generated chunk holds the MSVC optimiser for hours while
the other hundred build in minutes (2.5 h for one file on one title), and
nothing in the chunk's source says which one it will be. This runs the build,
watches the chunks being compiled, and when one has been in progress longer
than --stall minutes it stops the build, writes that chunk's name into the
project's slow_chunks.txt (which templates/new-game/CMakeLists.txt reads and
builds at /Od, or -O0 with GCC and Clang), configures again, and builds again.
A chunk is only ever added, never removed: delete its line to try it optimised
again.

    py -3 -m tools.build_watch ../my-game --stall 15   # from the toolkit folder
    py -3 xboxrecomp/tools/build_watch.py              # from the game project

(python3 instead of py -3 on Linux and macOS.)

MSVC writes an empty .obj when it starts a file and fills it at the end, so on
Windows an empty .obj older than --stall is the chunk still being optimised.
On Linux and macOS ps says how long each compiler has been on its chunk.

Some chunks do not take long, they take memory: one compiler grew past 10 GB
in two minutes and starved the whole PC. So a compiler holding more than
--max-gb also stops the build. Its chunk goes to /Od; Windows does not say
which chunk that is, so there every chunk still in progress does. On Linux and
macOS the number of compilers at once is also held to what the memory takes
(--jobs), because make on its own starts one for every file in the project.
"""

from __future__ import annotations

import argparse
import glob
import os
import re
import signal
import subprocess
import sys
import time


def stalled(build_dir, since, stall_secs, now=None):
    """Names of generated chunks whose .obj is still empty after stall_secs."""
    now = time.time() if now is None else now
    out = []
    for obj in glob.glob(os.path.join(glob.escape(build_dir), "**", "recomp_*.obj"), recursive=True):
        try:
            st = os.stat(obj)
        except OSError:
            continue
        if st.st_size == 0 and since <= st.st_mtime <= now - stall_secs:
            # recomp_0053.obj from MSBuild, recomp_0053.c.obj from Ninja
            out.append(os.path.basename(obj).split(".")[0] + ".c")
    return sorted(set(out))


def compiler_gb():
    """Largest working set of any cl.exe now running, in GB (0 off Windows)."""
    if os.name != "nt":
        return 0.0
    try:
        out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq cl.exe", "/FO", "CSV", "/NH"],
                             capture_output=True, text=True, timeout=30).stdout
    except (OSError, subprocess.SubprocessError):
        return 0.0
    return max([kb_field(l) for l in out.splitlines()] or [0]) / (1024.0 * 1024.0)


def kb_field(line):
    """'"cl.exe","123","Console","1","8,620,412 K"' -> 8620412 (kB); 0 if not a row."""
    parts = line.strip().split('","')
    if len(parts) < 5:
        return 0
    digits = "".join(ch for ch in parts[-1] if ch.isdigit())
    return int(digits) if digits else 0


_PS_ROW = re.compile(r"\s*(?:(\d+)-)?(?:(\d+):)?(\d+):(\d+)\s+(\d+)\s+(.*)")


def compiling(gen, ps_text=None):
    """Linux and macOS: {chunk: (seconds, GB)} for every generated chunk of
    the folder gen that a compiler is on now, from ps."""
    if ps_text is None:
        try:
            ps_text = subprocess.run(["ps", "-A", "-ww", "-o", "etime=,rss=,args="],
                                     capture_output=True, text=True, errors="replace",
                                     timeout=30).stdout
        except (OSError, subprocess.SubprocessError):
            return {}       # no ps here: the build runs unwatched
    folders = "|".join(re.escape(f) for f in {gen, os.path.realpath(gen)})  # /tmp is a link on macOS
    chunk = re.compile("(?:%s)" % folders + r"/(recomp_\w+\.c)(?=\s|$)")
    out = {}
    for line in ps_text.splitlines():
        row = _PS_ROW.match(line)     # etime is [[dd-]hh:]mm:ss
        name = chunk.search(row.group(6)) if row else None
        if name:
            d, h, m, s, kb = (int(g or 0) for g in row.groups()[:5])
            secs, gb = out.get(name.group(1), (0, 0.0))
            # the compiler driver and the compiler proper both name the chunk
            out[name.group(1)] = (max(secs, ((d * 24 + h) * 60 + m) * 60 + s),
                                  max(gb, kb / (1024.0 * 1024.0)))
    return out


def job_count(gen, cpus=None, ram=None):
    """Compilers to run at once on Linux and macOS: one per CPU, fewer when
    the largest chunk would then not fit in three quarters of the memory."""
    cpus = cpus or os.cpu_count() or 1
    ram = ram or os.sysconf("SC_PAGE_SIZE") * os.sysconf("SC_PHYS_PAGES")
    largest = max([os.path.getsize(p) for p in glob.glob(os.path.join(glob.escape(gen), "*.c"))] or [0])
    # ponytail: 140 bytes per byte of C, measured once with GCC 13 at -O3
    return max(1, min(cpus, int(ram * 0.75 / (140 * largest + 100e6))))


def add_slow(path, chunks):
    """Append chunks not already listed in slow_chunks.txt; return the new ones."""
    have = set()
    if os.path.exists(path):
        with open(path, encoding="utf-8") as fh:
            have = {l.split("#")[0].strip() for l in fh} - {""}
    new = [c for c in chunks if c not in have]
    if new:
        head = not os.path.exists(path)
        with open(path, "a", encoding="utf-8", newline="\n") as fh:
            if head:
                fh.write("# Chunks built without optimisation (tools.build_watch)."
                         " One per line.\n")
            for c in new:
                # own comment line: CMakeLists.txt reads each line whole
                fh.write("# stalled the optimiser %s\n%s\n" % (time.strftime("%Y-%m-%d"), c))
    return new


def kill_tree(proc):
    if os.name == "nt":
        subprocess.run(["taskkill", "/T", "/F", "/PID", str(proc.pid)],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    else:       # the whole group: stopping cmake alone leaves its compilers running
        try:
            for sig in (signal.SIGTERM, signal.SIGKILL):    # on TERM, make drops half-written objects
                os.killpg(proc.pid, sig)
                for _ in range(100):
                    proc.poll()
                    time.sleep(0.1)
                    os.killpg(proc.pid, 0)      # an error once nobody is left
        except OSError:
            pass
    proc.wait()


def slow_now(project, build, since, stall_secs, max_gb):
    """The chunks this build should stop for: over the time or the memory."""
    if os.name != "nt":
        busy = compiling(os.path.join(project, "src", "recomp", "gen"))
        return sorted(c for c, (secs, gb) in busy.items()
                      if secs > stall_secs or (max_gb and gb > max_gb))
    slow = stalled(os.path.join(project, build), since, stall_secs)
    if not slow and max_gb and compiler_gb() > max_gb:
        # which compiler is which chunk is not visible from here: every
        # chunk in progress goes to /Od (a few more than needed at worst)
        slow = stalled(os.path.join(project, build), since, 0)
    return slow


def build_once(project, build, config, stall_secs, log, max_gb=0, jobs=0):
    cmd = ["cmake", "--build", build, "--config", config, "--parallel"]
    if jobs:
        cmd.append(str(jobs))
    folder = glob.escape(os.path.join(project, build))
    if glob.glob(os.path.join(folder, "*.sln")) or glob.glob(os.path.join(folder, "*.slnx")):
        cmd += ["--", "/nodeReuse:false"]   # no MSBuild node outliving a stop
    since = time.time() - 1
    proc = subprocess.Popen(cmd, cwd=project, stdout=log, stderr=subprocess.STDOUT,
                            start_new_session=os.name != "nt")   # a group to stop
    while proc.poll() is None:
        try:
            try:
                proc.wait(10)
            except subprocess.TimeoutExpired:
                pass
            slow = slow_now(project, build, since, stall_secs, max_gb)
        except KeyboardInterrupt:       # Ctrl-C does not reach the build's own group
            kill_tree(proc)
            raise
        if slow and proc.poll() is None:
            kill_tree(proc)
            for c in slow:   # the stopped compile left its empty .obj behind
                for name in (c[:-2] + ".obj", c + ".obj"):
                    for obj in glob.glob(os.path.join(folder, "**", name),
                                         recursive=True):
                        if os.path.getsize(obj) == 0:
                            os.remove(obj)
            return None, slow
    return proc.returncode, []


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("project", nargs="?", default=".", help="game project folder (.)")
    ap.add_argument("--build", default="build", help="build folder, relative to it (build)")
    ap.add_argument("--config", default="Release")
    ap.add_argument("--stall", type=float, default=10,
                    help="minutes one chunk may take before it is built without"
                         " optimisation (10)")
    ap.add_argument("--max-gb", type=float, default=6,
                    help="a compiler holding more memory than this stops the build too (6; 0 = off)")
    ap.add_argument("--jobs", type=int, default=0,
                    help="compilers at once (0: on Windows MSBuild decides, else one per"
                         " CPU, or fewer when memory is short)")
    ap.add_argument("--rounds", type=int, default=6, help="give up after this many stops (6)")
    ap.add_argument("--log", default="build_watch.log", help="build output, in the project")
    args = ap.parse_args(argv)

    project = os.path.abspath(args.project)
    slow_txt = os.path.join(project, "slow_chunks.txt")
    jobs = args.jobs
    if not jobs and os.name != "nt":
        jobs = job_count(os.path.join(project, "src", "recomp", "gen"))
    t0 = time.time()
    retried = set()   # listed chunks that stalled once: a configure may not have seen them yet
    with open(os.path.join(project, args.log), "w", encoding="utf-8", errors="replace") as log:
        for round_ in range(args.rounds + 1):
            code, slow = build_once(project, args.build, args.config, args.stall * 60, log,
                                    args.max_gb, jobs)
            if code is not None:
                print("build %s in %d min (log: %s)" % ("passed" if code == 0 else
                      "FAILED, exit %d" % code, (time.time() - t0) // 60, args.log))
                return code
            new = add_slow(slow_txt, slow)
            # CMake only watches slow_chunks.txt once it existed at configure
            # time, so a new list would be ignored by the next build: configure.
            subprocess.run(["cmake", "-S", project, "-B", os.path.join(project, args.build)],
                           stdout=log, stderr=subprocess.STDOUT)
            print("stalled (over %g min or %g GB): %s -> slow_chunks.txt%s; building again"
                  % (args.stall, args.max_gb, ", ".join(slow),
                     "" if new else " (already listed!)"))
            if not new:
                # Listed by hand after the last configure, the chunk was still
                # built optimised: the configure above fixes that, so try once
                # more. Stalling again after it means the list is not applied.
                if set(slow) & retried:
                    print("  a listed chunk still stalls: is slow_chunks.txt read by "
                          "CMakeLists.txt? (templates/new-game has the block)")
                    return 1
                retried |= set(slow)
    print("gave up after %d stops" % args.rounds)
    return 1


if __name__ == "__main__":
    sys.exit(main())
