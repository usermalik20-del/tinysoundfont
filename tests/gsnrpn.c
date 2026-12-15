/* E12: GS NRPN and Tone Modify.
 *
 * Proves the engine implements GS Tone Modify (relative NRPNs on MSB 01,
 * absolute via GS DT1 40 1x 30-37) and the per-key Drum NRPNs (MSB
 * 18/1A/1C/1D/1E), including NRPN/RPN selection semantics, the 127/127
 * null, mutual exclusivity, reset, and correct note-on application.
 *
 * Every probe uses a FRESH tsf instance per render so reverb tails and
 * voice stacking never leak between cases. A/B probes compare a modified
 * instance against a stock one, so a no-op feature (wrong source, ignored
 * dest, dropped channel) leaves the two equal and the check fails.
 *
 * Channel layout: melodic probes use channel index 0 (GS part nibble 1);
 * drum probes use channel index 9 (drumFlag by default, GS part 0). */
#include <stdio.h>
#include <string.h>
#include <math.h>
#define TSF_IMPLEMENTATION
#include "tsf.h"

static int failures = 0;
#undef CHECK
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } else printf("ok: %s\n", msg); } while (0)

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

/* Build + send a GS DT1 part-parameter message with a correct checksum.
 * part = the x in "40 1x"; param = the low address byte (0x30-0x37 here).
 * (Copied from the passing tests/sysex.c helper.) */
static int dt1(tsf* f, int part, int param, const int* vals, int n)
{
	unsigned char m[32];
	int p = 0, sum = 0x42 + 0x12 + 0x40 + (0x10 | part) + param, i;
	m[p++] = 0x41; m[p++] = 0x00; m[p++] = 0x42; m[p++] = 0x12;
	m[p++] = 0x40; m[p++] = (unsigned char)(0x10 | part); m[p++] = (unsigned char)param;
	for (i = 0; i < n; i++) { m[p++] = (unsigned char)vals[i]; sum += vals[i]; }
	m[p++] = (unsigned char)((0x80 - (sum & 0x7F)) & 0x7F);
	return tsf_sysex(f, m, p);
}

/* Select an NRPN (CC99 MSB / CC98 LSB) then write its 7-bit value (CC6). */
static void nrpn(tsf* f, int ch, int msb, int lsb, int val)
{
	tsf_channel_midi_control(f, ch, 99, msb);
	tsf_channel_midi_control(f, ch, 98, lsb);
	tsf_channel_midi_control(f, ch, 6, val);
}

/* Single note-on on a fresh instance: RMS (+ optional L/R pan ratio). */
static float render_rms(tsf* f, int ch, int preset, int key, float vel, float* panOut)
{
	static float buf[2 * 1024];
	int blk, i; float eL = 0, eR = 0;
	tsf_channel_set_presetindex(f, ch, preset);
	tsf_channel_note_on(f, ch, key, vel);
	for (blk = 0; blk < 24; blk++)
	{
		tsf_render_float(f, buf, 1024, 0);
		if (blk >= 8)
		{
			for (i = 0; i < 2048; i += 2) eL += buf[i] * buf[i];
			for (i = 1; i < 2048; i += 2) eR += buf[i] * buf[i];
		}
	}
	if (panOut) *panOut = (eL + eR > 1e-12f ? eL / (eL + eR) : 0.5f);
	return sqrtf((eL + eR) / (1024.0f * 2.0f * 16.0f));
}

/* Single note-on on a fresh instance: spectral centroid (brighter = larger). */
static float render_centroid(tsf* f, int ch, int preset, int key, float vel)
{
	static float buf[2 * 1024];
	int blk, i; float hf = 0, tot = 0, prev = 0;
	tsf_channel_set_presetindex(f, ch, preset);
	tsf_channel_note_on(f, ch, key, vel);
	for (blk = 0; blk < 20; blk++)
	{
		tsf_render_float(f, buf, 1024, 0);
		for (i = 0; i < 2048; i += 2)
		{
			float d = buf[i] - prev; prev = buf[i];
			hf += d * d; tot += buf[i] * buf[i];
		}
	}
	return (tot > 1e-12f ? hf / tot : 0.0f);
}

/* Single note-on on a fresh instance: buffer hash (any sample diff flips it). */
static unsigned long long render_hash(tsf* f, int ch, int preset, int key, float vel)
{
	static float buf[2 * 1024];
	int blk;
	unsigned long long h = 1469598103934665603ULL;
	tsf_channel_set_presetindex(f, ch, preset);
	tsf_channel_note_on(f, ch, key, vel);
	for (blk = 0; blk < 24; blk++) tsf_render_float(f, buf, 1024, 0);
	{
		unsigned char* b = (unsigned char*)buf; size_t n = sizeof(buf);
		while (n--) { h ^= *b++; h *= 1099511628211ULL; }
	}
	return h;
}

int main(int argc, char** argv)
{
	const char* sf = (argc > 1 ? argv[1] : "examples/florestan-subset.sf2");
	int preset = 0;
	float r1, r2, rms0, rms1, pan0, pan1;
	float c0, c1;
	unsigned long long h0, h1;

	/* ---- 1. Tone Modify cutoff NRPN (relative) darkens the note ---- */
	{
		tsf* f = fresh(sf, 0);
		nrpn(f, 0, 0x01, 0x20, 0x00);            /* MSB 01, LSB 20, value 0x00: -64 -> clearly darker */
		c0 = render_centroid(f, 0, preset, 60, 0.7f);
		tsf_close(f);
		f = fresh(sf, 0);
		c1 = render_centroid(f, 0, preset, 60, 0.7f);
		tsf_close(f);
		CHECK(c0 < c1 * 0.9f, "Tone Modify cutoff NRPN (0x30) reduces the centroid");
	}

	/* ---- 2. Tone Modify relative round-trip returns to the stock hash ---- */
	{
		tsf* f = fresh(sf, 0);
		h0 = render_hash(f, 0, preset, 60, 0.7f);   /* stock */
		tsf_close(f);
		f = fresh(sf, 0);
		nrpn(f, 0, 0x01, 0x20, 0x44);                /* +4 */
		nrpn(f, 0, 0x01, 0x20, 0x3C);                /* -4 -> net 0 */
		h1 = render_hash(f, 0, preset, 60, 0.7f);
		tsf_close(f);
		CHECK(h0 == h1, "Tone Modify +4 then -4 returns to the stock hash");
	}

	/* ---- 3. NRPN null (127/127) makes subsequent data entry a no-op ---- */
	{
		tsf* f = fresh(sf, 0);
		nrpn(f, 0, 0x01, 0x20, 0x50);                /* cutoff +16 (bright) */
		tsf_channel_midi_control(f, 0, 99, 127);     /* null select */
		tsf_channel_midi_control(f, 0, 98, 127);
		tsf_channel_midi_control(f, 0, 6, 0x30);     /* must be ignored */
		h0 = render_hash(f, 0, preset, 60, 0.7f);
		tsf_close(f);
		f = fresh(sf, 0);
		nrpn(f, 0, 0x01, 0x20, 0x50);                /* same +16, no null */
		h1 = render_hash(f, 0, preset, 60, 0.7f);
		tsf_close(f);
		CHECK(h0 == h1, "NRPN null (127/127) makes the following data entry a no-op");
	}

	/* ---- 4. Selecting RPN clears the NRPN selection (mutual exclusivity) ---- */
	{
		tsf* f = fresh(sf, 0);
		tsf_channel_midi_control(f, 0, 99, 0x01);    /* select NRPN cutoff */
		tsf_channel_midi_control(f, 0, 98, 0x20);
		tsf_channel_midi_control(f, 0, 101, 0);      /* now select RPN 0 */
		tsf_channel_midi_control(f, 0, 100, 0);
		tsf_channel_midi_control(f, 0, 6, 0x50);     /* +16: must hit RPN, not cutoff */
		c0 = render_centroid(f, 0, preset, 60, 0.7f);
		tsf_close(f);
		f = fresh(sf, 0);
		c1 = render_centroid(f, 0, preset, 60, 0.7f);
		tsf_close(f);
		CHECK(fabsf(c0 - c1) < 1e-4f, "selecting RPN 0 clears the NRPN selection");
	}

	/* ---- 5. GS DT1 absolute Tone Modify (40 1x 32 = cutoff) ---- */
	{
		int vLow = 0x0E, vHigh = 0x72;
		tsf* f = fresh(sf, 0);
		tsf_set_bank_mode(f, TSF_BANK_GS);
		CHECK(dt1(f, 1, 0x32, &vLow, 1) == 1, "GS DT1 part-1 cutoff accepted");
		c0 = render_centroid(f, 0, preset, 60, 0.7f);   /* part 1 = idx 0 */
		tsf_close(f);
		f = fresh(sf, 0);
		tsf_set_bank_mode(f, TSF_BANK_GS);
		dt1(f, 1, 0x32, &vHigh, 1);
		c1 = render_centroid(f, 0, preset, 60, 0.7f);
		tsf_close(f);
		CHECK(c0 < c1 && fabsf(c0 - c1) > 1e-4f, "GS DT1 absolute cutoff 0x0E (dark) vs 0x72 (bright) renders different brightness");
	}

	/* ---- 6. Drum NRPN level lowers that key only (channel 9) ---- */
	{
		tsf* f = fresh(sf, 0);
		nrpn(f, 9, 0x1A, 36, 0x20);                  /* key 36 level -32 -> -6 dB */
		rms0 = render_rms(f, 9, preset, 36, 0.7f, &pan0);
		tsf_close(f);
		f = fresh(sf, 0);
		rms1 = render_rms(f, 9, preset, 36, 0.7f, &pan1);   /* stock */
		tsf_close(f);
		CHECK(rms0 < rms1 * 0.9f, "Drum NRPN level (0x1A) lowers that key");
	}

	/* ---- 7. Drum NRPN is stored per key: key 36 moved, key 37 untouched ---- */
	{
		tsf* f = fresh(sf, 0);
		nrpn(f, 9, 0x1A, 36, 0x20);                  /* key 36 low */
		rms0 = render_rms(f, 9, preset, 36, 0.7f, &pan0);   /* lowered */
		tsf_close(f);
		f = fresh(sf, 0);
		nrpn(f, 9, 0x1A, 36, 0x20);
		r1 = render_rms(f, 9, preset, 37, 0.7f, &pan0);     /* key 37, NRPN on 36 */
		tsf_close(f);
		f = fresh(sf, 0);
		rms1 = render_rms(f, 9, preset, 37, 0.7f, &pan1);   /* key 37 stock */
		tsf_close(f);
		f = fresh(sf, 0);
		r2 = render_rms(f, 9, preset, 36, 0.7f, &pan1);     /* key 36 stock */
		tsf_close(f);
		CHECK(rms0 < r2 * 0.9f, "key 36 is lowered by its own NRPN");
		CHECK(fabsf(r1 - rms1) < 1e-4f, "key 37 is unaffected by key 36's NRPN (per-key)");
	}

	/* ---- 8. Drum NRPN pitch shifts the note (channel 9, key 36) ---- */
	{
		tsf* f = fresh(sf, 0);
		nrpn(f, 9, 0x18, 36, 0x45);                  /* +5 semitones */
		c0 = render_centroid(f, 9, preset, 36, 0.7f);
		tsf_close(f);
		f = fresh(sf, 0);
		c1 = render_centroid(f, 9, preset, 36, 0.7f);
		tsf_close(f);
		CHECK(fabsf(c0 - c1) > 1e-4f, "Drum NRPN pitch (0x18) shifts the note");
	}

	/* ---- 9. Drum NRPN pan moves the L/R balance (channel 9, key 36) ---- */
	{
		tsf* f = fresh(sf, 0);
		nrpn(f, 9, 0x1C, 36, 0x20);                  /* -24 -> hard left */
		pan0 = 0; rms0 = render_rms(f, 9, preset, 36, 0.7f, &pan0);
		tsf_close(f);
		f = fresh(sf, 0);
		pan1 = 0; rms1 = render_rms(f, 9, preset, 36, 0.7f, &pan1);   /* centre 0.5 */
		tsf_close(f);
		CHECK(pan1 > 0.49f && pan1 < 0.51f, "stock drum note is centred");
		/* panning LEFT raises the L-fraction (eL/eTot) above 0.5 */
		CHECK(pan0 > 0.60f, "Drum NRPN pan (0x1C) 0x20 moves the note to the left");
	}

	/* ---- 10. Drum NRPN reverb send raises the wet level (channel 9) ---- */
	{
		tsf* f = fresh(sf, 1);
		nrpn(f, 9, 0x1D, 36, 0x70);                  /* +16 -> higher reverb send */
		rms0 = render_rms(f, 9, preset, 36, 0.7f, &pan0);
		tsf_close(f);
		f = fresh(sf, 1);
		rms1 = render_rms(f, 9, preset, 36, 0.7f, &pan1);   /* stock */
		tsf_close(f);
		CHECK(rms0 > rms1 * 1.05f, "Drum NRPN reverb send (0x1D) raises the wet level");
	}

	/* ---- 11. tsf_reset_channels clears Tone Modify state ---- */
	{
		tsf* f = fresh(sf, 0);
		nrpn(f, 0, 0x01, 0x20, 0x50);                /* cutoff +16 */
		tsf_reset_channels(f);
		c0 = render_centroid(f, 0, preset, 60, 0.7f);
		tsf_close(f);
		f = fresh(sf, 0);
		c1 = render_centroid(f, 0, preset, 60, 0.7f);
		tsf_close(f);
		CHECK(fabsf(c0 - c1) < 1e-4f, "tsf_reset_channels clears Tone Modify state");
	}

	if (failures) { printf("%d CHECK(S) FAILED\n", failures); return 1; }
	puts("GS NRPN TESTS PASSED");
	return 0;
}
