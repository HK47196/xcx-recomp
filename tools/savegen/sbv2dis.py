"""Lists the game's event scripts (SB version 2, script/jp/*.sb): listing(data) gives one line per instruction, by
function. Our own code; the opcode numbers and operand sizes are facts of the file format.

Header: 'SB  ', u8 version, u8 -, u8 flags (bit 1: names obfuscated), u8 -, then 14 u32 section offsets: code, ids,
ints, fixeds, strings, functions, plugin imports, OC imports, function imports, statics, locals, sys attrs,
user attrs, debug symbols. Each section: {u32 entries offset (from the section), u32 count, u32 entry size}."""
import struct

OPS = ['NOP', 'CONST_0', 'CONST_1', 'CONST_2', 'CONST_3', 'CONST_4', 'CONST_I', 'CONST_I_W', 'POOL_INT', 'POOL_INT_W',
       'POOL_FIXED', 'POOL_FIXED_W', 'POOL_STR', 'POOL_STR_W', 'LD', 'ST', 'LD_ARG', 'ST_ARG', 'ST_ARG_OMIT',
       'LD_0', 'LD_1', 'LD_2', 'LD_3', 'ST_0', 'ST_1', 'ST_2', 'ST_3', 'LD_ARG_0', 'LD_ARG_1', 'LD_ARG_2', 'LD_ARG_3',
       'ST_ARG_0', 'ST_ARG_1', 'ST_ARG_2', 'ST_ARG_3', 'LD_STATIC', 'LD_STATIC_W', 'ST_STATIC', 'ST_STATIC_W',
       'LD_AR', 'ST_AR', 'LD_NIL', 'LD_TRUE', 'LD_FALSE', 'LD_FUNC', 'LD_FUNC_W', 'LD_PLUGIN', 'LD_PLUGIN_W',
       'LD_FUNC_FAR', 'LD_FUNC_FAR_W', 'MINUS', 'NOT', 'L_NOT', 'ADD', 'SUB', 'MUL', 'DIV', 'MOD', 'OR', 'AND',
       'R_SHIFT', 'L_SHIFT', 'EQ', 'NE', 'GT', 'LT', 'GE', 'LE', 'L_OR', 'L_AND', 'JMP', 'JPF', 'CALL', 'CALL_W',
       'CALL_IND', 'RET', 'NEXT', 'PLUGIN', 'PLUGIN_W', 'CALL_FAR', 'CALL_FAR_W', 'GET_OC', 'GET_OC_W', 'GETTER',
       'GETTER_W', 'SETTER', 'SETTER_W', 'SEND', 'SEND_W', 'TYPEOF', 'SIZEOF', 'SWITCH', 'INC', 'DEC', 'EXIT', 'BP']
W1 = {'CONST_I', 'POOL_INT', 'POOL_FIXED', 'POOL_STR', 'LD', 'ST', 'LD_ARG', 'ST_ARG', 'ST_ARG_OMIT', 'LD_STATIC',
      'ST_STATIC', 'LD_FUNC', 'LD_PLUGIN', 'LD_FUNC_FAR', 'CALL', 'PLUGIN', 'CALL_FAR', 'GET_OC', 'GETTER', 'SETTER',
      'SEND', 'SWITCH'}
SIZE = {op: (2 if op.endswith('_W') or op in ('JMP', 'JPF') else 1 if op in W1 else 0) for op in OPS}


class SB:
    def __init__(self, d):
        self.d = d
        if d[:4] != b'SB  ' or d[4] != 2:
            raise ValueError('not an SB version 2 script')
        self.flags = d[6]
        self.sec = struct.unpack_from('<14I', d, 8)

    def head(self, k, *sizes):
        """(section start, (entries offset, count, entry size)); an entry size not in `sizes`, or entries past the end
        of the file, is a ValueError."""
        s = self.sec[k]
        eo, n, es = struct.unpack_from('<3I', self.d, s)
        es = es or 4        # the game's scripts give the ints no size
        if sizes and (es not in sizes or s + eo + n * es > len(self.d)):
            raise ValueError('section %d of the script is out of shape' % k)
        return s, (eo, n, es)

    def names(self, k):
        s, (eo, n, es) = self.head(k, 2, 4)
        tab = s + eo
        ends = [o for o in self.sec if o > s]
        end = min(ends) if ends else len(self.d)
        beg = tab + n * es
        raw = bytearray(self.d[beg:end - (end - beg) % 4])
        if self.flags & 2:
            for i in range(0, len(raw), 4):
                v = struct.unpack_from('>I', raw, i)[0]
                struct.pack_into('>I', raw, i, ((v >> 2) | (v << 30)) & 0xffffffff)
        out = []
        for j in range(n):
            o = tab + struct.unpack_from('<H' if es == 2 else '<I', self.d, tab + es * j)[0] - beg
            e = raw.find(b'\0', o)
            out.append(raw[o:e].decode('latin1'))
        return out

    def u32s(self, k):
        s, (eo, n, es) = self.head(k, 4)
        return [struct.unpack_from('<I', self.d, s + eo + 4 * j)[0] for j in range(n)]

    def entries(self, k, fmt):
        s, (eo, n, es) = self.head(k, struct.calcsize(fmt))
        return [struct.unpack_from(fmt, self.d, s + eo + es * j) for j in range(n)]


def listing(d):
    """The listing of a script file's bytes."""
    sb = SB(d)
    ids = sb.names(1)
    strs = sb.names(4)
    ints = sb.u32s(2)
    # name id, -, args, locals, -, -, start, end
    funcs = [(f[0], f[2], f[3], f[6], f[7]) for f in sb.entries(5, '<HHHHHHII')]
    plugs = sb.entries(6, '<HH')                   # module id, function id (names in the id pool)
    cs, (ceo, _, csize) = sb.head(0)
    code = d[cs + ceo:cs + ceo + csize]
    out = []
    for f in sorted(funcs, key=lambda f: f[3]):
        st = f[3]
        end = min(f[4] + 1, len(code))
        out.append('\nfunc %s (args %d, locals %d) @%x' % (ids[f[0]] if f[0] < len(ids) else f[0], f[1], f[2], st))
        pc = st
        while pc < end:
            op = code[pc]
            name = OPS[op] if op < len(OPS) else 'OP_%02x' % op
            n = SIZE.get(name, 0)
            arg = int.from_bytes(code[pc + 1:pc + 1 + n], 'big') if n else None
            note = ''
            if name in ('JMP', 'JPF'):
                a = arg - 0x10000 if arg & 0x8000 else arg
                note = '-> %x' % (pc + a)
            elif name.startswith('POOL_STR') and arg < len(strs):
                note = repr(strs[arg])
            elif name.startswith('POOL_INT') and arg < len(ints):
                note = str(ints[arg])
            elif name.startswith(('PLUGIN', 'LD_PLUGIN')) and arg < len(plugs):
                m, fn = plugs[arg]
                note = '%s.%s' % (ids[m] if m < len(ids) else m, ids[fn] if fn < len(ids) else fn)
            elif name.startswith(('CALL', 'LD_FUNC')) and not name.startswith(('CALL_FAR', 'LD_FUNC_FAR', 'CALL_IND')):
                note = ids[funcs[arg][0]] if arg < len(funcs) and funcs[arg][0] < len(ids) else ''
            elif name.startswith(('GETTER', 'SETTER', 'SEND', 'GET_OC')) and arg is not None and arg < len(ids):
                note = ids[arg]
            out.append('  %04x  %-12s %s %s' % (pc, name, '' if arg is None else arg, note))
            if name == 'SWITCH':
                cnt = arg
                base = pc + 6
                dflt = struct.unpack_from('>i', code, base - 4)[0]
                out.append('        default -> %x' % (pc + dflt))
                for k in range(cnt):
                    v, dl = struct.unpack_from('>ii', code, base + 8 * k)
                    out.append('        case %d -> %x' % (v, pc + dl))
                pc = base + 8 * cnt
                continue
            pc += 1 + n
    return '\n'.join(out)
