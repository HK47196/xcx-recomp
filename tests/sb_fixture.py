"""Writes made-up event scripts (SB version 2) for the save generator's tests. No game data: the names and values are
the caller's.

    script(blocks, scrambled=False) -> bytes of a script whose one function tests `blocks`, each a list of
        (kind, id, value): evt_cond.begin(), one evt_cond.state(kind, id, value) per entry, evt_cond.exec()
    program({name: [(native, args...) or ('call', name, args...)]}, {entry number: name}) -> bytes of a script with
        these functions, and a _main_ that switches from the entry number to one of them; the argument ARG is the
        function's own first one
"""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'tools' / 'savegen'))
from sbv2dis import OPS  # noqa: E402

CODE, IDS, INTS, FIXEDS, STRINGS, FUNCTIONS, PLUGINS = range(7)
SECTIONS = 14
ARG = object()


def names(texts, scrambled):
    """A name section: 16-bit offsets from the table, then the texts, padded to four bytes and scrambled if asked."""
    table = 2 * len(texts)
    gap = -table % 4
    offs, body = [], b''
    for t in texts:
        offs.append(table + gap + len(body))
        body += t.encode('latin1') + b'\0'
    raw = b'\0' * gap + body
    raw += b'\0' * (-len(raw) % 4)
    if scrambled:       # the reader turns each big-endian word right by two bits from the end of the table
        raw = b''.join(struct.pack('>I', (v << 2 | v >> 30) & 0xFFFFFFFF) for v, in struct.iter_unpack('>I', raw))
    return struct.pack('<%dH' % len(offs), *offs) + raw, len(texts), 2


class Script:
    """The code and the pools of one script: op() adds an instruction, native() a call of the game's own functions."""

    def __init__(self):
        self.ids, self.ints, self.strings, self.natives = [], [], [], []
        self.code, self.functions = bytearray(), []

    @staticmethod
    def pool(values, v):
        if v not in values:
            values.append(v)
        return values.index(v)

    def op(self, name, arg=None):
        self.code.append(OPS.index(name))
        if arg is not None:
            self.code.append(arg)

    def push(self, v):
        if v is ARG:
            self.op('LD_ARG_0')
        elif v is False or v is True:
            self.op('LD_TRUE' if v else 'LD_FALSE')
        elif isinstance(v, str):
            self.op('POOL_STR', self.pool(self.strings, v))
        elif v <= 4:
            self.op('CONST_%d' % v)
        elif v < 256:
            self.op('CONST_I', v)
        else:
            self.op('POOL_INT', self.pool(self.ints, v))

    def native(self, name, *args):
        for v in args:
            self.push(v)
        self.push(len(args))
        self.op('PLUGIN', self.pool(self.natives, tuple(self.pool(self.ids, n) for n in name.split('.'))))

    def end(self, name, start):
        """The function `name` is the code from `start` on."""
        self.op('RET')
        self.functions.append((self.pool(self.ids, name), start, len(self.code) - 1))

    def file(self, scrambled=False):
        entries = {
            CODE: (bytes(self.code), 1, len(self.code)),
            IDS: names(self.ids, scrambled),
            # no entry size, as in the game's
            INTS: (struct.pack('<%dI' % len(self.ints), *self.ints), len(self.ints), 0),
            STRINGS: names(self.strings, scrambled),
            FUNCTIONS: (b''.join(struct.pack('<HHHHHHII', n, 0, 0, 0, 0, 0, a, b) for n, a, b in self.functions),
                        len(self.functions), 20),
            PLUGINS: (b''.join(struct.pack('<2H', *n) for n in self.natives), len(self.natives), 4),
        }
        at, body = 8 + 4 * SECTIONS, b''
        offs = []
        for k in range(SECTIONS):
            data, n, size = entries.get(k, (b'', 0, 4))
            offs.append(at + len(body))
            # a name table has to start on a word, and its section to end at the next one
            body += struct.pack('<3I', 12, n, size) + data + b'\0' * (-len(data) % 4)
        return b'SB  ' + bytes((2, 0, 2 if scrambled else 0, 0)) + struct.pack('<14I', *offs) + body


def script(blocks, scrambled=False):
    s = Script()
    for block in blocks:
        s.native('evt_cond.begin')
        for kind, i, value in block:
            s.native('evt_cond.state', value, i, kind)
        s.native('evt_cond.exec')
    s.end('main', 0)
    return s.file(scrambled)


def program(functions, entries=None):
    s, order = Script(), [*functions, '_main_']
    for name, body in functions.items():
        start = len(s.code)
        for what, *args in body:
            if what == 'call':
                for v in args[1:]:
                    s.push(v)
                s.push(len(args) - 1)
                s.op('CALL', order.index(args[0]))
            else:
                s.native(what, *args)
        s.end(name, start)
    if entries:
        start = len(s.code)
        s.native('fld_text.get_start_id')
        at, size = len(s.code), 6 + 8 * len(entries)
        s.op('SWITCH', len(entries))
        s.code += struct.pack('>i', size + 4 * len(entries))        # default: the RET at the end
        for k, number in enumerate(entries):
            s.code += struct.pack('>ii', number, size + 4 * k)
        assert len(s.code) == at + size
        for fn in entries.values():
            s.push(0)
            s.op('CALL', order.index(fn))
            s.op('RET')
        s.end('_main_', start)
    return s.file()
