/* TinySoundFont - v0.9 - SoundFont2 synthesizer - https://github.com/schellingb/TinySoundFont
                                     no warranty implied; use at your own risk
   Do this:
      #define TSF_IMPLEMENTATION
   before you include this file in *one* C or C++ file to create the implementation.
   // i.e. it should look like this:
   #include <stddef.h>
   #include ...
   #include ...
   #define TSF_IMPLEMENTATION
   #include "tsf.h"

   [OPTIONAL] #define TSF_NO_STDIO to remove stdio dependency
   [OPTIONAL] #define TSF_MALLOC, TSF_REALLOC, and TSF_FREE to avoid stdlib.h
   [OPTIONAL] #define TSF_MEMCPY, TSF_MEMSET to avoid string.h
   [OPTIONAL] #define TSF_POW, TSF_POWF, TSF_EXPF, TSF_LOG, TSF_TAN, TSF_LOG10, TSF_SQRT to avoid math.h

   [OPTIONAL] #define TSF_NO_VOICE_STEALING to drop new notes (instead of stealing the oldest
              voice) when a tsf_set_max_voices limit is reached and no voice is releasing

#include <stddef.h>

   HARDENING NOTES (this copy)
     - SoundFont loading validates all table indices and sizes and fails cleanly on corrupt input
     - Sample buffer has one padding sample so interpolation can never read past the end
     - Invalid channel / controller / velocity input is clamped or rejected instead of misbehaving

   QUALITY DEFAULTS (this fork)
     - Catmull-Rom spline interpolation instead of linear (TSF_HIGH_QUALITY_INTERPOLATION,
       define it to 0 for the old linear path)
     - RBJ low-pass biquad with clamped coefficients that ramps between blocks
       instead of jumping, so cutoff modulation no longer zippers
     - SF2 modulators (per zone and per preset, plus the SF2 default set) with
       note-on sources (velocity, key) and continuously updated sources
       (MIDI CC, channel pressure, pitch wheel) driving filter cutoff,
       attenuation, vibrato / mod LFO depths, pitch and effect sends
     - ChorusEffectsSend and ReverbEffectsSend generators plus a chorus and
       reverb stage (tsf_set_effects, CC91 / CC93)

   NOT IMPLEMENTED (and not claimed)
     - The SF2.01 8.4.2 "velocity to filter cutoff" default modulator is
       installed but neutralised, exactly like FluidSynth does, because the
       specification's own definition is inconsistent; set
       TSF_DEFAULT_VELOCITY_TO_FILTER to 1 to enable it
     - Modulator destinations other than the ones listed above are ignored
     - Effect sends are applied to the mix as a whole, not per voice
     - Poly (key) pressure is not tracked, so modulators using it evaluate to 0

   LICENSE (MIT)

   Copyright (C) 2017-2025 Bernhard Schelling
   Based on SFZero, Copyright (C) 2012 Steve Folta (https://github.com/stevefolta/SFZero)

   Permission is hereby granted, free of charge, to any person obtaining a copy of this
   software and associated documentation files (the "Software"), to deal in the Software
   without restriction, including without limitation the rights to use, copy, modify, merge,
   publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons
   to whom the Software is furnished to do so, subject to the following conditions:

   The above copyright notice and this permission notice shall be included in all
   copies or substantial portions of the Software.

   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
   INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
   PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE
   LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
   TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
   USE OR OTHER DEALINGS IN THE SOFTWARE.

*/

#ifndef TSF_INCLUDE_TSF_INL
#define TSF_INCLUDE_TSF_INL

#ifdef __cplusplus
extern "C" {
#  define CPP_DEFAULT0 = 0
#else
#  define CPP_DEFAULT0
#endif

//define this if you want the API functions to be static
#ifdef TSF_STATIC
#define TSFDEF static
#else
#define TSFDEF extern
#endif

// The load functions will return a pointer to a struct tsf which all functions
// thereafter take as the first parameter.
// On error the tsf_load* functions will return NULL most likely due to invalid
// data (or if the file did not exist in tsf_load_filename).
typedef struct tsf tsf;

#ifndef TSF_NO_STDIO
// Directly load a SoundFont from a .sf2 file path
TSFDEF tsf* tsf_load_filename(const char* filename);
#endif

// Load a SoundFont from a block of memory
TSFDEF tsf* tsf_load_memory(const void* buffer, int size);

// Stream structure for the generic loading
struct tsf_stream
{
	// Custom data given to the functions as the first parameter
	void* data;

	// Function pointer will be called to read 'size' bytes into ptr (returns number of read bytes)
	int (*read)(void* data, void* ptr, unsigned int size);

	// Function pointer will be called to skip ahead over 'count' bytes (returns 1 on success, 0 on error)
	int (*skip)(void* data, unsigned int count);
};

// Generic SoundFont loading method using the stream structure above
TSFDEF tsf* tsf_load(struct tsf_stream* stream);

/* Lazy loading flags */
#define TSF_LOAD_LAZY_SAMPLES   0x01   /* defer sample loading, mmap file */
#define TSF_LOAD_PREFETCH_NEXT  0x02   /* enable background prefetch on program change */

#include <stddef.h>

// Load a SoundFont with lazy sample loading from a .sf2 file path
#ifndef TSF_NO_STDIO
TSFDEF tsf* tsf_load_filename_lazy(const char* filename, unsigned int flags);
#endif
// Load a SoundFont with lazy sample loading from a memory buffer
TSFDEF tsf* tsf_load_memory_lazy(const void* buffer, int size, unsigned int flags);
// Load SoundFont metadata only; sample bytes are read on demand from
// caller-owned storage (an mmap'd file region or the buffer itself).
TSFDEF tsf* tsf_load_lazy_mapped(struct tsf_stream* stream, int validated_pcm, const void* smpl_base, size_t smpl_size);
// Locate the smpl chunk data inside a RIFF/SF2 image. 1 on success;
// out_offset/out_size receive the data offset and byte size.
TSFDEF int tsf_find_smpl(const void* buffer, size_t total, size_t* out_offset, size_t* out_size);
// Set the advisory prefetch budget for lazy sample pages (0 = unlimited)
TSFDEF void tsf_set_lazy_cache_limit(tsf* f, size_t max_bytes);
// Prefetch (warm) the sample pages a preset will read
TSFDEF void tsf_prefetch_preset(tsf* f, int preset_index);

/* E14: zero-copy sample loading — the public half of the mapped-lazy design.
 *
 * tsf_probe_smpl_chunk walks a RIFF image through 'stream' WITHOUT reading
 * sample data and reports the byte offset and size of the PCM16 'smpl'
 * sub-chunk. Returns 0 for SF3 / compressed banks or malformed files. The
 * offset is relative to the start of the stream (for a file mmap, that is
 * the file offset of the first sample byte; keep it even — the caller
 * aligns the mapping).
 *
 * tsf_load_with_external_pcm16 loads the presets from 'stream' but reads the
 * samples from caller-owned little-endian PCM16 memory (for example an mmap
 * of the file at the probed offset). 'samples' must stay valid until
 * tsf_close; the engine never frees it. Returns NULL on big-endian hosts,
 * for SF3 / compressed banks, or when the image is not a plain PCM16 bank.
 *
 * tsf_preset_sample_ranges enumerates the sample frame ranges a preset can
 * play for a key window, for page-in / prefetch before playback. The
 * callback receives [start, end) in frames into the sample bank. */
TSFDEF int tsf_probe_smpl_chunk(struct tsf_stream* stream, unsigned long long* offset, unsigned int* bytes);
TSFDEF tsf* tsf_load_with_external_pcm16(struct tsf_stream* stream, const short* samples, unsigned int frames);
TSFDEF int tsf_preset_sample_ranges(const tsf* f, int preset_index, int key_lo, int key_hi,
                                    void (*cb)(void* user, unsigned int start, unsigned int end), void* user);

// Copy a tsf instance from an existing one, use tsf_close to close it as well.
// All copied tsf instances and their original instance are linked, and share the underlying soundfont.
// This allows loading a soundfont only once, but using it for multiple independent playbacks.
// (This function isn't thread-safe without locking.)
TSFDEF tsf* tsf_copy(tsf* f);

// Free the memory related to this tsf instance
TSFDEF void tsf_close(tsf* f);

// Stop all playing notes immediately and reset all channel parameters
TSFDEF void tsf_reset(tsf* f);

/* Reset every channel in place to GM power-on defaults: program 0, bank 0,
 * CC7 = 100, CC10 = 64, CC11 = 127, CC91 = 0, CC93 = 0, pitch-bend range 2,
 * tuning 0, key shift 0, and the drum flag on channel 10 (index 9) only.
 * "In place" means no free and no allocation: only channels that already
 * exist are touched, so a GM System On before the first note is a no-op and
 * later channels take the same power-on defaults from their init. Pedal-held
 * notes are released; actively sounding notes are not ended (use
 * tsf_channel_note_off_all or tsf_reset for that). GM System On / GS Reset /
 * XG System On call this (E6). CC91 defaults to 0 because FluidSynth's
 * power-on reverb send is 0; a GS-accurate mode may use 40.
 * tsf_reset keeps its full-synth meaning. */
TSFDEF void tsf_reset_channels(tsf* f);

// Returns the preset index from a bank and preset number, or -1 if it does not exist in the loaded SoundFont
TSFDEF int tsf_get_presetindex(const tsf* f, int bank, int preset_number);

// Returns the number of presets in the loaded SoundFont
TSFDEF int tsf_get_presetcount(const tsf* f);

// Returns the name of a preset index >= 0 and < tsf_get_presetcount()
TSFDEF const char* tsf_get_presetname(const tsf* f, int preset_index);

// Returns the name of a preset by bank and preset number
TSFDEF const char* tsf_bank_get_presetname(const tsf* f, int bank, int preset_number);

// Supported output modes by the render methods
enum TSFOutputMode
{
	// Two channels with single left/right samples one after another
	TSF_STEREO_INTERLEAVED,
	// Two channels with all samples for the left channel first then right
	TSF_STEREO_UNWEAVED,
	// A single channel (stereo instruments are mixed into center)
	TSF_MONO
};

// Bank selection mode for tsf_channel_program_change / tsf_resolve_preset.
// The default is TSF_BANK_GS, matching FluidSynth's "gs" default. A program
// change resolves its bank from the mode, the channel's CC0/CC32 and its drum
// flag (see the mode rules in HARDENING.md).
enum TSFBankMode
{
	TSF_BANK_GS = 0,   // melodic bank = CC0 (MSB only); drum bank = 128 + MSB (else 128)
	TSF_BANK_GM,       // melodic bank = 0; drum bank = 128
	TSF_BANK_GM2,      // CC0 121 -> melodic (bank = CC32); CC0 120 -> drum; drum bank = 128
	TSF_BANK_XG,       // CC0 0 -> variation (bank = CC32); CC0 64 -> SFX; CC0 127 -> drum
	TSF_BANK_MMA       // bank = CC0 * 128 + CC32
};

// Thread safety:
//
// 1. Rendering / voices:
//
// Your audio output which calls the tsf_render* functions will most likely
// run on a different thread than where the playback tsf_note* functions
// are called. In which case some sort of concurrency control like a
// mutex needs to be used so they are not called at the same time.
// Alternatively, you can pre-allocate a maximum number of voices that can
// play simultaneously by calling tsf_set_max_voices after loading.
// That way memory re-allocation will not happen during tsf_note_on and
// TSF should become mostly thread safe.
// There is a theoretical chance that ending notes would negatively influence
// a voice that is rendering at the time but it is hard to say.
// Also be aware, this has not been tested much.
//
// 2. Channels:
//
// Calls to tsf_channel_set_... functions may allocate new channels
// if no channel with that number was previously used. Make sure to
// create all channels at the beginning as required if you call tsf_render*
// from a different thread.

// Setup the parameters for the voice render methods
//   outputmode: if mono or stereo and how stereo channel data is ordered
//   samplerate: the number of samples per second (output frequency)
//   global_gain_db: volume gain in decibels (>0 means higher, <0 means lower)
TSFDEF void tsf_set_output(tsf* f, enum TSFOutputMode outputmode, int samplerate, float global_gain_db CPP_DEFAULT0);

// Set the global gain as a volume factor
//   global_gain: the desired volume where 1.0 is 100%
TSFDEF void tsf_set_volume(tsf* f, float global_gain);

// Enable the built-in chorus and reverb effect stage, with each level from 0.0
// (off) to 1.0 (full). Buffers are allocated here so rendering stays
// allocation free. The amount of effect that is actually applied is scaled by
// the sends of the currently playing voices (the region ChorusEffectsSend and
// ReverbEffectsSend generators, their modulators and the per channel sends).
//   (tsf_set_effects returns 0 if the buffers could not be allocated)
TSFDEF int tsf_set_effects(tsf* f, float chorus_level, float reverb_level);

// Configure the chorus part of the effect stage independently of reverb.
//   nr_voices: 1..TSF_FX_MAX_CHORUS independent mono delay lines (FluidSynth uses 2)
//   level: 0.0 (off) .. 1.0
//   speed_hz: LFO rate in Hz (0.05 .. 10)
//   depth_ms: LFO depth in ms (0 .. 50)
//   type: 0 = sine, 1 = square (GS convention)
TSFDEF int tsf_set_chorus(tsf* f, int nr_voices, float level, float speed_hz, float depth_ms, int type);

// Configure the reverb part of the effect stage.
//   roomsize: 0.0 .. 1.0 (comb feedback, bigger room)
//   damping: 0.0 .. 1.0 (one-pole low-pass on the comb feedback)
//   width: 0.0 .. 100.0 (100 = full stereo)
//   level: 0.0 (off) .. 1.0
TSFDEF int tsf_set_reverb_params(tsf* f, float roomsize, float damping, float width, float level);

// Query the current effect stage configuration (values when the stage is off
// are the defaults the next enable call would start from).
TSFDEF int tsf_get_chorus_params(tsf* f, int* nr_voices, float* level, float* speed_hz, float* depth_ms, int* type);
TSFDEF int tsf_get_reverb_params(tsf* f, float* roomsize, float* damping, float* width, float* level);

/* System Exclusive support (E6): one entry point covering the Universal
 * (7E/7F), Roland GS DT1 and Yamaha XG messages. The data may include the
 * leading 0xF0 and/or trailing 0xF7 or omit them; the device ID is accepted
 * for any value (default). Returns 1 when the message was recognised and
 * acted on, 0 when it was ignored or invalid (bad checksum, too short, or a
 * manufacturer this engine does not implement).
 *
 *  - Universal: GM / GM2 System On (bank mode + channel reset), GM System Off
 *    (no reset), Master Volume, Master Fine Tuning and Master Coarse Tuning.
 *  - GS DT1: GS Reset / Mode Off, SC-88 System Mode Set, master volume /
 *    key-shift / pan, and the part parameters (bank = CC0, program, use-for-
 *    rhythm-part, part key shift, level = CC7, pan = CC10, chorus send = CC93,
 *    reverb send = CC91). Multi-byte DT1 writes consecutive addresses. The
 *    Roland checksum is validated.
 *  - XG: System On / Off, master volume / transpose, and the part parameters
 *    (bank MSB = CC0 / LSB = CC32, program, part mode, note shift, volume,
 *    pan, sends). XG MSB 127 makes the channel a drum channel on any note.
 *
 * The GS part transpose (40 1x 16) and XG note shift (08 nn 08) feed the E4
 * file part-transpose layer; the GS/XG/universal master key shift feed the
 * E6 file master-transpose layer. Drum channels are never transposed. */
TSFDEF int tsf_sysex(tsf* f, const unsigned char* data, int len);

/* Backward-compatible wrapper: decodes a Roland GS DT1 message (no 0xF0/0xF7)
 * by routing it through tsf_sysex. New code should call tsf_sysex directly. */
TSFDEF int tsf_sysex_gs(tsf* f, const unsigned char* data, int len);

/* GS preset numbers (Roland SC-88/88Pro):
 * Reverb: 0=Room1, 1=Room2, 2=Room3, 3=Hall1, 4=Hall2, 5=Plate, 6=Delay, 7=PanningDelay
 * Chorus: 0=Chorus1, 1=Chorus2, 2=Chorus3, 3=Chorus4, 4=Feedback, 5=Flanger,
 *         6=ShortDelay, 7=ShortDelayFB
 */
TSFDEF int tsf_set_reverb_preset(tsf* f, int preset);
TSFDEF int tsf_set_chorus_preset(tsf* f, int preset);
/* E10: GS 40 01 3C reverb pre-delay, 0-100 ms (clamped). Works whether or
 * not the effects stage is currently active. */
TSFDEF int tsf_set_reverb_predelay(tsf* f, float ms);

/* E13: output limiter. A stereo-linked peak limiter on the final output stage
 * (after the effects and after the E6 master bus), so the rendered signal
 * never exceeds the threshold.
 *   enabled: 0 = bypass (the DEFAULT: the output is bit-identical to a build
 *            without the limiter), 1 = limit
 *   threshold_db: the output ceiling in dBFS, clamped to [-60, 0]
 * One gain is derived from max(|L|, |R|) and applied to both channels (mono
 * output limits its single channel). Attack is immediate; the gain recovers
 * with a one-pole release of ~100 ms. While the signal stays below the
 * threshold the gain is exactly 1.0 and no sample is touched, so quiet
 * material renders bit-identically with the limiter on or off.
 * Constant CPU: a few operations per frame, no allocation (safe in the render
 * thread). The state is not cleared by tsf_reset (like the effect buffers, it
 * is transport-adjacent filter state: a seek does not reset the effect
 * reverb tail either). Returns 1. */
TSFDEF int tsf_set_limiter(tsf* f, int enabled, float threshold_db);

// Set the maximum number of voices to play simultaneously
// Depending on the soundfond, one note can cause many new voices to be started,
// so don't keep this number too low or otherwise sounds may not play.
//   max_voices: maximum number to pre-allocate and set the limit to
//   (tsf_set_max_voices returns 0 if allocation failed, otherwise 1)
TSFDEF int tsf_set_max_voices(tsf* f, int max_voices);

// Start playing a note
//   preset_index: preset index >= 0 and < tsf_get_presetcount()
//   key: note value between 0 and 127 (60 being middle C)
//   vel: velocity as a float between 0.0 (equal to note off) and 1.0 (full)
//   bank: instrument bank number (alternative to preset_index)
//   preset_number: preset number (alternative to preset_index)
//   (tsf_note_on returns 0 if the allocation of a new voice failed, otherwise 1)
//   (tsf_bank_note_on returns 0 if preset does not exist or allocation failed, otherwise 1)
TSFDEF int tsf_note_on(tsf* f, int preset_index, int key, float vel);
/* DEPRECATED: Like tsf_note_on but forces a glide from the previous note
 * using the current CC5/CC37 time (or 100 ms if that is 0). The MIDI
 * portamento flag (status 0xB8-0xBF) is no longer the portamento trigger. */
TSFDEF int tsf_note_on_glissando(tsf* f, int preset_index, int key, float vel);
static int tsf_note_on_internal(tsf* f, int preset_index, int key, float vel, int glissando);
TSFDEF int tsf_bank_note_on(tsf* f, int bank, int preset_number, int key, float vel);

// Stop playing a note
//   (bank_note_off returns 0 if preset does not exist, otherwise 1)
TSFDEF void tsf_note_off(tsf* f, int preset_index, int key);
TSFDEF int  tsf_bank_note_off(tsf* f, int bank, int preset_number, int key);

// Stop playing all notes (end with sustain and release)
TSFDEF void tsf_note_off_all(tsf* f);

// Returns the number of active voices
TSFDEF int tsf_active_voice_count(tsf* f);

// Render output samples into a buffer
// You can either render as signed 16-bit values (tsf_render_short) or
// as 32-bit float values (tsf_render_float)
//   buffer: target buffer of size samples * output_channels * sizeof(type)
//   samples: number of samples to render
//   flag_mixing: if 0 clear the buffer first, otherwise mix into existing data
TSFDEF void tsf_render_short(tsf* f, short* buffer, int samples, int flag_mixing CPP_DEFAULT0);
TSFDEF void tsf_render_float(tsf* f, float* buffer, int samples, int flag_mixing CPP_DEFAULT0);

// Higher level channel based functions, set up channel parameters
//   channel: channel number
//   preset_index: preset index >= 0 and < tsf_get_presetcount()
//   preset_number: preset number (alternative to preset_index)
//   flag_mididrums: 0 for normal channels, otherwise apply MIDI drum channel rules
//   bank: instrument bank number (alternative to preset_index)
//   pan: stereo panning value from 0.0 (left) to 1.0 (right) (default 0.5 center)
//   volume: linear volume scale factor (default 1.0 full)
//   pitch_wheel: pitch wheel position 0 to 16383 (default 8192 unpitched)
//   pitch_range: range of the pitch wheel in semitones (default 2.0, total +/- 2 semitones)
//   tuning: tuning of all playing voices in semitones (default 0.0, standard (A440) tuning)
//   flag_sustain: 0 to end notes that were held sustained and disable holding sustain otherwise enable it
//   (tsf_set_preset_number and set_bank_preset return 0 if preset does not exist, otherwise 1)
//   (tsf_channel_set_... return 0 if a new channel needed allocation and that failed, otherwise 1)
TSFDEF int tsf_channel_set_presetindex(tsf* f, int channel, int preset_index);
TSFDEF int tsf_channel_set_presetnumber(tsf* f, int channel, int preset_number, int flag_mididrums CPP_DEFAULT0);
TSFDEF int tsf_channel_set_bank(tsf* f, int channel, int bank);
TSFDEF int tsf_channel_set_bank_preset(tsf* f, int channel, int bank, int preset_number);
/* E5: bank-mode-aware program change. Resolves the preset from the bank mode,
 * the channel's CC0/CC32 and its drum flag, applying the mode rules + fallbacks
 * (see tsf_resolve_preset). Keeps the current preset and returns 0 if nothing
 * matches. tsf_channel_set_presetnumber is unchanged for backward compatibility. */
TSFDEF int tsf_channel_program_change(tsf* f, int channel, int program);
/* E5: set / pin the bank selection mode (enum TSFBankMode). */
TSFDEF void tsf_set_bank_mode(tsf* f, int mode);
TSFDEF void tsf_lock_bank_mode(tsf* f, int lock);
/* E5: pure bank-resolution helper (no channel side effects). Applies the same
 * mode rules + fallbacks as tsf_channel_program_change; returns a preset index,
 * or -1 when nothing matches (caller keeps the current preset). Used by KANTA
 * to preload a song's instruments before playback. */
TSFDEF int tsf_resolve_preset(const tsf* f, int bank_msb, int bank_lsb, int program, int is_drum);
/* E4: app-owned transpose / tune / gain layers (survive CC121 + GS/GM/XG resets).
 * tsf_set_master_transpose is whole semitones, clamped to -24..+24, applied to
 * non-drum voices. tsf_set_master_tune is fine cents, re-pitching held voices.
 * The per-channel user gain is a multiplier after CC7/CC11/part level.
 * Total transpose = app master + file master + file part (E6 file layers below,
 * set by tsf_sysex), which survive CC121 but are cleared by system resets. */
TSFDEF int tsf_set_master_transpose(tsf* f, int semitones);
TSFDEF int tsf_set_master_tune(tsf* f, float cents);
/* E6 file layers (set by tsf_sysex; cleared by GM/GS/XG system messages).
 * tsf_set_file_master_transpose is whole semitones -24..+24 (GS 40 00 05 /
 * XG 00 00 06 / universal coarse tuning); the per-channel part transpose is
 * the same range (GS 40 1x 16 / XG 08 nn 08). Both are pitch-only. */
TSFDEF int tsf_set_file_master_transpose(tsf* f, int semitones);
TSFDEF int tsf_channel_set_file_part_transpose(tsf* f, int channel, int semitones);
TSFDEF int tsf_channel_set_user_gain(tsf* f, int channel, float gain);

/* E8: level-curve compatibility. By default the engine uses the SF2 /
 * FluidSynth curves: velocity att = min(96, -40*log10(vel)); CC7 and CC11 each
 * contribute min(96, -40*log10(cc/127)) dB and add; the initial-attenuation
 * generator is scaled by 0.4 (EMU). tsf_set_compat(f, TSF_COMPAT_CLASSIC_CURVES)
 * restores the pre-E8 curves (linear velocity, cubed CC7*CC11, unscaled
 * attenuation) so existing mixes that were calibrated against them keep their
 * level. */
enum
{
	TSF_COMPAT_CLASSIC_CURVES = 1,
	/* E9: keep the pre-E9 voice handling. A note-on for a key that is already
	 * sounding then stacks a new voice instead of releasing the old one, and
	 * the overflow steal order is the old "furthest into release, else
	 * oldest" rule instead of the weighted score below. */
	TSF_COMPAT_CLASSIC_VOICE_HANDLING = 2,
	/* E11: install the GM2 sound-controller default modulators (CC71 -> Q,
	 * CC72 -> vol release, CC73 -> vol attack, CC74 -> filter cutoff,
	 * CC75 -> vol decay, bipolar around 64). Off by default. */
	TSF_COMPAT_GM2_SOUND_CONTROLLERS = 4
};
TSFDEF int tsf_set_compat(tsf* f, int flags);
TSFDEF void tsf_lock_effects(tsf* f, int on);

/* E9: same-note retrigger and weighted voice stealing. */
/* Overflow weights. The score of a sounding voice is the sum of
 *   percussion  if its channel is a drum channel (E5 drum flag)
 *   released    if it has already received a note-off (in its release phase)
 *   sustained   if it is held by the sustain (CC64) or sostenuto (CC66) pedal
 *   important   if its channel was marked with tsf_channel_set_important
 *   volume * amplitude, where amplitude is the voice's own output level
 *               (initial attenuation, velocity and envelope) normalised to 0..1
 *   age / (1 + secondsActive), where secondsActive is the time since the note
 *               started, so a just-started voice gets the full age weight and
 *               older voices approach zero
 * The voice with the LOWEST score is stolen when every voice is busy and a
 * maximum voice count was set with tsf_set_max_voices. The defaults are the
 * values FluidSynth documents for its synth.overflow.* settings: percussion
 * +4000, released -2000, sustained -1000, age 1000, volume 500, important
 * +5000. tsf_set_overflow_weights(f, TSF_NULL) restores those defaults. */
typedef struct tsf_overflow_weights
{
	float percussion; /* +4000 */
	float released;   /* -2000 */
	float sustained;  /* -1000 */
	float age;        /*  1000 */
	float volume;     /*   500 */
	float important;  /* +5000 */
} tsf_overflow_weights;
TSFDEF void tsf_set_overflow_weights(tsf* f, const tsf_overflow_weights* weights);
TSFDEF void tsf_get_overflow_weights(tsf* f, tsf_overflow_weights* weights);
/* Mark a channel as "important": its voices get the overflow.important score
 * (default +5000) so a melody there survives an overflow on the other
 * channels. The flag is app-owned: it survives CC121 and the GM / GS / XG
 * system resets, like the E4 transpose and gain layers. */
TSFDEF int tsf_channel_set_important(tsf* f, int channel, int on);
TSFDEF int tsf_channel_is_important(tsf* f, int channel);
/* Number of voices currently in use (tsf_active_voice_count is the same
 * value; this is the E9 name). */
TSFDEF int tsf_get_voice_count(tsf* f);
TSFDEF int tsf_channel_set_pan(tsf* f, int channel, float pan);
TSFDEF int tsf_channel_set_volume(tsf* f, int channel, float volume);
TSFDEF int tsf_channel_set_pitchwheel(tsf* f, int channel, int pitch_wheel);
TSFDEF int tsf_channel_set_pitchrange(tsf* f, int channel, float pitch_range);
TSFDEF int tsf_channel_set_tuning(tsf* f, int channel, float tuning);
TSFDEF int tsf_channel_set_sustain(tsf* f, int channel, int flag_sustain);

// Start or stop playing notes on a channel (needs channel preset to be set)
//   channel: channel number
//   key: note value between 0 and 127 (60 being middle C)
//   vel: velocity as a float between 0.0 (equal to note off) and 1.0 (full)
//   (tsf_channel_note_on returns 0 on allocation failure of new voice, otherwise 1)
TSFDEF int tsf_channel_note_on(tsf* f, int channel, int key, float vel);
/* DEPRECATED: MIDI note-on that forces a glide from the previous note using
 * the current CC5/CC37 time (or 100 ms if that is 0). The portamento flag
 * (status 0xB8-0xBF) is no longer the portamento trigger. */
TSFDEF int tsf_channel_note_on_glissando(tsf* f, int channel, int key, float vel);
TSFDEF void tsf_channel_note_off(tsf* f, int channel, int key);
TSFDEF void tsf_channel_note_off_all(tsf* f, int channel); //end with sustain and release
/* Poly (key) pressure (status 0xA0): per-key value in 0..127, feeds the
 * SF2 poly-pressure modulator source (source operator 10). */
TSFDEF int tsf_channel_key_pressure(tsf* f, int channel, int key, int pressure);
TSFDEF void tsf_channel_sounds_off_all(tsf* f, int channel); //end immediately

// Apply a MIDI control change to the channel (not all controllers are supported!)
//    (tsf_channel_midi_control returns 0 on allocation failure of new channel, otherwise 1)
TSFDEF int tsf_channel_midi_control(tsf* f, int channel, int controller, int control_value);

// Get current values set on the channels
TSFDEF int tsf_channel_get_preset_index(tsf* f, int channel);
TSFDEF int tsf_channel_get_preset_bank(tsf* f, int channel);
TSFDEF int tsf_channel_get_preset_number(tsf* f, int channel);
TSFDEF float tsf_channel_get_pan(tsf* f, int channel);
TSFDEF float tsf_channel_get_volume(tsf* f, int channel);
TSFDEF int tsf_channel_get_pitchwheel(tsf* f, int channel);
TSFDEF float tsf_channel_get_pitchrange(tsf* f, int channel);
TSFDEF float tsf_channel_get_tuning(tsf* f, int channel);
TSFDEF int tsf_channel_set_reverb(tsf* f, int channel, float send);
TSFDEF float tsf_channel_get_reverb(tsf* f, int channel);
TSFDEF int tsf_channel_set_chorus(tsf* f, int channel, float send);
TSFDEF float tsf_channel_get_chorus(tsf* f, int channel);
TSFDEF int tsf_channel_set_pressure(tsf* f, int channel, int pressure);
TSFDEF int tsf_channel_get_pressure(tsf* f, int channel);
/* Sostenuto pedal (CC66). When pressed, the currently sounding notes are
 * latched; they keep ringing after note-off and are released together when
 * the pedal is lifted. */
TSFDEF int tsf_channel_set_sostenuto(tsf* f, int channel, int flag_sostenuto);
/* Drum-channel flag. Channel 10 (index 9) is a drum channel by default and
 * after every tsf_reset_channels; E5 bank/kit resolution consumes the flag. */
TSFDEF int tsf_channel_set_drum(tsf* f, int channel, int on);
TSFDEF int tsf_channel_is_drum(tsf* f, int channel);

#ifdef __cplusplus
#  undef CPP_DEFAULT0
}
#endif

// end header
// ---------------------------------------------------------------------------------------------------------
#endif //TSF_INCLUDE_TSF_INL

#ifdef TSF_IMPLEMENTATION
#undef TSF_IMPLEMENTATION

// The lower this block size is the more accurate the effects are.
// Increasing the value significantly lowers the CPU usage of the voice rendering.
// If LFO affects the low-pass filter it can be hearable even as low as 8.
#ifndef TSF_RENDER_EFFECTSAMPLEBLOCK
#define TSF_RENDER_EFFECTSAMPLEBLOCK 64
#endif

/* E15: the interpolation helpers below are called once per rendered sample per
 * voice. Forcing them inline removes the call, the argument setup and the
 * boundary re-derivation from the innermost loop without changing a single
 * arithmetic operation. Defined outside the TSF_RENDER_EFFECTSAMPLEBLOCK guard
 * so an external definition of that macro cannot hide it. */
#ifndef TSF_FORCE_INLINE
#if defined(_MSC_VER)
#  define TSF_FORCE_INLINE __forceinline
#elif defined(__GNUC__) || defined(__clang__)
#  define TSF_FORCE_INLINE inline __attribute__((always_inline))
#else
#  define TSF_FORCE_INLINE inline
#endif
#endif

// Enable high-quality Catmull-Rom interpolation (default on for quality)
#ifndef TSF_HIGH_QUALITY_INTERPOLATION
#define TSF_HIGH_QUALITY_INTERPOLATION 1
#endif

// Maximum number of modulators stored per region (SF2 files rarely use more)
#ifndef TSF_MAX_MODULATORS
#define TSF_MAX_MODULATORS 8
#endif

// The SF2.01 default "velocity to filter cutoff" modulator (section 8.4.2) is
// broken in the specification itself and is disabled by most synths (FluidSynth
// returns zero for it). Set this to 1 to enable it.
#ifndef TSF_DEFAULT_VELOCITY_TO_FILTER
#define TSF_DEFAULT_VELOCITY_TO_FILTER 0
#endif

// When using tsf_render_short, to do the conversion a buffer of a fixed size is
// allocated on the stack. On low memory platforms this could be made smaller.
// Increasing this above 512 should not have a significant impact on performance.
// The value should be a multiple of TSF_RENDER_EFFECTSAMPLEBLOCK.
#ifndef TSF_RENDER_SHORTBUFFERBLOCK
#define TSF_RENDER_SHORTBUFFERBLOCK 512
#endif

// Grace release time for quick voice off (avoid clicking noise)
#define TSF_FASTRELEASETIME 0.01f

/* Resource limits - adjust or override before including tsf.h */
#ifndef TSF_MAX_SAMPLES
#  define TSF_MAX_SAMPLES (128u * 1024u * 1024u)      /* 128 M samples max */
#endif
#ifndef TSF_MAX_PRESETS
#  define TSF_MAX_PRESETS 4096
#endif
#ifndef TSF_MAX_REGIONS_PER_PRESET
#  define TSF_MAX_REGIONS_PER_PRESET 512
#endif
#ifndef TSF_MAX_HYDRA_RECORDS
#  define TSF_MAX_HYDRA_RECORDS 65536
#endif
#ifndef TSF_MAX_ALLOCATION
#  define TSF_MAX_ALLOCATION (256u * 1024u * 1024u)   /* 256 MiB per single alloc */
#endif
#ifndef TSF_MAX_MIDI_MESSAGES
#  define TSF_MAX_MIDI_MESSAGES 100000
#endif
#ifndef TSF_MAX_MIDI_TRACK_LENGTH
#  define TSF_MAX_MIDI_TRACK_LENGTH (16u * 1024u * 1024u) /* 16 MiB */
#endif

/* Helper: size_t-safe allocation guard */
#define TSF_ALLOC_GUARD(nmemb, size) \
  ((size_t)(nmemb) <= (size_t)-1 / (size) && (size_t)(nmemb) * (size) <= TSF_MAX_ALLOCATION ? (nmemb) : 0)

#if !defined(TSF_MALLOC) || !defined(TSF_FREE) || !defined(TSF_REALLOC)
#  include <stdlib.h>
#  define TSF_MALLOC  malloc
#  define TSF_FREE    free
#  define TSF_REALLOC realloc
#endif

#if !defined(TSF_MEMCPY) || !defined(TSF_MEMSET)
#  include <string.h>
#  define TSF_MEMCPY  memcpy
#  define TSF_MEMSET  memset
#endif

#if !defined(TSF_POW) || !defined(TSF_POWF) || !defined(TSF_EXPF) || !defined(TSF_LOG) || !defined(TSF_TAN) || !defined(TSF_LOG10) || !defined(TSF_SQRT)
#  include <math.h>
#  if !defined(__cplusplus) && !defined(NAN) && !defined(powf) && !defined(expf) && !defined(sqrtf)
#    define powf (float)pow // deal with old math.h
#    define expf (float)exp // files that come without
#    define sqrtf (float)sqrt // powf, expf and sqrtf
#  endif
#  define TSF_POW     pow
#  define TSF_POWF    powf
#  define TSF_EXPF    expf
#  define TSF_LOG     log
#  define TSF_TAN     tan
#  define TSF_LOG10   log10
#  define TSF_SQRTF   sqrtf
#  define TSF_SIN     sin
#endif

#ifndef TSF_NO_STDIO
#  include <stdio.h>
#endif

#define TSF_TRUE 1
#define TSF_FALSE 0
#define TSF_BOOL unsigned char
#define TSF_PI 3.14159265358979323846264338327950288
#define TSF_NULL 0

#ifdef __cplusplus
extern "C" {
#endif

typedef char tsf_fourcc[4];
typedef signed char tsf_s8;
typedef unsigned char tsf_u8;
typedef unsigned short tsf_u16;
typedef signed short tsf_s16;
typedef unsigned int tsf_u32;
typedef char tsf_char20[20];

#define TSF_FourCCEquals(value1, value2) (value1[0] == value2[0] && value1[1] == value2[1] && value1[2] == value2[2] && value1[3] == value2[3])

/* Lazy sample loading: the smpl chunk is never decoded. fontSamples16 points
 * directly at caller-owned bytes (an mmap'd file region or a memory buffer)
 * that must outlive the tsf*, so lazy rendering is bit-identical to eager
 * rendering and the engine never allocates or frees sample bytes. Sample
 * pages are resident only while the OS keeps them; tsf_prefetch_preset warms
 * the pages a preset will read, bounded by the advisory cache limit. */
struct tsf_lazy_context
{
	const tsf_u8* smplBase;     /* first byte of the smpl chunk data (externally owned) */
	size_t smplSize;            /* even byte count of the smpl data */
	size_t cacheLimit;          /* advisory prefetch budget in bytes (0 = unlimited) */
	void* ownedMap;             /* if set, tsf_close unmaps this region (owned mapping) */
	size_t ownedMapSize;
};

/* Caller-owned sample source for tsf_load_lazy_mapped. `base` must remain
 * valid for the lifetime of the returned tsf*. If `ownedMap` is non-NULL the
 * tsf takes ownership of that mapping and unmaps it on close. */
struct tsf_lazy_source
{
	const tsf_u8* base;
	size_t size;
	void* ownedMap;
	size_t ownedMapSize;
};

struct tsf
{
	struct tsf_preset* presets;
	float* fontSamples; /* SF3/Ogg decoded samples retain float precision. */
	tsf_s16* fontSamples16; /* Native SF2 PCM; only one sample buffer is owned. */
	unsigned int sampleTotal; /* Post-decode frame count, excluding interpolation pad. */
	struct tsf_voice* voices;
	struct tsf_channels* channels;

	int presetNum;
	int voiceNum;
	int maxVoiceNum;
	unsigned int voicePlayIndex;

	enum TSFOutputMode outputmode;
	float outSampleRate;
	float globalGainDB;
	int* refCount;
	struct tsf_effects* effects;

	int bankMode;          /* enum TSFBankMode, defaults to TSF_BANK_GS */
	int bankModeLocked;    /* E5: when 1, tsf_set_bank_mode / sysex auto-select are ignored */

	/* E4 app-owned layers (survive CC121, GM/GS/XG resets and seeking). master
	 * transpose is whole semitones (-24..+24), master tune is fine cents. Applied
	 * to the rendered pitch of non-drum voices only. */
	int masterTranspose;
	float masterTune;

	/* E6 file-level sysex layers (universal / GS DT1 / XG). Unlike the E4
	 * app layers, these are cleared by the GM/GM2/GS/XG system messages.
	 * Defaults are neutral (0 / 1.0), so the default render is unchanged. */
	int fileMasterTranspose; /* GS 40 00 05 / XG 00 00 06 / universal 04 04, semitones -24..+24 */
	float fileMasterTune;    /* universal 04 03 fine tuning, cents (0x2000 = 0) */
	float fileMasterVolume;  /* GS 40 00 04 / XG 00 00 04 / universal 04 01, 1.0 = unity */
	float fileMasterPan;     /* GS 40 00 06, -1 (full left) .. +1 (full right), 0 = centre */

	/* E8: compatibility flags (tsf_set_compat). 0 (default) = the SF2 /
	 * FluidSynth level curves. TSF_COMPAT_CLASSIC_CURVES restores the pre-E8
	 * linear velocity + cubed CC7/CC11 curve and unscaled initial attenuation. */
	int compatFlags;
	int effectsLocked; /* E10: when 1, sysex macros for effects are ignored */

	/* E13 output limiter. Stereo-linked peak limiter, the final output
	 * stage (after the effects and the master bus). OFF by default and, while
	 * the signal stays below the threshold, the gain is exactly 1.0 so the
	 * output is bit-identical to a render without a limiter. */
	int limiterEnabled;         /* 0 (default) = bypassed entirely */
	float limiterThresholdDB;   /* threshold in dBFS, clamped to [-60, 0] */
	float limiterThresholdLin;  /* 10^(dB/20) of the threshold, precomputed */
	float limiterReleaseCoef;   /* one-pole release coefficient (~100 ms) */
	float limiterGain;          /* current linked gain, 1.0 = no reduction */
	float limiterRate;          /* sample rate the coefficient was built for */

	/* Lazy loading */
	unsigned int lazyFlags;              /* TSF_LOAD_LAZY_SAMPLES | TSF_LOAD_PREFETCH_NEXT */
	struct tsf_lazy_context* lazy;       /* NULL if not lazy mode */

	/* E9: overflow (voice stealing) weights, seeded with the documented
	 * FluidSynth synth.overflow.* defaults by tsf_load, and the render sample
	 * clock that gives a voice its age (frames rendered since it started). */
	tsf_overflow_weights overflowWeights;
	unsigned int sampleClock;
};

#ifndef TSF_NO_STDIO
static int tsf_stream_stdio_read(void* data, void* ptr, unsigned int size) { return (int)fread(ptr, 1, size, (FILE*)data); }
static int tsf_stream_stdio_skip(void* data, unsigned int count)
{
	FILE* f = (FILE*)data;
	// fseek takes a signed long which can be only 32 bits wide, so skip huge counts in smaller steps
	while (count > 0x40000000u) { if (fseek(f, 0x40000000L, SEEK_CUR)) return 0; count -= 0x40000000u; }
	return !fseek(f, (long)count, SEEK_CUR);
}
TSFDEF tsf* tsf_load_filename(const char* filename)
{
	tsf* res;
	struct tsf_stream stream = { TSF_NULL, tsf_stream_stdio_read, tsf_stream_stdio_skip };
	#if __STDC_WANT_SECURE_LIB__
	FILE* f = TSF_NULL; fopen_s(&f, filename, "rb");
	#else
	FILE* f = fopen(filename, "rb");
	#endif
	if (!f)
	{
		//if (e) *e = TSF_FILENOTFOUND;
		return TSF_NULL;
	}
	stream.data = f;
	res = tsf_load(&stream);
	fclose(f);
	return res;
}
#endif

struct tsf_stream_memory { const char* buffer; unsigned int total, pos; };
static int tsf_stream_memory_read(void* data, void* ptr, unsigned int size) { struct tsf_stream_memory* m = (struct tsf_stream_memory*)data; if (size > m->total - m->pos) size = m->total - m->pos; TSF_MEMCPY(ptr, m->buffer+m->pos, size); m->pos += size; return size; }
static int tsf_stream_memory_skip(void* data, unsigned int count) { struct tsf_stream_memory* m = (struct tsf_stream_memory*)data; if (count > m->total - m->pos) return 0; m->pos += count; return 1; }
TSFDEF tsf* tsf_load_memory(const void* buffer, int size)
{
	struct tsf_stream stream = { TSF_NULL, tsf_stream_memory_read, tsf_stream_memory_skip };
	struct tsf_stream_memory f = { 0, 0, 0 };
	if (!buffer || size <= 0) return TSF_NULL;
	f.buffer = (const char*)buffer;
	f.total = (unsigned int)size;
	stream.data = &f;
	return tsf_load(&stream);
}

enum { TSF_LOOPMODE_NONE, TSF_LOOPMODE_CONTINUOUS, TSF_LOOPMODE_SUSTAIN };

enum { TSF_SEGMENT_NONE, TSF_SEGMENT_DELAY, TSF_SEGMENT_ATTACK, TSF_SEGMENT_HOLD, TSF_SEGMENT_DECAY, TSF_SEGMENT_SUSTAIN, TSF_SEGMENT_RELEASE, TSF_SEGMENT_DONE };

struct tsf_hydra
{
	struct tsf_hydra_phdr *phdrs; struct tsf_hydra_pbag *pbags; struct tsf_hydra_pmod *pmods;
	struct tsf_hydra_pgen *pgens; struct tsf_hydra_inst *insts; struct tsf_hydra_ibag *ibags;
	struct tsf_hydra_imod *imods; struct tsf_hydra_igen *igens; struct tsf_hydra_shdr *shdrs;
	int phdrNum, pbagNum, pmodNum, pgenNum, instNum, ibagNum, imodNum, igenNum, shdrNum;
};

union tsf_hydra_genamount { struct { tsf_u8 lo, hi; } range; tsf_s16 shortAmount; tsf_u16 wordAmount; };
struct tsf_hydra_phdr { tsf_char20 presetName; tsf_u16 preset, bank, presetBagNdx; tsf_u32 library, genre, morphology; };
struct tsf_hydra_pbag { tsf_u16 genNdx, modNdx; };
struct tsf_hydra_pmod { tsf_u16 modSrcOper, modDestOper; tsf_s16 modAmount; tsf_u16 modAmtSrcOper, modTransOper; };
struct tsf_hydra_pgen { tsf_u16 genOper; union tsf_hydra_genamount genAmount; };
struct tsf_hydra_inst { tsf_char20 instName; tsf_u16 instBagNdx; };
struct tsf_hydra_ibag { tsf_u16 instGenNdx, instModNdx; };
struct tsf_hydra_imod { tsf_u16 modSrcOper, modDestOper; tsf_s16 modAmount; tsf_u16 modAmtSrcOper, modTransOper; };
struct tsf_hydra_igen { tsf_u16 genOper; union tsf_hydra_genamount genAmount; };
struct tsf_hydra_shdr { tsf_char20 sampleName; tsf_u32 start, end, startLoop, endLoop, sampleRate; tsf_u8 originalPitch; tsf_s8 pitchCorrection; tsf_u16 sampleLink, sampleType; };

#define TSFR(FIELD) if (stream->read(stream->data, &i->FIELD, sizeof(i->FIELD)) != (int)sizeof(i->FIELD)) return 0;
static int tsf_hydra_read_phdr(struct tsf_hydra_phdr* i, struct tsf_stream* stream) { TSFR(presetName) TSFR(preset) TSFR(bank) TSFR(presetBagNdx) TSFR(library) TSFR(genre) TSFR(morphology) return 1; }
static int tsf_hydra_read_pbag(struct tsf_hydra_pbag* i, struct tsf_stream* stream) { TSFR(genNdx) TSFR(modNdx) return 1; }
static int tsf_hydra_read_pmod(struct tsf_hydra_pmod* i, struct tsf_stream* stream) { TSFR(modSrcOper) TSFR(modDestOper) TSFR(modAmount) TSFR(modAmtSrcOper) TSFR(modTransOper) return 1; }
static int tsf_hydra_read_pgen(struct tsf_hydra_pgen* i, struct tsf_stream* stream) { TSFR(genOper) TSFR(genAmount) return 1; }
static int tsf_hydra_read_inst(struct tsf_hydra_inst* i, struct tsf_stream* stream) { TSFR(instName) TSFR(instBagNdx) return 1; }
static int tsf_hydra_read_ibag(struct tsf_hydra_ibag* i, struct tsf_stream* stream) { TSFR(instGenNdx) TSFR(instModNdx) return 1; }
static int tsf_hydra_read_imod(struct tsf_hydra_imod* i, struct tsf_stream* stream) { TSFR(modSrcOper) TSFR(modDestOper) TSFR(modAmount) TSFR(modAmtSrcOper) TSFR(modTransOper) return 1; }
static int tsf_hydra_read_igen(struct tsf_hydra_igen* i, struct tsf_stream* stream) { TSFR(genOper) TSFR(genAmount) return 1; }
static int tsf_hydra_read_shdr(struct tsf_hydra_shdr* i, struct tsf_stream* stream) { TSFR(sampleName) TSFR(start) TSFR(end) TSFR(startLoop) TSFR(endLoop) TSFR(sampleRate) TSFR(originalPitch) TSFR(pitchCorrection) TSFR(sampleLink) TSFR(sampleType) return 1; }
#undef TSFR

struct tsf_riffchunk { tsf_fourcc id; tsf_u32 size; };
struct tsf_envelope { float delay, attack, hold, decay, sustain, release, keynumToHold, keynumToDecay; };
struct tsf_voice_envelope { unsigned char segment, segmentIsExponential : 1, isAmpEnv : 1; short midiVelocity; float level, slope; int samplesUntilNextSegment; struct tsf_envelope parameters; };
struct tsf_voice_lowpass { double QInv, a0, a1, b1, b2, z1, z2; double ta0, ta1, tb1, tb2; double currentFc; int rampRemaining, rampTotal; TSF_BOOL active; };
/* Per-voice LFO. FreqModLFO/FreqVibLFO hold an absolute frequency in cents
 * (SF2.04 8.1.3); the waveform is fixed by the spec to a triangle for both. */
struct tsf_voice_lfo { int samplesUntil; float level, delta; int freqCents; };

/* SF2.01 section 8.2 modulator record */
struct tsf_modulator
{
	tsf_u16 srcOper, destOper;
	tsf_s16 amount;
	tsf_u16 amtSrcOper, transOper;
};

struct tsf_region
{
	struct tsf_modulator modulators[TSF_MAX_MODULATORS];
	unsigned char modulatorNum;
	int loop_mode;
	unsigned int sample_rate;
	unsigned char lokey, hikey, lovel, hivel;
	unsigned int group, offset, end, loop_start, loop_end;
	int transpose, tune, pitch_keycenter, pitch_keytrack;
	float attenuation, pan;
	struct tsf_envelope ampenv, modenv;
	float chorusSend, reverbSend;
	int initialFilterQ, initialFilterFc;
	int modEnvToPitch, modEnvToFilterFc, modLfoToFilterFc, modLfoToVolume;
	float delayModLFO;
	int freqModLFO, modLfoToPitch;
	float delayVibLFO;
	int freqVibLFO, vibLfoToPitch;
};

struct tsf_preset
{
	tsf_char20 presetName;
	tsf_u16 preset, bank;
	struct tsf_region* regions;
	int regionNum;
};

struct tsf_voice
{
	int playingPreset, playingKey, playingChannel, heldSustain;
	/* E4: master + file transpose baked at note-on (0 for drums). Applied to the
	 * rendered pitch only — playingKey stays the received key so note-off,
	 * key-pressure, portamento and sostenuto always match on the original key. */
	int voiceTranspose;
	struct tsf_region* region;
	double pitchInputTimecents, pitchOutputFactor;
	double sourceSamplePosition;
	float  noteGainDB, panFactorLeft, panFactorRight;
	unsigned int playIndex, loopStart, loopEnd;
	struct tsf_voice_envelope ampenv, modenv;
	struct tsf_voice_lowpass lowpass;
	struct tsf_voice_lfo modlfo, viblfo;
	// Modulator contributions. The *Dyn fields are refreshed per render block
	// from continuously changing sources (CC, channel pressure, pitch wheel).
	float modPitchCents, modPitchCentsDyn;
	float modFilterFc, modFilterFcDyn;
	float modAttenuationDB, modAttenuationDBDyn;
	float modVibLfoToPitch, modVibLfoToPitchDyn;
	float modModLfoToPitch, modModLfoToPitchDyn;
	float modModLfoToFilterFc, modModLfoToFilterFcDyn;
	float modModLfoToVolume, modModLfoToVolumeDyn;
	float modChorusSend, modReverbSend;
	float modPan, modPanDyn;   /* SF2.04 dest 17: pan offset, -0.5..+0.5 added to region->pan */
	float modFilterQ, modFilterQDyn;  /* SF2.01 dest 9: filter resonance in 0.1 dB steps */
	/* Note-on (static) modulator contributions in raw generator units, applied
	 * to the per-voice envelope / LFO parameters at note-on (SF2.01 dest 21-40). */
	float modLfoDelayMod, modLfoDelayVib;     /* 21/23, timecents */
	float modLfoFreqMod, modLfoFreqVib;       /* 22/24, same units as the region freq (cents) */
	float modModEnvDelay, modModEnvAttack, modModEnvHold, modModEnvDecay, modModEnvRelease; /* 25-30, timecents */
	float modModEnvSustain;                   /* 29, 0.1% of attack peak */
	float modModEnvKeyHold, modModEnvKeyDecay; /* 31/32, timecents per key */
	float modVolEnvDelay, modVolEnvAttack, modVolEnvHold, modVolEnvDecay, modVolEnvRelease; /* 33/34/35/36/38, timecents */
	float modVolEnvSustain;                   /* 37, cB attenuation */
	float modVolEnvKeyHold, modVolEnvKeyDecay; /* 39/40, timecents per key */
	unsigned char modVelocity;
	unsigned char polyPressure; /* MIDI key pressure for this key (127 at note-on) */
	int heldSostenuto;
	/* Portamento: pitch offset (cents) added to the nominal pitch that ramps
	 * to zero. glideRemaining counts down in samples. */
	float glideCents, glideRate;
	int glideRemaining;
	/* Bit flags: 1 = dynamic filter modulation, 2 = dynamic pitch modulation,
	 * 4 = dynamic gain modulation, 8 = has any dynamic modulator at all. */
	unsigned char hasDynamicMod;
	/* E9: value of tsf::sampleClock when this note started. The overflow score
	 * uses the elapsed frames as the voice's age. */
	unsigned int startSample;
};

/* Optional post-processing stage: a multi-voice chorus and a small Schroeder
 * style reverb. All buffers are allocated by the tsf_set_* effect functions,
 * never while rendering.
 *
 * Chorus: up to TSF_FX_MAX_CHORUS independent mono delay lines fed by the
 * downmixed dry signal, each with its own LFO-modulated delay time (sine or
 * square, GS style). FluidSynth's chorus uses the same topology with two
 * mono voices by default.
 * Reverb: 4 parallel combs per channel into 2 allpass per channel.
 * roomsize scales the comb feedback, damp is a one-pole low-pass on the comb
 * feedback path, width narrows the stereo image (100 = unchanged). */
#define TSF_FX_COMBS 8
#define TSF_FX_ALLPASS 4
#define TSF_FX_MAX_CHORUS 8
struct tsf_effects
{
	float chorusLevel, reverbLevel;
	int chorusNR;
	float chorusSpeedHz, chorusDepthSamples;
	unsigned char chorusType; /* 0 = sine, 1 = square */
	float* chorus[TSF_FX_MAX_CHORUS];
	int chorusSize;
	int chorusPos;
	float chorusPhase[TSF_FX_MAX_CHORUS];
	float reverbRoomsize, reverbDamp, reverbWidth;
	float preDelayMs;
	float chorusReverbSend;
	float* reverb[2];
	int reverbSize;
	int combOffset[TSF_FX_COMBS], combLen[TSF_FX_COMBS], combPos[TSF_FX_COMBS];
	float combStore[2][TSF_FX_COMBS];
	int apOffset[TSF_FX_ALLPASS], apLen[TSF_FX_ALLPASS], apPos[TSF_FX_ALLPASS];
	float* chorusBus;
	float* reverbBusL;
	float* reverbBusR;
	float* preDelayL;
	float* preDelayR;
	int busSize;
	int preDelaySize;
	int preDelayPos;
};
static void tsf_effects_free(struct tsf_effects* e);

/* E9: the documented FluidSynth synth.overflow.* defaults (doc/fluidsettings.xml). */
static void tsf_overflow_weights_default(tsf_overflow_weights* w)
{
	w->percussion = 4000.0f;
	w->released = -2000.0f;
	w->sustained = -1000.0f;
	w->age = 1000.0f;
	w->volume = 500.0f;
	w->important = 5000.0f;
}

struct tsf_channel
{
	unsigned short presetIndex, bank, pitchWheel, midiPan, midiVolume, midiExpression, midiRPN, midiData : 14, sustain : 1, sostenuto : 1;
	float panOffset, gainDB, pitchRange, tuning, reverbSend, chorusSend;
	int portamentoTime14;   /* E7: 14-bit CC5(MSB)/CC37(LSB) portamento time, 0..16383 */
	int portamentoTimeMs;   /* E7: exponential curve of portamentoTime14; 0 -> 100 ms default */
	int fromKey;            /* last note-on key of this channel (-1 = none); portamento source when CC65 is on */
	unsigned char portamentoOn;  /* E7: CC65 >= 64 turns portamento on */
	unsigned char cc84Key;       /* E7: last CC84 (portamento control) source key */
	unsigned char cc84Pending;   /* E7: the next note-on glides from cc84Key, once */
	int nrpnMsb, nrpnLsb;
	unsigned char bankMSB, bankLSB; /* E5: last CC0 / CC32 (0..127); consumed by program change */
	unsigned char nrpnActive;
	unsigned char drumFlag;     /* E3: drum-channel flag. GM power-on sets it on channel 10 (index 9) only; E5 bank/kit resolution consumes it. */
	unsigned char cc[128];      /* last value of every MIDI continuous controller */
	unsigned char chanPressure; /* MIDI channel pressure (0..127) */
	unsigned char keyPressure[128]; /* last CC25 value per key (0..127) */
	int filePartTranspose;   /* E6: GS 40 1x 16 / XG 02 nn 08 (melodic only), semitones -24..+24, default 0 */
	float userGain;          /* E4: app master-gain multiplier for this channel, default 1.0 */
	unsigned char important; /* E9: "important" channel flag (tsf_channel_set_important); adds the overflow.important score to its voices */
	struct {
		float vibRateCents, vibDepthCents, vibDelayCents, cutoffCents, resonanceDB, attackScale, decayScale, releaseScale;
	} toneMod;
	struct {
		int pitch;
		float levelDB, pan, reverbSend, chorusSend;
		unsigned char active;
	} drumNrpn[128];
};

struct tsf_channels
{
	void (*setupVoice)(tsf* f, struct tsf_voice* voice);
	int channelNum, activeChannel;
	struct tsf_channel channels[1];
};

static double tsf_timecents2Secsd(double timecents) { return TSF_POW(2.0, timecents / 1200.0); }
static float tsf_timecents2Secsf(float timecents) { return TSF_POWF(2.0f, timecents / 1200.0f); }
static float tsf_cents2Hertz(float cents) { return 8.176f * TSF_POWF(2.0f, cents / 1200.0f); }
static float tsf_decibelsToGain(float db) { return (db > -100.f ? TSF_POWF(10.0f, db * 0.05f) : 0); }
static float tsf_gainToDecibels(float gain) { return (gain <= .00001f ? -100.f : (float)(20.0 * TSF_LOG10(gain))); }

/* E7 portamento time curve: exponential, 0 ms at time=0 to about 4 s at
 * time=16383. The curve is monotonic. */
static int tsf_portamento_ms(int t14)
{
	if (t14 <= 0) return 0;
	if (t14 >= 16383) return 4000;
	/* ms = 4000 * (2^(t/16383) - 1) */
	float x = (float)t14 / 16383.0f;
	float ms = 4000.0f * (TSF_POWF(2.0f, x) - 1.0f);
	return (int)(ms + 0.5f);
}

static float tsf_channel_gaindb_from_cc(tsf* f, unsigned short vol, unsigned short expr); /* E8 */
static void tsf_channel_apply_gaindb(tsf* f, int channel, float newGainDB); /* E8 */

static TSF_BOOL tsf_riffchunk_read(struct tsf_riffchunk* parent, struct tsf_riffchunk* chunk, struct tsf_stream* stream)
{
	TSF_BOOL IsRiff, IsList;
	if (parent && parent->size < sizeof(tsf_fourcc) + sizeof(tsf_u32)) return TSF_FALSE;
	if (!stream->read(stream->data, &chunk->id, sizeof(tsf_fourcc)) || *chunk->id <= ' ' || *chunk->id >= 'z') return TSF_FALSE;
	if (!stream->read(stream->data, &chunk->size, sizeof(tsf_u32))) return TSF_FALSE;
	if (parent && chunk->size > parent->size - (tsf_u32)(sizeof(tsf_fourcc) + sizeof(tsf_u32))) return TSF_FALSE;
	if (parent) parent->size -= (tsf_u32)(sizeof(tsf_fourcc) + sizeof(tsf_u32)) + chunk->size;
	IsRiff = TSF_FourCCEquals(chunk->id, "RIFF"), IsList = TSF_FourCCEquals(chunk->id, "LIST");
	if (IsRiff && parent) return TSF_FALSE; //not allowed
	if (!IsRiff && !IsList) return TSF_TRUE; //custom type without sub type
	if (chunk->size < sizeof(tsf_fourcc)) return TSF_FALSE; //a list needs room for its type id
	if (!stream->read(stream->data, &chunk->id, sizeof(tsf_fourcc)) || *chunk->id <= ' ' || *chunk->id >= 'z') return TSF_FALSE;
	chunk->size -= (tsf_u32)sizeof(tsf_fourcc);
	return TSF_TRUE;
}

static void tsf_region_add_mod(struct tsf_region* region, tsf_u16 src, tsf_u16 dest, tsf_s16 amount, tsf_u16 amtSrc, tsf_u16 trans, int override);
static void tsf_region_add_default_mods(struct tsf_region* region);

static void tsf_region_clear(struct tsf_region* i, TSF_BOOL for_relative)
{
	TSF_MEMSET(i, 0, sizeof(struct tsf_region));
	i->hikey = i->hivel = 127;
	i->pitch_keycenter = 60; // C4
	if (for_relative) return;

	i->pitch_keytrack = 100;

	i->pitch_keycenter = -1;

	// SF2 defaults in timecents.
	i->ampenv.delay = i->ampenv.attack = i->ampenv.hold = i->ampenv.decay = i->ampenv.release = -12000.0f;
	i->modenv.delay = i->modenv.attack = i->modenv.hold = i->modenv.decay = i->modenv.release = -12000.0f;

	i->initialFilterFc = 13500;

	i->delayModLFO = -12000.0f;
	i->delayVibLFO = -12000.0f;

	tsf_region_add_default_mods(i);
}

static void tsf_region_operator(struct tsf_region* region, tsf_u16 genOper, union tsf_hydra_genamount* amount, struct tsf_region* merge_region)
{
	enum
	{
		_GEN_TYPE_MASK       = 0x0F,
		GEN_FLOAT            = 0x01,
		GEN_INT              = 0x02,
		GEN_UINT_ADD         = 0x03,
		GEN_UINT_ADD15       = 0x04,
		GEN_KEYRANGE         = 0x05,
		GEN_VELRANGE         = 0x06,
		GEN_LOOPMODE         = 0x07,
		GEN_GROUP            = 0x08,
		GEN_KEYCENTER        = 0x09,

		_GEN_LIMIT_MASK      = 0xF0,
		GEN_INT_LIMIT12K     = 0x10, //min -12000, max 12000
		GEN_INT_LIMITFC      = 0x20, //min 1500, max 13500
		GEN_INT_LIMITQ       = 0x30, //min 0, max 960
		GEN_INT_LIMIT960     = 0x40, //min -960, max 960
		GEN_INT_LIMIT16K4500 = 0x50, //min -16000, max 4500
		GEN_FLOAT_LIMIT12K5K = 0x60, //min -12000, max 5000
		GEN_FLOAT_LIMIT12K8K = 0x70, //min -12000, max 8000
		GEN_FLOAT_LIMIT1200  = 0x80, //min -1200, max 1200
		GEN_FLOAT_LIMITPAN   = 0x90, //* .001f, min -.5f, max .5f,
		GEN_FLOAT_LIMITATTN  = 0xA0, //* .1f, min 0, max 144.0
		GEN_FLOAT_MAX1000    = 0xB0, //min 0, max 1000
		GEN_FLOAT_MAX1440    = 0xC0, //min 0, max 1440

		_GEN_MAX = 59
	};
	#define _TSFREGIONOFFSET(TYPE, FIELD) (unsigned char)(((TYPE*)&((struct tsf_region*)0)->FIELD) - (TYPE*)0)
	#define _TSFREGIONENVOFFSET(TYPE, ENV, FIELD) (unsigned char)(((TYPE*)&((&(((struct tsf_region*)0)->ENV))->FIELD)) - (TYPE*)0)
	static const struct { unsigned char mode, offset; } genMetas[_GEN_MAX] =
	{
		{ GEN_UINT_ADD                     , _TSFREGIONOFFSET(unsigned int, offset               ) }, // 0 StartAddrsOffset
		{ GEN_UINT_ADD                     , _TSFREGIONOFFSET(unsigned int, end                  ) }, // 1 EndAddrsOffset
		{ GEN_UINT_ADD                     , _TSFREGIONOFFSET(unsigned int, loop_start           ) }, // 2 StartloopAddrsOffset
		{ GEN_UINT_ADD                     , _TSFREGIONOFFSET(unsigned int, loop_end             ) }, // 3 EndloopAddrsOffset
		{ GEN_UINT_ADD15                   , _TSFREGIONOFFSET(unsigned int, offset               ) }, // 4 StartAddrsCoarseOffset
		{ GEN_INT   | GEN_INT_LIMIT12K     , _TSFREGIONOFFSET(         int, modLfoToPitch        ) }, // 5 ModLfoToPitch
		{ GEN_INT   | GEN_INT_LIMIT12K     , _TSFREGIONOFFSET(         int, vibLfoToPitch        ) }, // 6 VibLfoToPitch
		{ GEN_INT   | GEN_INT_LIMIT12K     , _TSFREGIONOFFSET(         int, modEnvToPitch        ) }, // 7 ModEnvToPitch
		{ GEN_INT   | GEN_INT_LIMITFC      , _TSFREGIONOFFSET(         int, initialFilterFc      ) }, // 8 InitialFilterFc
		{ GEN_INT   | GEN_INT_LIMITQ       , _TSFREGIONOFFSET(         int, initialFilterQ       ) }, // 9 InitialFilterQ
		{ GEN_INT   | GEN_INT_LIMIT12K     , _TSFREGIONOFFSET(         int, modLfoToFilterFc     ) }, //10 ModLfoToFilterFc
		{ GEN_INT   | GEN_INT_LIMIT12K     , _TSFREGIONOFFSET(         int, modEnvToFilterFc     ) }, //11 ModEnvToFilterFc
		{ GEN_UINT_ADD15                   , _TSFREGIONOFFSET(unsigned int, end                  ) }, //12 EndAddrsCoarseOffset
		{ GEN_INT   | GEN_INT_LIMIT960     , _TSFREGIONOFFSET(         int, modLfoToVolume       ) }, //13 ModLfoToVolume
		{ 0                                , (0                                                  ) }, //   Unused
		{ GEN_FLOAT | GEN_FLOAT_MAX1000    , _TSFREGIONOFFSET(       float, chorusSend           ) }, //15 ChorusEffectsSend
		{ GEN_FLOAT | GEN_FLOAT_MAX1000    , _TSFREGIONOFFSET(       float, reverbSend           ) }, //16 ReverbEffectsSend
		{ GEN_FLOAT | GEN_FLOAT_LIMITPAN   , _TSFREGIONOFFSET(       float, pan                  ) }, //17 Pan
		{ 0                                , (0                                                  ) }, //   Unused
		{ 0                                , (0                                                  ) }, //   Unused
		{ 0                                , (0                                                  ) }, //   Unused
		{ GEN_FLOAT | GEN_FLOAT_LIMIT12K5K , _TSFREGIONOFFSET(       float, delayModLFO          ) }, //21 DelayModLFO
		{ GEN_INT   | GEN_INT_LIMIT16K4500 , _TSFREGIONOFFSET(         int, freqModLFO           ) }, //22 FreqModLFO
		{ GEN_FLOAT | GEN_FLOAT_LIMIT12K5K , _TSFREGIONOFFSET(       float, delayVibLFO          ) }, //23 DelayVibLFO
		{ GEN_INT   | GEN_INT_LIMIT16K4500 , _TSFREGIONOFFSET(         int, freqVibLFO           ) }, //24 FreqVibLFO
		{ GEN_FLOAT | GEN_FLOAT_LIMIT12K5K , _TSFREGIONENVOFFSET(    float, modenv, delay        ) }, //25 DelayModEnv
		{ GEN_FLOAT | GEN_FLOAT_LIMIT12K8K , _TSFREGIONENVOFFSET(    float, modenv, attack       ) }, //26 AttackModEnv
		{ GEN_FLOAT | GEN_FLOAT_LIMIT12K5K , _TSFREGIONENVOFFSET(    float, modenv, hold         ) }, //27 HoldModEnv
		{ GEN_FLOAT | GEN_FLOAT_LIMIT12K8K , _TSFREGIONENVOFFSET(    float, modenv, decay        ) }, //28 DecayModEnv
		{ GEN_FLOAT | GEN_FLOAT_MAX1000    , _TSFREGIONENVOFFSET(    float, modenv, sustain      ) }, //29 SustainModEnv
		{ GEN_FLOAT | GEN_FLOAT_LIMIT12K8K , _TSFREGIONENVOFFSET(    float, modenv, release      ) }, //30 ReleaseModEnv
		{ GEN_FLOAT | GEN_FLOAT_LIMIT1200  , _TSFREGIONENVOFFSET(    float, modenv, keynumToHold ) }, //31 KeynumToModEnvHold
		{ GEN_FLOAT | GEN_FLOAT_LIMIT1200  , _TSFREGIONENVOFFSET(    float, modenv, keynumToDecay) }, //32 KeynumToModEnvDecay
		{ GEN_FLOAT | GEN_FLOAT_LIMIT12K5K , _TSFREGIONENVOFFSET(    float, ampenv, delay        ) }, //33 DelayVolEnv
		{ GEN_FLOAT | GEN_FLOAT_LIMIT12K8K , _TSFREGIONENVOFFSET(    float, ampenv, attack       ) }, //34 AttackVolEnv
		{ GEN_FLOAT | GEN_FLOAT_LIMIT12K5K , _TSFREGIONENVOFFSET(    float, ampenv, hold         ) }, //35 HoldVolEnv
		{ GEN_FLOAT | GEN_FLOAT_LIMIT12K8K , _TSFREGIONENVOFFSET(    float, ampenv, decay        ) }, //36 DecayVolEnv
		{ GEN_FLOAT | GEN_FLOAT_MAX1440    , _TSFREGIONENVOFFSET(    float, ampenv, sustain      ) }, //37 SustainVolEnv
		{ GEN_FLOAT | GEN_FLOAT_LIMIT12K8K , _TSFREGIONENVOFFSET(    float, ampenv, release      ) }, //38 ReleaseVolEnv
		{ GEN_FLOAT | GEN_FLOAT_LIMIT1200  , _TSFREGIONENVOFFSET(    float, ampenv, keynumToHold ) }, //39 KeynumToVolEnvHold
		{ GEN_FLOAT | GEN_FLOAT_LIMIT1200  , _TSFREGIONENVOFFSET(    float, ampenv, keynumToDecay) }, //40 KeynumToVolEnvDecay
		{ 0                                , (0                                                  ) }, //   Instrument (special)
		{ 0                                , (0                                                  ) }, //   Reserved
		{ GEN_KEYRANGE                     , (0                                                  ) }, //43 KeyRange
		{ GEN_VELRANGE                     , (0                                                  ) }, //44 VelRange
		{ GEN_UINT_ADD15                   , _TSFREGIONOFFSET(unsigned int, loop_start           ) }, //45 StartloopAddrsCoarseOffset
		{ 0                                , (0                                                  ) }, //46 Keynum (special)
		{ 0                                , (0                                                  ) }, //47 Velocity (special)
		{ GEN_FLOAT | GEN_FLOAT_LIMITATTN  , _TSFREGIONOFFSET(       float, attenuation          ) }, //48 InitialAttenuation
		{ 0                                , (0                                                  ) }, //   Reserved
		{ GEN_UINT_ADD15                   , _TSFREGIONOFFSET(unsigned int, loop_end             ) }, //50 EndloopAddrsCoarseOffset
		{ GEN_INT                          , _TSFREGIONOFFSET(         int, transpose            ) }, //51 CoarseTune
		{ GEN_INT                          , _TSFREGIONOFFSET(         int, tune                 ) }, //52 FineTune
		{ 0                                , (0                                                  ) }, //   SampleID (special)
		{ GEN_LOOPMODE                     , _TSFREGIONOFFSET(         int, loop_mode            ) }, //54 SampleModes
		{ 0                                , (0                                                  ) }, //   Reserved
		{ GEN_INT                          , _TSFREGIONOFFSET(         int, pitch_keytrack       ) }, //56 ScaleTuning
		{ GEN_GROUP                        , _TSFREGIONOFFSET(unsigned int, group                ) }, //57 ExclusiveClass
		{ GEN_KEYCENTER                    , _TSFREGIONOFFSET(         int, pitch_keycenter      ) }, //58 OverridingRootKey
	};
	#undef _TSFREGIONOFFSET
	#undef _TSFREGIONENVOFFSET
	if (amount)
	{
		int offset;
		if (genOper >= _GEN_MAX) return;
		offset = genMetas[genOper].offset;
		switch (genMetas[genOper].mode & _GEN_TYPE_MASK)
		{
			case GEN_FLOAT:      ((       float*)region)[offset]  = amount->shortAmount;     return;
			case GEN_INT:        ((         int*)region)[offset]  = amount->shortAmount;     return;
			case GEN_UINT_ADD:   ((unsigned int*)region)[offset] += amount->shortAmount;     return;
			case GEN_UINT_ADD15: ((unsigned int*)region)[offset] += (unsigned int)((int)amount->shortAmount * 32768); return; //(multiply instead of shifting a possibly negative value)
			case GEN_KEYRANGE:   region->lokey = amount->range.lo; region->hikey = amount->range.hi; return;
			case GEN_VELRANGE:   region->lovel = amount->range.lo; region->hivel = amount->range.hi; return;
			case GEN_LOOPMODE:   region->loop_mode       = ((amount->wordAmount&3) == 3 ? TSF_LOOPMODE_SUSTAIN : ((amount->wordAmount&3) == 1 ? TSF_LOOPMODE_CONTINUOUS : TSF_LOOPMODE_NONE)); return;
			case GEN_GROUP:      region->group           = amount->wordAmount;  return;
			case GEN_KEYCENTER:  region->pitch_keycenter = amount->shortAmount; return;
		}
	}
	else //merge regions and clamp values
	{
		for (genOper = 0; genOper != _GEN_MAX; genOper++)
		{
			int offset = genMetas[genOper].offset;
			switch (genMetas[genOper].mode & _GEN_TYPE_MASK)
			{
				case GEN_FLOAT:
				{
					float *val = &((float*)region)[offset], vfactor, vmin, vmax;
					*val += ((float*)merge_region)[offset];
					switch (genMetas[genOper].mode & _GEN_LIMIT_MASK)
					{
						case GEN_FLOAT_LIMIT12K5K: vfactor =   1.0f; vmin = -12000.0f; vmax = 5000.0f; break;
						case GEN_FLOAT_LIMIT12K8K: vfactor =   1.0f; vmin = -12000.0f; vmax = 8000.0f; break;
						case GEN_FLOAT_LIMIT1200:  vfactor =   1.0f; vmin =  -1200.0f; vmax = 1200.0f; break;
						case GEN_FLOAT_LIMITPAN:   vfactor = 0.001f; vmin =     -0.5f; vmax =    0.5f; break;
						case GEN_FLOAT_LIMITATTN:  vfactor =  0.01f; vmin =      0.0f; vmax =   14.4f; break;
						case GEN_FLOAT_MAX1000:    vfactor =   1.0f; vmin =      0.0f; vmax = 1000.0f; break;
						case GEN_FLOAT_MAX1440:    vfactor =   1.0f; vmin =      0.0f; vmax = 1440.0f; break;
						default: continue;
					}
					*val *= vfactor;
					if      (*val < vmin) *val = vmin;
					else if (*val > vmax) *val = vmax;
					continue;
				}
				case GEN_INT:
				{
					int *val = &((int*)region)[offset], vmin, vmax;
					*val += ((int*)merge_region)[offset];
					switch (genMetas[genOper].mode & _GEN_LIMIT_MASK)
					{
						case GEN_INT_LIMIT12K:     vmin = -12000; vmax = 12000; break;
						case GEN_INT_LIMITFC:      vmin =   1500; vmax = 13500; break;
						case GEN_INT_LIMITQ:       vmin =      0; vmax =   960; break;
						case GEN_INT_LIMIT960:     vmin =   -960; vmax =   960; break;
						case GEN_INT_LIMIT16K4500: vmin = -16000; vmax =  4500; break;
						default: continue;
					}
					if      (*val < vmin) *val = vmin;
					else if (*val > vmax) *val = vmax;
					continue;
				}
				case GEN_UINT_ADD:
				{
					((unsigned int*)region)[offset] += ((unsigned int*)merge_region)[offset];
					continue;
				}
			}
		}
	}
}

static void tsf_region_envtosecs(struct tsf_envelope* p, TSF_BOOL sustainIsGain)
{
	// EG times need to be converted from timecents to seconds.
	// Pin very short EG segments.  Timecents don't get to zero, and our EG is
	// happier with zero values.
	p->delay   = (p->delay   < -11950.0f ? 0.0f : tsf_timecents2Secsf(p->delay));
	p->attack  = (p->attack  < -11950.0f ? 0.0f : tsf_timecents2Secsf(p->attack));
	p->release = (p->release < -11950.0f ? 0.0f : tsf_timecents2Secsf(p->release));

	// If we have dynamic hold or decay times depending on key number we need
	// to keep the values in timecents so we can calculate it during startNote
	if (!p->keynumToHold)  p->hold  = (p->hold  < -11950.0f ? 0.0f : tsf_timecents2Secsf(p->hold));
	if (!p->keynumToDecay) p->decay = (p->decay < -11950.0f ? 0.0f : tsf_timecents2Secsf(p->decay));

	if (p->sustain < 0.0f) p->sustain = 0.0f;
	else if (sustainIsGain) p->sustain = tsf_decibelsToGain(-p->sustain / 10.0f);
	else p->sustain = 1.0f - (p->sustain / 1000.0f);
}

// Make the index chains of the hydra tables safe to walk: every index is clamped to the terminal record
// of the table it points into and must never decrease. Valid SoundFonts are not changed by this.
static int tsf_hydra_sanitize(struct tsf_hydra *hydra)
{
	int i, prev;
	if (hydra->phdrNum < 2 || hydra->pbagNum < 1 || hydra->pgenNum < 1 || hydra->instNum < 1 || hydra->ibagNum < 1 || hydra->igenNum < 1 || hydra->shdrNum < 1) return 0;
	for (i = 0, prev = 0; i < hydra->phdrNum; i++) { int v = hydra->phdrs[i].presetBagNdx; if (v > hydra->pbagNum - 1) v = hydra->pbagNum - 1; if (v < prev) v = prev; hydra->phdrs[i].presetBagNdx = (tsf_u16)v; prev = v; }
	for (i = 0, prev = 0; i < hydra->pbagNum; i++) { int v = hydra->pbags[i].genNdx;       if (v > hydra->pgenNum - 1) v = hydra->pgenNum - 1; if (v < prev) v = prev; hydra->pbags[i].genNdx = (tsf_u16)v;       prev = v; }
	for (i = 0, prev = 0; i < hydra->instNum; i++) { int v = hydra->insts[i].instBagNdx;   if (v > hydra->ibagNum - 1) v = hydra->ibagNum - 1; if (v < prev) v = prev; hydra->insts[i].instBagNdx = (tsf_u16)v;   prev = v; }
	for (i = 0, prev = 0; i < hydra->ibagNum; i++) { int v = hydra->ibags[i].instGenNdx;   if (v > hydra->igenNum - 1) v = hydra->igenNum - 1; if (v < prev) v = prev; hydra->ibags[i].instGenNdx = (tsf_u16)v;   prev = v; }
	if (hydra->pmodNum > 0) for (i = 0, prev = 0; i < hydra->pbagNum; i++) { int v = hydra->pbags[i].modNdx; if (v > hydra->pmodNum) v = hydra->pmodNum; if (v < prev) v = prev; hydra->pbags[i].modNdx = (tsf_u16)v; prev = v; }
	else for (i = 0; i < hydra->pbagNum; i++) hydra->pbags[i].modNdx = 0;
	if (hydra->imodNum > 0) for (i = 0, prev = 0; i < hydra->ibagNum; i++) { int v = hydra->ibags[i].instModNdx; if (v > hydra->imodNum) v = hydra->imodNum; if (v < prev) v = prev; hydra->ibags[i].instModNdx = (tsf_u16)v; prev = v; }
	else for (i = 0; i < hydra->ibagNum; i++) hydra->ibags[i].instModNdx = 0;
	return 1;
}

/* SF2.01 section 9.5.3 curve tables, expressed as closed form math.
 * concave maps 0..127 to 1..0 and convex is its mirror image. */
static float tsf_mod_concave(float x)
{
	if (!(x > 0.0f)) return 1.0f;
	if (x >= 127.0f) return 0.0f;
	return (float)(TSF_LOG10(127.0*127.0 / ((127.0 - x) * (127.0 - x) + 127.0 * 127.0)) / TSF_LOG10(0.5));
}
static float tsf_mod_convex(float x) { return tsf_mod_concave(127.0f - x); }

/* Map an SF2.04 general-controller (GC) source index to a MIDI CC number, or
 * -1 when the index is not one of the CC slots. SF2.04 Table 5.5.4 encodes CC
 * controllers both as MIDI CC (0x80|cc) and as GC slots: 11-26=CC1-16,
 * 31-46=CC17-32, 54-85=CC33-64 and 87-150=CC65-128. The per-block offsets come
 * straight from the spec's enumerator assignment. */

/* Returns non-zero when the modulator has a source that can change while a
 * note is playing, which means it has to be re-evaluated every render block.
 * SF2.04 dynamic sources: MIDI CCs (both 0x80|cc and the GC CC slots 11-26 /
 * 31-46 / 54-85 / 87-150), the sustain pedal (type 10 = CC64), pitch wheel
 * (86), highest key played (164), and the fork extensions for channel / poly
 * pressure and pitch wheel sensitivity (168-170). */
/* Returns non-zero when the modulator has a source that can change while a
 * note is playing, which means it has to be re-evaluated every render block.
 * SF2.01 section 8.2.1 dynamic sources: MIDI CCs (the 0x0080 CC flag), poly
 * pressure (10), channel pressure (13), pitch wheel (14) and pitch wheel
 * sensitivity (16). Note-on velocity (2) and key number (3) are fixed at
 * note-on, so they are static. */
static int tsf_mod_is_dynamic(const struct tsf_modulator* m)
{
	unsigned int ops[2]; int k;
	ops[0] = m->srcOper; ops[1] = m->amtSrcOper;
	for (k = 0; k < 2; k++)
	{
		unsigned int s = ops[k];
		/* index 0 without the CC flag means "no source at all" */
		if (!(s & 0x0080) && (s & 0x7F) == 0) continue;
		if (s & 0x0080) return 1; /* any MIDI continuous controller */
		switch (s & 0x7F)
		{
			case 10: /* poly pressure */
			case 13: /* channel pressure */
			case 14: /* pitch wheel */
			case 16: /* pitch wheel sensitivity */
				return 1;
		}
	}
	return 0;
}

/* Add a modulator to a region. When override is set an existing modulator with
 * the same identity (sources, destination and transform) gets its amount
 * replaced instead of adding a duplicate, which matches how preset level
 * modulators override instrument/default ones in SF2. */
static void tsf_region_add_mod(struct tsf_region* region, tsf_u16 src, tsf_u16 dest, tsf_s16 amount, tsf_u16 amtSrc, tsf_u16 trans, int override)
{
	int i;
	for (i = 0; i < region->modulatorNum; i++)
	{
		struct tsf_modulator* e = &region->modulators[i];
		if (e->srcOper == src && e->destOper == dest && e->amtSrcOper == amtSrc && e->transOper == trans)
		{
			if (override) e->amount = amount;
			return;
		}
	}
	if (region->modulatorNum >= TSF_MAX_MODULATORS) return; /* keep the first ones, drop the rest */
	region->modulators[region->modulatorNum].srcOper = src;
	region->modulators[region->modulatorNum].destOper = dest;
	region->modulators[region->modulatorNum].amount = amount;
	region->modulators[region->modulatorNum].amtSrcOper = amtSrc;
	region->modulators[region->modulatorNum].transOper = trans;
	region->modulatorNum++;
}

/* The SF2.01 default modulators that this engine does not already implement
 * elsewhere (velocity/volume/expression/pan/pitch wheel are handled in the
 * note-on and channel code, adding them again here would apply them twice).
 * Source and destination IDs are the SF2.01 section 8.2.1 / section 8.1 file
 * encoding (the same bytes FluidSynth reads from pmod/imod records):
 * 13 = channel pressure, 0x0080|1 = mod wheel (CC1), 2 = note-on velocity,
 * 6 = vibLfoToPitch, 8 = initialFilterFc. */
#define TSF_MOD_LINEAR     0x0000u
#define TSF_MOD_DEST_VIBLFOTOPITCH 6
#define TSF_MOD_DEST_FILTERFC      8
static void tsf_region_add_default_mods(struct tsf_region* region)
{
	/* 8.4.3: channel pressure (SF2.01 source 13) to vibrato LFO pitch depth,
	 * amount 50 cents. Contributes 0 at note-on when no pressure is applied. */
	tsf_region_add_mod(region, 13, TSF_MOD_DEST_VIBLFOTOPITCH, 50, 0, TSF_MOD_LINEAR, 0); /* channel pressure -> vib LFO pitch */
	/* 8.4.4: mod wheel (CC1) to vibrato LFO pitch depth, amount 50 cents */
	tsf_region_add_mod(region, (tsf_u16)(0x0080 | 1), TSF_MOD_DEST_VIBLFOTOPITCH, 50, 0, TSF_MOD_LINEAR, 0);
#if TSF_DEFAULT_VELOCITY_TO_FILTER
	/* 8.4.2: velocity to initial filter cutoff. Disabled by default because the
	 * specification's version is inconsistent and most synths (including
	 * FluidSynth) neutralize it. */
	tsf_region_add_mod(region, 2, TSF_MOD_DEST_FILTERFC, -2400, 0, TSF_MOD_LINEAR, 0); /* velocity (SF2.01 source 2) -> filter cutoff */
#endif
	/* The GM2 sound-controller defaults (CC71-75) are evaluated virtually in
	 * tsf_voice_apply_modulators when TSF_COMPAT_GM2_SOUND_CONTROLLERS is set;
	 * they are NOT stored here so they never consume a modulator slot or push
	 * out a real font modulator. See tsf_voice_apply_modulators. */
}

static int tsf_load_presets(tsf* res, struct tsf_hydra *hydra, unsigned int fontSampleCount)
{
	enum { GenInstrument = 41, GenKeyRange = 43, GenVelRange = 44, GenSampleID = 53 };
	// Read each preset.
	struct tsf_hydra_phdr *pphdr, *pphdrMax;
	res->presetNum = hydra->phdrNum - 1;
	res->presetNum = TSF_ALLOC_GUARD(res->presetNum, sizeof(struct tsf_preset));
	if (!res->presetNum) return 0;
	res->presets = (struct tsf_preset*)TSF_MALLOC(res->presetNum * sizeof(struct tsf_preset));
	if (!res->presets) return 0;
	else { int i; for (i = 0; i != res->presetNum; i++) res->presets[i].regions = TSF_NULL; }
	for (pphdr = hydra->phdrs, pphdrMax = pphdr + hydra->phdrNum - 1; pphdr != pphdrMax; pphdr++)
	{
		int sortedIndex = 0, region_index = 0;
		struct tsf_hydra_phdr *otherphdr;
		struct tsf_preset* preset;
		struct tsf_hydra_pbag *ppbag, *ppbagEnd;
		struct tsf_region globalRegion;
		for (otherphdr = hydra->phdrs; otherphdr != pphdrMax; otherphdr++)
		{
			if (otherphdr == pphdr || otherphdr->bank > pphdr->bank) continue;
			else if (otherphdr->bank < pphdr->bank) sortedIndex++;
			else if (otherphdr->preset > pphdr->preset) continue;
			else if (otherphdr->preset < pphdr->preset) sortedIndex++;
			else if (otherphdr < pphdr) sortedIndex++;
		}

		preset = &res->presets[sortedIndex];
		TSF_MEMCPY(preset->presetName, pphdr->presetName, sizeof(preset->presetName));
		preset->presetName[sizeof(preset->presetName)-1] = '\0'; //should be zero terminated in source file but make sure
		preset->bank = pphdr->bank;
		preset->preset = pphdr->preset;
		preset->regionNum = 0;

		//count regions covered by this preset
		for (ppbag = hydra->pbags + pphdr->presetBagNdx, ppbagEnd = hydra->pbags + pphdr[1].presetBagNdx; ppbag != ppbagEnd; ppbag++)
		{
			unsigned char plokey = 0, phikey = 127, plovel = 0, phivel = 127;
			struct tsf_hydra_pgen *ppgen, *ppgenEnd; struct tsf_hydra_inst *pinst; struct tsf_hydra_ibag *pibag, *pibagEnd; struct tsf_hydra_igen *pigen, *pigenEnd;
			for (ppgen = hydra->pgens + ppbag->genNdx, ppgenEnd = hydra->pgens + ppbag[1].genNdx; ppgen != ppgenEnd; ppgen++)
			{
				if (ppgen->genOper == GenKeyRange) { plokey = ppgen->genAmount.range.lo; phikey = ppgen->genAmount.range.hi; continue; }
				if (ppgen->genOper == GenVelRange) { plovel = ppgen->genAmount.range.lo; phivel = ppgen->genAmount.range.hi; continue; }
				if (ppgen->genOper != GenInstrument) continue;
				if (ppgen->genAmount.wordAmount >= hydra->instNum - 1) continue;
				pinst = hydra->insts + ppgen->genAmount.wordAmount;
				for (pibag = hydra->ibags + pinst->instBagNdx, pibagEnd = hydra->ibags + pinst[1].instBagNdx; pibag != pibagEnd; pibag++)
				{
					unsigned char ilokey = 0, ihikey = 127, ilovel = 0, ihivel = 127;
					for (pigen = hydra->igens + pibag->instGenNdx, pigenEnd = hydra->igens + pibag[1].instGenNdx; pigen != pigenEnd; pigen++)
					{
						if (pigen->genOper == GenKeyRange) { ilokey = pigen->genAmount.range.lo; ihikey = pigen->genAmount.range.hi; continue; }
						if (pigen->genOper == GenVelRange) { ilovel = pigen->genAmount.range.lo; ihivel = pigen->genAmount.range.hi; continue; }
						if (pigen->genOper == GenSampleID && ihikey >= plokey && ilokey <= phikey && ihivel >= plovel && ilovel <= phivel) preset->regionNum++;
					}
				}
			}
		}

		preset->regionNum = TSF_ALLOC_GUARD(preset->regionNum ? preset->regionNum : 1, sizeof(struct tsf_region));
		if (!preset->regionNum) return 0;
		preset->regions = (struct tsf_region*)TSF_MALLOC(preset->regionNum * sizeof(struct tsf_region));
		if (!preset->regions)
		{
			int i; for (i = 0; i != res->presetNum; i++) TSF_FREE(res->presets[i].regions);
			TSF_FREE(res->presets);
			return 0;
		}
		tsf_region_clear(&globalRegion, TSF_TRUE);

		// Zones.
		for (ppbag = hydra->pbags + pphdr->presetBagNdx, ppbagEnd = hydra->pbags + pphdr[1].presetBagNdx; ppbag != ppbagEnd; ppbag++)
		{
			struct tsf_hydra_pgen *ppgen, *ppgenEnd; struct tsf_hydra_inst *pinst; struct tsf_hydra_ibag *pibag, *pibagEnd; struct tsf_hydra_igen *pigen, *pigenEnd;
			struct tsf_region presetRegion = globalRegion;
			int hadGenInstrument = 0;

			// Generators.
			for (ppgen = hydra->pgens + ppbag->genNdx, ppgenEnd = hydra->pgens + ppbag[1].genNdx; ppgen != ppgenEnd; ppgen++)
			{
				// Instrument.
				if (ppgen->genOper == GenInstrument)
				{
					struct tsf_region instRegion;
					tsf_u16 whichInst = ppgen->genAmount.wordAmount;
					if (whichInst >= hydra->instNum - 1) continue;

					tsf_region_clear(&instRegion, TSF_FALSE);
					pinst = &hydra->insts[whichInst];
					for (pibag = hydra->ibags + pinst->instBagNdx, pibagEnd = hydra->ibags + pinst[1].instBagNdx; pibag != pibagEnd; pibag++)
					{
						// Generators.
						struct tsf_region zoneRegion = instRegion;
						int hadSampleID = 0;
						for (pigen = hydra->igens + pibag->instGenNdx, pigenEnd = hydra->igens + pibag[1].instGenNdx; pigen != pigenEnd; pigen++)
						{
							if (pigen->genOper == GenSampleID)
							{
								struct tsf_hydra_shdr* pshdr;
								if (pigen->genAmount.wordAmount >= hydra->shdrNum || region_index >= preset->regionNum) { hadSampleID = 1; continue; } //unusable zone, but still not a global zone

								//preset region key and vel ranges are a filter for the zone regions
								if (zoneRegion.hikey < presetRegion.lokey || zoneRegion.lokey > presetRegion.hikey) continue;
								if (zoneRegion.hivel < presetRegion.lovel || zoneRegion.lovel > presetRegion.hivel) continue;
								if (presetRegion.lokey > zoneRegion.lokey) zoneRegion.lokey = presetRegion.lokey;
								if (presetRegion.hikey < zoneRegion.hikey) zoneRegion.hikey = presetRegion.hikey;
								if (presetRegion.lovel > zoneRegion.lovel) zoneRegion.lovel = presetRegion.lovel;
								if (presetRegion.hivel < zoneRegion.hivel) zoneRegion.hivel = presetRegion.hivel;

								//sum regions
								tsf_region_operator(&zoneRegion, 0, TSF_NULL, &presetRegion);

								// EG times need to be converted from timecents to seconds.
								tsf_region_envtosecs(&zoneRegion.ampenv, TSF_TRUE);
								tsf_region_envtosecs(&zoneRegion.modenv, TSF_FALSE);

								// LFO times need to be converted from timecents to seconds.
								zoneRegion.delayModLFO = (zoneRegion.delayModLFO < -11950.0f ? 0.0f : tsf_timecents2Secsf(zoneRegion.delayModLFO));
								zoneRegion.delayVibLFO = (zoneRegion.delayVibLFO < -11950.0f ? 0.0f : tsf_timecents2Secsf(zoneRegion.delayVibLFO));

								// Fixup sample positions
								pshdr = &hydra->shdrs[pigen->genAmount.wordAmount];
								zoneRegion.offset += pshdr->start;
								zoneRegion.end += pshdr->end;
								zoneRegion.loop_start += pshdr->startLoop;
								zoneRegion.loop_end += pshdr->endLoop;
								if (pshdr->endLoop > 0) zoneRegion.loop_end -= 1;
								if (zoneRegion.loop_end > fontSampleCount) zoneRegion.loop_end = fontSampleCount;
								if (zoneRegion.pitch_keycenter == -1) zoneRegion.pitch_keycenter = pshdr->originalPitch;
								zoneRegion.tune += pshdr->pitchCorrection;
								zoneRegion.sample_rate = pshdr->sampleRate;
								if (zoneRegion.end && zoneRegion.end < fontSampleCount) zoneRegion.end++;
								else zoneRegion.end = fontSampleCount;
								if (zoneRegion.loop_start > zoneRegion.end) zoneRegion.loop_start = zoneRegion.end;
								if (zoneRegion.loop_end   > zoneRegion.end) zoneRegion.loop_end   = zoneRegion.end;
								if (zoneRegion.offset >= zoneRegion.end) { hadSampleID = 1; continue; } //no (valid) sample data, skip this region (but it is not a global zone)

								// Modulators: instrument zone first, then the preset
								// zone which may override an identical modulator.
								{
									int mi;
									for (mi = pibag->instModNdx; mi < pibag[1].instModNdx && mi < hydra->imodNum; mi++)
										tsf_region_add_mod(&zoneRegion, hydra->imods[mi].modSrcOper, hydra->imods[mi].modDestOper, hydra->imods[mi].modAmount, hydra->imods[mi].modAmtSrcOper, hydra->imods[mi].modTransOper, 0);
									for (mi = ppbag->modNdx; mi < ppbag[1].modNdx && mi < hydra->pmodNum; mi++)
										tsf_region_add_mod(&zoneRegion, hydra->pmods[mi].modSrcOper, hydra->pmods[mi].modDestOper, hydra->pmods[mi].modAmount, hydra->pmods[mi].modAmtSrcOper, hydra->pmods[mi].modTransOper, 1);
								}

								preset->regions[region_index] = zoneRegion;
								region_index++;
								hadSampleID = 1;
							}
							else tsf_region_operator(&zoneRegion, pigen->genOper, &pigen->genAmount, TSF_NULL);
						}

						// Handle instrument's global zone.
						if (pibag == hydra->ibags + pinst->instBagNdx && !hadSampleID)
							instRegion = zoneRegion;

						// Modulators (TODO)
						//if (ibag->instModNdx < ibag[1].instModNdx) addUnsupportedOpcode("any modulator");
					}
					hadGenInstrument = 1;
				}
				else tsf_region_operator(&presetRegion, ppgen->genOper, &ppgen->genAmount, TSF_NULL);
			}

			// Modulators (TODO)
			//if (pbag->modNdx < pbag[1].modNdx) addUnsupportedOpcode("any modulator");

			// Handle preset's global zone.
			if (ppbag == hydra->pbags + pphdr->presetBagNdx && !hadGenInstrument)
				globalRegion = presetRegion;
		}
		preset->regionNum = region_index;
	}
	return 1;
}

#ifdef STB_VORBIS_INCLUDE_STB_VORBIS_H
static int tsf_decode_ogg(const tsf_u8 *pSmpl, const tsf_u8 *pSmplEnd, float** pRes, tsf_u32* pResNum, tsf_u32* pResMax, tsf_u32 resInitial)
{
	float *res = *pRes, *oldres; tsf_u32 resNum = *pResNum; tsf_u32 resMax = *pResMax; stb_vorbis *v;

	// Use whatever stb_vorbis API that is available (either pull or push)
	#if !defined(STB_VORBIS_NO_PULLDATA_API) && !defined(STB_VORBIS_NO_FROMMEMORY)
	v = stb_vorbis_open_memory(pSmpl, (int)(pSmplEnd - pSmpl), TSF_NULL, TSF_NULL);
	#else
	{ int use, err; v = stb_vorbis_open_pushdata(pSmpl, (int)(pSmplEnd - pSmpl), &use, &err, TSF_NULL); pSmpl += use; }
	#endif
	if (v == TSF_NULL) return 0;

	for (;;)
	{
		float** outputs; int n_samples;

		// Decode one frame of vorbis samples with whatever stb_vorbis API that is available
		#if !defined(STB_VORBIS_NO_PULLDATA_API) && !defined(STB_VORBIS_NO_FROMMEMORY)
		n_samples = stb_vorbis_get_frame_float(v, TSF_NULL, &outputs);
		if (!n_samples) break;
		#else
		if (pSmpl >= pSmplEnd) break;
		{ int use = stb_vorbis_decode_frame_pushdata(v, pSmpl, (int)(pSmplEnd - pSmpl), TSF_NULL, &outputs, &n_samples); pSmpl += use; }
		if (!n_samples) continue;
		#endif

		// Expand our output buffer if necessary then copy over the decoded frame samples
		resNum += n_samples;
		if (resNum > resMax)
		{
			do { resMax += (resMax ? (resMax < 1048576 ? resMax : 1048576) : resInitial); } while (resNum > resMax);
			oldres = res;
			res = (float*)TSF_REALLOC(res, resMax * sizeof(float));
			if (!res) { TSF_FREE(oldres); stb_vorbis_close(v); return 0; }
		}
		TSF_MEMCPY(res + resNum - n_samples, outputs[0], n_samples * sizeof(float));
	}
	stb_vorbis_close(v);
	*pRes = res; *pResNum = resNum; *pResMax = resMax;
	return 1;
}

static int tsf_decode_sf3_samples(const void* rawBuffer, float** pFloatBuffer, unsigned int* pSmplCount, struct tsf_hydra *hydra)
{
	const tsf_u8* smplBuffer = (const tsf_u8*)rawBuffer;
	tsf_u32 smplLength = *pSmplCount, resNum = 0, resMax = 0, resInitial = (smplLength > 0x100000 ? (smplLength & ~0xFFFFF) : 65536);
	float *res = TSF_NULL, *oldres;
	int i, shdrLast = hydra->shdrNum - 1, is_sf3 = 0;
	for (i = 0; i <= shdrLast; i++)
	{
		struct tsf_hydra_shdr *shdr = &hydra->shdrs[i];
		if (shdr->sampleType & 0x30) // compression flags (sometimes Vorbis flag)
		{
			const tsf_u8 *pSmpl = smplBuffer + shdr->start, *pSmplEnd = smplBuffer + shdr->end;
			if (pSmpl + 4 > pSmplEnd || !TSF_FourCCEquals(pSmpl, "OggS"))
			{
				shdr->start = shdr->end = shdr->startLoop = shdr->endLoop = 0;
				continue;
			}

			// Fix up sample indices in shdr (end index is set after decoding)
			shdr->start = resNum;
			shdr->startLoop += resNum;
			shdr->endLoop += resNum;
			if (!tsf_decode_ogg(pSmpl, pSmplEnd, &res, &resNum, &resMax, resInitial)) { TSF_FREE(res); return 0; }
			shdr->end = resNum;
			is_sf3 = 1;
		}
		else // raw PCM sample
		{
			float *out; short *in = (short*)smplBuffer + resNum, *inEnd; tsf_u32 oldResNum = resNum;
			if (is_sf3) // Fix up sample indices in shdr
			{
				tsf_u32 fix_offset = resNum - shdr->start;
				in -= fix_offset;
				shdr->start = resNum;
				shdr->end += fix_offset;
				shdr->startLoop += fix_offset;
				shdr->endLoop += fix_offset;
			}
			inEnd = in + ((shdr->end >= shdr->endLoop ? shdr->end : shdr->endLoop) - resNum);
			// An odd trailing byte is not a complete PCM frame.
			if (i == shdrLast || (tsf_u8*)inEnd > (smplBuffer + (smplLength & ~1u))) inEnd = (short*)(smplBuffer + (smplLength & ~1u));
			if (inEnd <= in) continue;

			// expand our output buffer if necessary then convert the PCM data from short to float
			resNum += (tsf_u32)(inEnd - in);
			if (resNum > resMax)
			{
				do { resMax += (resMax ? (resMax < 1048576 ? resMax : 1048576) : resInitial); } while (resNum > resMax);
				resMax = TSF_ALLOC_GUARD(resMax, sizeof(float));
	if (!resMax || resMax < resNum) { TSF_FREE(res); return 0; }
				oldres = res;
				res = (float*)TSF_REALLOC(res, (size_t)resMax * sizeof(float));
				if (!res) { TSF_FREE(oldres); return 0; }
			}

			// Convert the samples from short to float
			for (out = res + oldResNum; in < inEnd;)
				*(out++) = (float)(*(in++) / 32767.0);
		}
	}

	// Trim the sample buffer down then return success (unless out of memory)
	if (!res) { TSF_FREE(res); return 0; }
	resNum = TSF_ALLOC_GUARD(resNum, sizeof(float));
	if (!resNum) { TSF_FREE(res); return 0; }
	if (!(*pFloatBuffer = (float*)TSF_REALLOC(res, ((size_t)resNum + 1) * sizeof(float)))) { TSF_FREE(res); return 0; }
	(*pFloatBuffer)[resNum] = 0.0f; // padding sample for the interpolation
	*pSmplCount = resNum;
	return 1;
}
#endif

/* Read PCM directly into its final allocation. Bound read requests to signed-int
 * range: tsf_stream.read returns int even when the chunk exceeds 2 GiB. */
static int tsf_load_pcm_samples(tsf_s16** pShortBuffer, unsigned int* pSmplCount, struct tsf_riffchunk *chunkSmpl, struct tsf_stream* stream)
{
	tsf_u32 remaining = chunkSmpl->size & ~1u;
	tsf_u8* out;
	*pSmplCount = remaining / (unsigned int)sizeof(tsf_s16);
	#if defined(__SIZEOF_SIZE_T__) && __SIZEOF_SIZE_T__ == 4
	if ((size_t)*pSmplCount > (size_t)-1 / sizeof(tsf_s16) - 1) return 0;
	#endif
	*pShortBuffer = (tsf_s16*)TSF_MALLOC(((size_t)*pSmplCount + 1) * sizeof(tsf_s16));
	if (!*pShortBuffer) return 0;
	out = (tsf_u8*)*pShortBuffer;
	while (remaining)
	{
		unsigned int count = (remaining > 1048576u ? 1048576u : remaining);
		if (stream->read(stream->data, out, count) != (int)count) return 0;
		out += count;
		remaining -= count;
	}
	/* For an odd chunk, consume both its unused byte and its RIFF alignment byte. */
	if ((chunkSmpl->size & 1) && !stream->skip(stream->data, 2)) return 0;
	(*pShortBuffer)[*pSmplCount] = 0;
	return 1;
}

static int tsf_load_samples(void** pRawBuffer, float** pFloatBuffer, tsf_s16** pShortBuffer, unsigned int* pSmplCount, struct tsf_riffchunk *chunkSmpl, struct tsf_stream* stream)
{
	#ifdef STB_VORBIS_INCLUDE_STB_VORBIS_H
	// With OGG Vorbis support we cannot pre-allocate the memory for tsf_decode_sf3_samples
	tsf_u32 resNum, resMax; float* oldres;
	(void)pShortBuffer;
	*pSmplCount = chunkSmpl->size;
	*pRawBuffer = (void*)TSF_MALLOC(*pSmplCount);
	if (!*pRawBuffer || (tsf_u32)stream->read(stream->data, *pRawBuffer, chunkSmpl->size) != chunkSmpl->size) return 0;
	if (chunkSmpl->size & 1) { if (!stream->skip(stream->data, 1)) return 0; } //odd sized chunks have a trailing byte we did not read
	if (chunkSmpl->id[3] != 'o') return 1;

	// Decode custom .sfo 'smpo' format where all samples are in a single ogg stream
	resNum = resMax = 0;
	if (!tsf_decode_ogg((tsf_u8*)*pRawBuffer, (tsf_u8*)*pRawBuffer + chunkSmpl->size, pFloatBuffer, &resNum, &resMax, 65536)) return 0;
	oldres = *pFloatBuffer;
	if (!oldres || (size_t)resNum > (size_t)-1 / sizeof(float) - 1) return 0; //size computation would overflow
	// one extra zero sample at the end so linear interpolation never reads past the buffer
	if (!(*pFloatBuffer = (float*)TSF_REALLOC(*pFloatBuffer, ((size_t)resNum + 1) * sizeof(float)))) { *pFloatBuffer = oldres; return 0; }
	(*pFloatBuffer)[resNum] = 0.0f;
	*pSmplCount = resNum;
	return 1;
	#else
	(void)pRawBuffer;
	(void)pFloatBuffer;
	return tsf_load_pcm_samples(pShortBuffer, pSmplCount, chunkSmpl, stream);
	#endif
}

static int tsf_voice_envelope_release_samples(struct tsf_voice_envelope* e, float outSampleRate)
{
	return (int)((e->parameters.release <= 0 ? TSF_FASTRELEASETIME : e->parameters.release) * outSampleRate);
}

static void tsf_voice_envelope_nextsegment(struct tsf_voice_envelope* e, short active_segment, float outSampleRate)
{
	switch (active_segment)
	{
		case TSF_SEGMENT_NONE:
			e->samplesUntilNextSegment = (int)(e->parameters.delay * outSampleRate);
			if (e->samplesUntilNextSegment > 0)
			{
				e->segment = TSF_SEGMENT_DELAY;
				e->segmentIsExponential = TSF_FALSE;
				e->level = 0.0;
				e->slope = 0.0;
				return;
			}
			/* fall through */
		case TSF_SEGMENT_DELAY:
			e->samplesUntilNextSegment = (int)(e->parameters.attack * outSampleRate);
			if (e->samplesUntilNextSegment > 0)
			{
				if (!e->isAmpEnv)
				{
					//mod env attack duration scales with velocity (velocity of 1 is full duration, max velocity is 0.125 times duration)
					e->samplesUntilNextSegment = (int)(e->parameters.attack * ((145 - e->midiVelocity) / 144.0f) * outSampleRate);
				}
				e->segment = TSF_SEGMENT_ATTACK;
				e->segmentIsExponential = TSF_FALSE;
				e->level = 0.0f;
				e->slope = 1.0f / e->samplesUntilNextSegment;
				return;
			}
			/* fall through */
		case TSF_SEGMENT_ATTACK:
			e->samplesUntilNextSegment = (int)(e->parameters.hold * outSampleRate);
			if (e->samplesUntilNextSegment > 0)
			{
				e->segment = TSF_SEGMENT_HOLD;
				e->segmentIsExponential = TSF_FALSE;
				e->level = 1.0f;
				e->slope = 0.0f;
				return;
			}
			/* fall through */
		case TSF_SEGMENT_HOLD:
			e->samplesUntilNextSegment = (int)(e->parameters.decay * outSampleRate);
			if (e->samplesUntilNextSegment > 0)
			{
				e->segment = TSF_SEGMENT_DECAY;
				e->level = 1.0f;
				if (e->isAmpEnv)
				{
					// I don't truly understand this; just following what LinuxSampler does.
					float mysterySlope = -9.226f / e->samplesUntilNextSegment;
					e->slope = TSF_EXPF(mysterySlope);
					e->segmentIsExponential = TSF_TRUE;
					if (e->parameters.sustain > 0.0f)
					{
						// Again, this is following LinuxSampler's example, which is similar to
						// SF2-style decay, where "decay" specifies the time it would take to
						// get to zero, not to the sustain level.  The SFZ spec is not that
						// specific about what "decay" means, so perhaps it's really supposed
						// to specify the time to reach the sustain level.
						e->samplesUntilNextSegment = (int)(TSF_LOG(e->parameters.sustain) / mysterySlope);
					}
				}
				else
				{
					e->slope = -1.0f / e->samplesUntilNextSegment;
					e->samplesUntilNextSegment = (int)(e->parameters.decay * (1.0f - e->parameters.sustain) * outSampleRate);
					e->segmentIsExponential = TSF_FALSE;
				}
				return;
			}
			/* fall through */
		case TSF_SEGMENT_DECAY:
			e->segment = TSF_SEGMENT_SUSTAIN;
			e->level = e->parameters.sustain;
			e->slope = 0.0f;
			e->samplesUntilNextSegment = 0x7FFFFFFF;
			e->segmentIsExponential = TSF_FALSE;
			return;
		case TSF_SEGMENT_SUSTAIN:
			e->segment = TSF_SEGMENT_RELEASE;
			e->samplesUntilNextSegment = tsf_voice_envelope_release_samples(e, outSampleRate);
			if (e->isAmpEnv)
			{
				// I don't truly understand this; just following what LinuxSampler does.
				float mysterySlope = -9.226f / e->samplesUntilNextSegment;
				e->slope = TSF_EXPF(mysterySlope);
				e->segmentIsExponential = TSF_TRUE;
			}
			else
			{
				e->slope = -e->level / e->samplesUntilNextSegment;
				e->segmentIsExponential = TSF_FALSE;
			}
			return;
		case TSF_SEGMENT_RELEASE:
		default:
			e->segment = TSF_SEGMENT_DONE;
			e->segmentIsExponential = TSF_FALSE;
			e->level = e->slope = 0.0f;
			e->samplesUntilNextSegment = 0x7FFFFFF;
	}
}

static void tsf_voice_envelope_setup(struct tsf_voice_envelope* e, struct tsf_envelope* new_parameters, int midiNoteNumber, short midiVelocity, TSF_BOOL isAmpEnv, float outSampleRate)
{
	e->parameters = *new_parameters;
	if (e->parameters.keynumToHold)
	{
		e->parameters.hold += e->parameters.keynumToHold * (60.0f - midiNoteNumber);
		e->parameters.hold = (e->parameters.hold < -10000.0f ? 0.0f : tsf_timecents2Secsf(e->parameters.hold));
	}
	if (e->parameters.keynumToDecay)
	{
		e->parameters.decay += e->parameters.keynumToDecay * (60.0f - midiNoteNumber);
		e->parameters.decay = (e->parameters.decay < -10000.0f ? 0.0f : tsf_timecents2Secsf(e->parameters.decay));
	}
	e->midiVelocity = midiVelocity;
	e->isAmpEnv = isAmpEnv;
	tsf_voice_envelope_nextsegment(e, TSF_SEGMENT_NONE, outSampleRate);
}

static void tsf_voice_envelope_process(struct tsf_voice_envelope* e, int numSamples, float outSampleRate)
{
	if (e->slope)
	{
		if (e->segmentIsExponential) e->level *= TSF_POWF(e->slope, (float)numSamples);
		else e->level += (e->slope * numSamples);
	}
	if ((e->samplesUntilNextSegment -= numSamples) <= 0)
		tsf_voice_envelope_nextsegment(e, e->segment, outSampleRate);
}

static void tsf_voice_lowpass_setup(struct tsf_voice_lowpass* e, float Fc)
{
	// Improved lowpass filter: RBJ biquad topology with a pre-warped tangent
	// and explicit clamping, which keeps the coefficients finite and the
	// response stable for the full range of cutoff frequencies and Q values.
	// The previous implementation used an unguarded tan() that could produce
	// denormals/inf for cutoffs very close to Nyquist.
	if (!(Fc > 0.0f)) Fc = 0.0f;
	if (Fc > 0.49f) Fc = 0.49f; //stay below Nyquist with a safety margin
	double QInv = e->QInv;
	if (!(QInv > 0.0)) QInv = 1.0;
	if (QInv > 1.0) QInv = 1.0; //QInv is 1/Q; clamp to a stable range
	double K = TSF_TAN(TSF_PI * Fc), KK = K * K;
	double norm = 1 / (1 + K * QInv + KK);
	e->ta0 = KK * norm;
	e->ta1 = 2 * e->ta0;
	e->tb1 = 2 * (KK - 1) * norm;
	e->tb2 = (1 - K * QInv + KK) * norm;
	e->currentFc = (double)Fc;
	// When the filter is already running, ramp towards the new coefficients
	// instead of jumping, which removes the zipper noise on cutoff changes.
	if (e->active && e->rampRemaining <= 0)
	{
		e->rampTotal = TSF_RENDER_EFFECTSAMPLEBLOCK;
		e->rampRemaining = TSF_RENDER_EFFECTSAMPLEBLOCK;
	}
	else if (!e->active)
	{
		e->a0 = e->ta0; e->a1 = e->ta1; e->b1 = e->tb1; e->b2 = e->tb2;
		e->rampTotal = e->rampRemaining = 0;
	}
}

/* Apply the per-sample coefficient ramp. Called once for every rendered sample. */
static TSF_FORCE_INLINE void tsf_voice_lowpass_ramp(struct tsf_voice_lowpass* e)
{
	if (e->rampRemaining <= 0) return;
	double step = 1.0 / (double)e->rampTotal;
	e->a0 += (e->ta0 - e->a0) * step;
	e->a1 += (e->ta1 - e->a1) * step;
	e->b1 += (e->tb1 - e->b1) * step;
	e->b2 += (e->tb2 - e->b2) * step;
	e->rampRemaining--;
	if (e->rampRemaining <= 0)
	{
		e->a0 = e->ta0; e->a1 = e->ta1; e->b1 = e->tb1; e->b2 = e->tb2;
	}
}

static TSF_FORCE_INLINE float tsf_voice_lowpass_process(struct tsf_voice_lowpass* e, double In)
{
	double Out = In * e->a0 + e->z1; e->z1 = In * e->a1 + e->z2 - e->b1 * Out; e->z2 = In * e->a0 - e->b2 * Out; return (float)Out;
}



/* Catmull-Rom spline interpolation for high-quality pitch shifting.
 * The render loop keeps position bounded; we only need local boundary handling. */
/* Match the original PCM conversion exactly, including -32768. No clipping and
 * no /32768 normalization: pinned audio stays stable.
 *
 * E15: on platforms where double is binary64 (x86-64/SSE2, ARM/NEON),
 * (double)s / 32767.0 and (double)s * (1.0/32767.0) produce the same float
 * for every one of the 65536 possible PCM16 values (exhaustively verified in
 * tests/perf.c), so the multiply-by-reciprocal is used: it replaces a double
 * division per interpolation tap, the largest single cost of the render loop
 * (callgrind, HARDENING.md E15).
 *
 * On the x87 FPU (32-bit x86 without SSE2) both forms instead round to
 * 80-bit extended precision, where they diverge for 2 of the 65536 values.
 * The multiply would shift the pinned m32 baseline, so that path keeps the
 * original division: every pinned lane renders bit-identically to pre-E15. */
#if defined(__i386__) && !defined(__SSE2__)
static TSF_FORCE_INLINE float tsf_pcm16_to_float(tsf_s16 s)
{
	return (float)((double)s / 32767.0);
}
#else
#define TSF_PCM16_SCALE (1.0 / 32767.0)
static TSF_FORCE_INLINE float tsf_pcm16_to_float(tsf_s16 s)
{
	return (float)((double)s * TSF_PCM16_SCALE);
}
#endif

static TSF_FORCE_INLINE float tsf_sample_read(const tsf* f, unsigned int pos)
{
	/* Cubic interpolation can request two taps past the final frame.
	 * Treat those taps as silence without reading beyond the one-frame pad. */
	if (pos >= f->sampleTotal) return 0.0f;
	return f->fontSamples16 ? tsf_pcm16_to_float(f->fontSamples16[pos]) : f->fontSamples[pos];
}

static TSF_FORCE_INLINE float tsf_voice_interpolate(const tsf* f, double position,
	unsigned int sampleStart, unsigned int sampleEnd,
	unsigned int loopStart, unsigned int loopEnd, TSF_BOOL isLooping)
{
	unsigned int loopLen = (loopEnd >= loopStart) ? (loopEnd - loopStart + 1) : 0;
	if (isLooping && loopLen > 0)
	{
		// Position is kept near [loopStart, loopEnd+1) by render loop.
		// Handle the case where position slightly exceeds loopEnd (by < pitchRatio).
		if (position >= (double)loopEnd + 1.0)
			position -= (double)loopLen;
		else if (position < (double)loopStart)
			position += (double)loopLen;
	}
	else
	{
		if (position < (double)sampleStart) position = (double)sampleStart;
		if (position > (double)sampleEnd) position = (double)sampleEnd;
	}
	unsigned int pos = (unsigned int)position;
	float x = (float)(position - pos);
	float a = tsf_sample_read(f, (pos >= 1) ? pos - 1 : 0);
	float b = tsf_sample_read(f, pos);
	float c = tsf_sample_read(f, pos + 1);
	float d = tsf_sample_read(f, pos + 2);
	return b + 0.5f * x * (c - a + x * (2.0f*a - 5.0f*b + 4.0f*c - d + x * (3.0f*(b-c) + d-a)));
}

/* SF2.04 8.1.3: FreqModLFO and FreqVibLFO are absolute cents and the waveform is
 * fixed by the specification: both LFOs are triangle waves. The generator value is
 * used as-is; there is no waveform selector in the format. 0 cents is the spec
 * default frequency (8.176 Hz), not a disabled LFO. */
static void tsf_voice_lfo_setup(struct tsf_voice_lfo* e, float delay, int freqCents, float outSampleRate)
{
	e->samplesUntil = (int)(delay * outSampleRate);
	e->freqCents = freqCents;
	e->delta = (4.0f * tsf_cents2Hertz((float)freqCents) / outSampleRate);
	e->level = 0;
}

static void tsf_voice_lfo_process(struct tsf_voice_lfo* e, int blockSamples, float outSampleRate)
{
	(void)outSampleRate;
	if (e->samplesUntil > blockSamples) { e->samplesUntil -= blockSamples; return; }
	e->level += e->delta * blockSamples;
	if      (e->level >  1.0f) { e->delta = -e->delta; e->level =  2.0f - e->level; }
	else if (e->level < -1.0f) { e->delta = -e->delta; e->level = -2.0f - e->level; }
}

static void tsf_voice_kill(struct tsf_voice* v)
{
	v->playingPreset = -1;
}

static void tsf_voice_end(tsf* f, struct tsf_voice* v)
{
	// if maxVoiceNum is set, assume that voice rendering and note queuing are on separate threads
	// so to minimize the chance that voice rendering would advance the segment at the same time
	// we just do it twice here and hope that it sticks
	int repeats = (f->maxVoiceNum ? 2 : 1);
	while (repeats--)
	{
		tsf_voice_envelope_nextsegment(&v->ampenv, TSF_SEGMENT_SUSTAIN, f->outSampleRate);
		tsf_voice_envelope_nextsegment(&v->modenv, TSF_SEGMENT_SUSTAIN, f->outSampleRate);
		if (v->region->loop_mode == TSF_LOOPMODE_SUSTAIN)
		{
			// Continue playing, but stop looping.
			v->loopEnd = v->loopStart;
		}
	}
}

static void tsf_voice_endquick(tsf* f, struct tsf_voice* v)
{
	// if maxVoiceNum is set, assume that voice rendering and note queuing are on separate threads
	// so to minimize the chance that voice rendering would advance the segment at the same time
	// we just do it twice here and hope that it sticks
	int repeats = (f->maxVoiceNum ? 2 : 1);
	while (repeats--)
	{
		v->ampenv.parameters.release = 0.0f; tsf_voice_envelope_nextsegment(&v->ampenv, TSF_SEGMENT_SUSTAIN, f->outSampleRate);
		v->modenv.parameters.release = 0.0f; tsf_voice_envelope_nextsegment(&v->modenv, TSF_SEGMENT_SUSTAIN, f->outSampleRate);
	}
}

/* E9: overflow (voice stealing) score of a voice. A HIGHER score means the
 * voice is more important and therefore less likely to be stolen: when every
 * voice is busy and a maximum voice count is set (tsf_set_max_voices), the
 * voice with the LOWEST score is the one that is killed.
 *
 * The terms and their defaults follow the documented meaning of FluidSynth's
 * synth.overflow.* settings (doc/fluidsettings.xml):
 *   percussion +4000  score added to voices on a percussion channel: "a higher
 *                     priority and less chance of being killed"
 *   released   -2000  added to voices "that have already received a note-off
 *                     event", which are "killed first in an overflow situation"
 *   sustained  -1000  added to voices held by the sustain pedal: they are
 *                     "considered less important and are more likely to be
 *                     killed"
 *   important  +5000  added to voices on a channel marked "important"
 *   volume      +500  setting multiplied by "the voice volume, normalized to a
 *                     value between 0 and 1": louder voices are protected
 *   age        +1000  the weight is "divided by the number of seconds this
 *                     voice has been active", so a voice that has just started
 *                     scores highest and older voices score lower (and are
 *                     therefore stolen first)
 * The age term is weight / (1 + seconds active) rather than the raw reciprocal:
 * a voice started in the same block as the note that caused the overflow would
 * otherwise score millions and out-rank the important-channel bonus, which
 * would break "the melody on the important channel survives a dense chord".
 * It still falls monotonically with age, so an old voice always scores below a
 * new one. */
static float tsf_voice_overflow_score(tsf* f, struct tsf_voice* v)
{
	struct tsf_channel* c = TSF_NULL;
	float score = 0.0f, amplitude, ageSeconds;

	if (f->channels && v->playingChannel >= 0 && v->playingChannel < f->channels->channelNum)
		c = &f->channels->channels[v->playingChannel];

	if (c && c->drumFlag) score += f->overflowWeights.percussion;
	if (v->ampenv.segment >= TSF_SEGMENT_RELEASE) score += f->overflowWeights.released;
	if (v->heldSustain || v->heldSostenuto) score += f->overflowWeights.sustained;
	if (c && c->important) score += f->overflowWeights.important;

	/* Voice volume normalised to 0..1: the voice's own gain (everything except
	 * the global gain) times the current amplitude-envelope level. */
	amplitude = tsf_decibelsToGain(v->noteGainDB - f->globalGainDB) * v->ampenv.level;
	if (!(amplitude > 0.0f)) amplitude = 0.0f; else if (amplitude > 1.0f) amplitude = 1.0f;
	score += f->overflowWeights.volume * amplitude;

	ageSeconds = (f->outSampleRate > 0.0f ? (float)(f->sampleClock - v->startSample) / f->outSampleRate : 0.0f);
	if (!(ageSeconds > 0.0f)) ageSeconds = 0.0f;
	score += f->overflowWeights.age / (1.0f + ageSeconds);

	return score;
}

static void tsf_voice_calcpitchratio(struct tsf* f, struct tsf_voice* v, float pitchShift, float outSampleRate)
{
	/* v->voiceTranspose (E4 app master + E6 file master/part transpose, baked
	 * at note-on, 0 for drums) shifts the pitch key; playingKey stays the
	 * received key for matching. f->masterTune (E4, app) and f->fileMasterTune
	 * (E6, universal fine tuning) are fine cents applied live so re-tuning
	 * re-pitches held voices. */
	double note = v->playingKey + v->voiceTranspose + (f->masterTune + f->fileMasterTune) / 100.0 + v->region->transpose + v->region->tune / 100.0 + v->modPitchCents / 100.0;
	double adjustedPitch = v->region->pitch_keycenter + (note - v->region->pitch_keycenter) * (v->region->pitch_keytrack / 100.0);
	if (pitchShift) adjustedPitch += pitchShift;
	v->pitchInputTimecents = adjustedPitch * 100.0;
	v->pitchOutputFactor = v->region->sample_rate / (tsf_timecents2Secsd(v->region->pitch_keycenter * 100.0) * outSampleRate);
}

static struct tsf_channel* tsf_voice_mod_channel(tsf* f, struct tsf_voice* v)
{
	if (!f->channels || v->playingChannel < 0 || v->playingChannel >= f->channels->channelNum) return TSF_NULL;
	return &f->channels->channels[v->playingChannel];
}

/* Raw value of one modulator source operator, decoded as an SF2.04 source
 * (Table 5.5.4). The 0x0080 bit marks a MIDI continuous controller whose
 * number is bits 0-6; without it the index is a general controller, which may
 * be a built-in (velocity, keynumber, envelopes, ...) or one of the CC slots.
 * Sources that only make sense at note-on (envelope stages, LFO rates/delays,
 * velocity sensitivity, key-range math) are evaluated here and are static for
 * the life of the voice. */
static float tsf_mod_source_raw(tsf* f, struct tsf_voice* v, struct tsf_channel* c, unsigned int src, float* range)
{
	(void)f;
	/* SF2.01 section 8.2.1: the 7-bit index selects the source, bit 7 (0x0080)
	 * selects the MIDI CC palette. All other values are reserved; the spec says
	 * to ignore the whole modulator, which here amounts to contributing zero. */
	*range = 128.0f;
	if (src & 0x0080) /* a MIDI continuous controller */
	{
		unsigned int ccn = src & 0x7F;
		return (c ? (float)c->cc[ccn] : 0.0f);
	}
	switch (src & 0x7F)
	{
		case 0:  return *range;                                                      /* no controller: value 1 */
		case 2:  return (float)v->modVelocity;                                       /* note-on velocity */
		case 3:  return (float)v->playingKey;                                        /* note-on key number */
		case 10: return (float)v->polyPressure;                                      /* poly pressure */
		case 13: return (c ? (float)c->chanPressure : 0.0f);                         /* channel pressure */
		case 14: *range = 16384.0f; return (c ? (float)c->pitchWheel : 8192.0f);     /* pitch wheel */
		case 16: return (c ? c->pitchRange * 100.0f : 200.0f);                       /* pitch wheel sensitivity, cents */
	}
	return 0.0f;
}

/* Apply the curve/polarity/direction bits of a source operator to a value. */
static float tsf_mod_transform_value(float val, unsigned int flags, float range)
{
	float n = (range > 0.0f ? val / range : 0.0f);
	unsigned int type = (flags >> 10) & 0x3F;
	int negative = (flags & 0x0100) != 0;
	int bipolar = (flags & 0x0200) != 0;
	if (type == 3) /* switch */
	{
		if (bipolar) return (n >= 0.5f ? (negative ? -1.0f : 1.0f) : 0.0f);
		return (n >= 0.5f ? 1.0f : (negative ? 1.0f : 0.0f));
	}
	if (type == 1) /* concave */
	{
		if (bipolar) return (n > 0.5f ?  tsf_mod_concave(254.0f * (n - 0.5f)) : -tsf_mod_concave(254.0f * (0.5f - n)));
		return tsf_mod_concave(127.0f * (negative ? (1.0f - n) : n));
	}
	if (type == 2) /* convex */
	{
		if (bipolar) return (n > 0.5f ?  tsf_mod_convex(254.0f * (n - 0.5f)) : -tsf_mod_convex(254.0f * (0.5f - n)));
		return tsf_mod_convex(127.0f * (negative ? (1.0f - n) : n));
	}
	if (bipolar) return (negative ? (1.0f - 2.0f * n) : (-1.0f + 2.0f * n));
	return (negative ? (1.0f - n) : n);
}

/* Output of one modulator: amount * primary * secondary (SF2.01 section 9.5). */
static float tsf_mod_value(const struct tsf_modulator* m, tsf* f, struct tsf_voice* v, struct tsf_channel* c)
{
	float r1 = 128.0f, r2 = 128.0f, out;
	float v1 = tsf_mod_transform_value(tsf_mod_source_raw(f, v, c, m->srcOper, &r1), m->srcOper, r1);
	float v2 = tsf_mod_transform_value(tsf_mod_source_raw(f, v, c, m->amtSrcOper, &r2), m->amtSrcOper, r2);
	out = (float)m->amount * v1 * v2;
	if (m->transOper & 0x0001) out = (out < 0.0f ? -out : out); /* absolute value transform */
	return out;
}

/* Apply a single modulator to the voice accumulators. Returns non-zero when it
 * is driven by a continuously changing source (used to set the per-block
 * hasDynamicMod bits at note-on). */
static int tsf_voice_apply_one_mod(tsf* f, struct tsf_voice* v, struct tsf_channel* c, const struct tsf_modulator* m, int dynamicOnly)
{
	int dyn = tsf_mod_is_dynamic(m);
	float value;
	if (!dynamicOnly && dyn)
	{
		v->hasDynamicMod |= 8;
		switch (m->destOper)
		{
			case  5: case  6: case 51: case 52: v->hasDynamicMod |= 2; break; /* pitch */
			case  8: case  9: case 10: case 11:           v->hasDynamicMod |= 1; break; /* filter */
			case 13: case 48:                             v->hasDynamicMod |= 4; break; /* gain */
			case 17: v->hasDynamicMod |= 16; break; /* pan */
			default: break;
		}
		return 1;
	}
	if (dynamicOnly != dyn) return 0;
	value = tsf_mod_value(m, f, v, c);
	switch (m->destOper)
	{
		case  5: if (dyn) v->modModLfoToPitchDyn += value; else v->modModLfoToPitch += value; break; /* mod LFO to pitch */
		case  6: if (dyn) v->modVibLfoToPitchDyn += value; else v->modVibLfoToPitch += value; break; /* vib LFO to pitch */
		case  7: if (!dyn) v->modPitchCents += value; break; /* mod envelope to pitch (static offset) */
		case  8: if (dyn) v->modFilterFcDyn += value; else v->modFilterFc += value; break; /* filter cutoff, cents */
		case  9: if (dyn) v->modFilterQDyn += value; else v->modFilterQ += value; break; /* filter Q, 0.1 dB units */
		case 10: if (dyn) v->modModLfoToFilterFcDyn += value; else v->modModLfoToFilterFc += value; break;
		case 11: if (!dyn) v->modFilterFc += value; break; /* mod envelope to filter */
		case 13: if (dyn) v->modModLfoToVolumeDyn += value * 0.1f; else v->modModLfoToVolume += value * 0.1f; break;
		case 15: v->modChorusSend += value * 0.001f; if (v->modChorusSend < 0.0f) v->modChorusSend = 0.0f; else if (v->modChorusSend > 1.0f) v->modChorusSend = 1.0f; break;
		case 16: v->modReverbSend += value * 0.001f; if (v->modReverbSend < 0.0f) v->modReverbSend = 0.0f; else if (v->modReverbSend > 1.0f) v->modReverbSend = 1.0f; break;
		case 17: if (dyn) v->modPanDyn += value * 0.001f; else v->modPan += value * 0.001f; break; /* pan, -500..500 */
		case 48: if (dyn) v->modAttenuationDBDyn += value * 0.01f; else v->modAttenuationDB += value * 0.01f; break; /* attenuation, 0.01 dB */
		case 51: if (dyn) v->modPitchCentsDyn += value * 100.0f; else v->modPitchCents += value * 100.0f; break; /* coarse tune, semitones */
		case 52: if (dyn) v->modPitchCentsDyn += value; else v->modPitchCents += value; break;                   /* fine tune, cents */
		/* LFO delay + frequency (SF2.01 gen 21-24): note-on static, applied to the
		 * per-voice LFO setup (delay in timecents, freq in cents). */
		case 21: if (!dyn) v->modLfoDelayMod += value; break;
		case 22: if (!dyn) v->modLfoFreqMod += value; break;
		case 23: if (!dyn) v->modLfoDelayVib += value; break;
		case 24: if (!dyn) v->modLfoFreqVib += value; break;
		/* Modulation envelope (gen 25-32): note-on static.
		 * Times in timecents, sustain in 0.1% of the attack peak, 31/32 in
		 * timecents per key. */
		case 25: if (!dyn) v->modModEnvDelay += value; break;
		case 26: if (!dyn) v->modModEnvAttack += value; break;
		case 27: if (!dyn) v->modModEnvHold += value; break;
		case 28: if (!dyn) v->modModEnvDecay += value; break;
		case 29: if (!dyn) v->modModEnvSustain += value; break;
		case 30: if (!dyn) v->modModEnvRelease += value; break;
		case 31: if (!dyn) v->modModEnvKeyHold += value; break;
		case 32: if (!dyn) v->modModEnvKeyDecay += value; break;
		/* Volume envelope (gen 33-40): note-on static. Times in timecents,
		 * 37 in cB attenuation, 39/40 in timecents per key. */
		case 33: if (!dyn) v->modVolEnvDelay += value; break;
		case 34: if (!dyn) v->modVolEnvAttack += value; break;
		case 35: if (!dyn) v->modVolEnvHold += value; break;
		case 36: if (!dyn) v->modVolEnvDecay += value; break;
		case 37: if (!dyn) v->modVolEnvSustain += value; break;
		case 38: if (!dyn) v->modVolEnvRelease += value; break;
		case 39: if (!dyn) v->modVolEnvKeyHold += value; break;
		case 40: if (!dyn) v->modVolEnvKeyDecay += value; break;
		default: break; /* unsupported destination */
	}
	return 0;
}

/* Evaluate the region modulators of a voice. dynamicOnly == 0 collects the
 * note-on time contributions, dynamicOnly == 1 refreshes the ones driven by
 * continuously changing sources (CC, channel pressure, pitch wheel). */
static void tsf_voice_apply_modulators(tsf* f, struct tsf_voice* v, int dynamicOnly)
{
	struct tsf_region* region = v->region;
	struct tsf_channel* c = (dynamicOnly || 1) ? tsf_voice_mod_channel(f, v) : TSF_NULL;
	int i;
	if (dynamicOnly)
	{
		v->modFilterFcDyn = v->modAttenuationDBDyn = v->modVibLfoToPitchDyn = 0.0f;
		v->modModLfoToPitchDyn = v->modModLfoToFilterFcDyn = v->modModLfoToVolumeDyn = 0.0f;
		v->modPitchCentsDyn = v->modPanDyn = v->modFilterQDyn = 0.0f;
	}
	else
	{
		v->modPitchCents = v->modPitchCentsDyn = v->modFilterFc = v->modAttenuationDB = 0.0f;
		v->modVibLfoToPitch = v->modModLfoToPitch = v->modModLfoToFilterFc = v->modModLfoToVolume = 0.0f;
		v->modPan = v->modPanDyn = v->modFilterQ = v->modFilterQDyn = 0.0f;
		v->modLfoDelayMod = v->modLfoDelayVib = v->modLfoFreqMod = v->modLfoFreqVib = 0.0f;
		v->modModEnvDelay = v->modModEnvAttack = v->modModEnvHold = v->modModEnvDecay = v->modModEnvRelease = 0.0f;
		v->modModEnvSustain = v->modModEnvKeyHold = v->modModEnvKeyDecay = 0.0f;
		v->modVolEnvDelay = v->modVolEnvAttack = v->modVolEnvHold = v->modVolEnvDecay = v->modVolEnvRelease = 0.0f;
		v->modVolEnvSustain = v->modVolEnvKeyHold = v->modVolEnvKeyDecay = 0.0f;
		v->modChorusSend = region->chorusSend * 0.001f;
		v->modReverbSend = region->reverbSend * 0.001f;
		v->hasDynamicMod = 0;
	}
	for (i = 0; i < region->modulatorNum; i++)
		tsf_voice_apply_one_mod(f, v, c, &region->modulators[i], dynamicOnly);

	if (f->compatFlags & TSF_COMPAT_GM2_SOUND_CONTROLLERS)
	{
		/* GM2 sound-controller defaults (SF2.04 / GM2): CC71->resonance,
		 * CC72->vol release, CC73->vol attack, CC74->cutoff, CC75->decay,
		 * all bipolar around 64. Evaluated virtually so they never occupy a
		 * modulator slot. */
		static const struct tsf_modulator gm2[] = {
			{ 0x0200 | 0x0080 | 71, 9, 96, 0, TSF_MOD_LINEAR },    /* CC71 -> initialFilterQ */
			{ 0x0200 | 0x0080 | 72, 38, 1200, 0, TSF_MOD_LINEAR }, /* CC72 -> releaseVolEnv */
			{ 0x0200 | 0x0080 | 73, 34, 1200, 0, TSF_MOD_LINEAR }, /* CC73 -> attackVolEnv */
			{ 0x0200 | 0x0080 | 74, 8, -2400, 0, TSF_MOD_LINEAR }, /* CC74 -> initialFilterFc */
			{ 0x0200 | 0x0080 | 75, 36, 1200, 0, TSF_MOD_LINEAR }, /* CC75 -> decayVolEnv */
		};
		for (i = 0; i < (int)(sizeof(gm2) / sizeof(gm2[0])); i++)
			tsf_voice_apply_one_mod(f, v, c, &gm2[i], dynamicOnly);
	}
}

static void tsf_voice_render(tsf* f, struct tsf_voice* v, float* outputBuffer, int numSamples)
{
	struct tsf_region* region = v->region;
	float* outL = outputBuffer;
	float* outR = (f->outputmode == TSF_STEREO_UNWEAVED ? outL + numSamples : TSF_NULL);

	// Cache some values, to give them at least some chance of ending up in registers.
	TSF_BOOL dynMod = (v->hasDynamicMod != 0);
	TSF_BOOL dynModFilter = ((v->hasDynamicMod & 1) != 0);
	TSF_BOOL dynModPitch = ((v->hasDynamicMod & 2) != 0);
	TSF_BOOL dynModGain = ((v->hasDynamicMod & 4) != 0);
	TSF_BOOL dynModPan = ((v->hasDynamicMod & 16) != 0);
	TSF_BOOL updateModEnv = (region->modEnvToPitch || region->modEnvToFilterFc);
	TSF_BOOL updateModLFO = (v->modlfo.delta && (region->modLfoToPitch || region->modLfoToFilterFc || region->modLfoToVolume || v->modModLfoToPitch || v->modModLfoToFilterFc || v->modModLfoToVolume || dynModPitch || dynModFilter || dynModGain));
	TSF_BOOL updateVibLFO = (v->viblfo.delta && (region->vibLfoToPitch || v->modVibLfoToPitch || dynModPitch));
	TSF_BOOL isLooping    = (v->loopStart < v->loopEnd);
	unsigned int tmpLoopStart = v->loopStart, tmpLoopEnd = v->loopEnd;
	double tmpSampleEndDbl = (double)region->end, tmpLoopEndDbl = (double)tmpLoopEnd + 1.0;
	double tmpSourceSamplePosition = v->sourceSamplePosition;
	struct tsf_voice_lowpass tmpLowpass = v->lowpass;

	TSF_BOOL dynamicLowpass = (region->modLfoToFilterFc || region->modEnvToFilterFc || dynModFilter);
	float tmpSampleRate = f->outSampleRate, tmpInitialFilterFc, tmpModLfoToFilterFc, tmpModEnvToFilterFc;

	TSF_BOOL dynamicPitchRatio = (region->modLfoToPitch || region->modEnvToPitch || region->vibLfoToPitch || dynModPitch);
	double pitchRatio;
	float tmpModLfoToPitch, tmpVibLfoToPitch, tmpModEnvToPitch;

	TSF_BOOL dynamicGain = (region->modLfoToVolume != 0 || dynModGain);
	float noteGain = 0, tmpModLfoToVolume;

	if (dynamicLowpass) tmpInitialFilterFc = (float)region->initialFilterFc, tmpModLfoToFilterFc = (float)region->modLfoToFilterFc, tmpModEnvToFilterFc = (float)region->modEnvToFilterFc;
	else tmpInitialFilterFc = 0, tmpModLfoToFilterFc = 0, tmpModEnvToFilterFc = 0;

	if (dynamicPitchRatio) pitchRatio = 0, tmpModLfoToPitch = (float)region->modLfoToPitch, tmpVibLfoToPitch = (float)region->vibLfoToPitch, tmpModEnvToPitch = (float)region->modEnvToPitch;
	else pitchRatio = tsf_timecents2Secsd(v->pitchInputTimecents) * v->pitchOutputFactor, tmpModLfoToPitch = 0, tmpVibLfoToPitch = 0, tmpModEnvToPitch = 0;

	if (dynamicGain) tmpModLfoToVolume = (float)region->modLfoToVolume * 0.1f;
	else noteGain = tsf_decibelsToGain(v->noteGainDB), tmpModLfoToVolume = 0;

	while (numSamples)
	{
		float gainMono, gainLeft, gainRight;
		int blockSamples = (numSamples > TSF_RENDER_EFFECTSAMPLEBLOCK ? TSF_RENDER_EFFECTSAMPLEBLOCK : numSamples);
		numSamples -= blockSamples;

		if (dynMod) tsf_voice_apply_modulators(f, v, 1);

		// Portamento ramp: decay the pitch offset to zero over the glide time
		// (armed at note-on from CC65 / CC84 / the deprecated glissando entry).
		if (v->glideRemaining)
		{
			v->glideCents += v->glideRate * (float)blockSamples;
			v->glideRemaining -= blockSamples;
			if (v->glideRemaining <= 0) { v->glideRemaining = 0; v->glideCents = 0.0f; }
		}

		if (dynamicLowpass)
		{
			float fres = tmpInitialFilterFc + v->modFilterFc + v->modFilterFcDyn + v->modlfo.level * (tmpModLfoToFilterFc + v->modModLfoToFilterFc + v->modModLfoToFilterFcDyn) + v->modenv.level * tmpModEnvToFilterFc;
			float lowpassFc = (fres <= 13500 ? tsf_cents2Hertz(fres) / tmpSampleRate : 1.0f);
			{
				TSF_BOOL wasActive = tmpLowpass.active;
				tmpLowpass.active = (lowpassFc < 0.499f);
				if (tmpLowpass.active) tsf_voice_lowpass_setup(&tmpLowpass, lowpassFc);
				else if (wasActive) { tmpLowpass.rampRemaining = 0; tmpLowpass.rampTotal = 0; }
			}
		}

		if (dynamicPitchRatio)
			pitchRatio = tsf_timecents2Secsd(v->pitchInputTimecents + v->glideCents + v->modPitchCentsDyn + (v->modlfo.level * (tmpModLfoToPitch + v->modModLfoToPitch + v->modModLfoToPitchDyn) + v->viblfo.level * (tmpVibLfoToPitch + v->modVibLfoToPitch + v->modVibLfoToPitchDyn) + v->modenv.level * tmpModEnvToPitch)) * v->pitchOutputFactor;

		if (dynamicGain)
			noteGain = tsf_decibelsToGain(v->noteGainDB + v->modAttenuationDB + v->modAttenuationDBDyn + (v->modlfo.level * (tmpModLfoToVolume + v->modModLfoToVolume + v->modModLfoToVolumeDyn)));

		gainMono = noteGain * v->ampenv.level;

		// Update EG.
		tsf_voice_envelope_process(&v->ampenv, blockSamples, tmpSampleRate);
		if (updateModEnv) tsf_voice_envelope_process(&v->modenv, blockSamples, tmpSampleRate);

		// Update LFOs.
		if (updateModLFO) tsf_voice_lfo_process(&v->modlfo, blockSamples, tmpSampleRate);
		if (updateVibLFO) tsf_voice_lfo_process(&v->viblfo, blockSamples, tmpSampleRate);

		if (dynModPan) /* SF2.04 dest 17: a dynamic pan modulator re-applies the stereo factors */
		{
			float newpan = region->pan + v->modPan + v->modPanDyn;
			if      (newpan <= -0.5f) { v->panFactorLeft = 1.0f; v->panFactorRight = 0.0f; }
			else if (newpan >=  0.5f) { v->panFactorLeft = 0.0f; v->panFactorRight = 1.0f; }
			else { v->panFactorLeft = TSF_SQRTF(0.5f - newpan); v->panFactorRight = TSF_SQRTF(0.5f + newpan); }
		}

		/* E15: effect-bus pointer and bound hoisted out of the per-sample loop.
		 * Nothing in the loop can reallocate the stage, and the three writes
		 * keep their exact order and operands, so the mix is unchanged. */
		{
		struct tsf_effects* fx = f->effects;
		int fxBusSize = (fx ? fx->busSize : 0);
		float* fxChorus = (fx ? fx->chorusBus : TSF_NULL);
		float* fxReverbL = (fx ? fx->reverbBusL : TSF_NULL);
		float* fxReverbR = (fx ? fx->reverbBusR : TSF_NULL);
		int fxIdx = (f->outputmode == TSF_STEREO_INTERLEAVED ? (int)(outL - outputBuffer) / 2 : (int)(outL - outputBuffer));

		switch (f->outputmode)
		{
			case TSF_STEREO_INTERLEAVED:
				gainLeft = gainMono * v->panFactorLeft, gainRight = gainMono * v->panFactorRight;
				while (blockSamples-- && tmpSourceSamplePosition < tmpSampleEndDbl)
				{
										// High-quality Catmull-Rom interpolation (default) or linear fallback.
					float val;
					#if TSF_HIGH_QUALITY_INTERPOLATION
					val = tsf_voice_interpolate(f, tmpSourceSamplePosition, region->offset, region->end, tmpLoopStart, tmpLoopEnd, isLooping);
					#else
					{
						unsigned int pos = (unsigned int)tmpSourceSamplePosition;
						unsigned int nextPos = (pos >= tmpLoopEnd && isLooping ? tmpLoopStart : pos + 1);
						float alpha = (float)(tmpSourceSamplePosition - (double)pos);
						val = tsf_sample_read(f, pos) * (1.0f - alpha) + tsf_sample_read(f, nextPos) * alpha;
					}
					#endif

					// Low-pass filter.
					if (tmpLowpass.active) { tsf_voice_lowpass_ramp(&tmpLowpass); val = tsf_voice_lowpass_process(&tmpLowpass, val); }

					if (fxIdx < fxBusSize)
					{
						fxChorus[fxIdx] += val * gainMono * v->modChorusSend;
						fxReverbL[fxIdx] += val * gainLeft * v->modReverbSend;
						fxReverbR[fxIdx] += val * gainRight * v->modReverbSend;
					}
					fxIdx++;
					/* Pin FMA contraction: the adjacent effect-bus stores change
					 * codegen scheduling, and the mul+add fallback drifts 1 ulp
					 * vs the pre-E10 baselines (which GCC -O2 contracted). The
					 * explicit fmaf is the same operation on every toolchain, so
					 * the effects-off render stays bit-identical to the state
					 * before this branch added the bus writes. */
					*outL = fmaf(val, gainLeft, *outL); outL++;
					*outL = fmaf(val, gainRight, *outL); outL++;

					// Next sample.
					tmpSourceSamplePosition += pitchRatio;
					if (tmpSourceSamplePosition >= tmpLoopEndDbl && isLooping) tmpSourceSamplePosition -= (tmpLoopEnd - tmpLoopStart + 1.0);
				}
				break;

			case TSF_STEREO_UNWEAVED:
				gainLeft = gainMono * v->panFactorLeft, gainRight = gainMono * v->panFactorRight;
				while (blockSamples-- && tmpSourceSamplePosition < tmpSampleEndDbl)
				{
										// High-quality Catmull-Rom interpolation (default) or linear fallback.
					float val;
					#if TSF_HIGH_QUALITY_INTERPOLATION
					val = tsf_voice_interpolate(f, tmpSourceSamplePosition, region->offset, region->end, tmpLoopStart, tmpLoopEnd, isLooping);
					#else
					{
						unsigned int pos = (unsigned int)tmpSourceSamplePosition;
						unsigned int nextPos = (pos >= tmpLoopEnd && isLooping ? tmpLoopStart : pos + 1);
						float alpha = (float)(tmpSourceSamplePosition - (double)pos);
						val = tsf_sample_read(f, pos) * (1.0f - alpha) + tsf_sample_read(f, nextPos) * alpha;
					}
					#endif

					// Low-pass filter.
					if (tmpLowpass.active) { tsf_voice_lowpass_ramp(&tmpLowpass); val = tsf_voice_lowpass_process(&tmpLowpass, val); }

					if (fxIdx < fxBusSize)
					{
						fxChorus[fxIdx] += val * gainMono * v->modChorusSend;
						fxReverbL[fxIdx] += val * gainLeft * v->modReverbSend;
						fxReverbR[fxIdx] += val * gainRight * v->modReverbSend;
					}
					fxIdx++;
					*outL++ += val * gainLeft;
					*outR++ += val * gainRight;

					// Next sample.
					tmpSourceSamplePosition += pitchRatio;
					if (tmpSourceSamplePosition >= tmpLoopEndDbl && isLooping) tmpSourceSamplePosition -= (tmpLoopEnd - tmpLoopStart + 1.0);
				}
				break;

			case TSF_MONO:
				while (blockSamples-- && tmpSourceSamplePosition < tmpSampleEndDbl)
				{
										// High-quality Catmull-Rom interpolation (default) or linear fallback.
					float val;
					#if TSF_HIGH_QUALITY_INTERPOLATION
					val = tsf_voice_interpolate(f, tmpSourceSamplePosition, region->offset, region->end, tmpLoopStart, tmpLoopEnd, isLooping);
					#else
					{
						unsigned int pos = (unsigned int)tmpSourceSamplePosition;
						unsigned int nextPos = (pos >= tmpLoopEnd && isLooping ? tmpLoopStart : pos + 1);
						float alpha = (float)(tmpSourceSamplePosition - (double)pos);
						val = tsf_sample_read(f, pos) * (1.0f - alpha) + tsf_sample_read(f, nextPos) * alpha;
					}
					#endif

					// Low-pass filter.
					if (tmpLowpass.active) { tsf_voice_lowpass_ramp(&tmpLowpass); val = tsf_voice_lowpass_process(&tmpLowpass, val); }

					if (fxIdx < fxBusSize)
					{
						fxChorus[fxIdx] += val * gainMono * v->modChorusSend;
						fxReverbL[fxIdx] += val * gainMono * 0.5f * v->modReverbSend;
						fxReverbR[fxIdx] += val * gainMono * 0.5f * v->modReverbSend;
					}
					fxIdx++;
					*outL++ += val * gainMono;

					// Next sample.
					tmpSourceSamplePosition += pitchRatio;
					if (tmpSourceSamplePosition >= tmpLoopEndDbl && isLooping) tmpSourceSamplePosition -= (tmpLoopEnd - tmpLoopStart + 1.0);
				}
				break;
		}
		}

		if (tmpSourceSamplePosition >= tmpSampleEndDbl || v->ampenv.segment == TSF_SEGMENT_DONE)
		{
			tsf_voice_kill(v);
			return;
		}
	}

	v->sourceSamplePosition = tmpSourceSamplePosition;
	if (tmpLowpass.active || dynamicLowpass) v->lowpass = tmpLowpass;
}

/* Internal fast path: caller must validate that every sample header is PCM. */
static tsf* tsf_load_internal_ex(struct tsf_stream* stream, int validated_pcm, const struct tsf_lazy_source* lazySrc)
{
	tsf* res = TSF_NULL;
	struct tsf_riffchunk chunkHead;
	struct tsf_riffchunk chunkList;
	struct tsf_hydra hydra;
	void* rawBuffer = TSF_NULL;
	float* floatBuffer = TSF_NULL;
	tsf_s16* shortBuffer = TSF_NULL;
	tsf_u32 smplCount = 0;
	int lazyMode = lazySrc && lazySrc->base;

	if (!tsf_riffchunk_read(TSF_NULL, &chunkHead, stream) || !TSF_FourCCEquals(chunkHead.id, "sfbk"))
	{
		//if (e) *e = TSF_INVALID_NOSF2HEADER;
		return res;
	}

	// Read hydra and locate sample data.
	TSF_MEMSET(&hydra, 0, sizeof(hydra));
	while (tsf_riffchunk_read(&chunkHead, &chunkList, stream))
	{
		struct tsf_riffchunk chunk;
		if (TSF_FourCCEquals(chunkList.id, "pdta"))
		{
			while (tsf_riffchunk_read(&chunkList, &chunk, stream))
			{
				#define HandleChunk(chunkName) (TSF_FourCCEquals(chunk.id, #chunkName) && !(chunk.size % chunkName##SizeInFile)) \
					{ \
						int num = (int)(chunk.size / chunkName##SizeInFile), i; \
						TSF_FREE(hydra.chunkName##s); hydra.chunkName##s = TSF_NULL; hydra.chunkName##Num = 0; /* a repeated chunk replaces the earlier one */ \
						if (num > 0) \
						{ \
							num = TSF_ALLOC_GUARD(num, sizeof(struct tsf_hydra_##chunkName)); \
							if (!num) goto out_of_memory; \
							hydra.chunkName##s = (struct tsf_hydra_##chunkName*)TSF_MALLOC(num * sizeof(struct tsf_hydra_##chunkName)); \
							if (!hydra.chunkName##s) goto out_of_memory; \
							for (i = 0; i < num; ++i) if (!tsf_hydra_read_##chunkName(&hydra.chunkName##s[i], stream)) goto out_of_memory; \
							hydra.chunkName##Num = num; \
						} \
					}
				enum
				{
					phdrSizeInFile = 38, pbagSizeInFile =  4, pmodSizeInFile = 10,
					pgenSizeInFile =  4, instSizeInFile = 22, ibagSizeInFile =  4,
					imodSizeInFile = 10, igenSizeInFile =  4, shdrSizeInFile = 46
				};
				if      HandleChunk(phdr) else if HandleChunk(pbag) else if HandleChunk(pmod)
				else if HandleChunk(pgen) else if HandleChunk(inst) else if HandleChunk(ibag)
				else if HandleChunk(imod) else if HandleChunk(igen) else if HandleChunk(shdr)
				else stream->skip(stream->data, chunk.size);
				#undef HandleChunk
			}
		}
		else if (TSF_FourCCEquals(chunkList.id, "sdta"))
		{
			while (tsf_riffchunk_read(&chunkList, &chunk, stream))
			{
				if ((TSF_FourCCEquals(chunk.id, "smpl")
						#ifdef STB_VORBIS_INCLUDE_STB_VORBIS_H
						|| TSF_FourCCEquals(chunk.id, "smpo")
						#endif
					) && !rawBuffer && !floatBuffer && !shortBuffer)
				{
					if (lazyMode && TSF_FourCCEquals(chunk.id, "smpl"))
					{
						/* Lazy: the sample bytes stay in the caller-owned source. */
						stream->skip(stream->data, chunk.size);
					}
					else if (chunk.size >= sizeof(short))
					{
						if (validated_pcm && TSF_FourCCEquals(chunk.id, "smpl"))
						{
							if (!tsf_load_pcm_samples(&shortBuffer, &smplCount, &chunk, stream)) goto out_of_memory;
						}
						else if (!tsf_load_samples(&rawBuffer, &floatBuffer, &shortBuffer, &smplCount, &chunk, stream)) goto out_of_memory;
					}
					else stream->skip(stream->data, chunk.size);
				}
				else stream->skip(stream->data, chunk.size);
			}
		}
		else stream->skip(stream->data, chunkList.size);
	}
	/* Lazy mode only stands if no sample data was decoded from the stream. */
	lazyMode = lazyMode && !rawBuffer && !floatBuffer && !shortBuffer;
	if (!hydra.phdrs || !hydra.pbags || !hydra.pmods || !hydra.pgens || !hydra.insts || !hydra.ibags || !hydra.imods || !hydra.igens || !hydra.shdrs)
	{
		//if (e) *e = TSF_INVALID_INCOMPLETE;
	}
	else if (!rawBuffer && !floatBuffer && !shortBuffer && !lazyMode)
	{
		//if (e) *e = TSF_INVALID_NOSAMPLEDATA;
	}
	else if (!tsf_hydra_sanitize(&hydra))
	{
		//if (e) *e = TSF_INVALID_INCOMPLETE;
	}
	else
	{
		#ifdef STB_VORBIS_INCLUDE_STB_VORBIS_H
		if (!lazyMode && !floatBuffer && !shortBuffer && !tsf_decode_sf3_samples(rawBuffer, &floatBuffer, &smplCount, &hydra)) goto out_of_memory;
		#endif
		/* Reject compressed bytes on the PCM path, even without Vorbis or
		 * when a caller incorrectly requests the validated fast path. The
		 * lazy path is PCM16-only: its bytes are read as raw PCM, so
		 * compressed samples must be rejected before they are attached. */
		{
			int i;
			for (i = 0; i < hydra.shdrNum; i++)
				if ((shortBuffer || lazyMode) && (hydra.shdrs[i].sampleType & 0x30)) goto out_of_memory;
		}
		{
			/* Lazy frame count comes from the source size, not a decode. */
			tsf_u32 sampleCount = lazyMode ? (tsf_u32)((lazySrc->size & ~(size_t)1u) / 2u) : smplCount;
			res = (tsf*)TSF_MALLOC(sizeof(tsf));
			if (res) TSF_MEMSET(res, 0, sizeof(tsf));
			if (!res || !tsf_load_presets(res, &hydra, sampleCount)) goto out_of_memory;
			res->outSampleRate = 44100.0f;
			res->bankMode = TSF_BANK_GS; res->bankModeLocked = 0;
			res->fileMasterVolume = 1.0f; /* every other E6 file layer defaults to 0 via the memset */
			res->compatFlags = 0;         /* E8: SF2/FluidSynth level curves by default */
			res->limiterEnabled = 0;      /* E13: the output limiter is off by default */
			res->limiterGain = 1.0f;
			tsf_overflow_weights_default(&res->overflowWeights); /* E9: FluidSynth synth.overflow.* defaults */
			res->sampleClock = 0;
			res->fontSamples = floatBuffer;
			res->fontSamples16 = shortBuffer;
			res->sampleTotal = sampleCount;
			shortBuffer = TSF_NULL; // ownership transferred
			floatBuffer = TSF_NULL; // don't free below
			if (lazyMode)
			{
				/* fontSamples16 now points at caller-owned bytes: tsf_close
				 * must not free it (it checks f->lazy). */
				res->lazyFlags = TSF_LOAD_LAZY_SAMPLES;
				res->fontSamples16 = (tsf_s16*)lazySrc->base;
				res->lazy = (struct tsf_lazy_context*)TSF_MALLOC(sizeof(struct tsf_lazy_context));
				if (!res->lazy) goto out_of_memory;
				res->lazy->smplBase = lazySrc->base;
				res->lazy->smplSize = lazySrc->size & ~(size_t)1u;
				res->lazy->cacheLimit = 0;
				res->lazy->ownedMap = lazySrc->ownedMap;
				res->lazy->ownedMapSize = lazySrc->ownedMapSize;
			}
		}
	}
	if (0)
	{
		out_of_memory:
		TSF_FREE(res);
		res = TSF_NULL;
		//if (e) *e = TSF_OUT_OF_MEMORY;
	}
	TSF_FREE(hydra.phdrs); TSF_FREE(hydra.pbags); TSF_FREE(hydra.pmods);
	TSF_FREE(hydra.pgens); TSF_FREE(hydra.insts); TSF_FREE(hydra.ibags);
	TSF_FREE(hydra.imods); TSF_FREE(hydra.igens); TSF_FREE(hydra.shdrs);
	TSF_FREE(rawBuffer);   TSF_FREE(floatBuffer);   TSF_FREE(shortBuffer);
	return res;
}

TSFDEF tsf* tsf_load_internal(struct tsf_stream* stream, int validated_pcm)
{
	return tsf_load_internal_ex(stream, validated_pcm, TSF_NULL);
}

TSFDEF tsf* tsf_load(struct tsf_stream* stream)
{
	return tsf_load_internal(stream, 0);
}

TSFDEF tsf* tsf_copy(tsf* f)
{
	tsf* res;
	if (!f) return TSF_NULL;
	if (!f->refCount)
	{
		f->refCount = (int*)TSF_MALLOC(sizeof(int));
		if (!f->refCount) return TSF_NULL;
		*f->refCount = 1;
	}
	res = (tsf*)TSF_MALLOC(sizeof(tsf));
	if (!res) return TSF_NULL;
	TSF_MEMCPY(res, f, sizeof(tsf));
	res->voices = TSF_NULL;
	res->voiceNum = 0;
	res->maxVoiceNum = 0; // the copy has no pre-allocated voices (call tsf_set_max_voices again if wanted)
	res->channels = TSF_NULL;
	res->effects = TSF_NULL; /* the effect buffers belong to the original instance */
	(*res->refCount)++;
	return res;
}



/* ==================== Lazy Sample Loading ==================== */

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#endif

/* Locate the smpl chunk data inside a RIFF/SF2 image. On success, returns 1
 * and writes the byte offset of the first sample byte to *out_offset and the
 * smpl chunk byte size to *out_size. */
TSFDEF int tsf_find_smpl(const void* buffer, size_t total, size_t* out_offset, size_t* out_size)
{
	struct tsf_stream_memory mem;
	struct tsf_stream stream;
	struct tsf_riffchunk head, list, chunk;
	if (!buffer || total < 12u) return 0;
	mem.buffer = (const char*)buffer;
	mem.total = (unsigned int)total;
	mem.pos = 0;
	stream.data = &mem;
	stream.read = tsf_stream_memory_read;
	stream.skip = tsf_stream_memory_skip;
	if (!tsf_riffchunk_read(TSF_NULL, &head, &stream) || !TSF_FourCCEquals(head.id, "sfbk")) return 0;
	while (tsf_riffchunk_read(&head, &list, &stream))
	{
		if (TSF_FourCCEquals(list.id, "sdta"))
		{
			while (tsf_riffchunk_read(&list, &chunk, &stream))
			{
				if (TSF_FourCCEquals(chunk.id, "smpl"))
				{
					if (out_offset) *out_offset = (size_t)mem.pos;
					if (out_size) *out_size = chunk.size;
					return 1;
				}
				stream.skip(stream.data, chunk.size);
			}
		}
		else stream.skip(stream.data, list.size);
	}
	return 0;
}

/* Load SoundFont metadata only; sample bytes are read on demand from the
 * caller-owned source (an mmap'd file region or the buffer itself). Returns
 * NULL when the image is not a plain PCM16 bank or memory runs out, so
 * callers can fall back to the eager path. The source bytes must outlive the
 * returned tsf*. */
TSFDEF tsf* tsf_load_lazy_mapped(struct tsf_stream* stream, int validated_pcm, const void* smpl_base, size_t smpl_size)
{
	struct tsf_lazy_source source;
	if (!stream || !smpl_base || smpl_size < 4u) return TSF_NULL;
	source.base = (const tsf_u8*)smpl_base;
	source.size = smpl_size;
	source.ownedMap = TSF_NULL;
	source.ownedMapSize = 0;
	return tsf_load_internal_ex(stream, validated_pcm, &source);
}

#ifndef TSF_NO_STDIO
/* Load from a file path through an mmap the returned tsf owns: samples are
 * read on demand from the mapping and tsf_close unmaps it. */
TSFDEF tsf* tsf_load_filename_lazy(const char* filename, unsigned int flags)
{
#if defined(_WIN32) || defined(__EMSCRIPTEN__)
	(void)filename; (void)flags;
	return TSF_NULL; /* file-backed lazy loading needs mmap */
#else
	int fd;
	struct stat info;
	void* mapped;
	size_t total, offset = 0, smplSize = 0;
	struct tsf_stream_memory mem;
	struct tsf_stream stream;
	struct tsf_lazy_source source;
	tsf* res;
	(void)flags;
	if (!filename) return TSF_NULL;
	fd = open(filename, O_RDONLY);
	if (fd < 0) return TSF_NULL;
	if (fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_size < 12) { close(fd); return TSF_NULL; }
	total = (size_t)info.st_size;
	if (total > 0xFFFFFFFFu) { close(fd); return TSF_NULL; } /* memory stream is 32-bit */
	mapped = mmap(TSF_NULL, total, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (mapped == MAP_FAILED) return TSF_NULL;
	if (!tsf_find_smpl(mapped, total, &offset, &smplSize) || smplSize < 4u)
	{
		munmap(mapped, total);
		return TSF_NULL;
	}
	mem.buffer = (const char*)mapped;
	mem.total = (unsigned int)total;
	mem.pos = 0;
	stream.data = &mem;
	stream.read = tsf_stream_memory_read;
	stream.skip = tsf_stream_memory_skip;
	source.base = (const tsf_u8*)mapped + offset;
	source.size = smplSize;
	source.ownedMap = mapped;
	source.ownedMapSize = total;
	res = tsf_load_internal_ex(&stream, 1, &source);
	if (!res) munmap(mapped, total);
	return res;
#endif
}
#endif

/* Load from a memory buffer: metadata is parsed from the buffer and the
 * sample bytes are read on demand from it. The buffer must outlive the tsf*. */
TSFDEF tsf* tsf_load_memory_lazy(const void* buffer, int size, unsigned int flags)
{
	struct tsf_stream_memory mem;
	struct tsf_stream stream;
	struct tsf_lazy_source source;
	size_t offset = 0, smplSize = 0;
	if (!buffer || size <= 0 || (size_t)size > 0xFFFFFFFFu) return TSF_NULL;
	if (!tsf_find_smpl(buffer, (size_t)size, &offset, &smplSize) || smplSize < 4u) return TSF_NULL;
	mem.buffer = (const char*)buffer;
	mem.total = (unsigned int)size;
	mem.pos = 0;
	stream.data = &mem;
	stream.read = tsf_stream_memory_read;
	stream.skip = tsf_stream_memory_skip;
	source.base = (const tsf_u8*)buffer + offset;
	source.size = smplSize;
	source.ownedMap = TSF_NULL;
	source.ownedMapSize = 0;
	(void)flags;
	return tsf_load_internal_ex(&stream, 1, &source);
}

/* Touch one byte per 4 KiB page: the first read faults the page in (file
 * mappings) and is a no-op on already-resident memory. Read-only, so it is
 * safe to run while the renderer reads the same bytes. */
static void tsf_lazy_warm(const tsf_u8* base, size_t span)
{
	const tsf_u8* page = base;
	const tsf_u8* end = base + (span & ~(size_t)0xFFFu);
	tsf_u8 acc = 0;
	for (; page < end; page += 4096u) acc = (tsf_u8)(acc + *page);
	(void)acc;
}

/* Set the advisory prefetch budget (bytes; 0 = unlimited). It bounds
 * tsf_prefetch_preset work, not a decode cache: lazy banks keep their sample
 * bytes in caller-owned storage and the OS decides which pages stay resident. */
TSFDEF void tsf_set_lazy_cache_limit(tsf* f, size_t max_bytes)
{
	if (f && f->lazy) f->lazy->cacheLimit = max_bytes;
}

/* Warm the sample pages the given preset will read. Region bounds are in the
 * same position domain the renderer taps, so this touches exactly the bytes
 * later reads hit (clamped to the source size). */
TSFDEF void tsf_prefetch_preset(tsf* f, int preset_index)
{
	const struct tsf_preset* preset;
	const struct tsf_lazy_context* lazy;
	size_t budget;
	int r;
	if (!f || !f->lazy || !f->lazy->smplBase || preset_index < 0 || preset_index >= f->presetNum) return;
	lazy = f->lazy;
	preset = &f->presets[preset_index];
	budget = lazy->cacheLimit;
	for (r = 0; r < preset->regionNum; r++)
	{
		const struct tsf_region* region = &preset->regions[r];
		size_t start = (size_t)region->offset * 2u;
		size_t end = (size_t)region->end * 2u;
		size_t span;
		if (start >= lazy->smplSize) continue;
		if (end > lazy->smplSize) end = lazy->smplSize;
		if (end <= start) continue;
		span = end - start;
		if (budget && span > budget) span = budget;
		tsf_lazy_warm(lazy->smplBase + start, span);
		if (budget)
		{
			budget -= span;
			if (!budget) return;
		}
	}
}

/* E14: count the bytes flowing through the caller's stream so the probe can
 * report absolute offsets without the caller tracking position. */
struct tsf_probe_ctx
{
	struct tsf_stream* original;
	unsigned long long pos;
};
static int tsf_probe_read(void* data, void* ptr, unsigned int size)
{
	struct tsf_probe_ctx* ctx = (struct tsf_probe_ctx*)data;
	int res = ctx->original->read(ctx->original->data, ptr, size);
	if (res > 0) ctx->pos += (unsigned long long)res;
	return res;
}
static int tsf_probe_skip(void* data, unsigned int count)
{
	struct tsf_probe_ctx* ctx = (struct tsf_probe_ctx*)data;
	int res = ctx->original->skip(ctx->original->data, count);
	if (res) ctx->pos += count;
	return res;
}

TSFDEF int tsf_probe_smpl_chunk(struct tsf_stream* stream, unsigned long long* offset, unsigned int* bytes)
{
	struct tsf_probe_ctx ctx;
	struct tsf_stream probe;
	struct tsf_riffchunk head, list, chunk;
	if (!stream) return 0;
	ctx.original = stream;
	ctx.pos = 0;
	probe.data = &ctx;
	probe.read = tsf_probe_read;
	probe.skip = tsf_probe_skip;
	/* Same walker and form constraint as tsf_find_smpl: the zero-copy path
	 * is defined for plain 'sfbk' PCM16 banks (SF3 / 'hydr' images return 0
	 * and the caller keeps the decode path). */
	if (!tsf_riffchunk_read(TSF_NULL, &head, &probe) || !TSF_FourCCEquals(head.id, "sfbk")) return 0;
	while (tsf_riffchunk_read(&head, &list, &probe))
	{
		if (TSF_FourCCEquals(list.id, "sdta"))
		{
			while (tsf_riffchunk_read(&list, &chunk, &probe))
			{
				if (TSF_FourCCEquals(chunk.id, "smpl"))
				{
					/* ctx.pos is just past the smpl header: the data start. */
					if (offset) *offset = ctx.pos;
					if (bytes) *bytes = chunk.size;
					return 1;
				}
				probe.skip(probe.data, chunk.size);
			}
		}
		else probe.skip(probe.data, list.size);
	}
	return 0;
}

TSFDEF tsf* tsf_load_with_external_pcm16(struct tsf_stream* stream, const short* samples, unsigned int frames)
{
	struct tsf_lazy_source source;
	if (!stream || !samples || frames < 2u) return TSF_NULL;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __BIG_ENDIAN__
	return TSF_NULL; /* SF2 samples are little-endian PCM16 */
#endif
	/* The existing lazy-source machinery already owns exactly the required
	 * semantics: fontSamples16 points at the caller's bytes, no decode
	 * buffer is allocated, and ownedMap = NULL tells tsf_close to unmap /
	 * free nothing. */
	source.base = (const tsf_u8*)samples;
	source.size = (size_t)frames * sizeof(tsf_s16);
	source.ownedMap = TSF_NULL;
	source.ownedMapSize = 0;
	return tsf_load_internal_ex(stream, 1, &source); /* 1 = caller vouched for PCM16 */
}

TSFDEF int tsf_preset_sample_ranges(const tsf* f, int preset_index, int key_lo, int key_hi,
                                    void (*cb)(void* user, unsigned int start, unsigned int end), void* user)
{
	const struct tsf_preset* preset;
	unsigned int total;
	int r;
	if (!f || !cb || preset_index < 0 || preset_index >= f->presetNum) return 0;
	if (key_lo < 0) key_lo = 0;
	if (key_hi > 127) key_hi = 127;
	if (key_lo > key_hi) return 1; /* valid preset, empty window: nothing to page in */
	preset = &f->presets[preset_index];
	total = f->sampleTotal;
	for (r = 0; r < preset->regionNum; r++)
	{
		const struct tsf_region* region = &preset->regions[r];
		unsigned int start = region->offset, end = region->end;
		if (region->lokey > key_hi || region->hikey < key_lo) continue;
		if (start >= total || end <= start) continue;
		if (end > total) end = total;
		cb(user, start, end);
	}
	return 1;
}

/* Free the memory related to this tsf instance. Lazily loaded banks point
 * fontSamples16 at caller-owned bytes, which are never freed here; a mapping
 * the tsf created itself (tsf_load_filename_lazy) is unmapped by its owner. */
TSFDEF void tsf_close(tsf* f)
{
	if (!f) return;
	if (!f->refCount || !--(*f->refCount))
	{
		struct tsf_preset *preset = f->presets, *presetEnd = preset + f->presetNum;
		for (; preset != presetEnd; preset++) TSF_FREE(preset->regions);
		TSF_FREE(f->presets);
		if (!f->lazy)
		{
			TSF_FREE(f->fontSamples);
			TSF_FREE(f->fontSamples16);
		}
		else
		{
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
			if (f->lazy->ownedMap) munmap(f->lazy->ownedMap, f->lazy->ownedMapSize);
#endif
			TSF_FREE(f->lazy);
		}
		TSF_FREE(f->refCount);
	}
	TSF_FREE(f->channels);
	TSF_FREE(f->voices);
	tsf_effects_free(f->effects);
	TSF_FREE(f);
}



TSFDEF void tsf_reset(tsf* f)
{
	struct tsf_voice *v = f->voices, *vEnd = f->voices ? f->voices + f->voiceNum : TSF_NULL;
	for (; v != vEnd; v++)
		if (v->playingPreset != -1 && (v->ampenv.segment < TSF_SEGMENT_RELEASE || v->ampenv.parameters.release))
			tsf_voice_endquick(f, v);
	if (f->channels) { TSF_FREE(f->channels); f->channels = TSF_NULL; }
}

TSFDEF void tsf_reset_channels(tsf* f)
{
	int i, j, preset_index;
	if (!f || !f->channels) return;
	for (i = 0; i < f->channels->channelNum; i++)
	{
		struct tsf_channel* c = &f->channels->channels[i];
		/* All channels already exist here, so the setters below never grow
		 * the channel array and c stays valid across the calls. */
		c->bank = 0;
		/* E6: the channel file registers (GS bank select, part key shift) are
		 * synth state, not app state: every system reset clears them. The E4
		 * userGain is app state and is left alone. */
		c->bankMSB = c->bankLSB = 0;
		c->filePartTranspose = 0;
		preset_index = tsf_get_presetindex(f, 0, 0);
		if (preset_index == -1) preset_index = tsf_get_presetindex(f, 128, 0);
		if (preset_index != -1) c->presetIndex = (unsigned short)preset_index;
		/* CC7 = 100, CC10 = 64, CC11 = 127, applied through the setters so
		 * sounding voices follow the new state. */
		c->midiVolume = (100 << 7);
		c->midiPan = (64 << 7);
		c->midiExpression = 16383;
		tsf_channel_apply_gaindb(f, i, tsf_channel_gaindb_from_cc(f, c->midiVolume, c->midiExpression));
		tsf_channel_set_pan(f, i, c->midiPan / 16383.0f);
		/* CC91 = 0, CC93 = 0 (FluidSynth power-on sends are 0) */
		tsf_channel_set_reverb(f, i, 0.0f);
		tsf_channel_set_chorus(f, i, 0.0f);
		/* pitch-bend range 2, tuning 0, pitch bend centre */
		tsf_channel_set_pitchrange(f, i, 2.0f);
		tsf_channel_set_tuning(f, i, 0);
		tsf_channel_set_pitchwheel(f, i, 8192);
		/* pedals off: call the setters (not a plain flag write) so
		 * pedal-held notes are released */
		tsf_channel_set_sustain(f, i, 0);
		tsf_channel_set_sostenuto(f, i, 0);
		c->portamentoTimeMs = 0; c->portamentoTime14 = 0; c->portamentoOn = 0; c->cc84Pending = 0; c->cc84Key = 0;
		c->fromKey = -1;
		c->midiRPN = 0xFFFF; c->nrpnMsb = c->nrpnLsb = 0; c->nrpnActive = 0; c->midiData = 0;
		memset(&c->toneMod, 0, sizeof(c->toneMod));
		c->toneMod.attackScale = c->toneMod.decayScale = c->toneMod.releaseScale = 1.0f;
		memset(c->drumNrpn, 0, sizeof(c->drumNrpn));
		/* every other CC to its power-on value; per-key poly pressure to 0 */
		for (j = 0; j < 128; j++) { c->cc[j] = 0; c->keyPressure[j] = 0; }
		c->cc[7] = 100; c->cc[10] = 64; c->cc[11] = 127;
		c->chanPressure = 0;
		/* drum flag: channel 10 (index 9) only */
		c->drumFlag = (i == 9);
	}
}

TSFDEF int tsf_get_presetindex(const tsf* f, int bank, int preset_number)
{
	const struct tsf_preset *presets;
	int i, iMax;
	for (presets = f->presets, i = 0, iMax = f->presetNum; i < iMax; i++)
		if (presets[i].preset == preset_number && presets[i].bank == bank)
			return i;
	return -1;
}

TSFDEF int tsf_get_presetcount(const tsf* f)
{
	return f->presetNum;
}

TSFDEF const char* tsf_get_presetname(const tsf* f, int preset)
{
	return (preset < 0 || preset >= f->presetNum ? TSF_NULL : f->presets[preset].presetName);
}

TSFDEF const char* tsf_bank_get_presetname(const tsf* f, int bank, int preset_number)
{
	return tsf_get_presetname(f, tsf_get_presetindex(f, bank, preset_number));
}

TSFDEF void tsf_set_output(tsf* f, enum TSFOutputMode outputmode, int samplerate, float global_gain_db)
{
	f->outputmode = outputmode;
	f->outSampleRate = (float)(samplerate >= 1 ? samplerate : 44100.0f);
	f->globalGainDB = global_gain_db;
}

TSFDEF void tsf_set_volume(tsf* f, float global_volume)
{
	f->globalGainDB = (global_volume == 1.0f ? 0 : -tsf_gainToDecibels(1.0f / global_volume));
}

TSFDEF int tsf_set_max_voices(tsf* f, int max_voices)
{
	int i = f->voiceNum;
	int newVoiceNum = (f->voiceNum > max_voices ? f->voiceNum : max_voices);
	struct tsf_voice *newVoices = (struct tsf_voice*)TSF_REALLOC(f->voices, newVoiceNum * sizeof(struct tsf_voice));
	if (!newVoices) return 0;
	f->voices = newVoices;
	f->voiceNum = f->maxVoiceNum = newVoiceNum;
	for (; i < max_voices; i++)
	{
		/* Zero the fresh slots: realloc leaves them as heap garbage and a note
		 * placed here reads every field before setup writes it. */
		TSF_MEMSET(&f->voices[i], 0, sizeof(f->voices[i]));
		f->voices[i].playingPreset = -1;
	}
	return 1;
}

TSFDEF int tsf_note_on(tsf* f, int preset_index, int key, float vel)
{
	return tsf_note_on_internal(f, preset_index, key, vel, 0);
}

TSFDEF int tsf_note_on_glissando(tsf* f, int preset_index, int key, float vel)
{
	return tsf_note_on_internal(f, preset_index, key, vel, 1);
}

static int tsf_note_on_internal(tsf* f, int preset_index, int key, float vel, int glissando)
{
	short midiVelocity;
	unsigned int voicePlayIndex;
	struct tsf_region *region, *regionEnd;

	if (preset_index < 0 || preset_index >= f->presetNum) return 1;
	if (!(vel > 0.0f)) { tsf_note_off(f, preset_index, key); return 1; } // also catches NaN
	if (vel >= 1.0f) midiVelocity = 127;
	else { int mv = (int)(vel * 127.0f); midiVelocity = (short)mv; }

	// E4/E6 transpose: app master (f->masterTranspose) + file master
	// (f->fileMasterTranspose: GS 40 00 05 / XG 00 00 06 / universal) + the
	// channel's file part transpose (GS 40 1x 16 / XG 08 nn 08). Drums are
	// never transposed. Applied to pitch and region selection; note-off
	// matching stays on the received key (playingKey). A note whose transposed
	// key lands outside 0..127 is dropped, not clamped.
	int channelTranspose = 0;
	{
		int ac = f->channels ? f->channels->activeChannel : -1;
		if (f->channels && ac >= 0 && ac < f->channels->channelNum && !f->channels->channels[ac].drumFlag)
			channelTranspose = f->masterTranspose + f->fileMasterTranspose + f->channels->channels[ac].filePartTranspose;
	}
	int transposedKey = key + channelTranspose;
	if (transposedKey < 0 || transposedKey > 127) return 1; // dropped, not clamped

	/* E9: same-note retrigger. A note-on for a key that is already sounding on
	 * the same channel RELEASES the old voice(s) instead of killing them, so
	 * hitting the same key repeatedly (with the sustain pedal down, say) does
	 * not stack up voices. A voice that is already in its release for that key
	 * is dropped to free its slot, which keeps at most one live and one
	 * releasing voice per key and channel (per region of a layered preset). */
	{
		int voiceChannel = f->channels ? f->channels->activeChannel : -1;
		if (!(f->compatFlags & TSF_COMPAT_CLASSIC_VOICE_HANDLING))
		{
			struct tsf_voice *v = f->voices, *vEnd = f->voices ? f->voices + f->voiceNum : TSF_NULL;
			for (; v != vEnd; v++)
			{
				if (v->playingPreset != preset_index || v->playingKey != key || v->playingChannel != voiceChannel) continue;
				if (v->ampenv.segment >= TSF_SEGMENT_RELEASE) tsf_voice_kill(v);
				else tsf_voice_end(f, v);
			}
		}
	}

	// Play all matching regions.
	voicePlayIndex = f->voicePlayIndex++;
	for (region = f->presets[preset_index].regions, regionEnd = region + f->presets[preset_index].regionNum; region != regionEnd; region++)
	{
		struct tsf_voice *voice, *v, *vEnd; TSF_BOOL doLoop; float lowpassFilterQDB, lowpassFc;
		if (transposedKey < region->lokey || transposedKey > region->hikey || midiVelocity < region->lovel || midiVelocity > region->hivel) continue;

	voice = TSF_NULL, v = f->voices, vEnd = f->voices ? f->voices + f->voiceNum : TSF_NULL;
		if (region->group)
		{
			for (; v != vEnd; v++)
				if (v->playingPreset == preset_index && v->region->group == region->group) tsf_voice_endquick(f, v);
				else if (v->playingPreset == -1 && !voice) voice = v;
		}
		else for (; v != vEnd; v++) if (v->playingPreset == -1) { voice = v; break; }

		if (!voice)
		{
			if (f->maxVoiceNum)
			{
				if (f->compatFlags & TSF_COMPAT_CLASSIC_VOICE_HANDLING)
				{
					// Voices have been pre-allocated and limited to a maximum, try to kill a voice off in its release envelope
					int bestKillReleaseSamplePos = -999999999;
					for (v = f->voices; v != vEnd; v++)
					{
						if (v->ampenv.segment == TSF_SEGMENT_RELEASE)
						{
							// We're looking for the voice furthest into its release
							int releaseSamplesDone = tsf_voice_envelope_release_samples(&v->ampenv, f->outSampleRate) - v->ampenv.samplesUntilNextSegment;
							if (releaseSamplesDone > bestKillReleaseSamplePos)
							{
								bestKillReleaseSamplePos = releaseSamplesDone;
								voice = v;
							}
						}
					}
					#ifndef TSF_NO_VOICE_STEALING
					if (!voice)
					{
						// Nothing is releasing, steal the voice that has been playing the longest instead of dropping the new note
						unsigned int bestAge = 0;
						for (v = f->voices; v != vEnd; v++)
						{
							unsigned int age = voicePlayIndex - v->playIndex;
							if (v->playingPreset != -1 && (!voice || age > bestAge)) { bestAge = age; voice = v; }
						}
					}
					#endif
				}
				#ifndef TSF_NO_VOICE_STEALING
				else
				{
					/* E9: score every sounding voice and steal the lowest one
					 * (see tsf_voice_overflow_score). */
					float bestScore = 0.0f;
					for (v = f->voices; v != vEnd; v++)
					{
						float score;
						if (v->playingPreset == -1) continue;
						score = tsf_voice_overflow_score(f, v);
						if (!voice || score < bestScore) { bestScore = score; voice = v; }
					}
				}
				#endif
				if (!voice)
					continue;
				tsf_voice_kill(voice);
			}
			else
			{
				// Allocate more voices so we don't need to kill one off.
				struct tsf_voice* newVoices;
				newVoices = (struct tsf_voice*)TSF_REALLOC(f->voices, (f->voiceNum + 4) * sizeof(struct tsf_voice));
				if (!newVoices) return 0; // voiceNum is untouched so the existing voices stay valid
				f->voices = newVoices;
				f->voiceNum += 4;
				voice = &f->voices[f->voiceNum - 4];
				/* Zero the fresh slots: realloc leaves them as heap garbage, and a
				 * partially initialised voice reads (playingChannel, pitch doubles)
				 * would otherwise see uninitialised memory before the setup below
				 * writes every field. */
				TSF_MEMSET(voice, 0, 4 * sizeof(struct tsf_voice));
				voice[1].playingPreset = voice[2].playingPreset = voice[3].playingPreset = -1;
			}
		}

		voice->region = region;
		voice->playingPreset = preset_index;
		voice->playingKey = key;
		voice->voiceTranspose = channelTranspose;
		/* Channel ownership: a note played through the channel API belongs to the
		 * channel the caller just selected (activeChannel); a direct note belongs
		 * to no channel (-1). Set this before apply_modulators below, which reads
		 * playingChannel to resolve channel-state modulator sources. setupVoice
		 * re-asserts the same value on the channel path. */
		voice->playingChannel = f->channels ? f->channels->activeChannel : -1;
		voice->playIndex = voicePlayIndex;
		voice->startSample = f->sampleClock; /* E9: voice age starts now */
		voice->heldSustain = 0;
		voice->heldSostenuto = 0;
		voice->glideCents = 0.0f;
		voice->glideRate = 0.0f;
		voice->glideRemaining = 0;
		voice->polyPressure = 127; /* SF2.01: key pressure is full at note-on */
		voice->modVelocity = (unsigned char)midiVelocity;
		voice->modPitchCents = 0.0f;
		voice->modChorusSend = voice->modReverbSend = 0.0f;
		/* E8: velocity attenuation = min(96, -40*log10(vel)) (SF2 / FluidSynth);
		 * the initial-attenuation generator is scaled by 0.4 (EMU). Classic
		 * compat restores the old linear velocity and unscaled attenuation. */
		{
			float velAtt, attScale;
			if (f->compatFlags & TSF_COMPAT_CLASSIC_CURVES) { velAtt = tsf_gainToDecibels(1.0f / vel); attScale = 1.0f; }
			else { velAtt = -40.0f * TSF_LOG10(vel); attScale = 0.4f; }
			if (velAtt < 0.0f) velAtt = 0.0f; else if (velAtt > 96.0f) velAtt = 96.0f;
			voice->noteGainDB = f->globalGainDB - region->attenuation * attScale - velAtt;
		}

		// Modulators: evaluated here so the channel setup below already sees the
		// pitch offset, and the static attenuation is folded into the gain.
		tsf_voice_apply_modulators(f, voice, 0);
		voice->noteGainDB += voice->modAttenuationDB;
		if (f->channels)
		{
			struct tsf_channel* vc = tsf_voice_mod_channel(f, voice);
			if (vc)
			{
				voice->modReverbSend += vc->reverbSend;
				voice->modChorusSend += vc->chorusSend;
				voice->modVibLfoToPitch += vc->toneMod.vibDepthCents;

				// E12 Drum NRPNs: apply per-key offsets if on drum channel.
				if (vc->drumFlag)
				{
					int k = key;
					if (k >= 0 && k < 128 && vc->drumNrpn[k].active)
					{
						voice->modPitchCents += (float)vc->drumNrpn[k].pitch * 100.0f;
						voice->noteGainDB += vc->drumNrpn[k].levelDB;
						voice->modReverbSend += vc->drumNrpn[k].reverbSend;
						voice->modChorusSend += vc->drumNrpn[k].chorusSend;
						voice->modPan += vc->drumNrpn[k].pan; /* channel path: flows into tsf_channel_setup_voice */
					}
				}
			}
			f->channels->setupVoice(f, voice);
			/* E7 portamento per MIDI. A note glides from a source key when
			 *  (a) the channel portamento switch is on (CC65 >= 64): the source
			 *      is the channel's previous note-on key (fromKey);
			 *  (b) CC84 (portamento control) named a source key for this
			 *      note-on: it is used once, whatever CC65 says;
			 *  (c) the deprecated tsf_note_on_glissando forced a glide: (a)
			 *      whatever CC65 says.
			 * The time is the 14-bit CC5 (MSB) / CC37 (LSB) value through
			 * tsf_portamento_ms(), or 100 ms when that value is 0.
			 * The glide starts at the source key's pitch: the sounding source
			 * voice when there is one (so its real, detuned pitch is used),
			 * otherwise the nominal pitch the source key would have on this
			 * voice. CC84 almost always names a key that is not sounding, so the
			 * key fallback is the normal path there, not an error. */
			{
				int srcKey = -1, timeMs = 0, wantGlide = 0;
				if (glissando)
				{
					wantGlide = 1;
					if (vc) { srcKey = vc->fromKey; timeMs = vc->portamentoTimeMs; }
				}
				else if (vc && vc->cc84Pending)
				{
					wantGlide = 1;
					srcKey = vc->cc84Key;
					timeMs = vc->portamentoTimeMs;
					vc->cc84Pending = 0; /* one shot: only ever the next note-on */
				}
				else if (vc && vc->portamentoOn)
				{
					wantGlide = 1;
					srcKey = vc->fromKey;
					timeMs = vc->portamentoTimeMs;
				}
				if (wantGlide && srcKey >= 0)
				{
					float startCents = 0.0f;
					struct tsf_voice *vSrc, *vSrcEnd;
					vSrcEnd = f->voices ? f->voices + f->voiceNum : TSF_NULL;
					for (vSrc = f->voices; vSrc != vSrcEnd; vSrc++)
					{
						if (vSrc == voice) continue;
						if (vSrc->playingPreset == preset_index && vSrc->playingChannel == voice->playingChannel &&
							vSrc->playingKey == srcKey && vSrc->ampenv.segment < TSF_SEGMENT_RELEASE)
						{
							startCents = (float)(vSrc->pitchInputTimecents - voice->pitchInputTimecents);
							break;
						}
					}
					if (vSrc == vSrcEnd)
						startCents = (float)(srcKey - key) * (float)region->pitch_keytrack;
					if (startCents != 0.0f)
					{
						int total;
						if (timeMs <= 0) timeMs = 100; /* documented default when CC5/CC37 is 0 */
						total = (int)((float)timeMs * f->outSampleRate / 1000.0f);
						if (total < 1) total = 1;
						voice->glideCents = startCents;
						voice->glideRate = -startCents / (float)total;
						voice->glideRemaining = total;
					}
				}
			}
		}
		else
		{
			tsf_voice_calcpitchratio(f, voice, 0, f->outSampleRate);
			// The SFZ spec is silent about the pan curve, but a 3dB pan law seems common. This sqrt() curve matches what Dimension LE does; Alchemy Free seems closer to sin(adjustedPan * pi/2).
			{
				float newpan = region->pan + voice->modPan;
				if      (newpan <= -0.5f) { voice->panFactorLeft = 1.0f; voice->panFactorRight = 0.0f; }
				else if (newpan >=  0.5f) { voice->panFactorLeft = 0.0f; voice->panFactorRight = 1.0f; }
				else { voice->panFactorLeft = TSF_SQRTF(0.5f - newpan); voice->panFactorRight = TSF_SQRTF(0.5f + newpan); }
			}
		}

		// Offset/end.
		voice->sourceSamplePosition = region->offset;

		// Loop.
		doLoop = (region->loop_mode != TSF_LOOPMODE_NONE && region->loop_start < region->loop_end);
		voice->loopStart = (doLoop ? region->loop_start : 0);
		voice->loopEnd = (doLoop ? region->loop_end : 0);

		// Setup envelopes, applying the note-on modulator contributions
		// (SF2.01 dest 25-40): additive in the envelope's own units. The
		// region values are already in seconds (envtosecs) except hold/decay
		// when the region carries keynumTo times, so convert the modulator's
		// timecents the same way (tsf_timecents2Secsf, -11950 pinned to 0).
		{
			struct tsf_envelope aenv = region->ampenv;
			struct tsf_envelope menv = region->modenv;
			if (f->channels)
			{
				struct tsf_channel* vc = tsf_voice_mod_channel(f, voice);
				if (vc) { aenv.attack *= vc->toneMod.attackScale; aenv.decay *= vc->toneMod.decayScale; aenv.release *= vc->toneMod.releaseScale; }
			}
			if (voice->modVolEnvDelay)   aenv.delay   += (voice->modVolEnvDelay   < -11950.0f ? 0.0f : tsf_timecents2Secsf(voice->modVolEnvDelay));
			if (voice->modVolEnvAttack)  aenv.attack  += (voice->modVolEnvAttack  < -11950.0f ? 0.0f : tsf_timecents2Secsf(voice->modVolEnvAttack));
			if (voice->modVolEnvHold)    aenv.hold    += (region->ampenv.keynumToHold  ? voice->modVolEnvHold  : (voice->modVolEnvHold  < -11950.0f ? 0.0f : tsf_timecents2Secsf(voice->modVolEnvHold)));
			if (voice->modVolEnvDecay)   aenv.decay   += (region->ampenv.keynumToDecay ? voice->modVolEnvDecay : (voice->modVolEnvDecay < -11950.0f ? 0.0f : tsf_timecents2Secsf(voice->modVolEnvDecay)));
			if (voice->modVolEnvRelease) aenv.release += (voice->modVolEnvRelease < -11950.0f ? 0.0f : tsf_timecents2Secsf(voice->modVolEnvRelease));
			if (voice->modVolEnvKeyHold)  aenv.keynumToHold  += voice->modVolEnvKeyHold;
			if (voice->modVolEnvKeyDecay) aenv.keynumToDecay += voice->modVolEnvKeyDecay;
			if (voice->modVolEnvSustain)  aenv.sustain *= tsf_decibelsToGain(-voice->modVolEnvSustain / 10.0f);
			if (voice->modModEnvDelay)    menv.delay   += (voice->modModEnvDelay   < -11950.0f ? 0.0f : tsf_timecents2Secsf(voice->modModEnvDelay));
			if (voice->modModEnvAttack)   menv.attack  += (voice->modModEnvAttack  < -11950.0f ? 0.0f : tsf_timecents2Secsf(voice->modModEnvAttack));
			if (voice->modModEnvHold)     menv.hold    += (region->modenv.keynumToHold  ? voice->modModEnvHold  : (voice->modModEnvHold  < -11950.0f ? 0.0f : tsf_timecents2Secsf(voice->modModEnvHold)));
			if (voice->modModEnvDecay)    menv.decay   += (region->modenv.keynumToDecay ? voice->modModEnvDecay : (voice->modModEnvDecay < -11950.0f ? 0.0f : tsf_timecents2Secsf(voice->modModEnvDecay)));
			if (voice->modModEnvRelease)  menv.release += (voice->modModEnvRelease < -11950.0f ? 0.0f : tsf_timecents2Secsf(voice->modModEnvRelease));
			if (voice->modModEnvKeyHold)  menv.keynumToHold  += voice->modModEnvKeyHold;
			if (voice->modModEnvKeyDecay) menv.keynumToDecay += voice->modModEnvKeyDecay;
			if (voice->modModEnvSustain)  { menv.sustain -= voice->modModEnvSustain / 1000.0f; if (menv.sustain < 0.0f) menv.sustain = 0.0f; else if (menv.sustain > 1.0f) menv.sustain = 1.0f; }
			tsf_voice_envelope_setup(&voice->ampenv, &aenv, key, midiVelocity, TSF_TRUE, f->outSampleRate);
			tsf_voice_envelope_setup(&voice->modenv, &menv, key, midiVelocity, TSF_FALSE, f->outSampleRate);
		}

		// Setup lowpass filter.
		{
			float cutoffCents = (float)(region->initialFilterFc + voice->modFilterFc);
			float resDB = (region->initialFilterQ + voice->modFilterQ) / 10.0f;
			if (f->channels)
			{
				struct tsf_channel* vc = tsf_voice_mod_channel(f, voice);
				if (vc) { cutoffCents += vc->toneMod.cutoffCents; resDB += vc->toneMod.resonanceDB; }
			}
			lowpassFc = (cutoffCents <= 13500 ? tsf_cents2Hertz(cutoffCents) : 1.0f);
			if (lowpassFc != 1.0f) lowpassFc /= f->outSampleRate;
			lowpassFilterQDB = resDB;
			voice->lowpass.QInv = 1.0 / TSF_POW(10.0, (lowpassFilterQDB / 20.0));
			voice->lowpass.z1 = voice->lowpass.z2 = 0;
			voice->lowpass.active = TSF_FALSE;
			voice->lowpass.rampRemaining = voice->lowpass.rampTotal = 0;
			if (lowpassFc < 0.499f)
			{
				voice->lowpass.active = TSF_TRUE;
				tsf_voice_lowpass_setup(&voice->lowpass, lowpassFc);
			}
		}

		// Setup LFO filters, applying the note-on modulator contributions
		// (SF2.01 dest 21-24): delay in timecents, freq in cents.
		{
			float dm = region->delayModLFO, dv = region->delayVibLFO;
			int fm = region->freqModLFO, fv = region->freqVibLFO;
			if (f->channels)
			{
				struct tsf_channel* vc = tsf_voice_mod_channel(f, voice);
				if (vc) { fv += (int)vc->toneMod.vibRateCents; dv += vc->toneMod.vibDelayCents / 1000.0f; }
			}
			if (voice->modLfoDelayMod) { dm += (voice->modLfoDelayMod < -11950.0f ? 0.0f : tsf_timecents2Secsf(voice->modLfoDelayMod)); }
			if (voice->modLfoDelayVib) { dv += (voice->modLfoDelayVib < -11950.0f ? 0.0f : tsf_timecents2Secsf(voice->modLfoDelayVib)); }
			fm += (int)voice->modLfoFreqMod;
			fv += (int)voice->modLfoFreqVib;
			tsf_voice_lfo_setup(&voice->modlfo, dm, fm, f->outSampleRate);
			tsf_voice_lfo_setup(&voice->viblfo, dv, fv, f->outSampleRate);
		}
	}
	return 1;
}

TSFDEF int tsf_bank_note_on(tsf* f, int bank, int preset_number, int key, float vel)
{
	int preset_index = tsf_get_presetindex(f, bank, preset_number);
	if (preset_index == -1) return 0;
	return tsf_note_on(f, preset_index, key, vel);
}

TSFDEF void tsf_note_off(tsf* f, int preset_index, int key)
{
	struct tsf_voice *v = f->voices, *vEnd = f->voices ? f->voices + f->voiceNum : TSF_NULL, *vMatchFirst = TSF_NULL, *vMatchLast = TSF_NULL;
	for (; v != vEnd; v++)
	{
		//Find the first and last entry in the voices list with matching preset, key and look up the smallest play index
		if (v->playingPreset != preset_index || v->playingKey != key || v->ampenv.segment >= TSF_SEGMENT_RELEASE) continue;
		else if (!vMatchFirst || v->playIndex < vMatchFirst->playIndex) vMatchFirst = vMatchLast = v;
		else if (v->playIndex == vMatchFirst->playIndex) vMatchLast = v;
	}
	if (!vMatchFirst) return;
	for (v = vMatchFirst; v <= vMatchLast; v++)
	{
		//Stop all voices with matching preset, key and the smallest play index which was enumerated above
		if (v != vMatchFirst && v != vMatchLast &&
			(v->playIndex != vMatchFirst->playIndex || v->playingPreset != preset_index || v->playingKey != key || v->ampenv.segment >= TSF_SEGMENT_RELEASE)) continue;
		tsf_voice_end(f, v);
	}
}

TSFDEF int tsf_bank_note_off(tsf* f, int bank, int preset_number, int key)
{
	int preset_index = tsf_get_presetindex(f, bank, preset_number);
	if (preset_index == -1) return 0;
	tsf_note_off(f, preset_index, key);
	return 1;
}

TSFDEF void tsf_note_off_all(tsf* f)
{
	struct tsf_voice *v = f->voices, *vEnd = f->voices ? f->voices + f->voiceNum : TSF_NULL;
	for (; v != vEnd; v++) if (v->playingPreset != -1 && v->ampenv.segment < TSF_SEGMENT_RELEASE)
		tsf_voice_end(f, v);
}

TSFDEF int tsf_active_voice_count(tsf* f)
{
	int count = 0;
	struct tsf_voice *v = f->voices, *vEnd = f->voices ? f->voices + f->voiceNum : TSF_NULL;
	for (; v != vEnd; v++) if (v->playingPreset != -1) count++;
	return count;
}

TSFDEF void tsf_render_short(tsf* f, short* buffer, int samples, int flag_mixing)
{
	float outputSamples[TSF_RENDER_SHORTBUFFERBLOCK];
	int channels = (f->outputmode == TSF_MONO ? 1 : 2), maxChannelSamples = TSF_RENDER_SHORTBUFFERBLOCK / channels;
	while (samples > 0)
	{
		int channelSamples = (samples > maxChannelSamples ? maxChannelSamples : samples);
		short* bufferEnd = buffer + channelSamples * channels;
		float *floatSamples = outputSamples;
		tsf_render_float(f, floatSamples, channelSamples, TSF_FALSE);
		samples -= channelSamples;

		if (flag_mixing)
			while (buffer != bufferEnd)
			{
				float v = *floatSamples++;
				int vi = *buffer + (v < -1.00004566f ? (int)-32768 : (v > 1.00001514f ? (int)32767 : (int)(v * 32767.5f)));
				*buffer++ = (vi < -32768 ? (short)-32768 : (vi > 32767 ? (short)32767 : (short)vi));
			}
		else
			while (buffer != bufferEnd)
			{
				float v = *floatSamples++;
				*buffer++ = (v < -1.00004566f ? (short)-32768 : (v > 1.00001514f ? (short)32767 : (short)(v * 32767.5f)));
			}
	}
}

static void tsf_effects_free(struct tsf_effects* e)
{
	int i;
	if (!e) return;
	for (i = 0; i < TSF_FX_MAX_CHORUS; i++) TSF_FREE(e->chorus[i]);
	TSF_FREE(e->reverb[0]); TSF_FREE(e->reverb[1]);
	TSF_FREE(e->chorusBus); TSF_FREE(e->reverbBusL); TSF_FREE(e->reverbBusR);
	TSF_FREE(e->preDelayL); TSF_FREE(e->preDelayR);
	TSF_FREE(e);
}

static struct tsf_effects* tsf_effects_ensure(tsf* f)
{
	struct tsf_effects* e = f->effects;
	if (e) return e;
	e = (struct tsf_effects*)TSF_MALLOC(sizeof(struct tsf_effects));
	if (!e) return TSF_NULL;
	TSF_MEMSET(e, 0, sizeof(struct tsf_effects));
	e->chorusNR = 2;
	e->chorusSpeedHz = 0.6f;
	e->chorusDepthSamples = (float)(4.0 * f->outSampleRate / 1000.0f);
	e->reverbRoomsize = 0.844f;
	e->reverbDamp = 0.35f;
	e->reverbWidth = 100.0f;
	e->preDelayMs = 0.0f;
	e->chorusReverbSend = 0.5f; /* GS: chorus output also feeds the reverb */

	e->busSize = 8192; /* per-block send bus: covers render blocks up to ~170 ms at 48 kHz */
	e->chorusBus = (float*)TSF_MALLOC(sizeof(float) * e->busSize);
	e->reverbBusL = (float*)TSF_MALLOC(sizeof(float) * e->busSize);
	e->reverbBusR = (float*)TSF_MALLOC(sizeof(float) * e->busSize);
	
	e->preDelaySize = (int)(0.1f * f->outSampleRate) + 128;
	e->preDelayL = (float*)TSF_MALLOC(sizeof(float) * e->preDelaySize);
	e->preDelayR = (float*)TSF_MALLOC(sizeof(float) * e->preDelaySize);
	TSF_MEMSET(e->preDelayL, 0, sizeof(float) * (size_t)e->preDelaySize);
	TSF_MEMSET(e->preDelayR, 0, sizeof(float) * (size_t)e->preDelaySize);
	
	if (!e->chorusBus || !e->reverbBusL || !e->reverbBusR || !e->preDelayL || !e->preDelayR)
	{
		tsf_effects_free(e);
		return TSF_NULL;
	}
	
	f->effects = e;
	return e;
}

TSFDEF int tsf_set_chorus(tsf* f, int nr_voices, float level, float speed_hz, float depth_ms, int type)
{
	struct tsf_effects* e;
	int i;
	if (!f) return 0;
	if (nr_voices < 1) nr_voices = 1; else if (nr_voices > TSF_FX_MAX_CHORUS) nr_voices = TSF_FX_MAX_CHORUS;
	if (!(level > 0.0f)) level = 0.0f; else if (level > 1.0f) level = 1.0f;
	if (speed_hz < 0.05f) speed_hz = 0.05f; else if (speed_hz > 10.0f) speed_hz = 10.0f;
	if (depth_ms < 0.0f) depth_ms = 0.0f; else if (depth_ms > 50.0f) depth_ms = 50.0f;
	if (type != 1) type = 0;
	e = (level > 0.0f ? tsf_effects_ensure(f) : f->effects);
	if (!e) return (level > 0.0f ? 0 : 1);
	e->chorusNR = nr_voices;
	e->chorusLevel = level;
	e->chorusSpeedHz = speed_hz;
	e->chorusDepthSamples = (float)(depth_ms * f->outSampleRate / 1000.0f);
	e->chorusType = (unsigned char)type;
	if (level > 0.0f)
	{
		/* The delay line must hold the maximum delay: 12 ms base plus the LFO depth. */
		int chorusSize = (int)(0.012f * f->outSampleRate + e->chorusDepthSamples) + 8;
		if (chorusSize < 128) chorusSize = 128;
		if (e->chorusSize != chorusSize)
		{
			for (i = 0; i < TSF_FX_MAX_CHORUS; i++)
			{
				TSF_FREE(e->chorus[i]);
				e->chorus[i] = (float*)TSF_MALLOC(sizeof(float) * (size_t)chorusSize);
				if (!e->chorus[i]) { e->chorusSize = 0; return 0; }
				TSF_MEMSET(e->chorus[i], 0, sizeof(float) * (size_t)chorusSize);
			}
			e->chorusSize = chorusSize;
		}
		e->chorusPos = 0;
		for (i = 0; i < TSF_FX_MAX_CHORUS; i++) e->chorusPhase[i] = (float)i / (float)(nr_voices + 1);
	}
	return 1;
}

/* Freeverb tunings at 44.1 kHz (Jezar's public-domain Freeverb: 8 comb delays
 * and 4 allpass delays per side, one Freeverb chain per stereo side). */
static const int freeverb_comb_tunes[8] = { 1116, 1188, 1277, 1356, 1441, 1533, 1630, 1717 };
static const int freeverb_ap_tunes[4] = { 556, 441, 225, 119 };

TSFDEF int tsf_set_reverb_params(tsf* f, float roomsize, float damping, float width, float level)
{
	struct tsf_effects* e;
	int ch, i, reverbSize;
	if (!f) return 0;
	if (roomsize < 0.0f) roomsize = 0.0f; else if (roomsize > 1.0f) roomsize = 1.0f;
	if (damping < 0.0f) damping = 0.0f; else if (damping > 1.0f) damping = 1.0f;
	if (width < 0.0f) width = 0.0f; else if (width > 100.0f) width = 100.0f;
	if (!(level > 0.0f)) level = 0.0f; else if (level > 1.0f) level = 1.0f;
	e = (level > 0.0f ? tsf_effects_ensure(f) : f->effects);
	if (!e) return (level > 0.0f ? 0 : 1);
	e->reverbRoomsize = roomsize;
	e->reverbDamp = damping;
	e->reverbWidth = width;
	e->reverbLevel = level;
	if (level > 0.0f)
	{
		/* Fixed comb / allpass tunings scaled to the output sample rate. */
		reverbSize = 0;
		for (i = 0; i < TSF_FX_COMBS; i++)
		{
			int len = (int)(freeverb_comb_tunes[i] * f->outSampleRate / 44100.0f);
			if (len < 1) len = 1;
			e->combLen[i] = len;
			e->combOffset[i] = reverbSize;
			reverbSize += len;
		}
		for (i = 0; i < TSF_FX_ALLPASS; i++)
		{
			int len = (int)(freeverb_ap_tunes[i] * f->outSampleRate / 44100.0f);
			if (len < 1) len = 1;
			e->apLen[i] = len;
			e->apOffset[i] = reverbSize;
			reverbSize += len;
		}
		if (e->reverbSize != reverbSize)
		{
			for (ch = 0; ch < 2; ch++)
			{
				TSF_FREE(e->reverb[ch]);
				e->reverb[ch] = (float*)TSF_MALLOC(sizeof(float) * (size_t)reverbSize);
				if (!e->reverb[ch]) { e->reverbSize = 0; return 0; }
				TSF_MEMSET(e->reverb[ch], 0, sizeof(float) * (size_t)reverbSize);
			}
			e->reverbSize = reverbSize;
		}
		for (i = 0; i < TSF_FX_COMBS; i++) e->combPos[i] = 0;
		for (i = 0; i < TSF_FX_ALLPASS; i++) e->apPos[i] = 0;
	}
	return 1;
}

TSFDEF int tsf_set_effects(tsf* f, float chorus_level, float reverb_level)
{
	/* Legacy convenience setter: a two-voice 0.6 Hz sine chorus with 4 ms depth
	 * and a medium reverb matching the previously hard-coded stage feel.
	 * Use tsf_set_chorus / tsf_set_reverb_params for the full control set. */
	if (!tsf_set_chorus(f, 2, chorus_level, 0.6f, 4.0f, 0)) return 0;
	if (!tsf_set_reverb_params(f, 0.844f, 0.35f, 100.0f, reverb_level)) return 0;
	/* Old contract: with both levels at zero the stage is released again. */
	if (f->effects && f->effects->chorusLevel <= 0.0f && f->effects->reverbLevel <= 0.0f)
	{
		tsf_effects_free(f->effects);
		f->effects = TSF_NULL;
	}
	return 1;
}

TSFDEF int tsf_get_chorus_params(tsf* f, int* nr_voices, float* level, float* speed_hz, float* depth_ms, int* type)
{
	struct tsf_effects* e = (f ? f->effects : TSF_NULL);
	if (nr_voices) *nr_voices = (e ? e->chorusNR : 2);
	if (level) *level = (e ? e->chorusLevel : 0.0f);
	if (speed_hz) *speed_hz = (e ? e->chorusSpeedHz : 0.6f);
	if (depth_ms) *depth_ms = (e ? e->chorusDepthSamples * 1000.0f / f->outSampleRate : 4.0f);
	if (type) *type = (e ? (int)e->chorusType : 0);
	return 1;
}

TSFDEF int tsf_get_reverb_params(tsf* f, float* roomsize, float* damping, float* width, float* level)
{
	struct tsf_effects* e = (f ? f->effects : TSF_NULL);
	if (roomsize) *roomsize = (e ? e->reverbRoomsize : 0.7f);
	if (damping) *damping = (e ? e->reverbDamp : 0.35f);
	if (width) *width = (e ? e->reverbWidth : 100.0f);
	if (level) *level = (e ? e->reverbLevel : 0.0f);
	return 1;
}

/* Apply chorus and reverb to an already mixed buffer. Called from
 * tsf_render_float, so it must not allocate or block.
 *
 * E10 per-voice routing: while rendering, each voice adds its own
 * send-scaled output to e->chorusBus / e->reverbBusL/R (zeroed per block
 * at the top of tsf_render_float). Wet therefore follows each channel's
 * own CC91/CC93: a channel with a zero send no longer picks up wet tails
 * from other channels' sends (the old code folded the maximum send over
 * the whole mix). The chorus output feeds the reverb input (GS
 * 40 01 3F semantics) scaled by e->chorusReverbSend, and the reverb input
 * passes through a 0-100 ms pre-delay (GS 40 01 3C) before the Freeverb
 * combs. Feedback state is flushed below 1e-20 (denormal guard). Render
 * blocks longer than e->busSize frames are effected for the first
 * busSize frames only. */
static void tsf_effects_process(tsf* f, float* buffer, int samples)
{
	struct tsf_effects* e = f->effects;
	float chorusBase, lfoStep, reverbFeedback;
	int i, ch, comb, ap, chorusNR;
	int fxN, preDelaySamples, pdPos;
	if (!e || samples <= 0) return;
	if (e->chorusLevel <= 0.0f && e->reverbLevel <= 0.0f) return;

	fxN = (samples < e->busSize ? samples : e->busSize);

	chorusBase = 0.012f * f->outSampleRate;                    /* 12 ms nominal delay */
	lfoStep = (float)(2.0 * TSF_PI * e->chorusSpeedHz / f->outSampleRate);
	reverbFeedback = 0.40f + 0.45f * e->reverbRoomsize;
	chorusNR = e->chorusNR;
	if (chorusNR < 1) chorusNR = 1; else if (chorusNR > TSF_FX_MAX_CHORUS) chorusNR = TSF_FX_MAX_CHORUS;

	preDelaySamples = (int)(e->preDelayMs * 0.001f * (float)f->outSampleRate);
	if (preDelaySamples > e->preDelaySize - 2) preDelaySamples = e->preDelaySize - 2;
	if (preDelaySamples < 0) preDelaySamples = 0;
	pdPos = e->preDelayPos;

	{
		int doChorus = (e->chorusLevel > 0.0f && e->chorusSize > 0);
		int doReverb = (e->reverbLevel > 0.0f && e->reverbSize > 0);
		float chorusGain = e->chorusLevel / (float)chorusNR;
		float widthFactor = e->reverbWidth * 0.01f * 0.5f;

		for (i = 0; i < fxN; i++)
		{
			float inL, inR, outL, outR;
			if (f->outputmode == TSF_STEREO_UNWEAVED) { inL = buffer[i]; inR = buffer[samples + i]; }
			else if (f->outputmode == TSF_STEREO_INTERLEAVED) { inL = buffer[i * 2]; inR = buffer[i * 2 + 1]; }
			else { inL = inR = buffer[i]; }
			outL = 0.0f;
			outR = 0.0f;

			if (doChorus)
			{
				float in = e->chorusBus[i]; /* per-voice sends, 0 when none */
				float wet = 0.0f;
				for (ch = 0; ch < chorusNR; ch++)
				{
					float* line = e->chorus[ch];
					float phase = e->chorusPhase[ch];
					float wave = (e->chorusType ? (phase < 0.5f ? 1.0f : -1.0f) : (float)TSF_SIN(2.0 * TSF_PI * phase));
					float delay = chorusBase + e->chorusDepthSamples * wave;
					int dpos = e->chorusPos - (int)delay;
					float frac = delay - (float)(int)delay;
					float s0, s1;
					while (dpos < 0) dpos += e->chorusSize;
					if (dpos >= e->chorusSize) dpos -= e->chorusSize;
					s0 = line[dpos];
					s1 = line[(dpos + 1 >= e->chorusSize ? 0 : dpos + 1)];
					wet += s0 + (s1 - s0) * frac;
					line[e->chorusPos] = in + s0 * 0.2f; /* a little feedback for warmth */
				}
				e->chorusPos++;
				if (e->chorusPos >= e->chorusSize) e->chorusPos = 0;
				for (ch = 0; ch < chorusNR; ch++)
				{
					e->chorusPhase[ch] += lfoStep;
					if (e->chorusPhase[ch] >= 1.0f) e->chorusPhase[ch] -= 1.0f;
				}
				outL = wet * chorusGain;
				outR = outL;
			}

			if (doReverb)
			{
				float inL2 = e->reverbBusL[i] + outL * e->chorusReverbSend;
				float inR2 = e->reverbBusR[i] + outR * e->chorusReverbSend;
				float dl, dr;
				if (preDelaySamples > 0)
				{
					int rPos = pdPos - preDelaySamples;
					if (rPos < 0) rPos += e->preDelaySize;
					dl = e->preDelayL[rPos];
					dr = e->preDelayR[rPos];
					e->preDelayL[pdPos] = inL2;
					e->preDelayR[pdPos] = inR2;
					pdPos++;
					if (pdPos >= e->preDelaySize) pdPos = 0;
				}
				else { dl = inL2; dr = inR2; }

				float wetL = 0.0f, wetR = 0.0f;
				for (ch = 0; ch < 2; ch++)
				{
					float* rvb = e->reverb[ch];
					float input = (ch ? dr : dl);
					float acc = 0.0f;
					for (comb = 0; comb < TSF_FX_COMBS; comb++)
					{
						float* line = rvb + e->combOffset[comb];
						int len = e->combLen[comb], pos = e->combPos[comb];
						float y = line[pos];
						float s = e->combStore[ch][comb] * e->reverbDamp + y * (1.0f - e->reverbDamp);
						acc += y;
						/* denormal guard on the slow feedback state only */
						s = (s > -1e-20f && s < 1e-20f) ? 0.0f : s;
						e->combStore[ch][comb] = s;
						line[pos] = input + s * reverbFeedback;
						if (++pos >= len) pos = 0;
						e->combPos[comb] = pos;
					}
					acc *= 0.25f; /* normalise the 8 combs */
					for (ap = 0; ap < TSF_FX_ALLPASS; ap++)
					{
						float* line = rvb + e->apOffset[ap];
						int len = e->apLen[ap], pos = e->apPos[ap];
						float y = line[pos];
						float out = -acc + y;
						line[pos] = acc + y * 0.5f;
						if (++pos >= len) pos = 0;
						e->apPos[ap] = pos;
						acc = out;
					}
					if (ch) wetR = acc; else wetL = acc;
				}
				/* Stereo width: 100 keeps the image, 0 collapses to mono. */
				outL += (wetL * 0.5f + (wetL - wetR) * widthFactor) * e->reverbLevel;
				outR += (wetR * 0.5f - (wetL - wetR) * widthFactor) * e->reverbLevel;
			}

			if (f->outputmode == TSF_STEREO_UNWEAVED) { buffer[i] = inL + outL; buffer[samples + i] = inR + outR; }
			else if (f->outputmode == TSF_STEREO_INTERLEAVED) { buffer[i * 2] = inL + outL; buffer[i * 2 + 1] = inR + outR; }
			else buffer[i] = inL + (outL + outR) * 0.5f;
		}
	}
	e->preDelayPos = pdPos;
}

/* E6 master bus: the file-level master volume and pan (set by tsf_sysex),
 * applied last to the fully mixed output (after the effects). The volume is a
 * 0..1 multiplier; the pan is -1 (full left) .. +1 (full right) as a linear
 * crossfade around centre (1.0 gain on each side at 0). In mono the volume is
 * applied and the pan is ignored. Neutral state (vol 1, pan 0) is a no-op. */
static void tsf_master_bus(tsf* f, float* buffer, int samples)
{
	float vol = f->fileMasterVolume;
	float pan = f->fileMasterPan;
	if (vol >= 1.0f && pan == 0.0f) return;
	if (f->outputmode == TSF_MONO)
	{
		for (int i = 0; i < samples; i++) buffer[i] *= vol;
		return;
	}
	/* Both TSF_STEREO_INTERLEAVED and TSF_STEREO_UNWEAVED keep channel 0 (L)
	 * before channel 1 (R) for a given frame; pan is a per-frame L/R balance. */
	float Lg = 1.0f - pan * 0.5f, Rg = 1.0f + pan * 0.5f;
	if (f->outputmode == TSF_STEREO_UNWEAVED)
		for (int i = 0; i < samples; i++)
		{
			buffer[i] = buffer[i] * Lg * vol;
			buffer[samples + i] = buffer[samples + i] * Rg * vol;
		}
	else
		for (int i = 0; i < samples; i++)
		{
			buffer[2 * i] = buffer[2 * i] * Lg * vol;
			buffer[2 * i + 1] = buffer[2 * i + 1] * Rg * vol;
		}
}

/* E13 output limiter: the final output stage. Called from tsf_render_float
 * after the effects and after the E6 master bus, so the ceiling applies to
 * exactly what the caller receives, in every output mode.
 *
 * Algorithm (constant CPU, no allocation, a handful of ops per frame):
 *   peak   = max(|L|, |R|)            (mono: |sample|) - one linked gain
 *   target = peak > threshold ? threshold / peak : 1.0
 *   gain  -= attack  when target < gain   (immediate: see below)
 *   gain  += release when target > gain   (one-pole, ~100 ms)
 *   apply gain to L and R (mono: to the sample)
 *
 * Attack: the gain is set to the target in the frame that needs reduction.
 * A one-pole attack (even a 1 ms one) approaches its target asymptotically
 * from above, so it would let a step transient (a full chord on a zero
 * crossing) overshoot the ceiling by up to 10+ dB for several ms; the
 * acceptance criterion is "never above threshold + 0.1 dB", so the attack
 * budget is spent as 0 ms. Release is the one-pole, tau = 100 ms, and it
 * snaps to exactly 1.0f once the remaining reduction is below 1e-3
 * (-60 dB, under half a 16-bit LSB), which restores the bit-exact bypass for
 * the following frames. The snap level is also a float-precision floor: near
 * 1.0 one ulp is 6e-8, so once (1 - gain) drops below ~1.3e-4 the one-pole
 * increment (1 - gain) * releaseCoef falls under half an ulp and the gain
 * would stall there forever. 1e-3 leaves ~4 ulps of headroom.
 *
 * Bit identity: while the gain is 1.0f (limiter off, or nothing has ever
 * crossed the threshold, or the release has snapped back) no sample is
 * touched at all, so the arithmetic of the render path is unchanged. */
#define TSF_LIMITER_RELEASETIME 0.100f
#define TSF_LIMITER_SNAP 1e-3f

static void tsf_limiter_process(tsf* f, float* buffer, int samples)
{
	int i, mode = f->outputmode;
	float thr = f->limiterThresholdLin;
	float g = f->limiterGain;
	float rel = f->limiterReleaseCoef;
	if (!(thr > 0.0f)) return;
	if (f->limiterRate != f->outSampleRate)
	{
		/* the output rate changed after tsf_set_limiter: rebuild the release
		 * coefficient for the new rate (once, not per sample) */
		float sr = (f->outSampleRate > 0.0f ? f->outSampleRate : 44100.0f);
		rel = 1.0f - TSF_EXPF(-1.0f / (TSF_LIMITER_RELEASETIME * sr));
		f->limiterReleaseCoef = rel;
		f->limiterRate = f->outSampleRate;
	}
	if (mode == TSF_MONO)
	{
		for (i = 0; i < samples; i++)
		{
			float s = buffer[i], peak = (s < 0.0f ? -s : s);
			if (peak > thr)
			{
				float tg = thr / peak;
				if (tg < g) g = tg; else if (g < 1.0f) g += (tg - g) * rel;
			}
			else if (g < 1.0f)
			{
				g += (1.0f - g) * rel;
				if (g > 1.0f - TSF_LIMITER_SNAP) g = 1.0f;
			}
			if (g < 1.0f) buffer[i] = s * g;
		}
	}
	else if (mode == TSF_STEREO_UNWEAVED)
	{
		for (i = 0; i < samples; i++)
		{
			float l = buffer[i], r = buffer[samples + i];
			float al = (l < 0.0f ? -l : l), ar = (r < 0.0f ? -r : r);
			float peak = (al > ar ? al : ar);
			if (peak > thr)
			{
				float tg = thr / peak;
				if (tg < g) g = tg; else if (g < 1.0f) g += (tg - g) * rel;
			}
			else if (g < 1.0f)
			{
				g += (1.0f - g) * rel;
				if (g > 1.0f - TSF_LIMITER_SNAP) g = 1.0f;
			}
			if (g < 1.0f) { buffer[i] = l * g; buffer[samples + i] = r * g; }
		}
	}
	else
	{
		for (i = 0; i < samples; i++)
		{
			float l = buffer[i * 2], r = buffer[i * 2 + 1];
			float al = (l < 0.0f ? -l : l), ar = (r < 0.0f ? -r : r);
			float peak = (al > ar ? al : ar);
			if (peak > thr)
			{
				float tg = thr / peak;
				if (tg < g) g = tg; else if (g < 1.0f) g += (tg - g) * rel;
			}
			else if (g < 1.0f)
			{
				g += (1.0f - g) * rel;
				if (g > 1.0f - TSF_LIMITER_SNAP) g = 1.0f;
			}
			if (g < 1.0f) { buffer[i * 2] = l * g; buffer[i * 2 + 1] = r * g; }
		}
	}
	f->limiterGain = g;
}

TSFDEF int tsf_set_limiter(tsf* f, int enabled, float threshold_db)
{
	float sr;
	if (!f) return 0;
	if (threshold_db < -60.0f) threshold_db = -60.0f; /* keep 10^(dB/20) > 0 */
	if (threshold_db > 0.0f) threshold_db = 0.0f;     /* a ceiling above 0 dBFS is not a limiter */
	f->limiterThresholdDB = threshold_db;
	f->limiterThresholdLin = tsf_decibelsToGain(threshold_db);
	f->limiterEnabled = (enabled ? 1 : 0);
	sr = (f->outSampleRate > 0.0f ? f->outSampleRate : 44100.0f);
	f->limiterReleaseCoef = 1.0f - TSF_EXPF(-1.0f / (TSF_LIMITER_RELEASETIME * sr));
	f->limiterRate = f->outSampleRate;
	/* start (and restart) from unity: enabling the limiter never boosts or
	 * ducks the first frames, and a disable/enable pair is a clean slate */
	f->limiterGain = 1.0f;
	return 1;
}

TSFDEF void tsf_render_float(tsf* f, float* buffer, int samples, int flag_mixing)
{
	struct tsf_voice *v = f->voices, *vEnd = f->voices ? f->voices + f->voiceNum : TSF_NULL;
	if (samples <= 0) return;
	if (!flag_mixing) TSF_MEMSET(buffer, 0, (f->outputmode == TSF_MONO ? 1 : 2) * sizeof(float) * (size_t)samples);
	if (f->effects)
	{
		int busN = (samples < f->effects->busSize ? samples : f->effects->busSize);
		TSF_MEMSET(f->effects->chorusBus, 0, sizeof(float) * (size_t)busN);
		TSF_MEMSET(f->effects->reverbBusL, 0, sizeof(float) * (size_t)busN);
		TSF_MEMSET(f->effects->reverbBusR, 0, sizeof(float) * (size_t)busN);
	}
	for (; v != vEnd; v++)
		if (v->playingPreset != -1)
			tsf_voice_render(f, v, buffer, samples);
	if (f->effects) tsf_effects_process(f, buffer, samples);
	tsf_master_bus(f, buffer, samples);
	if (f->limiterEnabled) tsf_limiter_process(f, buffer, samples); /* E13: final output stage */
	f->sampleClock += (unsigned int)samples; /* E9: voice age clock */
}

static void tsf_channel_setup_voice(tsf* f, struct tsf_voice* v)
{
	struct tsf_channel* c = &f->channels->channels[f->channels->activeChannel];
	float newpan = v->region->pan + v->modPan + c->panOffset;
	v->playingChannel = f->channels->activeChannel;
	v->noteGainDB += c->gainDB;
	if (c->userGain > 0.0f) v->noteGainDB += tsf_gainToDecibels(c->userGain); /* E4 app master gain */
	tsf_voice_calcpitchratio(f, v, (c->pitchWheel == 8192 ? c->tuning : ((c->pitchWheel / 16383.0f * c->pitchRange * 2.0f) - c->pitchRange + c->tuning)), f->outSampleRate);
	if      (newpan <= -0.5f) { v->panFactorLeft = 1.0f; v->panFactorRight = 0.0f; }
	else if (newpan >=  0.5f) { v->panFactorLeft = 0.0f; v->panFactorRight = 1.0f; }
	else { v->panFactorLeft = TSF_SQRTF(0.5f - newpan); v->panFactorRight = TSF_SQRTF(0.5f + newpan); }
}

static struct tsf_channel* tsf_channel_init(tsf* f, int channel)
{
	int i;
	if (channel < 0 || channel > 0xFFFF) return TSF_NULL;
	if (f->channels && channel < f->channels->channelNum) return &f->channels->channels[channel];
	if (!f->channels)
	{
		f->channels = (struct tsf_channels*)TSF_MALLOC(sizeof(struct tsf_channels) + sizeof(struct tsf_channel) * channel);
		if (!f->channels) return TSF_NULL;
		f->channels->setupVoice = &tsf_channel_setup_voice;
		f->channels->channelNum = 0;
		f->channels->activeChannel = 0;
	}
	else
	{
		struct tsf_channels *newChannels = (struct tsf_channels*)TSF_REALLOC(f->channels, sizeof(struct tsf_channels) + sizeof(struct tsf_channel) * channel);
		if (!newChannels) return TSF_NULL;
		f->channels = newChannels;
	}
	i = f->channels->channelNum;
	f->channels->channelNum = channel + 1;
	for (; i <= channel; i++)
	{
		struct tsf_channel* c = &f->channels->channels[i];
		c->presetIndex = c->bank = 0;
		c->pitchWheel = c->midiPan = 8192;
		c->midiVolume = (100 << 7);     /* CC7 = 100 (GM power-on) */
		c->midiExpression = 16383;      /* CC11 = 127 (full) */
		c->midiRPN = 0xFFFF;
		c->midiData = c->sustain = 0;
		c->sostenuto = 0;
		c->portamentoTimeMs = 0; c->portamentoTime14 = 0; c->portamentoOn = 0; c->cc84Pending = 0; c->cc84Key = 0;
		c->fromKey = -1;
		c->nrpnMsb = c->nrpnLsb = 0;
		c->nrpnActive = 0;
		c->bankMSB = c->bankLSB = 0;
		c->filePartTranspose = 0;
		c->userGain = 1.0f;
		c->panOffset = 0.0f;
		/* GM power-on gain for CC7=100 / CC11=127 through the CC7/CC11 curve
		 * (E8; same curve TCMC_SET_VOLUME uses), so a fresh channel is as loud
		 * as a reset one. */
		c->gainDB = tsf_channel_gaindb_from_cc(f, c->midiVolume, c->midiExpression);
		c->pitchRange = 2.0f;
		c->tuning = 0.0f;
		c->reverbSend = 0.0f;
		c->chorusSend = 0.0f;
		c->chanPressure = 0;
		c->drumFlag = (i == 9);  /* channel 10 (index 9) is the drum channel by default */
		c->important = 0;        /* E9: not important until tsf_channel_set_important */
		memset(&c->toneMod, 0, sizeof(c->toneMod));
		c->toneMod.attackScale = c->toneMod.decayScale = c->toneMod.releaseScale = 1.0f;
		memset(c->drumNrpn, 0, sizeof(c->drumNrpn));
		{ int j; for (j = 0; j < 128; j++) { c->cc[j] = 0; c->keyPressure[j] = 0; } }
		c->cc[7] = 100; c->cc[10] = 64; c->cc[11] = 127;  /* GM power-on CC values */
	}
	return &f->channels->channels[channel];
}

static void tsf_channel_applypitch(tsf* f, int channel, struct tsf_channel* c)
{
	struct tsf_voice *v, *vEnd;
	float pitchShift = (c->pitchWheel == 8192 ? c->tuning : ((c->pitchWheel / 16383.0f * c->pitchRange * 2.0f) - c->pitchRange + c->tuning));
	for (v = f->voices, vEnd = f->voices ? f->voices + f->voiceNum : TSF_NULL; v != vEnd; v++)
		if (v->playingPreset != -1 && v->playingChannel == channel)
			tsf_voice_calcpitchratio(f, v, pitchShift, f->outSampleRate);
}

TSFDEF int tsf_channel_set_presetindex(tsf* f, int channel, int preset_index)
{
	struct tsf_channel *c = tsf_channel_init(f, channel);
	if (!c) return 0;
	c->presetIndex = (unsigned short)preset_index;
	return 1;
}

TSFDEF int tsf_channel_set_presetnumber(tsf* f, int channel, int preset_number, int flag_mididrums)
{
	int preset_index;
	struct tsf_channel *c = tsf_channel_init(f, channel);
	if (!c) return 0;
	if (flag_mididrums)
	{
		preset_index = tsf_get_presetindex(f, 128 | (c->bank & 0x7FFF), preset_number);
		if (preset_index == -1) preset_index = tsf_get_presetindex(f, 128, preset_number);
		if (preset_index == -1) preset_index = tsf_get_presetindex(f, 128, 0);
		if (preset_index == -1) preset_index = tsf_get_presetindex(f, (c->bank & 0x7FFF), preset_number);
	}
	else preset_index = tsf_get_presetindex(f, (c->bank & 0x7FFF), preset_number);
	if (preset_index == -1) preset_index = tsf_get_presetindex(f, 0, preset_number);
	if (preset_index != -1)
	{
		c->presetIndex = (unsigned short)preset_index;
		return 1;
	}
	return 0;
}

TSFDEF int tsf_channel_set_bank(tsf* f, int channel, int bank)
{
	struct tsf_channel *c = tsf_channel_init(f, channel);
	if (!c) return 0;
	c->bank = (unsigned short)bank;
	return 1;
}

TSFDEF int tsf_channel_set_bank_preset(tsf* f, int channel, int bank, int preset_number)
{
	int preset_index;
	struct tsf_channel *c = tsf_channel_init(f, channel);
	if (!c) return 0;
	preset_index = tsf_get_presetindex(f, bank, preset_number);
	if (preset_index == -1) return 0;
	c->presetIndex = (unsigned short)preset_index;
	c->bank = (unsigned short)bank;
	return 1;
}

/* E5: bank-mode -> SF2 bank number. The mode decides how the channel's CC0
 * (MSB) and CC32 (LSB) map to a font bank, and which bank a drum channel uses. */
static int tsf_bank_for(int mode, int msb, int lsb, int is_drum)
{
	switch (mode)
	{
	case TSF_BANK_GM:   return is_drum ? 128 : 0;
	case TSF_BANK_GM2:  return (is_drum || msb == 120) ? 128 : lsb;
	case TSF_BANK_XG:
		if (is_drum || msb == 127 || msb == 126) return 128;
		if (msb == 64) return 64;
		return lsb;
	case TSF_BANK_MMA:  return (is_drum ? 128 : 0) + msb * 128 + lsb;
	case TSF_BANK_GS:
	default:            return is_drum ? (128 + (msb ? msb : 0)) : msb;
	}
}

TSFDEF int tsf_resolve_preset(const tsf* f, int bank_msb, int bank_lsb, int program, int is_drum)
{
	if (!f) return -1;
	int bank = tsf_bank_for(f->bankMode, bank_msb, bank_lsb, is_drum);
	int idx = tsf_get_presetindex(f, bank, program);
	if (is_drum)
	{
		if (idx == -1) idx = tsf_get_presetindex(f, 128, program);
		if (idx == -1) idx = tsf_get_presetindex(f, 128, 0);
	}
	else if (idx == -1)
		idx = tsf_get_presetindex(f, 0, program);
	return idx;
}

TSFDEF int tsf_channel_program_change(tsf* f, int channel, int program)
{
	struct tsf_channel* c = tsf_channel_init(f, channel);
	if (!c) return 0;
	int idx = tsf_resolve_preset(f, c->bankMSB, c->bankLSB, program, c->drumFlag);
	if (idx == -1) return 0; /* keep the current preset */
	c->presetIndex = (unsigned short)idx;
	c->bank = (unsigned short)tsf_bank_for(f->bankMode, c->bankMSB, c->bankLSB, c->drumFlag);
	return 1;
}

TSFDEF void tsf_set_bank_mode(tsf* f, int mode)
{
	if (!f) return;
	if (f->bankModeLocked) return;
	if (mode < TSF_BANK_GS || mode > TSF_BANK_MMA) mode = TSF_BANK_GS;
	f->bankMode = mode;
}

TSFDEF void tsf_lock_bank_mode(tsf* f, int lock)
{
	if (!f) return;
	f->bankModeLocked = lock ? 1 : 0;
}

TSFDEF int tsf_set_master_transpose(tsf* f, int semitones)
{
	if (!f) return 0;
	if (semitones < -24) semitones = -24; else if (semitones > 24) semitones = 24;
	f->masterTranspose = semitones;
	/* Transpose is baked at note-on ("only new notes affected"); held voices keep
	 * their pitch, so there is no re-pitch here. */
	return 1;
}

TSFDEF int tsf_set_master_tune(tsf* f, float cents)
{
	if (!f) return 0;
	f->masterTune = cents;
	/* Tune is applied live, so re-pitch the voices that are already sounding. */
	if (f->channels)
		for (int i = 0; i < f->channels->channelNum; i++)
			tsf_channel_applypitch(f, i, &f->channels->channels[i]);
	return 1;
}

/* E8: the channel's CC7/CC11 gain in dB (negative = reduction) from the two
 * 14-bit controller values (16383 = 127). Default curve: each controller
 * contributes min(96, -40*log10(cc/127)) dB of attenuation and the two add
 * (SF2 / FluidSynth). TSF_COMPAT_CLASSIC_CURVES restores the old cubed curve. */
static float tsf_channel_gaindb_from_cc(tsf* f, unsigned short vol, unsigned short expr)
{
	if (f->compatFlags & TSF_COMPAT_CLASSIC_CURVES)
		return tsf_gainToDecibels(TSF_POWF((vol / 16383.0f) * (expr / 16383.0f), 3.0f));
	float a7 = -40.0f * TSF_LOG10(vol / 16383.0f);
	float a11 = -40.0f * TSF_LOG10(expr / 16383.0f);
	if (a7 < 0.0f) a7 = 0.0f; else if (a7 > 96.0f) a7 = 96.0f;
	if (a11 < 0.0f) a11 = 0.0f; else if (a11 > 96.0f) a11 = 96.0f;
	return -(a7 + a11);
}

/* E8: set a channel's gain (dB) and re-level the voices that are already
 * sounding on it, in one place. No-op when unchanged. */
static void tsf_channel_apply_gaindb(tsf* f, int channel, float newGainDB)
{
	struct tsf_channel* c = &f->channels->channels[channel];
	float gainDBChange = newGainDB - c->gainDB;
	struct tsf_voice *v = f->voices, *vEnd = f->voices ? f->voices + f->voiceNum : TSF_NULL;
	if (gainDBChange == 0.0f) return;
	for (; v != vEnd; v++)
		if (v->playingPreset != -1 && v->playingChannel == channel)
			v->noteGainDB += gainDBChange;
	c->gainDB = newGainDB;
}

TSFDEF int tsf_set_compat(tsf* f, int flags)
{
	if (!f) return 0;
	f->compatFlags = flags;
	/* Re-derive every channel's gain from the now-selected curve so a mode
	 * switch re-levels the whole instrument (and any sounding voices). */
	if (f->channels)
		for (int i = 0; i < f->channels->channelNum; i++)
			tsf_channel_apply_gaindb(f, i, tsf_channel_gaindb_from_cc(f, f->channels->channels[i].midiVolume, f->channels->channels[i].midiExpression));
	return 1;
}

TSFDEF void tsf_lock_effects(tsf* f, int on)
{
	if (f) f->effectsLocked = (on != 0);
}

TSFDEF int tsf_set_file_master_transpose(tsf* f, int semitones)
{
	if (!f) return 0;
	if (semitones < -24) semitones = -24; else if (semitones > 24) semitones = 24;
	f->fileMasterTranspose = semitones;
	return 1;
}

TSFDEF int tsf_channel_set_file_part_transpose(tsf* f, int channel, int semitones)
{
	struct tsf_channel* c = tsf_channel_init(f, channel);
	if (!c) return 0;
	if (semitones < -24) semitones = -24; else if (semitones > 24) semitones = 24;
	c->filePartTranspose = semitones;
	return 1;
}

TSFDEF int tsf_channel_set_user_gain(tsf* f, int channel, float gain)
{
	struct tsf_channel* c = tsf_channel_init(f, channel);
	if (!c) return 0;
	if (gain < 0.0f) gain = 0.0f;
	c->userGain = gain;
	return 1;
}

TSFDEF int tsf_channel_set_pan(tsf* f, int channel, float pan)
{
	struct tsf_voice *v, *vEnd;
	struct tsf_channel *c = tsf_channel_init(f, channel);
	if (!c) return 0;
	for (v = f->voices, vEnd = f->voices ? f->voices + f->voiceNum : TSF_NULL; v != vEnd; v++)
		if (v->playingPreset != -1 && v->playingChannel == channel)
		{
			float newpan = v->region->pan + pan - 0.5f;
			if      (newpan <= -0.5f) { v->panFactorLeft = 1.0f; v->panFactorRight = 0.0f; }
			else if (newpan >=  0.5f) { v->panFactorLeft = 0.0f; v->panFactorRight = 1.0f; }
			else { v->panFactorLeft = TSF_SQRTF(0.5f - newpan); v->panFactorRight = TSF_SQRTF(0.5f + newpan); }
		}
	c->panOffset = pan - 0.5f;
	return 1;
}

TSFDEF int tsf_channel_set_volume(tsf* f, int channel, float volume)
{
	struct tsf_channel *c = tsf_channel_init(f, channel);
	if (!c) return 0;
	/* Sets the channel gain directly from a linear 0..1 value (20*log10). This
	 * is the low-level gain primitive; the CC7/CC11 MIDI path (TCMC_SET_VOLUME)
	 * uses the E8 perceptual curve instead. */
	tsf_channel_apply_gaindb(f, channel, tsf_gainToDecibels(volume));
	return 1;
}

TSFDEF int tsf_channel_set_pitchwheel(tsf* f, int channel, int pitch_wheel)
{
	struct tsf_channel *c = tsf_channel_init(f, channel);
	if (!c) return 0;
	if (c->pitchWheel == pitch_wheel) return 1;
	c->pitchWheel = (unsigned short)pitch_wheel;
	tsf_channel_applypitch(f, channel, c);
	return 1;
}

TSFDEF int tsf_channel_set_pitchrange(tsf* f, int channel, float pitch_range)
{
	struct tsf_channel *c = tsf_channel_init(f, channel);
	if (!c) return 0;
	if (c->pitchRange == pitch_range) return 1;
	c->pitchRange = pitch_range;
	if (c->pitchWheel != 8192) tsf_channel_applypitch(f, channel, c);
	return 1;
}

TSFDEF int tsf_channel_set_tuning(tsf* f, int channel, float tuning)
{
	struct tsf_channel *c = tsf_channel_init(f, channel);
	if (!c) return 0;
	if (c->tuning == tuning) return 1;
	c->tuning = tuning;
	tsf_channel_applypitch(f, channel, c);
	return 1;
}

TSFDEF int tsf_channel_set_sustain(tsf* f, int channel, int flag_sustain)
{
	struct tsf_channel *c = tsf_channel_init(f, channel);
	if (!c) return 0;
	if (!c->sustain == !flag_sustain) return 1;
	c->sustain = (unsigned short)(flag_sustain != 0);
	//Turning on sustain does no action now, just starts note_off behaving differently
	if (flag_sustain) return 1;
	//Turning off sustain, actually end voices that got a note_off and were set to heldSustain status
	{
	struct tsf_voice *v = f->voices, *vEnd = f->voices ? f->voices + f->voiceNum : TSF_NULL;
	for (; v != vEnd; v++)
		if (v->playingPreset != -1 && v->playingChannel == channel && v->ampenv.segment < TSF_SEGMENT_RELEASE && v->heldSustain)
			tsf_voice_end(f, v);
	}
	return 1;
}

TSFDEF int tsf_channel_note_on(tsf* f, int channel, int key, float vel)
{
	if (!f->channels || channel < 0 || channel >= f->channels->channelNum) return 1;
	f->channels->activeChannel = channel;
	if (!vel)
	{
		tsf_channel_note_off(f, channel, key);
		return 1;
	}
	/* E6: transpose layers (app master + file master + file part) are applied
	 * inside tsf_note_on_internal; the key is passed through unchanged so
	 * note-off matching always stays on the received key. */
	int res = tsf_note_on(f, f->channels->channels[channel].presetIndex, key, vel);
	f->channels->channels[channel].fromKey = key;
	return res;
}

TSFDEF int tsf_channel_note_on_glissando(tsf* f, int channel, int key, float vel)
{
	/* DEPRECATED: Forces a glide from the previous note using the current
	 * CC5/CC37 time (or 100 ms if that is 0). The portamento flag is ignored. */
	if (!f->channels || channel < 0 || channel >= f->channels->channelNum) return 1;
	f->channels->activeChannel = channel;
	if (!vel)
	{
		tsf_channel_note_off(f, channel, key);
		return 1;
	}
	int res = tsf_note_on_glissando(f, f->channels->channels[channel].presetIndex, key, vel);
	f->channels->channels[channel].fromKey = key;
	return res;
}

TSFDEF void tsf_channel_note_off(tsf* f, int channel, int key)
{
	unsigned sustain, sostenuto;
	struct tsf_voice *v = f->voices, *vEnd = f->voices ? f->voices + f->voiceNum : TSF_NULL, *vMatchFirst = TSF_NULL, *vMatchLast = TSF_NULL;
	if (!f->channels || channel < 0 || channel >= f->channels->channelNum) return;
	/* E6: transpose is a pitch layer only — voices store the received key, so
	 * a note-off on the received key always releases them. */
	f->channels->channels[channel].keyPressure[key & 0x7F] = 0;
	for (; v != vEnd; v++)
	{
		//Find the first and last entry in the voices list with matching channel, key and look up the smallest play index
		if (v->playingPreset == -1 || v->playingChannel != channel || v->playingKey != key || v->ampenv.segment >= TSF_SEGMENT_RELEASE || v->heldSustain || v->heldSostenuto) continue;
		else if (!vMatchFirst || v->playIndex < vMatchFirst->playIndex) vMatchFirst = vMatchLast = v;
		else if (v->playIndex == vMatchFirst->playIndex) vMatchLast = v;
	}
	if (!vMatchFirst) return;
	sustain = f->channels->channels[channel].sustain;
	sostenuto = f->channels->channels[channel].sostenuto;
	for (v = vMatchFirst; v <= vMatchLast; v++)
	{
		//Stop all voices with matching channel, key and the smallest play index which was enumerated above
		if (v != vMatchFirst && v != vMatchLast &&
			(v->playIndex != vMatchFirst->playIndex || v->playingPreset == -1 || v->playingChannel != channel || v->playingKey != key || v->ampenv.segment >= TSF_SEGMENT_RELEASE)) continue;
		//Don't turn off if sustain is active, just mark as held by sustain so we don't forget it
		if (sustain)
			v->heldSustain = 1;
		else if (sostenuto)
			v->heldSostenuto = 1;
		else
			tsf_voice_end(f, v);
	}
}

TSFDEF void tsf_channel_note_off_all(tsf* f, int channel)
{
	//Ignore sustain channel settings, note_off_all overrides
	struct tsf_voice *v = f->voices, *vEnd = f->voices ? f->voices + f->voiceNum : TSF_NULL;
	for (; v != vEnd; v++)
		if (v->playingPreset != -1 && v->playingChannel == channel && v->ampenv.segment < TSF_SEGMENT_RELEASE)
			tsf_voice_end(f, v);
}

TSFDEF void tsf_channel_sounds_off_all(tsf* f, int channel)
{
	struct tsf_voice *v = f->voices, *vEnd = f->voices ? f->voices + f->voiceNum : TSF_NULL;
	for (; v != vEnd; v++)
		if (v->playingPreset != -1 && v->playingChannel == channel && (v->ampenv.segment < TSF_SEGMENT_RELEASE || v->ampenv.parameters.release))
			tsf_voice_endquick(f, v);
}

TSFDEF int tsf_channel_midi_control(tsf* f, int channel, int controller, int control_value)
{
	struct tsf_channel* c = tsf_channel_init(f, channel);
	if (!c) return 0;
	if (control_value < 0) control_value = 0; else if (control_value > 127) control_value = 127; // MIDI data bytes are 7 bit
	c->cc[controller & 0x7F] = (unsigned char)control_value;
	switch (controller)
	{
		case   7 /*VOLUME_MSB*/      : c->midiVolume     = (unsigned short)((c->midiVolume     & 0x7F  ) | (control_value << 7)); goto TCMC_SET_VOLUME;
		case  39 /*VOLUME_LSB*/      : c->midiVolume     = (unsigned short)((c->midiVolume     & 0x3F80) |  control_value);       goto TCMC_SET_VOLUME;
		case  11 /*EXPRESSION_MSB*/  : c->midiExpression = (unsigned short)((c->midiExpression & 0x7F  ) | (control_value << 7)); goto TCMC_SET_VOLUME;
		case  43 /*EXPRESSION_LSB*/  : c->midiExpression = (unsigned short)((c->midiExpression & 0x3F80) |  control_value);       goto TCMC_SET_VOLUME;
		case  10 /*PAN_MSB*/         : c->midiPan        = (unsigned short)((c->midiPan        & 0x7F  ) | (control_value << 7)); goto TCMC_SET_PAN;
		case  42 /*PAN_LSB*/         : c->midiPan        = (unsigned short)((c->midiPan        & 0x3F80) |  control_value);       goto TCMC_SET_PAN;
		case   6 /*DATA_ENTRY_MSB*/  : c->midiData       = (unsigned short)((c->midiData       & 0x7F)   | (control_value << 7)); goto TCMC_SET_DATA;
		case  38 /*DATA_ENTRY_LSB*/  : c->midiData       = (unsigned short)((c->midiData       & 0x3F80) |  control_value);       goto TCMC_SET_DATA;
		case   0 /*BANK_SELECT_MSB*/ : c->bankMSB = (unsigned char)control_value; c->bank = (unsigned short)(0x8000 | control_value); return 1; //bank select MSB alone acts like LSB
		case  32 /*BANK_SELECT_LSB*/ : c->bankLSB = (unsigned char)control_value; c->bank = (unsigned short)((c->bank & 0x8000 ? ((c->bank & 0x7F) << 7) : 0) | control_value); return 1;
		case 101 /*RPN_MSB*/         : c->midiRPN = (unsigned short)(((c->midiRPN == 0xFFFF ? 0 : c->midiRPN) & 0x7F  ) | (control_value << 7)); c->nrpnActive = 0; return 1;
		case 100 /*RPN_LSB*/         : c->midiRPN = (unsigned short)(((c->midiRPN == 0xFFFF ? 0 : c->midiRPN) & 0x3F80) |  control_value); c->nrpnActive = 0; return 1;
		case  99 /*NRPN_MSB*/        : c->nrpnMsb = (unsigned char)control_value; c->nrpnActive = 1; c->midiRPN = 0xFFFF; if (c->nrpnMsb == 127 && c->nrpnLsb == 127) c->nrpnActive = 0; return 1;
		case  98 /*NRPN_LSB*/        : c->nrpnLsb = (unsigned char)control_value; c->nrpnActive = 1; c->midiRPN = 0xFFFF; if (c->nrpnMsb == 127 && c->nrpnLsb == 127) c->nrpnActive = 0; return 1;
		case  64 /*SUSTAIN*/         : tsf_channel_set_sustain(f, channel, (int)(control_value >= 64)); return 1;
		/* E7 portamento, per MIDI 1.0: CC65 >= 64 is the portamento switch,
		 * CC5 (MSB) + CC37 (LSB) are the 14-bit time (c->cc[] is already
		 * updated above), CC84 names the source key of the next note-on. */
		case   5 /*PORTAMENTO_TIME_MSB*/ : c->portamentoTime14 = (c->portamentoTime14 & 0x7F)   | (control_value << 7); c->portamentoTimeMs = tsf_portamento_ms(c->portamentoTime14); return 1;
		case  37 /*PORTAMENTO_TIME_LSB*/ : c->portamentoTime14 = (c->portamentoTime14 & 0x3F80) |  control_value;       c->portamentoTimeMs = tsf_portamento_ms(c->portamentoTime14); return 1;
		case  65 /*PORTAMENTO_SWITCH*/   : c->portamentoOn = (unsigned char)(control_value >= 64); return 1;
		case  84 /*PORTAMENTO_CONTROL*/  : c->cc84Key = (unsigned char)control_value; c->cc84Pending = 1; return 1;
		case  66 /*SOSTENUTO*/       : tsf_channel_set_sostenuto(f, channel, (int)(control_value >= 64)); return 1;
		case  91 /*REVERB_SEND*/     : tsf_channel_set_reverb(f, channel, control_value / 127.0f); return 1;
		case  93 /*CHORUS_SEND*/     : tsf_channel_set_chorus(f, channel, control_value / 127.0f); return 1;
		case 120 /*ALL_SOUND_OFF*/   : tsf_channel_sounds_off_all(f, channel); return 1;
		case 123 /*ALL_NOTES_OFF*/   : tsf_channel_note_off_all(f, channel);   return 1;
		case 121 /*ALL_PARAMS_CHANGE*/ :
			/* RP-015 6.2.7, KANTA reset contract: performance sources reset,
			 * instrument setup preserved.
			 *  Reset: pitch bend (centre), channel + poly pressure, CC1,
			 *  CC11 (->127), CC64-69 (pedals off, releasing pedal-held notes),
			 *  RPN/NRPN selection (->null).
			 *  Keep: program, bank, CC7, CC10, CC91-95, CC70-79, pitch-bend
			 *  range, fine + coarse tuning, key shift, portamento time
			 *  (CC5/CC37) and a pending CC84 source key. */
			{ int j;
			c->cc[1] = 0;
			c->chanPressure = 0;
			for (j = 0; j < 128; j++) c->keyPressure[j] = 0;  /* poly pressure */
			c->midiExpression = 16383;                        /* CC11 -> 127 (full) */
			for (j = 64; j <= 69; j++) c->cc[j] = 0;         /* pedals off (CC65 = portamento off) */
			/* E7: RP-015 resets the portamento switch (CC65, in the 64-69
			 * range above) but not the portamento time (CC5/CC37), so the
			 * tuned time and the pending CC84 source survive CC121. */
			c->portamentoOn = 0;
			c->midiRPN = 0xFFFF; c->nrpnMsb = c->nrpnLsb = 0; /* RPN/NRPN -> null */
			c->nrpnActive = 0; c->midiData = 0;
			tsf_channel_set_pitchwheel(f, channel, 8192);     /* pitch bend centre */
			tsf_channel_set_sustain(f, channel, 0);           /* release pedal-held notes */
			tsf_channel_set_sostenuto(f, channel, 0);
			/* CC11 changed -> re-apply the volume curve with the KEPT CC7 (E8). */
			tsf_channel_apply_gaindb(f, channel, tsf_channel_gaindb_from_cc(f, c->midiVolume, c->midiExpression));
			}
			return 1;
	}
	return 1;
TCMC_SET_VOLUME:
	/* E8: CC7 and CC11 each contribute min(96, -40*log10(cc/127)) dB that add
	 * (SF2 / FluidSynth); TSF_COMPAT_CLASSIC_CURVES restores the old cubed curve. */
	tsf_channel_apply_gaindb(f, channel, tsf_channel_gaindb_from_cc(f, c->midiVolume, c->midiExpression));
	return 1;
TCMC_SET_PAN:
	tsf_channel_set_pan(f, channel, c->midiPan / 16383.0f);
	return 1;
TCMC_SET_DATA:
	if (c->nrpnActive)
	{
		int val = c->midiData >> 7;
		if (c->nrpnMsb == 0x01)
		{
			float delta = (float)(val - 0x40);
			switch (c->nrpnLsb)
			{
				case 0x08: c->toneMod.vibRateCents += delta * (2400.0f / 64.0f); break;
				case 0x09: c->toneMod.vibDepthCents += delta * (50.0f / 64.0f); break;
				case 0x0A: c->toneMod.vibDelayCents += delta * (1000.0f / 64.0f); break;
				case 0x20: c->toneMod.cutoffCents += delta * (4800.0f / 64.0f); break;
				case 0x21: c->toneMod.resonanceDB += delta * (12.0f / 64.0f); break;
				case 0x63: c->toneMod.attackScale *= TSF_POWF(2.0f, delta / 25.0f); break;
				case 0x64: c->toneMod.decayScale *= TSF_POWF(2.0f, delta / 25.0f); break;
				case 0x66: c->toneMod.releaseScale *= TSF_POWF(2.0f, delta / 25.0f); break;
			}
		}
		else
		{
			int k = c->nrpnLsb;
			if (k >= 0 && k < 128)
			{
				int msb = c->nrpnMsb;
				float delta = (float)(val - 0x40);
				if (msb == 0x18) { c->drumNrpn[k].pitch = (int)delta; c->drumNrpn[k].active = 1; }
				else if (msb == 0x1A) { c->drumNrpn[k].levelDB = delta * (12.0f / 64.0f); c->drumNrpn[k].active = 1; }
				else if (msb == 0x1C) { c->drumNrpn[k].pan = delta / 64.0f; c->drumNrpn[k].active = 1; }
				else if (msb == 0x1D) { c->drumNrpn[k].reverbSend = delta / 64.0f; c->drumNrpn[k].active = 1; }
				else if (msb == 0x1E) { c->drumNrpn[k].chorusSend = delta / 64.0f; c->drumNrpn[k].active = 1; }
			}
		}
		return 1;
	}
	if      (c->midiRPN == 0) tsf_channel_set_pitchrange(f, channel, (c->midiData >> 7) + 0.01f * (c->midiData & 0x7F));
	else if (c->midiRPN == 1) tsf_channel_set_tuning(f, channel, (int)c->tuning + ((float)c->midiData - 8192.0f) / 8192.0f); //fine tune
	else if (c->midiRPN == 2 && controller == 6) tsf_channel_set_tuning(f, channel, ((float)control_value - 64.0f) + (c->tuning - (int)c->tuning)); //coarse tune
	/* E6: the old GS key-shift path (NRPN 127/118 + data entry) is removed.
	 * Key shift now comes only from the file transpose layers (GS DT1 / XG)
	 * through tsf_sysex, so NRPN select is tracked for E12 but acts on nothing
	 * yet. */
	return 1;
}

TSFDEF int tsf_channel_get_preset_index(tsf* f, int channel)
{
	return (f->channels && channel < f->channels->channelNum ? f->channels->channels[channel].presetIndex : 0);
}

TSFDEF int tsf_channel_get_preset_bank(tsf* f, int channel)
{
	return (f->channels && channel < f->channels->channelNum ? (f->channels->channels[channel].bank & 0x7FFF) : 0);
}

TSFDEF int tsf_channel_get_preset_number(tsf* f, int channel)
{
	return (f->channels && channel < f->channels->channelNum ? f->presets[f->channels->channels[channel].presetIndex].preset : 0);
}

TSFDEF float tsf_channel_get_pan(tsf* f, int channel)
{
	return (f->channels && channel < f->channels->channelNum ? f->channels->channels[channel].panOffset - 0.5f : 0.5f);
}

TSFDEF float tsf_channel_get_volume(tsf* f, int channel)
{
	return (f->channels && channel < f->channels->channelNum ? tsf_decibelsToGain(f->channels->channels[channel].gainDB) : 1.0f);
}

TSFDEF int tsf_channel_get_pitchwheel(tsf* f, int channel)
{
	return (f->channels && channel < f->channels->channelNum ? f->channels->channels[channel].pitchWheel : 8192);
}

TSFDEF float tsf_channel_get_pitchrange(tsf* f, int channel)
{
	return (f->channels && channel < f->channels->channelNum ? f->channels->channels[channel].pitchRange : 2.0f);
}

TSFDEF float tsf_channel_get_tuning(tsf* f, int channel)
{
	return (f->channels && channel < f->channels->channelNum ? f->channels->channels[channel].tuning : 0.0f);
}

TSFDEF int tsf_channel_set_reverb(tsf* f, int channel, float send)
{
	struct tsf_channel* c = tsf_channel_init(f, channel);
	if (!c) return 0;
	if (send < 0.0f) send = 0.0f; else if (send > 1.0f) send = 1.0f;
	c->reverbSend = send;
	return 1;
}

TSFDEF float tsf_channel_get_reverb(tsf* f, int channel)
{
	struct tsf_channel* c = tsf_channel_init(f, channel);
	return c ? c->reverbSend : 0.0f;
}

TSFDEF int tsf_channel_set_chorus(tsf* f, int channel, float send)
{
	struct tsf_channel* c = tsf_channel_init(f, channel);
	if (!c) return 0;
	if (send < 0.0f) send = 0.0f; else if (send > 1.0f) send = 1.0f;
	c->chorusSend = send;
	return 1;
}

TSFDEF float tsf_channel_get_chorus(tsf* f, int channel)
{
	struct tsf_channel* c = tsf_channel_init(f, channel);
	return c ? c->chorusSend : 0.0f;
}

TSFDEF int tsf_channel_set_pressure(tsf* f, int channel, int pressure)
{
	struct tsf_channel* c = tsf_channel_init(f, channel);
	if (!c) return 0;
	if (pressure < 0) pressure = 0; else if (pressure > 127) pressure = 127;
	c->chanPressure = (unsigned char)pressure;
	return 1;
}

TSFDEF int tsf_channel_get_pressure(tsf* f, int channel)
{
	struct tsf_channel* c = tsf_channel_init(f, channel);
	return (c ? (int)c->chanPressure : 0);
}

/* Poly (key) pressure (status 0xA0): per-key value in 0..127, feeds the
 * SF2 poly-pressure modulator source (source operator 10). */
TSFDEF int tsf_channel_key_pressure(tsf* f, int channel, int key, int pressure)
{
	struct tsf_channel* c = tsf_channel_init(f, channel);
	struct tsf_voice *v, *vEnd;
	if (!c) return 0;
	if (pressure < 0) pressure = 0; else if (pressure > 127) pressure = 127;
	c->keyPressure[key & 0x7F] = (unsigned char)pressure;
	/* Update currently sounding voices on this channel+key. */
	vEnd = f->voices ? f->voices + f->voiceNum : TSF_NULL;
	for (v = f->voices; v != vEnd; v++)
	{
		if (v->playingPreset != -1 && v->playingChannel == channel && v->playingKey == key && v->ampenv.segment < TSF_SEGMENT_RELEASE)
			v->polyPressure = (unsigned char)pressure;
	}
	return 1;
}

/* Sostenuto pedal (CC66). When pressed, the currently sounding notes are
 * latched; they keep ringing after note-off and are released together when
 * the pedal is lifted. */
TSFDEF int tsf_channel_set_sostenuto(tsf* f, int channel, int flag_sostenuto)
{
	struct tsf_voice *v, *vEnd;
	struct tsf_channel* c = tsf_channel_init(f, channel);
	if (!c) return 0;
	if (!c->sostenuto == !flag_sostenuto) return 1;
	c->sostenuto = (unsigned short)(flag_sostenuto != 0);
	if (flag_sostenuto)
	{
		/* On press: latch all currently sounding voices on this channel that
		 * are not already held by sustain. */
		vEnd = f->voices ? f->voices + f->voiceNum : TSF_NULL;
		for (v = f->voices; v != vEnd; v++)
			if (v->playingPreset != -1 && v->playingChannel == channel && v->ampenv.segment < TSF_SEGMENT_RELEASE && !v->heldSustain && !v->heldSostenuto)
				v->heldSostenuto = 1;
		return 1;
	}
	/* On release: end all voices marked heldSostenuto on this channel. */
	vEnd = f->voices ? f->voices + f->voiceNum : TSF_NULL;
	for (v = f->voices; v != vEnd; v++)
		if (v->playingPreset != -1 && v->playingChannel == channel && v->heldSostenuto)
			tsf_voice_end(f, v);
	return 1;
}

TSFDEF int tsf_channel_set_drum(tsf* f, int channel, int on)
{
	struct tsf_channel* c = tsf_channel_init(f, channel);
	if (!c) return 0;
	c->drumFlag = (unsigned char)(on != 0);
	return 1;
}

TSFDEF int tsf_channel_is_drum(tsf* f, int channel)
{
	struct tsf_channel* c = tsf_channel_init(f, channel);
	return (c ? (int)c->drumFlag : 0);
}

TSFDEF void tsf_set_overflow_weights(tsf* f, const tsf_overflow_weights* weights)
{
	if (!f) return;
	if (weights) f->overflowWeights = *weights;
	else tsf_overflow_weights_default(&f->overflowWeights);
}

TSFDEF void tsf_get_overflow_weights(tsf* f, tsf_overflow_weights* weights)
{
	if (!weights) return;
	if (f) *weights = f->overflowWeights;
	else tsf_overflow_weights_default(weights);
}

TSFDEF int tsf_channel_set_important(tsf* f, int channel, int on)
{
	struct tsf_channel* c = tsf_channel_init(f, channel);
	if (!c) return 0;
	c->important = (unsigned char)(on != 0);
	return 1;
}

TSFDEF int tsf_channel_is_important(tsf* f, int channel)
{
	struct tsf_channel* c = tsf_channel_init(f, channel);
	return (c ? (int)c->important : 0);
}

TSFDEF int tsf_get_voice_count(tsf* f)
{
	return tsf_active_voice_count(f);
}

/* GS reverb presets: roomsize, damp, width, level. */
static const struct { float roomsize, damp, width, level; } gs_reverb_presets[8] =
{
	{ 0.2f,  0.0f,  50.0f,  0.9f },  /* 0: Room 1 */
	{ 0.4f,  0.2f,  50.0f,  0.8f },  /* 1: Room 2 */
	{ 0.6f,  0.4f,  50.0f,  0.7f },  /* 2: Room 3 */
	{ 0.8f,  0.7f,  50.0f,  0.6f },  /* 3: Hall 1 */
	{ 0.8f,  1.0f,  50.0f,  0.5f },  /* 4: Hall 2 */
	{ 0.6f,  0.5f,  50.0f,  0.6f },  /* 5: Plate */
	{ 0.5f,  0.3f,  50.0f,  0.7f },  /* 6: Delay */
	{ 0.5f,  0.3f,  50.0f,  0.7f },  /* 7: Panning Delay */
};

/* GS chorus presets: nr_voices, level, speed_hz, depth_ms, type (0=sine, 1=square) */
static const struct { int nr; float level; float speed; float depth; int type; } gs_chorus_presets[8] =
{
	{ 2, 0.6f, 0.6f,  4.0f, 0 }, /* 0: Chorus 1 */
	{ 2, 0.6f, 1.2f,  8.0f, 0 }, /* 1: Chorus 2 */
	{ 2, 0.6f, 2.4f, 12.0f, 0 }, /* 2: Chorus 3 */
	{ 2, 0.6f, 3.0f,  4.0f, 0 }, /* 3: Chorus 4 */
	{ 3, 0.5f, 0.8f,  6.0f, 0 }, /* 4: Feedback Chorus */
	{ 3, 0.5f, 1.5f, 10.0f, 0 }, /* 5: Flanger */
	{ 2, 0.7f, 4.0f,  2.0f, 1 }, /* 6: Short Delay (square LFO) */
	{ 2, 0.7f, 4.0f,  2.0f, 1 }, /* 7: Short Delay FB (square LFO) */
};

TSFDEF int tsf_set_reverb_preset(tsf* f, int preset)
{
	if (!f || preset < 0 || preset > 7) return 0;
	if (!tsf_set_reverb_params(f,
		gs_reverb_presets[preset].roomsize,
		gs_reverb_presets[preset].damp,
		gs_reverb_presets[preset].width,
		gs_reverb_presets[preset].level)) return 0;
	return 1;
}

TSFDEF int tsf_set_chorus_preset(tsf* f, int preset)
{
	if (!f || preset < 0 || preset > 7) return 0;
	if (!tsf_set_chorus(f,
		gs_chorus_presets[preset].nr,
		gs_chorus_presets[preset].level,
		gs_chorus_presets[preset].speed,
		gs_chorus_presets[preset].depth,
		gs_chorus_presets[preset].type)) return 0;
	return 1;
}

TSFDEF int tsf_set_reverb_predelay(tsf* f, float ms)
{
	struct tsf_effects* e;
	if (!f) return 0;
	if (ms < 0.0f) ms = 0.0f; else if (ms > 100.0f) ms = 100.0f;
	e = (f->effects ? f->effects : tsf_effects_ensure(f));
	if (!e) return 0;
	e->preDelayMs = ms;
	return 1;
}

/* ============================================================================
 * System Exclusive (E6): one entry point for Universal / GS / XG
 *
 * Spec references (verify against these before changing behaviour):
 *  - MIDI 1.0 System Exclusive messages (GM / GM2 System On/Off, master
 *    volume / fine + coarse tuning) — Appendix A of the engine brief.
 *  - Roland GS DT1 (SC-88Pro/8850 owner's manual, "Patch Part parameters"
 *    and "System parameters"): 3-byte address + data, checksum
 *    (128 - sum(42..data) mod 128) mod 128. Part nibble in the low nibble of
 *    address byte 2: 0 -> ch 10 (idx 9), 1-9 -> ch 1-9 (idx n-1), A-F ->
 *    ch 11-16 (idx n).
 *  - Yamaha XG format specification: F0 43 1n 4C aa aa aa data F7, 1n =
 *    0x10 (global) or 0x10+(n-1) (part n), address aa aa aa.
 *
 * Design: the file-level layers set here (master volume / pan / key shift,
 * fine tuning, per-channel bank + part key shift) are *synth state* — they
 * are cleared by every system reset (GM / GM2 / GS / XG). The app-owned
 * layers from E4 (master transpose / tune, per-channel user gain) are NOT
 * touched: they survive resets by contract.
 * ========================================================================== */

/* GS DT1 checksum: (128 - sum(bytes from 0x42 through last data) mod 128)
 * mod 128; 0x80 is stored as 0x00. d points at the 0x41 manufacturer byte. */
static int tsf_sysex_gs_checksum_ok(const unsigned char* d, int n)
{
	int sum = 0, i;
	for (i = 2; i < n - 1; i++) sum += d[i]; /* 0x42 0x12 address data */
	int cks = (0x80 - (sum & 0x7F)) & 0x7F;
	return cks == (d[n - 1] & 0x7F);
}

/* GS part nibble -> channel index (SC-88 mapping). */
static int tsf_sysex_gs_part_to_channel(int part)
{
	return (part == 0) ? 9 : (part <= 9) ? part - 1 : part;
}

/* Clear the E6 file layers (synth state) set by sysex. Called on every
 * system reset; the E4 app layers are left alone. */
static void tsf_sysex_clear_file(tsf* f)
{
	f->fileMasterTranspose = 0;
	f->fileMasterTune = 0.0f;
	f->fileMasterVolume = 1.0f;
	f->fileMasterPan = 0.0f;
}

/* System reset: pick the bank mode (unless locked), reset the channels in
 * place, and clear the file layers. */
static void tsf_sysex_system_reset(tsf* f, int bankMode)
{
	tsf_set_bank_mode(f, bankMode);
	tsf_reset_channels(f);
	tsf_sysex_clear_file(f);
}

/* Universal messages: 7E (GM) and 7F (non-realtime master). d[0]=manuf,
 * d[1]=device (any), d[2]=ID. Returns 1 handled, 0 ignored. */
static int tsf_sysex_universal(tsf* f, const unsigned char* d, int n)
{
	if (n < 4) return 0;
	if (d[0] == 0x7E)
	{
		/* GM: 7E dd 09 <sub> — System On (01), System Off (02), GM2 On (03). */
		if (d[2] != 0x09) return 0;
		switch (d[3])
		{
		case 0x01: tsf_sysex_system_reset(f, TSF_BANK_GM);   return 1;
		case 0x03: tsf_sysex_system_reset(f, TSF_BANK_GM2);  return 1;
		case 0x02: return 1; /* System Off: no reset, leave the mode */
		default:   return 0;
		}
	}
	if (d[0] == 0x7F)
	{
		/* 7F dd 04 <func> <d1> <d2>: 01 volume, 03 fine tune, 04 coarse tune.
		 * func 08 (MIDI Tuning Standard) is out of scope. */
		if (d[2] != 0x04 || n < 6) return 0;
		switch (d[3])
		{
		case 0x01: /* 14-bit master volume, 16383 = unity */
		{
			int vol = ((int)d[4] << 7) | d[5];
			f->fileMasterVolume = (float)vol / 16383.0f;
			return 1;
		}
		case 0x03: /* fine tuning: 0x2000 = 0, +/- 8192 steps = +/- 100 cents.
		             * Live master calibration: re-pitch the sounding voices so a
		             * held note follows the tuning (same re-pitch tsf_set_master_tune does). */
		{
			int raw = ((int)d[4] << 7) | d[5];
			f->fileMasterTune = (float)((raw - 0x2000) * 100) / 8192.0f;
			if (f->channels)
				for (int i = 0; i < f->channels->channelNum; i++)
					tsf_channel_applypitch(f, i, &f->channels->channels[i]);
			return 1;
		}
		case 0x04: /* coarse tuning: d2 0x40 = 0, whole semitones */
		{
			tsf_set_file_master_transpose(f, (int)d[5] - 0x40);
			return 1;
		}
		default: return 0;
		}
	}
	return 0;
}

/* Roland GS DT1: 41 dd 42 12 A1 A2 A3 D1..Dn sum. Multiple data bytes write
 * consecutive addresses (A3, A3+1, ...). Returns 1 handled, 0 ignored/invalid. */
static int tsf_sysex_gs_dt1(tsf* f, const unsigned char* d, int n)
{
	int i, a1, a2, base, part, ch;
	if (n < 9) return 0;                       /* need 42 12 A1 A2 A3 D1 sum */
	if (d[0] != 0x41 || d[2] != 0x42 || d[3] != 0x12) return 0;
	if (!tsf_sysex_gs_checksum_ok(d, n)) return 0;

	a1 = d[4]; a2 = d[5]; base = d[6];

	/* SC-88 System Mode Set: 00 00 7F (00/01) -> GS reset. */
	if (a1 == 0x00 && a2 == 0x00 && base == 0x7F)
	{
		if (d[7] == 0x00 || d[7] == 0x01) { tsf_sysex_system_reset(f, TSF_BANK_GS); return 1; }
		return 0;
	}

	if (a1 != 0x40) return 0;

	/* GS Reset (00) / Exit GS (7F): reset, mode GS (brief Appendix B). Always
	 * handled since it sets the mode. */
	if (a2 == 0x00 && base == 0x7F)
	{
		if (d[7] == 0x00 || d[7] == 0x7F) { tsf_sysex_system_reset(f, TSF_BANK_GS); return 1; }
		return 0;
	}

	/* Mode gate (FluidSynth parity): the remaining GS parameters apply only in
	 * GS mode; in any other mode they are acknowledged and ignored. */
	if (f->bankMode != TSF_BANK_GS) return 1;

	/* Global parameters: 40 00 <param>. d[7] is the single data byte. */
	if (a2 == 0x00)
	{
		if (base == 0x04) { f->fileMasterVolume = (float)d[7] / 127.0f; return 1; } /* master volume */
		if (base == 0x05) { tsf_set_file_master_transpose(f, (int)d[7] - 0x40); return 1; } /* master key shift */
		if (base == 0x06)
		{
			if (d[7] >= 0x01 && d[7] <= 0x7F) /* 0x00 = random/centre: no-op */
				f->fileMasterPan = ((float)d[7] - 64.0f) / 63.0f;
			return 1;
		}
		if (base == 0x07) { tsf_set_bank_mode(f, d[7] ? TSF_BANK_GS : TSF_BANK_GM); return 1; } /* GS mode set */
		/* Every other global parameter is acknowledged with no action. */
		return 1;
	}

	/* Effect macros: 40 01 <param> <data>. Roland does not publish the
	 * internal reverb / chorus / delay values; the mappings to the bundled
	 * GS preset tables are tuned approximations (see HARDENING.md). While
	 * tsf_lock_effects is on, all of these are acknowledged and ignored;
	 * CC91/CC93 sends are unaffected (they are CCs, not macros). */
	if (a2 == 0x01)
	{
		int val = d[7];
		if (f->effectsLocked) return 1;
		switch (base)
		{
		case 0x3F: /* reverb effect: 00/07 off, 01-06 = GS reverb presets */
			if (val >= 1 && val <= 6) tsf_set_reverb_preset(f, val - 1);
			else if (val == 0 || val == 7) tsf_set_reverb_params(f, 0.0f, 0.0f, 0.0f, 0.0f);
			return 1;
		case 0x3C: tsf_set_reverb_predelay(f, (float)val); return 1; /* reverb pre-delay, 0-100 ms */
		case 0x3A: /* chorus effect: 01-08 = GS chorus presets, 00 off */
			if (val >= 1 && val <= 8) tsf_set_chorus_preset(f, val - 1);
			else if (val == 0) tsf_set_chorus(f, 2, 0.0f, 0.6f, 4.0f, 0);
			return 1;
		case 0x35: /* delay / panning delay: no dedicated delay unit yet
				 * (documented gap in HARDENING.md); acknowledged. */
			return 1;
		default:
			return 1;
		}
	}

	/* Part parameters: 40 1x <param>. The part nibble is the low nibble of a2.
	 * Data bytes are d[7..n-2] (d[n-1] is the checksum); multiple data bytes
	 * write consecutive addresses (base, base+1, ...). */
	if ((a2 & 0xF0) == 0x10)
	{
		part = a2 & 0x0F;
		ch = tsf_sysex_gs_part_to_channel(part);
		for (i = 7; i < n - 1; i++)
		{
			int param = base + (i - 7);
			int val = d[i];
			switch (param)
			{
			case 0x00: tsf_channel_midi_control(f, ch, 0, val); break;   /* bank = CC0 */
			case 0x01: tsf_channel_program_change(f, ch, val); break;    /* program */
			case 0x02: break;                                            /* Rx. channel: remap, never an effect */
			case 0x15: /* Use for Rhythm Part: 0 off, 1/2 drum map */
				tsf_channel_set_drum(f, ch, (val != 0));
				if (val != 0) tsf_channel_program_change(f, ch, 0);
				break;
			case 0x16: tsf_channel_set_file_part_transpose(f, ch, val - 0x40); break; /* pitch key shift */
			case 0x19: tsf_channel_midi_control(f, ch, 7, val); break;   /* part level = CC7 */
			case 0x1C: if (val != 0) tsf_channel_midi_control(f, ch, 10, val); break; /* part pan = CC10 */
			case 0x21: tsf_channel_midi_control(f, ch, 93, val); break;  /* chorus send = CC93 */
			case 0x22: tsf_channel_midi_control(f, ch, 91, val); break;  /* reverb send = CC91 */
			case 0x30: case 0x31: case 0x32: case 0x33:
			case 0x34: case 0x35: case 0x36: case 0x37:
				{
					struct tsf_channel* c = tsf_channel_init(f, ch);
					if (c)
					{
						int v = val; if (v < 0x0E) v = 0x0E; else if (v > 0x72) v = 0x72;
						float delta = (float)(v - 0x40);
						switch (param)
						{
							case 0x30: c->toneMod.vibRateCents = delta * (2400.0f / 64.0f); break;
							case 0x31: c->toneMod.vibDepthCents = delta * (50.0f / 64.0f); break;
							case 0x32: c->toneMod.cutoffCents = delta * (4800.0f / 64.0f); break;
							case 0x33: c->toneMod.resonanceDB = delta * (12.0f / 64.0f); break;
							case 0x34: c->toneMod.attackScale = TSF_POWF(2.0f, delta / 25.0f); break;
							case 0x35: c->toneMod.decayScale = TSF_POWF(2.0f, delta / 25.0f); break;
							case 0x36: c->toneMod.releaseScale = TSF_POWF(2.0f, delta / 25.0f); break;
							case 0x37: c->toneMod.vibDelayCents = delta * (1000.0f / 64.0f); break;
						}
					}
					break;
				}
			default:
				break; /* unhandled part param: acknowledged */
			}
		}
		return 1;
	}

	return 1; /* recognised GS DT1, no matching parameter: acknowledged */
}

/* Yamaha XG: 43 1n 4C A1 A2 A3 <data...>. 1n = 0x10 (global) or 0x10+(n-1). */
static int tsf_sysex_xg(tsf* f, const unsigned char* d, int n)
{
	int i, a1, a2, base, ch;
	if (n < 7) return 0; /* need 4C A1 A2 A3 data */
	if (d[2] != 0x4C) return 0;
	a1 = d[3]; a2 = d[4]; base = d[5];

	/* XG System On / factory reset (00 00 7E / 7F, data 0): always handled
	 * since it sets the mode. */
	if (d[1] == 0x10 && a1 == 0x00 && a2 == 0x00 && (base == 0x7E || base == 0x7F))
	{
		if (d[6] == 0) { tsf_sysex_system_reset(f, TSF_BANK_XG); return 1; }
		return 0;
	}

	/* Mode gate (FluidSynth parity): the remaining XG parameters apply only in
	 * XG mode; in any other mode they are acknowledged and ignored. */
	if (f->bankMode != TSF_BANK_XG) return 1;

	if (d[1] == 0x10)
	{
		/* Global: 00 00 04 master volume; 00 00 06 transpose; 02 01 00/01
		 * (reverb type) and 02 01 20/21 (chorus type) are E10. */
		if (a1 == 0x00 && a2 == 0x00)
		{
			if (base == 0x04) { f->fileMasterVolume = (float)d[6] / 127.0f; return 1; }
			if (base == 0x06) { tsf_set_file_master_transpose(f, (int)d[6] - 0x40); return 1; }
		}
		if (a1 == 0x02 && a2 == 0x01)
		{
			/* Reverb type (00: 0 Hall 1 Room 2 Stage 3 Plate) and chorus type
			 * (20: 0 Chorus 1 Celeste 2 Flanger). Mapped to the nearest GS
			 * presets (tuned approximation; Stage has no GS equivalent ->
			 * Hall 2, Celeste -> Chorus 2). Ignored while effects are locked. */
			if (f->effectsLocked) return 1;
			if (base == 0x00 || base == 0x01)
			{
				static const int xg_reverb_to_gs[4] = { 3, 0, 4, 5 };
				if (d[6] <= 3) tsf_set_reverb_preset(f, xg_reverb_to_gs[d[6]]);
			}
			else if (base == 0x20 || base == 0x21)
			{
				static const int xg_chorus_to_gs[4] = { 0, 1, 5, 0 };
				if (d[6] <= 3) tsf_set_chorus_preset(f, xg_chorus_to_gs[d[6]]);
			}
			return 1;
		}
		return 1;
	}

	/* Part: the address A2 is the part number (1-15) -> channel index A2-1. */
	if (a1 == 0x08 && a2 >= 1 && a2 <= 15)
	{
		ch = a2 - 1;
		for (i = 0; i + 6 < n; i++)
		{
			int param = base + i;
			int val = d[6 + i];
			switch (param)
			{
			case 0x00: tsf_channel_midi_control(f, ch, 0, val); break;   /* bank MSB = CC0 */
			case 0x01: tsf_channel_midi_control(f, ch, 32, val); break;  /* bank LSB = CC32 */
			case 0x02: tsf_channel_program_change(f, ch, val); break;    /* program */
			case 0x07: /* Part Mode: 0 normal, 1-5 drum setups */
				tsf_channel_set_drum(f, ch, (val != 0));
				if (val != 0) tsf_channel_program_change(f, ch, 0);
				break;
			case 0x08: tsf_channel_set_file_part_transpose(f, ch, val - 0x40); break; /* note shift */
			case 0x0B: tsf_channel_midi_control(f, ch, 7, val); break;   /* volume = CC7 */
			case 0x0E: if (val != 0) tsf_channel_midi_control(f, ch, 10, val); break; /* pan = CC10 */
			case 0x12: tsf_channel_midi_control(f, ch, 93, val); break;  /* chorus send = CC93 */
			case 0x13: tsf_channel_midi_control(f, ch, 91, val); break;  /* reverb send = CC91 */
			default:
				break;
			}
		}
		return 1;
	}

	return 1;
}

TSFDEF int tsf_sysex(tsf* f, const unsigned char* data, int len)
{
	const unsigned char* d;
	int n, start, end;
	if (!f || !data || len <= 0) return 0;

	/* Accept the message with or without the 0xF0 prefix / 0xF7 suffix. */
	start = (data[0] == 0xF0) ? 1 : 0;
	end = (len > start && data[len - 1] == 0xF7) ? len - 1 : len;
	if (end - start <= 0) return 0;
	d = data + start;
	n = end - start;

	if (d[0] == 0x7E || d[0] == 0x7F) return tsf_sysex_universal(f, d, n);
	if (d[0] == 0x41) return tsf_sysex_gs_dt1(f, d, n);
	if (d[0] == 0x43) return tsf_sysex_xg(f, d, n);
	return 0; /* manufacturer this engine does not implement */
}

TSFDEF int tsf_sysex_gs(tsf* f, const unsigned char* data, int len)
{
	/* Backward-compatible wrapper: route a (unframed) GS DT1 payload through
	 * the unified entry point. */
	return tsf_sysex(f, data, len);
}
#ifdef __cplusplus
}
#endif

#endif //TSF_IMPLEMENTATION
