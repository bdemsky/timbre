#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Produce the self-contained Timbre control page. No network or npm."""
from pathlib import Path
from base64 import b64encode
import hashlib
import html
import json
import os
import shutil
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root))
from host.flash import RECOVERY_SHA256, validate
src = ui = root/'web'
build = root/'build'
build.mkdir(exist_ok=True)
compiler = os.getenv('WASM_CC') or next((shutil.which(p) for p in
    ('/opt/homebrew/opt/llvm/bin/clang', '/usr/local/opt/llvm/bin/clang','clang')
    if shutil.which(p)),None)
if not compiler:
    raise SystemExit('Set WASM_CC to a clang with wasm32 support')
# Only leaf functions with no relocations or external calls. The object itself
# is an instantiable WebAssembly module. Tests load these exact bytes.
subprocess.run([compiler,'-target','wasm32','-Oz','-ffreestanding','-Werror','-Wall','-c',
                src/'wire.c','-o',build/'wire.wasm'],check=True)
subprocess.run([sys.executable,ui/'build_energy.py',compiler,build/'energy.wasm'],check=True)
energy=b64encode((build/'energy.wasm').read_bytes()).decode()
module=b64encode((build/'wire.wasm').read_bytes()).decode()
recipe=json.loads((root/'host/listening_set.json').read_text())
image=(root/'release/Timbre.bin').read_bytes()
pin=hashlib.sha256(image).hexdigest()
validate(image,'open',pin)
marks={'__LISTENING_SET__':json.dumps(recipe,separators=(',',':')),
       '__ENERGY_WASM__':energy,'__WASM__':module,'__RECOVERY_SHA256__':RECOVERY_SHA256,
       '__TIMBRE_PIN__':pin,'__TIMBRE_PROGRAM__':b64encode(image).decode('ascii')}
notices=html.escape((root/'LICENSES/Apache-2.0.txt').read_text())
gpl=html.escape((root/'LICENSES/GPL-3.0-only.txt').read_text())

def package(name,sources,needs,included):
    """Write docs/name with its styles, code and data inside."""
    script='\n'.join((ui/p).read_text() for p in sources)
    for mark in marks:
        assert script.count(mark) == (mark in needs), (name,mark)
        script=script.replace(mark,marks[mark])
    assert '</script' not in script.lower() and 'fetch(' not in script
    digest=b64encode(hashlib.sha256(script.encode()).digest()).decode()
    policy=("default-src 'none'; connect-src 'none'; script-src 'wasm-unsafe-eval' 'sha256-"+digest+
            "'; style-src 'unsafe-inline'; base-uri 'none'; form-action 'none'"+
            ("; manifest-src 'self'; img-src 'self'; worker-src 'self'" if name=='index.html' else ''))
    page=(ui/name).read_text().replace('<!-- SPDX-License-Identifier: Apache-2.0 -->\n','')
    page=page.replace('<head>','<head><meta http-equiv="Content-Security-Policy" content="'+policy+'">')
    page=page.replace('__STYLE__',(ui/'style.css').read_text()).replace('<!--client-->','<script>'+script+'</script>')
    page=page.replace('__LICENSE__',notices)
    page=page.replace('</footer>', '<details><summary>'+included+' · GPLv3 only</summary>'
        '<p>This part is licensed under GPLv3. '
        'Source code is at <a href="https://github.com/bdemsky/timbre">github.com/bdemsky/timbre</a>. '
        'Measurement data has separate terms, listed in the third-party notices there.</p><pre>'+gpl+'</pre></details></footer>')
    dest=root/'docs'/name
    dest.write_text(page)
    print(dest, dest.stat().st_size, 'bytes')

common={'__LISTENING_SET__','__WASM__','__ENERGY_WASM__'}
package('index.html',('device.js','eq.js','link.js','phone.js','help.js','app.js','sound.js','read.js'),
        common,'Included level analyzer')
for extra in ('offline.js','manifest.webmanifest','icon-180.png','icon-512.png'):
    shutil.copyfile(ui/extra,root/'docs'/extra)
# Only this page carries the firmware and the code that writes it.
package('flash.html',('device.js','eq.js','rom.js','flash-ui.js','install-ui.js'),
        common|{'__RECOVERY_SHA256__','__TIMBRE_PIN__','__TIMBRE_PROGRAM__'},'Included Timbre firmware and level analyzer')
