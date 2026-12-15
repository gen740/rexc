"""Check the standalone rebar runner without network or comparison libraries."""

import subprocess
import sys


def run(pattern, text, model, expected=None, **options):
    params = {
        "name": "smoke",
        "model": model,
        "pattern": pattern,
        "haystack": text,
        "unicode": "false",
        "case-insensitive": "false",
        "max-warmup-iters": 1,
        "max-iters": 2,
        "max-warmup-time": 1000000000,
        "max-time": 1000000000,
    }
    params.update(options)
    data = bytearray()
    for k, v in params.items():
        value = v if isinstance(v, bytes) else str(v).encode()
        data.extend(f"{k}:{len(value)}:".encode() + value + b"\n")
    p = subprocess.run([sys.argv[1]], input=data, capture_output=True, timeout=5)
    if expected is None:
        assert p.returncode != 0 and not p.stdout
    else:
        assert p.returncode == 0, p.stderr
        samples = [list(map(int, s.split(b","))) for s in p.stdout.splitlines()]
        assert len(samples) == 2 and all(t >= 0 and n == expected for t, n in samples)


run("a+", b"aa:A\x00a\n", "count", 2)
run("a+", b"aa:A\x00a\n", "count-spans", 4, **{"case-insensitive": "true"})
run("^abc$", b"abc\r\nabc\n\nABC\nabc", "grep", 3)
run("([ab]{1,80}://[a-z]+)", b"a://b bb://cc", "count-spans", 12)
run("^.bc(d|e)", b"abcdabcde", "count-spans", 4)
run("a", b"a", "count", unicode="true")
run("a", b"a", "unsupported")
