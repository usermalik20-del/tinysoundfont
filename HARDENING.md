# Hardening changes (on top of TinySoundFont v0.9)

Only `tsf.h` and `tml.h` changed. The API is unchanged. For a valid SoundFont / MIDI file the output is
bit-identical to upstream (verified by a hash over all presets and the channel API).
Run `tests/run-tests.sh` to reproduce every check (needs gcc with ASan/UBSan).

## tsf.h
Loader (corrupt or hostile .sf2 files):
- A SoundFont with fewer than 2 preset headers made `presetNum` negative -> huge allocation / crash. Now rejected.
- Preset / instrument / bag / generator index chains are clamped to their tables and forced monotonic before use
  (previously heap buffer overflows, confirmed with AddressSanitizer on the original header). Valid fonts are untouched.
- The terminal instrument record can no longer be referenced as an instrument; sample IDs are bounds-checked.
- Regions whose sample start is not before their end are dropped; loop points are clamped to the sample data.
- Short reads of hydra tables / sample data are detected (previously uninitialized data was used silently).
- A repeated hydra chunk no longer leaks the first copy; allocation size math is overflow-checked.
- RIFF reader: 32-bit overflow in the size check fixed, LIST chunks smaller than 4 bytes rejected.
- Memory/stdio streams: skip() overflow fixed, negative buffer size rejected, huge fseek counts handled on 32-bit `long`.
- Sample buffer gets one zero padding sample (linear interpolation read one float past the end on the last sample).
- Presets with zero regions no longer fail the whole load on platforms where malloc(0) returns NULL.

Runtime:
- tsf_note_on: an out-of-memory during voice growth left `voiceNum` too large (later out-of-bounds access). Fixed.
- tsf_note_on: velocity is clamped/NaN-safe before the short conversion.
- With tsf_set_max_voices, a new note is no longer silently dropped when every voice is busy: the oldest voice is
  stolen. Define `TSF_NO_VOICE_STEALING` to get the old behaviour.
- tsf_copy: the copy no longer inherits `maxVoiceNum` without owning any voices (that silently muted every note).
- tsf_render_*: negative sample counts are ignored (previously a huge memset).
- Channels: negative / absurd channel numbers rejected, MIDI controller values clamped to 0..127, NULL-channels
  dereference in tsf_channel_note_off removed, signed-shift UB removed.

## tml.h
- Out-of-memory while growing the message array lost the array and crashed later (SEGV confirmed on the original). Fixed.
- Unchecked malloc of the track table / track buffer.
- Header check used `&&` where `||` was needed (a division of 0 produced an infinite tempo factor).
- A bad sysex/meta length could move the read pointer backwards or overflow the pointer; now bounds-checked.
- Millisecond conversion no longer overflows `int`; signed shift UB removed.

## Not changed / not verified
- The SF3 / Ogg Vorbis path (needs stb_vorbis) only received the padding-sample change; it is not covered by the tests.
- 32-bit builds could not be tested *on this device*; CI runs a `gcc -m32` x86 lane and an ARMv7 cross build under qemu, so the 32-bit-only overflow guards (gated on `__SIZEOF_SIZE_T__ == 4`) are now exercised there.
- Thread safety is unchanged: note_on/note_off and render still need external locking (see the header notes).
- Sound quality items (interpolation, filter, modulators, chorus/reverb sends) are not part of this change.

## Follow-up changes in this fork (after the original hardening patch)

- The internal stream helpers were called through function pointers cast to a different type.
  Calling a function through an incompatible function-pointer type is undefined behaviour and
  clang's UBSan reports it on every load. The helpers now take `void* data` and are assigned
  without casts; `struct tsf_stream` / `struct tml_stream` and the public API are unchanged.
- The voice iterators computed `f->voices + f->voiceNum` while `f->voices` was still NULL.
  Adding zero to a null pointer is undefined behaviour, reported by UBSan whenever a font is
  rendered before the first note. The end pointer is now derived only when the voice array exists.
- Fresh voice slots (the `tsf_set_max_voices` pre-allocation and the +4 growth realloc)
  carried heap garbage, and `playingChannel` was only written by `setupVoice` after
  `apply_modulators` had already read it. Channel notes resolved their channel from garbage:
  on a fresh mmap that is 0 so they worked, but reallocated growth chunks kept stale values
  that changed the rendered audio and could steer note-off / sustain scans at the wrong
  channel. Both allocation sites now zero their slots, and `playingChannel` is assigned in
  the common setup before the modulator pass (channel notes take the caller's channel,
  direct notes belong to none). `tests/mod.c` now plays through the channel API, matching
  how it is meant to be used.
- Because of that fix (and the SF2 LFO triangle change below), the committed aarch64 audio
  baselines were re-recorded: the old values had pinned environment-specific garbage.
  `aarch64-gcc-O2-local` is now `5afbf34b0051aa20` and `aarch64-gcc-O0-local` is
  `b285dba62081532c`; both are deterministic across build directories. The stale
  suffix-less `aarch64-gcc-O0.txt` was removed.
- `tests/run-tests.sh` honours `$CC`; CI runs the suite with gcc and with clang, both under
  AddressSanitizer + UndefinedBehaviorSanitizer with leak checking. The suite runs under
  `set -euo pipefail` and treats every failure as fatal: compile and run are separate commands, so a
  header that does not compile fails the *first* lane instead of printing errors and continuing, and a
  sanitizer lane that cannot compile fails the run unless `TSF_SKIP_SAN=1` was set explicitly (each skip
  prints `SKIPPED (TSF_SKIP_SAN=1)` so a log cannot imply coverage it did not have). Under `CI=true` a
  missing audio baseline fails the lane; `TSF_RECORD_BASELINE=1` (workflow input `record_baseline`)
  prints `RECORD` instead, and `tests/baselines/record-from-log.py` turns those lines into baseline files.
  See `tests/baselines/README.md`.
- Baseline gate policy (owner decision, 2026-12-16): the app targets
  arm64-v8a/armeabi-v7a only, so the **ARM64 and ARMv7 lanes carry the hard
  baseline gate**. The four x86 lanes (ASan gcc/clang, ASan gcc SF3, 32-bit)
  set `TSF_SKIP_BASELINE=1`: a hash mismatch prints a `WARNING` and continues
  (informational), while every other check — ASan/UBSan, fuzz, allocation
  injection, all functional tests — still fails the lane as before. The x86
  baseline files are kept so the warning has something to compare against; a
  mismatch there is still a signal worth a look, just not a merge blocker.
- The gcc CI job asserts the valid-font audio hash against the upstream v0.9 reference
  (`d77c557477edc394`) and the valid-MIDI message hash against `f5b1513f9f7e8e13`, so a silent
  change in audio output or MIDI parsing fails the build instead of only being printed.
- The padding sample that was added to the sample buffer is now only allocated after an
  overflow check that also holds on 64-bit builds: `resNum + 1` was evaluated in 32-bit
  arithmetic on the SF3 / Ogg Vorbis path and in the trim step of `tsf_decode_sf3_samples`,
  so a decoded sample count of `SIZE_MAX` samples would have wrapped to a zero-sized
  allocation followed by an out-of-bounds write. The same check replaced the 32-bit-only
  guard on the raw PCM path, and the sample buffer growth in `tsf_decode_sf3_samples` now
  multiplies in `size_t`.
- The message-array growth in `tml.h` is computed in `size_t` and checked against
  `INT_MAX` and `SIZE_MAX / sizeof(tml_message)`, so the counters cannot overflow.
- CI gained an SF3 / Ogg Vorbis lane that compiles the `STB_VORBIS_INCLUDE_STB_VORBIS_H`
- The header is warning-clean under `-Wall -Wextra -Werror` (the flags KANTA's native regression build uses): the unused linear-fallback temporaries in the Catmull-Rom path and the unused effect-stage locals are gone, and the sample-count overflow check that is provably dead on 64-bit hosts is gated on pointer width so both widths compile without warnings. The change is behaviour-neutral on 64-bit builds, so the pinned audio hash baselines do not change.
  path (previously never compiled here) with a pinned stb_vorbis revision and runs the
  whole suite through it. This is what the earlier "SF3 path only got the padding-sample
  change and is untested" note referred to.

# Quality defaults and new features (this fork)

The engine now ships the features upstream lists under "NOT YET IMPLEMENTED". All
of the behaviour below was verified on device (ARM64, `-O0`) and is exercised by
`tests/run-tests.sh`; the sanitizer lanes run in CI.

## Interpolation
`tsf_voice_interpolate()` applies Catmull-Rom spline interpolation with clamped
neighbours for non looping regions and wrapped neighbours inside loop points, so
it never reads outside the region. Define `TSF_HIGH_QUALITY_INTERPOLATION 0` for
the old 2 tap linear path. Audio hash of the reference font changes (it is now
`0298c93d64fbb4e5` with gcc `-O0`/aarch64); the interpolation is the only reason.

## Low-pass filter
The biquad coefficients are computed from a pre-warped tangent with the cutoff and
Q clamped to a stable range (the previous `tan()` was unguarded and could produce
denormals near Nyquist), and every block ramps the coefficients towards their
target instead of jumping, which removes the zipper noise when the cutoff is
modulated. `tsf_voice_lowpass_ramp()` runs once per rendered sample.

## Modulators
- Preset (`pmod`) and instrument (`imod`) modulator records are read into each
  region (up to `TSF_MAX_MODULATORS`, default 8). Bag modulator index chains are
  clamped and forced monotonic during sanitization, like the generator chains.
- **Source and destination IDs are the SF2.01 file encoding** (the bytes in
  pmod/imod records, section 8.2.1 and 8.1) — the same values FluidSynth reads:
  source index 0 (none, value 1), 2 (note-on velocity), 3 (note-on keynumber),
  10 (poly pressure), 13 (channel pressure), 14 (pitch wheel), 16 (pitch wheel
  sensitivity), and the `0x0080` flag selecting a MIDI CC (value = `cc`). Every
  other 7-bit value is reserved: the whole modulator is ignored (contributes
  zero). Earlier revisions of this engine used an internal GC-slot palette
  (src 11–26 / 31–46 / 54–85 / 87–150 → CCs) and `0x8000` extension sources;
  both are gone — they silently mis-read real-font modulators.
- Curve, polarity and direction bits are applied (linear / concave / convex /
  switch, unipolar / bipolar, positive / negative) and the second source
  together with the absolute value transform are honoured.
- Destinations (SF2.01 generator IDs): `modLfoToPitch` (5), `vibLfoToPitch` (6),
  `modEnvToPitch` (7), `initialFilterFc` (8), `initialFilterQ` (9),
  `modLfoToFilterFc` (10), `modEnvToFilterFc` (11), `modLfoToVolume` (13),
  `chorusEffectsSend` (15), `reverbEffectsSend` (16), `pan` (17),
  `initialAttenuation` (48), `coarseTune` (51), `fineTune` (52), the LFO delay +
  frequency set 21–24, the modulation-envelope set 25–32 and the
  volume-envelope set 33–40 (delay / attack / hold / decay / sustain / release
  + keynumTo hold / decay). Everything else is ignored (no invented
  behaviour).
- Note-on (static) contributions apply at note-on: the 25–40 sets add to the
  per-voice envelope parameters (times in timecents, vol-env sustain in cB
  attenuation, mod-env sustain in 0.1 %, keynumTo terms in timecents per key)
  and 21–24 to the per-voice LFO delay (timecents) and frequency (cents).
  Velocity (2) and keynumber (3) are fixed at note-on; dynamic sources (CC,
  poly/channel pressure, pitch wheel) are re-evaluated every render block, so
  mod wheel vibrato works on a sounding note.
- **LFO raw-value convention:** FreqModLFO / FreqVibLFO keep the file's raw
  cents value and it is passed to the LFO unclamped — real fonts (the test
  font included) use negative values for rates below the spec minimum, and
  clamping them changed the default render.
- The SF2.01 default modulators are installed for channel pressure -> vibrato
  depth and mod wheel -> vibrato depth (sections 8.4.3 / 8.4.4). The ones this
  engine already implements elsewhere (velocity/volume/expression attenuation,
  pan, pitch wheel and the broken 8.4.2 velocity-to-filter) are deliberately not
  duplicated. `TSF_DEFAULT_VELOCITY_TO_FILTER 1` enables the 8.4.2 modulator.
- `tsf_channel_set_pressure()` / `tsf_channel_get_pressure()` were added because
  channel pressure had no way in.

## LFO
- FreqModLFO / FreqVibLFO hold the absolute LFO frequency in cents (SF2.04
  8.1.3) and the waveform is fixed by the spec: both LFOs are triangles. The
  engine no longer reads the low bits as a random / sine / triangle selector
  (the format has no waveform field), and 0 cents is the spec default
  frequency (8.176 Hz), not a disabled LFO. `tests/lfo.c` pins the shape
  (constant-slope triangle with the full +/-1 swing), the frequency taken from
  the raw generator value, determinism (no random source), and an audible
  mod-wheel check on every preset with a vibrato target.
- The waveform change moves the audio hash; the aarch64 baselines were
  re-recorded with it (see the follow-up changes section).

## Resets (E3)
- `tsf_reset_channels(f)` resets every channel **in place** (no free, no
  allocation) to GM power-on defaults: program 0, bank 0, CC7 = 100,
  CC10 = 64, CC11 = 127, CC91 = 0, CC93 = 0, pitch-bend range 2, tuning 0,
  key shift 0, and the drum flag on channel 10 (index 9) only. Only channels
  that already exist are touched, so a GM System On before the first note is
  a no-op and later channels take the same power-on defaults from their init.
  Pedal-held notes are released; actively sounding notes are not ended (that
  is CC123 / `tsf_reset` territory). CC91 defaults to 0 because FluidSynth's
  power-on reverb send is 0; a GS-accurate mode may use 40.
- Because a fresh channel and a reset channel must be the same state,
  `tsf_channel_init` now starts every channel at the GM power-on values
  (most visibly CC7 = 100, i.e. the default channel gain is the GM power-on
  gain rather than full scale). This changes the default output level of any
  channel that never receives an explicit CC7 — the audio baselines were
  re-recorded for it.
- CC121 (ALL_PARAMS_CHANGE) now follows the KANTA reset contract (RP-015
  6.2.7 with product overrides): it resets pitch bend (centre), channel and
  poly pressure, CC1, CC11 (to 127), CC64–69 (pedals off, releasing
  pedal-held notes) and the RPN/NRPN selection — and it **keeps** program,
  bank, CC7, CC10, CC91–95, CC70–79, pitch-bend range, fine + coarse tuning
  and key shift. The previous handler wiped volume, pan, bank, tuning,
  pitch range and key shift, which clobbered app setup on a mid-song CC121.
- `tsf_channel_set_drum` / `tsf_channel_is_drum` expose the new per-channel
  drum flag (channel 10 is a drum channel by default); E5 bank/kit
  resolution consumes it.
- `tests/resets.c` pins all of the above, including "fresh channel == reset
  channel" and the CC121 prove-it-first (CC7 = 64 and tuning +3 survive
  CC121).

## Bank select, drum channels and program change (E5)
- Bank selection was mode-agnostic: CC0/CC32 set `bank = (CC0 << 7) | CC32`, so
  a GS `CC0=8/CC32=0` produced bank 1024 (no preset) and fell back to bank 0.
  The new mode-aware resolution uses the channel's `bankMSB`/`bankLSB` (tracked
  by CC0/CC32), its drum flag and a selectable bank mode:
  - `tsf_set_bank_mode(f, mode)` / `tsf_lock_bank_mode(f, lock)` — `mode` is
    `TSF_BANK_GS` (default, matching FluidSynth "gs"), `TSF_BANK_GM`,
    `TSF_BANK_GM2`, `TSF_BANK_XG`, `TSF_BANK_MMA`. When locked, mode changes
    (including the sysex auto-select in E6) are ignored.
  - Melodic bank per mode: GS = CC0 (MSB only, LSB ignored); GM = always 0;
    GM2 = CC32 (CC0 120 makes the channel a drum channel); XG = CC32 (CC0 64 =
    SFX voice bank 64, CC0 127 = drum); MMA = CC0*128+CC32.
  - Drum bank per mode: GS = 128 + CC0 (else 128); GM = 128; GM2 = 128;
    MMA = 128 + CC0*128 + CC32.
  - `tsf_channel_program_change(f, ch, program)` resolves the preset via the
    rules above and, when nothing matches, keeps the current preset (returns
    0). `tsf_channel_set_presetnumber` is unchanged.
  - `tsf_resolve_preset(f, bank_msb, bank_lsb, program, is_drum)` is a pure
    (const) version of the same rules + fallbacks (melodic: exact bank →
    bank 0 → -1; drum: exact kit → (128, kit) → (128, 0)); it has no channel
    side effects, so KANTA uses it to preload a song's instruments before
    playback (brief C6).
- The multi-bank test fixture `examples/multibank.sf2` is generated from
  `florestan-subset.sf2` by `tools/make-multibank-fixture.py` (re-targets two
  presets — Music Box to bank 8 / program 24 and Taiko to the bank 128 /
  program 0 drum kit — reusing the original instrument/sample chains).
  `tests/bank.c` pins the mode table, the melodic/drum fallbacks (including the
  `(128, 0)` kit), the no-kit keep-current behaviour (checked on the kit-less
  florestan font), the program-change keep-current behaviour, the mode
  lock/clamp, and the prove-it-first (GS CC0=8 → bank 8).

## Transpose, tune and user gain (E4)
Two distinct ownership classes. **App layers** (the singer's key / tuning /
gain, set by the host) **survive** CC121, RPN 2 and every system reset
(GM/GM2/GS/XG). **File layers** (set by the MIDI file's SysEx, E6) are synth
state: they survive CC121 but are **cleared by every system reset**.

App layers:
- `tsf_set_master_transpose(f, semitones)` — whole semitones, clamped to
  −24..+24, whole-instrument. Baked at note-on, so only new notes are affected
  (FluidSynth parity; held voices keep their pitch).
- `tsf_set_master_tune(f, cents)` — fine cents, applied **live**: it re-pitches
  every sounding voice (the per-channel RPN 2 tuning is still a performance
  parameter that CC121 clears).
- `tsf_channel_set_user_gain(f, ch, gain)` — per-channel master-gain multiplier
  (default 1.0), folded into the note gain in dB.

File layers (set by `tsf_sysex`, see E6):
- `tsf_set_file_master_transpose(f, semitones)` — whole-instrument master
  transpose (GS `40 00 05` / XG `00 00 06` / universal coarse tuning), clamped
  to −24..+24.
- `tsf_channel_set_file_part_transpose(f, ch, semitones)` — per-channel part
  transpose (GS `40 1x 16` / XG `08 nn 08`), clamped to −24..+24.

Total transpose = app master + file master + file part, applied as a **pitch
and region-selection layer only**: `playingKey` stays the received key, so
note-off, key pressure, portamento and sostenuto always match on the original
key (a transpose change can never strand a held note). Drum channels are never
transposed. A note whose transposed key lands outside 0..127 is **dropped, not
clamped** (FluidSynth behaviour).

- `tests/transpose.c` (27 checks) pins: app master transpose survives CC121,
  RPN 2 and `tsf_reset_channels`; ±24 clamping; +2/−2 ≈ ±200 cents; drum
  exclusion; drop-not-clamp at both ends; matching on the received key; file
  master/part transpose (+24 clamp); live re-pitching; and the user-gain chain.

## System Exclusive (E6)
One entry point covers the Universal, Roland GS DT1 and Yamaha XG messages:
- `tsf_sysex(tsf* f, const unsigned char* data, int len)` — returns 1 when the
  message was recognised and acted on, 0 when ignored or invalid (bad
  checksum, too short, or a manufacturer this engine does not implement).
  Accepts the payload with **or without** the leading `0xF0` / trailing `0xF7`
  and accepts any device ID.
- `tsf_sysex_gs(tsf* f, data, len)` — kept for backward compatibility; it
  routes an (unframed) GS DT1 payload through `tsf_sysex`.

**Universal (7E / 7F):**
- GM System On (`7E dd 09 01`) and GM2 System On (`7E dd 09 03`) → set the bank
  mode (GM / GM2), `tsf_reset_channels`, and clear the file layers.
  GM System Off (`7E dd 09 02`) → no reset, leaves the mode.
- Master Volume (`7F dd 04 01`, 14-bit, 16383 = unity) → `fileMasterVolume`.
- Master Fine Tuning (`7F dd 04 03`, 0x2000 = 0, ±100 cents) →
  `fileMasterTune`, **re-pitching held voices live**.
- Master Coarse Tuning (`7F dd 04 04`, 0x40 = 0, whole semitones) →
  `fileMasterTranspose` (clamped ±24).
- MIDI Tuning Standard (`7F dd 08 …`) is out of scope: ignored (returns 0).

**GS DT1 (41 dd 42 12 …):** the Roland checksum
(`(128 − sum(0x42…data) mod 128) mod 128`) is validated; a bad checksum is
rejected. Reset messages are always handled (they set the mode); every other
GS parameter is **gated to GS mode** (in GM/GM2/XG it is acknowledged but
ignored, matching FluidSynth).
- GS Reset / Mode Off (`40 00 7F 00/7F`) and SC-88 System Mode Set
  (`00 00 7F 00/01`) → bank mode GS + reset + clear.
- Master Volume (`40 00 04`, 127 = unity), Master Key Shift (`40 00 05`,
  0x40 = 0, ±24) and Master Pan (`40 00 06`, 0x40 = centre, `0x00` = no-op).
- Global effect macros (E10): `40 01 3F` reverb preset (00/07 off, 01–06 =
  Room 1 / Room 2 / Room 3 / Hall 1 / Hall 2 / Plate), `40 01 3C` reverb
  pre-delay (0–100 ms), `40 01 3A` chorus preset (00 off, 01–08),
  `40 01 35` delay / panning delay (acknowledged, no dedicated delay unit
  yet). All are gated to GS mode and frozen by `tsf_lock_effects` (the
  direct APIs `tsf_set_reverb_preset` / `tsf_set_chorus_preset` /
  `tsf_set_reverb_predelay` are not gated).
- Part parameters (`40 1x P`): the part nibble maps to a channel
  (`0`→idx 9, `1–9`→idx n−1, `A–F`→idx n): `00`→CC0 (bank MSB), `01`→program
  change, `15`→Use-for-Rhythm-Part (1/2 = drum: sets the drum flag + program 0),
  `16`→part key shift (file part transpose, ±24), `19`→CC7, `1C`→CC10,
  `21`→CC93, `22`→CC91. `30–37` (Tone Modify 1–8) are now applied as the
  absolute GS values (E12 — see **GS Tone Modify and drum NRPN** below;
  0x0E–0x72, 0x40 = 0). Multiple data bytes write **consecutive addresses**
  on the same part.
  - **The pre-E6 part-nibble bug is fixed:** nibble `0xA` now targets channel
    11 (idx 10), not channel 16, and the rhythm-part address now acts at all.

**XG (43 1n 4C …):** `1n` = `0x10` (global) or `0x10+(n−1)` (part n).
- System On / factory reset (`00 00 7E/7F`, data 0) → bank mode XG + reset +
  clear. Master Volume (`00 00 04`), Master Transpose (`00 00 06`, ±24).
  Reverb type (`02 01 00/01`: Hall / Room / Stage / Plate) and chorus type
  (`02 01 20/21`: Chorus / Celeste / Flanger) map onto the nearest GS presets
  (tuned approximation — Stage has no GS equivalent → Hall 2, Celeste →
  Chorus 2); frozen by `tsf_lock_effects`.
- Part parameters (`08 nn P`, nn = part number 1–15 → idx nn−1): `00`→CC0,
  `01`→CC32, `02`→program change, `07`→Part Mode (1–5 = drum: sets the drum
  flag + program 0), `08`→note shift (file part transpose, ±24), `0B`→CC7,
  `0E`→CC10, `12`→CC93, `13`→CC91. Gated to XG mode.
- **XG MSB-127/126 drum rule** (in `tsf_bank_for`, E5): with CC0 = 127 (or 126)
  the bank resolves to the kit (128) on any channel.

**Master bus (render):** after the effects, `fileMasterVolume` (0..1
multiplier) and `fileMasterPan` (−1..+1 linear crossfade around centre) are
applied to the fully mixed output. Neutral (vol 1, pan 0) is a no-op, so the
default render is unchanged; in mono only the volume applies.

**Removed (superseded by E6):** the old per-channel NRPN 127/118 key shift
(`keyShift`, `tsf_channel_set_keyshift/get_keyshift`) and the old minimal
`tsf_sysex_gs` stub (which mis-routed `40 1x 01` into `tsf_set_reverb_preset`).
Transpose is now a pitch layer applied at note-on (the E4 design), so
note-off always matches on the received key.

- `tests/sysex.c` (163 checks) pins: F0/F7 + unframed framing, checksum +
  truncation rejection, GM/GM2 On/Off, device-ID acceptance, master volume /
  fine tuning (live re-pitch) / coarse tuning, MIDI-Tuning-Standard out-of-
  scope, GS Reset / Mode Off / SC-88, GS master volume / key shift (±24 clamp) /
  pan (measured vs the centred baseline), the part-nibble map, part program /
  bank / level / pan / sends, multi-byte writes, Tone-Modify acknowledgement
  (applied since E12), drum-channel
  transpose exclusion, the GS and XG mode gates, XG System On, XG master volume
  / transpose, XG part bank / program / mode / note shift / level / pan / sends,
  and the XG MSB-127 drum rule.

## GS Tone Modify and drum NRPN (E12)
Roland "Tone Modify" and the drum-voice NRPNs are interpreted (FluidSynth only
handles the SoundFont NRPN, MSB 120, and ignores these — this is beyond
FluidSynth). Both Tone Modify forms write the **same** per-channel state, so
NRPN and SysEx stay consistent.

- **State** (per `struct tsf_channel`, zeroed on init and cleared by
  `tsf_reset_channels`): `toneMod` (vibrato rate/depth/delay, TVF cutoff /
  resonance, attack / decay / release scale) and `drumNrpn[128]`
  (pitch, level dB, pan, reverb send, chorus send, per key).
- **NRPN selection** (in `tsf_channel_midi_control`): RPN (CC100/101) and NRPN
  (CC99/98) are **mutually exclusive** — selecting one clears the other. NRPN
  **null** (127/127) clears the selection immediately; CC121 clears NRPN as
  before. Data entries (CC70/CC71) are 7-bit **relative** values, 0x40 = no
  change.
- **Tone Modify NRPN** — MSB 01, LSB: 08 vibrato rate, 09 vibrato depth, 0A
  vibrato delay, 20 TVF cutoff, 21 TVF resonance, 63 attack, 64 decay, 66
  release. **GS SysEx absolute form** — `40 1x 30–37` (vib rate, vib depth,
  cutoff, resonance, attack, decay, release, vib delay), 0x0E–0x72 with 0x40 = 0
  and the range clamped. Both land on the same `toneMod` fields.
- **Application at note-on** (all channels): the envelope times are scaled by
  the attack/decay/release scales before `tsf_voice_envelope_setup`; TVF
  cutoff / resonance fold into the per-voice lowpass setup; vibrato rate /
  depth / delay adjust the vibrato LFO and `modVibLfoToPitch`. The exact
  cent-scale ranges are starting values to tune by ear (the GS spec does not
  publish the internal units).
- **Drum NRPN** — MSB 18 (24) pitch coarse (semitones), 1A (26) level, 1C (28)
  pan, 1D (29) reverb send, 1E (30) chorus send; **LSB = the drum key**. Stored
  per channel and per key, applied **only on drum channels** at note-on. Pitch
  adds to `modPitchCents`; level adds to `noteGainDB`; reverb / chorus sends add
  to the per-voice sends; **pan** is added to `voice->modPan` so it flows through
  `tsf_channel_setup_voice` (the channel note-on path — the path the app and
  MIDI files use); the direct-note path is left unchanged.
- With **no** NRPN / Tone Modify sent, the state is zero and the render is
  bit-identical (`f47aab2025f11bf4` O2 / `ca3c62f05681f7a9` O0 unchanged).

Measured behaviour (`tests/gsnrpn.c`, 14 checks, `[7c]` lane): Tone Modify
cutoff (NRPN relative + GS SysEx absolute) darkens the note, a +4/−4 relative
round-trip returns to the stock hash, NRPN null makes the following data entry a
no-op, RPN selection clears the NRPN selection, and drum level / pitch / pan /
reverb-send each act on the target key **only** (per-key isolation), with
`tsf_reset_channels` clearing the Tone Modify state.

## Level curves (E8)
By default the engine uses the SF2 / FluidSynth perceptual level curves (this
changed the default audio — the CI baselines were re-recorded for E8):

- **Velocity attenuation** = `min(96, -40*log10(vel))` dB (was the linear
  `20*log10(1/vel)`). Velocity 127→half is a 12.04 dB step, matching FluidSynth
  instead of the old 6.02 dB.
- **CC7 and CC11** each contribute `min(96, -40*log10(cc/127))` dB and the two
  terms **add** (was the cubed `20*log10((CC7*CC11))^3)`). CC7 half is a
  12.04 dB step instead of 18.06 dB.
- **Initial attenuation** generator is scaled by **0.4** (EMU) so a preset's
  `InitialAttenuation` does not dominate the mix.

All three apply at note-on to the voice's `noteGainDB` (the channel CC7/CC11
gain is folded in there by the channel setup); changing CC7/CC11 re-levels the
channel and every sounding voice on that channel.

`tsf_set_compat(f, TSF_COMPAT_CLASSIC_CURVES)` restores the pre-E8 curves
(linear velocity, cubed CC7*CC11, unscaled initial attenuation) for existing
mixes that were calibrated against them. `tsf_set_compat(f, 0)` restores the
SF2 / FluidSynth defaults. The low-level `tsf_channel_set_volume` still sets the
channel gain directly from a linear 0..1 value (20*log10) — it is the primitive
the CC7/CC11 path now composes over.

CC7/CC11 are 14-bit: the engine stores `vol = CC7<<7` (low bits stay 0) and
`expr = (CC11<<7)|127` (low bits start at 127), so CC=127 is full scale and the
other values are ~cc/127. `tests/levels.c` (16 checks) pins each curve at the
clean half-scale anchor (12.04 / 18.06 / 6.02 dB), the CC7+CC11 additivity, the
0.4 attenuation scale, the compat round-trip, and the GS part-level → CC7 routing.

## Portamento per MIDI (E7)
Portamento was previously "a latched CC65 that the note-on portamento flag
(status 0xB8–0xBF) triggered", with `portamentoTimeMs = CC65 * 127` (CC65 = 127
meant a 16.1 s glide) and a glide that only ever started from a currently
sounding voice. It now follows MIDI 1.0:

- **CC65 ≥ 64 is the portamento switch** (`portamentoOn`); CC65 < 64 turns it off.
- **CC5 (MSB) + CC37 (LSB) are the 14-bit time** (`portamentoTime14`,
  `(CC5 << 7) | CC37`). The time curve is exponential and monotonic:

  `ms(t) = round(4000 * (2^(t / 16383) - 1))` for `t` = 0…16383
  (documented anchors: `t` = 128 → 22 ms, 255 → 43 ms, 5120 (CC5 = 40) → 967 ms,
  8192 → 1657 ms, 14080 (CC5 = 110) → 3257 ms, 16383 → 4000 ms),
  `ms(0) = 0` and `ms(16383) = 4000` are exact endpoints.

  This is the engine's own curve, chosen so the useful range (roughly 20 ms …
  2 s) is spread over the CC5 range instead of bunched at the bottom. It is
  **not** FluidSynth's curve and no FluidSynth parity is claimed for it; it was
  not calibrated against a FluidSynth render.
- **`t` = 0 means "no time of its own"**: a glide armed with it uses a
  documented **100 ms** default, so CC65 = 127 with CC5 = CC37 = 0 can no longer
  produce an absurd (16 s) glide.
- **CC84 (portamento control)** names the source key of the **next** note-on,
  used **once** whatever CC65 says, and is then cleared. Nothing has to be
  sounding on that key: the glide then starts at the nominal pitch of the named
  key, `(srcKey - key) * pitch_keytrack` cents of the new voice's region. When a
  voice *is* sounding on that key on the same channel and preset, its real
  (detuned) `pitchInputTimecents` is used instead — the pre-E7 behaviour, which
  is now only the special case.
- **CC65 on, no CC84**: the glide starts from the channel's previous note-on key
  (`fromKey`), same source rule as above. A repeated key has nothing to glide to
  and arms no glide state.
- **Deprecated, still compiling**: `tsf_note_on_glissando` /
  `tsf_channel_note_on_glissando` force a glide from the previous note whatever
  CC65 says, using the current CC5/CC37 time (or 100 ms when that is 0). Their
  header comments and the internal comment now say so; the stale "status
  0xB8–0xBF portamento flag" comments are gone.
- **CC121** resets the portamento switch (CC65 is inside the 64–69 pedal range it
  zeroes) but keeps the tuned CC5/CC37 time and a pending CC84;
  `tsf_reset_channels` (GM power-on) clears the switch, the time, and a pending
  CC84.

The default render is unchanged: portamento is off at power-on (CC65 = 0), so
the committed baselines still match (`f47aab2025f11bf4` aarch64 gcc -O2, and
`2b048a59a25847b3` at -O0). `tests/portamento.c` (47 checks, also run through
the sanitizer lane) pins the curve (endpoints, monotonicity over all 16383
values, CC37 finer than CC5), the CC65 switch threshold (63 off / 64 on), the
prove-it-first cases (CC65 = 127 + CC5 = 40 now glides where the pre-E7 engine
glided 0 samples; CC65 = 127 with CC5 = CC37 = 0 gives 100 ms instead of the
16.1 s the old mapping produced), CC121 and power-on reset behaviour, CC84 one-
shot/per-channel/own-key semantics, and the glide measured from the **rendered
audio** (autocorrelation pitch of the onset, mid-glide and arrival windows:
starts at key 55, rises monotonically, arrives within 0.6 semitone of key 72),
with a negation proof that the same note without CC84 starts on its own key.

## Same-note retrigger and voice stealing (E9)
- **Same-note retrigger.** A note-on for a key that is already sounding on the
  same channel (same preset, `playingKey` + `playingChannel`) now **releases**
  the old voice with `tsf_voice_end` instead of letting a second voice start
  next to it. A voice of that key that is already in its release phase is
  dropped (`tsf_voice_kill`) to free its slot, so repeating one key leaves at
  most one live and one releasing voice per key and channel (per region of a
  layered preset). Before E9, 16 note-ons of one key with CC64 = 127 left 16
  sounding voices; now 2.
- **Weighted stealing.** When a note needs a voice, every slot is busy and
  `tsf_set_max_voices` has set a limit, the engine scores every sounding voice
  and kills the **lowest** score. The terms and their defaults are the ones
  FluidSynth documents for `synth.overflow.*` (`doc/fluidsettings.xml`), where a
  higher score means "more important, less likely to be killed":

  | weight | default | added to a voice when |
  |---|---|---|
  | percussion | +4000 | its channel has the E5 drum flag (`tsf_channel_set_drum` / GM channel 10), never `channel == 9` |
  | released | -2000 | it has already received a note-off (amp envelope in release) |
  | sustained | -1000 | it is held by the sustain (CC64) or sostenuto (CC66) pedal |
  | important | +5000 | its channel was marked with `tsf_channel_set_important` |
  | volume | 500 | multiplied by the voice amplitude normalised to 0..1 (its gain without the global gain, times the amplitude-envelope level) |
  | age | 1000 | divided by `1 + seconds active` (see below) |

  `score = percussion + released + sustained + important + volume*amp +
  age/(1 + ageSeconds)`. The age term is the documented weight divided by
  `1 + seconds active` rather than the raw reciprocal: a voice started in the
  same block as the note that overflowed would otherwise score millions and
  out-rank the important-channel bonus, which would break "the melody on the
  important channel survives a dense chord". It still falls monotonically with
  age, so an old voice always scores below a new one (older = stolen first).
  `tsf_set_overflow_weights(f, w)` sets all six; `tsf_set_overflow_weights(f,
  TSF_NULL)` restores the defaults; `tsf_get_overflow_weights(f, w)` reads them
  back. `tsf_channel_set_important(f, ch, on)` / `tsf_channel_is_important`
  expose the important flag, which is app-owned state: it survives CC121 and
  `tsf_reset_channels` (GM / GS / XG resets), like the E4 transpose and gain
  layers. `tsf_get_voice_count(f)` returns the same value as
  `tsf_active_voice_count(f)` and is the E9 name for it.
- `tsf_set_compat(f, TSF_COMPAT_CLASSIC_VOICE_HANDLING)` restores the pre-E9
  voice handling (same-key note-ons stack voices, old steal order).
- `tests/retrigger.c` (42 checks, plain + SF3 lane + valgrind) pins the
  prove-it-first pair (16 retriggers with sustain → 2 voices; max 8 voices with
  an important-channel melody → the melody survives a 12-note chord), each
  score term (a released voice is stolen before a sounding one, a
  sustain-held voice before a held one, a percussion voice beats an older
  melodic one), the important-bonus being what protects the melody, the flag
  surviving a channel reset, the documented defaults, and the compat switch.
- E9 does **not** change the default render: the baseline material has no
  same-key retrigger and stays under the default (unlimited) voice count, so
  the regression hashes are unchanged (`f47aab2025f11bf4` O2 /
  `2b048a59a25847b3` O0 on aarch64-linux-gcc).

## Chorus and reverb
- `ChorusEffectsSend` (generator 15) and `ReverbEffectsSend` (generator 16) are
  parsed, and `tsf_channel_set_reverb/set_chorus` plus CC91 / CC93 set per
  channel sends.
- `tsf_set_effects(f, chorus, reverb)` enables a stereo chorus and a small
  Schroeder reverb. Buffers are allocated by that call (never while rendering)
  and scale with the sample rate; disabling the stage releases them.
- Honest limitation: the sends are folded into a single amount for the mix
  (the maximum send over the sounding voices) instead of separate per voice
  buses, so two instruments with very different sends share one wet level.

## Output limiter (E13)
`tsf_set_limiter(f, enabled, threshold_db)` puts a stereo-linked peak limiter on
the **final output stage**. It is **off by default**, and while it is off (or
while the signal never crosses the threshold) it touches no sample at all.

Where it sits. `tsf_render_float` is the single choke point every output mode
uses (`tsf_render_short` renders into floats and converts afterwards), and its
tail is `voices -> tsf_effects_process -> tsf_master_bus -> tsf_limiter_process`.
The limiter runs last, so the ceiling applies to exactly the samples the caller
receives: after the per-voice buses and Freeverb, and after the E6 master
volume/pan. There is no separate effects-off path to duplicate.
The limiter has no effect on `tsf_reset_channels` / SysEx state.

Algorithm (constant CPU, no allocation, ~10 ops per frame):
- one linked gain from `peak = max(|L|, |R|)` (mono mode: `|sample|`), applied to
  both channels, so the stereo image never shifts;
- per frame `target = peak > threshold ? threshold / peak : 1.0`
  (`threshold/peak` is the same number as
  `tsf_decibelsToGain(threshold_db - tsf_gainToDecibels(peak))`, without the two
  log/pow calls);
- `target < gain`: the gain is set to the target in that same frame. The brief
  asked for a ~1 ms attack; a one-pole attack approaches its target from above,
  so a step transient (a full chord starting on a zero crossing) overshoots the
  ceiling by 10 dB and more for several ms, which would break the acceptance
  criterion ("never above threshold + 0.1 dB"). The attack budget is therefore
  spent as 0 ms (inside the ~1 ms target) and the ceiling holds on the very
  first frame above it. Measured: the limited peak lands within 0.001 dB of the
  threshold;
- `target > gain`: one-pole release, `gain += (target - gain) * rel` with
  `rel = 1 - exp(-1 / (0.100 * sampleRate))` (tau = 100 ms), precomputed by
  `tsf_set_limiter` and rebuilt once per block if `tsf_set_output` later changes
  the sample rate;
- the release snaps to **exactly** 1.0f when the remaining reduction drops below
  `1e-3` (-60 dB, under half a 16-bit LSB), which restores the bit-exact bypass
  for the following frames. The snap level is also a float floor: near 1.0 one
  ulp is 6e-8, so under a 1e-3 reduction the increment `(1 - gain) * rel` would
  fall below half an ulp and the gain would stall there forever (measured: a
  1e-4 snap level stalled at 0.99986857);
- `threshold_db` is clamped to `[-60, 0]` so the linear threshold stays > 0 (a
  ceiling above 0 dBFS is not a limiter).

State: `limiterEnabled`, `limiterThresholdDB`, `limiterThresholdLin` (10^(dB/20)),
`limiterReleaseCoef`, `limiterGain` (1.0 = no reduction) and `limiterRate` (the
rate the coefficient belongs to) live in `struct tsf` — no extra allocation and
nothing to free, so enabling the limiter is allocation free too and the
realtime guarantee of `tests/realtime.c` is unaffected. `tsf_copy` copies the
state with the rest of the struct.

Reset semantics: **`tsf_reset` does not clear the limiter state.** It ends the
voices and drops the channel array, but it does not clear the effect buffers'
reverb tail either, and the limiter gain is the same kind of
transport-adjacent filter state (a seek should not un-duck the 100 ms release).
`tsf_set_limiter` always restarts the gain at exactly 1.0, so a caller that
wants a clean slate on seek calls it again (or disables and re-enables).
`tests/limiter.c` pins both halves of that choice.

Bit identity. The limiter multiplies only when `gain < 1.0f`; with `gain == 1.0f`
the loop reads the peak and writes nothing. So:
- `tsf_set_limiter(f, 0, -3)` renders bit-identically to never calling the API,
  with the effects stage on and off;
- quiet material (nothing above the threshold) renders bit-identically with the
  limiter enabled, in stereo and in mono;
- the default render is unchanged, so the suite's audio hash stays
  `f47aab2025f11bf4` (gcc -O2) / `ca3c62f05681f7a9` (gcc -O0, this aarch64 box;
  the committed local baseline).

CPU: `tests/limiter.c` renders 10 s of 48 kHz stereo, 8 voices with reverb and
chorus, limiter off and on: **0.044 s vs 0.045 s wall**, i.e. **+1 ms per 10 s of
audio = 0.01 % of one core** (the total render is 0.45 % of a core). The test
asserts the limiter's own cost stays under 1 % of a core and that the total
render stays within 2x of the limiter-off render.

Measured behaviour (`tests/limiter.c`, 34 checks): a 12-note chord stack at
velocity 1.0 peaks at +15.1 dBFS unlimited and lands at -3.00 dBFS with the
limiter at -3 dB (18.1 dB of reduction); the -6 dB and -1 dB thresholds put the
peak at -6.00 and -1.00 dBFS; mono (+9.5 dBFS unlimited) lands at -3.00 dBFS;
the quiet probe sits 14.8 dB under the threshold and hashes identically with
the limiter on; after an instantly killed loud stack the gain is 0.2123
(13.5 dB of reduction) on the first quiet block and 0.7250 (2.8 dB) 100 ms
later (one-pole release), and the tail from 2 s on is bit-identical to the
unlimited render.

## Lazy sample loading (mapped memory + E14 public API)
The metadata-only load path reads presets through `tsf_load_internal_ex` with
a `tsf_lazy_source`: `fontSamples16` points straight at the caller's bytes
(the `smpl` chunk of an mmap or a memory buffer) and **no decode buffer is
allocated** — verified by `tests/lazy.c`, which renders identical audio for
eager, lazy-memory and lazy-file and checks the pointer identity
(`fontSamples16 == source + smpl_offset`). Page residency is the OS's;
`tsf_prefetch_preset` warms the exact frames a preset will tap (two ahead,
for the interpolator) under the advisory `tsf_set_lazy_cache_limit` budget.
`tsf_close` never frees caller-owned bytes: `ownedMap == NULL` marks them
external, and only the tsf-owned mmap from `tsf_load_filename_lazy` is unmapped
inside `tsf_close` (the ASan/UBSan lane proves the ownership split).

The E14 public API on top of that:
- `tsf_probe_smpl_chunk(stream, &offset, &bytes)` — walks the RIFF headers
  through the caller's stream (with a position-tracking proxy) without
  reading sample data. Same walker and same `sfbk` form constraint as
  `tsf_find_smpl`, so a probed offset always feeds a load that will succeed.
  Returns 0 for SF3 / compressed banks and truncated images.
- `tsf_load_with_external_pcm16(stream, samples, frames)` — builds the lazy
  source from caller-provided little-endian PCM16 and calls the shared load
  path with `validated_pcm = 1`. No struct changes were needed: the
  lazy-source mechanism already carried the "external bytes, never freed"
  semantics. NULL on big-endian hosts, SF3, or a bank smaller than two frames.
- `tsf_preset_sample_ranges(f, preset, key_lo, key_hi, cb, user)` — emits the
  per-region `[offset, end)` frame ranges for the regions whose key window
  overlaps the query, clamped to `sampleTotal`, for page-in before playback.

Measured behaviour (`tests/zerocopy.c`, 26 checks, lane `[7d]`): the probe
agrees with `tsf_find_smpl` on the fixture and rejects a truncated image and a
non-`sfbk` form; the ranges stay inside the bank and the 0-0 key window never
reports more than 0-127; the external-PCM16 load points at the caller's bytes
(`fontSamples16 == buf + smpl_offset`), matches `sampleTotal` / preset count,
and renders **bit-identical** to the eager load on the full lazy.c note
sequence (same hash); `tsf_close` leaves the caller's buffer intact.
## Render performance on ARM (E15)
Measured first, then changed only what the measurement pointed at.

How it was measured. `tests/perf.c` (wired as the `[extra] perf` lane) renders
512-frame blocks at 48 kHz stereo with 32, 64 and 128 voices, dry (no effect
stage, the stock path) and wet (`tsf_set_effects(0.5, 0.5)` with CC91/CC93 = 64
on all 16 channels), five repetitions of 50 blocks each and reports the
minimum, so a single scheduling hiccup cannot set the number. The voices are 8
distinct keys on each of the 16 channels of `examples/florestan-subset.sf2`;
the test asserts that the fixture really sustains the requested voice count
through the timed loop, that the render is deterministic (the FNV hash repeats)
and prints the hash of every row.

Device and sampling profiler. On the SO-51A (Sony Xperia 1 III, Snapdragon 888
/ kona, Android 12) `simpleperf` from NDK 27.2.12479018 runs but cannot record:
`perf_event_open` is refused for an untrusted app (`simpleperf list` lists no
hardware or PMU events, `simpleperf record -e cpu-clock` answers "Event type
'cpu-clock' is not supported on the device"), and Shizuku is not running, so no
`adb shell` route either. The hotspot therefore comes from two substitutes that
do work inside the sandbox: (a) wall clock from `tests/perf.c` and (b)
callgrind instruction counts (`valgrind --tool=callgrind`) on a fixed
8-block driver. Callgrind is deterministic and machine independent, which makes
it the better A/B reference; wall clock is what the app actually feels.

Where the time went (before the change, 128 voices dry, callgrind, 8 blocks =
79.4 M instructions = 9.93 M per 512-frame block):
- `tsf_sample_read` (the PCM16 load) **26.6 %** — the conversion
  `(float)(fontSamples16[pos] / 32767.0)` is a double division per tap, four
  taps per voice per sample, plus a bounds check and a `fontSamples16` branch
  per tap;
- the Catmull-Rom polynomial `b + 0.5f*x*(...)` about 12 %;
- `tsf_voice_render`'s per-sample bookkeeping (effect-bus index and
  `f->effects` reload per sample, gains, `fmaf` stores, phase update) the rest;
- `powf`/`pow` 2.3 % (envelope and LFO coefficients, per 64-sample block, not
  per sample), modulators 3.5 % (per block).

What changed (three surgical edits, all inside `tsf.h`, no new API, no new
dependency, no NEON):
1. `tsf_sample_read`: on binary64-double platforms the divisor is applied as
   `* TSF_PCM16_SCALE` (`1.0 / 32767.0`) instead of `/ 32767.0`. Both forms
   round to the nearest double and then to float, and on binary64 they give the
   same float for **all 65536** PCM16 values — an exhaustive check
   (`tests/perf.c`, first check) that runs in every lane, including ARMv7. The
   multiply retires in one cycle where the division stalls the pipe.
   Exception: the 32-bit x86 **x87 FPU** rounds both forms to 80-bit extended
   precision instead, where they diverge for 2 of the 65536 values. That path
   therefore keeps the original division — the `__i386__ && !__SSE2__` branch
   in `tsf_pcm16_to_float` — so the PCM16 change adds no m32 drift of its own.
   The m32 baseline was nonetheless re-recorded to `aaf564bc078c27a0`: on x87
   the forced inlining (change 3) alters which expressions GCC contracts into
   FMA, a few-ulp difference. That platform is not app-relevant (Android is
   arm64-v8a/armeabi-v7a only), so the x86-64/ARM/clang baselines are the
   product-relevant ones and all of them are unchanged.
2. `tsf_voice_render`: the effect-bus pointer, the bus bound and the running
   bus index are hoisted out of the per-sample loop (they cannot change while a
   block renders; the three `+=` writes keep their exact operands and order).
3. `tsf_sample_read`, `tsf_voice_interpolate`, `tsf_voice_lowpass_ramp` and
   `tsf_voice_lowpass_process` are marked `TSF_FORCE_INLINE`
   (`inline __attribute__((always_inline))` on GCC/Clang, `__forceinline` on
   MSVC, plain `inline` elsewhere). They are called once per rendered sample per
   voice; inlining removes the call, the argument setup and the boundary
   re-derivation. The first attempt additionally skipped the per-tap bounds
   check for the common interior case — it was dropped: it saved only 7 % of the
   instructions once the helpers were inlined and it disturbed GCC's FMA
   contraction choice (1-2 ulp, hash changed).

Result on the SO-51A (gcc 14.2 `-O2`, 48 kHz stereo, min of 5x50 blocks; three
interleaved A/B rounds, spread under 1 %):

| voices | mode | before us/block | after us/block | change | % of one core before -> after |
| --- | --- | --- | --- | --- | --- |
| 32 | dry | 353.1 | 286.3 | -18.9 % | 3.31 -> 2.68 |
| 32 | wet | 453.2 | 379.6 | -16.2 % | 4.25 -> 3.56 |
| 64 | dry | 705.0 | 571.6 | -18.9 % | 6.61 -> 5.36 |
| 64 | wet | 851.0 | 704.2 | -17.3 % | 7.97 -> 6.60 |
| 128 | dry | 1409.9 | 1143.2 | -18.9 % | 13.22 -> 10.71 |
| 128 | wet | 1647.1 | 1355.0 | -17.7 % | 15.44 -> 12.71 |

Instructions retired fell by 32 % (9.93 M -> 6.73 M per 512-frame block at 128
voices, callgrind); the smaller wall-clock gain is the expected shape, because
what is left is mostly the four sample loads and the serial double phase
accumulator. `ns/frame` in the table is per output frame (L+R) and `%` is the
share of one core that real-time rendering at 48 kHz needs: 128 voices dry
costs 10.7 % of a core, wet 12.7 %.

Devices not measured. This environment has exactly one device (the SO-51A), so
the "one low-end device" column of the brief is missing; `tests/perf.c` is the
harness for it — build `tests/perf.c` against `tsf.h` on the target and read
the same table (`gcc -O2 -I. -o perf tests/perf.c -lm && ./perf font.sf2`).
Expect the cost in "% of one core" to scale roughly with single-core
performance; the 32-voice dry figure (2.7 %) leaves ~37x headroom for a slower
core.

Bit identity. Speed-only means the audio must not move, and it does not: the
`[ 1/10] regression` hash is unchanged (`f47aab2025f11bf4` gcc -O2 aarch64,
`ca3c62f05681f7a9` clang -O2, `2b048a59a25847b3` gcc -O0), and the perf lane's
own six hashes are byte-identical before and after. Locally verified by
rendering a 32-voice dry buffer with the pre-E15 and post-E15 header and
comparing the raw float bytes: identical under gcc -O0/-O1/-O2/-O3/-Os and
clang -O0/-O2/-O3/-Os. The one real hazard here is FMA contraction (the repo
already pins the mix store with an explicit `fmaf` for that reason): inlining
can change which expressions GCC contracts, so the x86 lanes must confirm the
same byte identity; nothing in the change reorders or re-associates an
arithmetic operation.

## Realtime guarantees
- Rendering performs no allocation: verified by `tests/realtime.c`, which
  replaces the allocators with counting wrappers and fails if a single
  malloc/realloc/free happens while rendering with modulators and effects on.
- `tsf_playback.h` (new, separate header) serializes every `tsf_*` call of one
  instance behind a mutex. Control calls block; render calls try-lock by default
  (`TSF_PLAYBACK_RENDER_TRY_LOCK`) and hand back silence instead of blocking the
  audio thread. `tests/thread.c` runs a render thread against a note/controller
  thread for 1.5 s and checks for torn state and non finite output.

## Fixed while testing
- An odd sized `smpl` chunk left the RIFF stream one byte out of alignment in the
  SF3 path (the trailing pad byte was only skipped when stb_vorbis was not
  compiled in), so any chunk that followed it was misread. `tests/data/tone.sf3`
  has an odd sized Ogg payload and covers this.

## A/B parity harness (E1)
`tools/ab/run_ab.py` is the first measured parity baseline: it compiles
`tsfrender.c` against the current `tsf.h`, generates the Appendix-D corpus
(`make_corpus.py`: synthetic bank-0 sine/saw + bank-8 attenuated preset +
bank-128 drum kit, 16 MIDI files), renders every case with this engine and with
an installed FluidSynth binary (dry + wet + per-channel solo), and scores
conformance / channel balance / pitch & timing / timbre / wet effects
(40/25/15/10/10 %). All expectations derive from the public specifications
(SF2.04, MIDI 1.0 / RP-015, GS/XG) or from the engine's own reference render;
FluidSynth is used only as an installed binary, never as source.
Current baseline: 75 % (conformance 8/16). The failing checks are tracked
engine gaps, not harness errors — the report prints the actual measurement
for each. Known harness-side open item: the `portamento` check's glide
detector predates E7 (E7's own suite verifies the glide from rendered audio);
it needs a corpus/timing update, not an engine change. The CI lane
("A/B parity vs FluidSynth (informational)") fails only on harness breakage
and uploads the report as an artifact.

## Not claimed
- No ASan/UBSan run happens on the local ARM64 emulator (libasan/libubsan cannot
  be linked and optimized builds SIGILL there); sanitizer evidence comes from CI.
