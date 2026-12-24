"""Follow Wiki pages the way a reader would, and stop where one goes wrong.

    py -3 wiki/trypage.py PAGE.md [PAGE.md ...] --in C:\\recomp\\xboxrecomp

Runs the pages' commands in order, in one folder after the other just as they
are written, and compares what they print with what the page promises. Windows
only: the pages are written for Windows.

How a page is read:

  ```powershell          each line is typed into PowerShell. A line that fails
                         stops the test.
  ```text                every line here must have been printed by the commands
                         since the last such block, or be in the log that a
                         script opened in Notepad. "..." stands for anything.
  <!-- file: PATH -->    the code block below is saved as PATH.
  <!-- edit: PATH -->    the lines below replace the ones they match in PATH
                         (#define NAME ..., project(...)).
  <!-- edit: PATH, the line "OLD" -->      they replace that one line.
  <!-- insert: PATH, below "LINE" -->      they go under that line.
  <!-- append: PATH -->  they go at the end of the file.
  <!-- run: PATH -->     the script PATH is started, like with a double-click.
  <!-- see: TEXT -->     TEXT must have been printed, like in a text block.
  <!-- again: PATH -->   if the text block below doesn't match, the script PATH is
                         started once more, up to five times. For a page that says
                         "is this missing? Try again".
  <!-- skip: WHY -->     the block below isn't tried.
  <!-- swap: A => B -->  in the commands below, B is used where the page says A
                         (the page's example path => the test's own file).
                         --swap "A => B" does the same for every page.

Notepad would wait for a person, so a stand-in prints the file instead. A game
that play.cmd started and that never ends gets closed after two minutes. Blocks
inside <details> are skipped: they are the other way to do the same thing.
"""

import argparse
import os
import re
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

FENCE = re.compile(r"^(\s*)```(\w*)\s*$")
MARK = re.compile(r"^\s*<!--\s*(file|edit|insert|append|run|see|again|skip|swap)(?::\s*(.*?))?\s*-->\s*$")
WHERE = re.compile(r'^(.*?)(?:, (?:the line|below) "(.*)")?$')


def blocks(text):
    """Yield (line number, language, code, marks) for each fenced block, and
    (line number, "run" or "see", text, marks) for those two markers."""
    text = re.sub(r"<details>.*?</details>", lambda m: "\n" * m.group(0).count("\n"),
                  text, flags=re.S)
    marks, block = {}, None
    for number, line in enumerate(text.splitlines(), 1):
        fence = FENCE.match(line)
        if block is not None:
            if fence and not fence.group(2):
                indent = len(block["indent"])
                yield (block["at"], block["lang"],
                       "\n".join(row[indent:] for row in block["rows"]), marks)
                marks, block = {}, None
            else:
                block["rows"].append(line)
            continue
        mark = MARK.match(line)
        if fence:
            block = {"at": number, "lang": fence.group(2), "indent": fence.group(1), "rows": []}
        elif mark and mark.group(1) in ("run", "see"):
            yield number, mark.group(1), mark.group(2), marks
            marks = {}
        elif mark:
            marks.setdefault(mark.group(1), []).append(mark.group(2) or "")
        elif line.strip():
            marks = {}


def squash(text):
    return " ".join(text.split())


class Reader:
    """Someone at a PC: one terminal that remembers its folder."""

    def __init__(self, folder):
        self.folder = Path(folder)
        self.folder.mkdir(parents=True, exist_ok=True)
        self.printed = ""
        self.tools = Path(tempfile.mkdtemp(prefix="trypage-"))
        (self.tools / "notepad.cmd").write_text("@if exist %1 type %1\r\n")
        self.env = dict(os.environ, PATH="%s;%s" % (self.tools, os.environ["PATH"]))

    def type_in(self, commands):
        """Type each line into Windows PowerShell. Returns True if all worked."""
        script = ["$ErrorActionPreference = 'Continue'", "$ProgressPreference = 'SilentlyContinue'"]
        for line in commands.splitlines():
            if line.strip():
                script += ["Write-Host ('PS> ' + @'\n%s\n'@)" % line, line,
                           "if (-not $?) { Write-Host 'That command failed.'; exit 1 }"]
        script.append("(Get-Location).Path | Out-File -Encoding utf8 '%s'" % (self.tools / "cwd"))
        path = self.tools / "typed.ps1"
        path.write_text("\n".join(script), encoding="utf-8-sig")
        ok = self.start(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(path)])
        if ok:
            self.folder = Path((self.tools / "cwd").read_text(encoding="utf-8-sig").strip())
        return ok

    def double_click(self, script):
        path = (self.folder / script).resolve()
        print("(double-click %s)" % path, flush=True)
        return self.start(["cmd", "/d", "/c", str(path)], folder=path.parent,
                          close_after=120 if path.name == "play.cmd" else None)

    def start(self, command, folder=None, close_after=None):
        def close():
            print("    (still running after %d seconds, so it gets closed)" % close_after, flush=True)
            closed.append(True)
            subprocess.run(["taskkill", "/PID", str(run.pid), "/T", "/F"], capture_output=True)

        closed = []
        run = subprocess.Popen(command, cwd=folder or self.folder, env=self.env,
                               stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True, errors="replace")
        timer = threading.Timer(close_after or 0, close)
        if close_after:
            timer.start()
        for line in run.stdout:
            print("    " + line.rstrip(), flush=True)
            self.printed += line
        done = run.wait() == 0
        timer.cancel()
        return done or bool(closed)

    def save(self, path, code):
        path = self.folder / path
        path.write_text(code + "\n", encoding="utf-8")
        print("(save %s)" % path.resolve())
        return True

    def edit(self, how, target, code):
        """how: edit, insert or append. target: the path, and maybe a line."""
        path, line = WHERE.match(target).groups()
        path = self.folder / path
        lines = path.read_text(encoding="utf-8").splitlines()
        new = code.splitlines()
        if how == "append":
            lines += new
        elif line:
            at = self.find_line(path, lines, line)
            if at is None:
                return False
            lines[at:at + 1] = new if how == "edit" else [lines[at]] + new
        else:
            for row in new:
                key = re.match(r"#define\s+\w+|project\(", row)
                at = self.find_line(path, lines, key.group(0) if key else row)
                if at is None:
                    return False
                lines[at] = row
        path.write_text("\n".join(lines) + "\n", encoding="utf-8")
        print("(%s %s)" % (how, path.resolve()))
        return True

    def find_line(self, path, lines, start):
        hits = [i for i, row in enumerate(lines) if squash(row).startswith(squash(start))]
        if len(hits) == 1:
            return hits[0]
        print("    %d lines in %s start with %r, expected 1" % (len(hits), path, start))
        return None

    def saw(self, promised):
        """Was every promised line printed? Spaces don't have to match."""
        printed = [squash(row) for row in self.printed.splitlines()]
        missing = []
        for row in filter(str.strip, promised.splitlines()):
            pattern = re.compile(".*?".join(map(re.escape, squash(row).split("..."))))
            if not any(pattern.search(line) for line in printed):
                missing.append(row)
        for row in missing:
            print("    the page promises this line, but it wasn't printed: %s" % row.strip())
        self.printed = ""
        return not missing


def follow(page, reader, more_swaps):
    """Do what one page says. Returns True if all of it worked."""
    swaps = []
    for number, kind, body, marks in blocks(Path(page).read_text(encoding="utf-8")):
        swaps += marks.get("swap", [])
        for swap in swaps + more_swaps:
            body = body.replace(*(part.strip() for part in swap.split("=>")))
        if "skip" in marks:
            continue
        print("\n%s:%d" % (Path(page).name, number), flush=True)
        how = next((m for m in ("file", "edit", "insert", "append") if m in marks), None)
        if how == "file":
            ok = reader.save(marks[how][0], body)
        elif how:
            ok = reader.edit(how, marks[how][0], body)
        elif kind == "run":
            ok = reader.double_click(body)
        elif kind == "powershell":
            ok = reader.type_in(body)
        elif kind in ("text", "see"):
            ok = reader.saw(body)
            for script in marks.get("again", []) * 5:
                ok = ok or reader.double_click(script) and reader.saw(body)
            if ok:
                print("    as promised")
        else:
            ok = True
        if not ok:
            print("\nFAILED at %s, line %d" % (page, number))
            return False
    print("\nOK: %s works as written" % page)
    return True


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("pages", nargs="+", metavar="PAGE.md")
    ap.add_argument("--in", dest="folder", required=True, help="the folder to start in")
    ap.add_argument("--swap", action="append", default=[], metavar='"A => B"', help="use B where a page says A")
    args = ap.parse_args()
    if os.name != "nt":
        sys.exit("This follows the Windows steps, so it only runs on Windows.")
    reader = Reader(args.folder)
    return 0 if all(follow(page, reader, args.swap) for page in args.pages) else 1


if __name__ == "__main__":
    sys.exit(main())
