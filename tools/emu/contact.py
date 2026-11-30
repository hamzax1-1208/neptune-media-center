"""Crop the PSP picture out of each PPSSPP capture and tile labelled copies, so a whole scripted run
fits in one image. Usage: contact.py <out.png> <cols> <capture>..."""
import os
import sys

from PIL import Image, ImageDraw

out, cols, paths = sys.argv[1], int(sys.argv[2]), sys.argv[3:]
tiles = []
for p in paths:
    if not os.path.exists(p):
        continue
    im = Image.open(p).convert("RGB")
    w, h = im.size
    top = 74                                   # the PSP picture starts below PPSSPP's menu bar
    pic = im.crop((0, top, w, top + round(w * 272 / 480)))
    tiles.append((os.path.basename(p), pic.resize((480, 272), Image.LANCZOS)))
rows_n = (len(tiles) + cols - 1) // cols
sheet = Image.new("RGB", (cols * 484, rows_n * 290), (30, 30, 30))
d = ImageDraw.Draw(sheet)
for i, (name, t) in enumerate(tiles):
    x, y = (i % cols) * 484 + 2, (i // cols) * 290 + 16
    sheet.paste(t, (x, y))
    d.text((x, y - 14), name, fill=(255, 255, 0))
sheet.save(out)
print(sheet.size)
