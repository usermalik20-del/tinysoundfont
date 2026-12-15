/* E10 prove-it-first: per-channel reverb send isolation.
 * Build against old (bca115b) and new tsf.h, run the same sequence on
 * FRESH instances (no reset-semantics dependence):
 *   solo1: ch1 only, CC91=0            -> late-tail RMS (expect ~0)
 *   solo2: ch2 only, CC91=127          -> late-tail RMS (wet reference)
 *   mix:   ch1 CC91=0 + ch2 CC91=127   -> late-tail RMS
 * New routing:  mix ~= solo2 (ch1's zero send adds no wet).
 * Old routing:  mix > solo2 (max-send folding wets ch1's dry too).
 */
#define TSF_IMPLEMENTATION
#include "tsf.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

#define SR 48000
#define BLK (SR) /* 1 s blocks */

static float late_tail(tsf* f, int ch1on, int ch1send, int ch2on)
{
	static float* buf = 0;
	int i;
	double sum = 0.0;
	tsf* g = f;
	tsf_channel_midi_control(g, 0, 91, ch1send);
	tsf_channel_midi_control(g, 0, 10, 0);       /* ch1 hard left  */
	tsf_channel_midi_control(g, 1, 91, 127);
	tsf_channel_midi_control(g, 1, 10, 127);     /* ch2 hard right */
	if (ch1on) tsf_channel_note_on(g, 0, 60, 100);
	if (ch2on) tsf_channel_note_on(g, 1, 72, 100);
	if (!buf) buf = (float*)malloc(sizeof(float) * 2 * (4 * BLK));
	tsf_render_float(g, buf, BLK, 0);   /* 1 s sustain, discard */
	if (ch1on) tsf_channel_note_off(g, 0, 60);
	if (ch2on) tsf_channel_note_off(g, 1, 72);
	tsf_render_float(g, buf, BLK, 0);   /* 1 s release, discard */
	tsf_render_float(g, buf, BLK, 0);   /* 1 s late tail = measurement */
	for (i = 0; i < BLK * 2; i++) sum += (double)buf[i] * buf[i];
	tsf_close(g);
	free(buf);
	buf = 0;
	return (float)sqrt(sum / (double)(BLK * 2));
}

static float case_fresh(int ch1on, int ch1send, int ch2on)
{
	tsf* f = tsf_load_filename("examples/florestan-subset.sf2");
	if (!f) { printf("font load failed\n"); exit(1); }
	f->outSampleRate = SR;
	if (!tsf_set_effects(f, 0.5f, 0.5f)) { printf("effects failed\n"); exit(1); }
	printf("busSize=%d preDelaySize=%d reverbSize=%d chorusSize=%d outSR=%.0f\n",
		f->effects->busSize, f->effects->preDelaySize, f->effects->reverbSize, f->effects->chorusSize, f->outSampleRate);
	return late_tail(f, ch1on, ch1send, ch2on);
}

int main(void)
{
	float solo1, solo2, mix;
	solo1 = case_fresh(1, 0, 0);
	solo2 = case_fresh(0, 0, 1);
	mix = case_fresh(1, 0, 1);
	printf("solo1 (ch1 CC91=0 only)          late-tail rms: %.6f\n", solo1);
	printf("solo2 (ch2 CC91=127 only)        late-tail rms: %.6f\n", solo2);
	printf("mix   (ch1 CC91=0 + ch2 127)     late-tail rms: %.6f\n", mix);
	printf("mix/solo2: %.3f   (new routing ~1.0; old folded routing clearly > 1.0)\n",
	       solo2 > 0 ? mix / solo2 : 0.0f);
	return 0;
}
