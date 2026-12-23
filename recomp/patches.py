"""Code patch table for the generator: guest instructions replaced in the lifted C, switchable at run time.

Lifted code cannot be byte-patched when the game runs, so a patch is applied when the C is generated. A patch file
(gen.py --patches) has two kinds of lines; `#` starts a comment, fields are separated by whitespace:

  set  <name> <env> <default>               a patch set: a run-time switch <env>=0/1, <default> when it is unset
  site <set> <module> <address> <original> <replacement> [<replacement> ...]

  spin <module> <head> <back-edge> [<back-edge> ...]

<address> is a module offset (hex), <original> the instruction word the module has there (checked; a mismatch stops
the generator), each <replacement> an instruction word (hex) or `@page:x<n>`, which is `adrp x<n>, <patch page>`
encoded for the site's address. The patch page is the first 4 KiB page after main's image (layout.py leaves the rest
of the 2 MiB-aligned module slot free); the runtime commits it and owns its contents.

The replacement words are lifted at the site's address in place of the original instruction, and the generated C reads
`if (rt_patch_on[<set>]) { replacement } else { original }`: one byte load and a branch per executed site. Several
sets may patch one address (cheats that write different values there): `if (a) {..} else if (b) {..} else {..}`, the
first set in file order wins. The original may be any instruction but br, blr and ret; a replacement's last word may be
a bl (lifted with the site's return address), a b or b.cond / cbz / tbz (its target joins the function's labels when
inside it), a ret, or a br (through rt_dispatch, as an unlisted br: how a site reaches a host function whose
synthetic address a patch-page slot holds, runtime/sim_online.c); earlier words must not branch. Every alternative of a site writes the same flags. The generator
writes patches.h (set names, switches, the page address) next to layout.h for the runtime.

A replacement word `<word>@<index>` is a b, b.cond, cbz / cbnz or tbz / tbnz to word <index> of the same replacement
(0 its first word; the word count: past the replacement, to the instruction after the site), whatever offset the word
encodes: a cheat's code cave, inlined at its call site, keeps its own branches (tools/cheats.py). Such an alternative
is self-contained: its flag-setting words and the conditions that read them use c->nzcv as the guest does, not the
function's flags (recomp/flags.py), so the flags of the code around the site stay as the original leaves them. The
original must neither read nor write flags then, and no word of the alternative may branch out of it but the last.

A replacement token may also be an allow-listed scalar float32 helper call (runtime/patch_math.h, mixed freely with
ARM64 words; each call counts as one replacement slot for `<word>@<index>` branch indices and writes scalar
destination(s) through FP_SETS, clearing bits 32..127 of each destination V register like an AArch64 scalar FP
instruction):

  @c:s<D>=<name>(<arg>,...)         1-output helper -> FP_SETS(D, rt_<name>(...));
  @c:s<D0>,s<D1>=<name>(<arg>,...)  2-output helper -> { RtPairF32 _r = rt_<name>(...); ... } (D0 != D1)

where each s<N> is s0..s31 and each <arg> is either s<N> or a 4-byte aligned patch-page slot `p+0x<hex>` (0..0xffc).
Allow-listed helpers (PATCH_HELPERS):

  ema_keep(d, scale)                retention d^scale (0-ULP at scale == 1.0, preserves outside (0, 1))
  ema_gain(g, scale)                target gain 1 - (1 - g)^scale (cancellation-safe; preserves outside (0, 1))
  ema_pair(d, scale)                retention-first pair: (keep = d^scale, gain = 1 - keep); use ema_gain for
                                    small-gain sites that need cancellation-safe gain accuracy
  ema_keep_dt30(d, dt, w_orig)      d^(30*dt), returning w_orig at float32 dt*30 == 1.0, 0 on dt/d <= 0, 1 on d >= 1

A `spin` line names a spin wait found by tools/spin_waits.py: a loop with head <head> that only another thread can end,
and the direct branches back to it (module offsets). Each back-edge (checked: a b, b.cond, cbz / cbnz or tbz / tbnz to
<head>) is lifted as `rt_spin_gate(c, <head>); goto <head>`, which keeps every register and only adds time
(runtime/kernel.c kern_spin_gate).
"""
import re
from pathlib import Path

PAGE = 0x1000
# Allow-listed scalar float32 patch helpers (runtime/patch_math.h): name -> (num_results, num_args).
PATCH_HELPERS = {
    'ema_keep': (1, 2),
    'ema_gain': (1, 2),
    'ema_pair': (2, 2),
    'ema_keep_dt30': (1, 3),
}
_CALL_RE = re.compile(r'^@c:([^=]+)=([a-z][a-z0-9_]*)\(([^)]+)\)$')
_SREG_RE = re.compile(r'^s(0|[1-9]|[12][0-9]|3[01])$')
_PAGE_F32_RE = re.compile(r'^p\+0x([0-9a-fA-F]+)$')


class PatchError(ValueError):
    pass


def parse_call(token, where=''):
    """Parse an allow-listed @c:dst=name(args) call into an immutable, picklable tuple, or raise PatchError."""
    m = _CALL_RE.fullmatch(token)
    if not m:
        raise PatchError(f'{where}: cannot parse helper call {token!r}')
    dst_text, name, arg_text = m.groups()
    if name not in PATCH_HELPERS:
        raise PatchError(f'{where}: unknown helper {name!r} in {token!r}')
    n_out, n_in = PATCH_HELPERS[name]
    dsts = []
    for raw in dst_text.split(','):
        dm = _SREG_RE.fullmatch(raw)
        if not dm:
            raise PatchError(f'{where}: bad destination register {raw!r} in {token!r}')
        dsts.append(int(dm.group(1)))
    if len(dsts) != n_out:
        raise PatchError(f'{where}: helper {name!r} takes {n_out} destination(s), got {len(dsts)} in {token!r}')
    if len(set(dsts)) != len(dsts):
        raise PatchError(f'{where}: destination registers must be distinct in {token!r}')
    args = []
    for raw in arg_text.split(','):
        if am := _SREG_RE.fullmatch(raw):
            args.append(('s', int(am.group(1))))
        elif pm := _PAGE_F32_RE.fullmatch(raw):
            off = int(pm.group(1), 16)
            if not (0 <= off <= 0xFFC and off % 4 == 0):
                raise PatchError(f'{where}: patch-page offset {off:#x} out of aligned 0..0xffc range in {token!r}')
            args.append(('page_f32', off))
        else:
            raise PatchError(f'{where}: bad helper argument {raw!r} in {token!r}')
    if len(args) != n_in:
        raise PatchError(f'{where}: helper {name!r} takes {n_in} argument(s), got {len(args)} in {token!r}')
    return ('call', name, tuple(dsts), tuple(args))


def resolve_call(op, page):
    """Resolve any ('page_f32', off) arguments inside a call tuple to ('page_addr', page + off)."""
    _, name, dsts, args = op
    resolved = tuple(('page_addr', page + v) if k == 'page_f32' else (k, v) for k, v in args)
    return ('call', name, dsts, resolved)


def emit_call_c(op):
    """Lower a resolved ('call', name, dsts, args) tuple to one C statement (zero Cpu *c, V-locals safe)."""
    _, name, dsts, args = op
    parts = []
    for arg in args:
        kind, value = arg
        if kind == 's':
            parts.append(f'VSF32({value})')
        elif kind == 'page_addr':
            parts.append(f'rt_patch_load_f32({value:#x}ull)')
        else:
            raise PatchError(f'unresolved helper argument {arg!r}')
    args_c = ', '.join(parts)
    if len(dsts) == 1:
        return f'FP_SETS({dsts[0]}, rt_{name}({args_c}));'
    if len(dsts) == 2:
        return f'{{ RtPairF32 _r = rt_{name}({args_c}); FP_SETS({dsts[0]}, _r.a); FP_SETS({dsts[1]}, _r.b); }}'
    raise PatchError(f'unsupported helper output count {len(dsts)} for {name!r}')


def adrp(pc, target, rd):
    imm = (target >> 12) - (pc >> 12)
    if not -(1 << 20) <= imm < (1 << 20):
        raise PatchError(f'{pc:#x}: patch page {target:#x} out of ADRP range')
    imm &= 0x1FFFFF
    return 0x90000000 | (imm & 3) << 29 | (imm >> 2) << 5 | rd


class Table:
    """sets: [(name, env, default)]; sites: {module: {offset: [(set index, [word | ('page', reg) | ('call', ...)],
    original)]}} (the alternatives of a site in file order); page."""

    def __init__(self, sets=(), sites=None, page=0, spins=None):
        self.sets = list(sets)
        self.sites = sites or {}
        self.page = page
        self.spins = spins or {}   # {module: {back-edge offset: head offset}}

    def spins_for(self, name, base):
        """{absolute back-edge address: absolute head address}."""
        return {base + b: base + h for b, h in self.spins.get(name, {}).items()}

    def for_module(self, name, base):
        """{absolute address: [(set index, [words])]} with @page and @c: page slots resolved; a word with @<index>
        stays ('to', word, index)."""
        out = {}
        for off, alts in self.sites.get(name, {}).items():
            a = base + off
            def resolve(w):
                if isinstance(w, tuple):
                    if w[0] == 'page':
                        return adrp(a, self.page, w[1])
                    if w[0] == 'call':
                        return resolve_call(w, self.page)
                return w
            out[a] = [(k, [resolve(w) for w in repl]) for k, repl, _ in alts]
        return out


def load(path, mods):
    """Table from a patch file; mods is layout() output [(name, base, size)]."""
    sets, index, sites, spins = [], {}, {}, {}
    bases = {n: (b, s) for n, b, s in mods}
    for no, raw in enumerate(Path(path).read_text().splitlines(), 1):
        f = raw.split('#', 1)[0].split()
        if not f:
            continue
        where = f'{path}:{no}'
        if f[0] == 'set' and len(f) == 4:
            if f[1] in index:
                raise PatchError(f'{where}: set {f[1]} defined twice')
            index[f[1]] = len(sets)
            sets.append((f[1], f[2], int(f[3])))
        elif f[0] == 'site' and len(f) >= 6:
            if f[1] not in index:
                raise PatchError(f'{where}: unknown set {f[1]}')
            if f[2] not in bases:
                raise PatchError(f'{where}: module {f[2]} not in the layout')
            off, orig = int(f[3], 16), int(f[4], 16)
            repl = []
            for w in f[5:]:
                if w.startswith('@page:x'):
                    repl.append(('page', int(w[7:])))
                elif w.startswith('@c:'):
                    repl.append(parse_call(w, where))
                elif '@' in w:   # <branch>@<index>: a branch to word <index> of this replacement
                    word, to = w.split('@')
                    word, to = int(word, 16), int(to)
                    if branch_target(word, 0) is None:
                        raise PatchError(f'{where}: {word:08x}@{to} is not a b, b.cond, cbz / cbnz or tbz / tbnz')
                    repl.append(('to', word, to))
                else:
                    repl.append(int(w, 16))
            for w in repl:
                if isinstance(w, tuple) and w[0] == 'to' and not 0 <= w[2] <= len(repl):
                    raise PatchError(f'{where}: {w[1]:08x}@{w[2]} branches past the end of the replacement')
            alts = sites.setdefault(f[2], {}).setdefault(off, [])
            if any(k == index[f[1]] for k, _, _ in alts):
                raise PatchError(f'{where}: {f[2]}+{off:#x} patched twice by set {f[1]}')
            if alts and alts[0][2] != orig:
                raise PatchError(f'{where}: {f[2]}+{off:#x} expects {orig:08x}, an earlier line {alts[0][2]:08x}')
            alts.append((index[f[1]], repl, orig))
        elif f[0] == 'spin' and len(f) >= 4:
            if f[1] not in bases:
                raise PatchError(f'{where}: module {f[1]} not in the layout')
            mod, head = spins.setdefault(f[1], {}), int(f[2], 16)
            for b in f[3:]:
                b = int(b, 16)
                if b in mod:
                    raise PatchError(f'{where}: {f[1]}+{b:#x} is a back-edge twice')
                mod[b] = head
        else:
            raise PatchError(f'{where}: cannot parse {raw!r}')
    base, size = bases['main'][0], bases['main'][1]
    page = (base + size + PAGE - 1) & ~(PAGE - 1)
    nxt = min((b for _, b, _ in mods if b > base), default=None)
    if nxt is not None and page + PAGE > nxt:
        raise PatchError(f'no room for the patch page after main ({page:#x})')
    return Table(sets, sites, page, spins)


def check(table, mod, name):
    """Stops on a site whose original word differs from the module's."""
    for off, [(_, _, want), *_] in table.sites.get(name, {}).items():
        a = mod.base + off
        if not mod.in_text(a):
            raise PatchError(f'{name}+{off:#x}: patch site outside .text')
        have = mod.word(a)
        if have != want:
            raise PatchError(f'{name}+{off:#x}: module has {have:08x}, the patch expects {want:08x}')
    for b, head in table.spins.get(name, {}).items():
        a = mod.base + b
        if not mod.in_text(a) or branch_target(mod.word(a), a) != mod.base + head:
            raise PatchError(f'{name}+{b:#x}: not a direct branch to the spin wait head {name}+{head:#x}')


def branch_target(w, a):
    """Target of the direct branch w at a (b, b.cond, cbz / cbnz, tbz / tbnz), or None."""
    if w >> 26 == 0x05:
        return a + ((((w & 0x3FFFFFF) ^ 0x2000000) - 0x2000000) << 2)
    if w & 0xFF000010 == 0x54000000 or w & 0x7E000000 == 0x34000000:
        return a + ((((w >> 5) & 0x7FFFF) ^ 0x40000) - 0x40000 << 2)
    if w & 0x7E000000 == 0x36000000:
        return a + ((((w >> 5) & 0x3FFF) ^ 0x2000) - 0x2000 << 2)
    return None


def call_targets(table, name, base):
    """The absolute targets of the bl words of module name's replacements: function starts the game itself may never
    call (a cheat's code cave calls one), which discovery has to know."""
    out = set()
    for a, alts in table.for_module(name, base).items():
        for _, words in alts:
            for w in words:
                if isinstance(w, int) and w >> 26 == 0x25:
                    out.add(a + ((((w & 0x3FFFFFF) ^ 0x2000000) - 0x2000000) << 2))
    return sorted(out)


def header_text(table, marker):
    lines = [f'// {marker}: code patch sets, generated by recomp/gen.py --patches. Do not edit or commit.',
             '#pragma once', '', f'#define RT_PATCH_COUNT {len(table.sets)}',
             f'#define RT_PATCH_PAGE {table.page:#x}ull',
             '// X(index, name, env switch, default)',
             '#define RT_PATCH_SETS(X) ' + ' '.join(f'X({i}, {n}, "{e}", {d})' for i, (n, e, d) in
                                                    enumerate(table.sets)), '']
    return '\n'.join(lines)
