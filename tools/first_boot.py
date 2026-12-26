"""From a fresh game project to the furthest boot the switches reach, unattended.

A first boot takes the same loop on every title: lift, build, find the
runtime switches it needs, and feed the functions the run found missing back
into the lifter. Each step has its own tool; this runs them in order:

  1. disasm (with the project's config/seed_functions.json), func_id,
     abi_analysis and recomp into the project's src/recomp/gen, all but the
     functions the project's src/recomp_manual.c has; with RECOMP_GUEST_LOCK=1
     on in recomp.env, recomp lifts with --back-edge-yield (lift_args)
  2. cmake configure, then tools.build_watch (a stalled chunk is built without
     optimisation)
  3. tools.env_probe --lock from the project folder (keeps the switches that
     get the title further and writes them into recomp.env)
  4. tools.seed_from_log over every probe run's log: an indirect-call target
     or thread start routine the lifter never found ("[ICALL] Failed to resolve
     VA ...") becomes a seed. Thread start routines are the usual case: they are
     only ever passed as an argument, so static analysis does not see them, the
     thread dies at birth, and the title waits for its work forever.

When step 4 adds a seed the loop runs again (--rounds, default 4). A probe
that fails stops the loop with an error: one that dies at once (Windows has
refused to start a process with 0xC0000142, DLL init failed, after a session
restart) is tried once more first. Run it from
the toolkit checkout (where tools/ lives), after tools.new_game (python3
instead of py -3 on Linux and macOS):

    py -3 -m tools.new_game ../my-game --xbe game_files/default.xbe
    py -3 -m tools.first_boot ../my-game --game-dir "D:/games/My Game"

--game-dir is the folder holding the title's files (default.xbe and the rest),
passed to the game as RECOMP_GAME_DIR. Each round's probe output and logs stay
in the project (first_boot/round<N>/) until the next run. The analysis tools
write to the toolkit's own tools/*/output folders, so run one title at a time.
"""

from __future__ import annotations

import argparse
import glob
import os
import re
import shutil
import subprocess
import sys
import time

# What tools.recomp --split writes, and removes again when it has no use for it.
_LIFTER_FILE = re.compile(r"recomp_(\d{4}|dispatch|stubs_unresolved)\.c")
_SEED_LINES = re.compile(r"Failed to resolve VA|PsCreateSystemThreadEx")
_NEW_SEEDS = re.compile(r"seeds: \d+ \(\+(\d+)\)")


def default_xbe(folder):
    """The title's default.xbe in folder. Extractors write Default.xbe and
    DEFAULT.XBE too, which Linux keeps apart."""
    for name in sorted(os.listdir(folder)) if os.path.isdir(folder) else []:
        if name.lower() == "default.xbe":
            return os.path.join(folder, name)
    return os.path.join(folder, "default.xbe")


def built_program(build):
    """The game program in a build folder, or None: the one named after the CMake
    project (Linux and macOS add no ending), else the .exe built last. A project
    that got another name still has the .exe with the old one."""
    names = []
    cache = os.path.join(build, "CMakeCache.txt")
    if os.path.isfile(cache):
        with open(cache, encoding="utf-8", errors="replace") as fh:
            for name in re.findall(r"^CMAKE_PROJECT_NAME:\w+=(.+)$", fh.read(), re.M):
                names += [glob.escape(name) + ".exe", glob.escape(name)]
    for name in names + ["*.exe"]:
        for folder in (os.path.join(build, "Release"), build):
            found = [p for p in glob.glob(os.path.join(glob.escape(folder), name)) if os.path.isfile(p)]
            if found:
                return max(found, key=os.path.getmtime)
    return None


def sdk_option(proj, sdk):
    """The cmake option that builds the project with this SDK. A path given with -D
    stays in the build folder. So none is given for the SDK the project finds by
    itself (its CMakeLists.txt): that one would be built on, by a cmake run by hand,
    after your fork came into the project."""
    for own in (os.path.join(proj, "xboxrecomp"), os.path.join(os.path.dirname(proj), "xboxrecomp")):
        if os.path.isfile(os.path.join(own, "CMakeLists.txt")):
            if os.path.samefile(own, sdk):
                return "-UXBOXRECOMP_DIR"       # takes one from an earlier run out, too
            break
    return "-DXBOXRECOMP_DIR=" + sdk.replace("\\", "/")


def seed_input(log_dir):
    """The lines of every log in log_dir that tools.seed_from_log reads."""
    out = []
    for path in sorted(glob.glob(os.path.join(glob.escape(log_dir), "*.log"))):
        with open(path, encoding="utf-8", errors="replace") as fh:
            out += [ln.rstrip("\r\n") for ln in fh if _SEED_LINES.search(ln)]
    return out


def new_seeds(seed_output):
    """How many seeds tools.seed_from_log added, from its output (0 if none)."""
    found = _NEW_SEEDS.findall(seed_output)
    return int(found[-1]) if found else 0


_ENV_LINE = re.compile(r"^\s*([A-Za-z0-9_]+)\s*=\s*(\S.*?)\s*$")


def lift_args(env_path):
    """The lifter flags recomp.env asks for.

    RECOMP_GUEST_LOCK=1 (read as the runtime reads it: a value starting with
    1) lets one guest thread run at a time, and hands the CPU over at a kernel
    call or, in code lifted with --back-edge-yield, at a loop back edge. A
    loop that makes no kernel call -- a spin on a GPU register -- then keeps
    the CPU from every other guest thread until it ends: one title's music
    stream starved while its main thread spun in the D3D kickoff. So with the
    lock on, the lift adds the quantum check at every back edge; with it off
    the lift stays as it was."""
    if not env_path or not os.path.isfile(env_path):
        return []
    with open(env_path, encoding="utf-8", errors="replace") as fh:
        for line in fh:
            m = _ENV_LINE.match(line)      # a commented line does not match
            if m and m.group(1) == "RECOMP_GUEST_LOCK":
                return ["--back-edge-yield"] if m.group(2).startswith("1") else []
    return []


def probe_cmd(exe, secs, env_file, logs, xbe, final_secs=None):
    """The tools.env_probe arguments for one round. --final-secs goes through
    only when it was given, so the probe's own default stays the default."""
    cmd = ["tools.env_probe", exe, "--secs", str(secs), "--lock",
           "--env", env_file, "--logs", logs, "--xbe", xbe]
    if final_secs is not None:
        cmd += ["--final-secs", str(final_secs)]
    return cmd


_SUMMARY = ("plain run:", "Helped:", "No switch", "No new switch", "final run",
            "Helped past the stall:", "Faster:", "Kept:")


def probe_summary(lines):
    """The lines of env_probe's output that say what it found: the picks,
    the final run, what the late pass added past a late freeze, and what the
    speed pass added for frame rate."""
    return [ln.rstrip() for ln in lines if ln.startswith(_SUMMARY)]


def exit_text(code):
    """A process exit code as Windows shows it: an NTSTATUS such as
    3221225794 is 0xC0000142 (DLL init failed)."""
    return "0x%08X" % (code & 0xFFFFFFFF) if code < 0 or code > 255 else "%d" % code


def _call(cmd, log, cwd=None, env=None):
    """Run cmd with its output appended to log: (exit code, seconds)."""
    t = time.monotonic()
    with open(log, "a", encoding="utf-8") as fh:
        fh.write("\n$ %s\n" % " ".join('"%s"' % c if " " in c else c for c in cmd))
        fh.flush()
        code = subprocess.call(cmd, stdout=fh, stderr=subprocess.STDOUT, cwd=cwd, env=env)
    secs = time.monotonic() - t
    print("  %-14s exit %s  %4ds" % (os.path.basename(cmd[2] if cmd[1] == "-m" else cmd[0]),
                                     exit_text(code), secs))
    return code, secs


def _run(cmd, log, cwd=None, env=None):
    return _call(cmd, log, cwd, env)[0] == 0


# A probe that exits this soon never ran a game: worth one more try.
NO_START_SECS = 10


def run_probe(cmd, log, cwd, env):
    """Run tools.env_probe; True when it finished. One that fails within
    NO_START_SECS is started once more, NO_START_SECS later: it did not get
    as far as a game, and its round would otherwise end with no logs, read
    as "no unresolved call targets" -- a finished boot that never ran."""
    for attempt in (1, 2):
        code, secs = _call(cmd, log, cwd, env)
        if code == 0:
            return True
        if attempt == 1 and secs < NO_START_SECS:
            print("  env_probe exited %s after %ds without running the game: once more"
                  " in %ds" % (exit_text(code), secs, NO_START_SECS))
            time.sleep(NO_START_SECS)
            continue
        print("env_probe failed (exit %s): see %s" % (exit_text(code), log))
        return False
    return False


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("project", help="the game project tools.new_game made")
    ap.add_argument("--game-dir", required=True,
                    help="the title's files (default.xbe and its data): RECOMP_GAME_DIR")
    ap.add_argument("--xbe", help="the XBE to lift (default: <game-dir>/default.xbe)")
    ap.add_argument("--rounds", type=int, default=4, help="most lift-build-probe rounds (4)")
    ap.add_argument("--secs", type=float, default=30, help="seconds per probe run (30)")
    ap.add_argument("--final-secs", type=float, default=None,
                    help="length of env_probe's last run with every pick, passed"
                         " through (default: env_probe's own); a title that loads"
                         " for minutes needs 300")
    ap.add_argument("--stall", type=float, default=10,
                    help="minutes before build_watch builds a chunk without"
                         " optimisation (10)")
    args = ap.parse_args(argv)
    # Progress lines as they happen, also when the output goes to a file:
    # a run takes an hour, and a block-buffered log looks hung.
    sys.stdout.reconfigure(line_buffering=True, errors="backslashreplace")

    sdk = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    proj = os.path.abspath(args.project)
    xbe = os.path.abspath(args.xbe or default_xbe(args.game_dir))
    seeds = os.path.join(proj, "config", "seed_functions.json")
    analysis = os.path.join(proj, "first_boot", "default_analysis.json")
    gen = os.path.join(proj, "src", "recomp", "gen")
    manual = os.path.join(proj, "src", "recomp_manual.c")
    os.makedirs(os.path.dirname(seeds), exist_ok=True)
    os.makedirs(os.path.dirname(analysis), exist_ok=True)
    log = os.path.join(proj, "first_boot", "steps.log")
    py = [sys.executable, "-m"]
    # The logs are UTF-8. On Windows Python writes to a file in the PC's own code
    # page, and stops at a letter it does not have: a title in Japanese, say.
    env = dict(os.environ, PYTHONIOENCODING="utf-8:backslashreplace", PYTHONPATH=os.pathsep.join(
        filter(None, [sdk, os.environ.get("PYTHONPATH")])))

    if not _run(py + ["tools.xbe_parser", xbe, "--json", analysis], log, sdk, env):
        print("xbe_parser failed: see %s" % log)
        return 1
    for rnd in range(1, max(args.rounds, 1) + 1):
        print("round %d" % rnd)
        seed_arg = ["--seed-functions", seeds] if os.path.isfile(seeds) else []
        ok = (_run(py + ["tools.disasm", xbe, "--analysis-json", analysis] + seed_arg, log, sdk, env)
              and _run(py + ["tools.func_id", xbe], log, sdk, env)
              and _run(py + ["tools.abi_analysis", xbe], log, sdk, env))
        if ok:
            # A lift with other options, or an older one, left files the build
            # would pick up too. The lifter cleans up after itself, and leaves a
            # chunk that stayed the same alone: the build has nothing to do for it.
            for c in glob.glob(os.path.join(glob.escape(gen), "*.c")):
                if not _LIFTER_FILE.fullmatch(os.path.basename(c)):
                    os.remove(c)
            extra = lift_args(os.path.join(proj, "recomp.env"))
            if extra:
                print("  lifting with %s (recomp.env turns on RECOMP_GUEST_LOCK)"
                      % " ".join(extra))
            if os.path.isfile(manual):      # what is written by hand there is not generated too
                extra += ["--exclude-manual", manual]
            ok = _run(py + ["tools.recomp", xbe, "--all", "--split", "250",
                            "--split-functions", "1000", "--gen-dir", gen] + extra,
                      log, sdk, env)
        ok = ok and _run(["cmake", "-S", proj, "-B", os.path.join(proj, "build"),
                          sdk_option(proj, sdk)], log)
        ok = ok and _run(py + ["tools.build_watch", proj, "--stall", str(args.stall)], log, sdk, env)
        if not ok:
            print("a step failed: see %s" % log)
            return 1
        exe = built_program(os.path.join(proj, "build"))
        if not exe:
            print("the build made no program: see %s" % log)
            return 1
        rounds = os.path.join(proj, "first_boot", "round")
        if rnd == 1:        # those of the run before this one: the highest number is the newest
            for old in glob.glob(glob.escape(rounds) + "*"):
                shutil.rmtree(old, ignore_errors=True)
        out = rounds + "%d" % rnd
        os.makedirs(out, exist_ok=True)     # Windows keeps a folder with a picture that is open
        if not run_probe(py + probe_cmd(exe, args.secs, os.path.join(proj, "recomp.env"),
                                         os.path.join(out, "logs"), xbe, args.final_secs),
                         os.path.join(out, "probe.txt"), proj,
                         dict(env, RECOMP_GAME_DIR=os.path.abspath(args.game_dir))):
            return 1
        with open(os.path.join(out, "probe.txt"), encoding="utf-8", errors="replace") as fh:
            for ln in probe_summary(fh):
                print("  " + ln)
        lines = seed_input(os.path.join(out, "logs"))
        if not lines:
            print("no unresolved call targets: done")
            return 0
        feed = os.path.join(out, "seed_input.log")
        with open(feed, "w", encoding="utf-8") as fh:
            fh.write("\n".join(lines) + "\n")
        res = subprocess.run(py + ["tools.seed_from_log", feed, xbe,
                                   "--functions", os.path.join("tools", "disasm", "output", "functions.json"),
                                   "--seeds", seeds, "--analysis-json", analysis],
                             cwd=sdk, env=env, capture_output=True, encoding="utf-8", errors="replace")
        with open(log, "a", encoding="utf-8") as fh:
            fh.write(res.stdout + res.stderr)
        if res.returncode:
            print("seed_from_log failed: see %s" % log)
            return 1
        added = new_seeds(res.stdout)
        print("  seed_from_log: %d new seed(s)" % added)
        if not added:
            return 0
    print("still finding new functions after %d rounds: run again to go on" % args.rounds)
    return 0


if __name__ == "__main__":
    sys.exit(main())
