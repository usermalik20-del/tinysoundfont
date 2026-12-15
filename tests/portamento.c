/* E7 regression tests: portamento per MIDI.
 *
 * Prove-it-first: with CC65 = 127 and CC5 = 40 the second legato note must
 * glide (it did not before E7), and CC65 = 127 on its own must not produce an
 * absurd (16 s) time. CC84 (portamento control) makes the next note glide from
 * the key it names, once, whatever CC65 says - including the normal case where
 * nothing at all is sounding on that key: the glide then starts at the nominal
 * pitch of the named key. The deprecated tsf_channel_note_on_glissando forces a
 * glide from the previous note using the CC5/CC37 time, or 100 ms when that is
 * 0. The MIDI portamento flag (status 0xB8-0xBF) is no longer a glide trigger.
 *
 * Run:  tsf_portamento <font.sf2>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define TSF_IMPLEMENTATION
#include "../tsf.h"

static int checks = 0, failures = 0;
/* Macro (not a function) so it does not collide with stb_vorbis's 1-arg CHECK
 * macro, which the SF3/Ogg CI lane force-includes via -include. Same shape as
 * the other test files. */
#define CHECK(cond, msg) do { \
	checks++; \
	if (cond) printf("ok: %s\n", msg); \
	else { failures++; printf("FAIL: %s\n", msg); } \
} while (0)

#define SR 44100
#define FRAMES 256
#define RENDER_SECS 4
/* A whole number of render blocks: ABFRAMES must be a multiple of FRAMES or the
 * last tsf_render_float() writes past the end of the buffer (ASan caught that
 * in CI: SR * 4 = 176400 is not a multiple of 256). */
#define ABFRAMES (((SR * RENDER_SECS) / FRAMES) * FRAMES)

static float audiobuf[ABFRAMES]; /* mono render of ~RENDER_SECS at SR */
static float scratch[FRAMES];

/* Compile-time guard for the overflow above: fails to compile if ABFRAMES ever
 * stops being a whole number of FRAMES-sized render blocks. */
typedef char portamento_abframes_is_whole_blocks[((ABFRAMES % FRAMES) == 0) ? 1 : -1];

/* Release every voice and put the channels back to GM power-on state, so each
 * case starts from CC65 = 0, CC5 = CC37 = 0 and no pending CC84. */
static void fresh(tsf* f)
{
	int i;
	tsf_note_off_all(f);
	for (i = 0; i < 4000 && tsf_active_voice_count(f) > 0; i++)
		tsf_render_float(f, scratch, FRAMES, 0);
	tsf_reset_channels(f);
}

/* Index of the voice sounding key on channel, or -1. */
static int voice_of(tsf* f, int ch, int key)
{
	int i;
	for (i = 0; i < f->voiceNum; i++)
	{
		struct tsf_voice* v = &f->voices[i];
		if (v->playingPreset >= 0 && v->playingChannel == ch && v->playingKey == key &&
			v->ampenv.segment < TSF_SEGMENT_RELEASE)
			return i;
	}
	return -1;
}

/* Mono render of a note-on, returns the case's last block in scratch[] only. */
static void pump(tsf* f, int frames)
{
	int i;
	for (i = 0; i < frames; i += FRAMES) tsf_render_float(f, scratch, FRAMES, 0);
}

/* ---- pitch estimation (normalised autocorrelation, parabolic peak) ---------
 * Self-referencing: the expected frequencies are always measured from the same
 * font, never assumed, so the test does not care which instrument preset 0 is. */
static double est_hz(const float* x, int n, double sr, double fmin, double fmax)
{
	static double ac[8192];
	int minLag = (int)(sr / fmax), maxLag = (int)(sr / fmin), lag;
	double best = -2.0, lagRef;
	if (minLag < 2) minLag = 2;
	if (maxLag > n / 2) maxLag = n / 2;
	if (maxLag - minLag + 1 > (int)(sizeof(ac) / sizeof(ac[0]))) maxLag = minLag + (int)(sizeof(ac) / sizeof(ac[0])) - 1;
	for (lag = minLag; lag <= maxLag; lag++)
	{
		double s = 0, e1 = 0, e2 = 0, v;
		int i, m = n - lag;
		for (i = 0; i < m; i++) { s += x[i] * x[i + lag]; e1 += x[i] * x[i]; e2 += x[i + lag] * x[i + lag]; }
		v = s / (sqrt(e1 * e2) + 1e-30);
		ac[lag - minLag] = v;
		if (v > best) best = v;
	}
	/* Prefer the shortest lag that is a local peak close to the best value:
	 * plain argmax lands on a multiple of the period (an octave too low). */
	lagRef = (double)minLag;
	for (lag = minLag + 1; lag < maxLag; lag++)
	{
		double v = ac[lag - minLag];
		if (v >= 0.88 * best && v >= ac[lag - 1 - minLag] && v >= ac[lag + 1 - minLag]) { lagRef = (double)lag; break; }
	}
	if (lagRef == (double)minLag && ac[0] < 0.88 * best)
	{
		for (lag = minLag; lag <= maxLag; lag++) if (ac[lag - minLag] == best) { lagRef = (double)lag; break; }
	}
	if (lagRef > minLag && lagRef < maxLag)
	{
		double y0 = ac[(int)lagRef - 1 - minLag], y1 = ac[(int)lagRef - minLag], y2 = ac[(int)lagRef + 1 - minLag];
		double den = y0 - 2.0 * y1 + y2, d = 0.0;
		if (den != 0.0) d = 0.5 * (y0 - y2) / den;
		if (d > 1.0) d = 1.0; else if (d < -1.0) d = -1.0;
		lagRef += d;
	}
	return sr / lagRef;
}

static double semis(double f, double fref)
{
	return 12.0 * log(f / fref) / log(2.0);
}

/* Measure the pitch of a single note, rendered alone (no glide), as the
 * reference frequency for its key. Also records the pitch in cents that the
 * engine itself gives the key. */
static double ref_hz(tsf* f, int key, double* pitchCents)
{
	double hz;
	fresh(f);
	tsf_channel_note_on(f, 0, key, 0.9f);
	{
		int i = voice_of(f, 0, key);
		if (pitchCents) *pitchCents = (i < 0 ? 0.0 : f->voices[i].pitchInputTimecents);
	}
	for (int i = 0; i < ABFRAMES; i += FRAMES) tsf_render_float(f, audiobuf + i, FRAMES, 0);
	/* analyse a window well inside the note, past the attack transient */
	hz = est_hz(audiobuf + SR / 10, 2048, SR, 60.0, 1200.0);
	fresh(f);
	return hz;
}

/* Set the controllers on channel 0 and stop everything again. */
static void set_ccs(tsf* f, int cc65, int cc5, int cc37, int cc84)
{
	if (cc65 >= 0) tsf_channel_midi_control(f, 0, 65, cc65);
	if (cc5 >= 0)  tsf_channel_midi_control(f, 0, 5, cc5);
	if (cc37 >= 0) tsf_channel_midi_control(f, 0, 37, cc37);
	if (cc84 >= 0) tsf_channel_midi_control(f, 0, 84, cc84);
}

/* One note on a fresh channel, after the controllers: the CC84 path. Reports
 * the new voice's glide state (-1 when no voice was found). */
static void arm(tsf* f, int cc65, int cc5, int cc37, int cc84, int key,
                int* outGlideRemaining, double* outGlideCents)
{
	int i;
	fresh(f);
	set_ccs(f, cc65, cc5, cc37, cc84);
	tsf_channel_note_on(f, 0, key, 0.9f);
	i = voice_of(f, 0, key);
	*outGlideRemaining = (i < 0 ? -1 : f->voices[i].glideRemaining);
	*outGlideCents = (i < 0 ? 0.0 : (double)f->voices[i].glideCents);
	fresh(f);
}

/* A legato pair on a fresh channel: prevKey is held for 5 render blocks, then
 * key arrives: the CC65 path. Reports the second voice's glide state. */
static void legato_arm(tsf* f, int cc65, int cc5, int cc37, int cc84, int prevKey, int key,
                       int* outGlideRemaining, double* outGlideCents)
{
	int i;
	fresh(f);
	set_ccs(f, cc65, cc5, cc37, cc84);
	tsf_channel_note_on(f, 0, prevKey, 0.9f);
	pump(f, 5 * FRAMES);
	tsf_channel_note_on(f, 0, key, 0.9f);
	i = voice_of(f, 0, key);
	*outGlideRemaining = (i < 0 ? -1 : f->voices[i].glideRemaining);
	*outGlideCents = (i < 0 ? 0.0 : (double)f->voices[i].glideCents);
	fresh(f);
}

static void curve(void)
{
	int t, mono = 1;
	CHECK(tsf_portamento_ms(0) == 0, "time curve: CC5=CC37=0 -> 0 ms (the 100 ms default is applied at note-on)");
	CHECK(tsf_portamento_ms(16383) == 4000, "time curve: 14-bit max -> 4000 ms (4 s, not 16 s)");
	CHECK(tsf_portamento_ms(5120) == 967, "time curve: CC5 = 40, CC37 = 0 -> 967 ms");
	for (t = 1; t <= 16383; t++)
		if (tsf_portamento_ms(t) < tsf_portamento_ms(t - 1)) mono = 0;
	CHECK(mono, "time curve is monotonic over the whole 14-bit range");
	CHECK(tsf_portamento_ms(5120) > tsf_portamento_ms(5120 - 128) && tsf_portamento_ms(5120) < tsf_portamento_ms(5120 + 128),
	      "time curve: one CC5 step (128) moves the time");
	CHECK(tsf_portamento_ms(5120 + 127) > tsf_portamento_ms(5120) && tsf_portamento_ms(5120 + 1) > tsf_portamento_ms(5120),
	      "time curve: CC37 (LSB) is finer than one CC5 (MSB) step");
	CHECK(tsf_portamento_ms(16383) <= 6000, "time curve: no 16-second time anywhere (CC65 alone cannot stretch it)");
}

static void legato(tsf* f)
{
	int gr; double gc;

	/* CC65 off: no glide at all */
	legato_arm(f, 0, 40, 0, -1, 60, 72, &gr, &gc);
	CHECK(gr == 0, "CC65 = 0: legato note does not glide");

	/* CC65 = 63 is still off, 64 is on (MIDI switch semantics) */
	legato_arm(f, 63, 40, 0, -1, 60, 72, &gr, &gc);
	CHECK(gr == 0, "CC65 = 63: portamento still off");
	legato_arm(f, 64, 40, 0, -1, 60, 72, &gr, &gc);
	CHECK(gr > 0, "CC65 = 64: portamento on");

	/* the prove-it-first case: CC65 = 127 + CC5 = 40 glides */
	legato_arm(f, 127, 40, 0, -1, 60, 72, &gr, &gc);
	CHECK(gr > 0, "CC65 = 127, CC5 = 40: legato note glides (before E7: no glide)");
	CHECK(gr == 967 * SR / 1000, "glide length is the CC5 = 40 time (967 ms)");
	CHECK(gc < -1190.0 && gc > -1210.0, "glide starts 12 semitones below the new note (1200 cents)");

	/* CC65 = 127 with no time set: 100 ms, never an absurd time */
	legato_arm(f, 127, 0, 0, -1, 60, 72, &gr, &gc);
	CHECK(gr == (int)(100.0f * SR / 1000.0f), "CC65 = 127, CC5 = CC37 = 0: 100 ms default");
	legato_arm(f, 127, 127, 127, -1, 60, 72, &gr, &gc);
	CHECK(gr == 4000 * SR / 1000, "CC5 = CC37 = 127: the 4 s end of the curve");

	/* 14-bit time really is 14-bit */
	{
		int msbOnly;
		legato_arm(f, 127, 40, 0, -1, 60, 72, &msbOnly, &gc);
		legato_arm(f, 127, 40, 127, -1, 60, 72, &gr, &gc);
		CHECK(gr > msbOnly, "CC37 (LSB) lengthens the time (14-bit CC5/CC37)");
		legato_arm(f, 127, 1, 0, -1, 60, 72, &gr, &gc);
		CHECK(gr == 22 * SR / 1000, "CC5 = 1, CC37 = 0: 22 ms (the low end of the curve)");
		legato_arm(f, 127, 1, 127, -1, 60, 72, &gr, &gc);
		CHECK(gr == 43 * SR / 1000, "CC5 = 1, CC37 = 127: 43 ms (the LSB doubles the time at the low end)");
		legato_arm(f, 127, 41, 0, -1, 60, 72, &gr, &gc);
		CHECK(gr == 994 * SR / 1000, "CC5 = 41, CC37 = 0: 994 ms");
	}

	/* repeated key: nothing to glide, and no glide state is armed */
	legato_arm(f, 127, 40, 0, -1, 60, 60, &gr, &gc);
	CHECK(gr == 0, "CC65 on, same key again: no glide");

	/* CC121 resets the portamento switch (CC65) but keeps the tuned time */
	fresh(f);
	tsf_channel_midi_control(f, 0, 65, 127);
	tsf_channel_midi_control(f, 0, 5, 40);
	tsf_channel_midi_control(f, 0, 121, 0);
	CHECK(f->channels->channels[0].portamentoOn == 0, "CC121 turns the portamento switch off");
	CHECK(f->channels->channels[0].portamentoTimeMs == 967, "CC121 keeps the CC5/CC37 portamento time");
	tsf_channel_note_on(f, 0, 60, 0.9f);
	pump(f, 5 * FRAMES);
	tsf_channel_note_on(f, 0, 72, 0.9f);
	{
		int i = voice_of(f, 0, 72);
		CHECK(i >= 0 && f->voices[i].glideRemaining == 0, "CC121 stops portamento: the legato note no longer glides");
	}
	fresh(f);
	tsf_channel_midi_control(f, 0, 5, 40);
	tsf_channel_midi_control(f, 0, 65, 127);
	tsf_channel_midi_control(f, 0, 121, 0);
	tsf_channel_midi_control(f, 0, 65, 127);
	tsf_channel_note_on(f, 0, 60, 0.9f);
	pump(f, 5 * FRAMES);
	tsf_channel_note_on(f, 0, 72, 0.9f);
	{
		int i = voice_of(f, 0, 72);
		CHECK(i >= 0 && f->voices[i].glideRemaining == 967 * SR / 1000,
		      "switching CC65 back on reuses the kept CC5 time");
	}
	fresh(f);
}

static void cc84(tsf* f)
{
	int gr; double gc, tc55 = 0.0, tc72 = 0.0, ref55, ref72;
	int gi;

	ref55 = ref_hz(f, 55, &tc55);
	ref72 = ref_hz(f, 72, &tc72);

	/* The prove-it-first CC84 case: nothing is sounding, the note glides from
	 * the key CC84 named. */
	arm(f, 0, 40, 0, 55, 72, &gr, &gc);
	CHECK(gr > 0, "CC84 = 55 then note-on 72 (nothing sounding at 55): the note glides");
	CHECK(fabs(gc - (tc55 - tc72)) < 2.0, "CC84 glide starts at the pitch of key 55");

	arm(f, 0, 0, 0, 55, 72, &gr, &gc);
	CHECK(gr == (int)(100.0f * SR / 1000.0f), "CC84 with no CC5/CC37 time: 100 ms default");
	CHECK(fabs(gc - (tc55 - tc72)) < 2.0, "CC84 with CC65 = 0 still glides from the CC84 key");

	arm(f, 127, 40, 0, 55, 72, &gr, &gc);
	CHECK(gr == 967 * SR / 1000 && fabs(gc - (tc55 - tc72)) < 2.0, "CC84 overrides CC65 = 127's source key (CC84 wins)");

	/* one shot: only the very next note-on glides */
	fresh(f);
	tsf_channel_midi_control(f, 0, 5, 40);
	tsf_channel_midi_control(f, 0, 84, 55);
	tsf_channel_note_on(f, 0, 72, 0.9f);
	pump(f, 100 * FRAMES);
	tsf_channel_note_on(f, 0, 76, 0.9f);
	gi = voice_of(f, 0, 76);
	CHECK(gi >= 0 && f->voices[gi].glideRemaining == 0, "CC84 is one shot: the following note-on does not glide");
	CHECK(f->channels->channels[0].cc84Pending == 0, "CC84 is consumed by the note-on that used it");
	fresh(f);

	/* CC84 naming the same key as the note: no glide, and still consumed */
	fresh(f);
	tsf_channel_midi_control(f, 0, 5, 40);
	tsf_channel_midi_control(f, 0, 84, 72);
	tsf_channel_note_on(f, 0, 72, 0.9f);
	gi = voice_of(f, 0, 72);
	CHECK(gi >= 0 && f->voices[gi].glideRemaining == 0, "CC84 = the note's own key: no glide");
	CHECK(f->channels->channels[0].cc84Pending == 0, "CC84 = the note's own key: still consumed");
	tsf_channel_note_on(f, 0, 72 + 7, 0.9f);
	gi = voice_of(f, 0, 79);
	CHECK(gi >= 0 && f->voices[gi].glideRemaining == 0, "CC84 = the note's own key: the next note does not glide either");
	fresh(f);

	/* channel isolation: CC84 on channel 1 does not arm channel 0 */
	fresh(f);
	tsf_channel_midi_control(f, 0, 5, 40);
	tsf_channel_midi_control(f, 1, 5, 40);
	tsf_channel_midi_control(f, 1, 84, 55);
	tsf_channel_note_on(f, 0, 72, 0.9f);
	gi = voice_of(f, 0, 72);
	CHECK(gi >= 0 && f->voices[gi].glideRemaining == 0, "CC84 is per channel (channel 1 does not arm channel 0)");
	tsf_channel_note_on(f, 1, 72, 0.9f);
	gi = voice_of(f, 1, 72);
	CHECK(gi >= 0 && f->voices[gi].glideRemaining == 967 * SR / 1000, "CC84 on channel 1 arms channel 1");
	fresh(f);

	/* GM reset clears a pending CC84 */
	fresh(f);
	tsf_channel_midi_control(f, 0, 5, 40);
	tsf_channel_midi_control(f, 0, 84, 55);
	tsf_reset_channels(f);
	tsf_channel_note_on(f, 0, 72, 0.9f);
	gi = voice_of(f, 0, 72);
	CHECK(gi >= 0 && f->voices[gi].glideRemaining == 0, "GM power-on reset clears a pending CC84");
	fresh(f);

	/* ---- the audio itself must glide ---------------------------------- */
	/* CC5 = 110 -> about 3.26 s, slow enough to see the whole trajectory.
	 * Nothing is sounding before the note, so the render holds one voice. */
	fresh(f);
	tsf_channel_midi_control(f, 0, 5, 110);
	tsf_channel_midi_control(f, 0, 84, 55);
	tsf_channel_note_on(f, 0, 72, 0.9f);
	for (int i = 0; i < ABFRAMES; i += FRAMES) tsf_render_float(f, audiobuf + i, FRAMES, 0);
	{
		double gms = tsf_portamento_ms(110 * 128) / 1000.0;
		int eStart = (int)(0.06 * SR), mStart = (int)((0.02 + 0.5 * gms) * SR), lStart = (int)((gms + 0.25) * SR);
		double hzEarly = est_hz(audiobuf + eStart, 2048, SR, 60.0, 1200.0);
		double hzMid   = est_hz(audiobuf + mStart, 2048, SR, 60.0, 1200.0);
		double hzLate  = est_hz(audiobuf + lStart, 2048, SR, 60.0, 1200.0);
		char msg[256];
		snprintf(msg, sizeof(msg), "audio: glide starts at key 55 (early %.1f Hz vs %.1f Hz, %.2f semitones)",
		         hzEarly, ref55, semis(hzEarly, ref55));
		CHECK(semis(hzEarly, ref55) > -1.0 && semis(hzEarly, ref55) < 1.5, msg);
		snprintf(msg, sizeof(msg), "audio: gliding up, early pitch is far below the target (%.2f semitones from key 72)",
		         semis(hzEarly, ref72));
		CHECK(semis(hzEarly, ref72) < -5.0, msg);
		snprintf(msg, sizeof(msg), "audio: mid-glide pitch is between the two (%.2f semitones from key 55)",
		         semis(hzMid, ref55));
		CHECK(semis(hzMid, ref55) > 3.0 && semis(hzMid, ref55) < 14.0, msg);
		snprintf(msg, sizeof(msg), "audio: glide arrives at key 72 (late %.1f Hz vs %.1f Hz, %.2f semitones)",
		         hzLate, ref72, semis(hzLate, ref72));
		CHECK(semis(hzLate, ref72) > -0.6 && semis(hzLate, ref72) < 0.6, msg);
		CHECK(semis(hzMid, ref55) > semis(hzEarly, ref55) && semis(hzLate, ref55) > semis(hzMid, ref55),
		      "audio: the glide rises monotonically from key 55 to key 72");
	}
	fresh(f);

	/* Negation proof: the same note without CC84 must start at its own key, so
	 * the early-window check above cannot pass on a non-gliding engine. */
	fresh(f);
	tsf_channel_note_on(f, 0, 72, 0.9f);
	for (int i = 0; i < ABFRAMES; i += FRAMES) tsf_render_float(f, audiobuf + i, FRAMES, 0);
	{
		double hzEarly = est_hz(audiobuf + (int)(0.06 * SR), 2048, SR, 60.0, 1200.0);
		char msg[256];
		snprintf(msg, sizeof(msg), "audio: without CC84 the note starts at its own key (%.2f semitones from key 72)",
		         semis(hzEarly, ref72));
		CHECK(semis(hzEarly, ref72) > -0.6 && semis(hzEarly, ref72) < 0.6, msg);
	}
	fresh(f);
}

static void deprecated_glissando(tsf* f)
{
	int gi;

	/* The old entry point forces a glide from the previous note whatever CC65
	 * says, using the current CC5/CC37 time or 100 ms when that is 0. */
	fresh(f);
	tsf_channel_midi_control(f, 0, 5, 40);
	tsf_channel_note_on(f, 0, 60, 0.9f);
	pump(f, 5 * FRAMES);
	tsf_channel_note_on_glissando(f, 0, 72, 0.9f);
	gi = voice_of(f, 0, 72);
	CHECK(gi >= 0 && f->voices[gi].glideRemaining == 967 * SR / 1000,
	      "tsf_channel_note_on_glissando glides from the previous note with CC65 = 0");
	fresh(f);

	fresh(f);
	tsf_channel_note_on_glissando(f, 0, 60, 0.9f);
	pump(f, 5 * FRAMES);
	tsf_channel_note_on_glissando(f, 0, 72, 0.9f);
	gi = voice_of(f, 0, 72);
	CHECK(gi >= 0 && f->voices[gi].glideRemaining == (int)(100.0f * SR / 1000.0f),
	      "tsf_channel_note_on_glissando with CC5 = 0 uses the 100 ms default");
	fresh(f);

	/* No previous note: nothing to glide from, no glide and no crash */
	fresh(f);
	tsf_channel_note_on_glissando(f, 0, 72, 0.9f);
	gi = voice_of(f, 0, 72);
	CHECK(gi >= 0 && f->voices[gi].glideRemaining == 0, "tsf_channel_note_on_glissando with no previous note: no glide");
	fresh(f);
}

static void default_render(tsf* f)
{
	unsigned long long h = 1469598103934665603ULL;
	int i, n = 30 * 1024;
	static float buf[1024 * 2];

	/* A plain legato pair with no portamento controller: nothing may glide, so
	 * the default render of E7 is the pre-E7 render. The hash is printed so a
	 * change in the default render is visible in the CI log; the committed
	 * baselines themselves come from regress.c. */
	fresh(f);
	tsf_channel_note_on(f, 0, 60, 0.9f);
	for (i = 0; i < n; i += 1024)
	{
		tsf_render_float(f, buf, 1024, 0);
		for (int k = 0; k < 2048; k++) { h ^= ((unsigned char*)buf)[k]; h *= 1099511628211ULL; }
	}
	printf("default render hash: %llu\n", h);
	{
		int gr; double gc;
		legato_arm(f, -1, -1, -1, -1, 60, 72, &gr, &gc);
		CHECK(gr == 0, "with no portamento controller a legato note never glides");
	}
}

int main(int argc, char** argv)
{
	tsf* f;
	if (argc < 2) { puts("usage: portamento <soundfont.sf2>"); return 2; }
	f = tsf_load_filename(argv[1]);
	if (!f) { puts("FAIL: could not load soundfont"); return 1; }
	tsf_set_output(f, TSF_MONO, SR, 0.0f);
	tsf_set_max_voices(f, 64);
	/* Create channel 0 (and its GM power-on state) before any test runs: the
	 * channel API only speaks to channels that exist. */
	tsf_channel_set_presetindex(f, 0, 0);
	tsf_reset_channels(f);

	curve();
	legato(f);
	cc84(f);
	deprecated_glissando(f);
	default_render(f);

	tsf_close(f);
	if (failures) { printf("%d of %d CHECK(S) FAILED\n", failures, checks); return 1; }
	printf("PORTAMENTO TESTS PASSED (%d checks)\n", checks);
	return 0;
}
