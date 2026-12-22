#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING)
# H15 check (krppc-coverage.sh runs it in the container): which lines of the recompiler's sources the unit suite never
# executed, against the waiver file. usage: krppc-coverage.py <dir with .gcda/.gcno> <source dir> <waivers> <file> ...
# Waiver lines: <file> | <function or *> | <source text of the line, blanks squeezed, /regex/ or *> | <reason>
import json, os, re, subprocess, sys

cov, src, wfile, files = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4:]
squeeze = lambda s: re.sub(r'\s+', ' ', s).strip()
waivers = []
for n, l in enumerate(open(wfile), 1):
    l = l.rstrip('\n')
    if not l.strip() or l.startswith('#'):
        continue
    p = [squeeze(x) for x in l.split(' | ')]
    if len(p) != 4 or not p[3]:
        print('KRCOV waivers:%d: not "file | function | text | reason"' % n)
        sys.exit(2)
    waivers.append(p + [n, 0])

bad = tot = hit = waived = 0
for f in files:
    data = json.loads(subprocess.run(['gcov', '--json-format', '--stdout', '-o', '.', f + '.o'], cwd=cov,
                                     capture_output=True, text=True).stdout.splitlines()[0])
    lines = {}
    for x in data['files']:
        if os.path.basename(x['file']) != f + '.c':
            continue
        for l in x['lines']:
            k = l['line_number']
            c, fn = lines.get(k, (0, l.get('function_name', '')))
            lines[k] = (c + l['count'], fn)
    text = open(os.path.join(src, f + '.c')).read().split('\n')
    n = len(lines)
    h = sum(1 for c, _ in lines.values() if c)
    w = 0
    for k in sorted(lines):
        c, fn = lines[k]
        if c:
            continue
        t = squeeze(text[k - 1])
        for q in waivers:
            if q[0] == f + '.c' and q[1] in ('*', fn) and (q[2] in ('*', t) or q[2].startswith('/') and re.search(q[2].strip('/'), t)):
                q[5] += 1
                w += 1
                break
        else:
            bad += 1
            print('KRCOV UNREACHED %s.c:%d %s: %s' % (f, k, fn, t))
    print('KRCOV file=%s.c lines=%d executed=%d (%.1f%%) waived=%d unreached=%d' % (f, n, h, 100.0 * h / max(n, 1), w, n - h - w))
    tot += n; hit += h; waived += w
for q in waivers:
    if not q[5]:
        print('KRCOV note: waiver line %d matches nothing (reached now, or the source changed): %s | %s | %s' % (q[4], q[0], q[1], q[2]))
print('KRCOV summary lines=%d executed=%d waived=%d unreached=%d result=%s' % (tot, hit, waived, bad, 'fail' if bad else 'pass'))
sys.exit(1 if bad else 0)
