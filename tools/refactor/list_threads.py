"""List (and, with --apply, convert) the shell's detached std::threads to work::run.

    python threads.py            # list: file:line  enclosing function  first line
    python threads.py --apply    # rewrite, using NAMES below
"""
import io
import re
import sys
import glob
import os

ROOT = r'D:\dev\dils\winzee\shell\src'
FILES = sorted(glob.glob(ROOT + r'\*.cpp') + glob.glob(ROOT + r'\*.h') + glob.glob(ROOT + r'\engine\*.cpp'))
FILES = [f for f in FILES if os.path.basename(f) not in ('work.cpp', 'work.h')]

# (file, enclosing function) -> (name, lasting)
NAMES = {}
# (--apply needs a NAMES table: (file, function, nth) -> (name, lasting))

FUNC = re.compile(r'^[A-Za-z_][\w:<>\*&, ]*?\b([A-Za-z_]\w*)\s*\([^;]*$')


def sites(text):
    lines = text.split('\n')
    func = ''
    out = []
    for i, l in enumerate(lines):
        if l and not l[0].isspace() and '(' in l and not l.startswith(('//', '#', '}', 'namespace', 'using', 'static const', 'constexpr')):
            m = FUNC.match(l)
            if m:
                func = m.group(1)
        if 'std::thread(' in l and not l.lstrip().startswith('//'):
            out.append((i, func, l.strip()))
    return out


apply = '--apply' in sys.argv
for path in FILES:
    raw = io.open(path, encoding='utf-8', newline='').read()
    crlf = '\r\n' in raw
    text = raw.replace('\r\n', '\n')
    found = sites(text)
    if not found:
        continue
    base = os.path.basename(path)
    if not apply:
        for i, func, l in found:
            print('%s:%d  [%s]  %s' % (base, i + 1, func, l[:90]))
        continue
    lines = text.split('\n')
    seen = {}
    for i, func, l in found:
        k = seen.get(func, 0)
        seen[func] = k + 1
        key = (base, func, k)
        assert key in NAMES, key
        name, lasting = NAMES[key]
        line = lines[i]
        if 'std::thread(&' in line or re.search(r'std::thread\([a-z_]+\)', line):
            # std::thread(&fn).detach();
            m = re.match(r'^(\s*)std::thread\((&?\w+)\)\.detach\(\);\s*$', line)
            assert m, line
            lines[i] = '%swork::run("%s", %s%s);' % (m.group(1), name, m.group(2), ', work::Lasting' if lasting else '')
            continue
        assert 'std::thread([' in line, line
        indent = len(line) - len(line.lstrip())
        lines[i] = line.replace('std::thread([', 'work::run("%s", [' % name, 1)
        closer = '}, work::Lasting);' if lasting else '});'
        if '.detach();' in lines[i]:
            # all on one line
            lines[i] = lines[i].replace('}).detach();', closer)
            continue
        # its end: the first "}).detach();" at the same indent after it
        for j in range(i + 1, len(lines)):
            lj = lines[j]
            if lj.strip() == '}).detach();' and len(lj) - len(lj.lstrip()) == indent:
                lines[j] = lj.replace('}).detach();', closer)
                break
        else:
            raise AssertionError(('no end', base, i + 1))
    text = '\n'.join(lines)
    assert 'std::thread(' not in re.sub(r'//[^\n]*', '', text), base
    # the include
    if '#include "src/work.h"' not in text:
        m = re.search(r'^#include "src/[^"\n]+"\n', text, re.M)
        assert m, base
        text = text[:m.end()] + '#include "src/work.h"\n' + text[m.end():]
    io.open(path, 'w', encoding='utf-8', newline='').write(text.replace('\n', '\r\n') if crlf else text)
    print('converted', base, len(found))
