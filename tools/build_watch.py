"""Build a game project; build a chunk that stalls the optimiser at /Od instead.

In most titles one generated chunk holds the MSVC optimiser for hours while
the other hundred build in minutes (Marvel Nemesis: 2.5 h for one file), and
nothing in the chunk's source says which one it will be. This runs the build,
watches the object files, and when one has been in progress longer than
--stall minutes it stops the build, writes that chunk's name into the
project's slow_chunks.txt (which templates/new-game/CMakeLists.txt reads and
builds at /Od), configures again, and builds again. A chunk is only ever added, never removed:
delete its line to try it optimised again.

    py -3 -m tools.build_watch                 # from the game project
    py -3 -m tools.build_watch ../my-game --stall 15

MSVC writes an empty .obj when it starts a file and fills it at the end, so an
empty .obj older than --stall is the chunk still being optimised.
"""

from __future__ import annotations

import argparse
import glob
import os
import subprocess
import sys
import time


def stalled(build_dir, since, stall_secs, now=None):
    """Names of generated chunks whose .obj is still empty after stall_secs."""
    now = time.time() if now is None else now
    out = []
    for obj in glob.glob(os.path.join(build_dir, "**", "recomp_*.obj"), recursive=True):
        try:
            st = os.stat(obj)
        except OSError:
            continue
        if st.st_size == 0 and since <= st.st_mtime <= now - stall_secs:
            out.append(os.path.splitext(os.path.basename(obj))[0] + ".c")
    return sorted(set(out))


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
                fh.write("# Chunks built at /Od (tools.build_watch). One per line.\n")
            for c in new:
                # own comment line: CMakeLists.txt reads each line whole
                fh.write("# stalled the optimiser %s\n%s\n" % (time.strftime("%Y-%m-%d"), c))
    return new


def kill_tree(proc):
    if os.name == "nt":
        subprocess.run(["taskkill", "/T", "/F", "/PID", str(proc.pid)],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    else:
        proc.kill()
    proc.wait()


def build_once(project, build, config, stall_secs, log):
    cmd = ["cmake", "--build", build, "--config", config, "--parallel"]
    if glob.glob(os.path.join(project, build, "*.sln")) or \
            glob.glob(os.path.join(project, build, "*.slnx")):
        cmd += ["--", "/nodeReuse:false"]   # no MSBuild node outliving a stop
    since = time.time() - 1
    proc = subprocess.Popen(cmd, cwd=project, stdout=log, stderr=subprocess.STDOUT)
    while proc.poll() is None:
        time.sleep(10)
        slow = stalled(os.path.join(project, build), since, stall_secs)
        if slow:
            kill_tree(proc)
            for c in slow:   # the stopped compile left its empty .obj behind
                for obj in glob.glob(os.path.join(project, build, "**",
                                                  c[:-2] + ".obj"), recursive=True):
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
                    help="minutes one chunk may take before it is built at /Od (10)")
    ap.add_argument("--rounds", type=int, default=6, help="give up after this many stops (6)")
    ap.add_argument("--log", default="build_watch.log", help="build output, in the project")
    args = ap.parse_args(argv)

    project = os.path.abspath(args.project)
    slow_txt = os.path.join(project, "slow_chunks.txt")
    t0 = time.time()
    with open(os.path.join(project, args.log), "w", encoding="utf-8", errors="replace") as log:
        for round_ in range(args.rounds + 1):
            code, slow = build_once(project, args.build, args.config, args.stall * 60, log)
            if code is not None:
                print("build %s in %d min (log: %s)" % ("passed" if code == 0 else
                      "FAILED, exit %d" % code, (time.time() - t0) // 60, args.log))
                return code
            new = add_slow(slow_txt, slow)
            # CMake only watches slow_chunks.txt once it existed at configure
            # time, so a new list would be ignored by the next build: configure.
            subprocess.run(["cmake", "-S", project, "-B", os.path.join(project, args.build)],
                           stdout=log, stderr=subprocess.STDOUT)
            print("stalled over %g min: %s -> slow_chunks.txt%s; building again"
                  % (args.stall, ", ".join(slow), "" if new else " (already listed!)"))
            if not new:
                print("  a listed chunk still stalls: is slow_chunks.txt read by "
                      "CMakeLists.txt? (templates/new-game has the block)")
                return 1
    print("gave up after %d stops" % args.rounds)
    return 1


if __name__ == "__main__":
    sys.exit(main())
