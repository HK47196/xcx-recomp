"""recomp/vlocals.py's rewrite of one emitted function, on made-up functions: which registers go local, where the
syncs land (calls, rt_dispatch, rt_svc, returns, musttail returns, early returns inside a block), and which functions
keep every register in the Cpu (a call that passes the Cpu to a generator hook, inline asm, a form the rewrite does not
know)."""
import re
import sys
import unittest
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'recomp'))
import avatar_hair  # noqa: E402
import vlocals  # noqa: E402

HEAD = 'void f_7000001000(Cpu *c_) { Cpu *const c = rt_cpu_rebase(c_);'


def rw(body, k=vlocals.LOCALS):
    stats = Counter()
    out = vlocals.rewrite(HEAD + body + '\n}\n', k, stats)
    return out, stats


def mask(out):
    m = re.search(r'const unsigned VMASK = (0x[0-9a-f]+)u?;|const unsigned VMASK = (0);', out)
    return int(m.group(1) or m.group(2), 16) if m else None


class Rewrite(unittest.TestCase):
    def test_no_registers(self):
        out, stats = rw('\n    c->x[0] = 1; return;')
        self.assertEqual(out, HEAD + '\n    c->x[0] = 1; return;\n}\n')
        self.assertEqual(stats['v_local_functions'], 0)

    def test_one_register(self):
        out, stats = rw('\n    c->v[3] = c->v[3];\n    return;')
        self.assertEqual(mask(out), 1 << 3)
        self.assertIn('VSET(3, VGET(3))', out)
        self.assertIn('VSYNC_IN(3);', out)
        self.assertIn('{ VSYNC_OUT_D(3); return; }', out)
        self.assertEqual(stats['v_local_functions'], 1)

    def test_cap_keeps_most_used(self):
        # V0..V9 used 1..10 times: with K = 8 the two least used (V0, V1) stay in the Cpu
        body = ''.join(f'\n    c->v[{r}] = c->v[{r}];' * (r + 1) for r in range(10))
        out, stats = rw(body + '\n    return;')
        self.assertEqual(mask(out), sum(1 << r for r in range(2, 10)))
        self.assertEqual(stats['v_local_registers'], 8)
        out, _ = rw(body + '\n    return;', k=3)
        self.assertEqual(mask(out), (1 << 7) | (1 << 8) | (1 << 9))

    def test_read_only_register_is_not_stored(self):
        out, _ = rw('\n    c->v[1] = c->v[2];\n    return;')
        self.assertEqual(mask(out), (1 << 1) | (1 << 2))
        self.assertIn('VSYNC_OUT_D(1);', out)
        self.assertNotIn('VSYNC_OUT_D(2);', out)

    def test_syncs_around_calls(self):
        for call in ('f_7000002000(c);', 'rt_dispatch(c);', 'rt_svc(c, 0x1u, 0x7000001004ull);',
                     'rt_spin_gate(c, 0x7000001000ull);'):
            with self.subTest(call=call):
                out, stats = rw(f'\n    c->v[4] = c->v[5];\n    {call}\n    c->v[5] = c->v[4];\n    return;')
                self.assertIn('{ VSYNC_OUT_D(4); VSYNC_OUT_D(5); ' + call + ' VSYNC_IN(4); VSYNC_IN(5); vd_ = 0; }',
                              out)
                self.assertEqual(stats['v_call_syncs'], 1)

    def test_callee_saved_registers_reload_too(self):
        # V8-V15: AAPCS64 keeps only their low halves across a call, so they reload like the others
        out, _ = rw('\n    c->v[9] = c->v[12];\n    f_7000002000(c);\n    c->v[12] = c->v[9];\n    return;')
        self.assertEqual(mask(out), (1 << 9) | (1 << 12))
        self.assertIn('{ VSYNC_OUT_D(9); VSYNC_OUT_D(12); f_7000002000(c); VSYNC_IN(9); VSYNC_IN(12); vd_ = 0; }', out)

    def test_musttail_return(self):
        out, stats = rw('\n    c->v[6] = c->v[6];\n    __attribute__((musttail)) return f_7000002000(c);')
        self.assertIn('{ VSYNC_OUT_D(6); __attribute__((musttail)) return f_7000002000(c); }', out)
        self.assertEqual(stats['v_call_syncs'], 0)   # a tail call is an exit: stored, never reloaded
        self.assertEqual(stats['v_exit_syncs'], 1)

    def test_early_returns(self):
        body = ('\n    c->v[7] = c->v[7];\n    if (c->x[0]) { return; }\n    if (c->x[1]) { c->x[2] = 0; return; }'
                '\n    f_7000002000(c);\n    return;')
        out, stats = rw(body)
        self.assertEqual(stats['v_exit_syncs'], 3)
        self.assertIn('{ { VSYNC_OUT_D(7); return; } }', out)
        self.assertEqual(out.count('VSYNC_OUT_D(7);'), 5)   # 3 returns, the call, the fall-off-the-end store

    def test_helper_registers(self):
        out, _ = rw('\n    fp_op_s(c, 0, 5, 6, 7);\n    sl_ldm(c, 1, 2, 3, 1, 30, c->x[0]);\n    return;')
        # fp_op_s writes d = 5 and reads 6, 7; sl_ldm writes t..t+3, wrapping: 30, 31, 0, 1
        self.assertEqual(mask(out), sum(1 << r for r in (5, 6, 7, 30, 31, 0, 1)))
        for r in (5, 30, 31, 0, 1):
            self.assertIn(f'VSYNC_OUT_D({r});', out)
        for r in (6, 7):
            self.assertNotIn(f'VSYNC_OUT_D({r});', out)

    def test_hook_keeps_registers_in_cpu(self):
        for call in ('region_set_current(c);', 'rt_native_ui_hook(0x5u, c);', 'some_hook((Cpu *)c);',
                     'some_hook(c_);'):
            with self.subTest(call=call):
                out, stats = rw(f'\n    c->v[1] = c->v[2];\n    {call}\n    return;')
                self.assertEqual(mask(out), 0)
                self.assertNotIn('VSYNC', out)
                self.assertEqual(stats['v_hook_functions'], 1)

    def test_hook_reading_registers_only_is_not_foreign(self):
        out, stats = rw('\n    c->v[1] = c->v[2];\n    some_hook(c->x[0], c->x[1]);\n    return;')
        self.assertEqual(stats['v_hook_functions'], 0)
        self.assertEqual(mask(out), (1 << 1) | (1 << 2))

    def test_the_per_bone_hair_hook_keeps_the_loop_in_locals(self):
        # it runs for every bone of every skinned model, mod or not: passing the Cpu there would slow every scene
        out, stats = rw(f'\n    c->v[1] = c->v[2];\n    {avatar_hair.AFTER[avatar_hair.IBIND]}\n    return;')
        self.assertEqual(stats['v_hook_functions'], 0)
        self.assertEqual(mask(out), sum(1 << n for n in (1, 2, 3, 4, 6)))
        self.assertNotIn('c->v[', out.split('avatar_hair_binds', 1)[1])

    def test_inline_asm_keeps_registers_in_cpu(self):
        # recomp/lifter.py emit_asm_batch loads and stores the V registers it names in c->v itself (the first form);
        # foreign() sees no call in an asm operand ("r"(c)), so only the asm rule keeps these registers in the Cpu
        for asm in ('__asm__ volatile("ldr q3, [%0, #560]\\n\\t.inst 0x4e231c62\\n\\tstr q2, [%0, #544]" :: "r"(c)'
                    ' : "v2", "v3", "cc", "memory");',
                    '__asm__ volatile("ldr q3, [%0, #560]" :: "r"(c->v) : "v3", "memory");'):
            with self.subTest(asm=asm):
                out, stats = rw(f'\n    c->v[1] = c->v[2];\n    {asm}\n    return;')
                self.assertEqual(mask(out), 0)
                self.assertNotIn('VSYNC', out)
                self.assertEqual(stats['v_asm_functions'], 1)
                self.assertEqual(stats['v_hook_functions'], 0)

    def test_unknown_forms_keep_registers_in_cpu(self):
        for body in ('\n    ((struct q *)&c->v[3])[0] = 0;', '\n    uint8_t *p = (uint8_t *)&c->v[3]; (void)p;',
                     '\n    fp_op_s(c, 0, c->x[0], 6, 7);'):
            with self.subTest(body=body):
                out, stats = rw(body + '\n    return;')
                self.assertEqual(mask(out), 0)
                self.assertEqual(stats['v_unsupported_functions'], 1)

    def test_k_zero_is_not_a_rewrite(self):
        # gen.py skips the rewrite when K is 0; rewrite itself with K = 0 keeps nothing local
        out, _ = rw('\n    c->v[1] = c->v[1];\n    return;', k=0)
        self.assertEqual(mask(out), 0)

    def test_three_functions(self):
        text = ''.join(f'void f_70000010{i}0(Cpu *c_) {{ Cpu *const c = rt_cpu_rebase(c_);\n    c->v[{i}] = c->v[{i}];'
                       f'\n    return;\n}}\n' for i in range(3))
        stats = Counter()
        out = vlocals.rewrite(text, vlocals.LOCALS, stats)
        self.assertEqual(stats['v_local_functions'], 3)
        self.assertEqual(re.findall(r'VMASK = (0x[0-9a-f]+)u', out), ['0x1', '0x2', '0x4'])


class Helpers(unittest.TestCase):
    def test_helpers_match_simd_h(self):
        """HELPERS lists every VCTX helper of runtime/simd.h with its parameters, in order."""
        text = (ROOT / 'runtime' / 'simd.h').read_text(encoding='utf-8')
        found = {}
        for m in re.finditer(r'\bSI void (\w+)\(VCTX,([^)]*)\)', text):
            found[m.group(1)] = [p.split()[-1] for p in m.group(2).replace('\n', ' ').split(',')]
        self.assertEqual(found, vlocals.HELPERS)


if __name__ == '__main__':
    unittest.main(verbosity=2)
