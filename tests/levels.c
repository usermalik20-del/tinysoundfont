/* E8 regression tests: SF2 / FluidSynth level curves.
 *
 * Default (no compat flags) — the SF2 / FluidSynth perceptual curves:
 *   - velocity attenuation  = min(96, -40*log10(vel))
 *   - CC7 and CC11 each contribute min(96, -40*log10(cc/127)) dB and ADD
 *   - the initial-attenuation generator is scaled by 0.4 (EMU)
 *
 * tsf_set_compat(f, TSF_COMPAT_CLASSIC_CURVES) restores the pre-E8 curves
 * (linear velocity via 20*log10(1/vel), cubed CC7*CC11, unscaled attenuation).
 *
 * All checks read the voice's noteGainDB / the channel gainDB directly (no
 * audio render, so no stereo-buffer sizing involved). The curves are pinned at
 * clean anchors: CC7 (or vel) = half gives a 40*log10(2) = 12.04 dB term on
 * the new curve vs 20*log10(0.5^3) = 18.06 dB (classic) and 20*log10(2) =
 * 6.02 dB (classic velocity), so each anchor distinguishes the two curves.
 *
 * CC7/CC11 are 14-bit: the engine stores vol = cc7<<7 (low 7 bits stay 0) and
 * expr = (cc11<<7)|127 (low 7 bits start at 127), so cc=127 is full scale but
 * the other values are ~cc/127, not cc/128. The anchors below use cc=64 (exactly
 * half) and relative differences, so the low bits never matter.
 */
#define TSF_IMPLEMENTATION
#include "tsf.h"
#include <stdio.h>
#include <math.h>

static int checks = 0, g_fail = 0;
#define CHECK(cond, msg) do { \
	checks++; \
	if (cond) printf("ok: %s\n", msg); \
	else { printf("FAIL: %s\n", msg); g_fail++; } \
} while (0)

static void note_off_all(tsf* f) { tsf_note_off_all(f); }

/* channel gainDB after setting CC7 and CC11. */
static float cc_db(tsf* f, int cc7, int cc11)
{
	tsf_channel_midi_control(f, 0, 7, cc7);
	tsf_channel_midi_control(f, 0, 11, cc11);
	return f->channels->channels[0].gainDB;
}

/* noteGainDB of a fresh active note on ch0 at the given velocity (0..1). */
static float note_gain_db(tsf* f, float vel)
{
	note_off_all(f);
	tsf_channel_note_on(f, 0, 60, vel);
	float g = -9999.0f;
	for (int i = 0; i < f->voiceNum; i++)
		if (f->voices[i].playingChannel == 0 && f->voices[i].playingPreset >= 0
		    && f->voices[i].ampenv.segment < TSF_SEGMENT_RELEASE)
		{ g = f->voices[i].noteGainDB; break; }
	note_off_all(f);
	return g;
}

/* the velocity term alone: diff of two velocities at the same channel gain,
 * so globalGain, initial attenuation and the CC7/CC11 gain all cancel. */
static float vel_term(tsf* f, float hi, float lo)
{
	return note_gain_db(f, hi) - note_gain_db(f, lo);
}

/* the initial-attenuation term alone: noteGainDB at vel=1 minus the channel
 * gain and global gain. Equals -attenuation*scale (vel=1 -> velAtt 0, user gain 1). */
static float att_term(tsf* f, float* outAtt)
{
	tsf_channel_midi_control(f, 0, 7, 127);
	tsf_channel_midi_control(f, 0, 11, 127);
	note_off_all(f);
	tsf_channel_note_on(f, 0, 60, 1.0f);
	float g = -9999.0f, att = 0.0f;
	for (int i = 0; i < f->voiceNum; i++)
		if (f->voices[i].playingChannel == 0 && f->voices[i].playingPreset >= 0
		    && f->voices[i].ampenv.segment < TSF_SEGMENT_RELEASE)
		{ g = f->voices[i].noteGainDB; att = f->voices[i].region->attenuation; break; }
	note_off_all(f);
	*outAtt = att;
	return g - f->channels->channels[0].gainDB - f->globalGainDB;
}

static int within(float a, float b, float tol) { return fabsf(a - b) <= tol; }

int main(int argc, char** argv)
{
	if (argc < 2) { printf("usage: %s <font>\n", argv[0]); return 2; }
	tsf* f = tsf_load_filename(argv[1]);
	if (!f) { printf("could not load %s\n", argv[1]); return 1; }
	tsf_set_max_voices(f, 32);
	int p = tsf_get_presetindex(f, 0, 24);
	if (p < 0) { printf("font has no bank0/program24 preset\n"); return 1; }
	tsf_channel_set_presetindex(f, 0, p);

	/* ---- default (SF2 / FluidSynth) curves ---- */
	CHECK((f->compatFlags & TSF_COMPAT_CLASSIC_CURVES) == 0, "default is the new curve");

	/* CC7 = half -> one 40*log10(2) = 12.04 dB term (CC11 full). The classic
	 * cubed curve would give 18.06 here, so this pins the log-40 shape. */
	{
		float g = cc_db(f, 64, 127);
		CHECK(within(g, -12.04f, 0.03f), "CC7=half -> 12.04 dB (log-40, not cubed)");
	}
	/* Velocity = half -> 40*log10(2) = 12.04 dB. Classic would be 6.02. */
	{
		float d = vel_term(f, 1.0f, 0.5f);
		CHECK(within(d, 12.04f, 0.03f), "velocity half -> 12.04 dB (log-40, not linear)");
	}
	/* CC7 and CC11 terms are independent (additive): the value with both at
	 * half equals the sum of the two single-term contributions. */
	{
		float a = cc_db(f, 64, 127);   /* CC7 term only */
		float b = cc_db(f, 127, 64);   /* CC11 term only */
		float d = cc_db(f, 127, 127);  /* neither */
		float c = cc_db(f, 64, 64);    /* both */
		CHECK(within(c, a + b - d, 0.03f), "CC7 and CC11 terms add (no cross term)");
		CHECK(c < a && c < b, "both-at-half is quieter than either alone");
	}
	/* Initial attenuation scaled by 0.4 (EMU). */
	{
		float att = 0.0f;
		float t = att_term(f, &att);
		CHECK(att > 0.0f, "font preset has non-zero initial attenuation");
		CHECK(within(t, -0.4f * att, 0.01f), "initial attenuation scaled by 0.4 (new)");
	}

	/* GS part level (40 1x 19) is routed to CC7: value 100 == CC7 100 gain. */
	{
		float want = cc_db(f, 100, 127);
		unsigned char m[9] = {0};
		int sum = 0x42 + 0x12 + 0x40 + 0x11 + 0x19 + 100;
		m[0]=0x41; m[1]=0x00; m[2]=0x42; m[3]=0x12; m[4]=0x40; m[5]=0x11; m[6]=0x19; m[7]=100;
		m[8] = (unsigned char)((0x80 - (sum & 0x7F)) & 0x7F);
		CHECK(tsf_sysex(f, m, 9) == 1, "GS part-level 100 handled");
		CHECK(within(f->channels->channels[0].gainDB, want, 0.01f), "GS part level 100 == CC7 100 gain");
		cc_db(f, 127, 127); /* restore */
	}

	/* ---- TSF_COMPAT_CLASSIC_CURVES restores the pre-E8 curves ---- */
	CHECK(tsf_set_compat(f, TSF_COMPAT_CLASSIC_CURVES) == 1, "tsf_set_compat classic");
	CHECK((f->compatFlags & TSF_COMPAT_CLASSIC_CURVES) != 0, "classic flag set");

	/* Classic CC7 = half -> 20*log10(0.5^3) = 18.06 dB (cubed). */
	{
		float g = cc_db(f, 64, 127);
		CHECK(within(g, -18.06f, 0.05f), "classic CC7=half -> 18.06 dB (cubed)");
	}
	/* Classic velocity = half -> 20*log10(2) = 6.02 dB (linear). */
	{
		float d = vel_term(f, 1.0f, 0.5f);
		CHECK(within(d, 6.02f, 0.05f), "classic velocity half -> 6.02 dB (linear)");
	}
	/* Classic initial attenuation is unscaled (x1.0). */
	{
		float att = 0.0f;
		float t = att_term(f, &att);
		CHECK(within(t, -1.0f * att, 0.01f), "initial attenuation unscaled (classic)");
	}

	/* Switching back to default restores the new curve. */
	CHECK(tsf_set_compat(f, 0) == 1, "tsf_set_compat back to default");
	{
		float g = cc_db(f, 64, 127);
		CHECK(within(g, -12.04f, 0.03f), "back to new curve: CC7=half -> 12.04 dB");
	}

	tsf_close(f);
	if (g_fail) printf("LEVELS TESTS FAILED (%d of %d)\n", g_fail, checks);
	else printf("LEVELS TESTS PASSED (%d checks)\n", checks);
	return g_fail ? 1 : 0;
}
