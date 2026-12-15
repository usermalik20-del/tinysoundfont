/* E13: output limiter. A stereo-linked peak limiter on the final output stage
 * (after the effects and after the E6 master bus), off by default.
 *
 * What is pinned here:
 *  1. off == never called, bit for bit, with the effects stage on and off;
 *  2. quiet material is bit-identical with the limiter ENABLED (the "below
 *     threshold the gain is exactly 1.0" guarantee: no smoothing drift);
 *  3. a loud chord stack never exceeds the threshold + 0.1 dB, in stereo and
 *     in mono;
 *  4. the limiter actually engages (measurable peak reduction, more at a
 *     lower threshold);
 *  5. attack/release sanity: instant gain reduction on the transient, a
 *     ~100 ms one-pole release, and a bit-identical tail once the release is
 *     over;
 *  6. constant CPU, measured against the same render with the limiter off.
 *
 * The default-render audio hash (f47aab2025f11bf4 at gcc -O2) is covered by
 * the suite's own regress baseline; every probe below uses a fresh tsf
 * instance so no dying-voice tail from a previous note can contaminate the
 * measurement. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>
#define TSF_IMPLEMENTATION
#include "../tsf.h"

static int failures = 0;
#undef CHECK /* the SF3 lane force-includes stb_vorbis.c which defines a 1-arg CHECK */
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } else printf("ok: %s\n", msg); } while (0)

#define SR 44100
#define BLK 512
/* the quiet probe's velocity: the render peaks well below the -3 dB threshold */
#define QUIET_VEL 0.15f
#define FNV0 1469598103934665603ULL

static unsigned long long fnv(unsigned long long h, const void* p, size_t n)
{
	const unsigned char* b = (const unsigned char*)p;
	while (n--) { h ^= *b++; h *= 1099511628211ULL; }
	return h;
}

/* dB <-> linear, the same math the engine uses (tsf_decibelsToGain). */
static double db2lin(double db) { return pow(10.0, db * 0.05); }
static double lin2db(double v) { return 20.0 * log10(v + 1e-300); }

/* One fresh instance with the test's standard configuration: 44.1 kHz, 64
 * pre-allocated voices (no allocation while rendering), optional effects. */
static tsf* open_font(const char* font, enum TSFOutputMode mode, int effectsOn)
{
	tsf* f = tsf_load_filename(font);
	if (!f) { printf("FATAL: cannot open %s\n", font); exit(1); }
	tsf_set_output(f, mode, SR, 0.0f);
	tsf_set_max_voices(f, 64);
	if (effectsOn) tsf_set_effects(f, 0.6f, 0.7f);
	return f;
}

/* The stock scenario: three channels (piano melody, brass chords, violin
 * pad), 3.5 s of 44.1 kHz output. Returns the FNV hash of the whole render
 * and the largest absolute sample. `vel` scales the notes: 1.0 is the loud
 * chord stack, 0.3 is the quiet render. `limiterMode`: -1 = never call
 * tsf_set_limiter, 0 = call it disabled, 1 = call it enabled. */
static unsigned long long stock_render(const char* font, enum TSFOutputMode mode, int effectsOn,
	int limiterMode, float thr_db, float vel, float* peakOut)
{
	static float buf[2 * BLK];
	tsf* f = open_font(font, mode, effectsOn);
	const int blocks = 300; /* 300 * 512 / 44100 = 3.48 s */
	const int ch = (mode == TSF_MONO ? 1 : 2);
	int i, blk;
	unsigned long long h = FNV0;
	float pk = 0.0f;
	tsf_channel_set_presetindex(f, 0, 0);  /* piano */
	tsf_channel_set_presetindex(f, 1, 10); /* brass */
	tsf_channel_set_presetindex(f, 2, 7);  /* violin */
	for (i = 0; i < 3; i++)
	{
		tsf_channel_midi_control(f, i, 7, 100);
		tsf_channel_midi_control(f, i, 10, 40 + 40 * i);
		/* the wet comes from the channel sends (CC91 reverb, CC93 chorus) */
		tsf_channel_midi_control(f, i, 91, 100);
		tsf_channel_midi_control(f, i, 93, 60);
	}
	if (limiterMode >= 0) tsf_set_limiter(f, limiterMode, thr_db);
	for (blk = 0; blk < blocks; blk++)
	{
		if (blk == 0 || blk == 60 || blk == 120)
		{
			tsf_channel_note_on(f, 0, 60, vel);
			tsf_channel_note_on(f, 0, 67, vel);
			for (i = 0; i < 8; i++) tsf_channel_note_on(f, 1, 45 + i * 2, vel);
			for (i = 0; i < 4; i++) tsf_channel_note_on(f, 2, 64 + i * 3, vel);
		}
		if (blk == 180) tsf_channel_note_off_all(f, 0);
		tsf_render_float(f, buf, BLK, 0);
		for (i = 0; i < ch * BLK; i++) if (fabsf(buf[i]) > pk) pk = fabsf(buf[i]);
		h = fnv(h, buf, sizeof(float) * (size_t)(ch * BLK));
	}
	tsf_close(f);
	if (peakOut) *peakOut = pk;
	return h;
}

/* ------------------------------------------------------------------ *
 * Attack / release probe: a loud chord stack killed instantly, then a
 * quiet note under the threshold for the rest of the render. The wet/dry
 * (limiter on/off) sample ratio IS the limiter gain at that frame, because
 * the limiter only ever multiplies. Effects are off here on purpose: a
 * reverb tail would keep the peak above the threshold and hide the release.
 * ------------------------------------------------------------------ */
#define AR_NB 400                  /* 400 * 512 / 44100 = 4.64 s */
#define AR_KILL 8                  /* the loud stack stops at block 8 (93 ms) */
static float* arDry = 0; /* heap: 4.6 s of stereo, kept out of .bss (valgrind) */
static float* arWet = 0;

static void ar_render(const char* font, int limiterOn, float thr_db, float* out)
{
	int i, blk;
	tsf* f = open_font(font, TSF_STEREO_INTERLEAVED, 0);
	tsf_channel_set_presetindex(f, 1, 0); /* piano for the quiet note */
	tsf_channel_midi_control(f, 1, 7, 100);
	tsf_channel_midi_control(f, 1, 10, 64);
	if (limiterOn) tsf_set_limiter(f, 1, thr_db);
	for (i = 0; i < 12; i++) tsf_channel_note_on(f, 0, 45 + i * 2, 1.0f);
	for (blk = 0; blk < AR_NB; blk++)
	{
		if (blk == AR_KILL)
		{
			tsf_channel_sounds_off_all(f, 0);    /* the transient ends here */
			tsf_channel_note_on(f, 1, 64, 0.3f); /* quiet material, below threshold */
		}
		tsf_render_float(f, out + blk * 2 * BLK, BLK, 0);
	}
	tsf_close(f);
}

/* Largest absolute stereo sample in frames [f0, f0+n) of an interleaved
 * buffer, and (optionally) the frame it came from. */
static float win_peak(const float* b, int f0, int n, int* at)
{
	int i; float pk = 0.0f; int idx = f0;
	for (i = f0 * 2; i < (f0 + n) * 2; i++)
		if (fabsf(b[i]) > pk) { pk = fabsf(b[i]); idx = i / 2; }
	if (at) *at = idx;
	return pk;
}

/* The gain the limiter applied at the loudest frame of [f0, f0+n):
 * wet / dry at the same frame. 1.0 = no reduction. */
static double win_gain(const float* dry, const float* wet, int f0, int n)
{
	int at = f0, k;
	float pk = win_peak(dry, f0, n, &at);
	if (pk <= 0.0f) return 1.0;
	for (k = 0; k < 2; k++)
	{
		double d = fabs((double)dry[at * 2 + k]), w = fabs((double)wet[at * 2 + k]);
		if (d >= (double)pk * 0.999999) return (d > 0.0 ? w / d : 1.0);
	}
	return 1.0;
}

/* CPU: 10 s of 48 kHz stereo, 8 voices, reverb + chorus, limiter on or off.
 * Returns the wall time in seconds. */
static double cpu_render(const char* font, int limiterOn)
{
	tsf* g = open_font(font, TSF_STEREO_INTERLEAVED, 1);
	static float big[2 * BLK * 4];
	const int blocks = (10 * 48000) / (BLK * 4);
	struct timespec t0, t1;
	int i, blk;
	double wall;
	g->outSampleRate = 48000;
	if (limiterOn) tsf_set_limiter(g, 1, -6.0f);
	for (i = 0; i < 8; i++) tsf_channel_note_on(g, i % 16, 48 + i * 4, 0.95f);
	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (blk = 0; blk < blocks; blk++) tsf_render_float(g, big, BLK * 4, 0);
	clock_gettime(CLOCK_MONOTONIC, &t1);
	wall = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
	printf("cpu (limiter %s): 10 s @48 kHz stereo, 8 voices, reverb+chorus: %.3f s wall (%.2f%% of one core)\n",
		limiterOn ? "ON " : "OFF", wall, wall / 10.0 * 100.0);
	tsf_close(g);
	return wall;
}

int main(int argc, char** argv)
{
	const char* font = (argc > 1 ? argv[1] : "../examples/florestan-subset.sf2");
	const float thr = -3.0f;
	/* the acceptance ceiling: threshold + 0.1 dB, through the engine's own dB math */
	const float ceiling = tsf_decibelsToGain(thr) * (float)db2lin(0.1);
	float pkA = 0.0f, pkB = 0.0f, pkC = 0.0f, pkD = 0.0f;
	float pkQuiet = 0.0f, pkLoudDry = 0.0f, pkLoudLim = 0.0f;
	{
		tsf* probe = tsf_load_filename(font);
		if (!probe) { printf("cannot open %s\n", font); return 1; }
		tsf_close(probe);
	}

	printf("-- E13 output limiter --\n");
	printf("threshold %.2f dBFS (%.5f), ceiling +0.1 dB = %.5f\n", thr, tsf_decibelsToGain(thr), ceiling);

	/* ---- 1. disabled == never called, bit for bit ------------------- */
	{
		unsigned long long neverOn = stock_render(font, TSF_STEREO_INTERLEAVED, 1, -1, 0.0f, 1.0f, &pkA);
		unsigned long long offOn = stock_render(font, TSF_STEREO_INTERLEAVED, 1, 0, thr, 1.0f, &pkB);
		unsigned long long neverOff = stock_render(font, TSF_STEREO_INTERLEAVED, 0, -1, 0.0f, 1.0f, &pkC);
		unsigned long long offOff = stock_render(font, TSF_STEREO_INTERLEAVED, 0, 0, thr, 1.0f, &pkD);
		printf("stock render hash, effects on : never called %016llx, tsf_set_limiter(f,0,-3) %016llx\n", neverOn, offOn);
		printf("stock render hash, effects off: never called %016llx, tsf_set_limiter(f,0,-3) %016llx\n", neverOff, offOff);
		CHECK(neverOn != 0 && neverOn == offOn,
			"limiter disabled == never called: bit-identical (effects on, 3.5 s)");
		CHECK(neverOff != 0 && neverOff == offOff,
			"limiter disabled == never called: bit-identical (effects off, 3.5 s)");
		CHECK(pkA == pkB && pkC == pkD, "disabled render peaks identical");
		CHECK(neverOn != neverOff, "effects stage actually changes the render (hash differs)");
	}

	/* ---- 2. quiet material is bit-identical with the limiter ON ------ */
	{
		float pkQOff = 0.0f;
		unsigned long long quietOff = stock_render(font, TSF_STEREO_INTERLEAVED, 1, 0, thr, QUIET_VEL, &pkQOff);
		unsigned long long quietOn = stock_render(font, TSF_STEREO_INTERLEAVED, 1, 1, thr, QUIET_VEL, &pkQuiet);
		printf("quiet render peak: %.5f (%.2f dBFS), threshold %.2f dBFS -> %.1f dB of headroom\n",
			pkQuiet, lin2db(pkQuiet), (double)thr, (double)thr - lin2db(pkQuiet));
		printf("quiet render hash: limiter off %016llx, limiter ON at %.0f dB %016llx\n",
			quietOff, (double)thr, quietOn);
		CHECK(pkQuiet > 1e-4f, "quiet material still produces audio");
		CHECK(lin2db(pkQuiet) < (double)thr - 12.0,
			"quiet material stays at least 12 dB under the threshold (the check is not vacuous)");
		CHECK(quietOff == quietOn,
			"quiet material: limiter ENABLED renders bit-identically to disabled (gain exactly 1.0)");
		CHECK(pkQuiet == pkQOff, "quiet peak identical with the limiter enabled");
	}

	/* ---- 3./4. loud chord stack: ceiling holds and the limiter engages - */
	{
		unsigned long long loudDry = stock_render(font, TSF_STEREO_INTERLEAVED, 1, 0, thr, 1.0f, &pkLoudDry);
		unsigned long long loudLim = stock_render(font, TSF_STEREO_INTERLEAVED, 1, 1, thr, 1.0f, &pkLoudLim);
		double reduction = lin2db(pkLoudDry) - lin2db(pkLoudLim);
		printf("loud chord stack (effects on): peak without limiter %.5f (%.2f dBFS), with limiter %.5f (%.2f dBFS), reduction %.2f dB\n",
			pkLoudDry, lin2db(pkLoudDry), pkLoudLim, lin2db(pkLoudLim), reduction);
		CHECK(pkLoudDry > ceiling, "the unlimited loud stack really does exceed the ceiling");
		CHECK(pkLoudLim <= ceiling, "loud stack WITH limiter never exceeds threshold + 0.1 dB");
		CHECK(loudDry != loudLim, "the limiter changes the loud render (hash differs)");
		CHECK(reduction > 0.5, "the limiter engages: peak reduced by more than 0.5 dB");
	}

	/* ---- 5. attack / release -------------------------------------- */
	{
		double g0, g100, r0, r100;
		int ndiff = 0, firstdiff = -1, i, kill = AR_KILL * BLK;
		float loudPeakDry, loudPeakWet;
		arDry = (float*)malloc(sizeof(float) * 2 * BLK * AR_NB);
		arWet = (float*)malloc(sizeof(float) * 2 * BLK * AR_NB);
		if (!arDry || !arWet) { printf("FATAL: out of memory\n"); return 1; }
		ar_render(font, 0, 0.0f, arDry);
		ar_render(font, 1, -12.0f, arWet);
		loudPeakDry = win_peak(arDry, 0, kill, 0);
		loudPeakWet = win_peak(arWet, 0, kill, 0);
		g0 = win_gain(arDry, arWet, kill, 256);
		g100 = win_gain(arDry, arWet, kill + (int)(0.100 * SR), 512);
		r0 = -lin2db(g0);
		r100 = -lin2db(g100);
		printf("transient: dry peak %.5f (%.2f dBFS), limited peak %.5f (%.2f dBFS)\n",
			loudPeakDry, lin2db(loudPeakDry), loudPeakWet, lin2db(loudPeakWet));
		printf("gain right after the transient: %.4f (%.2f dB of reduction)\n", g0, r0);
		printf("gain 100 ms later: %.4f (%.2f dB of reduction)\n", g100, r100);
		CHECK(loudPeakWet <= tsf_decibelsToGain(-12.0f) * (float)db2lin(0.1),
			"the very first frame above the threshold is already limited (attack holds the ceiling)");
		CHECK(g0 < 0.6, "instant attack: the gain is already well below unity right after the transient");
		CHECK(r0 > 6.0, "the transient asks for more than 6 dB of reduction");
		CHECK(r100 < r0 * 0.5,
			"release: ~100 ms later less than half of the initial gain reduction remains (one-pole, tau 100 ms)");
		CHECK(g100 > g0, "release moves the gain back toward unity");
		/* the release must finish exactly, restoring the bit-exact bypass */
		for (i = (int)(2.0 * SR) * 2; i < AR_NB * BLK * 2; i++)
			if (arWet[i] != arDry[i]) { ndiff++; if (firstdiff < 0) firstdiff = i / 2; }
		printf("tail after the release (2.0 s .. 4.6 s): %d samples differ, first at frame %d\n", ndiff, firstdiff);
		CHECK(ndiff == 0,
			"late tail is bit-identical to the unlimited render (release snapped back to gain 1.0)");
		free(arDry); free(arWet); arDry = arWet = 0;
	}

	/* ---- 6. the threshold is honoured ------------------------------ */
	{
		float pk6 = 0.0f, pk1 = 0.0f;
		stock_render(font, TSF_STEREO_INTERLEAVED, 1, 1, -6.0f, 1.0f, &pk6);
		stock_render(font, TSF_STEREO_INTERLEAVED, 1, 1, -1.0f, 1.0f, &pk1);
		printf("threshold -6 dB: peak %.5f (%.2f dBFS); threshold -1 dB: peak %.5f (%.2f dBFS)\n",
			pk6, lin2db(pk6), pk1, lin2db(pk1));
		CHECK(pk1 > pk6, "a -1 dB threshold renders a higher peak than a -6 dB threshold");
		CHECK(pk6 <= tsf_decibelsToGain(-6.0f) * (float)db2lin(0.1), "-6 dB ceiling holds");
		CHECK(pk1 <= tsf_decibelsToGain(-1.0f) * (float)db2lin(0.1), "-1 dB ceiling holds");
		{
			/* the limiter is not a fixed attenuator: the peak tracks the threshold */
			double d6 = fabs(lin2db(pk6) - (-6.0)), d1 = fabs(lin2db(pk1) - (-1.0));
			CHECK(d6 < 0.1 && d1 < 0.1, "each threshold is met to within 0.1 dB");
		}
	}

	/* ---- 7. mono output mode -------------------------------------- */
	{
		float pkMonoDry = 0.0f, pkMonoLim = 0.0f;
		unsigned long long monoDry = stock_render(font, TSF_MONO, 1, 0, thr, 1.0f, &pkMonoDry);
		unsigned long long monoLim = stock_render(font, TSF_MONO, 1, 1, thr, 1.0f, &pkMonoLim);
		/* mono precedence: tests/portamento.c renders TSF_MONO the same way */
		printf("mono: peak without limiter %.5f (%.2f dBFS), with limiter %.5f (%.2f dBFS)\n",
			pkMonoDry, lin2db(pkMonoDry), pkMonoLim, lin2db(pkMonoLim));
		CHECK(pkMonoDry > ceiling, "the unlimited mono stack exceeds the ceiling");
		CHECK(pkMonoLim <= ceiling, "mono: loud stack with the limiter never exceeds threshold + 0.1 dB");
		CHECK(monoDry != monoLim, "mono: the limiter changes the render");
		CHECK(lin2db(pkMonoDry) - lin2db(pkMonoLim) > 0.5, "mono: the limiter engages");
		{
			/* mono, quiet: still bit-identical with the limiter on */
			float pkq = 0.0f;
			unsigned long long qOff = stock_render(font, TSF_MONO, 1, 0, thr, QUIET_VEL, &pkq);
			unsigned long long qOn = stock_render(font, TSF_MONO, 1, 1, thr, QUIET_VEL, &pkq);
			CHECK(qOff == qOn, "mono quiet material: limiter enabled renders bit-identically to disabled");
		}
	}

	/* ---- 8. state survives tsf_reset (documented choice) ----------- */
	{
		/* The limiter is transport-adjacent filter state, like the effect
		 * buffers: tsf_reset ends the voices but neither clears the reverb
		 * tail nor the limiter gain. Reset it explicitly by calling
		 * tsf_set_limiter again (it always restarts from unity). */
		static float buf[2 * BLK];
		tsf* g = open_font(font, TSF_STEREO_INTERLEAVED, 0);
		float gLoud, gAfterReset;
		tsf_set_limiter(g, 1, -12.0f);
		tsf_channel_midi_control(g, 0, 7, 100); /* tsf_channel_note_on needs the channel to exist */
		tsf_channel_midi_control(g, 1, 7, 100);
		for (int i = 0; i < 12; i++) tsf_channel_note_on(g, 0, 45 + i * 2, 1.0f);
		tsf_render_float(g, buf, BLK, 0);
		gLoud = g->limiterGain;
		CHECK(gLoud < 0.6f, "the loud stack drives the limiter gain below 0.6");
		tsf_reset(g);
		/* a quiet note after the reset: the gain is not unity until the release ends */
		tsf_channel_midi_control(g, 1, 7, 100);
		gAfterReset = g->limiterGain;
		tsf_channel_note_on(g, 1, 64, 0.3f);
		tsf_render_float(g, buf, BLK, 0);
		printf("limiter gain: %.5f after the loud block, %.5f after tsf_reset, %.5f after 1 more quiet block\n",
			(double)gLoud, (double)gAfterReset, (double)g->limiterGain);
		CHECK(g->limiterGain > 0.0f && g->limiterGain <= 1.0f, "gain stays in (0, 1] after tsf_reset");
		CHECK(g->limiterGain < 1.0f, "the limiter gain survives tsf_reset (release continues, it is not silently reset)");
		tsf_set_limiter(g, 1, -12.0f);
		CHECK(g->limiterGain == 1.0f, "tsf_set_limiter restarts the gain at exactly 1.0");
		tsf_set_limiter(g, 0, -12.0f);
		CHECK(g->limiterEnabled == 0 && g->limiterGain == 1.0f, "disabling restores the bypass state");
		tsf_close(g);
	}

	/* ---- 9. CPU: constant, measured against the limiter-off render --- */
	{
		double off = cpu_render(font, 0);
		double on = cpu_render(font, 1);
		double delta = on - off;
		printf("limiter cost: %+.3f s per 10 s of audio (%+.2f%% of one core at 48 kHz), %.2fx the limiter-off render\n",
			delta, delta / 10.0 * 100.0, on / off);
		/* 1 % of one core over 10 s of audio = 0.1 s. The relative check is the
		 * noise-proof one: the limiter may not double the render cost (it is a
		 * handful of ops per frame, so ~1.02x is expected). */
		CHECK(delta < 0.10, "limiter cost is under 1% of one core (10 s of 48 kHz audio)");
		CHECK(on < off * 2.0, "the limiter does not dominate the render (cost within 2x of limiter-off)");
	}

	if (failures) { printf("LIMITER FAILURES: %d\n", failures); return 1; }
	printf("LIMITER TESTS PASSED\n");
	return 0;
}
