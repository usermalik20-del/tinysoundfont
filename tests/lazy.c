/* Lazy sample loading: parity and safety lane.
 *
 * Loads the fixture three ways — eager memory, lazy memory (caller-owned
 * buffer), lazy file (tsf-owned mmap) — plays an identical note sequence on
 * each, and requires bit-identical, non-silent output. Also verifies the
 * lazy sample pointer is the external source (no decoded copy), exercises
 * prefetch with a full and a clamped budget, and closes everything (the
 * ASan/UBSan lane checks the mapping ownership and leaks).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define TSF_IMPLEMENTATION
#include "tsf.h"

static unsigned long long h = 1469598103934665603ULL;
static void hash(const float* p, size_t n) { const unsigned char* b = (const unsigned char*)p; size_t i; for (i = 0; i < n * sizeof(float); i++) { h ^= b[i]; h *= 1099511628211ULL; } }

static int region_safe(const tsf* f)
{
	int p, r;
	for (p = 0; p < f->presetNum; p++)
		for (r = 0; r < f->presets[p].regionNum; r++)
		{
			const struct tsf_region* g = &f->presets[p].regions[r];
			/* The interpolator taps two frames ahead; keep one pad frame, same
			 * rule KANTA's wrapper enforces at open time. */
			if (g->offset >= g->end || (long)g->end + 2 > (long)f->sampleTotal) return 0;
		}
	return 1;
}

static void play(tsf* f, float* buf, int np)
{
	int p, i, blk;
	for (p = 0; p < np; p++)
	{
		tsf_reset(f);
		for (i = 0; i < 5; i++) tsf_note_on(f, p, 36 + i * 7, 0.3f + 0.15f * i);
		for (blk = 0; blk < 30; blk++)
		{
			tsf_render_float(f, buf, 441, 0);
			hash(buf, 441 * 2);
			if (blk == 12) tsf_note_off_all(f);
		}
	}
	tsf_reset(f);
	for (blk = 0; blk < 60; blk++)
	{
		if (blk % 10 == 0) { for (i = 0; i < 4; i++) tsf_channel_note_on(f, i, 48 + (blk / 10) * 2 + i, 0.7f); }
		if (blk == 20) tsf_channel_set_pitchwheel(f, 1, 12000);
		if (blk == 25) tsf_channel_midi_control(f, 0, 64, 127);
		if (blk == 30) tsf_channel_note_off(f, 0, 48);
		if (blk == 40) tsf_channel_midi_control(f, 0, 64, 0);
		tsf_render_float(f, buf, 441, 0);
		hash(buf, 441 * 2);
	}
}

int main(int argc, char** argv)
{
	FILE* file;
	long size;
	char* buf;
	tsf* eager, *lazyMem, *lazyFile;
	static float a[2 * 441], b[2 * 441], c[2 * 441];
	unsigned long long ha, hb, hc;
	unsigned long long za = 0;
	int np;
	int i;
	if (argc < 2) return 1;
	file = fopen(argv[1], "rb");
	if (!file) { puts("open failed"); return 1; }
	fseek(file, 0, SEEK_END); size = ftell(file); fseek(file, 0, SEEK_SET);
	if (size <= 0 || size > 0x7fffffff) { puts("bad size"); return 1; }
	buf = malloc((size_t)size);
	if (!buf || fread(buf, 1, (size_t)size, file) != (size_t)size) { puts("read failed"); return 1; }
	fclose(file);

	eager = tsf_load_memory(buf, (int)size);
	lazyMem = tsf_load_memory_lazy(buf, (int)size, 0);
	lazyFile = tsf_load_filename_lazy(argv[1], 0);
	if (!eager || !lazyMem || !lazyFile) { printf("load failed: %p %p %p\n", (void*)eager, (void*)lazyMem, (void*)lazyFile); return 1; }
	if (eager->lazy) { puts("eager instance unexpectedly lazy"); return 1; }
	if (!lazyMem->lazy || !lazyFile->lazy) { puts("lazy instance not marked lazy"); return 1; }
	if (!region_safe(eager)) { puts("fixture has a region within two frames of the buffer end; not lazy-testable"); return 1; }

	/* The lazy sample pointer must be the external source, not a decoded copy. */
	{
		size_t off = 0, ssz = 0;
		const tsf_u8* base = (const tsf_u8*)buf;
		if (!tsf_find_smpl(buf, (size_t)size, &off, &ssz)) { puts("smpl not found"); return 1; }
		if (lazyMem->fontSamples16 != (tsf_s16*)(base + off)) { puts("lazy sample pointer is not the external smpl source"); return 1; }
		if ((size_t)lazyMem->sampleTotal * 2u != (ssz & ~(size_t)1u)) { puts("lazy sampleTotal mismatch"); return 1; }
	}

	np = tsf_get_presetcount(eager);
	if (np != tsf_get_presetcount(lazyMem) || np != tsf_get_presetcount(lazyFile)) { puts("preset count mismatch"); return 1; }
	if (eager->sampleTotal != lazyMem->sampleTotal || eager->sampleTotal != lazyFile->sampleTotal) { puts("sampleTotal mismatch"); return 1; }

	tsf_set_output(eager, TSF_STEREO_INTERLEAVED, 44100, -6.0f);
	tsf_set_output(lazyMem, TSF_STEREO_INTERLEAVED, 44100, -6.0f);
	tsf_set_output(lazyFile, TSF_STEREO_INTERLEAVED, 44100, -6.0f);

	/* Prefetch: full advisory budget, then a clamped one (exercises the
	 * budget cap path), then an out-of-range index (must be a no-op). */
	tsf_set_lazy_cache_limit(lazyMem, (size_t)256 * 1024 * 1024);
	for (i = 0; i < np && i < 8; i++) tsf_prefetch_preset(lazyMem, i);
	tsf_set_lazy_cache_limit(lazyMem, 4096);
	for (i = 0; i < np && i < 8; i++) tsf_prefetch_preset(lazyMem, i);
	tsf_prefetch_preset(lazyMem, np + 5);
	tsf_prefetch_preset(eager, 0); /* eager: must be a no-op */
	tsf_set_lazy_cache_limit(lazyMem, 0);

	h = 1469598103934665603ULL; play(eager, a, np);  ha = h;
	h = 1469598103934665603ULL; play(lazyMem, b, np); hb = h;
	h = 1469598103934665603ULL; play(lazyFile, c, np); hc = h;
	for (i = 0; i < 441 * 2; i++) { if (a[i] != 0.0f) za++; }
	if (ha != hb || ha != hc) { printf("parity FAILED: eager %016llx lazyMem %016llx lazyFile %016llx\n", ha, hb, hc); return 1; }
	if (!za) { puts("output is silent"); return 1; }
	printf("lazy parity OK: hash %016llx  nonzero taps %llu  presets %d\n", ha, za, np);
	tsf_close(eager);
	tsf_close(lazyMem);
	tsf_close(lazyFile);
	/* buf outlives all three instances (lazyMem maps into it); free it only
	 * after the closes, or the leak lane fails on the fixture buffer. */
	free(buf);
	return 0;
}
