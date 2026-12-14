"""Generate a C++ fixture from all three upstream Fowler tables (Python 3.11+)."""
import argparse
import codecs
import hashlib
import io
import json
from pathlib import Path
import tarfile
import tomllib
import urllib.request

URL = "https://codeload.github.com/rust-lang/regex/tar.gz/refs/tags/1.12.3"
SHA = "de7207df49932456ce5049a5ea8167e6a602ad77c847a8209e0844594f7bda9a"


def literal(value):
    return '"' + ''.join(f'\\{b:03o}' if b < 32 or b > 126 else json.dumps(chr(b))[1:-1]
                         for b in value.encode('ascii')) + '"sv'


def convert(test):
    assert test['match-limit'] == 1 and len(test['matches']) <= 1
    pat, text = test['regex'], test['haystack']
    if test.get('unescape'):
        text = codecs.decode(text, 'unicode_escape')
    if test.get('case-insensitive'):
        pat = '(?i)' + pat
    groups = test['matches'][0] if test['matches'] else []
    spans = ','.join('{%d,%d}' % tuple(g or (-1, -1)) for g in groups)
    anchored = str(test.get('anchored', False)).lower()
    return f'{{"{test["name"]}", {literal(pat)}, {literal(text)}, {anchored}, {{{spans}}}}},'


parser = argparse.ArgumentParser()
parser.add_argument('--archive', type=Path)
parser.add_argument('--output', type=Path, default=Path('build/fixtures/fowler.inc'))
args = parser.parse_args()
data = args.archive.read_bytes() if args.archive else urllib.request.urlopen(URL, timeout=60).read()
if hashlib.sha256(data).hexdigest() != SHA:
    raise SystemExit("Unexpected Rust regex archive SHA-256")
rows = []
with tarfile.open(fileobj=io.BytesIO(data), mode='r:gz') as archive:
    for name in ('basic', 'nullsubexpr', 'repetition'):
        path = f'regex-1.12.3/testdata/fowler/{name}.toml'
        rows.extend(map(convert, tomllib.loads(archive.extractfile(path).read().decode())['test']))
assert len(rows) == 345
args.output.parent.mkdir(parents=True, exist_ok=True)
args.output.write_text('\n'.join(rows)+'\n')
