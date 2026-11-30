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

> **Status: v1.85.** The player underneath is the one that runs flawlessly on a **PSP-3000**.
> Much of what 1.85 adds on top (crossfade, the visualizations, the slide show, the PMC screens)
> has so far been checked in an emulator and on a PC test bench, not on the handheld. Whether any
> of it runs on a PSP-1000 or a Go is still a matter of faith and pending shipping confirmation.

## 1.85 vs 0.99

1.85 is the biggest update Neptune has had: the code grew from about 8,400 to 14,100 lines (+68%), 41 files changed.

| | 0.99 | 1.85 |
|---|---|---|
| Look | PMC-style colours, Neptune's own layout | Portable Media Center's own layout, reflowed for 16:9; optional theme pack with PMC's real pictures, fonts and sounds |
| Now Playing | one screen, 128×128 cover or spectrum | five PMC views plus a full-screen visualizer; 272×272 cover, background tinted from it |
| Visualizations | one spectrum | Windows Media Player 8's seven collections, 75 presets |
| Music | songs / albums / artists / new, queue | adds genres, playlists (`.m3u`/`.m3u8`), the Portable Playlist, crossfade, a queue that keeps going on every screen |
| Equalizer | 3 presets | 10 presets (PMC's acoustic, classical, electronic, hip hop, jazz, pop, rock) |
| Video | play, seek, scan, scenes, chapters, resume | adds subtitles (`.srt`, `.ass`, `.ssa`, `.sub`), audio-track choice, volume up to 200%, PMC's info bar |
| TV | — | My TV (`ms0:/TV`), browsed by series |
| Pictures | a 176-cell mosaic viewer | full resolution, info band, slide show (shuffle, 3–30 s, show music) |
| Settings | 7 | 13, adding Theme, Backlight, Auto power off, About Contents, Layout, Visualization |
| Fixes | | one O press no longer backs out two screens |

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
- **Subtitles** — put `Episode 01.srt` (or `.ass`, `.ssa`, `.sub`) next to `Episode 01.mp4` and
  it shows up, white with a black outline, lifted out of the way when the scrubber is on screen.
  SubRip, Advanced SubStation (the fansub format: overlapping signs and dialogue both show, vector
  drawings are skipped) and MicroDVD are all read, and the format is detected from the text, not
  the name. UTF-8, UTF-16 and Windows-1254 (Turkish) files are told apart automatically; style
  tags are thrown away rather than rendered. Switch it off under SELECT → Subtitles.
- **The rest of the player** — switch between a file's **audio tracks** (SELECT → Audio track; the
  choice carries over to the next episode), **volume up to 200%** for quiet sources, full CPU
  speed and a screen that stays awake while a film plays.
- **Music** — MP3 on the Media Engine, ID3 tags, a "My Music" pivot (songs / albums / artists /
  genres / playlists / new), a now-playing screen with cover art *or* a little spectrum that
  dances at you, and a queue. **Playlists** are your `.m3u` / `.m3u8` files under `MUSIC`,
  `PSP/MUSIC` or `PLAYLIST`, matched to songs by file name so a playlist written on a PC still
  works. □ on a song adds it to the **Portable Playlist**; □ inside it empties it. **Crossfade**
  (Now Playing → △ to the settings view) blends the last 5 seconds of a song into the next, with a
  second decoder and an equal-power curve; the queue keeps moving on every screen, not only on Now
  Playing. Cover art is drawn at full resolution (272×272) and tints the Now Playing background.
- **Windows Media Player 8's visualizations** — all seven collections with WMP 8's own preset
  names (Ambience, Bars and Waves, Battery, Musical Colors, Particle, Plenoptic, Spikes: 75 in all,
  "sepiaswirl" and "dance of the freaky circles" included) as a full-screen Now Playing view. The
  effects are Neptune's own code (`src/wmpvis.c`), matched by eye against the real WMP 8 ones
  (run locally from an XP disc and fed the same music); nothing of Microsoft's is used. They
  are painted by the CPU, so `tools/vistest.c` can render every one of them on a PC. Switching
  fades across in 0.4 s.
- **My TV** — recorded shows from `ms0:/TV`, browsed by series like My Videos.
- **Photos** — full-resolution pictures, PMC's info band (name, "3 of 25") with the song that is
  playing along the bottom, and a **slide show** ("play slide show" at the top of the list) with
  PMC's own settings: shuffle, 3–30 seconds per picture, show music. △ cycles info / picture only /
  slide-show settings.
- **Settings** — every single row does something real. No decorative toggles that lie about their
  purpose: a 3-band **equalizer** with ten presets (flat, bass, treble and PMC's acoustic,
  classical, electronic, hip hop, jazz, pop, rock), screen **brightness**, **visualizer** on/off,
  **12/24-hour** clock, duplicate-hiding, the **theme**, **backlight** always-on, **auto power
  off**, **About contents** (what is on the stick and how full it is), restore-defaults (it asks
  first), and an about box.
- **The Portable Media Center theme pack (optional)** — Neptune draws its own PMC-style look out
  of the box. If `ms0:/nmc_pmc.pak` is on the stick, it uses the real thing instead: PMC's
  background, startup picture and chime, Segoe Light, selection bars, status icons and click
  sounds. The pack is built on your own PC from Portable Media Center firmware you download
  yourself (`python tools/pmc_pack.py <extracted firmware> nmc_pmc.pak`); none of Microsoft's
  files are in this repository or in a release. Settings → Theme switches it off.
- **PMC layouts** — by default the screens are Portable Media Center's own layout (the positions
  and sizes in its theme tables, PMC's order with "my tv" first, PMC's fonts with the theme pack)
  at 272/240 scale, reflowed to fill the 16:9 screen the way PMC's own ports adapted to other
  screens: sizes stay, left-anchored elements stay, right-anchored ones follow the right edge,
  bands and lists stretch. Now Playing, the video bar, the picture viewer, About, About Contents
  and the yes/no boxes follow PMC's own screens too. Settings → Layout switches between **PMC
  16:9** and **classic** (Neptune's original wide screens).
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

Or, with a pspdev toolchain installed in WSL / Linux and no Docker:

```sh
bash tools/build-wsl.sh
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
| Video | SELECT | options menu: repeat, auto-next, screen, brightness, volume, subtitles, audio track, A-B repeat, go to time, info, controls |
| Video | ▲ / ▼ | volume (past 100% is a boost, shown amber) |
| Video | O | stop, walk away |
| Music | □ | add the song to the Portable Playlist (inside it: empty it) |
| Music | △ | shuffle on / off (classic layout) |
| Now Playing | △ | next PMC view: song / big album / track list / settings (shuffle, repeat, equalizer, crossfade) / simple / visualization |
| Visualization | ▲ / ▼ | previous / next visualization |
| Visualization | SELECT | first visualization of the next collection |
| Pictures | ◄ / ► | previous / next picture |
| Pictures | X or START | slide show play / pause |
| Pictures | △ | info band / picture only / slide-show settings |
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

- [**PMPlayer Advance**](https://github.com/DavisDev/pmplayer-advance) (jonny, cooleyes) — played
  MP4 on the PSP's hardware decoder years before this did, by a more direct route. Read as a
  reference for where Neptune's decoder goes next; none of its GPL code is used here.
- **Microsoft's Portable Media Center** — since 1.85 the palette and gradients are measured from
  a real device's theme instead of guessed from photos. The numbers are used; none of its
  artwork, fonts or sounds are included.

No third-party code is vendored here; those are linked from the pspdev image or used only as
reference.

## License

[MIT](LICENSE) © 2026 KiyomiZX — do whatever you want, just don't blame me when it does something.
