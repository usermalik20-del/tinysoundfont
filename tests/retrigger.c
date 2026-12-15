/* E9 regression tests: same-note retrigger and weighted voice stealing.
 *
 * Same-note retrigger: a note-on for a key that is already sounding on the SAME
 * channel releases the old voice(s) instead of killing them, and drops any
 * voice of that key that was already in its release, so repeating a key never
 * stacks voices (at most one live and one releasing voice per key/channel, per
 * region of a layered preset).
 *
 * Voice stealing: when every voice is busy and a maximum voice count was set
 * (tsf_set_max_voices), the engine scores every sounding voice and kills the
 * LOWEST score (see tsf_voice_overflow_score in tsf.h). The default weights are
 * the ones FluidSynth documents for synth.overflow.*:
 *   percussion +4000, released -2000, sustained -1000, age 1000, volume 500,
 *   important +5000.
 * Percussion means "the channel's drum flag" (E5), never "channel == 9".
 *
 * All checks read engine state through the public API, the voice-count
 * accessors and the voice array (the same way levels.c / steal.c do), so no
 * audio buffer sizing is involved except the render-visible tail check, which
 * uses a 256-frame buffer of 256*2 floats (TSF_STEREO_INTERLEAVED).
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

static float buf[2 * 256];

/* voices of one channel/key: releasing < 0 = all, 0 = sounding, 1 = in release */
static int key_voices(tsf* f, int channel, int key, int releasing)
{
	int i, n = 0;
	for (i = 0; i < f->voiceNum; i++)
	{
		struct tsf_voice* v = &f->voices[i];
		if (v->playingPreset == -1 || v->playingChannel != channel || v->playingKey != key) continue;
		if (releasing < 0) n++;
		else if (releasing) { if (v->ampenv.segment >= TSF_SEGMENT_RELEASE) n++; }
		else if (v->ampenv.segment < TSF_SEGMENT_RELEASE) n++;
	}
	return n;
}

static void render_frames(tsf* f, int frames)
{
	while (frames > 0)
	{
		int n = (frames > 256 ? 256 : frames);
		tsf_render_float(f, buf, n, 0);
		frames -= n;
	}
}

static float render_energy(tsf* f, int frames)
{
	float e = 0.0f;
	while (frames > 0)
	{
		int n = (frames > 256 ? 256 : frames), i;
		tsf_render_float(f, buf, n, 0);
		for (i = 0; i < n * 2; i++) e += buf[i] * buf[i];
		frames -= n;
	}
	return e;
}

/* a fresh engine on channel 0 with the piano preset from the test font */
static tsf* engine(const char* path, int* preset)
{
	tsf* f = tsf_load_filename(path);
	if (!f) return TSF_NULL;
	tsf_set_output(f, TSF_STEREO_INTERLEAVED, 44100, 0);
	*preset = tsf_get_presetindex(f, 0, 2); /* Piano: one region per key range */
	if (*preset < 0) *preset = 0;
	tsf_channel_set_presetindex(f, 0, *preset);
	return f;
}

int main(int argc, char** argv)
{
	int p = 0;

	if (argc < 2) { printf("usage: %s <font>\n", argv[0]); return 2; }
	{
		tsf* probe = tsf_load_filename(argv[1]);
		if (!probe) { printf("could not load %s\n", argv[1]); return 1; }
		tsf_close(probe);
	}

	/* ---- same-note retrigger: 16 note-ons on one key with sustain on ---- */
	{
		tsf* f = engine(argv[1], &p);
		int i;
		float e;
		tsf_channel_set_sustain(f, 0, 1); /* CC64 = 127: nothing is released by note-off */
		for (i = 0; i < 16; i++) tsf_channel_note_on(f, 0, 60, 0.8f);
		CHECK(tsf_get_voice_count(f) == 2, "16 same-key note-ons leave 2 voices (1 live + 1 releasing)");
		CHECK(key_voices(f, 0, 60, 0) == 1, "exactly one live voice for the retriggered key");
		CHECK(key_voices(f, 0, 60, 1) == 1, "the previous voice was RELEASED, not killed");
		CHECK(tsf_get_voice_count(f) == tsf_active_voice_count(f), "tsf_get_voice_count == tsf_active_voice_count");
		e = render_energy(f, 512);
		CHECK(e > 0.0f, "the retriggered note renders audio");
		tsf_close(f);
	}

	/* ---- a different key is not touched by the retrigger rule ---- */
	{
		tsf* f = engine(argv[1], &p);
		tsf_channel_note_on(f, 0, 60, 0.8f);
		tsf_channel_note_on(f, 0, 64, 0.8f);
		tsf_channel_note_on(f, 0, 60, 0.8f);
		CHECK(key_voices(f, 0, 64, 0) == 1, "another key on the same channel stays sounding");
		CHECK(tsf_get_voice_count(f) == 3, "two keys + one released duplicate = 3 voices");
		tsf_close(f);
	}

	/* ---- the documented FluidSynth synth.overflow.* defaults ---- */
	{
		tsf* f = engine(argv[1], &p);
		tsf_overflow_weights w;
		tsf_get_overflow_weights(f, &w);
		CHECK(w.percussion == 4000.0f, "default overflow.percussion = +4000");
		CHECK(w.released == -2000.0f, "default overflow.released = -2000");
		CHECK(w.sustained == -1000.0f, "default overflow.sustained = -1000");
		CHECK(w.age == 1000.0f, "default overflow.age = 1000");
		CHECK(w.volume == 500.0f, "default overflow.volume = 500");
		CHECK(w.important == 5000.0f, "default overflow.important = +5000");
		w.important = 0.0f;
		tsf_set_overflow_weights(f, &w);
		tsf_get_overflow_weights(f, &w);
		CHECK(w.important == 0.0f && w.percussion == 4000.0f, "tsf_set_overflow_weights round-trips");
		tsf_set_overflow_weights(f, TSF_NULL);
		tsf_get_overflow_weights(f, &w);
		CHECK(w.important == 5000.0f, "tsf_set_overflow_weights(f, TSF_NULL) restores the defaults");
		tsf_close(f);
	}

	/* ---- an important-channel melody survives a dense chord (8 voices) ---- */
	{
		tsf* f = engine(argv[1], &p);
		int i;
		CHECK(tsf_set_max_voices(f, 8) == 1, "max voices 8");
		tsf_channel_set_presetindex(f, 1, p);
		CHECK(tsf_channel_set_important(f, 0, 1) == 1, "channel 0 marked important");
		CHECK(tsf_channel_is_important(f, 0) == 1, "channel 0 reads back as important");
		CHECK(tsf_channel_is_important(f, 1) == 0, "channel 1 is not important");
		tsf_channel_note_on(f, 0, 72, 1.0f); /* held melody */
		render_frames(f, 256);
		for (i = 0; i < 12; i++) tsf_channel_note_on(f, 1, 40 + i, 1.0f);
		CHECK(key_voices(f, 0, 72, -1) >= 1, "the melody voice on the important channel survived the 12-note chord");
		CHECK(tsf_get_voice_count(f) <= 8, "the voice limit is still respected");
		CHECK(key_voices(f, 1, 51, -1) >= 1, "the note that caused the overflow got its voice (not dropped)");
		tsf_close(f);
	}

	/* ---- percussion is detected from the channel drum flag, not channel 9 ---- */
	{
		tsf* f = engine(argv[1], &p);
		tsf_set_max_voices(f, 3);
		tsf_channel_set_presetindex(f, 1, p);
		CHECK(tsf_channel_is_drum(f, 9) == 1, "channel 10 (index 9) is a drum channel");
		CHECK(tsf_channel_is_drum(f, 0) == 0, "channel 1 (index 0) is not a drum channel by default");
		CHECK(tsf_channel_set_drum(f, 0, 1) == 1, "channel 0 marked as a drum channel");
		tsf_channel_note_on(f, 0, 60, 1.0f); /* percussion voice, and the oldest one */
		render_frames(f, 512);
		tsf_channel_note_on(f, 1, 64, 1.0f);
		tsf_channel_note_on(f, 1, 65, 1.0f);
		tsf_channel_note_on(f, 1, 66, 1.0f); /* overflow */
		CHECK(key_voices(f, 0, 60, -1) >= 1, "the percussion voice on the drum-flagged channel 0 outlived the overflow");
		CHECK(tsf_get_voice_count(f) <= 3, "the voice limit is still respected");
		tsf_close(f);
	}

	/* ---- a released voice is stolen before a sounding one ---- */
	{
		tsf* f = engine(argv[1], &p);
		tsf_set_max_voices(f, 3);
		tsf_channel_note_on(f, 0, 60, 1.0f);
		tsf_channel_note_on(f, 0, 62, 1.0f);
		tsf_channel_note_on(f, 0, 64, 1.0f);
		tsf_channel_note_off(f, 0, 60); /* released (not sustained) */
		CHECK(key_voices(f, 0, 60, 1) == 1, "the released key is in its release phase");
		render_frames(f, 64);
		tsf_channel_note_on(f, 0, 67, 1.0f); /* overflow */
		CHECK(key_voices(f, 0, 60, -1) == 0, "the released voice was the one stolen");
		CHECK(key_voices(f, 0, 62, 0) == 1 && key_voices(f, 0, 64, 0) == 1, "the held voices were left alone");
		CHECK(key_voices(f, 0, 67, 0) == 1, "the new note got a voice");
		tsf_close(f);
	}

	/* ---- a sustain-pedal-held voice scores lower than a held one ---- */
	{
		tsf* f = engine(argv[1], &p);
		tsf_set_max_voices(f, 3);
		tsf_channel_set_sustain(f, 0, 1);
		tsf_channel_note_on(f, 0, 60, 1.0f);
		tsf_channel_note_on(f, 0, 62, 1.0f);
		tsf_channel_note_on(f, 0, 64, 1.0f);
		tsf_channel_note_off(f, 0, 62); /* kept alive by the pedal */
		render_frames(f, 64);
		tsf_channel_note_on(f, 0, 67, 1.0f); /* overflow */
		CHECK(key_voices(f, 0, 62, -1) == 0, "the sustain-held voice was the one stolen");
		CHECK(key_voices(f, 0, 60, 0) == 1 && key_voices(f, 0, 64, 0) == 1, "the non-sustained voices were left alone");
		tsf_close(f);
	}

	/* ---- the important-channel bonus is what protects the melody ---- */
	{
		tsf* f = engine(argv[1], &p);
		tsf_overflow_weights w;
		int i;
		tsf_set_max_voices(f, 4);
		tsf_channel_set_presetindex(f, 1, p);
		tsf_channel_set_important(f, 0, 1);
		tsf_channel_note_on(f, 0, 72, 1.0f);
		render_frames(f, 2 * 44100); /* two seconds: the melody is now clearly the oldest voice */
		tsf_channel_note_on(f, 1, 60, 1.0f);
		tsf_channel_note_on(f, 1, 62, 1.0f);
		tsf_channel_note_on(f, 1, 64, 1.0f);
		tsf_channel_note_on(f, 1, 65, 1.0f); /* overflow */
		CHECK(key_voices(f, 0, 72, -1) >= 1, "with the default +5000 the old melody voice survives the overflow");
		tsf_get_overflow_weights(f, &w);
		w.important = 0.0f;
		tsf_set_overflow_weights(f, &w);
		for (i = 0; i < 1; i++) tsf_channel_note_on(f, 1, 66 + i, 1.0f); /* overflow again */
		CHECK(key_voices(f, 0, 72, -1) == 0, "with overflow.important = 0 the oldest voice (the melody) is stolen instead");
		CHECK(tsf_get_voice_count(f) <= 4, "the voice limit is still respected");
		tsf_close(f);
	}

	/* ---- the important flag, like the E4 layers, survives a channel reset ---- */
	{
		tsf* f = engine(argv[1], &p);
		tsf_channel_set_important(f, 0, 1);
		tsf_reset_channels(f);
		CHECK(tsf_channel_is_important(f, 0) == 1, "tsf_channel_set_important survives tsf_reset_channels");
		tsf_channel_set_important(f, 0, 0);
		CHECK(tsf_channel_is_important(f, 0) == 0, "tsf_channel_set_important(f, ch, 0) clears the flag");
		tsf_close(f);
	}

	/* ---- TSF_COMPAT_CLASSIC_VOICE_HANDLING restores the pre-E9 behaviour ---- */
	{
		tsf* f = engine(argv[1], &p);
		int i;
		CHECK(tsf_set_compat(f, TSF_COMPAT_CLASSIC_VOICE_HANDLING) == 1, "tsf_set_compat classic voice handling");
		tsf_channel_set_sustain(f, 0, 1);
		for (i = 0; i < 16; i++) tsf_channel_note_on(f, 0, 60, 0.8f);
		CHECK(tsf_get_voice_count(f) == 16, "compat: 16 same-key note-ons stack 16 voices (pre-E9 behaviour)");
		CHECK(tsf_set_compat(f, 0) == 1, "tsf_set_compat back to default");
		for (i = 0; i < 4; i++) tsf_channel_note_on(f, 0, 60, 0.8f);
		CHECK(tsf_get_voice_count(f) == 2, "after switching the default back on, the stack collapses to 2 voices");
		tsf_close(f);
	}

	if (g_fail) printf("RETRIGGER TESTS FAILED (%d of %d)\n", g_fail, checks);
	else printf("RETRIGGER TESTS PASSED (%d checks)\n", checks);
	return g_fail ? 1 : 0;
}
