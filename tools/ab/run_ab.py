#!/usr/bin/env python3
"""A/B parity harness: TinySoundFont vs FluidSynth.

Renders every Appendix D corpus file with both engines (dry and wet, plus the
per-channel solo renders) and scores the parity across the five weighted
categories of the E1 work package:

    conformance        40%   each Appendix D check passes
    channel balance    25%   solo-channel RMS within +/-1.5 dB after matching
                             the full-mix level
    pitch and timing   15%   onset within +/-3 ms, steady pitch +/-5 cents
    timbre             10%   mean 1/3-octave band difference <= 3 dB per channel
    effects (wet)      10%   per-channel wet/dry ratio +/-3 dB, GS macros
                             produce a measurable change

Every expectation in here is derived from the public specifications (SoundFont
2.04, MIDI 1.0 / RP-015, GM/GS/XG) or measured from the engine's own reference
render -- never from FluidSynth source, which is LGPL and is used only as an
installed binary. Where FluidSynth itself does not follow the specification the
check scores the specification and says so in the reason string.

Writes out/ab-report.md and out/ab-report.json.

Requires numpy (GitHub Actions ubuntu runners and the local PRoot both have
it); fluidsynth must be on PATH and make_corpus.py must have produced the
corpus font.
"""

import json
import math
import os
import subprocess
import sys
import wave

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
OUT_DIR = os.path.join(HERE, "out")
CORPUS_DIR = os.path.join(OUT_DIR, "corpus")
WAV_DIR = os.path.join(OUT_DIR, "wav")
FONT = os.path.join(CORPUS_DIR, "test-font.sf2")
BAND_CENTERS = os.path.join(HERE, "band_centers.txt")

RATE = 48000
# The corpus font is tuned to A4 = 440 Hz (sample origPitch 60, 44 periods of
# 440 Hz in the looped 0.1 s sample), so every expected pitch below is a
# multiple or division of 440 by a power of two.
A4 = 440.0
KEY38 = A4 * 2.0 ** (-22.0 / 12.0)   # 123.47 Hz, the drum-kit note of the corpus
KEY55 = A4 * 2.0 ** (-5.0 / 12.0)    # 196.00 Hz
KEY62 = A4 * 2.0 ** (2.0 / 12.0)     # 293.66 Hz
KEY64 = A4 * 2.0 ** (4.0 / 12.0)     # 329.63 Hz
KEY67 = A4 * 2.0 ** (7.0 / 12.0)     # 392.00 Hz
KEY72 = A4 * 2.0 ** (12.0 / 12.0)    # 880.00 Hz
KEY76 = A4 * 2.0 ** (16.0 / 12.0)    # 1108.73 Hz

CHECK_NAMES = [
    "channel-pressure", "cc121-midsong", "gs-variation-bank", "xg-drum-msb127",
    "gs-rhythm-part", "gs-reverb-macro", "gm-reset", "modwheel-default-lfo",
    "retrigger-sustain", "portamento", "velocity-curve", "volume-curve",
    "rpn-bend-range", "gs-part-keyshift", "sysex-multibyte", "per-voice-sends",
]

_CACHE = {}


def log(msg):
    print(msg, flush=True)


# ---------------------------------------------------------------------------
# WAV and signal helpers
# ---------------------------------------------------------------------------

def read_wav(path):
    with wave.open(path, "rb") as w:
        nch = w.getnchannels()
        rate = w.getframerate()
        frames = w.getnframes()
        raw = w.readframes(frames)
    data = np.frombuffer(raw, dtype=np.int16).astype(np.float64) / 32768.0
    if nch == 2:
        data = data.reshape(-1, 2)
    return data, rate


def mono(data):
    return data[:, 0] if data.ndim == 2 else data


def rms(x):
    x = np.asarray(x, dtype=np.float64)
    if x.size == 0:
        return 0.0
    return float(np.sqrt(np.mean(x * x)))


def db_rel(a, b):
    """Level of a relative to b in dB (b is the 0 dB reference)."""
    return 20.0 * math.log10((float(a) + 1e-12) / (float(b) + 1e-12))


def cents_between(f_ref, f):
    if f_ref <= 0 or f <= 0:
        return 1e9
    return 1200.0 * math.log2(f / f_ref)


def wave_diff(a, b):
    """Relative waveform difference ||a-b|| / ||b|| (1.0 = as different as
    the reference itself, 0.0 = bit-identical)."""
    n = min(len(a), len(b))
    if n == 0:
        return 0.0
    d = np.asarray(a[:n]) - np.asarray(b[:n])
    return rms(d) / (rms(b[:n]) + 1e-12)


def seg(x, rate, t0, t1):
    i0 = max(0, int(t0 * rate))
    i1 = min(len(x), int(t1 * rate))
    return x[i0:i1] if i1 > i0 else np.zeros(0)


def pitch_series(segment, rate):
    """Instantaneous frequency track from interpolated upward zero crossings.

    Returns an array of per-period frequencies (Hz). Periods outside
    12 Hz..4 kHz are dropped, which removes the spurious double crossings a
    near-zero-flat start can produce and keeps vibrato/glide tracks clean.
    """
    x = np.asarray(segment, dtype=np.float64)
    if len(x) < 64:
        return np.zeros(0)
    x = x - np.mean(x)
    if np.max(np.abs(x)) < 1e-6:
        return np.zeros(0)
    neg = x < 0
    idx = np.where(neg[:-1] != neg[1:])[0]
    pos = []
    for i in idx:
        if x[i] < 0.0 <= x[i + 1]:
            pos.append(i + (-x[i] / (x[i + 1] - x[i])))
    if len(pos) < 3:
        return np.zeros(0)
    periods = np.diff(pos)
    periods = periods[(periods > rate / 4000.0) & (periods < rate / 12.0)]
    return rate / periods


def f0(segment, rate):
    """Median frequency of a segment, 0.0 when it is silent."""
    f = pitch_series(segment, rate)
    return float(np.median(f)) if f.size else 0.0


def _median_filter(x, k=7):
    """Rolling median (k periods, about 15 ms at 440 Hz). The corpus font
    loops its 0.1 s sample, and the loop seam perturbs a single interpolated
    period once per loop; a median filter drops that outlier while leaving a
    real 8 Hz vibrato untouched."""
    if x.size < k:
        return x
    pad = k // 2
    xp = np.concatenate([np.full(pad, x[0]), x, np.full(pad, x[-1])])
    return np.array([np.median(xp[i:i + k]) for i in range(x.size)])


def cents_track(freqs):
    """Smoothed pitch track in cents around its median."""
    if freqs.size < 4:
        return np.zeros(0)
    med = float(np.median(freqs))
    if med <= 0:
        return np.zeros(0)
    return _median_filter(1200.0 * np.log2(freqs / med))


def depth_cents(freqs):
    """Vibrato depth as half the peak-to-peak excursion in cents."""
    c = cents_track(freqs)
    if c.size == 0:
        return 0.0
    trim = min(4, c.size // 4)
    c = c[trim:c.size - trim] if trim else c
    return float((np.max(c) - np.min(c)) / 2.0)


def vibrato_rate(freqs):
    """Vibrato rate in Hz, from the zero crossings of the smoothed pitch."""
    c = cents_track(freqs)
    if c.size < 6:
        return 0.0
    trim = min(4, c.size // 4)
    c = c[trim:c.size - trim] if trim else c
    if c.size < 6:
        return 0.0
    span = float(np.max(c) - np.min(c))
    if span < 1.0:
        return 0.0
    th = 0.25 * span
    state = 0
    crossings = 0
    for v in c:
        if v > th:
            if state == -1:
                crossings += 1
            state = 1
        elif v < -th:
            if state == 1:
                crossings += 1
            state = -1
    # one period of the vibrato = two crossings; the track has one value per
    # audio period, so its duration is size * mean_period.
    duration = freqs.size / float(np.median(freqs))
    return crossings / 2.0 / duration


def harmonic_ratio(segment, rate, f_fund):
    """Energy of the 2nd and 3rd harmonics relative to the fundamental (dB).

    A looped sine stays below about -40 dB; the looped saw of the corpus font
    sits near -6 dB, so this separates the melodic sine preset from the drum
    kit preset without comparing against another engine.
    """
    x = np.asarray(segment, dtype=np.float64)
    if len(x) < 512 or f_fund <= 0:
        return -120.0
    n = 1 << 16
    spec = np.abs(np.fft.rfft(x * np.hanning(len(x)), n))
    freqs = np.fft.rfftfreq(n, 1.0 / rate)

    def peak_near(f):
        lo = f * 0.97
        hi = f * 1.03
        m = (freqs >= lo) & (freqs <= hi)
        return float(np.max(spec[m])) if np.any(m) else 0.0

    fund = peak_near(f_fund)
    if fund <= 0:
        return -120.0
    h = max(peak_near(2.0 * f_fund), peak_near(3.0 * f_fund))
    return db_rel(h, fund)


def band_levels(x, rate, centers):
    """RMS level of each 1/3-octave band from an FFT of the whole segment."""
    n = len(x)
    if n < 256:
        return [0.0] * len(centers)
    spec = np.abs(np.fft.rfft(x * np.hanning(n)))
    freqs = np.fft.rfftfreq(n, 1.0 / rate)
    out = []
    for c in centers:
        lo = c / (2.0 ** (1.0 / 6.0))
        hi = c * (2.0 ** (1.0 / 6.0))
        m = (freqs >= lo) & (freqs < hi)
        out.append(float(np.sqrt(np.mean(spec[m] ** 2))) if np.any(m) else 0.0)
    return out


def load_band_centers():
    with open(BAND_CENTERS) as f:
        return [float(line) for line in f if line.strip()]


# ---------------------------------------------------------------------------
# Rendering
# ---------------------------------------------------------------------------

def render_tsf(name, wet=True):
    """Render a corpus file with tsfrender. Returns (data, rate, stats)."""
    key = ("tsf", name, wet)
    if key in _CACHE:
        return _CACHE[key]
    out = os.path.join(WAV_DIR, "tsf_%s%s.wav" % (name, "" if wet else "_dry"))
    cmd = [
        os.path.join(HERE, "tsfrender"), FONT,
        os.path.join(CORPUS_DIR, name + ".mid"), out,
        "--rate", str(RATE), "--stats",
    ]
    if not wet:
        cmd.append("--no-fx")
    res = subprocess.run(cmd, capture_output=True, text=True)
    stats = {}
    for line in (res.stdout or "").splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            try:
                stats[k.strip()] = float(v)
            except ValueError:
                pass
    if res.returncode != 0 or not os.path.exists(out):
        raise RuntimeError("tsfrender failed on %s: %s"
                           % (name, (res.stderr or "").strip()[:200]))
    data, rate = read_wav(out)
    _CACHE[key] = (data, rate, stats)
    return _CACHE[key]


def render_fs(name, wet=False):
    """Render a corpus file with FluidSynth. Returns (data, rate)."""
    key = ("fs", name, wet)
    if key in _CACHE:
        return _CACHE[key]
    out = os.path.join(WAV_DIR, "fs_%s%s.wav" % (name, "" if wet else "_dry"))
    flags = "-R 1 -C 1" if wet else "-R 0 -C 0"
    cmd = ("fluidsynth -ni -g 0.2 -r %d %s -F %s %s %s"
           % (RATE, flags, out, FONT, os.path.join(CORPUS_DIR, name + ".mid")))
    res = subprocess.run(cmd, shell=True, capture_output=True, text=True)
    if not os.path.exists(out) or os.path.getsize(out) < 44:
        raise RuntimeError("fluidsynth failed on %s: %s"
                           % (name, (res.stderr or "")[-200:]))
    data, rate = read_wav(out)
    _CACHE[key] = (data, rate)
    return _CACHE[key]


# ---------------------------------------------------------------------------
# Conformance checks (Appendix D)
#
# Corpus timing: 120 BPM at PPQ 480, so one beat is 0.5 s and every window
# below is written in seconds from the start of the file.
# ---------------------------------------------------------------------------

def c_channel_pressure():
    """1. channel-pressure: `D0 40` (one data byte, with running status on the
    second message) must parse and drive the default channel-pressure ->
    vibrato-depth modulator (SF2.04 8.4.3, 50 cents at pressure 127)."""
    x = mono(render_tsf("channel-pressure")[0])
    rate = RATE
    base_f = f0(seg(x, rate, 0.10, 0.45), rate)
    base_depth = depth_cents(pitch_series(seg(x, rate, 0.10, 0.45), rate))
    high = pitch_series(seg(x, rate, 0.60, 0.95), rate)   # pressure 100
    low = pitch_series(seg(x, rate, 1.10, 1.45), rate)    # pressure 20
    d_high, d_low = depth_cents(high), depth_cents(low)
    parsed = abs(cents_between(A4, base_f)) <= 30.0
    ok = parsed and base_depth < 5.0 and d_high >= 15.0 and d_low <= max(5.0, 0.6 * d_high)
    return ok, ("pitch %.1f Hz (%s); vibrato depth %.1f / %.1f / %.1f cents "
                "(before / pressure 100 / pressure 20)"
                % (base_f, "parse ok" if parsed else "PARSE WRONG",
                   base_depth, d_high, d_low))


def c_cc121_midsong():
    """2. cc121-midsong: CC121 resets controllers but not CC7 (RP-015)."""
    x = mono(render_tsf("cc121-midsong")[0])
    before = rms(seg(x, RATE, 0.08, 0.45))
    after = rms(seg(x, RATE, 1.08, 1.45))
    d = db_rel(after, before)
    return abs(d) <= 2.0, "level after CC121 %+.2f dB (expect 0 +/-2)" % d


def c_gs_variation_bank():
    """3. gs-variation-bank: CC0=8, CC32=0, PC 24 selects the bank-8 preset,
    which the corpus font builds 300 cB (30 dB) quieter than bank 0."""
    x = mono(render_tsf("gs-variation-bank")[0])
    ref = mono(render_tsf("ref-bank0")[0])
    d = db_rel(rms(x), rms(ref))
    return -34.0 <= d <= -26.0, ("bank-8 level vs bank-0 reference %+.1f dB "
                                 "(expect -30 +/-4)" % d)


def _drum_kit_check(name):
    x = mono(render_tsf(name)[0])
    s = seg(x, RATE, 0.08, 0.45)
    f = f0(s, RATE)
    h = harmonic_ratio(s, RATE, f)
    is_drum = abs(cents_between(KEY38, f)) <= 25.0 and h > -20.0
    return is_drum, ("%.1f Hz (expect %.1f), 2nd/3rd harmonic %+.1f dB "
                     "(saw drum kit > -20 dB, sine < -40 dB)" % (f, KEY38, h))


def c_xg_drum_msb127():
    """4. xg-drum-msb127: XG mode, CC0=127 makes the channel play the drum kit
    (XG bank MSB 127)."""
    return _drum_kit_check("xg-drum-msb127")


def c_gs_rhythm_part():
    """5. gs-rhythm-part: DT1 40 1A 15 02 makes channel 11 (index 10) drums."""
    return _drum_kit_check("gs-rhythm-part")


def c_gs_reverb_macro():
    """6. gs-reverb-macro: `40 01 30 04` changes the reverb; the control write
    `40 11 01 05` must not change the render."""
    macro = mono(render_tsf("gs-reverb-macro")[0])
    base = mono(render_tsf("gs-reverb-macro-base")[0])
    ctrl = mono(render_tsf("gs-reverb-macro-ctrl")[0])
    d_macro = wave_diff(macro, base)
    d_ctrl = wave_diff(ctrl, base)
    ok = d_macro > 0.02 and d_ctrl < 0.005
    return ok, ("waveform change: macro %.3f (needs > 0.02), "
                "control %.4f (needs < 0.005)" % (d_macro, d_ctrl))


def c_gm_reset():
    """7. gm-reset: GM System On after CC7=40 restores the power-on CC7=100."""
    x = mono(render_tsf("gm-reset")[0])
    before = rms(seg(x, RATE, 0.08, 0.45))
    after = rms(seg(x, RATE, 1.08, 1.45))
    d = db_rel(after, before)
    return d > 3.0, "level after GM System On %+.1f dB (expect > +3)" % d


def c_modwheel_default_lfo():
    """8. modwheel-default-lfo: a preset without a FreqVibLFO generator gets
    the SF2.04 8.4.4 default modulator (CC1 -> vibrato pitch depth 50 cents)
    and the 8.176 Hz default LFO rate (SF2.04 8.1.3)."""
    x = mono(render_tsf("modwheel-default-lfo")[0])
    base = pitch_series(seg(x, RATE, 0.10, 0.45), RATE)
    mod = pitch_series(seg(x, RATE, 1.05, 1.45), RATE)   # CC1=127 at 1.0 s
    base_depth = depth_cents(base)
    depth = depth_cents(mod)
    vrate = vibrato_rate(mod)
    ok = base_depth < 5.0 and depth >= 20.0 and 4.0 <= vrate <= 12.0
    return ok, ("depth %.1f cents (expect ~50, needs >= 20), rate %.2f Hz "
                "(expect ~8.18), idle depth %.1f cents" % (depth, vrate, base_depth))


def c_retrigger_sustain():
    """9. retrigger-sustain: sustain on, the same key struck 16 times keeps at
    most 2 voices for that key (one sounding, one held by the pedal)."""
    _, _, stats = render_tsf("retrigger-sustain")
    peak = stats.get("peak_active_voices", -1.0)
    return 0.0 <= peak <= 2.0, "peak active voices %d (expect <= 2)" % int(peak)


def c_portamento():
    """10. portamento: CC65 on with CC5 glides; CC65 off does not; CC84 sets
    the glide start key."""
    # CC65 on: the second note starts at the previous key (60) and arrives at 64.
    x = mono(render_tsf("portamento")[0])
    start = f0(seg(x, RATE, 1.00, 1.08), RATE)
    end = f0(seg(x, RATE, 1.30, 1.48), RATE)
    start_cents = cents_between(KEY64, start)
    glide_ok = start_cents <= -200.0 and abs(cents_between(KEY64, end)) <= 20.0

    # CC65 off: the second note is at pitch immediately.
    y = mono(render_tsf("portamento-off")[0])
    off_start = f0(seg(y, RATE, 1.00, 1.08), RATE)
    off_ok = abs(cents_between(KEY64, off_start)) <= 25.0

    # CC84=55: the very first note glides up from key 55.
    z = mono(render_tsf("portamento-fromkey")[0])
    fk_start = f0(seg(z, RATE, 0.00, 0.08), RATE)
    fk_end = f0(seg(z, RATE, 1.00, 1.20), RATE)
    fk_ok = (abs(cents_between(KEY55, fk_start)) <= 150.0
             and abs(cents_between(KEY64, fk_end)) <= 20.0)

    reason = ("CC65 on: starts %+.0f cents from target %s; CC65 off: %+.0f cents %s; "
              "CC84=55: starts %.1f Hz (expect %.1f) %s"
              % (start_cents, "OK" if glide_ok else "NO GLIDE",
                 cents_between(KEY64, off_start), "OK" if off_ok else "WRONG",
                 fk_start, KEY55, "OK" if fk_ok else "NO GLIDE FROM 55"))
    return glide_ok and off_ok and fk_ok, reason


def _note_levels(x, starts, lead=0.08, dur=0.37):
    return [rms(seg(x, RATE, t + lead, t + lead + dur)) for t in starts]


def c_velocity_curve():
    """11. velocity-curve: velocities 127/64/32 give 0 / -11.9 / -23.9 dB."""
    x = mono(render_tsf("velocity-curve")[0])
    r = _note_levels(x, [0.0, 1.0, 2.0])
    d1, d2 = db_rel(r[1], r[0]), db_rel(r[2], r[0])
    ok = abs(d1 - (-11.9)) <= 1.0 and abs(d2 - (-23.9)) <= 1.5
    return ok, "velocity 64: %+.2f dB, 32: %+.2f dB (expect -11.9 / -23.9)" % (d1, d2)


def c_volume_curve():
    """12. volume-curve: CC7 127/100/64 gives 0 / -4.2 / -11.9 dB."""
    x = mono(render_tsf("volume-curve")[0])
    r = _note_levels(x, [0.0, 1.0, 2.0])
    d1, d2 = db_rel(r[1], r[0]), db_rel(r[2], r[0])
    ok = abs(d1 - (-4.2)) <= 1.0 and abs(d2 - (-11.9)) <= 1.5
    return ok, "CC7 100: %+.2f dB, 64: %+.2f dB (expect -4.2 / -11.9)" % (d1, d2)


def c_rpn_bend_range():
    """13. rpn-bend-range: RPN 0 = 12 gives a +/-12-semitone bend."""
    x = mono(render_tsf("rpn-bend-range")[0])
    a = f0(seg(x, RATE, 0.08, 0.45), RATE)
    b = f0(seg(x, RATE, 0.60, 0.98), RATE)
    c = cents_between(a, b)
    return abs(c - 1200.0) <= 25.0, ("bend %.1f Hz -> %.1f Hz = %+.0f cents "
                                     "(expect +1200)" % (a, b, c))


def c_gs_part_keyshift():
    """14. gs-part-keyshift: DT1 40 11 16 4C raises channel 1 by 12 semitones.
    Scored against the specification; FluidSynth 2.4.1 also ignores it."""
    x = mono(render_tsf("gs-part-keyshift")[0])
    f = f0(seg(x, RATE, 0.08, 0.45), RATE)
    return abs(cents_between(KEY72, f)) <= 20.0, ("%.1f Hz (expect %.1f)" % (f, KEY72))


def c_sysex_multibyte():
    """15. sysex-multibyte: one DT1 writing 40 01 33 and 34 must apply both
    (chorus rate/depth) -- measured as a change against the same song with no
    DT1 at all."""
    a = mono(render_tsf("sysex-multibyte")[0])
    b = mono(render_tsf("sysex-multibyte-base")[0])
    d = wave_diff(a, b)
    return d > 0.01, "wet waveform change vs no-DT1 baseline %.4f (needs > 0.01)" % d


def c_per_voice_sends():
    """16. per-voice-sends: channel 1 CC91=0 and channel 2 CC91=127 produce a
    wet tail only from channel 2 (D4 = 293.66 Hz)."""
    x = mono(render_tsf("per-voice-sends")[0])
    note = rms(seg(x, RATE, 0.08, 0.45))
    tail = seg(x, RATE, 1.25, 2.20)          # both notes are off by t = 1.0 s
    tail_level = db_rel(rms(tail), note)
    n = 1 << 16
    if len(tail) > 1024:
        spec = np.abs(np.fft.rfft(tail * np.hanning(len(tail)), n))
        freqs = np.fft.rfftfreq(n, 1.0 / RATE)
        m = freqs > 60.0
        peak = float(freqs[m][np.argmax(spec[m])])
    else:
        peak = 0.0
    tail_ok = tail_level > -40.0
    freq_ok = abs(cents_between(KEY62, peak)) <= 85.0
    return tail_ok and freq_ok, ("tail %.1f dB re note, peak %.1f Hz "
                                 "(expect %.1f Hz = channel 2 only)"
                                 % (tail_level, peak, KEY62))


CHECK_FUNCS = {
    "channel-pressure": c_channel_pressure,
    "cc121-midsong": c_cc121_midsong,
    "gs-variation-bank": c_gs_variation_bank,
    "xg-drum-msb127": c_xg_drum_msb127,
    "gs-rhythm-part": c_gs_rhythm_part,
    "gs-reverb-macro": c_gs_reverb_macro,
    "gm-reset": c_gm_reset,
    "modwheel-default-lfo": c_modwheel_default_lfo,
    "retrigger-sustain": c_retrigger_sustain,
    "portamento": c_portamento,
    "velocity-curve": c_velocity_curve,
    "volume-curve": c_volume_curve,
    "rpn-bend-range": c_rpn_bend_range,
    "gs-part-keyshift": c_gs_part_keyshift,
    "sysex-multibyte": c_sysex_multibyte,
    "per-voice-sends": c_per_voice_sends,
}


# ---------------------------------------------------------------------------
# Channel balance (dry, per-channel solo)
# ---------------------------------------------------------------------------

def channel_balance():
    """Solo-channel RMS within +/-1.5 dB of FluidSynth after matching the
    full-mix level. Both engines render the same solo SMF (Appendix D: a copy
    of the song with one channel's events plus all SysEx)."""
    tsf_full = rms(mono(render_tsf("balance", wet=False)[0]))
    fs_full = rms(mono(render_fs("balance", wet=False)[0]))
    gain = fs_full / (tsf_full + 1e-12)

    details = []
    passed = 0
    for ch in range(4):
        name = "balance-solo%d" % ch
        t = rms(mono(render_tsf(name, wet=False)[0])) * gain
        f = rms(mono(render_fs(name, wet=False)[0]))
        d = db_rel(t, f)
        ok = abs(d) <= 1.5
        passed += 1 if ok else 0
        details.append({"channel": ch + 1, "pass": bool(ok),
                        "delta_db": round(d, 2)})
    return passed / 4.0, details


# ---------------------------------------------------------------------------
# Pitch and timing
# ---------------------------------------------------------------------------

def pitch_timing():
    """Onset within +/-3 ms and steady pitch within +/-5 cents on tone.mid."""
    t = mono(render_tsf("tone", wet=False)[0])
    f = mono(render_fs("tone", wet=False)[0])

    pt = f0(seg(t, RATE, 0.25, 1.25), RATE)
    pf = f0(seg(f, RATE, 0.25, 1.25), RATE)
    if pt > 0 and pf > 0:
        c = cents_between(pf, pt)
        pitch_ok = abs(c) <= 5.0
        pitch_msg = "TSF %.2f Hz, FS %.2f Hz, %+.1f cents" % (pt, pf, c)
    else:
        pitch_ok = False
        pitch_msg = "pitch not tracked (TSF %.2f Hz, FS %.2f Hz)" % (pt, pf)

    def onset(x):
        head = seg(x, RATE, 0.0, 0.2)
        peak = float(np.max(np.abs(head))) if head.size else 0.0
        if peak <= 0:
            return -1
        hits = np.where(np.abs(head) > 0.02 * peak)[0]
        return int(hits[0]) if hits.size else -1

    ot, of = onset(t), onset(f)
    if ot >= 0 and of >= 0:
        delta_ms = (ot - of) * 1000.0 / RATE
        timing_ok = abs(delta_ms) <= 3.0
        timing_msg = "TSF onset %.2f ms, FS onset %.2f ms (%+.2f ms)" % (
            ot * 1000.0 / RATE, of * 1000.0 / RATE, delta_ms)
    else:
        timing_ok = False
        timing_msg = "onset not found (TSF %d, FS %d)" % (ot, of)

    return pitch_ok, timing_ok, {"pitch": pitch_msg, "timing": timing_msg}


# ---------------------------------------------------------------------------
# Timbre (per channel, 1/3-octave bands)
# ---------------------------------------------------------------------------

def timbre():
    centers = load_band_centers()
    details = []
    passed = 0
    for ch in range(4):
        name = "balance-solo%d" % ch
        t = mono(render_tsf(name, wet=False)[0])
        f = mono(render_fs(name, wet=False)[0])
        n = min(len(t), len(f))
        t, f = t[:n], f[:n]
        # level-match so the band shape is compared, not the gain curve
        g = rms(f) / (rms(t) + 1e-12)
        bt = band_levels(t * g, RATE, centers)
        bf = band_levels(f, RATE, centers)
        t_ref = max(bt) if bt else 0.0
        f_ref = max(bf) if bf else 0.0
        # Only bands that are audible in at least one of the two renders take
        # part: a band 40 dB below the channel's loudest band is a noise floor
        # (loop-seam residue vs FluidSynth's -95 dB floor), and scoring the
        # difference between two inaudible floors says nothing about timbre.
        diffs = [abs(db_rel(a, b)) for a, b in zip(bt, bf)
                 if (t_ref > 0 and a > 0.01 * t_ref)
                 or (f_ref > 0 and b > 0.01 * f_ref)]
        mean_diff = float(np.mean(diffs)) if diffs else 999.0
        ok = mean_diff <= 3.0
        passed += 1 if ok else 0
        details.append({"channel": ch + 1, "pass": bool(ok),
                        "mean_band_diff_db": round(mean_diff, 2)})
    return passed / 4.0, details


# ---------------------------------------------------------------------------
# Effects (wet)
# ---------------------------------------------------------------------------

def wet_dry_ratio():
    """Per-channel wet/dry ratio within +/-3 dB of FluidSynth."""
    details = []
    passed = 0
    for ch, name in ((1, "pvs-solo0"), (2, "pvs-solo1")):
        tw = rms(mono(render_tsf(name, wet=True)[0]))
        td = rms(mono(render_tsf(name, wet=False)[0]))
        fw = rms(mono(render_fs(name, wet=True)[0]))
        fd = rms(mono(render_fs(name, wet=False)[0]))
        rt = db_rel(tw, td)
        rf = db_rel(fw, fd)
        d = rt - rf
        ok = abs(d) <= 3.0
        passed += 1 if ok else 0
        details.append({"channel": ch, "pass": bool(ok),
                        "tsf_ratio_db": round(rt, 2),
                        "fs_ratio_db": round(rf, 2),
                        "delta_db": round(d, 2)})
    return passed / 2.0, details


def gs_macro_change():
    """A GS reverb macro must produce a measurable change."""
    macro = mono(render_tsf("gs-reverb-macro")[0])
    base = mono(render_tsf("gs-reverb-macro-base")[0])
    d = wave_diff(macro, base)
    return d > 0.02, "reverb macro waveform change %.4f (needs > 0.02)" % d


# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------

def compile_renderer():
    log("compiling tsfrender...")
    src = os.path.join(HERE, "tsfrender.c")
    out = os.path.join(HERE, "tsfrender")
    res = subprocess.run(
        ["cc", "-O2", "-Wall", "-Wextra", "-Werror", "-I" + REPO, src,
         "-o", out, "-lm"], capture_output=True, text=True)
    if res.returncode != 0:
        log("COMPILE FAILED:\n" + (res.stdout or "") + (res.stderr or ""))
        sys.exit(1)
    log("compile OK")


def build_corpus():
    log("building corpus...")
    res = subprocess.run([sys.executable, os.path.join(HERE, "make_corpus.py")],
                         capture_output=True, text=True)
    if res.returncode != 0:
        log("CORPUS FAILED:\n" + (res.stdout or "") + (res.stderr or ""))
        sys.exit(1)


def fluid_synth_version():
    res = subprocess.run("fluidsynth --version 2>/dev/null", shell=True,
                         capture_output=True, text=True)
    for line in (res.stdout or "").splitlines():
        if "." in line and "FluidSynth" in line or line.strip()[:1].isdigit():
            return line.strip()
    return "unknown"


def main():
    os.makedirs(WAV_DIR, exist_ok=True)
    compile_renderer()
    build_corpus()
    fs_ver = fluid_synth_version()

    log("running conformance checks...")
    checks = {}
    for name in CHECK_NAMES:
        try:
            ok, reason = CHECK_FUNCS[name]()
        except Exception as exc:          # a failed render is a failed check
            ok, reason = False, "harness error: %s" % exc
        checks[name] = {"pass": bool(ok), "reason": reason}
        log("  %-22s %s  %s" % (name, "PASS" if ok else "FAIL", reason))
    conf_pass = sum(1 for v in checks.values() if v["pass"])
    conf_frac = conf_pass / float(len(CHECK_NAMES))

    log("channel balance...")
    bal_frac, bal_details = channel_balance()
    log("pitch and timing...")
    pitch_ok, timing_ok, pt_details = pitch_timing()
    pt_frac = (0.5 if pitch_ok else 0.0) + (0.5 if timing_ok else 0.0)
    log("timbre...")
    tb_frac, tb_details = timbre()
    log("effects...")
    wd_frac, wd_details = wet_dry_ratio()
    macro_ok, macro_msg = gs_macro_change()
    ef_frac = 0.5 * wd_frac + (0.5 if macro_ok else 0.0)

    score = (0.40 * conf_frac + 0.25 * bal_frac + 0.15 * pt_frac
             + 0.10 * tb_frac + 0.10 * ef_frac) * 100.0

    def frac(x):
        return float(np.round(float(x), 4))

    report = {
        "fluidSynthVersion": fs_ver,
        "font": "test-font.sf2 (generated by make_corpus.py, in-repo)",
        "privateDirUsed": bool(os.environ.get("AB_PRIVATE_DIR")),
        "sampleRate": RATE,
        "score": round(score, 2),
        "categories": {
            "conformance": {"weight": 0.40, "pass": frac(conf_frac),
                            "passed": conf_pass, "total": len(CHECK_NAMES)},
            "channelBalance": {"weight": 0.25, "pass": frac(bal_frac),
                               "details": bal_details},
            "pitchTiming": {"weight": 0.15, "pass": frac(pt_frac),
                            "pitch": bool(pitch_ok), "timing": bool(timing_ok),
                            "details": pt_details},
            "timbre": {"weight": 0.10, "pass": frac(tb_frac),
                       "details": tb_details},
            "effects": {"weight": 0.10, "pass": frac(ef_frac),
                        "wetDryDetails": wd_details,
                        "gsMacro": {"pass": bool(macro_ok), "reason": macro_msg}},
        },
        "checks": checks,
    }

    def pct(x):
        return "%.0f%%" % (100.0 * x)

    md = []
    md.append("# E1 A/B parity report: TinySoundFont vs FluidSynth")
    md.append("")
    md.append("- FluidSynth: `%s`" % fs_ver)
    md.append("- Font: `test-font.sf2` (generated in Python by "
              "`tools/ab/make_corpus.py`; bank 0 sine/saw, bank 8 "
              "attenuated, bank 128 drum kit)")
    md.append("- Render: %d Hz, TSF `-9 dB` / FluidSynth `-g 0.2`, dry first "
              "then wet, per-channel solo renders" % RATE)
    md.append("- Private songs (`AB_PRIVATE_DIR`): %s"
              % ("yes" if report["privateDirUsed"] else "no"))
    md.append("")
    md.append("## Weighted parity score: %.2f%%" % score)
    md.append("")
    md.append("| Category | Weight | Pass | Score contribution |")
    md.append("|---|---|---|---|")
    md.append("| Conformance | 40%% | %d/%d checks | %.2f |"
              % (conf_pass, len(CHECK_NAMES), 40.0 * conf_frac))
    md.append("| Channel balance (dry) | 25%% | %s | %.2f |"
              % (pct(bal_frac), 25.0 * bal_frac))
    md.append("| Pitch and timing | 15%% | %s (pitch %s, timing %s) | %.2f |"
              % (pct(pt_frac), "ok" if pitch_ok else "FAIL",
                 "ok" if timing_ok else "FAIL", 15.0 * pt_frac))
    md.append("| Timbre | 10%% | %s | %.2f |"
              % (pct(tb_frac), 10.0 * tb_frac))
    md.append("| Effects (wet) | 10%% | %s | %.2f |"
              % (pct(ef_frac), 10.0 * ef_frac))
    md.append("")
    md.append("## Conformance (Appendix D)")
    md.append("")
    md.append("| Check | Result | Measurement |")
    md.append("|---|---|---|")
    for name in CHECK_NAMES:
        v = checks[name]
        md.append("| %s | %s | %s |"
                  % (name, "PASS" if v["pass"] else "FAIL",
                     v["reason"].replace("|", "/")))
    md.append("")
    md.append("## Channel balance (dry, solo channel vs FluidSynth)")
    md.append("")
    md.append("| Channel | Result | Delta |")
    md.append("|---|---|---|")
    for d in bal_details:
        md.append("| %d | %s | %+.2f dB |"
                  % (d["channel"], "PASS" if d["pass"] else "FAIL",
                     d["delta_db"]))
    md.append("")
    md.append("## Pitch and timing (tone.mid)")
    md.append("")
    md.append("- Pitch: %s" % pt_details["pitch"])
    md.append("- Onset: %s" % pt_details["timing"])
    md.append("")
    md.append("## Timbre (per channel, mean 1/3-octave band difference)")
    md.append("")
    md.append("| Channel | Result | Mean band difference |")
    md.append("|---|---|---|")
    for d in tb_details:
        md.append("| %d | %s | %.2f dB |"
                  % (d["channel"], "PASS" if d["pass"] else "FAIL",
                     d["mean_band_diff_db"]))
    md.append("")
    md.append("## Effects (wet vs dry, per channel)")
    md.append("")
    md.append("| Channel | Result | TSF wet/dry | FluidSynth wet/dry | Delta |")
    md.append("|---|---|---|---|---|")
    for d in wd_details:
        md.append("| %d | %s | %+.2f dB | %+.2f dB | %+.2f dB |"
                  % (d["channel"], "PASS" if d["pass"] else "FAIL",
                     d["tsf_ratio_db"], d["fs_ratio_db"], d["delta_db"]))
    md.append("")
    md.append("- GS reverb macro: %s (%s)"
              % ("PASS" if macro_ok else "FAIL", macro_msg))
    md.append("")
    md.append("## Notes")
    md.append("")
    md.append("- A check that fails is an engine gap measured against the "
              "specification, not a harness error: the conformance table "
              "names the measurement for each one.")
    md.append("- `gs-part-keyshift` is scored against the GS specification; "
              "FluidSynth 2.4.1 also ignores that message.")
    md.append("- `gs-rhythm-part`, `gs-part-keyshift`, `gs-reverb-macro` and "
              "`sysex-multibyte` all depend on GS DT1 SysEx that the engine "
              "must accept first.")
    md.append("")

    with open(os.path.join(OUT_DIR, "ab-report.md"), "w") as f:
        f.write("\n".join(md))
    with open(os.path.join(OUT_DIR, "ab-report.json"), "w") as f:
        json.dump(report, f, indent=2)
        f.write("\n")

    log("score: %.2f%% (conformance %d/%d)" % (score, conf_pass, len(CHECK_NAMES)))
    log("report: %s" % os.path.join(OUT_DIR, "ab-report.md"))

    # Drop the intermediate renders; the corpus and the reports stay.
    for f in os.listdir(WAV_DIR):
        try:
            os.remove(os.path.join(WAV_DIR, f))
        except OSError:
            pass


if __name__ == "__main__":
    main()
