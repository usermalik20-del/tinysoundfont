# TinySoundFont — Play SoundFonts in Your App

A tiny, zero-dependency C library that plays SoundFont (.sf2/.sf3) files. Drop in one header file and you have a working synthesizer.

---

## What It Does

**Load a SoundFont, press a key, hear sound.** That's it.

```c
#define TSF_IMPLEMENTATION
#include "tsf.h"

int main() {
    tsf* synth = tsf_load_filename("piano.sf2");
    tsf_set_output(synth, TSF_STEREO_INTERLEAVED, 44100, 0.0f);
    
    // Play middle C
    tsf_note_on(synth, 0, 60, 1.0f);
    
    // Render audio
    short buffer[22050 * 2];
    tsf_render_short(synth, buffer, 22050, 0);
    
    tsf_close(synth);
}
```

**Build:** `gcc main.c -lm -o main` — no extra libraries, no build system needed.

---

## Why This Fork?

The original TinySoundFont is great but bare-bones. This fork adds the things real music apps need:

### 🎹 Effects That Sound Right
- **Chorus** — up to 8 voices, makes pads and strings sound wide and rich
- **Reverb** — room, hall, plate settings with adjustable size and decay
- Both have **GS presets** (0–7) so karaoke/midi files sound correct automatically
- **Output limiter** — `tsf_set_limiter(f, 1, -3.0f)` keeps a loud stack of chords under the threshold; off by default, and below the threshold the output stays bit-identical

### 🎵 Expressive Playing
- **Key pressure (aftertouch)** — press harder on a held note for vibrato/swell
- **Portamento glide** — slide between notes (glissando ramp; per-MIDI CC65/CC5 time is E7)
- **Sostenuto pedal** — hold bass notes while playing melody over them
- **Pitch bend, mod wheel, channel pressure** — all standard MIDI controls work
- **GS Tone Modify + drum NRPNs** — vibrato/cutoff/resonance/envelope tweaks (NRPN relative or `40 1x 30–37` SysEx) and per-drum-note pitch/level/pan/effect sends

### 📱 Built for Mobile
- **PCM16 storage** — keeps samples in original 16-bit format, uses **half the memory** of other engines. A 4 GB SoundFont needs ~2 GB RAM, not 5 GB.
- **Zero allocations during playback** — no audio glitches from garbage collection
- **Thread-safe wrapper** — render audio on one thread, send MIDI from another

### 🛡 Battle-Tested
- Fuzzed with 4000 corrupted files — won't crash on bad downloads
- Allocation failure injection — handles low memory gracefully
- Voice stealing — new notes always get priority when polyphony maxes out
- Runs clean under ASan/UBSan (memory/undefined behavior sanitizers)

---

## Real-World Use Cases

| Building... | Use TinySoundFont For |
|-------------|----------------------|
| **Karaoke app** | Plays .kar/.mid files with correct chorus/reverb, handles singer queue |
| **Music game** | Low-latency note triggering, pitch bend for guitar hero style |
| **DAW / sequencer** | Plugin-style synth, standard MIDI CC mapping |
| **Education app** | Poly pressure for expressive practice, sostenuto for piano pieces |
| **Embedded device** | Tiny footprint, no dynamic allocation during render |

---

## Quick Feature Checklist

✅ SF2 and SF3 (.sf3 with Ogg Vorbis)  
✅ Chorus + Reverb (GS preset compatible)  
✅ Key (poly) + channel pressure (CC25)  
✅ Portamento (CC65 switch, 14-bit CC5/CC37 time, CC84 portamento control)  
✅ Sostenuto pedal (CC66)  
✅ **Lazy sample loading** (metadata-only; sample bytes read on demand from caller-owned memory or an owned mmap — bit-identical to eager; E14 public API: `tsf_probe_smpl_chunk` / `tsf_load_with_external_pcm16` / `tsf_preset_sample_ranges`)  
✅ Pitch bend, mod wheel, channel pressure  
✅ SF2/FluidSynth level curves (velocity, CC7/CC11, initial attenuation)  
✅ Bank/program changes, MIDI CC 0–127  
✅ SysEx: Universal (GM/GM2, master vol/tune), GS DT1, XG (`tsf_sysex`)  
✅ Catmull-Rom interpolation (sounds better than linear)  
✅ Mono / stereo / unweaved stereo output  
✅ Output limiter (`tsf_set_limiter`, stereo-linked peak limiter, off by default)  
✅ Render loop measured and tuned for ARM (E15: 19 % faster, bit-identical output; `tests/perf.c`)  
✅ Single header, C99, no dependencies  
✅ Custom allocators supported  

---

## Not Supported (Yet)

- MIDI Tuning Standard (microtonal)
- Dedicated GS delay / panning-delay unit (`40 01 35`) — acknowledged, no unit
  yet (documented in `HARDENING.md`)

---

## Get Started

1. Copy `tsf.h` into your project
2. `#define TSF_IMPLEMENTATION` in **one** .c file before including
3. Link with `-lm` (math library)

**Optional:** For SF3/Ogg support, download `stb_vorbis.c` and define `STB_VORBIS_INCLUDE_STB_VORBIS_H` before including tsf.h.

---

## Vendoring downstream

`tools/pack-vendor.sh <git-ref>` (default: HEAD) extracts the downstream vendor
set — `tsf.h`, `tsf_playback.h`, `LICENSE`, `HARDENING.md` — from that commit
into `dist/vendor/` and writes a `PROVENANCE.json` manifest (ref, full commit
SHA, sha256 and byte size per file). A downstream app copies `dist/vendor/`
into its tree and verifies the pinned hashes on every build; `git tag
kanta-vendor-<short-sha>` the pinned commit so the ref is reproducible.
KANTA's `apps/android/app/src/main/cpp/vendor/` (with its own `PROVENANCE.json`)
is the reference consumer.

---

## License

MIT — free for commercial use, no attribution required in binary. Based on SFZero by Steve Folta.

---

## Release Notes

**Latest: E15 — Render performance on ARM, measured first**  
`tests/perf.c` (new `[extra] perf` lane) times one 512-frame block at 48 kHz
stereo with 32, 64 and 128 voices, dry and wet, as the minimum of 5x50 blocks,
and prints the audio hash of each row. On the SO-51A (Snapdragon 888) the stock
16-bit render cost 353 / 705 / 1410 us per block (dry, 32/64/128 voices =
3.3 / 6.6 / 13.2 % of one core) and 453 / 851 / 1647 us wet. Three edits in
`tsf.h` — the PCM16 conversion as a multiply by the reciprocal `1.0/32767.0`
on binary64-double platforms (x86-64/SSE2, ARM/NEON: bit-identical for all
65536 sample values there; the 32-bit x87 FPU keeps the original division, as
the two forms diverge for 2 values at 80-bit precision), the effect-bus
pointer/bound/index hoisted out of the per-sample loop, and `always_inline` on
the four per-sample interpolation/filter helpers — bring that to 286 / 572 /
1143 us (-19 % dry, -17 % wet) with 32 % fewer instructions (callgrind).
Nothing in the render arithmetic is reordered or re-associated, so the audio
is unchanged in every pinned lane: `f47aab2025f11bf4` (gcc -O2),
`ca3c62f05681f7a9` (clang -O2) and `2b048a59a25847b3` (gcc -O0) all still
match, and the six perf-lane hashes are byte-identical to the pre-E15 header.
The 32-bit x86 (`-m32`, x87 FPU) baseline was re-recorded to
`aaf564bc078c27a0`: on x87 the forced inlining changes which expressions the
compiler contracts, a few-ulp difference on a platform the app does not
target (Android is arm64-v8a/armeabi-v7a only). `simpleperf` cannot sample on an
untrusted app (`perf_event_open` refused), so the hotspot came from callgrind
counts plus wall clock; details, the full table and the missing low-end device
measurement are in HARDENING.md.
**Previous: E14 — Zero-copy sample loading (public API for the mapped-lazy design)**  
The mapped-memory lazy loader already kept sample bytes in caller-owned
memory with no decode buffer; this package adds the three public APIs an
application needs to drive it (KANTA's mmap wrapper is the target user):
`tsf_probe_smpl_chunk(stream, &offset, &bytes)` locates the PCM16 `smpl`
chunk by walking the RIFF headers through the caller's own stream — no
sample data is read, and it uses the same `sfbk` walker as
`tsf_load_lazy_mapped` so a probe always feeds a load that succeeds;
`tsf_load_with_external_pcm16(stream, samples, frames)` builds the lazy
bank from caller-provided little-endian PCM16 (an mmap at the probed
offset) and renders **bit-identical** to the eager load; and
`tsf_preset_sample_ranges(f, preset, key_lo, key_hi, cb, user)` reports the
per-region frame ranges a preset can play, for page-in before playback.
No engine struct changes: the lazy-source machinery already carried the
"external bytes are never freed" semantics, so `tsf_close` on an external
load frees only metadata. `tests/zerocopy.c` (26 checks, lane `[7d]`) pins
probe-vs-`tsf_find_smpl` agreement, SF3/truncated rejection, range bounds,
pointer identity, and eager-vs-external byte-identity on the lazy.c note
sequence.

**Previous: E12 — GS Tone Modify + drum NRPNs (beyond FluidSynth)**  
FluidSynth only interprets the SoundFont NRPN (MSB 120); GS NRPNs are ignored
there, so this is fork-only. The Roland **Tone Modify** parameters are now
reachable two ways, both writing the same per-channel state and both applied at
note-on: the **NRPN relative form** (MSB 01, LSB 08/09/0A vibrato rate/depth/
delay, 20/21 TVF cutoff/resonance, 63/64/66 attack/decay/release — 7-bit values,
0x40 = no change) and the **GS SysEx absolute form** (`40 1x 30–37`, 0x0E–0x72,
0x40 = 0). Cutoff/resonance fold into the per-voice lowpass, the envelope times
are scaled, and the vibrato LFO rate/depth/delay are adjusted. **Drum NRPNs**
(MSB 18 pitch coarse / 1A level / 1C pan / 1D reverb send / 1E chorus send,
LSB = the drum key) are stored **per channel and per key** and applied at
note-on on drum channels only. RPN (CC100/101) and NRPN (CC99/98) are mutually
exclusive, NRPN null (127/127) clears the selection, and CC121 clears NRPN as
before. With no NRPN/Tone Modify sent the render is bit-identical
(`f47aab2025f11bf4` O2 / `ca3c62f05681f7a9` O0 unchanged). `tests/gsnrpn.c`
(14 checks, `[7c]` lane) covers the relative + absolute cutoff, a +4/-4
round-trip, the NRPN-null no-op, RPN/NRPN exclusivity, drum level/pitch/pan/
reverb-send, per-key isolation and reset-clears-state.

**Previous: E13 — Output limiter (stereo-linked peak limiter, off by default)**  
`tsf_set_limiter(f, enabled, threshold_db)` adds a peak limiter as the final
output stage: one gain from `max(|L|, |R|)` (mono: the single sample), applied
to both channels after the effects and after the master bus, so the render
never exceeds the threshold (measured: a 12-note chord stack peaks at +15 dBFS
unlimited and lands at -3.00 dBFS with the limiter at -3 dB). Attack is
immediate so the ceiling holds on the very first frame above it; the gain
recovers with a one-pole ~100 ms release that snaps back to exactly 1.0 below
-60 dB. It is **off by default**, and while the gain is 1.0 no sample is
touched, so the default render and any material below the threshold stay
bit-identical (`f47aab2025f11bf4` O2 / `ca3c62f05681f7a9` O0 unchanged).
Constant CPU: +1 ms per 10 s of 48 kHz audio (0.01 % of one core) and no
allocation at all — the state is six fields in `struct tsf`. `tests/limiter.c`
(34 checks) covers the off/quiet bit-identity, the ceiling, the engagement, the
attack/release envelope, two thresholds, mono output and the CPU cost.

**Previous: E11 — Complete modulator model on the SF2.01 ID tables**  
Real-font modulators now decode the way FluidSynth reads them. The source
palette is exactly SF2.01 section 8.2.1 — index 0 (none), 2 (note-on
velocity), 3 (note-on keynumber), 10 (poly pressure), 13 (channel pressure),
14 (pitch wheel), 16 (pitch wheel sensitivity) and the `0x0080` CC flag; the
fork's invented 7-bit GC-slot table (src 11–26 / 31–46 / 54–85 / 87–150
mapped to CCs) and the `0x8000` extension sources are gone (spec: reserved,
ignore — the 8.4.3 default channel-pressure modulator now uses spec source 13).
The destination switch is the SF2.01 generator table: `initialAttenuation`
(48), `coarseTune` (51), `fineTune` (52), the volume-envelope set 33–40
(delay / attack / hold / decay / sustain / release + keynumTo hold / decay),
the modulation-envelope set 25–32, and the LFO delay + frequency set 21–24.
Note-on (static) contributions apply to the per-voice envelope and LFO
parameters at note-on; dynamic (CC) tune modulators run through the
per-block Dyn path like every other pitch target. The GM2 sound-controller
defaults (CC71–75 behind `TSF_COMPAT_GM2_SOUND_CONTROLLERS`, off by default)
use the same table. `tests/modfull.c` (14 checks, hash-comparison probes)
pins it. A first attempt at this package used the original author's internal
ID scheme, which silently mis-reads real-font pmod/imod records; this rekey
is the fix. No default-render change: effects off, no active modulators,
the audio hash is unchanged (`f47aab2025f11bf4` O2 / `2b048a59a25847b3` O0).

**Previous: E10 — Per-voice effect buses, Freeverb reverb, GS/XG effect macros**  
Every voice now drives its own chorus and reverb sends (chorus feeds
reverb), so multiple voices no longer share one folded wet signal and a
voice's wet tail is isolated from the others. The reverb stage is a
sample-rate-scaled Freeverb (8 comb + 4 allpass per channel) with a
0–100 ms pre-delay (`tsf_set_reverb_predelay`); chorus presets come from
the GS table. GS DT1 global macros land: `40 01 3F` reverb preset
(00/07 off, 01–06 = Room 1..Hall 2 / Plate), `40 01 3C` pre-delay,
`40 01 3A` chorus preset, `40 01 35` delay/panning-delay (acknowledged —
no dedicated delay unit yet); XG `02 01` reverb type (Hall / Room / Stage /
Plate) and chorus type (Chorus / Celeste / Flanger) map onto the nearest GS
presets. `tsf_lock_effects(f, on)` freezes the Sysex-macro
surface (the direct APIs still work). The dry path is FMA-pinned so the
effects-off render stays bit-identical (`f47aab2025f11bf4` unchanged;
the clang baseline is `ca3c62f05681f7a9` because clang does not contract
FMA). `tests/effects2.c` (35 checks) pins per-voice isolation, preset
macros, pre-delay onset and the lock; effects cost ~3.3 % of one core
@48 kHz (budget 10 %).

**Previous: E1 — A/B parity harness against FluidSynth**  
"Parity" now has a number. `tools/ab/` renders the full Appendix-D
conformance corpus (a synthetic multi-bank SoundFont plus 16 MIDI files) with
this engine and FluidSynth 2.x and scores five weighted categories:
conformance 40 %, channel balance 25 %, pitch and timing 15 %, timbre 10 %,
effects 10 %. First recorded baseline: **75 %** (conformance 8/16). Every
failing check is a real gap measured against the public specifications and the
report names the measurement for each one (GS variation-bank attenuation,
GS rhythm-part drum kit, mid-song GM System On reset, GS reverb/chorus macros
and multi-byte SysEx are E10/E12 scope; `gs-part-keyshift` is ignored by
FluidSynth 2.4.1 as well and is scored against the GS spec). The CI lane is
informational: it fails only when the harness itself breaks and uploads
`ab-report.md` / `ab-report.json` as artifacts.

**Previous: E9 — Same-note retrigger and weighted voice stealing**  
A note-on for a key that is already sounding on the same channel now **releases**
the old voice (it used to stack a new voice next to it, so 16 repeats of one key
with CC64 sustain on left 16 voices); a voice of that key that was already in
its release is dropped to free the slot, which leaves at most one live and one
releasing voice per key and channel. When every voice is busy and
`tsf_set_max_voices` is set, the engine now scores every voice and steals the
lowest instead of the old "furthest into release, else oldest" rule. The score
follows the documented meaning of FluidSynth's `synth.overflow.*` settings:
percussion (the E5 drum flag, never `channel == 9`) +4000, released -2000,
sustained -1000, age 1000, volume 500, important +5000. The weights are
adjustable with `tsf_set_overflow_weights(f, w)` (`TSF_NULL` restores the
defaults) and a channel is marked with `tsf_channel_set_important(f, ch, on)`
(an app-owned flag that survives CC121 and the GM/GS/XG resets). `tsf_get_voice_count`
is the new read-only voice-count accessor. `tsf_set_compat(f,
TSF_COMPAT_CLASSIC_VOICE_HANDLING)` restores the pre-E9 behaviour. Neither
change touches the default render (no same-key retrigger and under 128 voices in
the baseline material), so the baselines are unchanged (`f47aab2025f11bf4` O2 /
`2b048a59a25847b3` O0). `tests/retrigger.c` (42 checks) pins the retrigger, each
score term, the important-channel survival, the compat switch and the defaults.

**Previous: E7 — Portamento per MIDI**  
Portamento now follows MIDI 1.0 instead of the old "CC65 is a time" reading:
CC65 ≥ 64 is the **portamento switch**, CC5 (MSB) + CC37 (LSB) are the **14-bit
time**, and CC84 (portamento control) makes the **next** note-on glide from the
key it names, once, whatever CC65 says — including the usual case where nothing
is sounding on that key (the glide then starts at that key's nominal pitch).
Time curve: `ms = round(4000 * (2^(t/16383) - 1))` for the 14-bit value `t`
(monotonic; 0 → 0 ms, CC5 = 40 → 967 ms, 16383 → 4 s); `t` = 0 gives no time of
its own, so a glide armed with it falls back to a documented **100 ms** default
(it never becomes the 16 s the old `CC65 * 127 ms` mapping produced). `tsf_channel_note_on_glissando`
/ `tsf_note_on_glissando` are **deprecated but still compile**: they force a
glide from the previous note with the current CC5/CC37 time (or 100 ms), and the
old "status 0xB8–0xBF portamento flag" is no longer a glide trigger. The default
render is unchanged (CC65 = 0 at power-on), so the CI baselines stand;
`tests/portamento.c` (47 checks) proves the glide from voice state and from the
rendered pitch. No FluidSynth parity is claimed for the time curve.

**Previous: E16 — Truthful docs and vendor packaging**
Docs audited against the code and corrected: the lazy-loading bullet sat under
"Not Supported (Yet)" while marked implemented (removed — the checklist line is
the truth); portamento lines now say per-MIDI CC65/CC5 time is pending (E7 —
implemented by the entry above, which also updates the checklist line);
the aftertouch line distinguishes key (poly) pressure (modulator source 10,
127 at note-on, `tsf_channel_key_pressure` updates it) from channel pressure
(CC25, source 13). `HARDENING.md` dropped its stale "poly (key) pressure is
not tracked" line. New `tools/pack-vendor.sh <git-ref>` extracts the vendor set
with a `PROVENANCE.json` manifest (commit SHA + sha256 per file) for
reproducible downstream pins. No audio change; baselines unchanged.

**Previous: E8 — Levels like SF2 and FluidSynth**
The default level curves now follow the SF2 spec / FluidSynth: velocity
attenuation is `min(96, -40*log10(vel))` (was the linear `20*log10(1/vel)`);
CC7 and CC11 each contribute `min(96, -40*log10(cc/127))` dB and the two terms
**add** (was the cubed `20*log10((CC7*CC11))^3)`); and the preset
`InitialAttenuation` generator is scaled by **0.4** (EMU). This changes the
default audio, so the CI baselines were re-recorded.
`tsf_set_compat(f, TSF_COMPAT_CLASSIC_CURVES)` restores the pre-E8 curves for
mixes already calibrated against them (`tsf_set_compat(f, 0)` restores the
SF2/FluidSynth defaults). `tsf_channel_set_volume` still sets the channel gain
directly from a linear 0..1 value. `tests/levels.c` (16 checks) pins each curve
at the half-scale anchor (12.04 / 18.06 / 6.02 dB), the CC7+CC11 additivity, the
0.4 attenuation scale, the compat round-trip and the GS part-level → CC7 routing.

**Previous: E6 — One SysEx entry point: Universal, GS DT1 and XG**  
`tsf_sysex(f, data, len)` decodes the Universal (GM/GM2 System On/Off, master
volume / fine + coarse tuning), Roland GS DT1 (GS Reset / Mode Off, SC-88,
master volume / key-shift / pan, and the part bank / program / rhythm-part /
key-shift / level / pan / sends with multi-byte writes and checksum validation)
and Yamaha XG (System On/Off, master volume / transpose, part bank MSB+LSB /
program / mode / note-shift / volume / pan / sends) messages. GS and XG
parameters are gated to their mode (FluidSynth parity); the part-nibble map is
correct (nibble `0xA` → channel 11, the rhythm-part address now acts); XG MSB
127/126 maps to the drum kit. System messages (GM/GM2 On, GS Reset, SC-88, XG
On) reset the channels and clear the file layers; the app transpose/tune/gain
layers survive. A render master bus applies `fileMasterVolume` +
`fileMasterPan`. `tsf_sysex_gs` remains as a wrapper. The old NRPN 127/118 key
shift is removed (superseded). `tests/sysex.c` (163 checks) pins framing,
checksum, mode gating, every listed parameter and the prove-it-first
part-nibble + rhythm-part behaviour. E6 does not change the default render;
baselines unchanged (`a585591487d036af` O2 / `5f0a0a29a791fb1c` O0).

**Previous: E4 — App-owned transpose / tune / gain layers**  
`tsf_set_master_transpose(f, -24..+24)` (whole semitones, new notes only),
`tsf_set_master_tune(f, cents)` (fine cents, re-pitches held voices) and
`tsf_channel_set_user_gain` (per-channel master-gain multiplier) are **app**
layers that survive CC121, RPN 2 and every system reset. The **file** transpose
layers — `tsf_set_file_master_transpose` (GS 40 00 05 / XG 00 00 06 / universal
coarse) and `tsf_channel_set_file_part_transpose` (GS 40 1x 16 / XG 08 nn 08) —
are set by the E6 sysex parser and cleared by system resets (they survive
CC121). Total transpose = app master + file master + file part, baked per-voice
at note-on on **non-drum** channels: pitch and region selection use the
transposed key, while note-off, key pressure, portamento and sostenuto keep
matching on the received key, so a transpose change can never strand a held
note; a note whose transposed key lands outside 0..127 is dropped, not clamped.
`tests/transpose.c` (27 checks) pins survival, ±24 clamping, +200/−200 cent
movement, drum exclusion, drop-not-clamp, no stuck notes and live re-pitching.
E4 does not change the default render; baselines unchanged
(`a585591487d036af` O2 / `5f0a0a29a791fb1c` O0).

**Previous: E5 — Bank select, drum channels and program change (mode-aware)**  
Bank selection was mode-agnostic (`bank = (CC0<<7)|CC32`, so GS `CC0=8` gave bank 1024 → bank 0). Now `tsf_channel_program_change(f, ch, program)` resolves the preset from a selectable bank mode (`tsf_set_bank_mode`: GS [default], GM, GM2, XG, MMA; `tsf_lock_bank_mode` pins it), the channel's CC0/CC32 and its drum flag, applying the per-mode rules and fallbacks (melodic exact→bank 0→keep current; drum exact kit→(128,kit)→(128,0)). `tsf_resolve_preset(f, msb, lsb, program, is_drum)` is the pure (const) version for preloading a song's instruments (KANTA C6). `tsf_channel_set_presetnumber` is unchanged. New multi-bank fixture `examples/multibank.sf2` (`tools/make-multibank-fixture.py`) + `tests/bank.c` pin the mode table, fallbacks and the prove-it-first (GS CC0=8 → bank 8). E5 does not change the default render, so baselines are unchanged (`a585591487d036af` O2). KANTA-side wiring (CC0/CC32/PC through the JNI, prefetch via `tsf_resolve_preset`) landed in KANTA PR #238 (merged 2026-12-15).

**Previous: E3 — Resets that follow MIDI (GM power-on + CC121)**  
`tsf_reset_channels(f)` resets every channel in place (no free, no alloc) to GM power-on defaults (program 0, bank 0, CC7 = 100, CC10 = 64, CC11 = 127, CC91 = 0, CC93 = 0, range 2, tuning 0, key shift 0, drum flag only on channel 10); GM System On / GS Reset / XG System On will call it (E6). CC121 (ALL_PARAMS_CHANGE) now follows the KANTA reset contract: it resets pitch bend, channel + poly pressure, CC1, CC11 → 127, CC64–69 (releasing pedal-held notes) and RPN/NRPN, and **keeps** program, bank, CC7, CC10, CC91–95, CC70–79, pitch-bend range, fine/coarse tuning and key shift — the old handler wiped volume, pan, bank, tuning, range and key shift. `tsf_channel_init` now starts channels at the same GM power-on state (most visibly CC7 = 100 instead of full scale), which changes the default level of channels with no explicit CC7; baselines re-recorded (`a585591487d036af` O2 / `5f0a0a29a791fb1c` O0, deterministic). `tsf_channel_set_drum` / `tsf_channel_is_drum` expose the new drum flag (E5 consumes it). `tests/resets.c` pins it, including fresh-channel == reset-channel.

**Previous: `90a531e` + `3046564` — SF2-Spec LFO and Voice Memory Safety**  
Both LFOs are now the SF2.04 8.1.3 triangles: the raw FreqModLFO/FreqVibLFO value is the absolute frequency in cents (0 = the 8.176 Hz spec default) and the non-spec random/sine low-bit selector is gone (`tests/lfo.c` pins shape, frequency and determinism). Fresh voice slots are zeroed at both allocation sites and channel ownership is assigned before the modulator pass — previously channel-note audio depended on heap garbage in the slot, which the old committed aarch64 baselines had frozen in place. The aarch64 baselines are re-recorded (`5afbf34b0051aa20` O2 / `b285dba62081532c` O0, deterministic across build directories); the CI-platform baselines (x86_64 gcc/clang/stbvorbis/m32, aarch64) need one `record_baseline` workflow pass to re-record after this change.

**Previous: `4dfd6c5` — Mapped-Memory Lazy Sample Loading (real)**  
Metadata-only load: the smpl chunk is never decoded, `fontSamples16` points at caller-owned bytes, and lazy output is bit-identical to eager. `tsf_load_filename_lazy` owns its mmap, `tsf_load_memory_lazy` reads from your buffer, `tsf_load_lazy_mapped` takes any source, `tsf_prefetch_preset` warms the pages a preset will read under the advisory `tsf_set_lazy_cache_limit` budget. Residency is managed by the OS — no decode cache, no re-encode. A parity test lane (eager vs lazy-memory vs lazy-file, identical audio) guards it.

**Previous: `cc61b59` — Phase 3 Lazy Sample Loading (superseded)**  
The first lazy attempt never read the file (empty-buffer copy, zero-fill fallback, silent playback) and was replaced by the mapped-memory design above.

**Previous: `b7692fe` — FluidSynth Parity**  
Chorus, reverb, LFO waveforms, poly pressure, portamento, sostenuto, GS key shift, bank-select/drum program change, GS SysEx. All hardening tests pass.

**Previous: `08de335` — PCM16 Storage**  
Halved sample memory, bounded reads, controller reset, SF3 fixture.

**Previous: `a272fe3` — Quality Engine**  
Catmull-Rom interpolation, SF2 modulators, chorus/reverb stages, playback wrapper.