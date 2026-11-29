/* Native PCM storage: exact normalization, ownership, padding and rendering. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned long allocation_calls;
static int fail_allocation;
static void* test_malloc(size_t n) { allocation_calls++; return fail_allocation ? NULL : malloc(n); }
static void* test_realloc(void* p, size_t n) { allocation_calls++; return fail_allocation ? NULL : realloc(p, n); }
static void test_free(void* p) { allocation_calls++; free(p); }
#define TSF_MALLOC test_malloc
#define TSF_REALLOC test_realloc
#define TSF_FREE test_free
#define TSF_IMPLEMENTATION
#include "../tsf.h"

static tsf* load_pcm(const char* path)
{
	FILE* file = fopen(path, "rb");
	struct tsf_stream stream;
	tsf* f;
	assert(file);
	stream.data = file; stream.read = tsf_stream_stdio_read; stream.skip = tsf_stream_stdio_skip;
	f = tsf_load_internal(&stream, 1);
	fclose(file);
	return f;
}

static void compare_render(tsf* pcm, tsf* reference)
{
	float a[1024], b[1024];
	int mode, block;
	for (mode = TSF_STEREO_INTERLEAVED; mode <= TSF_MONO; mode++)
	{
		tsf_reset(pcm); tsf_reset(reference);
		tsf_set_output(pcm, (enum TSFOutputMode)mode, 44100, -9.0f);
		tsf_set_output(reference, (enum TSFOutputMode)mode, 44100, -9.0f);
		assert(tsf_set_max_voices(pcm, 128)); assert(tsf_set_max_voices(reference, 128));
		tsf_set_effects(pcm, 1, 1); tsf_set_effects(reference, 1, 1);
		assert(tsf_channel_set_presetindex(pcm, 0, 0));
		assert(tsf_channel_set_presetindex(reference, 0, 0));
		tsf_channel_set_reverb(pcm, 0, 0.4f); tsf_channel_set_reverb(reference, 0, 0.4f);
		tsf_channel_set_chorus(pcm, 0, 0.3f); tsf_channel_set_chorus(reference, 0, 0.3f);
		assert(tsf_channel_note_on(pcm, 0, 65, 0.8f));
		assert(tsf_channel_note_on(reference, 0, 65, 0.8f));
		for (block = 0; block < 300; block++)
		{
			if (block == 100) { tsf_channel_set_pitchwheel(pcm, 0, 9000); tsf_channel_set_pitchwheel(reference, 0, 9000); }
			if (block == 200) { tsf_channel_note_off(pcm, 0, 65); tsf_channel_note_off(reference, 0, 65); }
			unsigned long before = allocation_calls;
			tsf_render_float(pcm, a, 512, 0); tsf_render_float(reference, b, 512, 0);
			assert(allocation_calls == before);
			assert(!memcmp(a, b, (mode == TSF_MONO ? 512 : 1024) * sizeof(float)));
		}
	}
}

static void odd_chunk(void)
{
	/* Two PCM frames, unused odd byte, RIFF padding, next chunk sentinel. */
	unsigned char bytes[] = {0, 128, 255, 127, 42, 0, 99};
	struct tsf_stream_memory memory = {(const char*)bytes, sizeof(bytes), 0};
	struct tsf_stream stream = {&memory, tsf_stream_memory_read, tsf_stream_memory_skip};
	struct tsf_riffchunk chunk;
	tsf_s16* samples = NULL;
	unsigned int count = 0;
	memset(&chunk, 0, sizeof(chunk)); chunk.size = 5;
	assert(tsf_load_pcm_samples(&samples, &count, &chunk, &stream));
	assert(count == 2 && samples[0] == -32768 && samples[1] == 32767 && samples[2] == 0);
	assert(memory.pos == 6);
	free(samples);
	memory.pos = 0; memory.total = 3; samples = NULL;
	assert(!tsf_load_pcm_samples(&samples, &count, &chunk, &stream));
	free(samples);
}

#ifdef STB_VORBIS_INCLUDE_STB_VORBIS_H
static void odd_sf3_pcm_chunk(void)
{
	/* No pad: ASan must catch any two-byte read of the final single byte. */
	unsigned char* bytes = (unsigned char*)malloc(5);
	struct tsf_hydra hydra;
	struct tsf_hydra_shdr headers[2];
	float* samples = NULL;
	unsigned int count;
	int terminal;
	assert(bytes);
	bytes[0] = 0; bytes[1] = 128; bytes[2] = 255; bytes[3] = 127; bytes[4] = 42;
	for (terminal = 0; terminal <= 1; terminal++)
	{
		memset(&hydra, 0, sizeof(hydra)); memset(headers, 0, sizeof(headers));
		hydra.shdrs = headers; hydra.shdrNum = terminal ? 1 : 2;
		headers[0].end = 3; count = 5;
		assert(tsf_decode_sf3_samples(bytes, &samples, &count, &hydra));
		assert(count == 2);
		assert(samples[0] == (float)(-32768 / 32767.0) && samples[1] == 1.0f);
		assert(samples[2] == 0.0f);
		free(samples); samples = NULL;
	}
	free(bytes);
}
#endif

int main(int argc, char** argv)
{
	tsf* pcm; tsf* reference; tsf* copy;
	unsigned int i;
	tsf_s16 value;
	tsf probe;
	assert(argc == 2 && sizeof(tsf_s16) == 2);
	memset(&probe, 0, sizeof(probe)); probe.fontSamples16 = &value; probe.sampleTotal = 1;
	assert(tsf_sample_read(&probe, 1) == 0 && tsf_sample_read(&probe, 2) == 0);
	assert(!load_pcm("data/tone.sf3"));
	#ifndef STB_VORBIS_INCLUDE_STB_VORBIS_H
	assert(!tsf_load_filename("data/tone.sf3"));
	#else
	odd_sf3_pcm_chunk();
	{ tsf* sf3 = tsf_load_filename("data/tone.sf3");
	  assert(sf3 && sf3->fontSamples && !sf3->fontSamples16); tsf_close(sf3); }
	#endif
	for (i = 0; i < 65536; i++)
	{
		float expected;
		value = (tsf_s16)((int)i - 32768);
		expected = (float)(value / 32767.0);
		assert(tsf_sample_read(&probe, 0) == expected);
	}
	odd_chunk();
	fail_allocation = 1;
	assert(!load_pcm(argv[1]));
	fail_allocation = 0;
	pcm = load_pcm(argv[1]); reference = tsf_load_filename(argv[1]);
	assert(pcm && reference && pcm->fontSamples16 && !pcm->fontSamples);
	assert(pcm->sampleTotal && pcm->sampleTotal == reference->sampleTotal);
	assert(pcm->fontSamples16[pcm->sampleTotal] == 0);
	/* Build an independent float-backed reference when Vorbis is not enabled. */
	if (reference->fontSamples16)
	{
		reference->fontSamples = (float*)malloc(((size_t)reference->sampleTotal + 1) * sizeof(float));
		assert(reference->fontSamples);
		for (i = 0; i <= reference->sampleTotal; i++) reference->fontSamples[i] = (float)(reference->fontSamples16[i] / 32767.0);
		free(reference->fontSamples16); reference->fontSamples16 = NULL;
	}
	for (i = 0; i <= pcm->sampleTotal; i++) assert(tsf_sample_read(pcm, i) == tsf_sample_read(reference, i));
	compare_render(pcm, reference);
	copy = tsf_copy(pcm); assert(copy); tsf_close(copy);
	assert(tsf_sample_read(pcm, 0) == tsf_sample_read(reference, 0));
	copy = tsf_copy(pcm); assert(copy && copy->fontSamples16 == pcm->fontSamples16 && copy->sampleTotal == pcm->sampleTotal);
	tsf_close(pcm);
	assert(tsf_note_on(copy, 0, 60, 1.0f));
	{ float out[1024]; tsf_render_float(copy, out, 512, 0); }
	tsf_close(copy); tsf_close(reference);
	puts("PASS: PCM16 normalization, padding, short reads, float-equivalent rendering/effects/loops and shared ownership");
	return 0;
}
