/* E4 regression tests: app-owned transpose / tune / gain layers.
 *
 * Prove-it-first: the master transpose must survive CC121 (ALL_PARAMS_CHANGE),
 * RPN 2, and GM (tsf_reset_channels). The old per-channel tuning (RPN 2) is a
 * performance parameter that CC121 clears; the new master transpose is app state
 * and must NOT. Transpose applies to pitch only (never to the matching key), is
 * excluded for the drum channel, and a note whose transposed key lands outside
 * 0..127 is dropped (not clamped).
 *
 * Run:  tsf_transpose <font.sf2>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define TSF_IMPLEMENTATION
#include "tsf.h"

static int checks = 0, failures = 0;
/* Macro (not a function) so it does not collide with stb_vorbis's 1-arg CHECK
 * macro, which the SF3/Ogg CI lane force-includes via -include. Same shape as
 * the other test files. */
#define CHECK(cond, msg) do { \
	checks++; \
	if (cond) printf("ok: %s\n", msg); \
	else { failures++; printf("FAIL: %s\n", msg); } \
} while (0)

/* 256 frames. The default output mode is stereo interleaved, so one render
 * block is 256 frames x 2 channels = 512 floats; the buffer must be sized for
 * that layout (CI's ASan catches a too-small buffer even where valgrind does
 * not, because the overflow spills into the adjacent global's block). */
#define FRAMES 256
#define BUF (FRAMES * 2)

/* Stop everything and render until no voice remains (releases finish). */
static void clear(tsf* f)
{
	static float buf[BUF];
	tsf_note_off_all(f);
	for (int i = 0; i < 400 && tsf_active_voice_count(f) > 0; i++)
		tsf_render_float(f, buf, FRAMES, 0);
}

/* Pitch (cents) of a fresh note on a channel, after setting master transpose. */
static double note_pitch(tsf* f, int ch, int key, int transpose)
{
	clear(f);
	tsf_set_master_transpose(f, transpose);
	tsf_channel_note_on(f, ch, key, 0.8f);
	double cents = -9999.0;
	for (int i = 0; i < f->voiceNum; i++)
		if (f->voices[i].playingChannel == ch && f->voices[i].playingPreset >= 0)
			cents = f->voices[i].pitchInputTimecents;
	clear(f);
	return cents;
}

static void survive_resets(tsf* f)
{
	CHECK(tsf_set_master_transpose(f, 2), "set master transpose +2");
	tsf_channel_midi_control(f, 0, 121, 0); /* CC121 ALL_PARAMS_CHANGE */
	CHECK(f->masterTranspose == 2, "master transpose survives CC121");
	tsf_channel_set_tuning(f, 0, 3.0f);      /* RPN 2 fine tune (per-channel) */
	CHECK(f->masterTranspose == 2, "master transpose survives RPN 2 tuning");
	tsf_reset_channels(f);                    /* GM power-on reset */
	CHECK(f->masterTranspose == 2, "master transpose survives GM reset_channels");
	tsf_set_master_transpose(f, 99);
	CHECK(f->masterTranspose == 24, "master transpose clamps to +24");
	tsf_set_master_transpose(f, -99);
	CHECK(f->masterTranspose == -24, "master transpose clamps to -24");
	tsf_set_master_transpose(f, 0);
}

static void pitch_moves(tsf* f)
{
	double p0 = note_pitch(f, 0, 60, 0);
	double p2 = note_pitch(f, 0, 60, 2);
	double pm = note_pitch(f, 0, 60, -2);
	CHECK(p0 > 0.0, "note produces a pitch");
	CHECK((p2 - p0) > 150.0 && (p2 - p0) < 250.0, "transpose +2 raises pitch by ~200 cents");
	CHECK((p0 - pm) > 150.0 && (p0 - pm) < 250.0, "transpose -2 lowers pitch by ~200 cents");
}

static void drum_excluded(tsf* f)
{
	struct tsf_channel* c9 = &f->channels->channels[9];
	struct tsf_channel* c0 = &f->channels->channels[0];
	CHECK(c9->drumFlag == 1, "channel 9 is the drum channel by default");
	CHECK(c0->drumFlag == 0, "channel 0 is not a drum channel");
	double d0 = note_pitch(f, 9, 60, 0);
	double d2 = note_pitch(f, 9, 60, 2);
	CHECK(d0 == d2, "drum-channel note is not transposed");
}

static void drop_out_of_range(tsf* f)
{
	clear(f);
	tsf_set_master_transpose(f, 24);
	tsf_channel_note_on(f, 0, 120, 0.8f);
	CHECK(tsf_active_voice_count(f) == 0, "note whose transposed key > 127 is dropped");
	clear(f);
	tsf_set_master_transpose(f, -24);
	tsf_channel_note_on(f, 0, 0, 0.8f);
	CHECK(tsf_active_voice_count(f) == 0, "note whose transposed key < 0 is dropped");
	clear(f);
	tsf_set_master_transpose(f, 24);
	tsf_channel_note_on(f, 0, 60, 0.8f);
	CHECK(tsf_active_voice_count(f) == 1, "in-range transposed note still plays");
	clear(f);
	tsf_set_master_transpose(f, 0);
}

static void no_stuck_notes(tsf* f)
{
	clear(f);
	tsf_set_master_transpose(f, 3);
	tsf_channel_note_on(f, 0, 60, 0.8f);
	struct tsf_voice* v = NULL;
	for (int i = 0; i < f->voiceNum; i++)
		if (f->voices[i].playingChannel == 0 && f->voices[i].playingPreset >= 0) v = &f->voices[i];
	CHECK(v != NULL, "voice created with transpose active");
	if (v) CHECK(v->playingKey == 60, "matching key is the received key (60), not transposed");
	tsf_channel_note_off(f, 0, 60); /* original key must release the transposed voice */
	clear(f);
	CHECK(tsf_active_voice_count(f) == 0, "note-off on the original key releases the transposed voice");
	tsf_set_master_transpose(f, 0);
}

static void file_layers(tsf* f)
{
	double base = note_pitch(f, 0, 60, 0);
	tsf_set_file_master_transpose(f, 2);
	double fm = note_pitch(f, 0, 60, 0);
	CHECK(fm > base && (fm - base) > 150.0 && (fm - base) < 250.0, "file master transpose changes the pitch");
	tsf_set_file_master_transpose(f, 0);
	tsf_channel_set_file_part_transpose(f, 0, 2);
	double fp = note_pitch(f, 0, 60, 0);
	CHECK(fp > base && (fp - base) > 150.0 && (fp - base) < 250.0, "file part transpose changes the pitch");
	tsf_channel_set_file_part_transpose(f, 0, 0);
	tsf_set_file_master_transpose(f, 3);
	tsf_channel_midi_control(f, 0, 121, 0);
	CHECK(f->fileMasterTranspose == 3, "file master transpose survives CC121");
	tsf_set_file_master_transpose(f, 500);
	CHECK(f->fileMasterTranspose == 24, "file master transpose clamps to +24");
	tsf_set_file_master_transpose(f, 0);
}

static void master_tune_repitches(tsf* f)
{
	clear(f);
	tsf_channel_note_on(f, 0, 60, 0.8f);
	struct tsf_voice* v = NULL;
	for (int i = 0; i < f->voiceNum; i++)
		if (f->voices[i].playingChannel == 0 && f->voices[i].playingPreset >= 0) v = &f->voices[i];
	CHECK(v != NULL, "voice created for tune check");
	if (!v) { clear(f); return; }
	double before = v->pitchInputTimecents;
	tsf_set_master_tune(f, 50.0f); /* +50 cents, live */
	double after = v->pitchInputTimecents;
	CHECK(after > before && (after - before) > 40.0, "master tune re-pitches a held voice");
	tsf_set_master_tune(f, 0.0f);
	clear(f);
}

static float note_peak(tsf* f, int ch, int key)
{
	static float buf[BUF];
	clear(f);
	tsf_channel_note_on(f, ch, key, 0.8f);
	float peak = 0.0f;
	for (int i = 0; i < 64; i++)
	{
		tsf_render_float(f, buf, FRAMES, 0);
		for (int j = 0; j < BUF; j++) { float a = fabsf(buf[j]); if (a > peak) peak = a; }
	}
	clear(f);
	return peak;
}

static void user_gain(tsf* f)
{
	float full = note_peak(f, 0, 60);
	tsf_channel_set_user_gain(f, 0, 0.5f);
	float half = note_peak(f, 0, 60);
	tsf_channel_set_user_gain(f, 0, 1.0f);
	tsf_channel_set_user_gain(f, 0, 2.0f);
	float dbl = note_peak(f, 0, 60);
	tsf_channel_set_user_gain(f, 0, 1.0f);
	CHECK(full > 0.0f && half > 0.0f, "user gain produces audio");
	CHECK(half < full, "user gain 0.5 lowers the level vs 1.0");
	CHECK(dbl > half, "user gain 2.0 raises the level vs 0.5");
}

int main(int argc, char** argv)
{
	const char* sf2path = (argc > 1) ? argv[1] : "florestan-subset.sf2";
	tsf* f = tsf_load_filename(sf2path);
	if (!f) { printf("could not load %s\n", sf2path); return 1; }
	tsf_set_max_voices(f, 64);
	int p = tsf_get_presetindex(f, 0, 24);
	if (p < 0) { printf("font has no bank0/program24 preset\n"); return 1; }

	/* Force all 16 channels to exist so GM power-on (drum flag, defaults) applies
	 * to every one, then set a known melodic preset on the channels under test. */
	tsf_channel_midi_control(f, 15, 0, 0);
	tsf_reset_channels(f);
	tsf_channel_set_presetnumber(f, 0, 24, 0);
	tsf_channel_set_presetnumber(f, 9, 24, 0);

	survive_resets(f);
	pitch_moves(f);
	drum_excluded(f);
	drop_out_of_range(f);
	no_stuck_notes(f);
	file_layers(f);
	master_tune_repitches(f);
	user_gain(f);

	tsf_close(f);
	if (failures) printf("TRANSPOSE TESTS FAILED (%d of %d)\n", failures, checks);
	else printf("TRANSPOSE TESTS PASSED (%d checks)\n", checks);
	return failures ? 1 : 0;
}
