#ifndef KIYOMI_VIZ_H
#define KIYOMI_VIZ_H

/* Spectrum analyser for Now Playing.
 *
 * PMC puts album art here. We have no art yet (it needs ID3 APIC + sceJpeg), and an empty square
 * where the art goes would frame a hole — so the space earns its keep with the one thing we
 * genuinely have: the signal itself.
 *
 * This is Kiyora's visualiser done properly. There, libvlc rendered a spectrum to a bitmap and
 * the levels had to be scraped back out of pixels — which meant fighting its clipping, its peak
 * markers, and a quantisation ceiling that could never be tuned away. Here the PCM is on its way
 * to the hardware and we read the actual samples. No pixels involved.
 */

#define KI_VIZ_BANDS 28

/* Fills `out` with KI_VIZ_BANDS levels in 0..1, and `peaks` (may be NULL) with the slow-falling
 * maximum of each band.
 *
 * The peak markers are what make a spectrum read as an instrument rather than as decoration:
 * they hold the transient long enough to see it, then sink. Kiyora could never have these —
 * libvlc drew its own peak markers into the bitmap and Kiyora had to scrape them back out, which
 * is why they had to be switched off with --no-visual-peaks. Owning the samples means owning the
 * peaks.
 *
 * Cheap enough for every frame: a 256-point FFT is ~1024 butterflies, nothing next to the 130k
 * pixels the background gradient already fills.
 */
int ki_viz_frame(float *out, float *peaks);

#endif
