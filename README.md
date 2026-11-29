# TinySoundFont
SoundFont2 synthesizer library in a single C/C++ file

## Overview

TinySoundFont is a software synthesizer using SoundFont2 sound bank files.

The library is a single C header file so it is extremely simple to integrate in your C/C++ projects.

```c++
#define TSF_IMPLEMENTATION
#include "tsf.h"

...

tsf* TinySoundFont = tsf_load_filename("soundfont.sf2");
tsf_set_output(TinySoundFont, TSF_MONO, 44100, 0); //sample rate
tsf_note_on(TinySoundFont, 0, 60, 1.0f); //preset 0, middle C
short HalfSecond[22050]; //synthesize 0.5 seconds
tsf_render_short(TinySoundFont, HalfSecond, 22050, 0);
```

The library code is based on [SFZero by Steve Folta](https://github.com/stevefolta/SFZero).

## What this fork adds

This fork improves sound-bank compatibility, playback controls and checks for
damaged files. The latest Android-focused work is published in the
[`08de335`](https://github.com/usermalik20-del/tinysoundfont/commit/08de335c8290a58ee95ee2a16ccfcd61f528a705)
release commit below; it is a fork-specific improvement, not an upstream release.

- **Less memory for SF2 samples.** PCM16 keeps the bank's original 16-bit samples
  instead of expanding each to 32 bits. This halves sample storage, not the
  app's total memory use.
- **SF3/Ogg support.** The optional `stb_vorbis` decoder opens compressed banks.
  Their decoded samples still use 32-bit storage; the PCM16 saving does not apply.
- **Expressive playback.** Supported controls include mod wheel, channel
  pressure, sustain, pitch bend and chorus/reverb sends. The host must enable
  chorus and reverb. This is not complete SoundFont support: key-by-key pressure
  and some bank instruction combinations remain unsupported or need more checks.
- **Safer loading and playback.** Tests cover damaged files, failed allocations,
  sample boundaries and note releases. Resetting controllers now also centers
  pitch bend, clears mod wheel/pressure and releases pedal-held notes.
- **Tested voice limits.** The engine can reserve voices in advance and make room
  for a new note when full. The Android KANTA integration adds an opening-time
  limit of 1–1024 voices, keeping 128 as its default. This does not mean every
  device can play 1024 voices smoothly.
- **Native diagnostics in the Android integration.** KANTA's C interface reports
  sample storage and memory, preset/region counts, voice counts and frames
  rendered. There is no new app screen or Java/JNI interface, and these numbers
  do not measure audio underruns. This KANTA-specific API is not part of the
  fork's standalone header.

### Large-bank check: HiDef

The exact 4,235,617,758-byte HiDef bank passed bounded structure and sample-region
checks: **1,328 presets, 14,393 regions, and no unsafe regions found**.

| Sample storage for this bank | Allocation, including one padding sample |
| --- | ---: |
| Previous 32-bit storage | 5,646,333,796 bytes · about 5.26 GiB |
| PCM16 storage | 2,823,166,898 bytes · about 2.63 GiB |
| Saving in sample storage | **50%** |

This checks the bank's structure and calculates the required sample allocation.
**Full HiDef loading and playback on a physical device have not been verified.**
Samples are still loaded eagerly; there is no lazy-loading cache. A device needs
available memory for samples, the app and the rest of the system.

Checked file SHA-256:
`ec6c44252915bd2c49d8caa48a7dc8df1aebb0fbc5cf5e5ee9a38ff412837750`.

### Which approach fits?

This is a feature guide, **not a speed, sound-quality or memory benchmark**.
“Basic software synth” means a simple tone generator, not a particular product.

| Approach | What it provides | Sound-bank playback | Main consideration |
| --- | --- | --- | --- |
| **This TinySoundFont fork** | A small, embeddable synthesizer | SF2; SF3 with an optional decoder | Host app owns audio output; some SoundFont features remain limited |
| **[FluidSynth](https://www.fluidsynth.org/)** | A dedicated SoundFont synthesizer | SF2; SF3 support depends on the build | A broader library to integrate; compare on your own device and bank |
| **[Android system MIDI](https://developer.android.com/media/platform/midi)** | Connections and messages for MIDI devices/apps | Does not itself supply a SoundFont synthesizer | Pair it with a sound engine or external instrument |
| **Basic software synth** | Simple generated tones | Only if bank support is added | Useful when recorded instrument banks are not needed |

### What has—and has not—been checked

Native tests cover PCM16 versus equivalent 32-bit sample playback, SF3 fixtures,
controllers, effects, voice stealing and allocation-free rendering after setup.
Android assembly and lint passed, and ARM64 compilation was checked. Undefined
behavior checks (UBSan) passed for focused native tests and additional fork
regressions.

**Limitations:** AddressSanitizer (ASan) could not run in the local sandbox, so
memory-safety and leak checks cannot be signed off from local runs alone. The
four affected CI audio references now use actual CI renders with the intentional
sample-tail safety guard; PCM16 remains byte-exact with the bounded float path.
These hashes are toolchain-specific, not portable audio-quality fingerprints;
see [baseline provenance and reproduction](tests/baselines/README.md). There are
no verified physical-device HiDef playback, sustained-load, memory-pressure or
audio-underrun results yet.
These checks are not a promise that every bank or device will work.

## Documentation

The API documentation can be found on [top of the library source code](https://github.com/schellingb/TinySoundFont/blob/master/tsf.h).

There are also [examples available](https://github.com/schellingb/TinySoundFont/tree/master/examples) which come with a sample SoundFont file and build and play sound on Win32, Win64, Linux and MacOSX with no further dependencies.

## Dependencies

C standard libraries for fopen, math and malloc (can be removed by providing custom functions with #defines).

## Strict No LLM / No AI Policy
No LLMs for issues. No LLMs for source contributions/patches/pull requests.

AI must not be used to generate code for contributions to this project.

Any pull request to this project will ask you to confirm that you are the author and that you are contributing your changes under the license of the project.

## License

TinySoundFont is available under the [MIT license](https://choosealicense.com/licenses/mit/).
