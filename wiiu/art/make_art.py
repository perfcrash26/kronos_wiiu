# SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, see yabause/COPYING)
# Wii U Menu art from the Kronos logo (kronos-logo.png = yabause/src/port/logo.svg rendered with the viewBox widened
# to -60 -30 330 357, because the A4 page cuts off the ring's left end, then cropped to 512x512).
#   make_art.py <out-dir> [build-tag] [title]
# Writes icon.png (128x128), tv.png (1280x720), drc.png (854x480). A build tag is drawn on the icon and the splash.
import os
import sys
from PIL import Image, ImageDraw, ImageFont

out = sys.argv[1]
tag = sys.argv[2] if len(sys.argv) > 2 else ''
title = sys.argv[3] if len(sys.argv) > 3 else 'KRONOS'
logo = Image.open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'kronos-logo.png')).convert('RGB')
BLUE = (0, 90, 160)	# the logo's K


def place(im, size, cx, cy):
    im.paste(logo.resize((size, size), Image.LANCZOS), (cx - size // 2, cy - size // 2))


def splash(w, h, name):
    im = Image.new('RGB', (w, h), (255, 255, 255))	# the logo's own white
    d = ImageDraw.Draw(im)
    place(im, int(h * 0.62), w // 2, int(h * 0.38))
    d.text((w // 2, int(h * 0.78)), title, fill=BLUE, font=ImageFont.load_default(size=int(h * 0.09)), anchor='mm')
    sub = 'Sega Saturn emulator for Wii U' + (f'  -  {tag}' if tag else '')
    d.text((w // 2, int(h * 0.88)), sub, fill=(70, 70, 90), font=ImageFont.load_default(size=int(h * 0.04)), anchor='mm')
    im.save(os.path.join(out, name))


icon = Image.new('RGB', (128, 128), (255, 255, 255))
place(icon, 120 if not tag else 102, 64, 64 if not tag else 52)
if tag:
    d = ImageDraw.Draw(icon)
    d.rectangle([0, 104, 127, 127], fill=BLUE)
    d.text((64, 115), tag, fill=(255, 255, 255), font=ImageFont.load_default(size=18), anchor='mm')
icon.save(os.path.join(out, 'icon.png'))
splash(1280, 720, 'tv.png')
splash(854, 480, 'drc.png')
