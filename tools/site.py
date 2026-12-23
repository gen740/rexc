"""Render Markdown and the benchmark report into a GitHub Pages artifact."""

import os
import posixpath
import re
import shutil
import subprocess
import sys
import tempfile
from html import escape
from html.parser import HTMLParser
from io import StringIO
from pathlib import Path
from urllib.parse import urldefrag
from xml.etree import ElementTree as ET
from zipfile import ZipFile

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
    "docs/benchmarks/paths.html": ("benchmarks/paths.html", "Fast path review"),
}


SITE = "https://gen740.github.io/rexc/"
# Search titles can be more specific than the short navigation labels.
METADATA = {
    "index.html": (
        "rexc – Header-only C++20 regex library with optional JIT",
        "Match UTF-8 text and raw bytes with compile-time or runtime regular expressions. rexc returns zero-copy captures and has no third-party dependencies.",
    ),
    "getting-started.html": (
        "Getting started with rexc in C++20",
        "Add rexc to a C++ project, compile your first pattern, extract named captures and iterate over matches with find_all.",
    ),
    "api.html": (
        "rexc C++ regex API and pattern syntax",
        "Look up match, prefix, search, contains and find_all, with examples of capture lifetimes, Unicode properties and byte mode.",
    ),
    "implementation.html": (
        "How the rexc regex engine works and uses memory",
        "Follow a pattern from compilation to a match. See how rexc chooses a search strategy, stores captures and bounds memory use.",
    ),
    "engine/compilation.html": (
        "Compile-time and runtime regex compilation in rexc",
        "See how rexc compiles C++20 string literals and runtime patterns into instructions, search plans and DFA transitions.",
    ),
    "engine/search.html": (
        "SIMD regex search filters in rexc",
        "Learn how literal filters, byte scans and word boundaries narrow the search before rexc verifies matches and extracts captures.",
    ),
    "engine/dfa.html": (
        "Lazy DFA matching and caching in rexc",
        "Explore how rexc caches transitions, searches in both directions and resumes matching when the DFA cache fills up.",
    ),
    "engine/captures.html": (
        "Regex capture extraction in rexc",
        "See how rexc records capture boundaries, derives groups from match spans and counts matches without materializing every capture.",
    ),
    "engine/stress.html": (
        "Nested regex repetition and stress tests in rexc",
        "Compare seven engines on nested quantifiers, empty matches and DFA cache pressure across nine input sizes.",
    ),
    "engine/unicode.html": (
        "Unicode and UTF-8 regex matching in rexc",
        "Read how rexc handles Unicode 16.0 character classes, word boundaries and UTF-8 input, and when it can use byte scans.",
    ),
    "engine/sets.html": (
        "Dictionary search and regex alternatives in rexc",
        "Learn how rexc searches large literal dictionaries with tries and preserves the order of competing regex alternatives.",
    ),
    "engine/jit.html": (
        "Regex JIT compilation on ARM64 and x86-64 in rexc",
        "Estimate when native matching pays for JIT compilation, check JIT status and compare repeated matches with no_jit.",
    ),
    "testing.html": (
        "Testing rexc and reproducing regex benchmarks",
        "Run the C++ test suites, check matching behavior and reproduce the Rebar search and compilation measurements.",
    ),
    "benchmarks/index.html": (
        "C++ regex benchmarks – rexc, CTRE, RE2, PCRE2-JIT and Rust regex",
        "Compare search and compile times on 310 Rebar workloads for ARM64 and x86-64. Explore retained heap and JIT code sizes per regex on macOS.",
    ),
    "benchmarks/paths.html": (
        "Fast path review – rexc",
        "Compare two rexc revisions on 310 Rebar workloads and explore 116 additional ARM64 cases.",
    ),
    "benchmarks/rounds.html": (
        "Rebar runtime results by round – rexc",
        "Inspect all seven rounds, execution order and CPU conditions for 310 runtime search and compile benchmarks on ARM64 and x86-64.",
    ),
}


def public_path(dest):
    if posixpath.basename(dest) == "index.html":
        return dest.removesuffix("index.html") or "./"
    return dest


def canonical_url(dest):
    return SITE + public_path(dest).removeprefix("./")


def metadata(dest):
    title, description = map(escape, METADATA[dest])
    canonical = canonical_url(dest)
    tags = f"""<title>{title}</title>
<meta name="description" content="{description}">
<link rel="canonical" href="{canonical}">
<meta property="og:type" content="website">
<meta property="og:site_name" content="rexc">
<meta property="og:title" content="{title}">
<meta property="og:description" content="{description}">
<meta property="og:url" content="{canonical}">"""
    if dest == "index.html":
        # Keep Search Console verification on the project homepage across deployments.
        tags += '\n<meta name="google-site-verification" content="gokLQ1gFNOdSL_VTedSKqCT6KneaD6DKcSeOSIEtGJk">'
    return tags


def write_sitemap():
    root = ET.Element("urlset", xmlns="http://www.sitemaps.org/schemas/sitemap/0.9")
    for dest in METADATA:
        entry = ET.SubElement(root, "url")
        ET.SubElement(entry, "loc").text = canonical_url(dest)
    ET.indent(root)
    ET.ElementTree(root).write(OUT / "sitemap.xml", encoding="utf-8", xml_declaration=True)


def url(source, dest, href):
    path, anchor = urldefrag(href)
    if path == SITE + "benchmarks/rounds.html":
        return posixpath.relpath("benchmarks/rounds.html", posixpath.dirname(dest) or ".")
    if path.startswith("https://") or not path:
        return href
    name = posixpath.normpath(posixpath.join(posixpath.dirname(source), path))
    if not Path(name).is_file():
        raise ValueError(f"{source} links to missing {name}")
    if name in PAGES or name.endswith((".csv", ".zip")):
        target = PAGES[name][0] if name in PAGES else name.removeprefix("docs/")
        href = public_path(posixpath.relpath(target, posixpath.dirname(dest) or "."))
    else:
        href = f"{REPO}/blob/main/{name}"
    return href + ("#" + anchor if anchor else "")


class Links(HTMLParser):
    def __init__(self, html):
        super().__init__()
        self.canonicals = []
        self.descriptions = []
        self.ids = set()
        self.links = []
        self.feed(html)

    def handle_starttag(self, tag, attrs):
        attrs = dict(attrs)
        if tag == "link" and attrs.get("rel") == "canonical":
            self.canonicals.append(attrs["href"])
        if tag == "meta" and attrs.get("name") == "description":
            self.descriptions.append(attrs["content"])
        if "id" in attrs:
            self.ids.add(attrs["id"])
        if tag == "script" and "src" in attrs:
            self.links.append(attrs["src"])
        if "href" in attrs:
            self.links.append(attrs["href"])


def navigation(dest, base, kind):
    items = []
    home = base or "./"
    for target, label in PAGES.values():
        if target == "benchmarks/paths.html" and not dest.startswith("benchmarks/"):
            continue
        if target.startswith("engine/") and not dest.startswith("engine/"):
            continue
        current = ' aria-current="page"' if target == dest else ""
        if target.startswith("engine/"):
            current += ' class="chapter"'
        items.append(f'<li><a href="{public_path(base + target)}"{current}>{label}</a></li>')
    return f"""
<a class="skip" href="#content">Skip to content</a>
<div class="masthead" role="banner"><div class="mast-inner">
  <a class="brand" href="{home}">rexc</a>
  <a class="doc-link" href="{home}">Documentation</a>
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


def render_rounds():
    """Replay the recorded turns and require agreement with the main tables."""
    source = Path("docs/benchmarks")
    dest = OUT / "benchmarks"
    archive = source / "rounds.zip"
    with tempfile.TemporaryDirectory() as temp, ZipFile(archive) as data:
        root = Path(temp)
        manifest = source / "full-cases.csv"
        if data.read("cases.csv") != manifest.read_bytes():
            raise ValueError("The archived Rebar manifest is out of date")
        for cpu, prefix in (("arm", ""), ("intel", "x86-")):
            (root / cpu).mkdir()
            for name in ("latest.csv", "complement.csv", "plan.json", "run.json", "events.csv", "system.txt"):
                raw = data.read(f"{cpu}/{name}")
                if name in ("latest.csv", "complement.csv") and raw != (source / (prefix + name)).read_bytes():
                    raise ValueError(f"The archived {cpu} {name} is out of date")
                (root / cpu / name).write_bytes(raw)
        subprocess.run([sys.executable, "-B", "bench/rebar/blocked_report.py",
                        root / "arm", root / "intel", root / "report", "--manifest", manifest],
                       check=True)
        for cpu in ("arm", "intel"):
            shutil.copy(root / "report" / f"{cpu}-summary.csv", dest)
        html = (root / "report/results.html").read_text()
        html = re.sub(r"<title>.*?</title>", lambda _: metadata("benchmarks/rounds.html"), html, count=1)
        (dest / "rounds.html").write_text(html)
    shutil.copy(archive, dest)


def render():
    (OUT / "benchmarks").mkdir(parents=True, exist_ok=True)
    render_rounds()
    for csv in Path("docs/benchmarks").glob("*.csv"):
        shutil.copyfile(csv, OUT / "benchmarks" / csv.name)
    for asset in ("layout.css", "theme.css", "site.css", "guides.js"):
        shutil.copyfile(Path("tools") / asset, OUT / asset)
    pages = {}
    for source, (dest, _) in PAGES.items():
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
{metadata(dest)}
<link rel="stylesheet" href="{base}theme.css">{layout}
<link rel="stylesheet" href="{base}site.css"><script defer src="{base}guides.js"></script>
</head><body>
{nav}
<main id="content">{content}<footer><a href="{REPO}/blob/main/{source}">View source on GitHub</a></footer></main>
{toc}</div></body></html>"""
        else:
            # Keep the standalone report snapshots and their data unchanged.
            content = re.sub(r"<title>.*?</title>", lambda _: metadata(dest), content, count=1)
            nav = navigation(dest, base, "shell report")
            content = re.sub(r'<div class="mast">.*?</div>\s*<main>',
                             lambda _: layout + nav + '<main id="content">', content, count=1)
            content = content.replace("</main>", "</main></div>", 1)
        (OUT / dest).parent.mkdir(parents=True, exist_ok=True)
        (OUT / dest).write_text(content)
        pages[dest] = Links(content)
        if (pages[dest].canonicals != [canonical_url(dest)]
                or pages[dest].descriptions != [METADATA[dest][1]]):
            raise ValueError(f"Incorrect search metadata in {dest}")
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
            if path.endswith("/"):
                name = posixpath.normpath(posixpath.join(name, "index.html"))
            if not (OUT / name).is_file() or (anchor and anchor not in pages[name].ids):
                raise ValueError(f"Broken link from {dest} to {href}")
    write_sitemap()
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
