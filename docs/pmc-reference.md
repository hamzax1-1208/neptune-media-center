# Portable Media Center — UI reference

Taken from photographs Hamza supplied (a PMC demo video, played back on the PSP itself, shot
off the screen). Every line below is **observed**. Where a photo is blurry or cropped it says
so rather than guessing.

This is the source of truth for Kiyomi. Without it we would be building from my memory of PMC,
and memory has been wrong about this project four times already.

## The correction this reference forced

I claimed PMC was "MCE's visual language re-proportioned for a small screen — same layout, row
heights and type redrawn."

**Wrong. PMC is a navigation redesign.**

| | MCE 2002 | PMC |
|---|---|---|
| modes / actions | left-hand column of slabs | **horizontal pivot bar across the top** |
| content | grid on the right | **full-width list** |
| watermark | huge, lowercase, bleeding off top-left | **rotated 90°, down the right edge** |
| title | big caps, top-centre | **dark blue, top-left** |

At 320x240 there is no room for a left column *and* content. So the modes went up top and the
list got the whole width. Kiyomi must copy **this**, not a shrunken 2002.

## The pivot bar

The defining element. A horizontal carousel at the top:

```
   ew   ◄ albums ►   artists      playlists
```

- The **current** entry is large and **dark blue**, centred-ish, with `◄ ►` arrows hugging it.
- Neighbours sit either side, **faded and clipped by the screen edge** — you can see `ew`
  (the tail of "new") on the left and `playlists` running off the right. The clipping is the
  point: it says the strip continues.
- It carries whatever the axis of that screen is, and the axis **changes per screen**:
  - My Music: `new` / `albums` / `artists` / `playlists`
  - Album detail: **the album names themselves** — `◄ Three Days at Gre… ►` — so left/right
    pages between albums without going back
  - My Videos: **sort modes** — `sort by name` / `sort by date`

That last one matters: PMC has no separate "sort" control. Sorting *is* the pivot.

## Rows

Full width, two lines, with a small square thumbnail at the left:

```
  [art]  Be Strong                     <- white, bold
         The 2 Bears                   <- dimmer blue
  [art]  Electric Lines (Deluxe Version)
         Joe Goddard
```

- Music: **title / artist**. Pictures: **name / date** (`IBM1` over `6/6/2018`). Videos:
  **name / date**.
- Selected row is a **green gel — a full-width horizontal bar**, title going white.
- **Actions live at the top of the list, not in a menu**: `play all` and
  `add all to portable playlist` are rows, each with a small leading glyph (`►`, `+`), and they
  sit above the content rows. `play slide show` does the same job in My Pictures.

## The watermark

Rotated 90°, running down the **right** edge, faint white: `music`, `picture`, `videos`,
`settings`. Note the singular **`picture`**, not "pictures" — that is what the photo shows.

The **start screen is the exception**: `start` is rotated down the **left** edge, in a blue
slightly darker than the background rather than white.

## Start screen

```
   s
   t      my  tv
   a      my  music
   r      my  pictures
   t      my  videos
              settings          <- gel here in the photo
```

- Entries are **lowercase**: `my tv`, `my music`, `my pictures`, `my videos`, `settings`.
- **`my` is dimmer than the noun.** The nouns align in a column; `settings`, having no `my`,
  aligns with the nouns rather than the `my`. That hanging prefix is the detail that makes it
  look like PMC and not a generic list.
- Selected entry (`my videos` in the photo) gets the green gel, tight around the text.
- Background: lighter blue at the top, deeper toward the bottom.

## Settings

Title `Settings` top-left, in a **darker blue than the background** — not white. Then a plain
list, no thumbnails:

```
  Settings
    Equalizer            <- green gel
    Display
    Effects
    International
    Restore original settings
    Information
```

## Now Playing

Three states are visible across the photos:

1. **Art + number.** `Alex Clare: Three Days at Greenmount` across the top (artist, colon,
   album). Album art square on the left. A **huge track number** (`01`) to the right in dark
   blue. `01 Hummingbird (Acoustic)` beneath the art. Progress bar along the bottom;
   `00:05 ► [battery]` bottom-right.
2. **Art large.** Art fills most of the frame, `01` top-right, `00:09 ⏸ [battery]` bottom-right.
3. **Art + queue.** Art on the left, the track list on the right — playing row highlighted in a
   pale grey gel with a ⏸ glyph and its elapsed time (`Hummingbird 00:09`), the rest numbered
   `02`…`11` below.

This screen is noticeably **lighter and greyer** than the blue of the browse screens — it takes
its cast from the art.

## Palette

- Browse/start/settings: vertical gradient, light blue at top → deeper blue at bottom. Lighter
  and flatter than MCE 2002's radial.
- Selected: green gel, a flat horizontal bar. Reads less glassy than 2002's — but these are
  photographs of a compressed video on a PSP screen, so **do not trust me on the gradient
  stops**. Treat the 2002 gel as the starting point and adjust against the photos.
- Titles and the pivot bar: **dark blue on light blue**. Body text: white bold over dimmer
  blue. The inversion (dark title, white body) is unusual and worth keeping.

## Mapping to Kiyomi

PMC is 320x240 (4:3); the PSP is 480x272 (16:9). **A widening, not a shrink.** The pivot bar
and the two-line rows both want horizontal room, so 480 helps; the extra 160px goes to row text
and to showing more of the neighbouring pivot entries.

| PMC | Kiyomi | on the card |
|---|---|---|
| my music | music | `ms0:/MUSIC` 236 mp3 + `ms0:/PSP/MUSIC` 37 |
| my pictures | pictures | `ms0:/PICTURE` 6 |
| my videos | videos | `ms0:/VIDEO` 690 mp4, 33 series |
| my tv | — omit | no tuner |

## Second pass — what a closer look settled

A later, clearer set of photographs. Each of these corrects something I had **invented** after
the first pass, having written "do not invent answers to these" directly below it.

| | I had | The photo shows |
|---|---|---|
| `start` direction | reads **top-to-bottom** (+90) | reads **BOTTOM-TO-TOP** — letters turned counter-clockwise, tops facing left |
| `start` size | 1.10, a faint smudge | **~40% of the screen height**, ending right where the `my` column starts |
| start entries | spread out, DY 48 | **clustered and centred** — 5 entries over ~74px of 240, DY ~18.5 |
| Settings gel | tight around the text | **full width**, edge to edge |
| pivot neighbours | same size, just faded | **visibly smaller** as well as faded |
| pivot bar | floating on the gradient | sits on a **lighter blue band** |
| `my` on the gel | stayed dim | goes **bright** with its noun |

The `start` direction is the one worth remembering. I derived +90 from intraFont's rotation
matrix — advance along +x maps to +y at 90°, so text runs down — and then read a blurry smudge
below its anchor as confirmation. The derivation was correct and the answer was still wrong,
because PMC simply does it the other way. No amount of reasoning about the matrix was going to
produce that.

Equally: I read "floating in dead space" as "spread the entries out", and PMC clusters them
*tighter* than I had them. The entries were never the problem. The empty left half was, and
`start` is what fills it.

## Screens the second pass added

**My Music pivot is real**: `new` / `◄ albums ►` / `artists` / `playlists`, with `ew` clipped by
the left edge and `playlists` running off the right. Rows are **album art thumbnail + album name
(white bold) + artist (dim)**. `play all` is the first row, with a `►` glyph, on the gel.

**Album detail rows are SINGLE line** — dim track number, white title (`01 Hummingbird
(Acoustic)`) — unlike the album *list*, whose rows are two-line. Above them: `play all` and
`add all to portable playlist`, each with a leading glyph.

**My Pictures** shows the **folder name as the title** (`roba`), then `play slide show`, then
rows of thumbnail + name + date.

**My Videos is a FLAT list** with `sort by name` / `sort by date` on the pivot and two-line
name/date rows — no folders, no thumbnails.

> Kiyomi diverges here **deliberately**: this card holds 690 videos across 33 series folders, and
> a flat list of 690 is a filesystem dump. Kiyomi browses them as folders and puts the series
> names on the pivot — borrowing PMC's *album detail* idiom, which is exactly this. A knowing
> divergence, not a mistake, and recorded here so nobody later "fixes" it back.

**Now Playing** confirms all three states, and the big `01` is **dark blue on the art+number
screen** but **white on the art-large screen**.

## Unknowns

Honest gaps — do not invent answers to these:

- Exact gradient stops. Still photographs of a video on a handheld: they carry layout and idiom
  faithfully, but not colour values.
- What `new` shows in the My Music pivot.
- Whether the pivot wraps around at the ends. Kiyomi assumes **not** — the conservative reading.
- How the pivot behaves with 33 series. PMC's photos show a handful of albums, not 33.
