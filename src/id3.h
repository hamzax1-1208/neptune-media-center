#ifndef KIYOMI_ID3_H
#define KIYOMI_ID3_H

/* ID3v2 tag reading.
 *
 * This is what stands between Kiyomi and PMC's actual music screens. The photos show rows of
 * "Be Strong / The 2 Bears", a pivot of new/albums/artists/playlists, and "01 Hummingbird
 * (Acoustic)" — every one of those is a tag, not a filename.
 *
 * Output is UCS-2, not Shift-JIS. Filenames arrive as CP932 because that is what sceIoDread
 * hands over; tags arrive as Latin-1, UTF-16 or UTF-8 because that is what the spec allows.
 * Two different sources with two different encodings, so both get normalised at the edge to the
 * one thing intraFont actually draws. Converting tags *to* Shift-JIS to reuse the filename path
 * would be lossy for no reason — CP932 cannot hold half of Latin-1's neighbours, let alone
 * Cyrillic.
 */

#define KI_TAG_TITLE  96
#define KI_TAG_SHORT  64

typedef struct {
    unsigned short title[KI_TAG_TITLE];
    unsigned short artist[KI_TAG_SHORT];
    unsigned short album[KI_TAG_SHORT];
    unsigned short genre[KI_TAG_SHORT];   /* TCON, with "(17)"-style references spelled out */
    int  track;      /* from TRCK, which is a STRING like "3/12" — 0 if absent */
    int  have;       /* 0 = untagged or unreadable; fall back to the filename */
} KiTags;

/* Reads `path`'s ID3v2 tag. Returns 0 whether or not a tag was found — an untagged file is not
 * an error, it is a file — and < 0 only if it could not be opened. Check `have`.
 *
 * Seeks frame by frame rather than slurping the tag: album art is routinely half a megabyte and
 * can sit before the text frames, so reading "the first 32KB" would miss the title on exactly
 * the files that have the most metadata.
 */
int ki_id3_read(const char *path, KiTags *t);

/* Bytes to skip to reach the first MPEG frame — the ID3v2 tag's total length, or 0.
 * sceMp3 needs to start at real audio, and nearly every file on this card is tagged. */
long ki_id3_len(int fd);

/* Copies the embedded cover image (ID3 APIC / v2.2 PIC) into `dst`, up to `cap` bytes, and
 * returns its length — or 0 if there is none, it is not JPEG, or it does not fit.
 *
 * JPEG only, on purpose: the PSP's sceJpeg decodes nothing else, so pulling a PNG out here would
 * only defer the failure. `is_jpeg` is checked from the frame's MIME string, not guessed from the
 * bytes.
 *
 * Read on demand for the track that is playing — one file, one open — never during the tag scan.
 * 234 cover images is tens of megabytes and the scan is meant to be instant.
 */
int ki_id3_read_art(const char *path, unsigned char *dst, int cap);

/* ---- where the time actually goes ----------------------------------------------------------
 *
 * Tagging 234 files measured 2881ms. I read that as per-frame seek latency and replaced ~20
 * small reads per file with one 16KB windowed read. It got SLOWER: 3840ms. So the seeks were
 * never the cost, and the second guess (sceIoOpen walking FAT32 directory tables on a 256GB
 * card) is still only a guess.
 *
 * Two wrong theories is enough. These split the time so the next number settles it instead of
 * me: if open dominates, no read strategy can help and the library needs an index on the stick;
 * if IO dominates, the window is simply too big.
 */
void ki_id3_stats_reset(void);
unsigned int ki_id3_open_us(void);   /* microseconds inside sceIoOpen  */
unsigned int ki_id3_io_us(void);     /* microseconds inside lseek+read */

#endif
