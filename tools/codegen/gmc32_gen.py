"""GM Connected with 32 teams: builds online/client/gm-connected/gmc32_patched.gen.cpp from the recompiled game code.

The game's league code (Season, Be a GM and GM Connected share it) has room for 30 NHL teams. The Puck Peak
Legacy Updater's PS3 game patch (documentation/online/gmc-32-teams.md) changes single instructions to give it 32; the same
code is in the Xbox 360 build with the same object layouts, so tools/codegen/gmc32_sites.py lists the same changes at
this build's addresses. A recompiled function cannot be patched an instruction at a time, so this copies
each function that has a change out of generated/default/*.cpp (the recompiler's output: one C++ statement
group per instruction, under a comment with the instruction), changes those instructions and emits the copy
as the function itself (a REX_FUNC with the same name replaces the generated one, which stays reachable as
__imp__sub_X).

Every change checks the instruction it replaces: a different game build or recompiler output stops the
script instead of patching the wrong thing.

    python tools/codegen/gmc32_gen.py [--generated generated/default] [--out online/client/gm-connected/gmc32_patched.gen.cpp]
"""
import argparse
import bisect
import pathlib
import re
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import gmc32_sites  # noqa: E402

FUNC_RE = re.compile(r"^DEFINE_REX_FUNC\(sub_([0-9A-F]{8})\) \{")
LABEL_RE = re.compile(r"^loc_([0-9A-F]{8}):")


def index_functions(gen):
    """{function address: (file, first line index)} for every generated function."""
    out = {}
    for f in sorted(gen.glob("nhllegacy_recomp.*.cpp")):
        for n, line in enumerate(f.read_text(encoding="utf-8", errors="replace").splitlines()):
            m = FUNC_RE.match(line)
            if m:
                out[int(m.group(1), 16)] = (f, n)
    return out


def function_lines(path, first, cache={}):
    if path not in cache:
        cache[path] = path.read_text(encoding="utf-8", errors="replace").splitlines()
    lines = cache[path]
    end = first + 1
    while lines[end] != "}":
        end += 1
    return lines[first:end + 1]


def split_insns(func, lines):
    """[(address or None, [lines])]: the prologue (None), then each label / instruction group in order."""
    groups, addr, cur = [(None, [])], func, None
    for line in lines[1:-1]:
        s = line.strip()
        m = LABEL_RE.match(line)
        if m:
            addr = int(m.group(1), 16)
            groups.append((None, [line]))
            continue
        if s.startswith("// ") and not s.startswith("// ---"):
            groups.append((addr, [line]))
            addr += 4
            continue
        groups[-1][1].append(line)
    return groups


def literal_re(value):
    return re.compile(r"(?<![\w.])" + re.escape(str(value)) + r"(?![\w.])")


def client_sources(root):
    for folder in ("offline", "online/client", "shared"):
        yield from (root / folder).rglob("*.cpp")


def overridden(root, out):
    """Game functions another source file already replaces (REX_FUNC(sub_X)): the patched copy of one is
    gmc32_sub_X, which that file calls in place of __imp__sub_X."""
    # REX_FUNC(sub_X), or a macro that makes one: GMC_TRACE_B(sub_X, ...) at the start of a line
    rx = re.compile(r"(?:REX_FUNC\(|^[ \t]*[A-Z][A-Z0-9_]*\()sub_([0-9A-F]{8})\b", re.M)
    found = set()
    for f in client_sources(root):
        if f.resolve() != out.resolve():
            found |= {int(h, 16) for h in rx.findall(f.read_text(encoding="utf-8", errors="replace"))}
    return found


def apply(func, lines, changes, name=None):
    groups = split_insns(func, lines)
    by_addr = {a: k for k, (a, _) in enumerate(groups) if a is not None}
    for ch in changes:
        if ch.kind == "probe":  # dev: log the function's first call (NHL_GMC32_PROBE=1)
            k = by_addr[func]
            addr, body = groups[k]
            groups[k] = (addr, [f"	nhl_gmc32_probe(0x{func:08X});"] + body)
            continue
        k = by_addr.get(ch.addr)
        if k is None:
            raise SystemExit(f"{ch.addr:08X}: no instruction there in sub_{func:08X}")
        addr, body = groups[k]
        asm = body[0].strip()[3:]
        if asm != ch.asm:
            raise SystemExit(f"{ch.addr:08X}: expected '{ch.asm}', the code has '{asm}'")
        note = f"\t// [gmc32] {ch.why}" if ch.why else "\t// [gmc32]"
        if ch.kind == "imm":
            code = "\n".join(body[1:])
            hits = literal_re(ch.old).findall(code)
            if len(hits) != 1:
                raise SystemExit(f"{ch.addr:08X} '{asm}': {len(hits)} literals {ch.old} in {code!r}")
            code = literal_re(ch.old).sub(lambda _m: f"({ch.new})", code)
            groups[k] = (addr, [body[0], note] + code.split("\n"))
        elif ch.kind == "replace":  # the instruction's C++ replaced by ours
            groups[k] = (addr, [body[0], note] + ["\t" + l for l in ch.new.split("\n")])
        elif ch.kind == "before":  # ours, then the instruction
            groups[k] = (addr, [note] + ["\t" + l for l in ch.new.split("\n")] + body)
        elif ch.kind == "after":
            groups[k] = (addr, body + [note] + ["\t" + l for l in ch.new.split("\n")])
        else:
            raise SystemExit(f"unknown change kind {ch.kind}")
    out = [f'extern "C" REX_FUNC({name or f"sub_{func:08X}"}) {{']
    for _, body in groups:
        out += body
    return out + ["}"]


def main():
    root = pathlib.Path(__file__).resolve().parents[2]
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--generated", default=str(root / "generated" / "default"))
    ap.add_argument("--out", default=str(root / "online/client/gm-connected" / "gmc32_patched.gen.cpp"))
    args = ap.parse_args()
    funcs = index_functions(pathlib.Path(args.generated))
    starts = sorted(funcs)
    by_func = {}
    for ch in gmc32_sites.changes():
        func = starts[bisect.bisect_right(starts, ch.addr) - 1]  # the function the instruction is in
        by_func.setdefault(func, []).append(ch)
    text = ["// GENERATED by tools/codegen/gmc32_gen.py from tools/codegen/gmc32_sites.py - do not edit.",
            "// GM Connected with 32 teams: the game's functions with the changed instructions (documentation/online/gmc-32-teams.md).",
            "",
            '#include "generated/default/nhllegacy_init.h"',
            '#include "online/client/gm-connected/gmc32.h"',
            '#include "online/client/gm-connected/gmc_perf.h"',
            '#include "shared/performance/roster_query.h"',
            '#include "offline/mods/mods.h"',
            "",
            "#pragma clang diagnostic ignored \"-Wunused-label\"",
            ""]
    total = 0
    taken = overridden(root, pathlib.Path(args.out))
    for func in sorted(by_func):
        path, first = funcs[func]
        if func in taken and all(ch.kind == "probe" for ch in by_func[func]):
            continue  # a dev probe of a function replaced elsewhere: left out
        name = f"gmc32_sub_{func:08X}" if func in taken else None
        if name:
            print(f"sub_{func:08X} is replaced elsewhere in the client: it must call {name} (not __imp__sub_{func:08X})")
        lines = apply(func, function_lines(path, first), by_func[func], name)
        # Strip the recompiler's spaces after operandless mnemonics for new copies only.
        if any(ch in gmc32_sites.STAGES["performance"] for ch in by_func[func]):
            lines = [line.rstrip() for line in lines]
        text += lines + [""]
        total += len(by_func[func])
    pathlib.Path(args.out).write_text("\n".join(text) + "\n", encoding="utf-8", newline="\n")
    print(f"{total} changes in {len(by_func)} functions -> {args.out}")


if __name__ == "__main__":
    main()
