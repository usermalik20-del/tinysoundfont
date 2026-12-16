#!/usr/bin/env bash
# Hardening test suite for tsf.h / tml.h.
#
# The compiler defaults to gcc; set CC=clang for clang, or CC="gcc -m32" for a
# 32 bit build. Set STBVORBIS=/path/to/stb_vorbis.c to compile the SF3 / Ogg
# Vorbis path as well. Set TSF_SKIP_SAN=1 to skip the sanitizer lanes (used on
# hosts where libasan/libubsan cannot be linked); every skipped lane prints
# SKIPPED so the log never implies coverage it did not have. Set TSF_OPT to
# change the optimization level of the non-sanitizer lanes (default -O2).
#
# Baselines: a lane compares its rendered audio hash against
# tests/baselines/<arch>-<compiler>-<opt><suffix>.txt. When the file is missing
# the lane prints RECORD and passes on a developer machine, but under CI=true it
# fails unless TSF_RECORD_BASELINE=1 is set, so a lane can never go green on a
# baseline that does not exist. See baselines/README.md.
set -euo pipefail
cd "$(dirname "$0")"
SF2=../examples/florestan-subset.sf2
MID=../examples/venture.mid
CC=${CC:-gcc}
CCNAME=$(basename "${CC%% *}")
OPT=${TSF_OPT:--O2}
SAN="-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined"
export ASAN_OPTIONS=detect_leaks=1:allocator_may_return_null=1
SF3FLAGS=""
if [ -n "${STBVORBIS:-}" ]; then
	# Including stb_vorbis.c defines STB_VORBIS_INCLUDE_STB_VORBIS_H, which makes tsf.h
	# compile its SF3 / Ogg Vorbis path instead of only the raw PCM path.
	SF3FLAGS="-include $STBVORBIS"
	echo "SF3/Ogg Vorbis path enabled ($STBVORBIS)"
fi

# Compile a sanitiser binary. A failed compile is fatal: an unbuildable header
# must never leave a lane green. Only an explicit TSF_SKIP_SAN=1 skips the lane,
# and every skip prints SKIPPED so the log cannot imply coverage it never had.
san_ready() { # san_ready <output> <source>
	if [ -n "${TSF_SKIP_SAN:-}" ]; then
		echo "SKIPPED (TSF_SKIP_SAN=1): $2"
		return 1
	fi
	if ! $CC $SAN $SF3FLAGS -I.. -o "$1" "$2" -lm; then
		echo "FAILED to compile the sanitizer lane: $2"
		exit 1
	fi
	return 0
}

# Compare the audio hash against the committed baseline; a missing baseline is
# only tolerated outside CI or when the operator asked to record one.
# TSF_SKIP_BASELINE=1 makes a mismatch a warning instead of a failure (used by
# the x86 CI lanes: the app targets arm64-v8a/armeabi-v7a only, so the ARM
# lanes carry the hard baseline gate; x86 drift is reported but non-blocking).
check_baseline() { # check_baseline <hash>
	local hash=$1 expect
	echo "audio hash: $hash"
	if [ -f "$BASELINE" ]; then
		expect=$(cat "$BASELINE")
		if [ "$hash" != "$expect" ]; then
			if [ "${TSF_SKIP_BASELINE:-}" = "1" ]; then
				echo "WARNING: audio hash $hash differs from baseline $BASELINE ($expect) - TSF_SKIP_BASELINE=1, informational only, continuing"
			else
				echo "audio hash $hash differs from baseline $BASELINE ($expect)"
				exit 1
			fi
		else
			echo "audio hash matches baseline $BASELINE"
		fi
	elif [ "${CI:-}" = "true" ] && [ -z "${TSF_RECORD_BASELINE:-}" ]; then
		echo "missing baseline $BASELINE in CI (set TSF_RECORD_BASELINE=1 to record)"
		exit 1
	else
		echo "RECORD: $BASELINE does not exist yet - audio hash is $hash"
	fi
}

ARCH=$(uname -m)
BASELINE="baselines/${ARCH}-${CCNAME}-${OPT#-}${TSF_BASELINE_SUFFIX:-}.txt"

echo "[ 1/10] regression: audio output of a valid SoundFont"
$CC $OPT $SF3FLAGS -I.. -o /tmp/tsf_regress regress.c -lm
REGRESS_OUT=$(/tmp/tsf_regress $SF2)
echo "$REGRESS_OUT"
HASH=$(echo "$REGRESS_OUT" | sed -n 's/.*hash: \([0-9a-f]*\).*/\1/p')
if [ -z "$HASH" ]; then echo "regression produced no audio hash"; exit 1; fi
check_baseline "$HASH"

echo "[ 2/10] fuzz: 4000 corrupted SoundFonts under ASan+UBSan"
if san_ready /tmp/tsf_fuzz fuzz.c; then ASAN_OPTIONS=detect_leaks=0:allocator_may_return_null=1 /tmp/tsf_fuzz $SF2 4000; fi

echo "[ 3/10] allocation-failure injection (SoundFont loader) with leak checking"
if san_ready /tmp/tsf_oom oom.c; then /tmp/tsf_oom $SF2; fi

echo "[ 4/10] voice limit: a new note must still get a voice"
$CC -O1 $SF3FLAGS -I.. -o /tmp/tsf_steal steal.c -lm
/tmp/tsf_steal $SF2

echo "[ 5/10] fuzz: 4000 corrupted MIDI files under ASan+UBSan (valid-file hash f5b1513f9f7e8e13)"
if san_ready /tmp/tml_fuzz tmlfuzz.c; then ASAN_OPTIONS=detect_leaks=0:allocator_may_return_null=1 /tmp/tml_fuzz $MID 4000; fi

echo "[ 6/10] allocation-failure injection (MIDI loader) with leak checking"
if san_ready /tmp/tml_oom tmloom.c; then /tmp/tml_oom $MID; fi

echo "[ 7/10] modulators: file records, SF2 defaults, mod wheel and channel pressure"
$CC $OPT $SF3FLAGS -I.. -o /tmp/tsf_mod mod.c -lm
/tmp/tsf_mod $SF2

echo "[ 7b] modfull: SF2.04 rekey, complete sources/targets, GM2 flag"
$CC $OPT $SF3FLAGS -I.. -o /tmp/tsf_modfull modfull.c -lm
/tmp/tsf_modfull $SF2

echo "[ 7c] gsnrpn: GS Tone Modify + drum NRPNs (E12)"
$CC $OPT $SF3FLAGS -I.. -o /tmp/tsf_gsnrpn gsnrpn.c -lm
/tmp/tsf_gsnrpn $SF2

echo "[ 7d] zerocopy: smpl probe, external PCM16 load, sample ranges (E14)"
$CC $OPT $SF3FLAGS -I.. -o /tmp/tsf_zerocopy zerocopy.c -lm
/tmp/tsf_zerocopy $SF2

echo "[ 8/10] effects: chorus / reverb stage, sends and CC91 / CC93"
$CC $OPT $SF3FLAGS -I.. -o /tmp/tsf_fx fx.c -lm
/tmp/tsf_fx $SF2

echo "[ 9/10] realtime: rendering performs no allocation after setup"
$CC $OPT $SF3FLAGS -I.. -o /tmp/tsf_realtime realtime.c -lm
/tmp/tsf_realtime $SF2

echo "[10/10] threads: tsf_playback serializes render and control threads"
$CC $OPT $SF3FLAGS -I.. -pthread -o /tmp/tsf_thread thread.c -lm
/tmp/tsf_thread $SF2

if [ -n "${STBVORBIS:-}" ] && ls data/*.sf3 >/dev/null 2>&1; then
	FIXTURE=$(ls data/*.sf3 | head -1)
	echo "[extra] SF3 fixture: $FIXTURE"
	$CC $OPT $SF3FLAGS -I.. -o /tmp/tsf_sf3fix sf3fix.c -lm
	/tmp/tsf_sf3fix "$FIXTURE"
fi
echo "[extra] PCM16 storage and exact float-backed rendering equivalence"
$CC $OPT $SF3FLAGS -I.. -o /tmp/tsf_pcm16 pcm16.c -lm
/tmp/tsf_pcm16 $SF2
if san_ready /tmp/tsf_pcm16_san pcm16.c; then /tmp/tsf_pcm16_san $SF2; fi
echo "[extra] controller reset, sustain and preset/instrument modulators"
$CC $OPT $SF3FLAGS -I.. -o /tmp/tsf_controllers controllers.c -lm
/tmp/tsf_controllers $SF2
if san_ready /tmp/tsf_controllers_san controllers.c; then /tmp/tsf_controllers_san $SF2; fi
echo "[extra] LFO shape and frequency: SF2 triangles, default 8.176 Hz"
$CC $OPT $SF3FLAGS -I.. -o /tmp/tsf_lfo lfo.c -lm
/tmp/tsf_lfo $SF2
if san_ready /tmp/tsf_lfo_san lfo.c; then /tmp/tsf_lfo_san $SF2; fi
echo "[extra] resets: GM power-on and CC121 that follow MIDI (E3)"
$CC $OPT $SF3FLAGS -I.. -o /tmp/tsf_resets resets.c -lm
/tmp/tsf_resets $SF2
if san_ready /tmp/tsf_resets_san resets.c; then /tmp/tsf_resets_san $SF2; fi

echo "[extra] bank select, drum channels and program change (E5)"
$CC $OPT $SF3FLAGS -I.. -o /tmp/tsf_bank bank.c -lm
/tmp/tsf_bank ../examples/multibank.sf2 $SF2
if san_ready /tmp/tsf_bank_san bank.c; then /tmp/tsf_bank_san ../examples/multibank.sf2 $SF2; fi
echo "[extra] transpose, tune and user gain layers (E4)"
$CC $OPT $SF3FLAGS -I.. -o /tmp/tsf_transpose transpose.c -lm
/tmp/tsf_transpose $SF2
if san_ready /tmp/tsf_transpose_san transpose.c; then /tmp/tsf_transpose_san $SF2; fi
echo "[extra] SysEx: Universal / GS DT1 / XG (E6)"
$CC $OPT $SF3FLAGS -I.. -o /tmp/tsf_sysex sysex.c -lm
/tmp/tsf_sysex ../examples/multibank.sf2
if san_ready /tmp/tsf_sysex_san sysex.c; then /tmp/tsf_sysex_san ../examples/multibank.sf2; fi
echo "[extra] level curves: SF2/FluidSynth velocity, CC7/CC11, initial attenuation (E8)"
$CC $OPT $SF3FLAGS -I.. -o /tmp/tsf_levels levels.c -lm
/tmp/tsf_levels $SF2
if san_ready /tmp/tsf_levels_san levels.c; then /tmp/tsf_levels_san $SF2; fi
echo "[extra] portamento per MIDI (E7)"
$CC $OPT $SF3FLAGS -I.. -o /tmp/tsf_portamento portamento.c -lm
/tmp/tsf_portamento $SF2
if san_ready /tmp/tsf_portamento_san portamento.c; then /tmp/tsf_portamento_san $SF2; fi

echo "[extra] same-note retrigger and weighted voice stealing (E9)"
$CC $OPT $SF3FLAGS -I.. -o /tmp/tsf_retrigger retrigger.c -lm
/tmp/tsf_retrigger $SF2
if san_ready /tmp/tsf_retrigger_san retrigger.c; then /tmp/tsf_retrigger_san $SF2; fi

echo "[extra] effect buses: per-voice sends, Freeverb, pre-delay, GS/XG macros (E10)"
$CC $OPT $SF3FLAGS -I.. -o /tmp/tsf_effects2 effects2.c -lm
/tmp/tsf_effects2 $SF2
if san_ready /tmp/tsf_effects2_san effects2.c; then /tmp/tsf_effects2_san $SF2; fi
echo "[extra] output limiter: stereo-linked peak limiter, off by default (E13)"
$CC $OPT $SF3FLAGS -I.. -o /tmp/tsf_limiter limiter.c -lm
/tmp/tsf_limiter $SF2
if san_ready /tmp/tsf_limiter_san limiter.c; then /tmp/tsf_limiter_san $SF2; fi
echo "[extra] lazy sample loading: bit-exact eager parity (memory + file mapping)"
$CC $OPT $SF3FLAGS -I.. -o /tmp/tsf_lazy lazy.c -lm
/tmp/tsf_lazy $SF2
if san_ready /tmp/tsf_lazy_san lazy.c; then /tmp/tsf_lazy_san $SF2; fi
echo "[extra] perf: render cost per 512-frame block at 32/64/128 voices (E15, report only)"
$CC $OPT $SF3FLAGS -I.. -o /tmp/tsf_perf perf.c -lm
/tmp/tsf_perf $SF2
echo "ALL TESTS PASSED"
