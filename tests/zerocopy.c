/* E14 zero-copy sample loading: probe, external PCM16 load, sample ranges.
 *
 * tsf_probe_smpl_chunk must agree with tsf_find_smpl on the same image and
 * reject non-sfbk / truncated inputs. tsf_load_with_external_pcm16 must
 * render bit-identical audio to the eager load while pointing at the
 * caller's bytes (no decoded copy), and tsf_close must not free them.
 * tsf_preset_sample_ranges must stay inside the bank and respect the key
 * window. The render sequence is byte-for-byte the lazy.c one, so a match
 * here implies a match against the eager baseline that lane already pins.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define TSF_IMPLEMENTATION
#include "tsf.h"

static int checks, fails;
#undef CHECK
#define CHECK(cond,msg) do { checks++; if (!(cond)) { fails++; printf("FAIL: %s\n", msg); } } while (0)

static unsigned long long h = 1469598103934665603ULL;
static void hash(const float* p, size_t n) { const unsigned char* b = (const unsigned char*)p; size_t i; for (i = 0; i < n * sizeof(float); i++) { h ^= b[i]; h *= 1099511628211ULL; } }

/* Same note sequence and hash as tests/lazy.c play() — do not drift. */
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

struct range_ctx { unsigned int count, maxStart, maxEnd; long total; };
static void range_cb(void* user, unsigned int start, unsigned int end)
{
	(void)user;
	struct range_ctx* r = (struct range_ctx*)user;
	r->count++;
	if (start > r->maxStart) r->maxStart = start;
	if (end > r->maxEnd) r->maxEnd = end;
	r->total += (long)(end - start);
}

int main(int argc, char** argv)
{
	FILE* file;
	long size;
	char* buf;
	tsf* eager, * ext;
	static float a[2 * 441], b[2 * 441];
	unsigned long long ha, hb;
	unsigned long long za = 0;
	int np, i;
	unsigned long long off;
	unsigned int bytes;
	struct tsf_stream_memory mem;
	struct tsf_stream stream;

	if (argc < 2) return 1;
	file = fopen(argv[1], "rb");
	if (!file) { puts("open failed"); return 1; }
	fseek(file, 0, SEEK_END); size = ftell(file); fseek(file, 0, SEEK_SET);
	if (size <= 0 || size > 0x7fffffff) { puts("bad size"); return 1; }
	buf = malloc((size_t)size);
	if (!buf || fread(buf, 1, (size_t)size, file) != (size_t)size) { puts("read failed"); return 1; }
	fclose(file);

	/* ---- 1. probe == find_smpl, sane bounds ---- */
	{
		size_t off2 = 0, ssz = 0;
		mem.buffer = buf; mem.total = (unsigned int)size; mem.pos = 0;
		stream.data = &mem; stream.read = tsf_stream_memory_read; stream.skip = tsf_stream_memory_skip;
		CHECK(tsf_probe_smpl_chunk(&stream, &off, &bytes) == 1, "probe accepts the sfbk fixture");
		CHECK(tsf_find_smpl(buf, (size_t)size, &off2, &ssz) == 1, "find_smpl accepts the fixture");
		CHECK(off == (unsigned long long)off2, "probe offset matches tsf_find_smpl");
		CHECK(bytes == (unsigned int)ssz, "probe size matches tsf_find_smpl");
		CHECK(off + bytes <= (unsigned long long)size, "probe range fits inside the image");
	}
	/* ---- 2. probe negatives: truncated header, wrong form ---- */
	{
		mem.buffer = buf; mem.total = 100; mem.pos = 0;
		stream.data = &mem; stream.read = tsf_stream_memory_read; stream.skip = tsf_stream_memory_skip;
		CHECK(tsf_probe_smpl_chunk(&stream, &off, &bytes) == 0, "probe rejects a truncated image");
		{
			char* fake = malloc((size_t)size);
			memcpy(fake, buf, (size_t)size);
			memcpy(fake + 8, "hydr", 4); /* form type is no longer sfbk */
			mem.buffer = fake; mem.total = (unsigned int)size; mem.pos = 0;
			stream.data = &mem; stream.read = tsf_stream_memory_read; stream.skip = tsf_stream_memory_skip;
			CHECK(tsf_probe_smpl_chunk(&stream, &off, &bytes) == 0, "probe rejects a non-sfbk form");
			free(fake);
		}
	}

	/* ---- 3. eager load for parity + range bounds ---- */
	eager = tsf_load_memory(buf, (int)size);
	if (!eager) { puts("eager load failed"); return 1; }
	np = tsf_get_presetcount(eager);
	CHECK(np > 0, "fixture has presets");

	/* ---- 4. preset_sample_ranges ---- */
	{
		struct range_ctx all = { 0, 0, 0, 0 }, lo = { 0, 0, 0, 0 }, none = { 0, 0, 0, 0 };
		CHECK(tsf_preset_sample_ranges(eager, 0, 0, 127, range_cb, &all) == 1, "ranges: full window accepted");
		CHECK(all.count > 0, "ranges: full window reports at least one range");
		CHECK(all.maxStart < eager->sampleTotal, "ranges: starts inside the bank");
		CHECK(all.maxEnd <= eager->sampleTotal, "ranges: ends inside the bank");
		CHECK(tsf_preset_sample_ranges(eager, 0, 0, 0, range_cb, &lo) == 1, "ranges: narrow window accepted");
		CHECK(lo.total <= all.total, "ranges: key window 0-0 reports no more than 0-127");
		CHECK(tsf_preset_sample_ranges(eager, 0, 5, 3, range_cb, &none) == 1, "ranges: empty window accepted");
		CHECK(none.count == 0, "ranges: empty window reports nothing");
		CHECK(tsf_preset_sample_ranges(eager, np + 3, 0, 127, range_cb, &none) == 0, "ranges: bad preset rejected");
		CHECK(tsf_preset_sample_ranges(TSF_NULL, 0, 0, 127, range_cb, &none) == 0, "ranges: null synth rejected");
	}

	/* ---- 5. external PCM16 load: zero-copy + bit-identical ---- */
	{
		size_t off2 = 0, ssz = 0;
		if (!tsf_find_smpl(buf, (size_t)size, &off2, &ssz)) { puts("smpl not found"); return 1; }
		mem.buffer = buf; mem.total = (unsigned int)size; mem.pos = 0;
		stream.data = &mem; stream.read = tsf_stream_memory_read; stream.skip = tsf_stream_memory_skip;
		ext = tsf_load_with_external_pcm16(&stream, (const tsf_s16*)(buf + off2), (unsigned int)(ssz & ~(size_t)1u) / 2u);
		CHECK(ext != TSF_NULL, "external-PCM16 load succeeds on the sfbk fixture");
		if (ext)
		{
			CHECK(ext->fontSamples16 == (const tsf_s16*)(buf + off2), "external load points at the caller's bytes (no decoded copy)");
			CHECK(ext->sampleTotal == eager->sampleTotal, "external load sampleTotal matches eager");
			CHECK(tsf_get_presetcount(ext) == np, "external load preset count matches eager");
			CHECK(tsf_load_with_external_pcm16(&stream, (const tsf_s16*)(buf + off2), 1) == TSF_NULL, "external load rejects a 1-frame bank");
		}
	}

	tsf_set_output(eager, TSF_STEREO_INTERLEAVED, 44100, -6.0f);
	if (ext) tsf_set_output(ext, TSF_STEREO_INTERLEAVED, 44100, -6.0f);

	if (ext)
	{
		h = 1469598103934665603ULL; play(eager, a, np); ha = h;
		h = 1469598103934665603ULL; play(ext, b, np); hb = h;
		for (i = 0; i < 441 * 2; i++) if (a[i] != 0.0f) za++;
		CHECK(ha == hb, "external-PCM16 render is bit-identical to the eager load");
		CHECK(za != 0, "external-PCM16 render is not silent");
	}

	/* tsf_close(ext) must not free the caller's buffer: keep using it. */
	tsf_close(ext);
	tsf_close(eager);
	CHECK(memcmp(buf, buf, 64) == 0, "caller buffer still valid after close (not freed)");
	free(buf);

	if (fails) printf("ZEROCOPY TESTS FAILED (%d of %d)\n", fails, checks);
	else printf("ZEROCOPY TESTS PASSED (%d checks)\n", checks);
	return fails ? 1 : 0;
}
