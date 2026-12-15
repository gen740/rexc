"""Independent workload tables for the self-contained report."""

from collections import defaultdict
from html import escape
from statistics import geometric_mean, median

DYNAMIC = {
    "rexc": "rexc dynamic",
    "pcre2": "PCRE2-JIT",
    "re2": "RE2",
    "rust": "Rust regex",
}
STATIC = {"static": "rexc static", "ctre": "CTRE"}


def samples(rows, cases):
    raw = defaultdict(dict)
    for r in rows:
        assert r["status"] == "ok", "A timed-out run cannot be ranked"
        key = r["name"], r["engine"]
        i = int(r["round"])
        assert i not in raw[key]
        raw[key][i] = int(r["elapsed_ns"]) / int(r["loops"])
    assert set(raw) == {
        (k, e)
        for k, c in cases.items()
        for e in (list(DYNAMIC) + (list(STATIC) if c["static"] == "1" else []))
    }
    assert all(
        sorted(s) == list(range(1, 8)) and min(s.values()) > 0 for s in raw.values()
    )
    return {k: median(s.values()) for k, s in raw.items()}


def highlights(cases, times, trace, duration, release):
    """Compare dynamic medians against the fastest peer on each input."""
    peers = [e for e in DYNAMIC if e != "rexc"]
    results = []
    for name in cases:
        peer = min(peers, key=lambda e: times[name, e])
        ratio = times[name, "rexc"] / times[name, peer]
        results.append((ratio, name, peer))
    results.sort(reverse=True)
    losses = sum(ratio > 1 for ratio, _, _ in results)
    if losses:
        label = "Largest gaps" if release else "Dynamic losses"
        selected = results[:min(5, losses)] if release else results[:losses]
        note = f"rexc trailed the fastest peer on {losses} of {len(cases)} dynamic workloads."
    else:
        label = "Closest races"
        selected = results[:5]
        note = "The five closest dynamic results against the fastest peer."

    rows = []
    for ratio, name, peer in selected:
        case = cases[name]
        size = int(case["bytes"])
        unit = "MiB" if size >= 1048576 else "KiB" if size >= 1024 else "B"
        scale = {"B": 1, "KiB": 1024, "MiB": 1048576}[unit]
        slowest = max(times[name, "rexc"], times[name, peer])
        bars = "".join(
            f'<div><span>{"rexc" if e == "rexc" else DYNAMIC[e]}</span>'
            f'<i style="width:{100 * times[name, e] / slowest:.3f}%"></i>'
            f'<b>{duration(times[name, e])}</b></div>'
            for e in ("rexc", peer)
        )
        visits, copies = int(trace[name]["visits"]), int(trace[name]["copies"])
        counters = (f'<small>{visits:,} NFA visits · {copies:,} copies</small>'
                    if visits or copies else "")
        difference = (f"{abs(1 - ratio):.1%} {'less' if ratio < 1 else 'more'} time"
                      if ratio != 1 else "Equal time")
        rows.append(
            f'<li><div><b>{escape(name)}</b>'
            f'<small>{escape(case["suite"].split("/")[-1])} · {size / scale:.3g} {unit}</small>'
            f'{counters}</div><div class="duel">{bars}</div>'
            f'<div class="margin{" behind" if ratio > 1 else ""}">{difference}'
            f'<small>{ratio:.3f}× peer time</small></div></li>'
        )
    return label, (
        f'<div class="races"><p>{note} Each pair uses its own time scale. Shorter is better.</p>'
        f'<ol>{"".join(rows)}</ol>'
        '<small>Times are medians of seven rounds. Zero NFA visits and copies are omitted.</small></div>'
    )


def render(hosts, read, duration, table, cells, *, release=False):
    cases = {r["name"]: r for r in read("external-cases.csv")}
    assert len(cases) == 50
    trace = {r["case"]: r for r in read("trace.csv")}
    assert set(trace) == set(cases)
    overview, memory = "", ""
    panels, downloads, labels = "", "", ""
    for arch, cpu, prefix in hosts:
        times = samples(read(prefix + "external.csv"), cases)
        overview += f'<div class="{arch}"><div class="summaries">'
        workloads = {}
        for kind, engines in [("Static", STATIC), ("Dynamic", DYNAMIC)]:
            keys = [k for k in cases if (k, next(iter(engines))) in times]
            best = {k: min(times[k, e] for e in engines) for k in keys}
            avg = {
                e: geometric_mean(times[k, e] / best[k] for k in keys) for e in engines
            }
            wins = {e: sum(times[k, e] == best[k] for k in keys) for e in engines}
            ours = next(iter(engines))
            overview += (
                f'<div class="score"><h3>{kind}</h3>'
                f'<p><strong>{wins[ours]}<span> / {len(keys)}</span></strong> cases led by rexc</p>'
            )
            for e in sorted(engines, key=avg.get):
                label = "ours" if e == ours else "peer"
                unit = "win" if wins[e] == 1 else "wins"
                width = 100 * avg[e] / max(avg.values())
                score = f"{avg[e]:.2f}" if release else f"{avg[e]:.3f}"
                if not release and 1 < avg[e] < 1.0005:
                    score = f"{avg[e]:.5f}"
                overview += (
                    f'<div class="rank {label}"><b>{engines[e]}</b>'
                    f'<div class="track"><i style="width:{width:.3f}%"></i></div>'
                    f'<strong>{score}×</strong><small>{wins[e]} {unit}</small></div>'
                )
            overview += "</div>"
            rows = ""
            for k in keys:
                c = cases[k]
                rows += (
                    f'<tr><th scope="row">{escape(k)}<small>{c["suite"].split("/")[-1]} · {c["model"]}</small>'
                    f"<code>{escape(c['pattern'])}</code></th><td>{int(c['bytes']):,}</td><td>{int(c['expected']):,}</td>"
                )
                for e in engines:
                    val = times[k, e]
                    css = ' class="win"' if val == best[k] else ""
                    rows += f'<td{css} data-engine="{engines[e]}">{duration(val)}<small>{val / best[k]:.2f}×</small></td>'
                rows += "</tr>"
            workloads[kind] = (
                f'<div class="workloads {kind.lower()}-list">'
                + table(
                    ["Name and pattern", "Bytes", "Expected"] + list(engines.values()),
                    rows,
                )
                + '<p hidden>No matching workloads. Try a shorter name or pattern.</p></div>'
            )
        label, races = highlights(cases, times, trace, duration, release)
        labels += f'<span class="{arch}">{label}</span>'
        overview += "</div></div>"
        panels += (
            f'<div class="{arch}">{races}{workloads["Dynamic"]}{workloads["Static"]}</div>'
        )
        downloads += (
            f'<a class="{arch}" href="{prefix}external.csv" download>'
            'Download CSV <span>· 7 rounds</span> ↓</a>'
        )
        rss = defaultdict(list)
        for r in read(prefix + "memory.csv"):
            rss[r["case"], r["engine"]].append(int(r["peak_bytes"]) / 1048576)
        assert len(rss) == 20 and all(len(v) == 3 for v in rss.values())
        rows = ""
        for k in ("literal", "name-sherlock", "words", "email", "uri"):
            rows += cells(
                k,
                [f"{int(cases[k]['bytes']):,}"]
                + [f"{median(rss[k, e]):.2f}" for e in DYNAMIC],
            )
        memory += f'<div class="{arch}"><h3>{cpu} · Peak resident memory in MiB</h3>'
        memory += table(["Case", "Input bytes"] + list(DYNAMIC.values()), rows)
        memory += f'<a href="{prefix}memory.csv">Memory samples ↓</a></div>'
    overview += (
        '<div class="explorer"><div class="sectiontitle">'
        '<div class="views" role="radiogroup" aria-label="Workload comparison">'
        f'<label><input type="radio" name="view" value="races" checked>{labels}</label>'
        f'<label><input type="radio" name="view" value="dynamic">Dynamic <b>{len(cases)}</b></label>'
        f'<label><input type="radio" name="view" value="static">Static <b>{sum(c["static"] == "1" for c in cases.values())}</b></label>'
        f'</div>{downloads}</div>'
        '<div class="filter"><input type="search" aria-label="Filter workloads" '
        'placeholder="Find a workload or regex pattern" oninput="filterCases(this.value)">'
        '<small>Green marks the fastest median. 1.00× is the baseline for each row.</small></div>'
        f'{panels}</div>'
    )
    return overview, memory
