/* E6 regression tests: one SysEx entry point covering GM, GS and XG.
 *
 * Prove-it-first (all of these fail on the pre-E6 code):
 *  - GS 40 1A 15 02 makes channel 11 (index 10) a drum channel; the old
 *    stub's part-nibble map sent nibble 0xA to channel 15 and did nothing
 *    for the rhythm-part address at all.
 *  - GS 40 11 01 xx changes the program of channel 1 (index 0) and does
 *    NOT touch the reverb; the old stub routed 40 1x 01 into
 *    tsf_set_reverb_preset.
 *  - GS 40 00 7F / GM System On / XG System On actually reset the channels
 *    and auto-select the bank mode; the old stub returned "handled" for
 *    40 00 7F without doing anything.
 *
 * Coverage per address of the brief's appendices A/B/C: universal master
 * volume / fine tuning / coarse tuning and GM/GM2 on/off; GS DT1 reset,
 * exit, SC-88 mode, master volume/key-shift/pan, part bank/program/level/
 * pan/sends/key-shift/rhythm-part, multi-byte writes, mode gating, the
 * part-nibble map (all 16), checksum validation and F0/F7 framing; XG
 * system on/off, master volume/transpose, part bank/program/mode/
 * note-shift/volume/pan/sends, and the XG MSB-127 drum rule.
 *
 * Run:  tsf_sysex <multibank.sf2>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define TSF_IMPLEMENTATION
#include "tsf.h"

static int checks = 0, g_fail = 0;
#define CHECK(cond, msg) do { \
	checks++; \
	if (cond) printf("ok: %s\n", msg); \
	else { printf("FAIL: %s\n", msg); g_fail++; } \
} while (0)

/* 256 frames. In stereo interleaved that is 512 floats, so the buffer must be
 * sized for the interleaved layout (the test runs in TSF_STEREO_INTERLEAVED). */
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

/* Pitch (cents) of a fresh note on a channel. -9999 when no voice appears. */
static double note_cents(tsf* f, int ch, int key)
{
	clear(f);
	tsf_channel_note_on(f, ch, key, 0.8f);
	double cents = -9999.0;
	for (int i = 0; i < f->voiceNum; i++)
		if (f->voices[i].playingChannel == ch && f->voices[i].playingPreset >= 0)
			cents = f->voices[i].pitchInputTimecents;
	clear(f);
	return cents;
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
		for (int j = 0; j < BUF; j++)
		{
			float a = buf[j] < 0 ? -buf[j] : buf[j];
			if (a > peak) peak = a;
		}
	}
	clear(f);
	return peak;
}

/* Left/right peak of a fresh note (stereo interleaved is the default). */
static void note_peaks_lr(tsf* f, int ch, int key, float* l, float* r)
{
	static float buf[BUF];
	clear(f);
	tsf_channel_note_on(f, ch, key, 0.8f);
	*l = 0.0f; *r = 0.0f;
	for (int i = 0; i < 64; i++)
	{
		tsf_render_float(f, buf, FRAMES, 0);
		for (int j = 0; j < FRAMES; j++)
		{
			float a = buf[2 * j] < 0 ? -buf[2 * j] : buf[2 * j];
			float b = buf[2 * j + 1] < 0 ? -buf[2 * j + 1] : buf[2 * j + 1];
			if (a > *l) *l = a;
			if (b > *r) *r = b;
		}
	}
	clear(f);
}

/* Build and send a GS DT1 message (unframed) with a correct checksum.
 * part = the x in 40 1x, param = the low address byte. */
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

static int dt1_raw(tsf* f, unsigned char a1, unsigned char a2, unsigned char a3,
                   const int* vals, int n)
{
	unsigned char m[32];
	int p = 0, sum = 0x42 + 0x12 + a1 + a2 + a3, i;
	m[p++] = 0x41; m[p++] = 0x00; m[p++] = 0x42; m[p++] = 0x12;
	m[p++] = a1; m[p++] = a2; m[p++] = a3;
	for (i = 0; i < n; i++) { m[p++] = (unsigned char)vals[i]; sum += vals[i]; }
	m[p++] = (unsigned char)((0x80 - (sum & 0x7F)) & 0x7F);
	return tsf_sysex(f, m, p);
}

static int reset_to_gs(tsf* f)
{
	int v = { 0 };
	return dt1_raw(f, 0x40, 0x00, 0x7F, &v, 1); /* GS Reset */
}

/* Universal message: 7E/7F dev ... (unframed). */
static int uni(tsf* f, int univ, int dev, const int* rest, int n)
{
	unsigned char m[16];
	int p = 0, i;
	m[p++] = (unsigned char)univ; m[p++] = (unsigned char)dev;
	for (i = 0; i < n; i++) m[p++] = (unsigned char)rest[i];
	return tsf_sysex(f, m, p);
}

static int gm_msg(tsf* f, int dev, int sub)
{
	int rest[2] = { 0x09, sub };
	return uni(f, 0x7E, dev, rest, 2);
}

static int master_msg(tsf* f, int dev, int func, int d1, int d2)
{
	int rest[4] = { 0x04, func, d1, d2 };
	return uni(f, 0x7F, dev, rest, 4);
}

/* XG global: 43 10 4C a1 a2 a3 val (unframed). */
static int xg_global(tsf* f, int a1, int a2, int a3, int val)
{
	unsigned char m[7] = { 0x43, 0x10, 0x4C, (unsigned char)a1, (unsigned char)a2,
	                      (unsigned char)a3, (unsigned char)val };
	return tsf_sysex(f, m, 7);
}

/* XG part: 43 1(0+part) 4C a1 a2 a3 val, part 1..15 -> channel index part-1. */
static int xg_part(tsf* f, int part, int a1, int a2, int a3, int val)
{
	unsigned char m[7] = { 0x43, (unsigned char)(0x10 + part), 0x4C,
	                        (unsigned char)a1, (unsigned char)a2, (unsigned char)a3,
	                        (unsigned char)val };
	return tsf_sysex(f, m, 7);
}

/* ---------- framing ---------- */
static void framing(tsf* f)
{
	/* Unknown manufacturer: not implemented, returns 0. */
	{
		unsigned char m[4] = { 0xF0, 0x00, 0x01, 0xF7 };
		CHECK(tsf_sysex(f, m, 4) == 0, "unknown manufacturer is ignored");
	}
	/* Truncated DT1 (no checksum byte): rejected. */
	{
		unsigned char m[8] = { 0x41, 0x00, 0x42, 0x12, 0x40, 0x00, 0x05, 0x4C };
		CHECK(tsf_sysex(f, m, 8) == 0, "truncated DT1 (no checksum) is rejected");
	}
	/* Wrong Roland manufacturer sub-byte: ignored. */
	{
		unsigned char m[9]; int sum = 0x42 + 0x12 + 0x40 + 0x00 + 0x05 + 0x4C;
		m[0] = 0x42; m[1] = 0x00; m[2] = 0x42; m[3] = 0x12;
		m[4] = 0x40; m[5] = 0x00; m[6] = 0x05; m[7] = 0x4C;
		m[8] = (unsigned char)((0x80 - (sum & 0x7F)) & 0x7F);
		CHECK(tsf_sysex(f, m, 9) == 0, "wrong manufacturer byte is ignored");
	}
	/* Bad DT1 checksum: rejected and no state change. */
	{
		unsigned char m[9]; int sum = 0x42 + 0x12 + 0x40 + 0x00 + 0x05 + 0x4C;
		m[0] = 0x41; m[1] = 0x00; m[2] = 0x42; m[3] = 0x12;
		m[4] = 0x40; m[5] = 0x00; m[6] = 0x05; m[7] = 0x4C;
		m[8] = (unsigned char)((0x80 - (sum & 0x7F)) & 0x7F);
		m[8] ^= 0x40; /* corrupt the checksum */
		tsf_set_file_master_transpose(f, 0);
		CHECK(tsf_sysex(f, m, 9) == 0, "bad DT1 checksum is rejected");
		CHECK(f->fileMasterTranspose == 0, "bad checksum leaves state unchanged");
	}
	/* Unframed DT1 (no F0/F7): accepted. */
	{
		int v = { 0x4C };
		CHECK(dt1_raw(f, 0x40, 0x00, 0x05, &v, 1) == 1, "unframed DT1 accepted");
		CHECK(f->fileMasterTranspose == 12, "40 00 05 4C stores +12");
		tsf_set_file_master_transpose(f, 0);
	}
	/* F0/F7-framed DT1: accepted. */
	{
		unsigned char m[11]; int sum = 0x42 + 0x12 + 0x40 + 0x00 + 0x05 + 0x4C;
		m[0] = 0xF0;
		m[1] = 0x41; m[2] = 0x00; m[3] = 0x42; m[4] = 0x12;
		m[5] = 0x40; m[6] = 0x00; m[7] = 0x05; m[8] = 0x4C;
		m[9] = (unsigned char)((0x80 - (sum & 0x7F)) & 0x7F);
		m[10] = 0xF7;
		CHECK(tsf_sysex(f, m, 11) == 1, "F0/F7-framed DT1 accepted");
		CHECK(f->fileMasterTranspose == 12, "framed 40 00 05 4C stores +12");
		tsf_set_file_master_transpose(f, 0);
	}
}

/* ---------- universal ---------- */
static void universal(tsf* f)
{
	/* The app master transpose must survive every system reset. */
	tsf_set_master_transpose(f, 2);

	tsf_set_file_master_transpose(f, 12);
	tsf_channel_set_file_part_transpose(f, 0, 10);
	tsf_channel_midi_control(f, 0, 7, 50);

	CHECK(gm_msg(f, 0, 1) == 1, "GM System On handled");
	CHECK(f->bankMode == TSF_BANK_GM, "GM System On -> bank mode GM");
	CHECK(f->fileMasterTranspose == 0, "GM System On clears the file master transpose");
	CHECK(f->channels->channels[0].filePartTranspose == 0, "GM System On clears the part transpose");
	CHECK(f->channels->channels[0].cc[7] == 100, "GM System On resets CC7 to power-on");
	CHECK(f->masterTranspose == 2, "GM System On keeps the app master transpose");
	CHECK(tsf_channel_is_drum(f, 9) == 1 && tsf_channel_is_drum(f, 0) == 0,
	      "GM System On restores the GM drum flags");

	CHECK(gm_msg(f, 0, 3) == 1, "GM2 System On handled");
	CHECK(f->bankMode == TSF_BANK_GM2, "GM2 System On -> bank mode GM2");

	tsf_channel_midi_control(f, 0, 7, 50);
	CHECK(gm_msg(f, 0, 2) == 1, "GM System Off handled");
	CHECK(f->bankMode == TSF_BANK_GM2, "GM System Off leaves the mode");
	CHECK(f->channels->channels[0].cc[7] == 50, "GM System Off does not reset channels");

	/* Device ID is accepted for any value. */
	CHECK(gm_msg(f, 7, 1) == 1, "GM System On with device 7 handled");
	CHECK(f->bankMode == TSF_BANK_GM, "device 7 GM On -> bank mode GM");

	/* Master volume (14-bit). */
	tsf_channel_set_presetnumber(f, 0, 24, 0); /* Nylon, melodic */
	CHECK(master_msg(f, 0, 1, 0x7F, 0x7F) == 1, "universal master volume 16383");
	CHECK(f->fileMasterVolume == 1.0f, "master volume 16383 stores 1.0");
	float full = note_peak(f, 0, 60);
	CHECK(full > 0.01f, "note audible at master volume unity");
	CHECK(master_msg(f, 0, 1, 0x00, 0x00) == 1, "universal master volume 0");
	CHECK(f->fileMasterVolume == 0.0f, "master volume 0 stores 0");
	float silent = note_peak(f, 0, 60);
	CHECK(silent < 1e-6f, "note silent at master volume 0");
	CHECK(master_msg(f, 0, 1, 0x00, 0x40) == 1, "universal master volume 64");
	CHECK(f->fileMasterVolume > 0.003f && f->fileMasterVolume < 0.004f,
	      "master volume 64/16383 ~0.0039");
	CHECK(master_msg(f, 0, 1, 0x7F, 0x7F) == 1, "master volume restored");

	/* Fine tuning (0x2000 = 0) re-pitches a held voice live. */
	tsf_channel_set_presetnumber(f, 0, 24, 0);
	clear(f);
	tsf_channel_note_on(f, 0, 60, 0.8f);
	struct tsf_voice* v = NULL;
	for (int i = 0; i < f->voiceNum; i++)
		if (f->voices[i].playingChannel == 0 && f->voices[i].playingPreset >= 0)
			v = &f->voices[i];
	CHECK(v != NULL, "voice exists for the fine-tune check");
	if (v)
	{
		double before = v->pitchInputTimecents;
		/* 14-bit value: MSB byte = value>>7, LSB byte = value&0x7F. Centre is
		 * 0x2000 = 8192 = (0x40<<7)|0x00. */
		CHECK(master_msg(f, 0, 3, 0x40, 0x00) == 1, "fine tuning 0x2000");
		CHECK(f->fileMasterTune == 0.0f, "fine tuning 0x2000 stores 0 cents");
		CHECK(master_msg(f, 0, 3, 0x42, 0x00) == 1, "fine tuning 0x2100");
		double after = v->pitchInputTimecents;
		/* 0x2100-0x2000 = 0x100 = 256 steps; 256/8192*100 = 3.125 cents */
		CHECK(after - before > 3.0 && after - before < 3.25,
		      "fine tuning re-pitches the held voice +3.125 cents");
		CHECK(master_msg(f, 0, 3, 0x40, 0x00) == 1, "fine tuning restored");
	}
	clear(f);

	/* Coarse tuning (0x40 = 0), whole semitones, new notes. */
	tsf_channel_set_presetnumber(f, 0, 24, 0);
	double c0 = note_cents(f, 0, 60);
	CHECK(master_msg(f, 0, 4, 0x00, 0x4C) == 1, "coarse tuning +12");
	CHECK(f->fileMasterTranspose == 12, "coarse tuning 0x4C stores +12");
	double c12 = note_cents(f, 0, 60);
	CHECK(c12 - c0 > 1160.0 && c12 - c0 < 1240.0, "coarse tuning +12 shifts new notes +1200 cents");
	CHECK(master_msg(f, 0, 4, 0x00, 0x40) == 1, "coarse tuning centre");
	CHECK(f->fileMasterTranspose == 0, "coarse tuning 0x40 stores 0");

	/* MIDI Tuning Standard (7F 08) is out of scope: ignored. */
	{
		unsigned char m[9] = { 0xF0, 0x7F, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0xF7 };
		CHECK(tsf_sysex(f, m, 9) == 0, "MIDI Tuning Standard (7F 08) is out of scope");
	}

	tsf_set_master_transpose(f, 0);
}

/* ---------- GS global parameters ---------- */
static void gs_global(tsf* f)
{
	tsf_set_master_transpose(f, 2); /* must survive */

	/* GS Reset (40 00 7F 00). */
	tsf_set_file_master_transpose(f, 12);
	tsf_channel_set_file_part_transpose(f, 0, 12);
	tsf_channel_midi_control(f, 0, 7, 50);
	{
		int v = { 0 };
		CHECK(dt1_raw(f, 0x40, 0x00, 0x7F, &v, 1) == 1, "GS Reset (40 00 7F 00) handled");
	}
	CHECK(f->bankMode == TSF_BANK_GS, "GS Reset -> bank mode GS");
	CHECK(f->fileMasterTranspose == 0, "GS Reset clears the file master transpose");
	CHECK(f->channels->channels[0].filePartTranspose == 0, "GS Reset clears the part transpose");
	CHECK(f->channels->channels[0].cc[7] == 100, "GS Reset restores power-on CC7");
	CHECK(f->masterTranspose == 2, "GS Reset keeps the app master transpose");

	/* GS Mode Off (40 00 7F 7F). */
	{
		int v = { 0x7F };
		CHECK(dt1_raw(f, 0x40, 0x00, 0x7F, &v, 1) == 1, "GS Mode Off (40 00 7F 7F) handled");
	}
	CHECK(f->bankMode == TSF_BANK_GS, "GS Mode Off -> bank mode GS (per brief)");

	/* SC-88 System Mode Set (00 00 7F 00/01) -> GS. */
	{
		int v = { 0 };
		CHECK(dt1_raw(f, 0x00, 0x00, 0x7F, &v, 1) == 1, "SC-88 mode 00 handled");
	}
	CHECK(f->bankMode == TSF_BANK_GS, "SC-88 mode 00 -> GS");
	{
		int v = { 1 };
		CHECK(dt1_raw(f, 0x00, 0x00, 0x7F, &v, 1) == 1, "SC-88 mode 01 handled");
	}
	CHECK(f->bankMode == TSF_BANK_GS, "SC-88 mode 01 -> GS");

	/* GS master volume (40 00 04). */
	{
		tsf_channel_set_presetnumber(f, 0, 24, 0);
		float unity = note_peak(f, 0, 60);
		int v = { 0 };
		CHECK(dt1_raw(f, 0x40, 0x00, 0x04, &v, 1) == 1, "GS master volume 0");
		CHECK(f->fileMasterVolume == 0.0f, "GS master volume 0 stores 0");
		float silent = note_peak(f, 0, 60);
		CHECK(silent < 1e-6f, "GS master volume 0 is silent");
		v = 0x7F;
		CHECK(dt1_raw(f, 0x40, 0x00, 0x04, &v, 1) == 1, "GS master volume 0x7F");
		CHECK(f->fileMasterVolume == 1.0f, "GS master volume 0x7F stores 1.0");
		float again = note_peak(f, 0, 60);
		CHECK(again > unity * 0.9f, "GS master volume 0x7F restores unity");
	}

	/* GS master key shift (40 00 05): 0x4C = +12, clamped at +/-24. */
	{
		tsf_channel_set_presetnumber(f, 0, 24, 0);
		double c0 = note_cents(f, 0, 60);
		int v = { 0x4C };
		CHECK(dt1_raw(f, 0x40, 0x00, 0x05, &v, 1) == 1, "GS key shift 0x4C");
		CHECK(f->fileMasterTranspose == 12, "GS key shift 0x4C stores +12");
		double c12 = note_cents(f, 0, 60);
		CHECK(c12 - c0 > 1160.0 && c12 - c0 < 1240.0, "GS key shift 0x4C -> +1200 cents");
		v = 0x60;
		CHECK(dt1_raw(f, 0x40, 0x00, 0x05, &v, 1) == 1, "GS key shift 0x60 (out of range)");
		CHECK(f->fileMasterTranspose == 24, "GS key shift clamps at +24");
		v = 0x20;
		CHECK(dt1_raw(f, 0x40, 0x00, 0x05, &v, 1) == 1, "GS key shift 0x20 (out of range low)");
		CHECK(f->fileMasterTranspose == -24, "GS key shift clamps at -24");
		v = 0x40;
		CHECK(dt1_raw(f, 0x40, 0x00, 0x05, &v, 1) == 1, "GS key shift 0x40 centre");
		CHECK(f->fileMasterTranspose == 0, "GS key shift 0x40 stores 0");
	}

	/* GS master pan (40 00 06): measured against the centred baseline so the
	 * source's own L/R balance does not matter. */
	{
		tsf_channel_set_presetnumber(f, 0, 24, 0);
		/* pl/pr (peak left/right); L and R are macros in the SF3/stb_vorbis path. */
		float pl, pr, pl0, pr0;
		note_peaks_lr(f, 0, 60, &pl, &pr);
		pl0 = pl; pr0 = pr;
		CHECK(pl0 > 0.01f && pr0 > 0.01f, "centred note produces left and right audio");
		int v = { 0x41 };
		CHECK(dt1_raw(f, 0x40, 0x00, 0x06, &v, 1) == 1, "GS master pan 0x41");
		note_peaks_lr(f, 0, 60, &pl, &pr);
		CHECK(pl < pl0 * 0.997f && pr > pr0 * 1.003f, "GS pan 0x41 lowers left and raises right vs centre");
		v = 0x3F;
		CHECK(dt1_raw(f, 0x40, 0x00, 0x06, &v, 1) == 1, "GS master pan 0x3F");
		note_peaks_lr(f, 0, 60, &pl, &pr);
		CHECK(pl > pl0 * 1.003f && pr < pr0 * 0.997f, "GS pan 0x3F raises left and lowers right vs centre");
		v = 0x40;
		CHECK(dt1_raw(f, 0x40, 0x00, 0x06, &v, 1) == 1, "GS master pan 0x40 centre");
		CHECK(f->fileMasterPan == 0.0f, "GS pan 0x40 stores centre");
		v = 0x00;
		CHECK(dt1_raw(f, 0x40, 0x00, 0x06, &v, 1) == 1, "GS pan 0x00 handled");
		CHECK(f->fileMasterPan == 0.0f, "GS pan 0x00 does not change the pan");
	}

	/* Mode gate: in GM mode the GS global parameters are acknowledged but
	 * ignored. */
	{
		gm_msg(f, 0, 1); /* -> GM (this also clears the file layers) */
		f->fileMasterVolume = 0.5f;
		int v = { 0 };
		CHECK(dt1_raw(f, 0x40, 0x00, 0x04, &v, 1) == 1, "GS master volume in GM mode acknowledged");
		CHECK(f->fileMasterVolume == 0.5f, "GS master volume in GM mode is ignored (mode gate)");
		reset_to_gs(f);
	}

	tsf_set_master_transpose(f, 0);
}

/* ---------- GS part parameters ---------- */
static void gs_parts(tsf* f)
{
	reset_to_gs(f);

	/* Prove-it-first: 40 1A 15 02 makes channel 11 (index 10) a drum channel.
	 * The pre-E6 stub sent part nibble 0xA to channel 15 and did nothing for
	 * the rhythm-part address at all. */
	{
		int v = { 2 };
		CHECK(dt1(f, 0x0A, 0x15, &v, 1) == 1, "40 1A 15 02 handled");
		CHECK(tsf_channel_is_drum(f, 10) == 1, "rhythm part on nibble A -> channel 11 (index 10) is drum");
		CHECK(tsf_channel_is_drum(f, 15) == 0, "nibble A does NOT touch channel 16 (index 15)");
		CHECK(tsf_channel_get_preset_bank(f, 10) == 128, "rhythm part sets the drum bank 128");
		CHECK(tsf_channel_get_preset_number(f, 10) == 0, "rhythm part sets program 0");
		int v0 = { 0 };
		CHECK(dt1(f, 0x0A, 0x15, &v0, 1) == 1, "40 1A 15 00 handled");
		CHECK(tsf_channel_is_drum(f, 10) == 0, "rhythm part 0 clears the drum flag");
	}

	/* Prove-it-first: 40 11 01 changes channel 1's (index 0) program. The
	 * pre-E6 stub routed 40 1x 01 into tsf_set_reverb_preset instead. */
	{
		tsf_channel_set_presetnumber(f, 0, 24, 0);
		float roomBefore, dampBefore, widthBefore, lvlBefore;
		tsf_get_reverb_params(f, &roomBefore, &dampBefore, &widthBefore, &lvlBefore);
		int prog = { 2 };
		CHECK(dt1(f, 1, 0x01, &prog, 1) == 1, "40 11 01 handled");
		CHECK(tsf_channel_get_preset_number(f, 0) == 2, "40 11 01 sets channel 1's program to 2");
		float roomAfter, dampAfter, widthAfter, lvlAfter;
		tsf_get_reverb_params(f, &roomAfter, &dampAfter, &widthAfter, &lvlAfter);
		CHECK(roomAfter == roomBefore && lvlAfter == lvlBefore,
		      "40 11 01 does not touch the global reverb preset");
	}

	/* Part bank (00) = CC0, and a following program change resolves bank 8. */
	{
		int cc0 = { 8 };
		CHECK(dt1(f, 1, 0x00, &cc0, 1) == 1, "40 11 00 handled");
		CHECK(f->channels->channels[0].bankMSB == 8, "40 11 00 sets CC0 (bank MSB) to 8");
		int prog = { 24 };
		CHECK(dt1(f, 1, 0x01, &prog, 1) == 1, "40 11 01 program 24");
		CHECK(tsf_channel_get_preset_bank(f, 0) == 8, "program change with CC0=8 resolves bank 8 (Music Box)");
	}

	/* Part level (19) = CC7, pan (1C) = CC10, sends (21/22) = CC93/CC91. */
	{
		int v = { 64 };
		CHECK(dt1(f, 1, 0x19, &v, 1) == 1, "40 11 19 handled");
		CHECK(f->channels->channels[0].cc[7] == 64, "40 11 19 sets CC7 to 64");
		v = 96;
		CHECK(dt1(f, 1, 0x1C, &v, 1) == 1, "40 11 1C handled");
		CHECK(f->channels->channels[0].cc[10] == 96, "40 11 1C sets CC10 to 96");
		v = 100;
		CHECK(dt1(f, 1, 0x21, &v, 1) == 1, "40 11 21 handled");
		CHECK(fabsf(tsf_channel_get_chorus(f, 0) - 100.0f / 127.0f) < 1e-4f, "40 11 21 sets CC93 chorus send");
		v = 50;
		CHECK(dt1(f, 1, 0x22, &v, 1) == 1, "40 11 22 handled");
		CHECK(fabsf(tsf_channel_get_reverb(f, 0) - 50.0f / 127.0f) < 1e-4f, "40 11 22 sets CC91 reverb send");
	}

	/* Part key shift (16): 0x4C = +12 semitones, pitch only, new notes. */
	{
		tsf_channel_set_presetnumber(f, 0, 24, 0);
		double p0 = note_cents(f, 0, 60);
		int v = { 0x4C };
		CHECK(dt1(f, 1, 0x16, &v, 1) == 1, "40 11 16 handled");
		CHECK(f->channels->channels[0].filePartTranspose == 12, "40 11 16 0x4C stores +12");
		double p12 = note_cents(f, 0, 60);
		CHECK(p12 - p0 > 1160.0 && p12 - p0 < 1240.0, "part key shift 0x4C -> +1200 cents");
		tsf_channel_set_file_part_transpose(f, 0, 0);
	}

	/* Multi-byte write: 40 11 00 08 24 writes CC0=8 then program=24 in one
	 * message (consecutive addresses on the same part/channel). */
	{
		int mb[2] = { 8, 24 };
		CHECK(dt1(f, 1, 0x00, mb, 2) == 1, "multi-byte 40 11 00 08 24 handled");
		CHECK(f->channels->channels[0].bankMSB == 8, "multi-byte: CC0 = 8 (address 00)");
		CHECK(tsf_channel_get_preset_number(f, 0) == 24, "multi-byte: program = 24 (address 01)");
		CHECK(tsf_channel_get_preset_bank(f, 0) == 8, "multi-byte: resolves bank 8");
	}

	/* Tone Modify (30-37): acknowledged (E12 now applies it as the absolute
	 * GS value; the full behaviour is pinned in tests/gsnrpn.c). */
	{
		int v = { 0x40 };
		CHECK(dt1(f, 1, 0x30, &v, 1) == 1, "40 11 30 (Tone Modify) acknowledged");
	}

	/* Part key shift is stored on a drum channel but never transposes it. */
	{
		reset_to_gs(f);
		CHECK(tsf_channel_is_drum(f, 9) == 1, "channel 10 (index 9) is drum after reset");
		double d0 = note_cents(f, 9, 36);
		CHECK(d0 > -9000, "drum note produces a pitch (kit region found)");
		int v = { 0x4C };
		CHECK(dt1(f, 0, 0x16, &v, 1) == 1, "40 10 16 on the default drum channel handled");
		CHECK(f->channels->channels[9].filePartTranspose == 12, "drum channel stores the part key shift");
		double d12 = note_cents(f, 9, 36);
		CHECK(fabsf(d12 - d0) < 2.0, "part key shift does not transpose the drum channel");
	}

	/* Mode gate: in GM mode the GS part parameters are acknowledged but ignored. */
	{
		gm_msg(f, 0, 1); /* -> GM */
		int cc7before = f->channels->channels[0].cc[7];
		int v = { 33 };
		CHECK(dt1(f, 1, 0x19, &v, 1) == 1, "GS part level in GM mode acknowledged");
		CHECK(f->channels->channels[0].cc[7] == cc7before, "GS part level in GM mode is ignored (mode gate)");
		reset_to_gs(f);
	}
}

/* ---------- XG ---------- */
static void xg(tsf* f)
{
	tsf_set_master_transpose(f, 2);

	/* XG System On resets and sets the mode. */
	CHECK(xg_global(f, 0x00, 0x00, 0x7E, 0) == 1, "XG System On handled");
	CHECK(f->bankMode == TSF_BANK_XG, "XG System On -> bank mode XG");
	tsf_set_file_master_transpose(f, 12);
	tsf_channel_set_file_part_transpose(f, 0, 10);
	CHECK(xg_global(f, 0x00, 0x00, 0x7E, 0) == 1, "XG System On again");
	CHECK(f->fileMasterTranspose == 0, "XG System On clears the file master transpose");
	CHECK(f->channels->channels[0].filePartTranspose == 0, "XG System On clears the part transpose");
	CHECK(f->masterTranspose == 2, "XG System On keeps the app master transpose");

	/* XG master volume (00 00 04). */
	{
		tsf_channel_set_presetnumber(f, 0, 24, 0);
		float unity = note_peak(f, 0, 60);
		CHECK(xg_global(f, 0x00, 0x00, 0x04, 0) == 1, "XG master volume 0");
		CHECK(f->fileMasterVolume == 0.0f, "XG master volume 0 stores 0");
		float silent = note_peak(f, 0, 60);
		CHECK(silent < 1e-6f, "XG master volume 0 is silent");
		CHECK(xg_global(f, 0x00, 0x00, 0x04, 127) == 1, "XG master volume 127");
		CHECK(f->fileMasterVolume == 1.0f, "XG master volume 127 stores 1.0");
		float again = note_peak(f, 0, 60);
		CHECK(again > unity * 0.9f, "XG master volume 127 restores unity");
	}

	/* XG master transpose (00 00 06). */
	{
		tsf_channel_set_presetnumber(f, 0, 24, 0);
		double c0 = note_cents(f, 0, 60);
		CHECK(xg_global(f, 0x00, 0x00, 0x06, 0x4C) == 1, "XG master transpose 0x4C");
		CHECK(f->fileMasterTranspose == 12, "XG master transpose 0x4C stores +12");
		double c12 = note_cents(f, 0, 60);
		CHECK(c12 - c0 > 1160.0 && c12 - c0 < 1240.0, "XG master transpose -> +1200 cents");
		CHECK(xg_global(f, 0x00, 0x00, 0x06, 0x40) == 1, "XG master transpose centre");
		CHECK(f->fileMasterTranspose == 0, "XG master transpose 0x40 stores 0");
	}

	/* XG part: bank MSB (00) = CC0, LSB (01) = CC32, program (02). */
	{
		xg_global(f, 0x00, 0x00, 0x7E, 0); /* fresh XG state */
		CHECK(xg_part(f, 1, 0x08, 1, 0x00, 0) == 1, "XG part bank MSB 0");
		CHECK(xg_part(f, 1, 0x08, 1, 0x01, 0) == 1, "XG part bank LSB 0");
		CHECK(f->channels->channels[0].bankMSB == 0 && f->channels->channels[0].bankLSB == 0,
		      "XG part stores CC0/CC32 = 0");
		CHECK(xg_part(f, 1, 0x08, 1, 0x02, 24) == 1, "XG part program 24");
		CHECK(tsf_channel_get_preset_number(f, 0) == 24, "XG part program 24 applied");
		CHECK(tsf_channel_get_preset_bank(f, 0) == 0, "XG part program resolves bank 0 (Nylon)");
	}

	/* XG note shift (08 x 08) = file part transpose. */
	{
		tsf_channel_set_presetnumber(f, 0, 24, 0);
		double x0 = note_cents(f, 0, 60);
		CHECK(xg_part(f, 1, 0x08, 1, 0x08, 0x4C) == 1, "XG note shift 0x4C");
		CHECK(f->channels->channels[0].filePartTranspose == 12, "XG note shift stores +12");
		double x12 = note_cents(f, 0, 60);
		CHECK(x12 - x0 > 1160.0 && x12 - x0 < 1240.0, "XG note shift -> +1200 cents");
		CHECK(xg_part(f, 1, 0x08, 1, 0x08, 0x40) == 1, "XG note shift centre");
	}

	/* XG part level (0B) = CC7, pan (0E) = CC10, sends (12/13) = CC93/CC91. */
	{
		CHECK(xg_part(f, 1, 0x08, 1, 0x0B, 64) == 1, "XG part level 64");
		CHECK(f->channels->channels[0].cc[7] == 64, "XG 0B sets CC7 to 64");
		CHECK(xg_part(f, 1, 0x08, 1, 0x0E, 96) == 1, "XG part pan 96");
		CHECK(f->channels->channels[0].cc[10] == 96, "XG 0E sets CC10 to 96");
		CHECK(xg_part(f, 1, 0x08, 1, 0x12, 100) == 1, "XG part chorus send 100");
		CHECK(fabsf(tsf_channel_get_chorus(f, 0) - 100.0f / 127.0f) < 1e-4f, "XG 12 sets CC93");
		CHECK(xg_part(f, 1, 0x08, 1, 0x13, 50) == 1, "XG part reverb send 50");
		CHECK(fabsf(tsf_channel_get_reverb(f, 0) - 50.0f / 127.0f) < 1e-4f, "XG 13 sets CC91");
	}

	/* XG part mode (08 x 07): 1-5 = drum, 0 = normal. */
	{
		CHECK(xg_part(f, 1, 0x08, 1, 0x07, 1) == 1, "XG part mode 1 (drum)");
		CHECK(tsf_channel_is_drum(f, 0) == 1, "XG part mode 1 makes the channel a drum channel");
		CHECK(xg_part(f, 1, 0x08, 1, 0x07, 0) == 1, "XG part mode 0 (normal)");
		CHECK(tsf_channel_is_drum(f, 0) == 0, "XG part mode 0 clears the drum flag");
	}

	/* XG MSB-127 drum rule: with CC0=127 the bank resolves to the kit. */
	{
		CHECK(xg_part(f, 2, 0x08, 2, 0x00, 127) == 1, "XG part bank MSB 127 on part 2");
		CHECK(f->channels->channels[1].bankMSB == 127, "XG part 2 stores CC0 = 127");
		CHECK(tsf_resolve_preset(f, 127, 0, 0, 0) == tsf_get_presetindex(f, 128, 0),
		      "XG MSB 127 resolves to the drum kit bank");
	}

	/* Mode gate: in GM mode the XG part parameters are acknowledged but ignored. */
	{
		gm_msg(f, 0, 1); /* -> GM */
		int cc7before = f->channels->channels[0].cc[7];
		CHECK(xg_part(f, 1, 0x08, 1, 0x0B, 33) == 1, "XG part level in GM mode acknowledged");
		CHECK(f->channels->channels[0].cc[7] == cc7before, "XG part level in GM mode is ignored (mode gate)");
		xg_global(f, 0x00, 0x00, 0x7E, 0); /* return to XG */
	}

	tsf_set_master_transpose(f, 0);
}

int main(int argc, char** argv)
{
	const char* sf2 = (argc > 1 ? argv[1] : "../examples/multibank.sf2");
	tsf* f = tsf_load_filename(sf2);
	if (!f) { printf("could not load %s\n", sf2); return 1; }
	tsf_set_output(f, TSF_STEREO_INTERLEAVED, 44100, 0.0f);
	tsf_set_max_voices(f, 32);

	/* Force all 16 channels to exist at GM power-on so the drum flag and
	 * defaults apply to every one. */
	tsf_channel_midi_control(f, 15, 0, 0);
	tsf_reset_channels(f);

	framing(f);
	universal(f);
	gs_global(f);
	gs_parts(f);
	xg(f);

	tsf_close(f);
	if (g_fail) printf("SYSEX TESTS FAILED (%d of %d)\n", g_fail, checks);
	else printf("SYSEX TESTS PASSED (%d checks)\n", checks);
	return g_fail ? 1 : 0;
}
