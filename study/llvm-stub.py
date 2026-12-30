#!/usr/bin/env python3
"""Write assembly for an empty stand-in of libLLVM, to measure what loading it costs.

llvm-stub.py ROOT > stub.s: ROOT is an unpacked desktop image. The stand-in
defines every symbol that a library linked to libLLVM imports from it, with
functions that return at once (ARM constructors keep "this" in r0) and zeroed
objects of the real size. For image-variants.sh only: nothing ships it.
"""
import subprocess
import sys
from pathlib import Path


def symbols(path):
    text = subprocess.run(['llvm-readelf', '--dyn-syms', '-W', path], check=True,
                          capture_output=True, text=True).stdout
    for line in text.splitlines():
        f = line.split()
        if len(f) >= 8 and f[0][:-1].isdigit():
            yield f[7].split('@')[0], f[3], int(f[2], 0), f[6]


lib = Path(sys.argv[1])/'usr/lib'
llvm = lib/'libLLVM.so.23.1'
wanted = set()
for user in lib.rglob('*.so*'):
    if user.is_symlink() or not user.is_file() or user.name.startswith('libLLVM'):
        continue
    if 'lumo-web' in user.parts or user.open('rb').read(4) != b'\x7fELF':
        continue
    needs = subprocess.run(['llvm-readelf', '-d', user], capture_output=True, text=True).stdout
    if 'libLLVM' in needs:
        wanted |= {name for name, _, _, index in symbols(user) if index == 'UND'}
count = 0
for name, kind, size, index in symbols(llvm):
    if name not in wanted or index == 'UND':
        continue
    wanted.discard(name)
    count += 1
    if kind == 'FUNC':
        print(f'.text\n.arm\n.globl {name}\n.type {name},%function\n{name}: bx lr')
    else:
        print(f'.data\n.balign 8\n.globl {name}\n.type {name},%object\n'
              f'.size {name},{max(size, 4)}\n{name}: .space {max(size, 4)}')
print(f'{count} symbols', file=sys.stderr)
