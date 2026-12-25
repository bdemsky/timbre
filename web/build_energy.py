#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Build the independent GPL firmware analyzer without an OS, WASI or host imports."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile

# make's jobserver descriptors are closed across the Python subprocess.
os.environ.pop('MAKEFLAGS',None)
os.environ.pop('MFLAGS',None)
os.environ.pop('CARGO_MAKEFLAGS',None)
cc, dest = sys.argv[1:]
linker = os.getenv('WASM_LD') or shutil.which('wasm-ld')
if linker:
    link = [linker]
else:
    rustc = shutil.which('rustc') or Path.home()/'.cargo/bin/rustc'
    if not Path(rustc).is_file():
        raise SystemExit('Set WASM_LD to wasm-ld or install a Rust toolchain with rust-lld')
    lib = Path(subprocess.check_output([rustc,'--print','target-libdir'],text=True).strip())
    link = [lib.parent/'bin/rust-lld','-flavor','wasm']

sources = ['web/wasm/bytes.c','web/energy.c']
sources += [f'firmware/src/{name}.c' for name in ('audio','space','measured','settings','profiles','editor')]
with tempfile.TemporaryDirectory(dir='build') as temp:
    objects = []
    for src in sources:
        obj = Path(temp)/Path(src).with_suffix('.o').name
        subprocess.run([cc,'-target','wasm32','-O2','-ffp-contract=off','-ffreestanding',
                        '-Wall','-Werror','-std=c11','-Iweb/wasm','-Ifirmware/include','-c',src,'-o',obj],check=True)
        objects.append(obj)
    exports = ['--export=energy_'+op for op in ('input','begin','push','total')]
    subprocess.run(link+['--no-entry','--strip-all','--export-memory','--initial-memory=262144',
                         '--max-memory=262144','-o',dest]+exports+objects,check=True)
