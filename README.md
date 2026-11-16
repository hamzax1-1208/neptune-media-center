<p align="center">
  <img src="docs/img/banner.png" alt="Neptune Media Center — a Portable Media Center for the PSP" width="880">
</p>

# Neptune Media Center

A media center for the **PSP**. Yes, *that* PSP — the one from 2004 that's been marinating in a
drawer next to a tangle of mini-USB cables. It plays your music, your photos, and — the part
that made people go "that's not a thing you can do" — **your actual H.264/AAC MP4 videos, in the
app, on the PSP's own hardware.** No converting. No re-encoding. The files you already have, on
the handheld you already own, doing the thing it was supposedly never allowed to do.

Styled after Microsoft's **Portable Media Center** (2004), because if you're going to build a
media center for a dead handheld you might as well do it in the aesthetic of a *different* dead
product. It's named after Microsoft's **Windows Neptune** codename (a cancelled OS from 2000),
not the anime character with the mirror. I will not be elaborating.

> **Status: v0.99.** Runs flawlessly on a **PSP-3000**. Whether it runs on a PSP-1000 or a Go is
> currently a matter of faith and pending shipping confirmation. **1.0 is the version where faith
> becomes a receipt** — i.e. once I've watched it boot on the other models with my own eyes,
> instead of confidently assuring you it *definitely* will.

---

## Features

- **Video** — plays the card's H.264/AAC `.mp4` episodes in-app on the Media Engine. 16:9 fills
  the screen; 4:3 gets tasteful black bars instead of whatever the last video left lying around.
  Scrubber, pause, and 10-second L/R seek that keeps the picture glued to the audio, instead of
  letting the two drift apart to live separate lives. Now with the rest of the video-player
  furniture ported from the PSP's own player: **hold L/R to fast-scan** (2×/4×/8×), a **scene grid**
  of real decoded thumbnails (△), **chapters** when the file has them (□, plus ◄/► to skip),
  **SELECT** for an on-screen button legend, and **resume** — it remembers where you stopped and
  offers to pick it back up.
- **Music** — MP3 on the Media Engine, ID3 tags, a "My Music" pivot (songs / albums / artists /
  new), a now-playing screen with cover art *or* a little spectrum that dances at you, and a queue.
- **Photos** — you look at pictures. Groundbreaking stuff.
- **Settings** — every single row does something real. No decorative toggles that lie about their
  purpose: a 3-band **equalizer** (flat / bass / treble), screen **brightness**, **visualizer**
  on/off, **12/24-hour** clock, duplicate-hiding, restore-defaults, and an about box.
- **Reads Japanese** — fansub filenames render properly (firmware PGF fonts via intraFont),
  because the card is 90% anime with names longer than most legal documents.
- **The roast** — try to open a reaction / unboxing / "TOP 10 GONE WRONG" video and it declines,
  on principle, with a small note suggesting you go watch something else. This is the one opinion
  the software holds and it holds it firmly.

## The filenames are lying to you

Here's the fun part. The video files **lie about their own codec.** You'll have episodes named
things like `... [1080P Bluray HEVC Opus x265] ...` that are, on actual inspection of the bytes,
plain **H.264 + AAC at basically PSP resolution.** The fancy release name just came along for the
ride and never left.

So Neptune ignores the name and reads the file:

- The real codec is the `avc1` atom; the real dimensions are inside it (16-bit big-endian at box
  offset +32 / +34).
- The `moov` box hides at the **tail** of these files, so if you naively grep for `avc1` from the
  front you only hit the `ftyp` brand list, which — read as a resolution — insists the video is
  `12846×12593`. It is not.

Rule of thumb: **if it plays in the PSP's own XMB video player, Neptune can play it too.** Same
decoder underneath — we're just the ones who had to do the paperwork to reach it.

## Requirements

- A **PSP** running custom firmware (ARK-4, or any CFW that launches unsigned homebrew).
  Developed and abused into shape on a **PSP-3000**.
- Media on the Memory Stick under `ms0:/VIDEO`, `ms0:/MUSIC` (and `ms0:/PSP/MUSIC`),
  `ms0:/PICTURE`.
- Video that's **PSP-decodable H.264/AAC** — see "the filenames are lying," above. If the XMB
  plays it, we're good.

## Install

Drop the binary on the Memory Stick:

```
ms0:/PSP/GAME/NEPTUNE/EBOOT.PBP
```

Launch it from the XMB under **Game → Memory Stick**. Grab `EBOOT.PBP` from the
[Releases](../../releases) page, or build it yourself like a responsible adult.

## Build

There's no local toolchain to wrangle — the [pspdev](https://github.com/pspdev/pspdev) Docker
image *is* the toolchain:

```sh
docker run --rm -v "$PWD:/src" -w /src pspdev/pspdev make
```

Out pops `EBOOT.PBP`. If the linker mutters `psp-fixup-imports: stubs out of order`, ignore it —
it's been muttering that since the beginning and the binary runs anyway. Some warnings are just
vibes.

## Controls

| Screen | Button | Action |
|---|---|---|
| Menus | D-pad / X / O | move / pick / back |
| Video | X or START | pause / resume |
| Video | L / R (tap) | seek −/+ 10 s |
| Video | L / R (hold) | fast-scan back / forward — ramps 2× → 4× → 8× |
| Video | ◄ / ► | previous / next chapter (if the file has any) |
| Video | △ | scene selection (thumbnail grid) |
| Video | □ | chapter list |
| Video | SELECT | show / hide the controls legend |
| Video | O | stop, walk away |
| Settings | X | cycle / toggle the selected row |

## How the video actually works (it shouldn't)

Playing H.264 from user-mode homebrew on the PSP is, by reputation, not possible. The plain
`sceMpeg` wants a PSMF container, not a raw stream, and its AVC decoder handles **exactly one GOP**
before it faceplants on the next keyframe. Neptune wins by simply refusing to accept this:

- An **in-RAM MP4 → PSMF muxer** wraps every frame in the exact MPEG-2 program-stream ceremony
  `sceMpeg` demands — pack header with a 6-byte MPEG-2 SCR, system header, a `private_stream_2`
  frame-size directory, PES packets, the whole liturgy.
- Since the decoder only survives one GOP, **every GOP gets its own brand-new decoder.** We build
  a fresh `sceMpeg` session at each keyframe, let it live a short and productive life, and bury it.
  Repeat a couple thousand times per episode. It's fine. It's completely fine.
- **AAC** rides `sceAudiocodec`, its init contract reverse-engineered out of Sony's own `sceAac`
  library (a single missing magic field was the entire difference between "silence" and "audio"),
  decoded ahead into a ring buffer so a video hiccup never starves the sound.

The gory details live in [`src/video.c`](src/video.c). Read it with a helmet on.

## Known things that will bite

- **Cross-model is unverified.** It uses only standard cross-model APIs and fits comfortably in
  the PSP-1000's 32 MB, but it has only ever run on a 3000. On a PSP Go, only the M2 card (`ms0:`)
  is scanned — internal storage (`ef0:`) isn't, yet.
- There may be a tiny hitch at some GOP boundaries, which is what you get for killing and reviving
  the decoder every second or so.
- The equalizer is a humble one-pole tone control, not a 10-band paradise. It boosts bass or
  treble. It does not fix your taste.

## Credits & acknowledgements

Standing on the shoulders of people who mapped the swamp first:

- [**pspdev / PSPSDK**](https://github.com/pspdev/pspdev) — the open toolchain and SDK.
- [**intraFont**](https://github.com/bucanero/intrafont) (BenHur) — renders the firmware PGF
  fonts, i.e. the reason Japanese shows up as text instead of tofu.
- [**uOFW**](https://github.com/uofw/uofw) — reverse-engineered firmware; its `sceAac` /
  `audiocodec` sources are where the AAC init secret was hiding.
- [**PPSSPP**](https://github.com/hrydgard/ppsspp) and [**JPCSP**](https://github.com/jpcsp/jpcsp)
  — emulator HLE sources that documented the `sceMpeg` buffer ABI so I didn't have to guess (much).

No third-party code is vendored here; those are linked from the pspdev image or used only as
reference.

## License

[MIT](LICENSE) © 2026 KiyomiZX — do whatever you want, just don't blame me when it does something.
