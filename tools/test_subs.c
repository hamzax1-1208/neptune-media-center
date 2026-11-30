/* Host-side test for src/subs.c (the .srt parser). No PSP needed:
 *
 *   gcc -std=c99 -Wall -Wextra -DKI_SUBS_HOST -Isrc tools/test_subs.c src/subs.c -o /tmp/test_subs
 *   /tmp/test_subs
 *
 * Exits 0 when every check passes. */
#include <stdio.h>
#include <string.h>

#include "subs.h"

static int g_fail, g_checks;

#define CHECK(cond, what) do { g_checks++; if (!(cond)) { g_fail++; printf("FAIL: %s (line %d)\n", what, __LINE__); } } while (0)

/* Compares a UCS-2 line with an expected array of code points (0-terminated). */
static int same(const unsigned short *got, const unsigned short *want)
{
    int i = 0;
    for (; want[i]; i++) if (got[i] != want[i]) return 0;
    return got[i] == 0;
}

static int same_ascii(const unsigned short *got, const char *want)
{
    int i = 0;
    for (; want[i]; i++) if (got[i] != (unsigned char)want[i]) return 0;
    return got[i] == 0;
}

static int parse(const char *s) { return ki_subs_parse((const unsigned char *)s, (int)strlen(s)); }

int main(void)
{
    const unsigned short *L[KI_SUBS_MAX_LINES];

    /* 1. plain file, LF line ends */
    CHECK(parse("1\n00:00:01,000 --> 00:00:02,500\nHello\nworld\n\n"
                "2\n00:00:03,000 --> 00:00:04,000\nSecond\n") == 2, "two cues parsed");
    CHECK(ki_subs_at(999, L, 3) == 0, "nothing before the first cue");
    CHECK(ki_subs_at(1000, L, 3) == 2, "cue starts on its start time");
    CHECK(same_ascii(L[0], "Hello") && same_ascii(L[1], "world"), "both lines, in order");
    CHECK(ki_subs_at(2499, L, 3) == 2, "still showing just before the end");
    CHECK(ki_subs_at(2500, L, 3) == 0, "gone at the end time");
    CHECK(ki_subs_at(2800, L, 3) == 0, "gap between cues is empty");
    CHECK(ki_subs_at(3500, L, 3) == 1 && same_ascii(L[0], "Second"), "second cue");
    CHECK(ki_subs_at(99999, L, 3) == 0, "nothing after the last cue");

    /* 2. CRLF, UTF-8 byte order mark, formatting tags */
    CHECK(parse("\xEF\xBB\xBF" "1\r\n00:00:05,000 --> 00:00:06,000\r\n"
                "<i>Italic</i> and {\\an8}<font color=\"#fff\">top</font>\r\n\r\n") == 1, "CRLF + BOM");
    CHECK(ki_subs_at(5500, L, 3) == 1 && same_ascii(L[0], "Italic and top"), "tags stripped");

    /* 3. a '<' that is not a tag stays */
    CHECK(parse("1\n00:00:01,000 --> 00:00:02,000\n1 < 2 and done\n") == 1, "lone < parsed");
    CHECK(ki_subs_at(1500, L, 3) == 1 && same_ascii(L[0], "1 < 2 and done"), "lone < kept");

    /* 4. no blank line between cues, no hours, '.' as the millisecond separator */
    CHECK(parse("1\n00:01.000 --> 00:02.000\nA\n2\n00:03.5 --> 00:04.25\nB\n") == 2, "terse timings");
    CHECK(ki_subs_at(1500, L, 3) == 1 && same_ascii(L[0], "A"), "first terse cue");
    CHECK(ki_subs_at(3499, L, 3) == 0, "3.5 means 3500 ms, not 3005");
    CHECK(ki_subs_at(3600, L, 3) == 1 && same_ascii(L[0], "B"), "second terse cue");
    CHECK(ki_subs_at(4249, L, 3) == 1 && ki_subs_at(4250, L, 3) == 0, ".25 means 250 ms");

    /* 5. hours */
    CHECK(parse("1\n01:02:03,004 --> 01:02:04,000\nLate\n") == 1, "hours parsed");
    CHECK(ki_subs_at(3723004, L, 3) == 1 && ki_subs_at(3723003, L, 3) == 0, "1h 2m 3.004s exactly");

    /* 6. UTF-8 Turkish and Japanese */
    {
        static const unsigned short tr[] = { 0x011F, 0x00FC, 0x015F, 0x0131, 0x0130, 0x00E7, 0 };
        static const unsigned short jp[] = { 0x3053, 0x3093, 0x306B, 0x3061, 0x306F, 0 };
        CHECK(parse("1\n00:00:01,000 --> 00:00:02,000\n"
                    "\xC4\x9F\xC3\xBC\xC5\x9F\xC4\xB1\xC4\xB0\xC3\xA7\n"
                    "\xE3\x81\x93\xE3\x82\x93\xE3\x81\xAB\xE3\x81\xA1\xE3\x81\xAF\n") == 1, "UTF-8 parsed");
        CHECK(ki_subs_at(1500, L, 3) == 2 && same(L[0], tr) && same(L[1], jp), "UTF-8 decoded");
    }

    /* 7. Windows-1254 bytes (not valid UTF-8) fall back to the Turkish code page */
    {
        static const unsigned short tr[] = { 0x011F, 0x00FC, 0x015F, 0x0131, 0x0130, 0x00E7, 0 };
        CHECK(parse("1\n00:00:01,000 --> 00:00:02,000\n\xF0\xFC\xFE\xFD\xDD\xE7\n") == 1, "1254 parsed");
        CHECK(ki_subs_at(1500, L, 3) == 1 && same(L[0], tr), "1254 decoded as Turkish");
    }

    /* 8. UTF-16LE with a byte order mark */
    {
        const char *src = "1\n00:00:01,000 --> 00:00:02,000\nWide\n";
        unsigned char buf[256];
        int n = 0;
        buf[n++] = 0xFF; buf[n++] = 0xFE;
        for (const char *q = src; *q; q++) { buf[n++] = (unsigned char)*q; buf[n++] = 0; }
        CHECK(ki_subs_parse(buf, n) == 1, "UTF-16LE parsed");
        CHECK(ki_subs_at(1500, L, 3) == 1 && same_ascii(L[0], "Wide"), "UTF-16LE decoded");
    }

    /* 9. more lines than the cap, and a max_lines smaller than the cue */
    CHECK(parse("1\n00:00:01,000 --> 00:00:02,000\na\nb\nc\nd\ne\n") == 1, "long cue parsed");
    CHECK(ki_subs_at(1500, L, 3) == 3 && same_ascii(L[2], "c"), "capped at three lines");
    CHECK(ki_subs_at(1500, L, 1) == 1 && same_ascii(L[0], "a"), "caller's smaller cap honoured");

    /* 10. cues out of order are sorted; a cue with only tags is dropped */
    CHECK(parse("1\n00:00:10,000 --> 00:00:11,000\nlater\n\n"
                "2\n00:00:01,000 --> 00:00:02,000\nearlier\n\n"
                "3\n00:00:20,000 --> 00:00:21,000\n<i></i>\n") == 2, "sorted, empty cue dropped");
    CHECK(ki_subs_at(1500, L, 3) == 1 && same_ascii(L[0], "earlier"), "earlier cue found");
    CHECK(ki_subs_at(10500, L, 3) == 1 && same_ascii(L[0], "later"), "later cue found");
    CHECK(ki_subs_at(20500, L, 3) == 0, "tag-only cue shows nothing");

    /* 11. junk and empty input */
    CHECK(parse("this is not a subtitle file\nat all\n") == 0, "junk gives zero cues");
    CHECK(ki_subs_count() == 0 && ki_subs_at(0, L, 3) == 0, "nothing loaded after junk");
    CHECK(ki_subs_parse(NULL, 0) == 0, "NULL buffer is safe");
    CHECK(parse("1\n00:00:01,000 --> 00:00:02,000") == 0, "timing with no text gives no cue");
    CHECK(parse("1\n00:00:01,000 --> 00:00:02,000\nno newline at end") == 1, "last line without newline");
    CHECK(ki_subs_at(1500, L, 3) == 1 && same_ascii(L[0], "no newline at end"), "its text is intact");

    /* 12. ASS: Format order honoured, commas inside the text kept, \N, tags, drawings, comments */
    CHECK(parse("[Script Info]\nTitle: x\n\n[Events]\n"
                "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
                "Dialogue: 0,0:00:01.00,0:00:04.00,Default,,0,0,0,,{\\i1}Hello,{\\i0} world\\Nsecond line\n"
                "Comment: 0,0:00:01.00,0:00:04.00,Default,,0,0,0,,not shown\n"
                "Dialogue: 0,0:00:02.50,0:00:03.00,Sign,,0,0,0,,{\\pos(10,10)}SIGN\n"
                "Dialogue: 0,0:00:02.00,0:00:09.00,Sign,,0,0,0,,{\\p1}m 0 0 l 100 0 100 100{\\p0}\n"
                "Dialogue: 1,1:02:03.45,1:02:04.00,Default,,0,0,0,,late\\hline\n") == 3, "ASS parsed, drawing and comment skipped");
    CHECK(ki_subs_at(1500, L, 3) == 2 && same_ascii(L[0], "Hello, world") && same_ascii(L[1], "second line"),
          "ASS text: comma kept, tags stripped, \\N split");
    CHECK(ki_subs_at(2700, L, 3) == 3 && same_ascii(L[2], "SIGN"), "overlapping ASS events both show, oldest first");
    CHECK(ki_subs_at(3500, L, 3) == 2, "the sign ends on time");
    CHECK(ki_subs_at(3723450, L, 3) == 1 && same_ascii(L[0], "late line"), "centiseconds and \\h");

    /* 13. ASS with a different field order (SSA v4: Marked first, no Layer) */
    CHECK(parse("[Events]\nFormat: Marked, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
                "Dialogue: Marked=0,0:00:05.00,0:00:06.00,Default,,0000,0000,0000,,ssa text\n") == 1, "SSA parsed");
    CHECK(ki_subs_at(5500, L, 3) == 1 && same_ascii(L[0], "ssa text"), "SSA timing via Format");

    /* 14. MicroDVD at the video's rate, and with a declared rate */
    ki_subs_set_fps(25000);
    CHECK(parse("{25}{50}One|Two\n{75}{100}{y:i}Three\n") == 2, "MicroDVD parsed");
    CHECK(ki_subs_at(999, L, 3) == 0 && ki_subs_at(1000, L, 3) == 2 && same_ascii(L[1], "Two"),
          "frame 25 at 25 fps is 1 s; '|' splits lines");
    CHECK(ki_subs_at(3500, L, 3) == 1 && same_ascii(L[0], "Three"), "MicroDVD style tag stripped");
    CHECK(parse("{1}{1}10.000\n{20}{30}ten fps\n") == 1, "declared rate line is not a cue");
    CHECK(ki_subs_at(1999, L, 3) == 0 && ki_subs_at(2000, L, 3) == 1, "frame 20 at a declared 10 fps is 2 s");
    ki_subs_set_fps(23976);

    /* 15. SRT that merely contains a brace is still SRT */
    CHECK(parse("1\n00:00:01,000 --> 00:00:02,000\n{\\an8}top line\n") == 1, "SRT with an override tag");
    CHECK(ki_subs_at(1500, L, 3) == 1 && same_ascii(L[0], "top line"), "still read as SRT");

    ki_subs_free();
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
