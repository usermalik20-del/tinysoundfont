/* E3 regression tests: GM power-on reset and CC121 (ALL_PARAMS_CHANGE)
 * that follow the KANTA reset contract.
 *
 * Covers:
 *  - CC121 resets performance sources (pitch bend, channel+poly pressure,
 *    CC1, CC11->127, CC64-69/pedals, RPN/NRPN) and KEEPS instrument setup
 *    (program, bank, CC7, CC10, CC91-95, pitch-bend range, tuning, key shift).
 *  - tsf_reset_channels resets every existing channel in place to GM power-on
 *    defaults (program 0, bank 0, CC7=100, CC10=64, CC11=127, CC91=0, CC93=0,
 *    range 2, tuning 0, key shift 0, drum flag only on channel 10).
 *  - tsf_reset keeps its full-synth meaning (frees the channel array).
 */
#include <assert.h>
#include <stdio.h>
#include <math.h>
#define TSF_IMPLEMENTATION
#include "../tsf.h"

static int g_fail = 0;
#define CHECK(cond, msg) do { \
	if (cond) printf("ok: %s\n", msg); \
	else { printf("FAIL: %s\n", msg); g_fail++; } \
} while (0)

static float gm_default_volume(void)
{
	/* The GM power-on gain this engine produces for CC7=100 / CC11=127 through
	 * the E8 SF2/FluidSynth curve: each CC contributes min(96, -40*log10(cc/127))
	 * dB and the two terms add. (CC11=127 -> full -> 0 dB.) */
	double vol = (100 << 7) / 16383.0;
	double expr = 16383.0 / 16383.0;
	double a = -40.0 * log10(vol); if (a < 0.0) a = 0.0; else if (a > 96.0) a = 96.0;
	double b = -40.0 * log10(expr); if (b < 0.0) b = 0.0; else if (b > 96.0) b = 96.0;
	return tsf_decibelsToGain(-(float)(a + b));
}

/* Prove CC121 keeps CC7 and tuning (E3 "prove it first"). */
static void cc121_keeps_setup(tsf* f)
{
	tsf_reset_channels(f);
	assert(tsf_channel_set_presetnumber(f, 0, 40, 0)); /* program 40 (kept) */
	tsf_channel_set_bank(f, 0, 3);              /* bank 3 (kept) */
	tsf_channel_midi_control(f, 0, 7, 64);      /* CC7 = 64 (kept) */
	tsf_channel_midi_control(f, 0, 10, 20);     /* CC10 = 20 (kept) */
	tsf_channel_midi_control(f, 0, 91, 90);     /* CC91 = 90 (kept) */
	tsf_channel_set_tuning(f, 0, 3.0f);         /* fine tune +3 (kept) */
	tsf_channel_set_pitchrange(f, 0, 4.0f);     /* range 4 (kept) */
	tsf_channel_set_file_part_transpose(f, 0, 12); /* file part transpose +12 (kept) */
	tsf_channel_set_pitchwheel(f, 0, 12000);    /* pitch bend off-centre (reset) */
	tsf_channel_midi_control(f, 0, 1, 90);      /* CC1 = 90 (reset) */
	tsf_channel_set_sustain(f, 0, 1);           /* pedal on (reset) */

	float volBefore = tsf_channel_get_volume(f, 0);
	tsf_channel_midi_control(f, 0, 121, 0);     /* ALL_PARAMS_CHANGE */

	/* Kept values */
	CHECK(tsf_channel_get_volume(f, 0) > volBefore - 1e-3f,
		"CC121 keeps CC7 (volume unchanged)");
	CHECK(tsf_channel_get_tuning(f, 0) == 3.0f, "CC121 keeps fine tuning");
	CHECK(tsf_channel_get_pitchrange(f, 0) == 4.0f, "CC121 keeps pitch-bend range");
	CHECK(f->channels->channels[0].filePartTranspose == 12, "CC121 keeps the file part transpose");
	CHECK(tsf_channel_get_preset_number(f, 0) == 40, "CC121 keeps program");
	CHECK(tsf_channel_get_preset_bank(f, 0) == 3, "CC121 keeps bank");
	CHECK(tsf_channel_get_reverb(f, 0) > 0.7f, "CC121 keeps CC91 reverb send");
	CHECK(tsf_channel_get_pitchwheel(f, 0) == 8192, "CC121 recentres pitch bend");
	/* Reset values */
	CHECK(f->channels->channels[0].cc[1] == 0, "CC121 resets CC1");
	CHECK(f->channels->channels[0].midiExpression == 16383, "CC121 sets CC11 to 127");
	CHECK(f->channels->channels[0].sustain == 0, "CC121 releases sustain pedal");
	CHECK(f->channels->channels[0].chanPressure == 0, "CC121 resets channel pressure");
	CHECK(f->channels->channels[0].nrpnActive == 0, "CC121 nulls RPN/NRPN selection");
}

/* Prove CC121 releases a pedal-held note (CC64-69 reset). */
static void cc121_releases_pedal_notes(tsf* f)
{
	tsf_reset_channels(f);
	tsf_channel_set_presetnumber(f, 0, 0, 0);
	tsf_channel_set_sustain(f, 0, 1);
	assert(tsf_channel_note_on(f, 0, 60, 0.8f));
	tsf_channel_note_off(f, 0, 60);   /* held by sustain */
	CHECK(tsf_active_voice_count(f) == 1, "note held by sustain stays ringing");
	tsf_channel_midi_control(f, 0, 121, 0);
	/* sustain released -> held note ends with its release phase */
	int gone = 0;
	for (int i = 0; i < f->voiceNum; i++)
		if (f->voices[i].playingPreset != -1 && f->voices[i].playingKey == 60)
		{ if (f->voices[i].ampenv.segment >= TSF_SEGMENT_RELEASE) gone = 1; }
	CHECK(gone, "CC121 releases the sustain-held note");
}

/* Prove reset_channels gives GM power-on to every existing channel. */
static void reset_channels_power_on(tsf* f)
{
	int expectVol = 0;
	/* dirty several channels in different ways */
	tsf_channel_set_presetnumber(f, 0, 7, 0);
	tsf_channel_set_bank(f, 0, 9);
	tsf_channel_set_volume(f, 0, 0.2f);
	tsf_channel_set_tuning(f, 0, 5.0f);
	tsf_channel_set_file_part_transpose(f, 0, 30);
	tsf_channel_set_reverb(f, 0, 0.9f);
	tsf_channel_set_chorus(f, 0, 0.9f);
	tsf_channel_set_pitchrange(f, 0, 3.0f);
	tsf_channel_set_drum(f, 0, 1);
	tsf_channel_set_presetnumber(f, 9, 2, 0);
	tsf_channel_set_volume(f, 9, 0.9f);

	tsf_reset_channels(f);

	struct tsf_channel* c0 = &f->channels->channels[0];
	struct tsf_channel* c9 = &f->channels->channels[9];
	float defVol = gm_default_volume();

	if (tsf_get_presetindex(f, 0, 0) == -1)
		CHECK(c0->presetIndex < (unsigned short)f->presetNum,
			"reset_channels: keeps a valid preset when program 0 is absent");
	else
		CHECK(c0->presetIndex == (unsigned short)tsf_get_presetindex(f, 0, 0),
			"reset_channels: program -> 0");
	CHECK(c0->bank == 0, "reset_channels: bank -> 0");
	CHECK(fabsf(tsf_channel_get_volume(f, 0) - defVol) < 1e-3f, "reset_channels: CC7 -> 100");
	CHECK(c0->midiPan == (64 << 7), "reset_channels: CC10 -> 64");
	CHECK(c0->midiExpression == 16383, "reset_channels: CC11 -> 127");
	CHECK(tsf_channel_get_reverb(f, 0) == 0.0f, "reset_channels: CC91 -> 0");
	CHECK(tsf_channel_get_chorus(f, 0) == 0.0f, "reset_channels: CC93 -> 0");
	CHECK(tsf_channel_get_pitchrange(f, 0) == 2.0f, "reset_channels: range -> 2");
	CHECK(tsf_channel_get_tuning(f, 0) == 0.0f, "reset_channels: tuning -> 0");
	CHECK(c0->filePartTranspose == 0, "reset_channels: file part transpose -> 0");
	CHECK(c0->drumFlag == 0, "reset_channels: drum flag cleared on ch 0");
	CHECK(c9->drumFlag == 1, "reset_channels: drum flag set on ch 10 only");
	CHECK(tsf_channel_is_drum(f, 9) == 1, "is_drum(9) is 1 after reset");
	CHECK(tsf_channel_is_drum(f, 0) == 0, "is_drum(0) is 0 after reset");
	expectVol = (int)(defVol * 1000.0f);
	(void)expectVol;
}

/* Prove a fresh channel matches a reset channel (power-on is the steady state). */
static void fresh_equals_reset(tsf* f)
{
	tsf_reset(f);            /* free channels; next use re-creates them */
	tsf_channel_set_presetnumber(f, 4, 0, 0);   /* create channel 4 */
	struct tsf_channel* fresh = &f->channels->channels[4];
	float freshVol = tsf_channel_get_volume(f, 4);

	tsf_reset_channels(f);
	struct tsf_channel* reset = &f->channels->channels[4];
	float resetVol = tsf_channel_get_volume(f, 4);

	CHECK(fabsf(freshVol - resetVol) < 1e-4f, "fresh channel == reset channel volume");
	CHECK(fresh->drumFlag == 0 && reset->drumFlag == 0, "drum flag agrees fresh vs reset (ch 4)");
	CHECK(fabsf(freshVol - gm_default_volume()) < 1e-3f, "fresh channel is at GM power-on CC7=100");
}

/* Prove tsf_reset keeps its current meaning (frees the channel array). */
static void tsf_reset_still_frees(tsf* f)
{
	tsf_channel_set_presetnumber(f, 0, 0, 0);
	assert(f->channels != NULL);
	tsf_reset(f);
	CHECK(f->channels == NULL, "tsf_reset still frees the channel array");
}

int main(int argc, char** argv)
{
	tsf* f = tsf_load_filename(argv[1]);
	if (!f) { puts("load failed"); return 1; }
	tsf_set_output(f, TSF_STEREO_INTERLEAVED, 44100, 0.0f);
	tsf_set_max_voices(f, 32);

	reset_channels_power_on(f);
	cc121_keeps_setup(f);
	cc121_releases_pedal_notes(f);
	fresh_equals_reset(f);
	tsf_reset_still_frees(f);

	tsf_close(f);
	if (g_fail) { printf("%d CHECK(S) FAILED\n", g_fail); return 1; }
	printf("RESETS TESTS PASSED\n");
	return 0;
}
