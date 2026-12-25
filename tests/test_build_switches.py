# SPDX-License-Identifier: GPL-3.0-only
"""A build switch that nothing sets hides code without a warning."""
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
FIRMWARE = ROOT/'firmware'
# Options must be described in docs/BUILD.md.
OURS = 'MELODY', 'TIMBRE'
CONDITION = re.compile(r'(?m)^[ \t]*#[ \t]*(?:if|ifdef|ifndef|elif)\b((?:\\\n|[^\n])*)')
COMMENT = re.compile(r'/\*.*?\*/|//[^\n]*', re.S)


def unknown(sources, documented):
    """Names in conditions that no compiler, source file or document defines."""
    text = {name: COMMENT.sub(' ', body) for name, body in sources.items()}
    defined = {n for body in text.values() for n in re.findall(r'(?m)^[ \t]*#[ \t]*define[ \t]+(\w+)', body)}
    found = set()
    for name, body in text.items():
        for condition in CONDITION.findall(body):
            for word in re.findall(r'\b[A-Za-z_]\w*', condition):
                if word == 'defined' or word.startswith('__') or word in documented:
                    continue
                guard = word.endswith('_H') and word in defined
                if not guard and (word.split('_')[0] in OURS or word not in defined):
                    found.add((name, word))
    return found


def test_no_leftover_switches():
    sources = {str(p.relative_to(ROOT)): p.read_text() for p in sorted(FIRMWARE.rglob('*'))
               if p.suffix in ('.c', '.h', '.S', '.inc', '.ld') and FIRMWARE/'build' not in p.parents}
    assert len(sources) > 40
    documented = set(re.findall(r'\w+', (ROOT/'docs/BUILD.md').read_text()))
    assert not unknown(sources, documented)


def test_leftover_switches_are_found():
    guard = '#ifndef TIMBRE_A_H\n#define TIMBRE_A_H\n#endif\n'
    assert not unknown({'a.h': guard + '#if defined(__riscv) && \\\n __GNUC__ >= 2\n#endif\n'}, set())
    for line in (*(f'#ifdef {name}_SESSION' for name in OURS), '#if defined(__riscv) && \\\n defined(TIMBRE_X)', '# ifndef OTHER',
                 '#define TIMBRE_X\n#ifdef TIMBRE_X'):
        assert unknown({'a.c': line+'\n#endif\n'}, set())
