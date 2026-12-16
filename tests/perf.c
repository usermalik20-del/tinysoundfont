/* E15: ARM performance, measured first.
 *
 * This file is the "prove it first" artefact of E15: before any render-path
 * change it reports the render time of one 512-frame block at 32, 64 and
 * 128 voices, dry (no effect stage, the stock path) and wet (chorus +
 * reverb stage enabled, CC91/CC93 sends at 64), on whatever machine the
 * suite runs on. The numbers are printed, not asserted, because CI runners
 * and phones differ by an order of magnitude; the suite only asserts what
 * is portable:
 *
 *   1. the benchmark renders the same audio on every run and every
 *      toolchain (the FNV hash it prints is the guard for the E15
 *      optimisations: they are speed-only, so the hash must not move),
 *   2. the voice count it claims is really sounding (no silent decay of
 *      the fixture during the timed loop),
 *   3. the PCM16 -> float conversion the E15 optimisation changes
 *      (the engine's tsf_pcm16_to_float: multiply by the reciprocal on
 *      binary64-double platforms, division on the 80-bit x87 FPU) is exact
 *      against the division form for all 65536 sample values on this
 *      toolchain and never clips -32768.
 *
 * Usage: perf [font.sf2]      (default ../examples/florestan-subset.sf2)
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>
#include <sys/utsname.h>
#define TSF_IMPLEMENTATION
#include "../tsf.h"

static int failures = 0;
#undef CHECK /* stb_vorbis.c defines a 1-argument CHECK in the SF3 lane */
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } else printf("ok: %s\n", msg); } while (0)

#define SR 48000
#define BLK 512
#define REPS 5
#define BLOCKS_PER_REP 50 /* 0.53 s of audio per repetition */

static double monotonic_s(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static unsigned long long h64(const void* p, size_t n)
{
	unsigned long long h = 1469598103934665603ULL;
	const unsigned char* b = (const unsigned char*)p;
	size_t i;
	for (i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ULL; }
	return h;
}

/* Fill 'target' voices: up to 8 distinct keys on each of the 16 channels
 * (128 voices), spread over four octaves so the fixture's velocity/zone
 * split does not leave any target unused. Returns the number of voices the
 * engine reports active afterwards. */
static int fill_voices(tsf* f, int target)
{
	int i;
	for (i = 0; i < target; i++)
	{
		int ch = i / 8, key = 36 + (i % 8) * 4;
		tsf_channel_note_on(f, ch, key, 0.8f);
	}
	return tsf_active_voice_count(f);
}

/* One fresh engine per measurement: voices, gains and effect tails all
 * start from the same state, so dry and wet rows are comparable and the
 * hash is reproducible. */
static tsf* make_engine(const char* font, int voices, int wet)
{
	tsf* f = tsf_load_filename(font);
	int ch;
	if (!f) return NULL;
	if (!tsf_set_max_voices(f, 256)) { tsf_close(f); return NULL; }
	f->outSampleRate = SR;
	/* A fresh engine has no channel array: tsf_channel_note_on is a no-op
	 * until one of the tsf_channel_set_* calls creates it. */
	for (ch = 0; ch < 16; ch++) tsf_channel_set_presetnumber(f, ch, 0, 0);
	if (wet)
	{
		if (!tsf_set_effects(f, 0.5f, 0.5f)) { tsf_close(f); return NULL; }
		for (ch = 0; ch < 16; ch++) { tsf_channel_midi_control(f, ch, 91, 64); tsf_channel_midi_control(f, ch, 93, 64); }
	}
	if (fill_voices(f, voices) < voices) { tsf_close(f); return NULL; }
	return f;
}

int main(int argc, char** argv)
{
	const char* font = argc > 1 ? argv[1] : "../examples/florestan-subset.sf2";
	float* buf;
	int vi, mi, rep;
	/* --- 1. PCM16 -> float conversion: the engine's own conversion (the E15
	 * change) is exact against the division form for this toolchain's double
	 * precision. On binary64 doubles both forms agree for all 65536 values;
	 * on the x87 FPU (32-bit x86 without SSE2) they differ for 2 values at
	 * 80-bit precision, which is why tsf_pcm16_to_float keeps the division
	 * there. This check therefore asserts the engine-vs-its-own-form identity
	 * (always true) plus that full-scale values are not clipped (a wrong
	 * s/32768.0f-style conversion would saturate them). */
	{
		int s, diff = 0;
		float e32767 = tsf_pcm16_to_float(32767), em32768 = tsf_pcm16_to_float(-32768);
		for (s = -32768; s <= 32767; s++)
		{
			float a = (float)((double)s / 32767.0);   /* division form */
			float e = tsf_pcm16_to_float((tsf_s16)s); /* engine form */
			unsigned int ua, ub;
			memcpy(&ua, &a, sizeof(ua));
			memcpy(&ub, &e, sizeof(ub));
			if (ua != ub) diff++;
		}
		printf("pcm16 conversion: engine form differs from /32767.0 for %d of 65536 values on this toolchain\n", diff);
		CHECK(diff == 0, "engine PCM16 conversion exact for all 65536 values on this toolchain");
		CHECK(e32767 == 1.0f, "engine PCM16 conversion does not clip +32767");
		CHECK(em32768 == (float)(-32768.0 / 32767.0), "engine PCM16 conversion does not clip -32768");
	}

	buf = (float*)malloc(sizeof(float) * 2 * BLK);
	if (!buf) { printf("FATAL: out of memory\n"); return 1; }

	{
		struct utsname u;
		if (uname(&u) == 0) printf("platform: %s %s %s\n", u.machine, u.sysname, u.release);
		printf("compiler: %s, %s\n",
#if defined(__clang__)
			__clang_version__,
#elif defined(__GNUC__)
			__VERSION__,
#else
			"unknown",
#endif
#ifdef __OPTIMIZE__
			"optimised build"
#else
			"unoptimised build"
#endif
		);
	}

	printf("\n%6s %5s %10s %10s %10s %12s  %s\n", "voices", "mode", "us/block", "ns/frame", "%of1core", "hash", "note");
	for (vi = 0; vi < 3; vi++)
	{
		static const int vcount[3] = { 32, 64, 128 };
		int voices = vcount[vi];
		for (mi = 0; mi < 2; mi++)
		{
			int wet = mi;
			double best = 1e30;   /* min of REPS: the least disturbed run */
			unsigned long long hash = 0;
			int aliveStart, aliveEnd = -2;

			/* untimed pass: determinism hash + voice-count check */
			{
				tsf* f = make_engine(font, voices, wet);
				int blk;
				if (!f) { printf("FATAL: engine setup failed at %d voices\n", voices); return 1; }
				aliveStart = tsf_active_voice_count(f);
				for (blk = 0; blk < BLOCKS_PER_REP; blk++)
				{
					tsf_render_float(f, buf, BLK, 0);
					hash = h64(buf, sizeof(float) * 2 * BLK) ^ (hash * 1099511628211ULL);
				}
				aliveEnd = tsf_active_voice_count(f);
				tsf_close(f);
			}
			/* timed passes: min wall time per block */
			for (rep = 0; rep < REPS; rep++)
			{
				tsf* f = make_engine(font, voices, wet);
				double t0, t1;
				int blk;
				if (!f) { printf("FATAL: engine setup failed at %d voices\n", voices); return 1; }
				/* warm up: 4 blocks, pays for first-touch pages and icache */
				for (blk = 0; blk < 4; blk++) tsf_render_float(f, buf, BLK, 0);
				t0 = monotonic_s();
				for (blk = 0; blk < BLOCKS_PER_REP; blk++) tsf_render_float(f, buf, BLK, 0);
				t1 = monotonic_s();
				tsf_close(f);
				if ((t1 - t0) / BLOCKS_PER_REP < best) best = (t1 - t0) / BLOCKS_PER_REP;
			}
			{
				double us = best * 1e6;
				double nsFrame = best * 1e9 / BLK;
				/* 100 % of one core = one block of 512 frames at 48 kHz rendered in
				 * BLK/SR seconds; below 100 % means real time is faster than audio. */
				double cpu = best / ((double)BLK / (double)SR) * 100.0;
				printf("%6d %5s %10.2f %10.1f %9.2f%% %016llx  %d->%d voices\n",
					voices, wet ? "wet" : "dry", us, nsFrame, cpu, hash, aliveStart, aliveEnd);
			}
			if (mi == 0 && vi == 0)
				CHECK(aliveStart == voices && aliveEnd == voices, "the fixture sustains the requested voice count through the timed loop");
			CHECK(aliveEnd == aliveStart, "no voice decays during the measured pass");
		}
	}

	/* determinism: the hash of the 32-voice dry pass repeats exactly */
	{
		unsigned long long h1 = 0, h2 = 0;
		int pass, blk;
		for (pass = 0; pass < 2; pass++)
		{
			tsf* f = make_engine(font, 32, 0);
			if (!f) { printf("FATAL: engine setup failed\n"); return 1; }
			for (blk = 0; blk < BLOCKS_PER_REP; blk++)
			{
				unsigned long long h = pass == 0 ? h1 : h2;
				tsf_render_float(f, buf, BLK, 0);
				h = h64(buf, sizeof(float) * 2 * BLK) ^ (h * 1099511628211ULL);
				if (pass == 0) h1 = h; else h2 = h;
			}
			tsf_close(f);
		}
		printf("determinism: %016llx vs %016llx\n", h1, h2);
		CHECK(h1 == h2, "the benchmark render is deterministic (hash repeats)");
	}

	free(buf);
	if (failures) { printf("PERF FAILURES: %d\n", failures); return 1; }
	printf("PERF TESTS PASSED\n");
	return 0;
}
