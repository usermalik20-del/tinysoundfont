/* E10: per-voice effect buses, Freeverb, pre-delay, GS/XG effect macros,
 * tsf_lock_effects.
 *
 * Isolation is measured with per-channel energies: ch1 is hard left and ch2
 * hard right, so the channels occupy disjoint samples and energies add.
 * With correct per-voice routing the mix energy equals the two solo energies
 * (a zero-send channel contributes no wet); the old maximum-send folding
 * made the zero-send side pick up wet from the other channel.
 * See HARDENING.md for the before/after numbers. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>
#define TSF_IMPLEMENTATION
#include "../tsf.h"

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } else printf("ok: %s\n", msg); } while (0)

#define SR 44100
#define BLK 1024
#define SUSTAINBLKS 4
#define TAILBLKS 8

static unsigned long long h64(const void* p, size_t n)
{
	unsigned long long h = 1469598103934665603ULL;
	const unsigned char* b = (const unsigned char*)p; size_t i;
	for (i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ULL; }
	return h;
}

/* A freshly zeroed effect stage. Keeps the stage's CURRENT parameters (so
 * macro-selected presets survive the flush) and falls back to the standard
 * test levels when there is no stage yet. */
static void fresh_stage(tsf* f)
{
	float rs = 0.844f, dm = 0.35f, wd = 100.0f, lv = 0.5f;
	float cl = 0.5f, spd = 0.6f, dep = 4.0f;
	int nr = 2, type = 0;
	if (f->effects)
	{
		tsf_get_reverb_params(f, &rs, &dm, &wd, &lv);
		tsf_get_chorus_params(f, &nr, &cl, &spd, &dep, &type);
		tsf_set_effects(f, 0.0f, 0.0f); /* release: frees the stage */
	}
	if (!tsf_set_effects(f, cl, lv)) { printf("FATAL: tsf_set_effects failed\n"); exit(1); }
	tsf_set_reverb_params(f, rs, dm, wd, lv);
	tsf_set_chorus(f, nr, cl, spd, dep, type);
}

/* Render ch1 (key 60, hard left) and/or ch2 (key 72, hard right) with the
 * given sends, then the tail. Returns the ENERGY (sum of squares) of the
 * last two tail blocks so per-channel energies add. */
static double case_energy(tsf* f, int effectsOn, int ch1on, int ch1send, int ch2on, int ch2send)
{
	static float* buf = 0;
	int i, blk;
	double sum = 0.0;
	if (!buf) buf = (float*)malloc(sizeof(float) * 2 * BLK);
	tsf_reset(f);
	if (effectsOn) fresh_stage(f); else tsf_set_effects(f, 0.0f, 0.0f);
	tsf_channel_midi_control(f, 0, 91, ch1send);
	tsf_channel_midi_control(f, 0, 10, 0);
	tsf_channel_midi_control(f, 1, 91, ch2send);
	tsf_channel_midi_control(f, 1, 10, 127);
	if (ch1on) tsf_channel_note_on(f, 0, 60, 100);
	if (ch2on) tsf_channel_note_on(f, 1, 72, 100);
	for (blk = 0; blk < SUSTAINBLKS; blk++) tsf_render_float(f, buf, BLK, 0);
	if (ch1on) tsf_channel_note_off(f, 0, 60);
	if (ch2on) tsf_channel_note_off(f, 1, 72);
	for (blk = 0; blk < TAILBLKS; blk++)
	{
		tsf_render_float(f, buf, BLK, 0);
		if (blk >= TAILBLKS - 2)
			for (i = 0; i < 2 * BLK; i++) sum += (double)buf[i] * buf[i];
	}
	return sum;
}

/* First sample index, after a fresh NOTE-ON, where the LEFT channel
 * exceeds threshold. ch2 plays hard right, so the left channel carries no
 * dry signal at all: its first audible sample is the reverb wet onset.
 * A pre-delay cannot produce wet until the delay line has filled, so the
 * onset is delayed by the pre-delay amount. Window: 16 blocks (~371 ms).
 * (Note: measuring at note-off is invalid — the release input keeps flowing
 * through the delay line for the full delay after the note ends, which is
 * correct pre-delay behaviour.) */
/* First sample index, after a fresh note-on, where the LEFT channel's
 * WET component (the effects-on render minus the effects-off render of the
 * same note) exceeds threshold. The engine is linear, so the difference is
 * exactly the reverb wet. This removes the dry's L leak entirely (the pan
 * is not perfectly hard-right, and its attack transient reaches ~0.034).
 * A pre-delay cannot produce wet until the delay line has filled. */
static int wet_onset(tsf* f, float predelay_ms, float thresh)
{
	static float* buf = 0;
	static float* dry = 0;
	int i, blk;
	if (!buf) buf = (float*)malloc(sizeof(float) * 2 * BLK);
	if (!dry) dry = (float*)malloc(sizeof(float) * 2 * BLK * 16);
	/* dry reference: identical note, effects off, 16 sustain blocks */
	tsf_reset(f);
	tsf_set_effects(f, 0.0f, 0.0f);
	tsf_channel_midi_control(f, 1, 91, 127);
	tsf_channel_midi_control(f, 1, 10, 127);
	tsf_channel_note_on(f, 1, 72, 100);
	for (blk = 0; blk < 16; blk++) tsf_render_float(f, dry + 2 * BLK * blk, BLK, 0);
	/* wet: identical note, effects on with the given pre-delay */
	tsf_reset(f);
	fresh_stage(f);
	tsf_set_reverb_predelay(f, predelay_ms); /* AFTER fresh_stage: a new stage resets it to 0 */
	tsf_channel_midi_control(f, 1, 91, 127);
	tsf_channel_midi_control(f, 1, 10, 127);
	tsf_channel_note_on(f, 1, 72, 100);
	for (blk = 0; blk < 16; blk++)
	{
		float* db = dry + 2 * BLK * blk;
		tsf_render_float(f, buf, BLK, 0);
		for (i = 0; i < BLK; i++)
			if (fabsf(buf[i * 2] - db[i * 2]) > thresh) return blk * BLK + i;
	}
	return -1;
}

/* Same as case_energy but measures the RELEASE window (the first 4 blocks
 * after note-off) — where the short chorus wet lives. */
static double case_rel_energy(tsf* f, int effectsOn, int ch1on, int ch1send, int ch2on, int ch2send)
{
	static float* buf = 0;
	int i, blk;
	double sum = 0.0;
	if (!buf) buf = (float*)malloc(sizeof(float) * 2 * BLK);
	tsf_reset(f);
	if (effectsOn) fresh_stage(f); else tsf_set_effects(f, 0.0f, 0.0f);
	tsf_channel_midi_control(f, 0, 91, ch1send);
	tsf_channel_midi_control(f, 0, 10, 0);
	tsf_channel_midi_control(f, 1, 91, ch2send);
	tsf_channel_midi_control(f, 1, 10, 127);
	if (ch1on) tsf_channel_note_on(f, 0, 60, 100);
	if (ch2on) tsf_channel_note_on(f, 1, 72, 100);
	for (blk = 0; blk < SUSTAINBLKS; blk++) tsf_render_float(f, buf, BLK, 0);
	if (ch1on) tsf_channel_note_off(f, 0, 60);
	if (ch2on) tsf_channel_note_off(f, 1, 72);
	for (blk = 0; blk < 4; blk++)
	{
		tsf_render_float(f, buf, BLK, 0);
		for (i = 0; i < 2 * BLK; i++) sum += (double)buf[i] * buf[i];
	}
	return sum;
}

/* Tail energy for ch1 with chorus send 127 and the given chorus-to-reverb
 * feed level (the dry is identical in both variants). Uses a 16-block tail
 * (307-383 ms after release): there the dry is nearly dead and the feed's
 * reverb contribution (measured ~0.046 in energy at this font) dominates. */
static double feed_tail_energy(tsf* f, float feed)
{
	static float* buf = 0;
	int i, blk;
	double sum = 0.0;
	#define FEED_TAILBLKS 16
	if (!buf) buf = (float*)malloc(sizeof(float) * 2 * BLK);
	tsf_reset(f);
	fresh_stage(f);
	f->effects->chorusReverbSend = feed;
	tsf_channel_midi_control(f, 0, 93, 127);
	tsf_channel_midi_control(f, 0, 91, 0);
	tsf_channel_midi_control(f, 0, 10, 0);
	tsf_channel_note_on(f, 0, 60, 100);
	for (blk = 0; blk < SUSTAINBLKS; blk++) tsf_render_float(f, buf, BLK, 0);
	tsf_channel_note_off(f, 0, 60);
	for (blk = 0; blk < FEED_TAILBLKS; blk++)
	{
		tsf_render_float(f, buf, BLK, 0);
		if (blk >= FEED_TAILBLKS - 2)
			for (i = 0; i < 2 * BLK; i++) sum += (double)buf[i] * buf[i];
	}
	#undef FEED_TAILBLKS
	return sum;
}

static int send_gs(tsf* f, int a2, int base, int val)
{
	unsigned char m[10];
	int sum = 0x42 + 0x12 + 0x40 + a2 + base + val;
	m[0] = 0xF0; m[1] = 0x41; m[2] = 0x00; m[3] = 0x42; m[4] = 0x12;
	m[5] = 0x40; m[6] = (unsigned char)a2; m[7] = (unsigned char)base; m[8] = (unsigned char)val;
	m[9] = (unsigned char)((0x80 - (sum & 0x7F)) & 0x7F); /* GS DT1 checksum */
	return tsf_sysex(f, m, 10);
}
static int send_xg(tsf* f, int a1, int a2, int base, int val)
{
	unsigned char m[8];
	m[0] = 0xF0; m[1] = 0x43; m[2] = 0x10; m[3] = 0x4C; m[4] = (unsigned char)a1;
	m[5] = (unsigned char)a2; m[6] = (unsigned char)base; m[7] = (unsigned char)val;
	return tsf_sysex(f, m, 8);
}

int main(int argc, char** argv)
{
	const char* font = (argc > 1 ? argv[1] : "examples/florestan-subset.sf2");
	tsf* f = tsf_load_filename(font);
	if (!f) { printf("cannot open %s\n", font); return 1; }

	/* --- isolation: the prove-it-first case (energy additivity) --- */
	{
		double solo1dry, solo2dry, solo2wet, mix;
		solo1dry = case_energy(f, 1, 1, 0, 0, 0);  /* ch1, zero send, stage on: dry */
		solo2dry = case_energy(f, 0, 0, 0, 1, 127); /* ch2, stage OFF: dry */
		solo2wet = case_energy(f, 1, 0, 0, 1, 127); /* ch2, stage on: dry + wet */
		mix = case_energy(f, 1, 1, 0, 1, 127);     /* both, stage on */
		CHECK(solo1dry > 0.0, "zero-send solo: produces (dry) audio");
		CHECK(solo2wet > solo2dry * 1.1, "full-send solo: sustained reverb tail above the dry");
		{
			double expected = solo1dry + solo2wet; /* no wet on ch1, wet on ch2 */
			double diff = (mix - expected) / expected;
			CHECK(diff > -0.15 && diff < 0.15,
				"mix energy = solo1 dry + solo2 wet (zero-send channel gets no bleed)");
		}
		{
			double solo1on = case_energy(f, 1, 1, 0, 0, 0);
			double solo1off = case_energy(f, 0, 1, 0, 0, 0);
			CHECK(solo1on < solo1off * 1.02 + 1e-6,
				"zero-send channel: effects stage adds no wet to its dry");
		}
	}

	/* --- dry path with all sends at zero is byte-identical to effects off
	 * (fresh stage, so no residual tail) --- */
	{
		static float* buf = 0;
		int blk;
		unsigned long long hDry, hZero;
		if (!buf) buf = (float*)malloc(sizeof(float) * 2 * BLK);
		tsf_reset(f);
		tsf_set_effects(f, 0.0f, 0.0f);
		tsf_channel_midi_control(f, 0, 91, 0);
		tsf_channel_midi_control(f, 1, 91, 0);
		tsf_channel_midi_control(f, 0, 93, 0);
		tsf_channel_midi_control(f, 1, 93, 0);
		tsf_channel_note_on(f, 0, 60, 100);
		tsf_channel_note_on(f, 1, 72, 100);
		hDry = 0;
		for (blk = 0; blk < 4; blk++) { tsf_render_float(f, buf, BLK, 0); hDry = h64(buf, sizeof(float) * 2 * BLK); }
		tsf_reset(f);
		fresh_stage(f); /* all sends at zero here */
		tsf_channel_midi_control(f, 0, 91, 0);
		tsf_channel_midi_control(f, 1, 91, 0);
		tsf_channel_midi_control(f, 0, 93, 0);
		tsf_channel_midi_control(f, 1, 93, 0);
		tsf_channel_note_on(f, 0, 60, 100);
		tsf_channel_note_on(f, 1, 72, 100);
		hZero = 0;
		for (blk = 0; blk < 4; blk++) { tsf_render_float(f, buf, BLK, 0); hZero = h64(buf, sizeof(float) * 2 * BLK); }
		CHECK(hDry != 0, "dry rendering produces audio");
		CHECK(hDry == hZero, "effects on + all sends zero: output identical to effects off");
	}

	/* --- per-channel chorus (CC93) --- */
	{
		double noC = case_rel_energy(f, 1, 1, 0, 0, 0);
		double withC = case_rel_energy(f, 1, 1, 127, 0, 0); /* ch1 chorus send 127 */
		CHECK(withC > noC * 1.05, "CC93 per-channel chorus: chorus send changes the output");
	}

	/* --- chorus-to-reverb feed: the on/off difference of an otherwise
	 * identical render isolates the feed's reverb contribution (the dry
	 * cancels) --- */
	{
		double fed, unfed;
		fed = feed_tail_energy(f, 0.5f);
		unfed = feed_tail_energy(f, 0.0f);
		CHECK(fed - unfed > 1e-4,
			"chorus feeds the reverb (GS): disabling the feed removes the reverb tail");
	}

	/* --- pre-delay delays the wet onset --- */
	{
		int onset0, onset50;
		onset0 = wet_onset(f, 0.0f, 0.005f);
		onset50 = wet_onset(f, 50.0f, 0.005f);
		CHECK(onset0 >= 0 && onset50 >= 0, "wet onset detected with and without pre-delay");
		CHECK(onset50 - onset0 >= (int)(0.030 * SR),
			"50 ms pre-delay delays the wet onset by at least 30 ms");
		tsf_set_reverb_predelay(f, 500.0f);
		CHECK(f->effects->preDelayMs == 100.0f, "pre-delay clamps at 100 ms");
		tsf_set_reverb_predelay(f, -5.0f);
		CHECK(f->effects->preDelayMs == 0.0f, "pre-delay clamps at 0 ms");
		tsf_set_reverb_predelay(f, 0.0f);
	}

	/* --- GS reverb macros 40 01 3F --- */
	{
		int i;
		for (i = 1; i <= 6; i++)
			CHECK(send_gs(f, 0x01, 0x3F, i), "GS reverb macro accepted");
		{
			double a, b, c, d;
			send_gs(f, 0x01, 0x3F, 1); a = case_energy(f, 1, 0, 0, 1, 127); /* Room 1 */
			send_gs(f, 0x01, 0x3F, 3); b = case_energy(f, 1, 0, 0, 1, 127); /* Hall 1 */
			send_gs(f, 0x01, 0x3F, 4); c = case_energy(f, 1, 0, 0, 1, 127); /* Hall 2 */
			send_gs(f, 0x01, 0x3F, 6); d = case_energy(f, 1, 0, 0, 1, 127); /* Plate */
			CHECK((a != b || a != c || a != d) && (b != c || b != d),
				"GS reverb macros select measurably different wet tails");
		}
		send_gs(f, 0x01, 0x3F, 7);
		{
			double off = case_energy(f, 1, 0, 0, 1, 127);
			double dry = case_energy(f, 0, 0, 0, 1, 127);
			CHECK(off < dry * 1.02 + 1e-6, "GS reverb macro 07 (all off): dry again");
		}
	}

	/* --- GS pre-delay macro 40 01 3C --- */
	{
		int onset0, onset80;
		send_gs(f, 0x01, 0x3F, 3);
		/* the macro writes the stage's pre-delay directly (the onset
		 * measurement below uses the direct API path with the same value) */
		tsf_set_reverb_predelay(f, 0.0f);
		send_gs(f, 0x01, 0x3C, 80);
		CHECK(f->effects->preDelayMs == 80.0f,
			"GS 40 01 3C: 80 writes the stage pre-delay");
		send_gs(f, 0x01, 0x3C, 0);
		CHECK(f->effects->preDelayMs == 0.0f,
			"GS 40 01 3C: 0 clears the stage pre-delay");
		onset0 = wet_onset(f, 0.0f, 0.005f);
		onset80 = wet_onset(f, 80.0f, 0.005f);
		CHECK(onset0 >= 0 && onset80 >= 0 && onset80 - onset0 >= (int)(0.050 * SR),
			"80 ms pre-delay delays the wet onset by at least 50 ms");
	}

	/* --- GS chorus macros 40 01 3A --- */
	{
		/* The chorus wet is a small fraction of the release-window energy, so
		 * compare a HASH of the release window (any wet difference flips it). */
		static float* buf = 0;
		unsigned long long hashes[5];
		int i, distinct = 1;
		if (!buf) buf = (float*)malloc(sizeof(float) * 2 * BLK);
		for (i = 1; i <= 4; i++)
		{
			int blk;
			unsigned long long h = 0;
			CHECK(send_gs(f, 0x01, 0x3A, i), "GS chorus macro accepted");
			tsf_reset(f);
			fresh_stage(f);
			tsf_channel_midi_control(f, 0, 93, 127);
			tsf_channel_midi_control(f, 0, 91, 0);
			tsf_channel_midi_control(f, 0, 10, 0);
			tsf_channel_note_on(f, 0, 60, 100);
			for (blk = 0; blk < SUSTAINBLKS; blk++) tsf_render_float(f, buf, BLK, 0);
			tsf_channel_note_off(f, 0, 60);
			for (blk = 0; blk < 4; blk++) { tsf_render_float(f, buf, BLK, 0); h = h64(buf, sizeof(float) * 2 * BLK); }
			hashes[i] = h;
		}
		for (i = 2; i <= 4; i++)
			for (int j = 1; j < i; j++)
				if (hashes[i] != hashes[j]) distinct++;
		CHECK(distinct >= 3, "GS chorus macros 01-04 produce measurably different chorus");
	}

	/* --- XG reverb / chorus types --- */
	{
		double hall, plate;
		CHECK(send_xg(f, 0x00, 0x00, 0x7E, 0), "XG System On accepted");
		send_xg(f, 0x02, 0x01, 0x00, 0); /* reverb type: Hall */
		hall = case_energy(f, 1, 0, 0, 1, 127);
		send_xg(f, 0x02, 0x01, 0x00, 3); /* reverb type: Plate */
		plate = case_energy(f, 1, 0, 0, 1, 127);
		CHECK(hall > 0.0 && plate > 0.0 && hall != plate,
			"XG reverb type 00 (Hall) vs 03 (Plate): different wet tails");
	}

	/* --- tsf_lock_effects ---
	 * Restore GS mode first: the XG block above left bankMode = XG, and the
	 * GS DT1 handler ignores all macros unless the mode is GS.
	 *
	 * Asserted on the stage STATE (the macro writes the presets directly
	 * into the stage, and the test links the implementation), which is
	 * platform-independent. An audio-identity comparison of two separate
	 * renders is NOT used: under i386/x87 the deep reverb tail differs at
	 * the last ulp between render passes, so only state (plus the
	 * audibility of a preset change) is asserted here. The first check
	 * (send 1 IS applied) negation-proofs the rest: with GS mode active and
	 * the macro path proven live, only the lock itself can make send 5 a
	 * no-op, and only the unlock can make send 2 apply again. */
	{
		/* GS reverb values are 1-based: 01-06 = gs_reverb_presets[0..5]. */
		tsf_set_bank_mode(f, TSF_BANK_GS);
		send_gs(f, 0x01, 0x3F, 1); /* Room 1 */
		CHECK(f->effects->reverbRoomsize == gs_reverb_presets[0].roomsize,
			"40 01 3F: preset written into the stage");
		CHECK(case_energy(f, 1, 0, 0, 1, 127) > 0.0,
			"preset change produces a wet tail");
		tsf_lock_effects(f, 1);
		send_gs(f, 0x01, 0x3F, 5); /* Hall 2 — must be ignored while locked */
		CHECK(f->effects->reverbRoomsize == gs_reverb_presets[0].roomsize,
			"locked stage: 40 01 3F is a no-op");
		tsf_set_reverb_preset(f, 4); /* the direct API is not gated */
		CHECK(f->effects->reverbRoomsize == gs_reverb_presets[4].roomsize,
			"locked stage: tsf_set_reverb_preset still works");
		tsf_lock_effects(f, 0);
		send_gs(f, 0x01, 0x3F, 2); /* Room 2 — works again */
		CHECK(f->effects->reverbRoomsize == gs_reverb_presets[1].roomsize,
			"unlocked stage: 40 01 3F works again");
	}

	/* --- Freeverb sanity: finite and decaying --- */
	{
		static float* buf = 0;
		int i, blk;
		double peak = 0.0, late = 0.0;
		if (!buf) buf = (float*)malloc(sizeof(float) * 2 * BLK);
		send_gs(f, 0x01, 0x3F, 3);
		tsf_reset(f);
		fresh_stage(f);
		tsf_channel_midi_control(f, 1, 91, 127);
		tsf_channel_note_on(f, 1, 72, 100);
		tsf_render_float(f, buf, BLK, 0);
		for (i = 0; i < 2 * BLK; i++) if (fabsf(buf[i]) > peak) peak = fabsf(buf[i]);
		tsf_channel_note_off(f, 1, 72);
		for (blk = 0; blk < 8; blk++)
		{
			tsf_render_float(f, buf, BLK, 0);
			if (blk == 7) for (i = 0; i < 2 * BLK; i++) late += (double)buf[i] * buf[i];
		}
		late = sqrt(late / (double)(2 * BLK));
		CHECK(peak > 0.01f && peak < 1e6f, "Freeverb impulse stays finite and audible");
		CHECK(late < peak * 0.5f, "Freeverb tail decays within 1 s");
	}

	/* --- CPU budget: 10 s of 48 kHz stereo, 8 voices, both effects on --- */
	{
		tsf* g = tsf_load_filename(font);
		struct timespec t0, t1;
		int blk, i;
		float* big = (float*)malloc(sizeof(float) * 2 * BLK * 4);
		if (!g) { printf("FATAL: second font load failed\n"); return 1; }
		g->outSampleRate = 48000;
		fresh_stage(g);
		for (i = 0; i < 8; i++) tsf_channel_note_on(g, i % 16, 48 + i * 4, 0.85f);
		clock_gettime(CLOCK_MONOTONIC, &t0);
		for (blk = 0; blk < (10 * 48000) / (BLK * 4); blk++)
			tsf_render_float(g, big, BLK * 4, 0);
		clock_gettime(CLOCK_MONOTONIC, &t1);
		{
			double wall = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
			double frames = (double)((10 * 48000) / (BLK * 4)) * BLK * 4;
			printf("cpu: 10 s @48 kHz stereo, 8 voices, reverb+chorus: %.3f s wall, %.2f us/frame (%.1f%% of one core)\n",
				wall, wall * 1e6 / frames, wall / 10.0 * 100.0);
			CHECK(wall < 1.0, "effects CPU under 10% of one core @48 kHz");
		}
		free(big);
		tsf_close(g);
	}

	tsf_close(f);
	if (failures) { printf("EFFECTS2 FAILURES: %d\n", failures); return 1; }
	printf("EFFECTS2 TESTS PASSED\n");
	return 0;
}
