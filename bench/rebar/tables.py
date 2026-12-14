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


def paired_report(prefix, read, cases, duration, table, cells):
    """Same-host regression check, separate from the multi-engine ranking."""
    pairs = defaultdict(dict)
    for row in read(prefix + "paired.csv"):
        key = row["name"], row["engine"]
        index = int(row["round"])
        assert index not in pairs[key]
        a, b = float(row["before_ns"]), float(row["after_ns"])
        assert min(a, b) > 0
        pairs[key][index] = a, b
    assert set(pairs) == {
        (k, e) for k, case in cases.items()
        for e in (["rexc", "static"] if case["static"] == "1" else ["rexc"])
    }
    rows = []
    for (name, engine), series in pairs.items():
        assert sorted(series) == list(range(1, 9))
        before, after = zip(*series.values())
        ratios = [b / a for a, b in series.values()]
        ratio = median(ratios)
        slower = sum(r > 1 for r in ratios)
        label = "Dynamic" if engine == "rexc" else "Static"
        rows.append((ratio, cells(name, [
            label, duration(median(before)), duration(median(after)),
            f"{ratio - 1:+.1%}", f"{slower} / 8",
        ])))
    count = sum(ratio > 1.05 for ratio, _ in rows)
    return (
        f"<details><summary>Paired checks · {count} of 67 over 5% slower</summary>"
        "<p>We rebuilt 41a4425 and alternated which binary ran first in eight pairs "
        "on each host. The change is the median of the eight current-to-baseline "
        "ratios. The two time columns show separate medians. Positive changes "
        "mean slower runs. These checks do not affect the rankings.</p>"
        + table(["Case", "API", "41a4425", "Current", "Change", "Slower pairs"],
                "".join(row for _, row in sorted(rows, reverse=True)))
        + f'<a href="{prefix}paired.csv">Download all pairs ↓</a></details>'
    )


def render(hosts, read, stats, duration, table, cells, *, release=False):
    cases = {r["name"]: r for r in read("external-cases.csv")}
    assert len(cases) == 50
    trace = {r["case"]: r for r in read("trace.csv")}
    assert set(trace) == set(cases)
    overview, scans, memory = "", "", ""
    for arch, cpu, prefix in hosts:
        old = samples(read(prefix + "external-before.csv"), cases)
        times = samples(read(prefix + "external.csv"), cases)
        overview += f'<div class="{arch}"><div class="summaries">'
        workloads = ""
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
                    f'<tr><th scope="row">{k}<small>{c["suite"].split("/")[-1]} · {c["model"]}</small>'
                    f"<code>{escape(c['pattern'])}</code></th><td>{int(c['bytes']):,}</td><td>{int(c['expected']):,}</td>"
                )
                for e in engines:
                    val = times[k, e]
                    css = ' class="win"' if val == best[k] else ""
                    rows += f"<td{css}>{duration(val)}<small>{val / best[k]:.2f}×</small></td>"
                rows += "</tr>"
            workloads += f"<details><summary>Inspect all {len(keys)} {kind.lower()} workloads</summary>"
            workloads += (
                table(
                    ["Name and pattern", "Bytes", "Expected"] + list(engines.values()),
                    rows,
                )
                + "</details>"
            )
        overview += "</div>" + workloads
        peers = [e for e in DYNAMIC if release or e != "rexc"]
        gaps = sorted(
            cases,
            key=lambda k: times[k, "rexc"] / min(times[k, e] for e in peers),
            reverse=True,
        )
        if release:
            gaps = gaps[:5]
            title = "Largest remaining gaps · dynamic"
        else:
            losses = [k for k in gaps if times[k, "rexc"] > min(times[k, e] for e in peers)]
            if losses:
                gaps = losses
                title = f"Remaining dynamic losses · {len(gaps)} of {len(cases)}"
            else:
                gaps = gaps[:5]
                title = "Closest dynamic results · rexc time relative to fastest peer"
        overview += f"<details><summary>{title}</summary>"
        rows = ""
        for k in gaps:
            fastest = min(peers, key=lambda e: times[k, e])
            t = times[k, "rexc"]
            rows += cells(
                k,
                [
                    duration(t),
                    DYNAMIC[fastest],
                    duration(times[k, fastest]),
                    f"{t / times[k, fastest]:.1f}×" if release else f"{t / times[k, fastest]:.3f}×",
                    f"{int(trace[k]['visits']):,}",
                    f"{int(trace[k]['copies']):,}",
                ],
            )
        overview += table(
            ["Case", "rexc", "Fastest" if release else "Fastest peer",
             "Best time" if release else "Peer time", "Ratio", "NFA visits", "Copies"],
            rows,
        )
        overview += f'</details><a href="{prefix}external.csv">Download all seven rounds ↓</a></div>'
        scans += f'<h3>{cpu}</h3><a href="{prefix}external-before.csv">Before optimization ↓</a>'
        baseline = defaultdict(list)
        for r in read(prefix + "pre-scan.csv"):
            baseline[r["case"], r["engine"]].append(float(r["ns_per_input"]))
        rows = ""

        def delta(a, b):
            return [duration(a), duration(b), f"<b>{a / b:.2f}×</b>"]

        prior_run = samples(read(prefix + "41a4425-external.csv"), cases)
        prior_micro = defaultdict(list)
        for r in read(prefix + "41a4425-results.csv"):
            prior_micro[r["case"], r["engine"]].append(float(r["ns_per_input"]))

        def comparison(keys, engine, peer):
            return table(
                ["Case", "41a4425", "Current", "Speedup", peer[1]],
                "".join(
                    cells(k, delta(prior_run[k, engine], times[k, engine])
                          + [duration(times[k, peer[0]])])
                    for k in keys
                ),
            )

        scans += f'<div class="{arch}"><h3>{cpu} · Dynamic search since 41a4425</h3>'
        focus = [
            "the-upper", "name-holmes", "before-holmes", "before-after-holmes",
            "ing", "ing-suffix", "no-match-really-common", "easy0-1mb",
            "ip", "easy0-32", "literal", "no-match-uncommon",
        ]
        rows_focus = ""
        for k in focus:
            best, label = min((times[k, e], name) for e, name in DYNAMIC.items() if e != "rexc")
            rows_focus += cells(k, delta(prior_run[k, "rexc"], times[k, "rexc"])
                                + [label, duration(best)])
        scans += table(["Case", "41a4425", "Current", "Speedup", "Fastest peer", "Time"],
                       rows_focus)
        older = samples(read(prefix + "e1bfe14-external.csv"), cases)
        old_micro = defaultdict(list)
        for r in read(prefix + "e1bfe14-results.csv"):
            old_micro[r["case"], r["engine"]].append(float(r["ns_per_input"]))
        recovery = ""
        for k in ("shing", "the-lower"):
            key = k, "static"
            recovery += cells(k + " · static", [duration(older[key]), duration(prior_run[key]),
                                                 duration(times[key])])
        for e in ("rexc static", "rexc dynamic"):
            key = "noisy", e
            recovery += cells("Near misses · " + e, [duration(median(old_micro[key])),
                              duration(median(prior_micro[key])), duration(stats[arch, "noisy", e][1])])
        scans += "<h3>Regression checks</h3>"
        scans += table(["Case", "e1bfe14", "41a4425", "Current"], recovery)
        scans += paired_report(prefix, read, cases, duration, table, cells)
        slower = [
            (t / prior_run[k, e], k, e, prior_run[k, e], t)
            for (k, e), t in times.items() if e in ("rexc", "static")
            and t > 1.05 * prior_run[k, e]
        ]
        for (k, e), runs in prior_micro.items():
            if e in ("rexc static", "rexc dynamic"):
                before, after = median(runs), stats[arch, k, e][1]
                if after > 1.05 * before:
                    slower.append((after / before, k, "Micro · " + e, before, after))
        scans += f"<details><summary>More than 5% slower than 41a4425 ({len(slower)})</summary>"
        scans += "<p>This threshold flags changes for review. Separate runs include measurement noise.</p>"
        scans += table(
            ["Case", "Engine", "41a4425", "Current", "Increase"],
            "".join(cells(k, [DYNAMIC.get(e, STATIC.get(e, e)), duration(a), duration(b),
                              f"+{(ratio - 1):.1%}"])
                    for ratio, k, e, a, b in sorted(slower, reverse=True)),
        )
        scans += "</details><details><summary>All 50 dynamic and 17 static cases</summary>"
        scans += comparison(cases, "rexc", ("rust", "Rust regex"))
        scans += "<h3>Static search</h3>"
        scans += comparison([k for k in cases if (k, "static") in times],
                            "static", ("ctre", "CTRE"))
        scans += f'</details><a href="{prefix}41a4425-external.csv">Earlier Rebar measurements ↓</a>'
        micro = ""
        for k in dict.fromkeys(k for host, k, _ in stats if host == arch):
            values = []
            for e in ("rexc static", "rexc dynamic"):
                assert len(prior_micro[k, e]) == 9
                values += delta(median(prior_micro[k, e]), stats[arch, k, e][1])
            micro += cells("Bare tags" if k == "plain" else k, values)
        scans += "<details><summary>All 11 microbenchmarks since 41a4425</summary>"
        scans += table(["Case", "Static before", "After", "Speedup",
                        "Dynamic before", "After", "Speedup"], micro)
        scans += f'</details><a href="{prefix}41a4425-results.csv">Earlier microbenchmarks ↓</a></div>'

        for k in ["access", "email", "url"]:
            values = []
            for e in ["rexc static", "rexc dynamic"]:
                assert len(baseline[k, e]) == 9
                values += delta(median(baseline[k, e]), stats[arch, k, e][1])
            rows += cells(k, values)
        scans += f'<div class="{arch}"><h3>{cpu} · Synthetic extraction</h3>'
        scans += table(
            [
                "Case",
                "Static before",
                "After",
                "Speedup",
                "Dynamic before",
                "After",
                "Speedup",
            ],
            rows,
        )
        scans += f'<a href="{prefix}pre-scan.csv">Earlier microbenchmarks ↓</a>'
        before = samples(read(prefix + "pre-teddy.csv"), cases)
        scans += "<h3>Literal alternatives and initial ranges · dynamic</h3>"
        rows = "".join(
            cells(k, delta(before[k, "rexc"], times[k, "rexc"])
                  + [duration(times[k, "rust"])])
            for k in ("name-alt1", "name-alt2", "name-alt3", "name-alt4",
                      "name-alt5", "tom-sawyer-huckle-finn", "ip")
        )
        scans += table(["Case", "3a25ec3", "Current", "Speedup", "Rust regex"], rows)
        scans += f'<a href="{prefix}pre-teddy.csv">Previous seven rounds ↓</a>'
        tag = samples(read("v0.1.0-" + prefix + "external.csv"), cases)
        scans += "<h3>Dynamic search since v0.1.0</h3>"
        def compare_release(keys):
            rows = "".join(
                cells(k, delta(tag[k, "rexc"], times[k, "rexc"])
                      + [duration(times[k, "rust"])])
                for k in keys
            )
            return table(["Case", "v0.1.0", "Optimized", "Speedup", "Rust regex"], rows)

        scans += compare_release([
            "anchored-literal-short-non-match", "anchored-literal-long-non-match",
            "anchored-literal-short-match", "anchored-literal-long-match",
            "quick", "twain-insensitive", "name-sherlock-casei", "the-casei",
            "ip", "uri", "simplified-short", "simplified-long",
        ])
        scans += f'<a href="v0.1.0-{prefix}external.csv">Release measurements ↓</a>'
        scans += "<details><summary>All 50 changes since v0.1.0</summary>"
        scans += compare_release(cases) + "</details>"
        prior = samples(read(prefix + "pre-pair.csv"), cases)
        scans += "<h3>Paired bytes, delimiters and end anchors · dynamic</h3>"
        rows = ""
        for k in (
            "no-match-common",
            "no-match-really-common",
            "quotes",
            "one-pass-short",
            "one-pass-short-not",
            "no-match-uncommon",
            "easy0-32k",
            "easy0-1mb",
            "name-sherlock-casei",
            "the-casei",
            "twain-insensitive",
        ):
            rows += cells(k, delta(prior[k, "rexc"], times[k, "rexc"]))
        scans += table(["Case", "Before", "After", "Speedup"], rows)
        scans += f'<a href="{prefix}pre-pair.csv">Previous seven rounds ↓</a>'
        scans += "<details><summary>All 50 dynamic changes since the pre-pair baseline</summary>"
        rows = "".join(
            cells(k, delta(prior[k, "rexc"], times[k, "rexc"])) for k in cases
        )
        scans += table(["Case", "Before", "After", "Speedup"], rows) + "</details>"
        previous = samples(read(prefix + "pre-lazy.csv"), cases)
        rows = ""
        for k in (
            "name-alt4",
            "ing-suffix",
            "match-class",
            "ing-suffix-limited-space",
            "quotes",
            "ip",
            "ing",
            "tom-sawyer-huckle-finn",
        ):
            values = []
            for e in ("static", "rexc"):
                if (k, e) in times:
                    values += delta(previous[k, e], times[k, e])
                else:
                    values += ["—"] * 3
            rows += cells(k, values)
        scans += "<h3>Search optimizations · external workloads</h3>"
        scans += table(
            [
                "Case",
                "Static before",
                "After",
                "Speedup",
                "Dynamic before",
                "After",
                "Speedup",
            ],
            rows,
        )
        scans += f'<a href="{prefix}pre-lazy.csv">Before search optimizations ↓</a>'
        rows = ""
        for k in cases:
            a, b = old[k, "rexc"], times[k, "rexc"]
            rows += cells(k, delta(a, b))
        scans += "<details><summary>All 50 dynamic changes since the first run, including regressions</summary>"
        scans += (
            table(["External case", "Before", "After", "Speedup"], rows)
            + "</details></div>"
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
    return overview, scans, memory
