"""The libarchive files in deps/libarchive that the game's archive reader (runtime/mod_archive_read.c) is built with: the
RAR and RAR5 readers, the same pinned files Setup's xcx-unpack uses (tools/build_unpack.py), and the 7z reader with the
liblzma decoders it needs (deps/xz, tools/xz_units.py). tools/build_game.py and tests/mod_archive_test.py use it.
"""
import subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import xz_units
from build_unpack import DEP, UNITS, check_pins

LIB = DEP / 'pristine' / 'libarchive'
# For these files only: deps/libarchive/config.h must not reach a source of ours. Their warnings are upstream's.
DEFINES = ['-DHAVE_CONFIG_H', '-DXCX_LIBARCHIVE_7Z', '-DLZMA_API_STATIC']
INCLUDES = [DEP, LIB, xz_units.API]


def is_unit(path):
    return Path(path).is_relative_to(LIB) or xz_units.is_unit(path)


def options(path):
    """(defines, include directories) of one of the units: libarchive and liblzma each have a config.h of their own."""
    return (xz_units.DEFINES, xz_units.INCLUDES) if xz_units.is_unit(path) else (DEFINES, INCLUDES)


def object_name(path):
    return ('liblzma_' if xz_units.is_unit(path) else 'libarchive_') + Path(path).name


def units():
    """The C files to compile, each checked against its pin."""
    check_pins()
    return [LIB / name for name in (*UNITS, 'archive_read_support_format_7zip.c')] + xz_units.units()


def build(cc, work, flags=(), env=None):
    """Compiles them into `work` for a check that links the reader: the objects, as strings."""
    work = Path(work)
    work.mkdir(parents=True, exist_ok=True)

    def one(src):
        defines, includes = options(src)
        obj = str((work / object_name(src)).with_suffix('.o'))
        subprocess.run([cc, '-O2', *defines, *(f'-I{d}' for d in includes), *flags, '-w', '-c', str(src), '-o', obj],
                       check=True, env=env)
        return obj

    with ThreadPoolExecutor() as pool:
        return list(pool.map(one, units()))
