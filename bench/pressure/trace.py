"""Instrument a private header copy. The timing binary never uses it."""
from pathlib import Path
import shutil
import sys

root = Path(sys.argv[2]) / "rexc"
source = Path(sys.argv[1]) / "rexc"
shutil.copytree(source, root, dirs_exist_ok=True)
# Published baselines predate the engine directory and thread extraction.
engine = Path("detail/engine") if (source / "detail/engine").is_dir() else Path("detail")
threads = "threads.hh" if (source / engine / "threads.hh").exists() else "large.hh"


def insert(file, *changes):
    path = root / engine / file
    code = path.read_text()
    for needle, replacement in changes:
        # Mixed byte/scalar programs also copy delayed scalar threads.
        expected = 2 if (file == threads and "cursor.delay" in code
                         and needle.startswith("std::copy_n")) else 1
        assert code.count(needle) == expected, (file, needle)
        code = code.replace(needle, replacement)
    path.write_text(code)


insert("lazy.hh",
       ("namespace rexc::detail {", """namespace rexc::detail {
        inline size_t visits=0, copies=0, copied=0, steps=0, built=0, fallback=0, fallback_at=0, resume_at=0;
        """),
       ("auto c = static_cast<Byte>(s[pos]);", "++steps; auto c = static_cast<Byte>(s[pos]);"),
       ("ix = static_cast<std::uint16_t>(++cache.transitions);", "ix = ++cache.transitions; ++built;"),
       ("resume->pos = pos;", "resume->pos = pos; ++fallback; fallback_at=pos;"))
insert("run.hh",
       ("runner.pos = resume->pos;", "runner.pos = resume->pos; resume_at = runner.pos;"),
       ("constexpr bool visit(int pc, size_t* regs) {", "constexpr bool visit(int pc, size_t* regs) { ++visits;"),
       ("std::copy_n(regs, stride,", "++copies; copied+=stride*sizeof(size_t); std::copy_n(regs, stride,"))
insert(threads,
       ("if (seen[pc] != pos + 1)", "++visits; if (seen[pc] != pos + 1)"),
       ("std::copy_n(regs, stride,", "++copies; copied+=stride*sizeof(size_t); std::copy_n(regs, stride,"))
