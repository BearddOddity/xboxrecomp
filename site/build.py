"""Turn ../wiki/*.md into site/docs/ for MkDocs.

    python3 site/build.py && mkdocs build -f site/mkdocs.yml

The wiki folder stays the single source. This only rewrites wiki syntax
([[Page]], GitHub alerts, the level line) into what MkDocs reads, and
inlines the SVGs in site/svg/ where a page asks for them.
"""
import re
import shutil
from pathlib import Path

HERE = Path(__file__).parent
WIKI = HERE.parent / "wiki"
OUT = HERE / "docs"
SKIP = {"README.md", "_Sidebar.md", "_Footer.md", "Home.md"}  # Home: site has its own index.md
PAGES = {p.stem for p in WIKI.glob("*.md")} - {"README", "_Sidebar", "_Footer"}
ALERTS = {"NOTE": "note", "TIP": "tip", "IMPORTANT": "warning", "WARNING": "warning", "CAUTION": "danger"}
# SVG figure placed right after the level line of a page.
FIGURES = {"Road-to-the-Title-Screen": "stages.svg", "How-It-Works": "pipeline.svg"}


def target(name):
    name = name.strip().replace(" ", "-")
    return "index.md" if name == "Home" else name + ".md"


def svg(name):
    return f'<figure class="diagram" markdown="0">\n{(HERE / "svg" / name).read_text().strip()}\n</figure>\n'


def convert(stem, text):
    # [[Page Name]] -> [Page Name](Page-Name.md)
    text = re.sub(r"\[\[([^\]]+)\]\]", lambda m: f"[{m[1]}]({target(m[1])})", text)
    # ](Page#anchor) / ](Page) between wiki pages
    text = re.sub(r"\]\(([A-Za-z][\w-]*)(#[^)]*)?\)",
                  lambda m: f"]({target(m[1])}{m[2] or ''})" if m[1] in PAGES else m[0], text)

    out, lines, i = [], text.split("\n"), 0
    while i < len(lines):
        line = lines[i]
        alert = re.match(r"> \[!(\w+)\]\s*$", line)
        if alert:  # GitHub alert -> admonition
            kind = ALERTS.get(alert[1].upper(), "note")
            title = ' "Important"' if alert[1].upper() == "IMPORTANT" else ""
            out.append(f"!!! {kind}{title}\n")
            i += 1
            while i < len(lines) and lines[i].startswith(">"):
                out.append("    " + lines[i][1:].lstrip(" ") if lines[i][1:].strip() else "")
                i += 1
            out.append("")
            continue
        level = re.match(r"> \*\*Level:\*\* (.*)$", line)
        if level:  # level line -> small labelled facts, then the page's figure
            parts = [p.strip() for p in level[1].split(" · ")]
            chips = []
            for p in parts:
                m = re.match(r"\*\*(\w+):\*\* (.*)", p)
                if m:
                    chips.append(f'<span><b>{m[1]}</b> {m[2]}</span>')
                elif "Glossary" in p:
                    chips.append('<a href="../Glossary/">Glossary for new words</a>')
            out.append(f'<p class="page-meta"><span><b>Level</b> {parts[0]}</span>{"".join(chips)}</p>\n')
            if stem in FIGURES:
                out.append(svg(FIGURES[stem]))
            i += 1
            continue
        out.append(line)
        i += 1
    return "\n".join(out)


def main():
    shutil.rmtree(OUT, ignore_errors=True)
    shutil.copytree(HERE / "pages", OUT)
    for f in sorted(WIKI.glob("*.md")):
        if f.name not in SKIP:
            (OUT / f.name).write_text(convert(f.stem, f.read_text()))
    index = OUT / "index.md"
    index.write_text(index.read_text().replace("<!-- hero.svg -->", (HERE / "svg" / "hero.svg").read_text().strip()))
    print(f"wrote {len(list(OUT.glob('*.md')))} pages to {OUT}")


if __name__ == "__main__":
    main()
