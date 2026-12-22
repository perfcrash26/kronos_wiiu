# SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING)
# compare.py <out-dir> <ref-dir> [update]: each <out>/<screen>.ppm of player_ui_test against <ref>/<screen>.png, pixel
# for pixel (the canvas is drawn with integers only: any host gives the same bytes). A difference writes
# <out>/<screen>.diff.png (changed pixels in red). update: the screens become the references.
# One "PLAYERUI image ..." line a screen; exit status = screens that differ or have no reference.
import glob
import os
import sys
from PIL import Image, ImageChops

out, ref = sys.argv[1], sys.argv[2]
update = len(sys.argv) > 3 and sys.argv[3] == 'update'
bad = 0
if update:
    os.makedirs(ref, exist_ok=True)
shots = sorted(glob.glob(os.path.join(out, '*.ppm')))
for p in shots:
    name = os.path.basename(p)[:-4]
    im = Image.open(p).convert('RGB')
    im.save(os.path.join(out, name + '.png'))
    r = os.path.join(ref, name + '.png')
    if update:
        im.save(r)
        print(f'PLAYERUI image {name} reference written')
        continue
    if not os.path.exists(r):
        bad += 1
        print(f'PLAYERUI FAIL image {name}: no reference {name}.png')
        continue
    diff = ImageChops.difference(im, Image.open(r).convert('RGB'))
    n = sum(1 for px in diff.getdata() if px != (0, 0, 0))
    if n:
        bad += 1
        diff.point(lambda v: 255 if v else 0).save(os.path.join(out, name + '.diff.png'))
    print(f'PLAYERUI {"FAIL" if n else "ok  "} image {name} {"same" if not n else f"DIFF {n} pixels"}')
for r in sorted(glob.glob(os.path.join(ref, '*.png'))):
    if not os.path.exists(os.path.join(out, os.path.basename(r)[:-4] + '.ppm')):
        bad += 1
        print(f'PLAYERUI FAIL image {os.path.basename(r)[:-4]}: reference without a screen')
print(f'PLAYERUI images={len(shots)} differ={bad}')
sys.exit(1 if bad else 0)
