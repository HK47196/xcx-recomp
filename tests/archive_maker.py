"""Writes archives for the reader's tests (tests/mod_archive_test.py), crafted ones too: stored RAR 4 and RAR 5 files,
7z files, and zips whose headers say what the test wants them to. Nothing here compresses for RAR: libarchive's own test archives
(deps/libarchive/pristine/libarchive/test) cover that.
"""
import lzma
import struct
import zlib

SIG4 = b'Rar!\x1a\x07\x00'
SIG5 = b'Rar!\x1a\x07\x01\x00'


def vint(n):
    out = b''
    while True:
        b, n = n & 0x7F, n >> 7
        if not n:
            return out + bytes([b])
        out += bytes([b | 0x80])


def head5(body):
    body = vint(len(body)) + body
    return struct.pack('<I', zlib.crc32(body)) + body


def rar5(files, main_flags=0, extra=None, size=None):
    """files: [(name, data or None for a folder)]. size: the unpacked size every file claims. extra: {name: an extra
    area's bytes}. """
    out = [SIG5, head5(vint(1) + vint(0) + vint(main_flags))]   # (a list: 100,000 entries)
    for name, data in files:
        raw = name if isinstance(name, bytes) else name.encode()
        more = (extra or {}).get(name, b'')
        flags = 2 | (1 if more else 0)
        body = vint(2) + vint(flags) + (vint(len(more)) if more else b'') + vint(len(data or b''))
        body += vint(1 if data is None else 4) + vint(len(data or b'') if size is None else size) + vint(0o40755 if data is None else 0o100644)
        body += (b'' if data is None else struct.pack('<I', zlib.crc32(data))) + vint(0) + vint(1)
        out += [head5(body + vint(len(raw)) + raw + more), data or b'']
    return b''.join(out) + head5(vint(5) + vint(0) + vint(0))


def head4(body):
    return struct.pack('<H', zlib.crc32(body) & 0xFFFF) + body


def rar4(files, main_flags=0, file_flags=0, size=None):
    """file_flags: for every file, or {name: flags}."""
    out = SIG4 + head4(struct.pack('<BHH6x', 0x73, main_flags, 13))
    for name, data in files:
        raw = name if isinstance(name, bytes) else name.encode()
        body, attr = data or b'', 0o40755 if data is None else 0o100644
        flags = 0x8000 | (file_flags.get(name, 0) if isinstance(file_flags, dict) else file_flags) | (0xE0 if data is None else 0)
        out += head4(struct.pack('<BHHIIBIIBBHI', 0x74, flags, 32 + len(raw), len(body), len(body) if size is None else size, 3,
                                 zlib.crc32(body), 0x5A210000, 20, 0x30, len(raw), attr) + raw) + body
    return out + head4(struct.pack('<BHH', 0x7B, 0x4000, 7))


def zip_raw(files, disk=0):
    """files: [dict(name=bytes, data=bytes, and maybe flags, method, crc, size, mode)]: a zip as crafted."""
    out, cd = b'', b''
    for f in files:
        data, name = f.get('data', b''), f['name']
        flags, method = f.get('flags', 0x800), f.get('method', 0)
        body = data
        if method == 8:
            c = zlib.compressobj(9, zlib.DEFLATED, -15)
            body = c.compress(data) + c.flush()
        crc, size = f.get('crc', zlib.crc32(data)), f.get('size', len(data))
        head = struct.pack('<HHHHHIII', 20, flags, method, 0, 0x5A21, crc, len(body), size)
        cd += (struct.pack('<IH', 0x02014B50, 3 << 8 | 20) + head + struct.pack('<HHHHHII', len(name), 0, 0, 0, 0,
               f.get('mode', 0o100644) << 16, len(out)) + name)
        out += struct.pack('<I', 0x04034B50) + head + struct.pack('<HH', len(name), 0) + name + body
    return out + cd + struct.pack('<IHHHHIIH', 0x06054B50, disk, disk, len(files), len(files), len(cd), len(out), 0)


SIG7 = b"7z\xbc\xaf'\x1c"
LZMA2 = [{'id': lzma.FILTER_LZMA2, 'preset': 6}]
IDS7 = {lzma.FILTER_LZMA1: b'\x03\x01\x01', lzma.FILTER_LZMA2: b'\x21', lzma.FILTER_X86: b'\x03\x03\x01\x03', lzma.FILTER_DELTA: b'\x03'}


def num7(n):
    """7z's numbers: the first byte's leading ones say how many bytes follow."""
    for more in range(8):
        if n < 1 << 7 * (more + 1):
            return bytes([0xFF00 >> more & 0xFF | n >> 8 * more]) + (n & (1 << 8 * more) - 1).to_bytes(more, 'little')
    return b'\xff' + n.to_bytes(8, 'little')


def bits7(flags):
    return bytes(sum(0x80 >> i for i, f in enumerate(flags[k:k + 8]) if f) for k in range(0, len(flags), 8))


def seven_close(packed, header):
    """The whole file, its checksums right for whatever header holds."""
    start = struct.pack('<QQI', len(packed), len(header), zlib.crc32(header))
    return SIG7 + b'\0\4' + struct.pack('<I', zlib.crc32(start)) + start + packed + header


def seven_open(data):
    """(packed, header) of a file seven() made."""
    at, size = struct.unpack_from('<QQ', data, 12)
    return data[32:32 + at], data[32 + at:32 + at + size]


def seven(files, filters=LZMA2, per_folder=1 << 30, modes=None, size=None, coder=None, crc=True):
    """files as for rar5. filters: lzma's (None: stored). per_folder: how many files share one packed run. modes: {name: Unix
    mode}. size: what every file claims to be. coder: (id, properties) that the header names in place of the true one."""
    full, packed, folders, sizes = [(n, d) for n, d in files if d], b'', [], []
    for k in range(0, len(full), per_folder):
        group = full[k:k + per_folder]
        plain = b''.join(d for _, d in group)
        body = plain if filters is None else lzma.compress(plain, lzma.FORMAT_RAW, filters=filters)
        coders = [(b'\0', b'')] if filters is None else [(IDS7[f['id']], lzma._encode_filter_properties(f)) for f in reversed(filters)]
        folders.append((group, [coder] if coder else coders))
        sizes.append(len(body))
        packed += body
    claim = [[len(d) if size is None else size for _, d in g] for g, _ in folders]
    h = b'\1'
    if folders:
        h += b'\4\6\0' + num7(len(folders)) + b'\x09' + b''.join(map(num7, sizes)) + b'\0\7\x0b' + num7(len(folders)) + b'\0'
        for _, coders in folders:
            h += num7(len(coders))
            for name, props in coders:
                h += bytes([len(name) | (0x20 if props else 0)]) + name + (num7(len(props)) + props if props else b'')
            h += b''.join(num7(i + 1) + num7(i) for i in range(len(coders) - 1))   # each one's input is the output of the one before
        h += b'\x0c' + b''.join(num7(sum(c)) * len(f[1]) for c, f in zip(claim, folders)) + b'\0'
        h += b'\x08\x0d' + b''.join(num7(len(c)) for c in claim) + b'\x09' + b''.join(num7(n) for c in claim for n in c[:-1])
        h += (b'\x0a\1' + b''.join(struct.pack('<I', zlib.crc32(d)) for g, _ in folders for _, d in g) if crc else b'') + b'\0\0'

    def prop(kind, body):
        return bytes([kind]) + num7(len(body)) + body
    names = b''.join(n if isinstance(n, bytes) else n.encode('utf-16-le') + b'\0\0' for n, _ in files)
    attrs = b''.join(struct.pack('<I', 0x8000 | (0x10 if d is None else 0) |
                                 (modes or {}).get(n, 0o40755 if d is None else 0o100644) << 16) for n, d in files)
    h += b'\5' + num7(len(files))
    empty = [d for _, d in files if not d]
    if empty:
        h += prop(0x0E, bits7([not d for _, d in files])) + prop(0x0F, bits7([d is not None for d in empty]))
    h += prop(0x11, b'\0' + names) + prop(0x15, b'\1\0' + attrs) + b'\0\0'
    return seven_close(packed, h)
