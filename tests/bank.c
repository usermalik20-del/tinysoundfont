/* E5 regression tests: bank selection, drum channels and program change.
 *
 * Uses the multi-bank fixture (examples/multibank.sf2) which contains BOTH
 * (bank 0, program 24) and (bank 8, program 24), so bank selection is
 * observable. Covers:
 *  - "prove it first": GS CC0=8/CC32=0 then program 24 selects the bank-8
 *    preset (before E5 the bank select was (CC0<<7)|CC32 = 1024, which has no
 *    preset, so it fell back to bank 0).
 *  - The bank-mode table (GS melodic = MSB only) via the pure tsf_resolve_preset.
 *  - Melodic fallback: exact (bank, program) -> (0, program) -> keep current.
 *  - Drum-channel resolution returns -1 when the font has no bank-128 kit.
 *  - tsf_channel_program_change applies the mode + CC0/CC32 + drum flag and
 *    keeps the current preset when nothing resolves.
 *  - tsf_set_bank_mode / tsf_lock_bank_mode, and mode clamping.
 *  - Drum flag accessors and the channel-10 default.
 */
#include <assert.h>
#include <stdio.h>
#define TSF_IMPLEMENTATION
#include "../tsf.h"

static int g_fail = 0;
#define CHECK(cond, msg) do { \
	if (cond) printf("ok: %s\n", msg); \
	else { printf("FAIL: %s\n", msg); g_fail++; } \
} while (0)

int main(int argc, char** argv)
{
	const char* sf2 = (argc > 1 ? argv[1] : "../examples/multibank.sf2");
	tsf* f = tsf_load_filename(sf2);
	if (!f) { printf("could not load %s\n", sf2); return 1; }

	/* The fixture has (bank 0, prog 24) and (bank 8, prog 24), distinct. */
	int i0 = tsf_get_presetindex(f, 0, 24);   /* bank 0, prog 24 (Nylon) */
	int i8 = tsf_get_presetindex(f, 8, 24);   /* bank 8, prog 24 (Music Box) */
	int i21 = tsf_get_presetindex(f, 0, 21);  /* bank 0, prog 21 (Accordion) */
	int i8_21 = tsf_get_presetindex(f, 8, 21);
	CHECK(i0 >= 0, "fixture has a bank 0 / program 24 preset");
	CHECK(i8 >= 0, "fixture has a bank 8 / program 24 preset");
	CHECK(i0 != i8, "bank 0 and bank 8 program 24 are distinct presets");
	CHECK(i21 >= 0 && i8_21 == -1, "program 21 exists in bank 0 only (fallback target)");

	/* Default mode is GS. */
	CHECK(f->bankMode == TSF_BANK_GS, "default bank mode is GS");

	/* Prove it first: GS CC0=8/CC32=0 then program 24 -> bank 8. */
	tsf_channel_set_presetindex(f, 0, i0);
	tsf_channel_midi_control(f, 0, 0, 8);
	tsf_channel_midi_control(f, 0, 32, 0);
	int rc = tsf_channel_program_change(f, 0, 24);
	CHECK(rc == 1, "GS program change succeeds");
	CHECK(f->channels->channels[0].presetIndex == (unsigned short)i8,
	      "GS CC0=8 -> bank 8 (not the mode-agnostic 1024)");

	/* GS melodic uses the MSB only; the LSB is ignored. */
	CHECK(tsf_resolve_preset(f, 8, 5, 24, 0) == i8, "GS ignores the bank LSB");
	CHECK(tsf_resolve_preset(f, 0, 0, 24, 0) == i0, "GS with no CC0 stays in bank 0");

	/* Melodic fallback: exact (bank, prog) missing -> (0, prog). */
	CHECK(tsf_resolve_preset(f, 8, 0, 21, 0) == i21, "GS falls back to bank 0 for a missing bank preset");

	/* GM: melodic bank is always 0 regardless of CC0/CC32. */
	tsf_set_bank_mode(f, TSF_BANK_GM);
	CHECK(tsf_resolve_preset(f, 8, 5, 24, 0) == i0, "GM melodic ignores the bank (always 0)");
	tsf_set_bank_mode(f, TSF_BANK_GS);

	/* Mode lock: once locked, tsf_set_bank_mode is ignored. */
	tsf_lock_bank_mode(f, 1);
	tsf_set_bank_mode(f, TSF_BANK_MMA);
	CHECK(f->bankMode == TSF_BANK_GS, "locked mode ignores tsf_set_bank_mode");
	tsf_lock_bank_mode(f, 0);

	/* Invalid mode is clamped to GS. */
	tsf_set_bank_mode(f, 99);
	CHECK(f->bankMode == TSF_BANK_GS, "invalid bank mode is clamped to GS");
	tsf_set_bank_mode(f, -1);
	CHECK(f->bankMode == TSF_BANK_GS, "negative bank mode is clamped to GS");

	/* Keep current: a program that exists in no bank leaves the preset as-is.
	 * prog 130 exists nowhere in the font. */
	tsf_channel_set_presetindex(f, 1, i0);
	tsf_channel_midi_control(f, 1, 0, 8);   /* GS bank 8 */
	int rc2 = tsf_channel_program_change(f, 1, 130);
	CHECK(rc2 == 0, "unresolvable program change returns 0");
	CHECK(f->channels->channels[1].presetIndex == (unsigned short)i0,
	      "unresolvable program change keeps the current preset");

	/* Drum flag accessors + the channel-10 default. */
	CHECK(tsf_channel_is_drum(f, 9) == 1, "channel 10 (index 9) is a drum channel by default");
	CHECK(tsf_channel_is_drum(f, 0) == 0, "channel 1 is melodic by default");
	CHECK(tsf_channel_set_drum(f, 0, 1) == 1, "tsf_channel_set_drum returns 1");
	CHECK(tsf_channel_is_drum(f, 0) == 1, "channel 0 is a drum channel after set_drum(1)");
	tsf_channel_set_drum(f, 0, 0);
	CHECK(tsf_channel_is_drum(f, 0) == 0, "channel 0 is melodic again after set_drum(0)");

	/* resolve_preset is pure: it does not touch any channel. */
	unsigned short before = f->channels->channels[0].presetIndex;
	tsf_resolve_preset(f, 8, 0, 24, 0);
	tsf_resolve_preset(f, 8, 0, 24, 1);
	CHECK(f->channels->channels[0].presetIndex == before, "tsf_resolve_preset has no channel side effects");

	/* Drum resolution: this font has no bank-128 kit, so a drum resolve
	 * returns -1 (the caller then keeps the current preset). */
	CHECK(tsf_resolve_preset(f, 8, 0, 5, 1) == -1, "drum resolve returns -1 when the font has no bank-128 kit");
	/* A drum-channel program change with no kit keeps the current preset. */
	tsf_channel_set_presetindex(f, 2, i0);
	tsf_channel_set_drum(f, 2, 1);
	CHECK(tsf_channel_program_change(f, 2, 5) == 0, "drum program change with no kit returns 0");
	CHECK(f->channels->channels[2].presetIndex == (unsigned short)i0,
	      "drum program change with no kit keeps the current preset");

	tsf_close(f);
	printf(g_fail ? "BANK TESTS FAILED (%d)\n" : "BANK TESTS PASSED\n", g_fail);
	return g_fail ? 1 : 0;
}
