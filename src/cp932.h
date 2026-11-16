#ifndef KIYOMI_CP932_H
#define KIYOMI_CP932_H

/* Shift-JIS (CP932) -> UCS-2, with our own table.
 *
 * Why not libccc, which ships inside libintrafont.a and has cccSJIStoUCS2 right there:
 * measured on this PSP 3000, flash0:/vsh/etc/cptbl.dat is MISSING. That file is where libccc
 * reads its codepage tables from, so its table pointers stay null in bss forever and every
 * lookup returns nothing. It did not even fail loudly — cccSJIStoUCS2("ラスト") returned a
 * count of 3 and contents of 0000 0000 0000. A correct-looking length full of nothing.
 *
 * intraFont's own INTRAFONT_STRING_SJIS mode goes through that same dead library, which is why
 * it measured width 0 for even plain ASCII.
 *
 * So the table comes with us. 22KB of rodata on a 32MB console, generated from Windows' own
 * CP932 codec (see scratchpad/gen_cp932.ps1) — the same codec that wrote these filenames to
 * the card in the first place, which is exactly what makes the round trip exact.
 */

#define KI_CP932_LEADS  60
#define KI_CP932_TRAILS 188

extern const unsigned short ki_cp932_dbcs[KI_CP932_LEADS * KI_CP932_TRAILS];

/* Substituted for any byte sequence that maps nowhere. '?' rather than U+FFFD on purpose:
 * U+FFFD is probably not in jpn0.pgf, so it would draw nothing, and a conversion failure that
 * renders as empty space is a conversion failure you never find out about. */
#define KI_CP932_SUB '?'

/* Converts NUL-terminated Shift-JIS to NUL-terminated UCS-2.
 *
 * Writes at most `cap` units including the terminator, and returns the count excluding it.
 * `bad`, if non-NULL, receives the number of characters that had to be substituted — the
 * caller is expected to look at it rather than assume a plausible return value means success.
 */
int ki_cp932_to_ucs2(const char *sjis, unsigned short *dst, int cap, int *bad);

#endif
