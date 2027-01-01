#!/usr/bin/env python3
"""Rename the symbols of the native DXVK OpenGL backend archives.

DXVK-Sarek ships its OpenGL backend as separate d3d9_gl/d3d11_gl/dxgi_gl
libraries so the class names of DXVK (DxvkInstance, DxvkDevice, ...) can be
used by both backends without colliding. mew4g links both backends statically
into one executable, so every global symbol defined by the GL archives is
renamed with a prefix. References from the GL objects to the common
util/spirv/wsi archives and to the runtime (Windows, OpenGL) stay unchanged
because those symbols are not defined in the GL archives.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile


def defined_symbols(archive):
    out = subprocess.check_output(
        ['nm', '--defined-only', '--format=posix', archive],
        text=True, errors='replace')
    symbols = set()
    for line in out.splitlines():
        fields = line.split()
        if len(fields) < 3:
            continue
        name, kind, flags = fields[0], fields[1], fields[2]
        if not re.fullmatch(r'[A-Za-z]', kind):
            continue
        # Rename global definitions and local names that can participate in
        # COMDAT group signatures. Section symbols and compiler constant-pool
        # labels stay local to their object and need no prefix.
        if 'U' in flags:
            continue
        if name.startswith('.') or re.fullmatch(r'C\.\d+\.\d+', name):
            continue
        symbols.add(name)
    return symbols


def main():
    if len(sys.argv) < 4:
        sys.stderr.write(
            'usage: prefix_dxgl_symbols.py <build-dir> <output-dir> <archive>...\n')
        return 2
    build_dir = os.path.abspath(sys.argv[1])
    out_dir = os.path.abspath(sys.argv[2])
    prefix = 'dxgl_'
    archives = sys.argv[3:]

    symbols = set()
    for rel in archives:
        path = os.path.join(build_dir, rel)
        if not os.path.isfile(path):
            sys.stderr.write(f'prefix_dxgl_symbols: missing archive {path}\n')
            return 1
        symbols |= defined_symbols(path)

    os.makedirs(out_dir, exist_ok=True)
    with tempfile.NamedTemporaryFile('w', suffix='.map', delete=False) as f:
        map_path = f.name
        for name in sorted(symbols):
            f.write(f'{name} {prefix}{name}\n')
    try:
        for rel in archives:
            src = os.path.join(build_dir, rel)
            dst = os.path.join(out_dir, os.path.basename(rel))
            members = subprocess.check_output(
                ['ar', 't', src], text=True).splitlines()
            work = tempfile.mkdtemp(prefix='dxgl-rename-')
            objects = []
            try:
                for i, member in enumerate(members):
                    obj = os.path.join(work, f'{i:04d}_{os.path.basename(member)}')
                    with open(obj, 'wb') as f:
                        subprocess.check_call(['ar', 'p', src, member], stdout=f)
                    subprocess.check_call(
                        ['objcopy', f'--redefine-syms={map_path}', obj])
                    objects.append(obj)
                if os.path.exists(dst):
                    os.unlink(dst)
                subprocess.check_call(['ar', 'rcs', dst] + objects)
            finally:
                shutil.rmtree(work)
    finally:
        os.unlink(map_path)
    return 0


if __name__ == '__main__':
    sys.exit(main())
