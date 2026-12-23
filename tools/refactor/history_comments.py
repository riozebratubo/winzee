"""Lists the comment lines that tell what the code used to do rather than
what it does ("it was ... before", "stayed", "no longer"): the ones to move
into a commit message when their code is next touched.

    python tools/refactor/history_comments.py                  # counts per file
    python tools/refactor/history_comments.py shell/src/*.h    # the lines of these files

A rough net (a word list), not a judge: "before" also says "before the first
frame". Read the lines it prints.
"""
import glob
import io
import os
import re
import sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(__file__), '..', '..'))
PAST = re.compile(r'\b(before|was |were |used to|no longer|any more|it had|they had|stayed|went |came )\b', re.I)


def comment_lines(path):
    for n, line in enumerate(io.open(path, encoding='utf-8', errors='replace').read().split('\n'), 1):
        if line.strip().startswith('//'):
            yield n, line


args = [a for a in sys.argv[1:]]
if args:
    for pattern in args:
        for path in sorted(glob.glob(pattern)):
            for n, line in comment_lines(path):
                if PAST.search(line):
                    print('%s:%d: %s' % (path, n, line.strip()[:140]))
else:
    total = 0
    for pattern in ('shell/src/*.h', 'shell/src/*.cpp', 'shell/src/*/*.inl', 'shell/src/engine/*', 'shell/ui/*.dil',
                    'include/winzee/*.h', 'src/*/*.cpp', 'src/*/*.h', 'setup/src/*'):
        for path in sorted(glob.glob(os.path.join(ROOT, pattern))):
            lines = list(comment_lines(path))
            hits = sum(1 for _, l in lines if PAST.search(l))
            total += hits
            if hits:
                print('%-46s %5d comment lines, %4d of the past' % (os.path.relpath(path, ROOT), len(lines), hits))
    print('%d lines in all' % total)
