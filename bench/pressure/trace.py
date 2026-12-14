"""Instrument a private header copy. The timing binary never uses it."""
from pathlib import Path
import shutil
import sys

root = Path(sys.argv[2]) / "rexc"
shutil.copytree(Path(sys.argv[1]) / "rexc", root, dirs_exist_ok=True)


def insert(file, *changes):
    path = root / "detail" / file
    code = path.read_text()
    for needle, replacement in changes:
        assert code.count(needle) == 1, (file, needle)
        code = code.replace(needle, replacement)
    path.write_text(code)


old = "*resume = std::min(*resume, offsets[bank][j]);"
new = "resume->pos = pos;"
anchor, expr = (old, "*resume") if old in (root / "detail/lazy.hh").read_text() else (new, "pos")
insert("lazy.hh",
       ("namespace rexc::detail {", """namespace rexc::detail {
        inline size_t visits=0, copies=0, copied=0, steps=0, built=0, fallback=0, fallback_at=0, resume_at=0;
        """),
       ("auto c = static_cast<Byte>(s[pos]);", "++steps; auto c = static_cast<Byte>(s[pos]);"),
       ("ix = static_cast<std::uint16_t>(++cache.transitions);", "ix = ++cache.transitions; ++built;"),
       (anchor, anchor + " ++fallback; fallback_at=pos; resume_at=" + expr + ";"))
insert("run.hh",
       ("constexpr bool visit(int pc, size_t* regs) {", "constexpr bool visit(int pc, size_t* regs) { ++visits;"),
       ("std::copy_n(regs, stride,", "++copies; copied+=stride*sizeof(size_t); std::copy_n(regs, stride,"))
insert("large.hh",
       ("if (seen[pc] != pos + 1)", "++visits; if (seen[pc] != pos + 1)"),
       ("std::copy_n(regs, stride,", "++copies; copied+=stride*sizeof(size_t); std::copy_n(regs, stride,"))
