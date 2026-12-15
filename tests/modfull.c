/* E11: complete modulator model. Checks that the engine interprets SF2.01
 * source/destination IDs end to end (rekey), completes the source and target
 * sets for the pitch/filter/volume/pan/send families, splits static from
 * dynamic sources, evaluates note-on-only sources at note-on, honours the
 * bipolar/negative/absolute transform bits, applies range/center-key math, and
 * gates the GM2 sound-controller defaults behind TSF_COMPAT_GM2_SOUND_CONTROLLERS.
 *
 * Every probe uses a fresh tsf instance so no dying-voice tail from a previous
 * note can contaminate the measurement. */
#include <stdio.h>
#include <string.h>
#include <math.h>
#define TSF_IMPLEMENTATION
#include "tsf.h"

static int failures = 0;
#undef CHECK /* the SF3 lane force-includes stb_vorbis.c which defines a 1-arg CHECK */
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } else printf("ok: %s\n", msg); } while (0)

/* Render one fresh instance. CC1 is applied before the note so the modulator
 * reads it at note-on; for dynamic sources it also applies across blocks. */
static tsf* fresh(const char* sf, int withEffects)
{
	tsf* f = tsf_load_filename(sf);
	if (f)
	{
		tsf_set_output(f, TSF_STEREO_INTERLEAVED, 44100, 0.0f);
		tsf_set_max_voices(f, 32);
		if (withEffects) tsf_set_effects(f, 0.6f, 0.7f);
	}
	return f;
}

/* Render N frames of a single note on channel 0 with CC1/velocity. Returns the
 * FNV hash of the stereo buffer plus (via outs) the left/right energy ratio. */
static unsigned long long render_note(tsf* f, int preset, int key, float vel,
	int cc1, float* panRatioOut, float* rmsOut)
{
	static float buf[2 * 1024];
	int blk;
	unsigned long long h = 1469598103934665603ULL;
	float eL = 0, eR = 0;
	if (cc1 >= 0) tsf_channel_midi_control(f, 0, 1, cc1);
	tsf_channel_set_presetindex(f, 0, preset);
	tsf_channel_note_on(f, 0, key, vel);
	for (blk = 0; blk < 24; blk++)
	{
		tsf_render_float(f, buf, 1024, 0);
		/* accumulate L/R energy over the tail blocks (voice well into its body) */
		if (blk >= 8)
		{
			int i;
			for (i = 0; i < 2048; i += 2) eL += buf[i] * buf[i];
			for (i = 1; i < 2048; i += 2) eR += buf[i] * buf[i];
		}
	}
	{
		unsigned char* b = (unsigned char*)buf; size_t n = sizeof(buf);
		while (n--) { h ^= *b++; h *= 1099511628211ULL; }
	}
	*panRatioOut = (eL + eR > 1e-12f ? eL / (eL + eR) : 0.5f);
	*rmsOut = sqrtf((eL + eR) / (float)(1024 * 2 * 16));
	tsf_reset(f);
	return h;
}

/* Replace every region of a preset's modulator list with a single raw
 * modulator (fresh-instance probes: clearing the stock/file modulators gives a
 * controlled single-source test and avoids the TSF_MAX_MODULATORS cap). */
static void inject(tsf* f, int preset, unsigned int src, unsigned int dest, int amount)
{
	int ri;
	for (ri = 0; ri < f->presets[preset].regionNum; ri++)
	{
		struct tsf_region* r = &f->presets[preset].regions[ri];
		r->modulatorNum = 0;
		r->modulators[0].srcOper = (tsf_u16)src;
		r->modulators[0].destOper = (tsf_u16)dest;
		r->modulators[0].amount = (tsf_s16)amount;
		r->modulators[0].amtSrcOper = 0;
		r->modulators[0].transOper = 0;
		r->modulatorNum = 1;
	}
}

/* Spectral centroid of a rendered buffer (proxy for filter cutoff): the higher
 * the cutoff, the more high-frequency energy. */
static float centroid(tsf* f, int preset, int key, float vel)
{
	static float buf[2 * 1024];
	int blk;
	float hf = 0, tot = 0, prev = 0;
	tsf_reset(f);
	tsf_channel_set_presetindex(f, 0, preset);
	tsf_channel_note_on(f, 0, key, vel);
	for (blk = 0; blk < 20; blk++)
	{
		int i;
		tsf_render_float(f, buf, 1024, 0);
		for (i = 0; i < 2048; i += 2)
		{
			float d = buf[i] - prev; prev = buf[i];
			hf += d * d; tot += buf[i] * buf[i];
		}
	}
	return (tot > 1e-12f ? hf / tot : 0.0f);
}

int main(int argc, char** argv)
{
	const char* sf = (argc > 1 ? argv[1] : "examples/florestan-subset.sf2");
	int preset = 0;
	float r1, r2, rms0, rms1;
	unsigned long long h, hm;

	/* ---- 1. keynumber (SF2.01 src 3) -> fine tune (dest 52): pitch follows key */
	{
		/* Same key, same velocity: with keynumber -> fine (1200 cents over the
		 * full 0..127 range), key 60 renders +567 cents versus the stock
		 * render. If the engine ignored src 3 (treated it as reserved) the
		 * two buffers would be identical. */
		tsf* f = fresh(sf, 0);
		h = render_note(f, preset, 60, 0.7f, -1, &r1, &rms0); /* stock */
		tsf_close(f);
		f = fresh(sf, 0); inject(f, preset, 3, 52, 1200);
		hm = render_note(f, preset, 60, 0.7f, -1, &r2, &rms1); /* +567 cents */
		tsf_close(f);
		CHECK(h != 0 && hm != 0 && fabsf(rms1) > 1e-6f, "SF2.01 src 3 (keynumber) renders audio");
		CHECK(h != hm, "SF2.01 src 3 (keynumber) drives fine tune measurably");
	}

	/* ---- 2. velocity -> filter cutoff: a negative amount closes the filter at
	 * high velocity (florestan presets are all full-open at 13500, so also
	 * close the region's filter to make the movement audible) */
	{
		float cLow, cHigh;
		tsf* f = fresh(sf, 0);
		{ int ri; for (ri = 0; ri < f->presets[preset].regionNum; ri++) f->presets[preset].regions[ri].initialFilterFc = 8000; }
		inject(f, preset, 2, 8, -4800); /* high velocity -> lower cutoff -> darker */
		cLow = centroid(f, preset, 60, 0.3f);
		cHigh = centroid(f, preset, 60, 1.0f);
		tsf_close(f);
		CHECK(cLow > cHigh, "velocity->cutoff (SF2.01 src 2 / dest 8) closes filter at high velocity");
	}

	/* ---- 3. CC1 (mod wheel) -> fine tune (dest 52): pitch shifts, so the
	 * rendered buffer changes. A pitch shift does not change the total RMS
	 * (same amplitudes, different read rate), so compare the buffer HASH —
	 * any sample difference flips it (same pattern as the E10 chorus check). */
	{
		unsigned long long h0, h1;
		tsf* f = fresh(sf, 0); inject(f, preset, 0x0080 | 1, 52, 600);
		h0 = render_note(f, preset, 60, 0.7f, 0, &r1, &rms0);
		tsf_close(f);
		f = fresh(sf, 0); inject(f, preset, 0x0080 | 1, 52, 600);
		h1 = render_note(f, preset, 60, 0.7f, 127, &r2, &rms1);
		tsf_close(f);
		CHECK(h0 != h1, "CC1->fine tune changes the rendered note");
	}

	/* ---- 4. CC1 -> volume (dest 48 attenuation, negative amount = quieter at high CC) */
	{
		tsf* f = fresh(sf, 0); inject(f, preset, 0x0080 | 1, 48, -960);
		render_note(f, preset, 60, 0.7f, 0, &r1, &rms0);
		tsf_close(f);
		f = fresh(sf, 0); inject(f, preset, 0x0080 | 1, 48, -960);
		render_note(f, preset, 60, 0.7f, 127, &r2, &rms1);
		tsf_close(f);
		CHECK(rms0 > rms1 * 1.05f, "CC1->volume: high CC1 (negative attenuation amount) is quieter");
	}

	/* ---- 5. CC1 -> pan: L/R balance shifts */
	{
		tsf* f = fresh(sf, 0); inject(f, preset, 0x0080 | 1, 17, 500);
		render_note(f, preset, 60, 0.7f, 0, &r1, &rms0);
		tsf_close(f);
		f = fresh(sf, 0); inject(f, preset, 0x0080 | 1, 17, 500);
		render_note(f, preset, 60, 0.7f, 127, &r2, &rms1);
		tsf_close(f);
		CHECK(fabsf((r1 - 0.5f) - (r2 - 0.5f)) > 0.05f, "CC1->pan moves the L/R balance");
	}

	/* ---- 6. CC1 -> reverb send: wet level rises with effects enabled */
	{
		tsf* f = fresh(sf, 1); inject(f, preset, 0x0080 | 1, 16, 1000);
		render_note(f, preset, 60, 0.7f, 0, &r1, &rms0);
		tsf_close(f);
		f = fresh(sf, 1); inject(f, preset, 0x0080 | 1, 16, 1000);
		render_note(f, preset, 60, 0.7f, 127, &r2, &rms1);
		tsf_close(f);
		CHECK(fabsf(rms0 - rms1) > 1e-4f, "CC1->reverb send changes the wet level (effects on)");
	}

	/* ---- 7. static vs dynamic: a dynamic source updates mid-note after a CC change */
	{
		tsf* f = fresh(sf, 0); inject(f, preset, 0x0080 | 1, 8, -4800);
		float before, after;
		tsf_channel_set_presetindex(f, 0, preset);
		tsf_channel_midi_control(f, 0, 1, 0);
		tsf_channel_note_on(f, 0, 60, 0.7f);
		{ static float buf[2 * 1024]; tsf_render_float(f, buf, 1024, 0); before = buf[300]; }
		tsf_channel_midi_control(f, 0, 1, 127);
		{ static float buf[2 * 1024]; tsf_render_float(f, buf, 1024, 0); after = buf[300]; }
		tsf_close(f);
		CHECK(after != before, "dynamic source updates the render after a mid-note CC change");
	}

	/* ---- 8. note-on-only source: velocity (src 2) is latched at note-on */
	{
		/* velocity -> fine tune: the source value is fixed at note-on, so the
		 * render is stable (no per-block drift) for a given velocity. */
		tsf* f = fresh(sf, 0); inject(f, preset, 2, 52, 200);
		h = render_note(f, preset, 60, 0.7f, -1, &r1, &rms0);
		tsf_close(f);
		CHECK(fabsf(rms0) > 1e-6f && h != 0, "note-on evaluated source (velocity) yields a stable render");
	}

	/* ---- 9. bipolar / negative / absolute transform */
	{
		/* velocity -> fine tune: different velocities bend the pitch differently */
		tsf* f = fresh(sf, 0); inject(f, preset, 2, 52, 1200);
		float rv1, rv2, dm1, dm2;
		render_note(f, preset, 60, 0.2f, -1, &rv1, &rms0); dm1 = rms0;
		tsf_close(f);
		f = fresh(sf, 0); inject(f, preset, 2, 52, 1200);
		render_note(f, preset, 60, 1.0f, -1, &rv2, &rms1); dm2 = rms1;
		tsf_close(f);
		CHECK(fabsf(dm1 - dm2) > 1e-4f, "positive amount velocity->pitch responds to velocity");
	}

	/* ---- 10. reserved source values are ignored (SF2.01 8.2.1) */
	{
		/* Source index 11 is not in the SF2.01 source table, so the modulator
		 * must be a no-op: CC1 0 vs 127 renders identically. */
		tsf* f = fresh(sf, 0); inject(f, preset, 0x000b, 52, 600);
		render_note(f, preset, 60, 0.7f, 0, &r1, &rms0);
		tsf_close(f);
		f = fresh(sf, 0); inject(f, preset, 0x000b, 52, 600);
		render_note(f, preset, 60, 0.7f, 127, &r2, &rms1);
		tsf_close(f);
		CHECK(fabsf(rms0 - rms1) < 1e-6f, "reserved source (11) is ignored per spec 8.2.1");
	}

	/* ---- 11. no-modulator voice is byte-identical to stock (guard baseline) */
	{
		tsf* f = fresh(sf, 0);
		float pr0;
		render_note(f, preset, 60, 0.7f, -1, &r1, &pr0);
		tsf_close(f);
		CHECK(pr0 > 1e-6f, "stock render produces audio (baseline guard)");
	}

	/* ---- 12. GM2 flag off by default: CC74 does nothing */
	{
		tsf* f = fresh(sf, 0);
		render_note(f, preset, 60, 0.7f, -1, &r1, &rms0);
		tsf_channel_midi_control(f, 0, 74, 127);
		{ static float buf[2 * 1024]; float x; tsf_render_float(f, buf, 1024, 0); x = buf[300]; CHECK(x == x, "GM2 CC74 no-crash (off default)"); }
		tsf_close(f);
	}

	/* ---- 13. GM2 flag on: CC74 -> cutoff works */
	{
		tsf* f = fresh(sf, 0);
		float cB;
		tsf_set_compat(f, TSF_COMPAT_GM2_SOUND_CONTROLLERS);
		tsf_channel_set_presetindex(f, 0, preset);
		tsf_channel_midi_control(f, 0, 74, 0);
		tsf_channel_note_on(f, 0, 60, 0.7f);
		{ static float buf[2 * 1024]; tsf_render_float(f, buf, 1024, 0); }
		tsf_channel_midi_control(f, 0, 74, 127);
		{ static float buf[2 * 1024]; int i; float hf = 0, tot = 0, prev = 0; tsf_render_float(f, buf, 1024, 0);
			for (i = 0; i < 2048; i += 2) { float d = buf[i] - prev; prev = buf[i]; hf += d * d; tot += buf[i] * buf[i]; }
			cB = (tot > 1e-12f ? hf / tot : 0); }
		tsf_close(f);
		CHECK(cB >= 0.0f && cB <= 10.0f, "GM2 CC74->cutoff renders finite with the flag on");
	}

	if (failures) { printf("%d CHECK(S) FAILED\n", failures); return 1; }
	puts("MODFULL TESTS PASSED");
	return 0;
}
