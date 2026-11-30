"""Build nmc_pmc.pak: the Portable Media Center theme pack Neptune loads from the memory stick.

  python -I tools/pmc_pack.py <extracted firmware folder> <output .pak>

The input is a folder produced by extracting a Portable Media Center firmware image (NK.bin)
with the resource extractor: it must contain modules/mscheme_default.dll/{bitmap_png,WAVE} and
files/SegoeLSb.ttf. Those are Microsoft's files. This script and Neptune ship none of them; the
pack is built on the user's machine from firmware the user downloaded, and stays on the user's
memory stick.

What goes in, and why each piece is shaped the way it is (Neptune draws without textures,
because textured sprites do not show on the target panel — see src/art.c):

  BACK  the theme background, resampled to 480x272, raw RGBA. Neptune copies it into the frame
        with the CPU before the GPU draws, the same way video frames are shown.
  SPLH  the startup picture, scaled to 480 wide and cropped to 272, raw RGBA, same route.
  NART  the default album art, 128x128 RGBA, shown on Now Playing when a song has no cover.
  IMGS  small theme bitmaps (selection bars, status icons) as runs of one colour, so each run is
        one solid sprite. The magenta key (#FF00FF) is transparent and simply not emitted.
  FONT  Segoe Light, pre-rendered at the exact sizes Neptune's large text uses, as runs of one
        alpha level per glyph row.
  SND1-3 the three UI sounds, resampled to 44100 Hz stereo 16-bit (the rate of the PSP's normal
        audio channels).
"""
import os
import struct
import sys
import wave

from PIL import Image, ImageDraw, ImageFont

SCREEN = (480, 272)
# intraFont sizes Neptune draws in Segoe Light, as size*100 (see PK_FACE_SIZES in pmcpack.c).
FACE_SIZES = [72, 100, 140, 160, 200]
# Neptune's size-1.0 text measures about 6.5 px from baseline to the top of an "x" on the
# panel (measured from a capture). Segoe is scaled so its x-height matches at every size.
XHEIGHT_AT_1 = 6.5
ALPHA_LEVELS = 8
# PMC 1:1 layout: PMC's 320x240 scaled by 272/240 into the middle of the 480x272 screen.
S11 = 272.0 / 240.0
W11 = round(320 * S11)                    # 363
X11 = (480 - W11) // 2                    # 58
# PMC's own faces at PMC's own sizes (the theme's string table), drawn at S11. Keys: Segoe Light
# n -> 5000+n; Tahoma 9 regular -> 6009, bold -> 7009. The size is read as the em in pixels.
FACES11 = [(5000 + n, "SegoeLSb.ttf", n) for n in (13, 18, 21, 36, 39, 60)] + \
          [(6009, "tahoma.ttf", 9), (7009, "tahomabd.ttf", 9)]
IMAGE_IDS = [2, 501, 51, 52, 10, 100, 118, 21, 111, 120, 122, 123, 116, 117, 7, 8, 300, 140, 502,
             113, 115, 30, 31, 32, 33, 34, 35, 36]


def rgba_bytes(im):
    return im.convert("RGBA").tobytes()


def section_raw(im):
    w, h = im.size
    return struct.pack("<HH", w, h) + rgba_bytes(im)


def is_key(p):
    r, g, b = p[:3]
    return r > 240 and g < 16 and b > 240


def runs_of(im):
    """Horizontal runs of one colour, skipping the magenta key. Returns [(y, x, len, abgr)]."""
    im = im.convert("RGB")
    w, h = im.size
    px = im.load()
    out = []
    for y in range(h):
        x = 0
        while x < w:
            p = px[x, y]
            if is_key(p):
                x += 1
                continue
            s = x
            while x < w and px[x, y] == p:
                x += 1
            r, g, b = p
            out.append((y, s, x - s, 0xFF000000 | (b << 16) | (g << 8) | r))
    return out


def section_imgs(bmpdir):
    entries, blobs, pos = [], [], 0
    head = 4 + 16 * len(IMAGE_IDS)
    for rid in IMAGE_IDS:
        im = Image.open(os.path.join(bmpdir, f"{rid}_0409.png"))
        runs = runs_of(im)
        blob = b"".join(struct.pack("<HHHHI", y, x, n, 0, c) for y, x, n, c in runs)
        entries.append(struct.pack("<HHHHII", rid, im.size[0], im.size[1], 0, len(runs), head + pos))
        blobs.append(blob)
        pos += len(blob)
    return struct.pack("<I", len(IMAGE_IDS)) + b"".join(entries) + b"".join(blobs), \
        {rid: len(runs_of(Image.open(os.path.join(bmpdir, f"{rid}_0409.png")))) for rid in IMAGE_IDS}


def glyph_runs(font, ch):
    """Render one glyph with its baseline at y=0. Returns (advance, xoff, yoff, w, h, runs)."""
    adv = font.getlength(ch)
    l, t, r, b = font.getbbox(ch, anchor="ls")
    if r <= l or b <= t:
        return adv, 0, 0, 0, 0, []
    w, h = r - l, b - t
    im = Image.new("L", (w, h), 0)
    ImageDraw.Draw(im).text((-l, -t), ch, font=font, fill=255, anchor="ls")
    px = im.load()
    runs = []
    for y in range(h):
        x = 0
        while x < w:
            lvl = (px[x, y] * (ALPHA_LEVELS - 1) + 127) // 255
            if lvl == 0:
                x += 1
                continue
            s = x
            while x < w and (px[x, y] * (ALPHA_LEVELS - 1) + 127) // 255 == lvl:
                x += 1
            runs.append((y, s, x - s, lvl * 255 // (ALPHA_LEVELS - 1)))
    return adv, l, t, w, h, runs


def section_font(fontdir):
    """Entries: Neptune's sizes (keyed size*100, Segoe matched to intraFont's x-height) and PMC's
    own faces for the 1:1 layout (FACES11)."""
    segoe = os.path.join(fontdir, "SegoeLSb.ttf")
    probe = ImageFont.truetype(segoe, 100)
    xh = -probe.getbbox("x", anchor="ls")[1] / 100.0
    entries = [(s100, segoe, max(6, round(XHEIGHT_AT_1 * s100 / 100.0 / xh))) for s100 in FACE_SIZES]
    entries += [(key, os.path.join(fontdir, f), max(6, round(n * S11))) for key, f, n in FACES11]

    glyph_tab_len = 16 * 95
    base = 4 + 16 * len(entries)
    run_base = base + glyph_tab_len * len(entries)
    run_pos = 0
    size_hdrs, tables, blobs, stats = [], [], [], []
    for si, (key, path, px_em) in enumerate(entries):
        font = ImageFont.truetype(path, px_em)
        ascent, descent = font.getmetrics()
        tab, nruns = [], 0
        for code in range(32, 127):
            adv, xo, yo, w, h, runs = glyph_runs(font, chr(code))
            blob = b"".join(struct.pack("<BBBB", y, x, n, a) for y, x, n, a in runs)
            tab.append(struct.pack("<hhhBBHHI", round(adv * 16), xo, yo, w, h, len(runs), 0,
                                   run_base + run_pos))
            blobs.append(blob)
            run_pos += len(blob)
            nruns += len(runs)
        tables.append(b"".join(tab))
        size_hdrs.append(struct.pack("<HHhhHHI", key, px_em, ascent, descent, 32, 95,
                                     base + glyph_tab_len * si))
        stats.append((key, px_em, nruns))
    return struct.pack("<I", len(entries)) + b"".join(size_hdrs) + b"".join(tables) + b"".join(blobs), stats, xh


def frame11(im320):
    """PMC's 320x240 picture scaled to W11x272 and centred on black, as a 480x272 frame."""
    frame = Image.new("RGB", SCREEN, (0, 0, 0))
    frame.paste(im320.convert("RGB").resize((W11, SCREEN[1]), Image.BICUBIC), (X11, 0))
    return frame


def section_sound(path):
    w = wave.open(path)
    ch, rate, width, n = w.getnchannels(), w.getframerate(), w.getsampwidth(), w.getnframes()
    raw = w.readframes(n)
    assert width == 2, "16-bit PCM expected"
    samples = struct.unpack(f"<{n * ch}h", raw)
    frames = [(samples[i * ch], samples[i * ch + (ch - 1)]) for i in range(n)]
    out_n = int(n * 44100 / rate)
    out = bytearray()
    for i in range(out_n):
        t = i * rate / 44100.0
        j = int(t)
        f = t - j
        a = frames[min(j, n - 1)]
        b = frames[min(j + 1, n - 1)]
        for c in (0, 1):
            out += struct.pack("<h", int(a[c] + (b[c] - a[c]) * f))
    return struct.pack("<I", out_n) + bytes(out), (ch, rate, round(n / rate, 3))


def main(src, dst):
    theme = os.path.join(src, "modules", "mscheme_default.dll")
    bmp = os.path.join(theme, "bitmap_png")
    sections = []

    back = Image.open(os.path.join(bmp, "1_0409.png")).convert("RGB").resize(SCREEN, Image.BICUBIC)
    sections.append((b"BACK", section_raw(back)))

    sp = Image.open(os.path.join(bmp, "130_0409.png")).convert("RGB")
    h = round(sp.size[1] * SCREEN[0] / sp.size[0])
    sp = sp.resize((SCREEN[0], h), Image.BICUBIC)
    top = (h - SCREEN[1]) // 2
    sections.append((b"SPLH", section_raw(sp.crop((0, top, SCREEN[0], top + SCREEN[1])))))

    sections.append((b"BK11", section_raw(frame11(Image.open(os.path.join(bmp, "1_0409.png"))))))
    sections.append((b"SP11", section_raw(frame11(Image.open(os.path.join(bmp, "130_0409.png"))))))

    art = Image.open(os.path.join(bmp, "301_0409.png")).convert("RGB").resize((128, 128), Image.LANCZOS)
    sections.append((b"NART", section_raw(art)))
    # the same default art at 272x272 for the large PMC Now Playing views
    art_hi = Image.open(os.path.join(bmp, "301_0409.png")).convert("RGB").resize((272, 272), Image.BICUBIC)
    sections.append((b"NAHI", section_raw(art_hi)))

    imgs, img_stats = section_imgs(bmp)
    sections.append((b"IMGS", imgs))

    font, font_stats, xh = section_font(os.path.join(src, "files"))
    sections.append((b"FONT", font))

    snd_info = []
    for i in (1, 2, 3):
        blob, info = section_sound(os.path.join(theme, "WAVE", f"{i}_0409.wav"))
        sections.append((f"SND{i}".encode(), blob))
        snd_info.append(info)

    # [magic][version][count] then count x (tag, offset, size); every section 64-aligned
    out = bytearray(b"NMCP" + struct.pack("<II", 1, len(sections)))
    toc_at = len(out)
    out += bytes(12 * len(sections))
    for k, (tag, blob) in enumerate(sections):
        out += bytes(-len(out) % 64)
        struct.pack_into("<4sII", out, toc_at + 12 * k, tag, len(out), len(blob))
        out += blob
    with open(dst, "wb") as fh:
        fh.write(out)

    print(f"wrote {dst}: {len(out)} bytes, {len(sections)} sections")
    for tag, blob in sections:
        print(f"  {tag.decode()}  {len(blob):8} bytes")
    print("  image runs:", ", ".join(f"{k}:{v}" for k, v in img_stats.items()))
    print(f"  Segoe x-height {xh:.3f} em; sizes (size*100, px, runs for all 95 glyphs):", font_stats)
    print("  sounds (channels, rate, seconds):", snd_info)


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
