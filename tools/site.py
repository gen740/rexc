"""Render Markdown and the benchmark report into a GitHub Pages artifact."""

import os
import posixpath
import re
import shutil
import subprocess
from html.parser import HTMLParser
from io import StringIO
from pathlib import Path
from urllib.parse import urldefrag

import markdown
from pygments.formatters import HtmlFormatter
from pygments.lexers import get_lexer_by_name

ROOT = Path(__file__).resolve().parents[1]
os.chdir(ROOT)
OUT = Path("build/site")
REPO = "https://github.com/gen740/rexc"
OVERVIEW_OUTPUT = "WARN at 09:42"
ENGINE = {
    "compilation": "Compilation",
    "search": "Search filters",
    "dfa": "Lazy DFA",
    "captures": "Captures",
    "stress": "Repetition",
    "unicode": "Unicode",
    "sets": "Dictionaries",
    "jit": "JIT and experiments",
}
# Keep bookmarks to sections of the former single-page engine guide working.
ENGINE_BOOKMARKS = {
    "compilation": ["byte-plans", "dynamic-planning"],
    "search": ["search-plans", "repeated-classes-and-fixed-choices"],
    "dfa": ["bidirectional-span-search"],
    "captures": ["counting-matches", "extracting-captures", "deriving-captures-from-a-full-match"],
    "stress": ["stress-paths", "capture-prechecks-and-runs"],
    "jit": ["native-cycles", "experiments"],
}
PAGES = {
    "docs/overview.md": ("index.html", "Overview"),
    "README.md": ("getting-started.html", "Getting started"),
    "docs/api.md": ("api.html", "API reference"),
    "docs/implementation.md": ("implementation.html", "Engine and memory"),
    **{f"docs/engine/{name}.md": (f"engine/{name}.html", label)
       for name, label in ENGINE.items()},
    "docs/testing.md": ("testing.html", "Testing"),
    "docs/benchmarks/full.html": ("benchmarks/index.html", "Benchmarks"),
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
        if tag == "script" and "src" in attrs:
            self.links.append(attrs["src"])
        if "href" in attrs:
            self.links.append(attrs["href"])


def navigation(dest, base, kind):
    items = []
    for target, label in PAGES.values():
        if target.startswith("engine/") and not dest.startswith("engine/"):
            continue
        current = ' aria-current="page"' if target == dest else ""
        if target.startswith("engine/"):
            current += ' class="chapter"'
        items.append(f'<li><a href="{base}{target}"{current}>{label}</a></li>')
    return f"""
<a class="skip" href="#content">Skip to content</a>
<div class="masthead" role="banner"><div class="mast-inner">
  <a class="brand" href="{base}index.html">rexc</a>
  <a class="doc-link" href="{base}index.html">Documentation</a>
  <a class="repo" href="{REPO}">GitHub <span aria-hidden="true">↗</span></a>
</div></div>
<div class="{kind}">
<nav class="rail" aria-label="Documentation">
  <p class="nav-label">Documentation</p><ul>{"".join(items)}</ul>
</nav>"""


def outline(headings):
    links = []
    for heading in headings:
        for item in [heading, *heading["children"]]:
            indent = ' class="nested"' if item["level"] == 3 else ""
            links.append(f'<li><a{indent} href="#{item["id"]}">{item["name"]}</a></li>')
    return ('<aside class="outline"><nav aria-label="On this page">'
            '<p class="nav-label">On this page</p><ul>' + "".join(links) + '</ul></nav></aside>')


class Listing(HtmlFormatter):
    """Give each fenced example a caption without parsing Pygments HTML."""

    def __init__(self, lang_str, **options):
        super().__init__(nowrap=True)
        language = lang_str.removeprefix("language-")
        get_lexer_by_name(language)  # Reject unknown labels in CI.
        self.name, self.label = {
            "cpp": ("example.cc", "C++"),
            "sh": ("Terminal", "Shell"),
            "cmake": ("CMakeLists.txt", "CMake"),
            "asm": ("Instructions", "Assembly"),
        }.get(language, ("Example", language))
        self.output = options.get("example_output")

    def format_unencoded(self, tokensource, outfile):
        outfile.write(f'<figure class="listing"><figcaption><span>{self.name}</span>'
                      f'<span class="language">{self.label}</span></figcaption>'
                      '<pre tabindex="0"><code>')
        if self.output:
            # Pygments closes token spans at each newline. Keep the original
            # newlines outside the step wrappers so Copy preserves the source.
            rendered = StringIO()
            super().format_unencoded(tokensource, rendered)
            lines = rendered.getvalue().splitlines()
            for step, first, last in (("pattern", 4, 6), ("prefix", 10, 10), ("captures", 11, 13)):
                lines[first - 1] = f'<span class="step {step}">' + lines[first - 1]
                lines[last - 1] += "</span>"
            outfile.write("\n".join(lines) + "\n")
        else:
            super().format_unencoded(tokensource, outfile)
        outfile.write("</code></pre>")
        if self.output:
            outfile.write(f'<div class="output"><span>Output</span>{self.output}</div>')
        outfile.write("</figure>")


def guide(source, content):
    if source == "README.md":
        # The overview already introduces the library and links to the reference.
        content = "# Getting started\n\n## Quick start" + content.split("## Quick start", 1)[1]
    settings = {"guess_lang": False, "pygments_formatter": Listing}
    if source == "docs/overview.md":
        settings["example_output"] = OVERVIEW_OUTPUT
    md = markdown.Markdown(
        extensions=["tables", "fenced_code", "codehilite", "toc", "md_in_html"],
        extension_configs={"codehilite": settings},
    )
    html = md.convert(content)
    html = html.replace("<table>", '<div class="table-scroll"><table>').replace("</table>", "</table></div>")
    return html, outline(md.toc_tokens[0]["children"]) if source != "docs/overview.md" else ""


def render():
    (OUT / "benchmarks").mkdir(parents=True, exist_ok=True)
    for csv in Path("docs/benchmarks").glob("*.csv"):
        shutil.copyfile(csv, OUT / "benchmarks" / csv.name)
    for asset in ("layout.css", "theme.css", "site.css", "guides.js"):
        shutil.copyfile(Path("tools") / asset, OUT / asset)
    pages = {}
    for source, (dest, title) in PAGES.items():
        content = Path(source).read_text()
        if source.endswith(".md"):
            content, toc = guide(source, content)
            if dest == "implementation.html":
                bookmarks = "".join(
                    f'<a class="moved" id="{anchor}" href="engine/{name}.md#{anchor}">'
                    f'Open {ENGINE[name]} →</a>'
                    for name, anchors in ENGINE_BOOKMARKS.items() for anchor in anchors
                )
                content = bookmarks + content
            if dest.startswith("engine/"):
                content = '<a class="back" href="../implementation.md">← Engine and memory</a>' + content
        content = re.sub(
            r'href="([^"]+)"', lambda m: f'href="{url(source, dest, m[1])}"', content
        )
        base = "../" if "/" in dest else ""
        layout = f'<link rel="stylesheet" href="{base}layout.css">'
        if source.endswith(".md"):
            nav = navigation(dest, base, "shell" if toc else "shell overview")
            content = f"""<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>{title} · rexc documentation</title>
<link rel="stylesheet" href="{base}theme.css">{layout}
<link rel="stylesheet" href="{base}site.css"><script defer src="{base}guides.js"></script>
</head><body>
{nav}
<main id="content">{content}<footer><a href="{REPO}/blob/main/{source}">View source on GitHub</a></footer></main>
{toc}</div></body></html>"""
        else:
            # Keep the standalone report snapshots and their data unchanged.
            nav = navigation(dest, base, "shell report")
            content = re.sub(r'<div class="mast">.*?</div>\s*<main>',
                             lambda _: layout + nav + '<main id="content">', content, count=1)
            content = content.replace("</main>", "</main></div>", 1)
        (OUT / dest).parent.mkdir(parents=True, exist_ok=True)
        (OUT / dest).write_text(content)
        pages[dest] = Links(content)
        if "content" not in pages[dest].ids or 'class="rail"' not in content:
            raise ValueError(f"Missing documentation layout in {dest}")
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
    for source in ("docs/overview.md", "README.md", "docs/api.md"):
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
            output = subprocess.check_output([dest, "[a-z]+", "one two"], text=True)
            if source == "docs/overview.md" and output.strip() != OVERVIEW_OUTPUT:
                raise ValueError("Unexpected overview example output")


if __name__ == "__main__":
    render()
    check_examples()
