"""Render the checked-in ARM and x86 runs as a standalone HTML report."""
import csv
import sys
import subprocess
from html import escape
from math import ceil
from statistics import median as sample_median
from pathlib import Path
from collections import defaultdict

here = Path(__file__).resolve().parent
out = here.parents[1] / "docs" / "benchmarks"
cases = {
    "date": ("Date", "10 B", "Validate a date", "Check the shape YYYY-MM-DD, without calendar arithmetic. Invalid inputs have an x in the first or last position."),
    "identifier": ("Identifier", "8-48 B", "Validate an identifier", "Check a variable-length identifier. Inputs contain lowercase letters and digits. Invalid inputs start or end with an exclamation mark."),
    "capture": ("Extract", "10 B", "Extract year, month and day", "Match the same date inputs and pack all eight captured digits into one integer. Vectorscan is excluded because its scan API does not return capture groups."),
    "short_log": ("Short", "96 B", "Find an error code", "Search a lowercase ASCII buffer. Half of the buffers end with ERROR-1234. The rest have no uppercase bytes."),
    "long_log": ("Long", "8 KiB", "Find a sparse error code", "Repeat the short search on 8 KiB buffers. This favors engines that can skip directly to a candidate prefix."),
    "noisy": ("Near misses", "8 KiB", "Reject 64 false prefixes", "Insert ERROR-12x4 every 128 bytes. Half the buffers also end with a valid code. Compare with Long to see the cost of checking candidates."),
    "alerts": ("8 alerts", "8 KiB", "Find any of eight alert tags", "Test whether at least one literal occurs. Vectorscan uses one multi-pattern database. Other engines use one alternation. Each tag appears equally often among hits."),
    "plain": ("Bare tags", "8 KiB", "Find eight tags without a shared suffix", "Remove the colon from the same eight tags. The lowercase filler remains unchanged. This still favors fast rejection of uppercase initials."),
    "access": ("Access log", "Variable", "Extract three fields from an HTTP log", "Validate a synthetic access record and hash its client IP, method and path. Half the records have an invalid final byte count."),
    "email": ("Email", "8 KiB", "Extract the first email address", "Return the exact byte offset and length. The filler contains incomplete addresses such as user23@localhost. A valid address, when present, is inserted within the buffer."),
    "url": ("URL", "8 KiB", "Extract the first HTTP or HTTPS URL", "Return the offset and length among malformed links beginning with https:/. These are deliberately simplified ASCII patterns, not standards validators."),
}
engines = ["rexc static", "rexc dynamic", "CTRE", "PCRE2-JIT", "RE2", "Vectorscan", "Rust regex", "std::regex"]
hosts = [("arm", "Apple M3 Max", ""), ("intel", "Intel Core i9-9880H", "x86-")]
stats, patterns = {}, {}


release = "--release" in sys.argv
history = "--history" in sys.argv
snapshots = {"trace.csv"} | {
    prefix + name + ".csv"
    for prefix in ("", "x86-")
    for name in ("external", "memory", "cost", "stress", "results")
}


def read(name):
    if release and name in snapshots:
        name = "v0.1.0-" + name
    with (out / name).open() as f:
        return list(csv.DictReader(f))


for arch, cpu, prefix in hosts:
    samples = defaultdict(dict)
    for row in read(prefix + "results.csv"):
        k, e = row["case"], row["engine"]
        assert k in cases and e in engines and row["rexc_jit_available"] == "1"
        assert patterns.setdefault(k, row["pattern"]) == row["pattern"]
        values = samples[k, e]
        r = int(row["round"])
        assert r not in values
        values[r] = float(row["ns_per_input"])
    assert set(samples) == {(k, e) for k in cases for e in engines
                            if e != "Vectorscan" or k not in ("capture", "access", "email", "url")}
    for (k, e), values in samples.items():
        assert sorted(values) == list(range(1, 10)) and min(values.values()) > 0
        stats[arch, k, e] = sorted(values.values())[2:7:2]


def median(k, e, arch="arm"):
    return stats[arch, k, e][1]


def num(n):
    return f"{n:,.2f}" if n < 100 else f"{n:,.1f}" if n < 1000 else f"{n:,.0f}"


def duration(n):
    if n >= 1000000:
        return num(n / 1000000) + " ms"
    return num(n / 1000) + " µs" if n >= 1000 else num(n) + " ns"


def group(e):
    return "static" if e == engines[0] else "dynamic" if e == engines[1] else "other"


def cells(head, entries):
    return '<tr><th scope="row">' + head + '</th>' + ''.join(f'<td>{v}</td>' for v in entries) + '</tr>'


def table(cols, rows):
    header = "".join(f"<th>{col}</th>" for col in cols)
    return f'<div class="scroll" tabindex="0"><table><thead><tr>{header}</tr></thead><tbody>{rows}</tbody></table></div>'


headers = ""
panels = ""
rows = ""
best = {}
for i, (k, (label, size, title, note)) in enumerate(cases.items(), 1):
    headers += f'<th><a href="#{k}">{label}<small>{size}</small></a></th>'
    panels += f"""<section id="{k}"><div class="sectiontitle"><h2><em>{i:02}</em>{title}</h2>
        <a href="#overview">Overview ↑</a></div><code>{escape(patterns[k])}</code>
        <p>{size} · {note}</p>"""
    for arch, cpu, _ in hosts:
        ranked = sorted((e for e in engines if (arch, k, e) in stats), key=lambda e: median(k, e, arch))
        best[arch,k] = median(k,ranked[0],arch)
        panels += f"""<div class="{arch}"><div class="bar labels"><b>{cpu}</b>
          <div>Throughput · higher is better</div>
          <span>M inputs/s</span><span>Median</span><span class="spread">Q1 – Q3 (ns)</span></div>"""
        for e in ranked:
            lo, mid, hi = stats[arch,k,e]
            panels += f"""<div class="bar {group(e)}">
              <b>{e}</b><div class="track"><i style="width:{100*best[arch,k]/mid:.5f}%"></i></div>
              <span>{1000/mid:,.3f}</span><strong>{duration(mid)}</strong>
              <span class="spread">{num(lo)} – {num(hi)}</span></div>"""
        panels += '</div>'
    panels += '</section>'

date_points = {}
cost_tables, stress_tables = "", ""
for arch, cpu, prefix in hosts:
    for e in engines:
        rows += f'<tr class="{arch} {group(e)}"><th scope="row">{e}</th>'
        for k in cases:
            if (arch,k,e) not in stats:
                rows += '<td title="No equivalent extraction API">N/A</td>'
                continue
            n = median(k, e, arch)
            win = ' class="win"' if n == best[arch,k] else ''
            rows += f'<td{win}><span class="time">{num(n)}</span><span class="ratio">{num(n/best[arch,k])}×</span></td>'
        rows += '</tr>'
    cost = {(r["engine"], r["case"]):r for r in read(prefix+"cost.csv")}
    assert len(cost)==28
    workloads = ["date","identifier","code","nested"]
    columns = ["Date","Identifier","Error code","Nested repeat"]
    costs, payback = "", ""
    for e in dict.fromkeys(e for e,k in cost):
        costs += cells(e, [duration(float(cost[e,k]["median_ns"])) for k in workloads])
    for k, label in zip(workloads,columns):
        a, b = cost["rexc JIT",k],cost["rexc portable",k]
        jit, portable = float(a["test_ns"]), float(b["test_ns"])
        delta = float(a["median_ns"]) - float(b["median_ns"])
        # Both identifier paths use the same SIMD scan for this input.
        point = "Same scan" if k=="identifier" else f"{ceil(delta/(portable-jit)):,}" if portable>jit else "No gain"
        if k == "date":
            date_points[arch] = point
        payback += cells(label, [duration(float(a["first_ns"])),duration(float(b["first_ns"])),
                                 duration(jit),duration(portable),point])
    cost_tables += f'<div class="{arch}"><h3>{cpu} · Median compilation time</h3>'
    cost_tables += table(["Engine"] + columns,costs)
    cost_tables += '<h3>How many successful tests pay for code generation?</h3>'
    cost_tables += table(["Pattern","First JIT compile","First portable","JIT test","Portable test","Break-even"],payback)
    cost_tables += f'<a href="{prefix}cost.csv">Compilation data ↓</a></div>'
    if not release:
        versions = [
            ("5f70412 · Before padding", "pre-padding-"),
            ("v0.1.0 · Full padding", "v0.1.0-"),
            ("2987a6c · Reused padding", ""),
        ]
        revision_rows = ""
        for label, version in versions:
            filename = version + prefix + "cost.csv"
            medians = {r["case"]: float(r["median_ns"]) for r in read(filename)
                       if r["engine"] == "rexc JIT"}
            assert set(medians) == set(workloads) and min(medians.values()) > 0
            revision_rows += cells(f'<a href="{filename}">{label} ↓</a>',
                          [duration(medians[k]) for k in workloads])
        cost_tables += f'<details class="{arch}" open><summary>JIT compilation across revisions</summary>'
        cost_tables += table(["Median per compile"] + columns, revision_rows)
        cost_tables += ("<p>Fresh mappings receive a full trap tail. The optimized build "
                        "retains existing traps on reused mappings and flushes only the "
                        "changed prefix. Separate runs include other code changes and "
                        "machine variation. These medians measure repeated compilation, "
                        "not the cost of the first mapping.</p></details>")
    stress = {(r["engine"],int(r["length"])):r for r in read(prefix+"stress.csv")}
    assert len(stress)==72
    lengths = sorted({n for _,n in stress})
    results = ""
    for e in engines:
        values = []
        for n in lengths:
            r=stress[e,n]
            status=r["status"]
            assert status in ("ok","limit","timeout","skipped")
            values.append(duration(float(r["median_ns"])) if status=="ok" else
                          "—" if status=="skipped" else f'<strong class="stop">{status}</strong>')
        results += cells(e,values)
    stress_tables += f'<div class="{arch}"><h3>{cpu}</h3>'
    stress_tables += table(["Engine"] + [f"{n:,}" for n in lengths],results)
    stress_tables += f'<a href="{prefix}stress.csv">Stress data ↓</a></div>'

assert rows.count('<tr class="') == len(hosts) * len(engines)
previous = defaultdict(list)
with (out / "before.csv").open() as f:
    for row in csv.DictReader(f):
        assert patterns[row["case"]] == row["pattern"]
        previous[row["case"], row["engine"]].append(float(row["ns_per_input"]))
assert len(previous)==55 and all(len(v) == 9 for v in previous.values())
changes = ""
for k, (label, size, title, _) in cases.items():
    if (k,engines[0]) not in previous:
        continue
    changes += f'<tr><th scope="row"><a href="index.html#{k}">{label} · {size}</a></th>'
    for e in engines[:2]:
        old, new = sample_median(previous[k, e]), median(k, e)
        changes += f'<td>{duration(old)}</td><td>{duration(new)}</td><td><b>{num(old/new)}×</b></td>'
    changes += "</tr>"

def compile_results(variant):
    with (out / f"compile-{variant}.csv").open() as f:
        return {row["case"]: {k: int(v) for k, v in row.items() if k != "case"}
                for row in csv.DictReader(f)}


baseline = compile_results("before")
current = compile_results("after")
labels = {"digits": "Digits +", "literal": "Literal", "date": "Date",
          "captures": "Named date", "code": "Error code", "identifier": "Identifier",
          "alternation": "8 alerts", "nested": "Nested repeat"}
assert baseline.keys() == current.keys() == labels.keys()
compile_rows = ""
for k, label in labels.items():
    old, new = baseline[k], current[k]
    for row in (old, new):
        assert 0 < row["p25_ns"] <= row["median_ns"] <= row["p75_ns"]
        assert row["code_bytes"] > 0
    factor = old["median_ns"] / new["median_ns"]
    compile_rows += f"""<tr><th scope="row">{label}</th>
      <td>{duration(old["median_ns"])}</td><td>{duration(new["median_ns"])}</td>
      <td class="win">{factor:.2f}×</td>
      <td>{old["new_calls"]}</td><td>{new["new_calls"]}</td>
      <td>{old["code_bytes"]:,}</td><td>{new["code_bytes"]:,}</td></tr>"""

sys.path.insert(0,str(here.parent/'rebar'))
from tables import render

external, scan_changes, memory = render(hosts, read, stats, duration, table, cells, release=release)
page = (here / ("history.html" if history else "report.html")).read_text()
latest = not (release or history)
if latest:
    page = page.replace("<h2>Rebar workloads</h2>",
                        '<h2>Rebar workloads</h2><a href="full.html">Explore all 310 workloads →</a>')
    sys.path.insert(0, str(here.parent))
    from pressure.report import ROOT, render as render_pressure
    page = page.replace("These measurements use", "The original benchmarks outside the new stress matrix use")
    page = page.replace("<h2>Backtracking stress test</h2>", "<h3>Original backtracking test · 2987a6c</h3>")
for key, value in {
    "PRESSURE": render_pressure(read, hosts) if latest else "",
    "PRESSURE_CSS": (ROOT / "panel.css").read_text() if latest else "",
    "PRESSURE_JS": (ROOT / "panel.js").read_text() if latest else "",
    "NO_JIT_OPTION": "Backend::portable" if release else "no_jit",
    "REPORT_LABEL": "v0.1.0" if release else "Rebar 2987a6c · Stress b1b879d",
    "REVISION": "v0.1.0" if release else "2987a6c",
    "REF": "v0.1.0" if release else "2987a6c5186efad8b36b9568c73d59a11fb78654",
    "PREVIOUS": "" if release else ' <a href="https://gen740.github.io/rexc/benchmarks/assembly.html#assembly">Compare with 41a4425 →</a>',
    "SWITCH": ('<a href="index.html">View optimized build →</a>' if release else
               '<a href="v0.1.0.html">View v0.1.0 release →</a>'),
    "THEME": (here.parents[1] / "tools/theme.css").read_text(),
    "MEMORY":memory, "EXTERNAL":external, "SCAN_CHANGES":scan_changes,
    "COST": cost_tables, "STRESS": stress_tables, "COMPILATION": compile_rows,
    "CHANGES": changes, "HEADERS": headers, "ROWS": rows, "PANELS": panels,
    "ARM_DATE": date_points["arm"], "INTEL_DATE": date_points["intel"]
}.items():
    page = page.replace("{{" + key + "}}", value)
assert "{{" not in page
if history:
    print(page)
else:
    # The standalone report is also opened directly from a checkout.
    # Its navigation must lead to rendered docs even without tools/site.py.
    nav = page.split('<nav aria-label="Site">', 1)[1].split("</nav>", 1)[0]
    assert '.md"' not in nav and 'href="https://gen740.github.io/rexc/">Guide' in nav
    if release:
        for name in snapshots:
            page = page.replace(f'href="{name}"', f'href="v0.1.0-{name}"')
        (out / "v0.1.0.html").write_text(page)
    else:
        subprocess.run([sys.executable, "-B", __file__, "--release"], check=True)
        (out / "index.html").write_text(page)
