/* LFO checks: the SF2 mod LFO and vibrato LFO are triangle waves whose frequency
 * is the generator value in absolute cents. There is no waveform selector in SF2,
 * and the default frequency (0 cents = 8.176 Hz) is not a disabled LFO.
 *
 * These checks fail on the earlier code in three ways:
 *  - a frequency of 0 cents returned early, so the LFO never moved;
 *  - the two low bits selected a random sample-and-hold or a sine wave;
 *  - the shape therefore was not a triangle for values like 1200 or 1201.
 */
#include <stdio.h>
#include <math.h>
#include <string.h>
#define TSF_IMPLEMENTATION
#include "../tsf.h"

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } else printf("ok: %s\n", msg); } while (0)

#define LFO_SR    44100.0f
#define LFO_BLOCK 64
#define LFO_SPAN  44100

/* Runs the LFO for one second and reports the shape ratio and the measured
 * frequency. A triangle moves at a constant rate, so the mean step magnitude is
 * the maximum step magnitude (ratio near 1). A sine is 2/pi (0.637) and a
 * sample-and-hold source is near 0 because it holds between jumps. */
static void run_lfo(int freqCents, float* shapeRatio, float* measuredHz, float* minLevel, float* maxLevel)
{
	struct tsf_voice_lfo e;
	float prev, maxAbsStep = 0.0f, sumAbsStep = 0.0f;
	int i, steps = 0;

	tsf_voice_lfo_setup(&e, 0.0f, freqCents, LFO_SR);
	prev = e.level;
	*minLevel = 1e9f;
	*maxLevel = -1e9f;
	for (i = 0; i < LFO_SPAN; i += LFO_BLOCK)
	{
		float step;
		tsf_voice_lfo_process(&e, LFO_BLOCK, LFO_SR);
		step = fabsf(e.level - prev);
		if (step > maxAbsStep) maxAbsStep = step;
		sumAbsStep += step;
		steps++;
		if (e.level < *minLevel) *minLevel = e.level;
		if (e.level > *maxLevel) *maxLevel = e.level;
		prev = e.level;
	}
	*shapeRatio = (maxAbsStep > 0.0f ? (sumAbsStep / (float)steps) / maxAbsStep : 0.0f);
	/* per block the level moves 4 * Hz / rate * block */
	*measuredHz = (maxAbsStep * LFO_SR) / (4.0f * (float)LFO_BLOCK);
}

static unsigned long long h64(const void* p, size_t n)
{
	unsigned long long h = 1469598103934665603ULL;
	const unsigned char* b = (const unsigned char*)p; size_t i;
	for (i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ULL; }
	return h;
}

int main(int argc, char** argv)
{
	float ratio, hz, lo, hi, expected;
	tsf* f;

	if (argc < 2) { puts("usage: lfo <soundfont.sf2>"); return 2; }

	/* 1. The spec default frequency (0 cents) is a running 8.176 Hz triangle. */
	run_lfo(0, &ratio, &hz, &lo, &hi);
	printf("  0 cents: %.1f Hz shape %.3f level %.2f..%.2f\n", hz, ratio, lo, hi);
	CHECK(hz > 8.0f && hz < 8.4f, "0 cents runs at the SF2 default 8.176 Hz");
	CHECK(ratio > 0.9f, "0 cents is a triangle, not a held random value");
	CHECK(hi > 0.95f && lo < -0.95f, "0 cents reaches the full +/-1 swing");

	/* 2. A multiple of four used to select the random waveform. */
	expected = 8.176f * powf(2.0f, 1200.0f / 1200.0f);
	run_lfo(1200, &ratio, &hz, &lo, &hi);
	printf("  1200 cents: %.1f Hz shape %.3f\n", hz, ratio);
	CHECK(fabsf(hz - expected) < 0.2f, "1200 cents runs at 16.35 Hz");
	CHECK(ratio > 0.9f, "1200 cents is a triangle, not random sample-and-hold");

	/* 3. Four + one used to select the sine waveform. */
	run_lfo(1201, &ratio, &hz, &lo, &hi);
	printf("  1201 cents: %.1f Hz shape %.3f\n", hz, ratio);
	CHECK(ratio > 0.9f, "1201 cents is a triangle, not a sine");

	/* 4. The full value is the frequency: +1 cent must not change the waveform. */
	run_lfo(1202, &ratio, &hz, &lo, &hi);
	CHECK(ratio > 0.9f, "1202 cents is a triangle");

	/* 5. Determinism: the LFO must not consume a random source. */
	{
		struct tsf_voice_lfo a, b;
		int i, same = 1;
		tsf_voice_lfo_setup(&a, 0.0f, 1200, LFO_SR);
		tsf_voice_lfo_setup(&b, 0.0f, 1200, LFO_SR);
		for (i = 0; i < 400; i++)
		{
			tsf_voice_lfo_process(&a, LFO_BLOCK, LFO_SR);
			tsf_voice_lfo_process(&b, LFO_BLOCK, LFO_SR);
			if (a.level != b.level) same = 0;
		}
		CHECK(same, "two LFOs with the same frequency stay in lockstep (no random source)");
	}

	f = tsf_load_filename(argv[1]);
	if (!f) { puts("FAIL: could not load soundfont"); return 1; }
	tsf_set_output(f, TSF_STEREO_INTERLEAVED, (int)LFO_SR, 0.0f);
	tsf_set_max_voices(f, 64);

	/* 6. Audible proof: the mod wheel must reach the renderer. The default SF2
	 * modulator 8.4.4 routes CC1 to vibrato depth, so a channel carrying a preset
	 * with a vibrato target must render differently at CC1=0 and CC1=127. */
	{
		static float buf[2048];
		unsigned long long dry = 0, wet = 0;
		int preset, blk, differed = 0, tested = 0;
		for (preset = 0; preset < tsf_get_presetcount(f) && preset < 8; preset++)
		{
			int r, hasVib = 0;
			for (r = 0; r < f->presets[preset].regionNum; r++)
				if (f->presets[preset].regions[r].vibLfoToPitch || f->presets[preset].regions[r].freqVibLFO)
					hasVib = 1;
			if (!hasVib) continue;
			tested++;
			tsf_reset(f);
			tsf_channel_midi_control(f, 0, 1, 0);
			tsf_note_on(f, preset, 60, 0.8f);
			memset(buf, 0, sizeof(buf));
			for (blk = 0; blk < 24; blk++) tsf_render_float(f, buf, 1024, 0);
			dry = h64(buf, sizeof(buf));

			tsf_reset(f);
			tsf_channel_midi_control(f, 0, 1, 127);
			tsf_note_on(f, preset, 60, 0.8f);
			memset(buf, 0, sizeof(buf));
			for (blk = 0; blk < 24; blk++) tsf_render_float(f, buf, 1024, 0);
			wet = h64(buf, sizeof(buf));
			if (dry != wet) differed++;
		}
		printf("  presets with a vibrato target: %d, changed by the mod wheel: %d\n", tested, differed);
		CHECK(tested > 0, "the fixture has a preset with a vibrato target");
		CHECK(differed == tested, "the mod wheel changes every vibrato-capable preset's audio");
	}
	tsf_close(f);

	printf(failures ? "LFO TESTS FAILED (%d)\n" : "LFO TESTS PASSED\n", failures);
	return failures ? 1 : 0;
}