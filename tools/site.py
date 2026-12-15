"""Render Markdown and the benchmark report into a GitHub Pages artifact."""

import os
import posixpath
import re
import shutil
import subprocess
import sys
from html.parser import HTMLParser
from pathlib import Path
from urllib.parse import urldefrag

import markdown
from pygments.lexers import get_lexer_by_name

ROOT = Path(__file__).resolve().parents[1]
os.chdir(ROOT)
OUT = Path("build/site")
REPO = "https://github.com/gen740/rexc"
PAGES = {
    "README.md": ("index.html", "Quick start"),
    "docs/api.md": ("api.html", "API"),
    "docs/implementation.md": ("implementation.html", "Engine"),
    "docs/testing.md": ("testing.html", "Testing"),
    "docs/benchmarks/assembly.md": ("benchmarks/assembly.html", "Assembly"),
    "docs/benchmarks/v0.1.0.html": ("benchmarks/v0.1.0.html", "v0.1.0"),
    "docs/benchmarks/full.html": ("benchmarks/full.html", "Full Rebar"),
    "docs/benchmarks/index.html": ("benchmarks/index.html", "Benchmarks"),
}


def url(source, dest, href):
    path, anchor = urldefrag(href)
    if path.startswith("https://") or not path:
        return href
    name = posixpath.normpath(posixpath.join(posixpath.dirname(source), path))
    if not Path(name).is_file():
        raise ValueError(f"{source} links to missing {name}")
    if name in PAGES or name.endswith(".csv"):
        target = PAGES[name][0] if name in PAGES else name.removeprefix("docs/")
        href = posixpath.relpath(target, posixpath.dirname(dest) or ".")
    else:
        href = f"{REPO}/blob/main/{name}"
    return href + ("#" + anchor if anchor else "")


class Links(HTMLParser):
    def __init__(self, html):
        super().__init__()
        self.ids = set()
        self.links = []
        self.feed(html)

    def handle_starttag(self, tag, attrs):
        attrs = dict(attrs)
        if "id" in attrs:
            self.ids.add(attrs["id"])
        if "href" in attrs:
            self.links.append(attrs["href"])


def render():
    (OUT / "benchmarks").mkdir(parents=True, exist_ok=True)
    for csv in Path("docs/benchmarks").glob("*.csv"):
        shutil.copyfile(csv, OUT / "benchmarks" / csv.name)
    css = Path("tools/theme.css").read_text() + Path("tools/site.css").read_text()
    history = subprocess.check_output(
        [sys.executable, "-B", "bench/comparison/report.py", "--history"], text=True
    )
    pages = {}
    for source, (dest, title) in PAGES.items():
        content = Path(source).read_text()
        if source.endswith(".md"):
            # Reject unknown fence labels instead of silently rendering plain text.
            for language in set(re.findall(r"^`{3}([\w+-]+)$", content, re.M)):
                get_lexer_by_name(language)
            content = markdown.markdown(
                content,
                extensions=["tables", "fenced_code", "codehilite", "toc"],
                extension_configs={"codehilite": {"guess_lang": False}},
            )
        if source == "docs/benchmarks/assembly.md":
            content += history
        content = re.sub(
            r'href="([^"]+)"', lambda m: f'href="{url(source, dest, m[1])}"', content
        )
        base = "../" if "/" in dest else ""
        guide = list(PAGES.values())[:4]

        def links(items):
            return "".join(
                f'<a href="{base}{target}"' + (' aria-current="page"' if target == dest else '')
                + f'>{label}</a>' for target, label in items
            )

        menu = links([("index.html", "Guide"), ("benchmarks/index.html", "Benchmarks"),
                      ("benchmarks/assembly.html", "Assembly")])
        nav = f'<div class="mast"><nav aria-label="Site"><a class="brand" href="{base}index.html">rexc</a>{menu}<a href="{REPO}">GitHub ↗</a></nav></div>'
        if source.endswith(".md"):
            subnav = f'<nav class="guide" aria-label="Guide">{links(guide)}</nav>' if (dest, title) in guide else ""
            content = f"""<!doctype html>
<html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>{title} · rexc</title><style>{css}</style>
{nav}
<main>{subnav}{content}<footer><a href="{REPO}/blob/main/{source}">View source on GitHub</a></footer></main></html>"""
        else:
            content = re.sub(r'<div class="mast">.*?</div>', lambda _: nav, content, count=1)
        (OUT / dest).write_text(content)
        pages[dest] = Links(content)
    for dest, page in pages.items():
        for href in page.links:
            if href.startswith("https://"):
                continue
            path, anchor = urldefrag(href)
            name = (
                posixpath.normpath(posixpath.join(posixpath.dirname(dest), path))
                if path
                else dest
            )
            if not (OUT / name).is_file() or (anchor and anchor not in pages[name].ids):
                raise ValueError(f"Broken link from {dest} to {href}")
    print(
        f"Checked {len(pages)} pages and {sum(len(p.links) for p in pages.values())} links"
    )


def check_examples():
    for source in ("README.md", "docs/api.md"):
        for i, code in enumerate(
            re.findall(
                r"^\x60{3}cpp\n(.*?)^\x60{3}", Path(source).read_text(), re.M | re.S
            )
        ):
            dest = Path("build") / f"{Path(source).stem}-{i}"
            subprocess.run(
                [
                    os.getenv("CXX", "c++"),
                    "-std=c++20",
                    "-Iinclude",
                    "-x",
                    "c++",
                    "-",
                    "-o",
                    dest,
                ],
                input=code,
                text=True,
                check=True,
            )
            subprocess.run([dest, "[a-z]+", "one two"], check=True)


if __name__ == "__main__":
    render()
    check_examples()
