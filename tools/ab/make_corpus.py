#!/usr/bin/env python3
"""Deterministic corpus builder for the A/B parity harness.

Writes, into out/corpus/:
  - test-font.sf2  : a tiny, licence-free SoundFont built entirely in Python
                     (sine + saw samples; presets at bank 0, bank 8 and
                     bank 128 drums; one preset with no FreqVibLFO generator;
                     one instrument with an InitialAttenuation generator).
  - 16 SMF files, one per Appendix D conformance check, plus balance.mid.

Everything here is stdlib-only and deterministic: no randomness, no
timestamps, no time-of-day in any output byte.
"""

import math
import os
import struct

# ---------------------------------------------------------------------------
# MIDI
# ---------------------------------------------------------------------------

def _vlq(value):
    """Encode a MIDI variable-length quantity."""
    out = bytearray([value & 0x7F])
    value >>= 7
    while value:
        out.append(0x80 | (value & 0x7F))
        value >>= 7
    out.reverse()
    return bytes(out)


def write_midi(path, tracks, division=480, tempo_bpm=120):
    """Write a standard SMF.

    tracks: list of lists of (delta_ticks, status, data_list). The type-0
    writer is used when only one track is given; multi-track uses type 1.
    The header division is a 2-byte big-endian field (MIDI spec) -- a bug in
    an earlier attempt packed it as 4 bytes and every file was rejected.
    A status of None means "running status": the previous status byte is
    omitted, as SMF allows for repeated channel messages.
    """
    body_bytes = 60_000_000 // tempo_bpm

    def serialize(events):
        out = bytearray()
        out += _vlq(0)
        out += bytes([0xFF, 0x51, 0x03])
        out += body_bytes.to_bytes(3, "big")
        running = 0
        for delta, status, data in events:
            out += _vlq(delta)
            if status is None:
                status = running
            else:
                out.append(status)
            if not (0x80 <= status < 0xF0):
                running = status
            if status == 0xF0:
                # SMF: F0 is followed by a VLQ byte count and the payload
                # (which ends with F7). Writing the raw bytes without the
                # length makes FluidSynth drop the event and abort.
                out += _vlq(len(data))
            out += bytes(data)
        out += _vlq(0)
        out += bytes([0xFF, 0x2F, 0x00])
        return bytes(out)

    track_chunks = [serialize(events) for events in tracks]
    track_kind = 0 if len(track_chunks) == 1 else 1

    header = bytearray(b"MThd")
    header += struct.pack(">I", 6)
    header += struct.pack(">H", track_kind)
    header += struct.pack(">H", len(track_chunks))
    header += struct.pack(">H", division)
    for tr in track_chunks:
        header += b"MTrk"
        header += struct.pack(">I", len(tr))
        header += tr
    with open(path, "wb") as f:
        f.write(header)


# ---------------------------------------------------------------------------
# SF2
# ---------------------------------------------------------------------------

def _chunk(fourcc, data):
    # RIFF chunks are word-aligned (pad with one zero byte if odd).
    if len(data) & 1:
        data += b"\x00"
    return fourcc + struct.pack("<I", len(data)) + data


def _build_sf2():
    sr = 44100
    n = 4410  # 0.1 s

    def sine(freq):
        return [int(32000 * math.sin(2.0 * math.pi * freq * i / sr))
                for i in range(n)]

    def saw(freq):
        out = []
        for i in range(n):
            ph = (freq * i / sr) % 1.0
            out.append(int(32000 * (2.0 * ph - 1.0)))
        return out

    s0 = sine(440.0)          # bank0 prog0 sine
    s1 = saw(440.0)           # bank0 prog1 saw
    s2 = sine(440.0)          # bank8 prog24 sine
    s3 = saw(440.0)           # bank128 drum kit sample (harmonically rich)
    s4 = sine(440.0)          # spare sample
    samples = [s0, s1, s2, s3, s4]

    # SF2.04 section 5.2: the smpl chunk starts with 46 zero-valued sample
    # points (the first 8 are a listening gap). FluidSynth refuses fonts whose
    # sample data does not start there, so keep the prefix and offset every
    # sample header past it.
    pcm = bytearray(46 * 2)
    offsets = []
    for s in samples:
        offsets.append(len(pcm) // 2)  # in sample frames
        pcm += struct.pack("<%dh" % len(s), *s)
    pcm_end = len(pcm) // 2

    # --- sdta / smpl ---
    sdta = _chunk(b"smpl", bytes(pcm))

    # --- sample headers (shdr): 46 bytes each + terminal ---
    # name(20) start(4) end(4) startloop(4) endloop(4) rate(4) origPitch(1)
    # pitchCorr(1) link(2) type(2)
    shdr = bytearray()
    for i, (off, s) in enumerate(zip(offsets, samples)):
        name = ("smp%02d" % i).encode().ljust(20, b"\x00")
        end = off + len(s)
        shdr += name
        shdr += struct.pack("<IIII", off, end, off, end)
        shdr += struct.pack("<I", sr)
        shdr += bytes([60, 0])          # origPitch C4, no correction
        shdr += struct.pack("<HH", 0, 1)  # no link, monoSample
    shdr += bytes(46)  # terminal

    # --- instrument headers (inst): 22 bytes each + terminal ---
    # name(20) instBagNdx(2)
    # 5 instruments, each with exactly 1 zone.
    inst = bytearray()
    for i in range(5):
        inst += ("inst%02d" % i).encode().ljust(20, b"\x00")
        inst += struct.pack("<H", i)
    # Terminal record: the spec requires its instBagNdx to be the total
    # instrument bag count (5 = one bag per zone); FluidSynth derives each
    # instrument's zone count from these indices and rejects a mismatch.
    inst += b"EOI".ljust(20, b"\x00") + struct.pack("<H", 5)

    # --- instrument generators (igen): 4 bytes each ---
    # genOper(2) amount(2). Instrument i -> sample i via GenSampleID (53).
    # Instrument 2 (the attenuation-gen one) also sets InitialAttenuation(48).
    # Gen indices run [0,1,2,4,5,6] so inst2 has gens {2,3}.
    igen = bytearray()
    # SF2.04 section 7.9: generators inside a zone must be in ascending
    # order and GenSampleID (53) must come last in an instrument zone, so
    # inst2 lists InitialAttenuation (48) before its sample id.
    # SampleModes (54) = 1 means "loop continuously": the 0.1 s sample is
    # exactly 44 periods of its 440 Hz wave, so looping the whole sample
    # sustains the note until note-off, as a real instrument does.
    LOOP = struct.pack("<HH", 54, 1)
    igen += LOOP + struct.pack("<HH", 53, 0)  # gen0/1: inst0 -> sample0
    igen += LOOP + struct.pack("<HH", 53, 1)  # gen2/3: inst1 -> sample1
    igen += struct.pack("<HH", 48, 300)  # gen4: inst2 InitialAttenuation 30 dB
    igen += LOOP + struct.pack("<HH", 53, 2)  # gen5/6: inst2 -> sample2
    igen += LOOP + struct.pack("<HH", 53, 3)  # gen7/8: inst3 -> sample3
    igen += LOOP + struct.pack("<HH", 53, 4)  # gen9/10: inst4 -> sample4
    igen += bytes(4)  # terminal gen11

    # --- instrument bags (ibag): 4 bytes each + terminal ---
    # instGenNdx(2) instModNdx(2). inst2 starts at gen2 and its gens end at
    # gen4 (the start of inst3), which covers both {53,2} and {48,300}.
    ibag = bytearray()
    for ndx in (0, 2, 4, 7, 9, 11):
        ibag += struct.pack("<HH", ndx, 0)
    # 6 bags (5 instruments + terminal).

    # --- instrument modulators (imod): none, terminal only ---
    imod = bytes(10)

    # --- preset headers (phdr): 38 bytes each + terminal ---
    # name(20) preset(2) bank(2) presetBagNdx(2) library(4) genre(4) morph(4)
    # Sorted by (bank, preset) so the loader's phdr[1] range logic works.
    preset_bags = [(0, 0), (0, 1), (0, 2), (8, 24), (128, 0)]
    phdr = bytearray()
    for i, (bank, prog) in enumerate(preset_bags):
        phdr += ("prs%02d" % i).encode().ljust(20, b"\x00")
        phdr += struct.pack("<HHHIII", prog, bank, i, 0, 0, 0)
    # Terminal record: presetBagNdx must be the total pbag count (5).
    phdr += b"EOP".ljust(20, b"\x00") + struct.pack("<HHHIII", 0, 0, 5, 0, 0, 0)

    # --- preset bags (pbag): 4 bytes each + terminal ---
    pbag = bytearray()
    for i in range(5):
        pbag += struct.pack("<HH", i, 0)  # gen index == i (1 gen each)
    pbag += struct.pack("<HH", 5, 0)  # terminal: gen index = total gen count

    # --- preset modulators (pmod): terminal only ---
    pmod = bytes(10)

    # --- preset generators (pgen): 4 bytes each ---
    # preset i -> instrument i via GenInstrument (41).
    pgen = bytearray()
    # bank 0 prog 0 -> sine, bank 0 prog 1 -> saw, bank 0 prog 2 -> the
    # attenuated sine, bank 8 prog 24 -> the same attenuated preset (so a
    # working bank select is audible as a ~30 dB level drop), bank 128
    # prog 0 -> the drum kit (instrument 3), which sounds the saw sample so a
    # drum channel is recognisable by its harmonics.
    for inst_idx in (0, 1, 2, 2, 3):
        pgen += struct.pack("<HH", 41, inst_idx)
    pgen += bytes(4)  # terminal

    pdta = bytearray()
    pdta += _chunk(b"phdr", bytes(phdr))
    pdta += _chunk(b"pbag", bytes(pbag))
    pdta += _chunk(b"pmod", pmod)
    pdta += _chunk(b"pgen", bytes(pgen))
    pdta += _chunk(b"inst", bytes(inst))
    pdta += _chunk(b"ibag", bytes(ibag))
    pdta += _chunk(b"imod", imod)
    pdta += _chunk(b"igen", bytes(igen))
    pdta += _chunk(b"shdr", bytes(shdr))

    # --- INFO chunk (SF2.04 section 5.1) ---
    # FluidSynth's loader requires the INFO LIST (it is the first chunk after
    # "sfbk" and carries the format revision in ifil); without it the font is
    # rejected outright. Every string here is fixed, so the output stays
    # byte-for-byte deterministic.
    def _info_text(tag, text):
        data = text.encode("ascii") + b"\x00"
        return _chunk(tag, data)

    info = bytearray()
    info += b"INFO"
    info += _chunk(b"ifil", struct.pack("<HH", 2, 1))   # SF2 revision 2.01
    info += _info_text(b"INAM", "TinySoundFont A/B test font")
    info += _info_text(b"ISFT", "make_corpus.py")
    info += _info_text(b"ICMT", "Synthetic sine/saw font for the E1 A/B harness")
    info += _info_text(b"ICRD", "2024-01-01")
    list_info = _chunk(b"LIST", bytes(info))

    # --- RIFF / LIST / sfbk ---
    list_sdta = _chunk(b"LIST", b"sdta" + sdta)
    list_pdta = _chunk(b"LIST", b"pdta" + pdta)
    body = b"sfbk" + list_info + list_sdta + list_pdta
    riff = b"RIFF" + struct.pack("<I", len(body)) + body
    return riff


def write_font(path):
    with open(path, "wb") as f:
        f.write(_build_sf2())


# ---------------------------------------------------------------------------
# Appendix D corpus files
# ---------------------------------------------------------------------------

# Each check is a list of (delta_ticks, status, data_list). Channels are
# 0-based. The GS DT1 SysEx messages follow the spec's Appendix B encoding.

def _build_checks():
    q = 480  # one beat at PPQ=480 (0.5 s at 120 bpm)

    checks = {}

    # 1 channel-pressure: one data byte, drives channel pressure modulator.
    # The second pressure event uses running status (no status byte).
    checks["channel-pressure"] = [
        (0, 0xC0, [0]),
        (0, 0x90, [60, 90]),
        (q, 0xD0, [100]),
        (q, None, [20]),
        (q, 0x80, [60, 0]),
    ]

    # 2 cc121-midsong: CC7=64, CC121 must leave volume untouched.
    checks["cc121-midsong"] = [
        (0, 0xC0, [0]),
        (0, 0xB0, [7, 64]),
        (0, 0x90, [60, 90]),
        (q, 0x80, [60, 0]),
        (q, 0xB0, [121, 0]),
        (0, 0x90, [62, 90]),
        (q, 0x80, [62, 0]),
    ]

    # 3 gs-variation-bank: CC0=8, CC32=0, PC 24 -> bank-8 preset.
    checks["gs-variation-bank"] = [
        (0, 0xB0, [0, 8]),
        (0, 0xB0, [32, 0]),
        (0, 0xC0, [24]),
        (0, 0x90, [60, 90]),
        (q, 0x80, [60, 0]),
    ]

    # 4 xg-drum-msb127: channel 2 with CC0=127 (XG) plays the drum kit.
    checks["xg-drum-msb127"] = [
        (0, 0xF0, [0x43, 0x10, 0x4C, 0x00, 0x00, 0x7E, 0x00, 0xF7]),  # XG System On
        (0, 0xB1, [0, 127]),
        (0, 0xC1, [0]),
        (0, 0x91, [38, 100]),
        (q, 0x81, [38, 0]),
    ]

    # 5 gs-rhythm-part: DT1 40 1A 15 02 makes channel 11 (idx 10) drums.
    # address 40 1A 15, data 02, checksum: (128 - ((0x40+0x1A+0x15+0x02)&0x7F))&0x7F
    gs_rhythm = (128 - ((0x40 + 0x1A + 0x15 + 0x02) % 128)) % 128
    checks["gs-rhythm-part"] = [
        (0, 0xF0, [0x41, 0x00, 0x42, 0x12, 0x40, 0x1A, 0x15, 0x02, gs_rhythm, 0xF7]),
        (0, 0x9A, [38, 100]),
        (q, 0x8A, [38, 0]),
    ]

    # 6 gs-reverb-macro: 40 01 30 04 changes reverb; 40 11 01 05 does not.
    reverb_cks = (128 - ((0x40 + 0x01 + 0x30 + 0x04) % 128)) % 128
    checks["gs-reverb-macro"] = [
        (0, 0xC0, [0]),
        (0, 0xB0, [91, 120]),
        (0, 0x90, [60, 90]),
        (q, 0x80, [60, 0]),
        (q, 0xF0, [0x41, 0x00, 0x42, 0x12, 0x40, 0x01, 0x30, 0x04, reverb_cks, 0xF7]),
        (0, 0x90, [62, 90]),
        (q, 0x80, [62, 0]),
    ]

    # 7 gm-reset: GM System On restores CC7 to 100.
    checks["gm-reset"] = [
        (0, 0xC0, [0]),
        (0, 0xB0, [7, 40]),
        (0, 0x90, [60, 90]),
        (q, 0x80, [60, 0]),
        (q, 0xF0, [0x7E, 0x7F, 0x7F, 0x09, 0x01, 0xF7]),  # GM System On
        (0, 0x90, [62, 90]),
        (q, 0x80, [62, 0]),
    ]

    # 8 modwheel-default-lfo: preset 0 (no FreqVibLFO gen), CC1=127.
    checks["modwheel-default-lfo"] = [
        (0, 0xC0, [0]),
        (0, 0x90, [60, 90]),
        (q * 2, 0xB0, [1, 127]),
        (q, 0x80, [60, 0]),
    ]

    # 9 retrigger-sustain: sustain on, same key x4 -> at most 2 voices.
    rs = [(0, 0xC0, [0]), (0, 0xB0, [64, 127]), (0, 0x90, [60, 90])]
    for _ in range(15):
        rs.append((q, 0x90, [60, 90]))   # same key re-struck under sustain
    rs.append((q, 0x80, [60, 0]))
    rs.append((q, 0xB0, [64, 0]))
    checks["retrigger-sustain"] = rs

    # 10 portamento: CC65 on with CC5 glides the second note (60 -> 64).
    checks["portamento"] = [
        (0, 0xC0, [0]),
        (0, 0xB0, [65, 127]),
        (0, 0xB0, [5, 40]),
        (0, 0x90, [60, 90]),
        (q, 0x80, [60, 0]),
        (q, 0x90, [64, 90]),
        (q, 0x80, [64, 0]),
    ]

    # 11 velocity-curve: vel 127/64/32.
    checks["velocity-curve"] = [
        (0, 0xC0, [0]),
        (0, 0x90, [60, 127]), (q, 0x80, [60, 0]),
        (q, 0x90, [60, 64]), (q, 0x80, [60, 0]),
        (q, 0x90, [60, 32]), (q, 0x80, [60, 0]),
    ]

    # 12 volume-curve: CC7 127/100/64.
    checks["volume-curve"] = [
        (0, 0xC0, [0]),
        (0, 0xB0, [7, 127]), (0, 0x90, [60, 90]), (q, 0x80, [60, 0]),
        (q, 0xB0, [7, 100]), (0, 0x90, [60, 90]), (q, 0x80, [60, 0]),
        (q, 0xB0, [7, 64]), (0, 0x90, [60, 90]), (q, 0x80, [60, 0]),
    ]

    # 13 rpn-bend-range: RPN 0 = 12 -> +/-12 semitone bend. RP-015: RPN is
    # selected with CC101 (MSB) / CC100 (LSB); CC99/CC98 are NRPN.
    checks["rpn-bend-range"] = [
        (0, 0xC0, [0]),
        (0, 0xB0, [101, 0]),
        (0, 0xB0, [100, 0]),
        (0, 0xB0, [6, 12]),       # data entry MSB: 12 semitones
        (0, 0xB0, [38, 0]),       # data entry LSB: 0 cents
        (0, 0xB0, [101, 127]),    # RPN null
        (0, 0xB0, [100, 127]),
        (0, 0x90, [60, 90]),
        (q, 0xE0, [0x7F, 0x7F]),  # +max bend (16383)
        (q, 0x80, [60, 0]),
    ]

    # 14 gs-part-keyshift: 40 11 16 4C shifts channel 1 (idx 0) +12.
    shift_cks = (128 - ((0x40 + 0x11 + 0x16 + 0x4C) % 128)) % 128
    checks["gs-part-keyshift"] = [
        (0, 0xF0, [0x41, 0x00, 0x42, 0x12, 0x40, 0x11, 0x16, 0x4C, shift_cks, 0xF7]),
        (0, 0xC0, [0]),
        (0, 0x90, [60, 90]),
        (q, 0x80, [60, 0]),
    ]

    # 15 sysex-multibyte: one DT1 writes both 40 01 33 and 34 (chorus rate/depth).
    # address 40 01 33, data 0x32 0x40. sum = 40+01+33+32+40 = 0x125
    mb_sum = 0x40 + 0x01 + 0x33 + 0x32 + 0x40
    mb_cks = (128 - (mb_sum % 128)) % 128
    # CC91/CC93 to 127 first, so that a change to the chorus rate/depth
    # (40 01 33/34) is audible in the wet render.
    checks["sysex-multibyte"] = [
        (0, 0xC0, [0]),
        (0, 0xB0, [91, 127]),
        (0, 0xB0, [93, 127]),
        (0, 0xF0, [0x41, 0x00, 0x42, 0x12, 0x40, 0x01, 0x33, 0x32, 0x40, mb_cks, 0xF7]),
        (0, 0x90, [60, 90]),
        (q * 2, 0x80, [60, 0]),
    ]

    # 16 per-voice-sends: ch1 CC91=0, ch2 CC91=127 -> wet tail only from ch2.
    checks["per-voice-sends"] = [
        (0, 0xC0, [0]),
        (0, 0xC1, [0]),
        (0, 0xB0, [91, 0]),
        (0, 0xB1, [91, 127]),
        (0, 0x90, [60, 90]),
        (0, 0x91, [62, 90]),
        (q, 0x80, [60, 0]),
        (q, 0x81, [62, 0]),
    ]

    # balance.mid: four channels, one chord, for channel-balance scoring.
    balance = [
        (0, 0xC0, [0]), (0, 0xC1, [1]), (0, 0xC2, [0]), (0, 0xC3, [0]),
        (0, 0x90, [60, 90]),
        (0, 0x91, [64, 90]),
        (0, 0x92, [67, 90]),
        (0, 0x93, [72, 90]),
        (q * 4, 0x80, [60, 0]),
        (0, 0x81, [64, 0]),
        (0, 0x82, [67, 0]),
        (0, 0x83, [72, 0]),
    ]

    # tone.mid: the pitch/timing reference - one long, steady note with the
    # vibrato LFO idle (no CC1, no channel pressure).
    checks["tone"] = [
        (0, 0xC0, [0]),
        (0, 0xB0, [7, 100]),
        (0, 0x90, [60, 100]),
        (q * 4, 0x80, [60, 0]),
    ]
    return checks, balance


def _solo_events(events, ch):
    """A copy of the SMF with only channel `ch`'s channel events plus every
    SysEx and meta event (Appendix D: "Solo means a copy of the SMF with only
    one channel's events plus all SysEx").

    Deltas are relative, so the time of a dropped event is carried forward
    into the next kept one -- otherwise the surviving note-off would land on
    the note-on and the solo would be silent."""
    out = []
    pending = 0
    running = 0
    for delta, status, data in events:
        if status is None:
            status = running
        elif status < 0xF0:
            running = status
        if status >= 0xF0:
            keep = True
        else:
            keep = (status & 0x0F) == ch
        if keep:
            out.append((pending + delta, status, data))
            pending = 0
        else:
            pending += delta
    return out


def _reference_files(checks, balance):
    """Reference / control renders the scorer needs. Not conformance checks:
    they are the "same song without the feature" baselines each check is
    compared against, plus the per-channel solo files."""
    q = 480
    ref = {}

    # bank-0 reference for gs-variation-bank: identical except CC0=0, so the
    # only difference is which preset the (missing) bank 8 must select.
    ref["ref-bank0"] = [
        (0, 0xB0, [0, 0]),
        (0, 0xB0, [32, 0]),
        (0, 0xC0, [24]),
        (0, 0x90, [60, 90]),
        (q, 0x80, [60, 0]),
    ]

    # gs-reverb-macro baseline (notes only) and the control write that must
    # not change anything (40 11 01 05).
    macro_notes = [
        (0, 0xC0, [0]),
        (0, 0xB0, [91, 120]),
        (0, 0x90, [60, 90]),
        (q, 0x80, [60, 0]),
        (q, 0x90, [62, 90]),
        (q, 0x80, [62, 0]),
    ]
    ref["gs-reverb-macro-base"] = macro_notes
    ctrl_cks = (128 - ((0x40 + 0x11 + 0x01 + 0x05) % 128)) % 128
    ref["gs-reverb-macro-ctrl"] = [
        macro_notes[0], macro_notes[1], macro_notes[2], macro_notes[3],
        (0, 0xF0, [0x41, 0x00, 0x42, 0x12, 0x40, 0x11, 0x01, 0x05,
                   ctrl_cks, 0xF7]),
    ] + macro_notes[4:]

    # sysex-multibyte baseline: the same notes and sends, no DT1 at all.
    ref["sysex-multibyte-base"] = [
        (0, 0xC0, [0]),
        (0, 0xB0, [91, 127]),
        (0, 0xB0, [93, 127]),
        (0, 0x90, [60, 90]),
        (q * 2, 0x80, [60, 0]),
    ]

    # portamento controls: CC65 off must not glide; CC84 sets the glide start.
    ref["portamento-off"] = [
        (0, 0xC0, [0]),
        (0, 0xB0, [65, 0]),
        (0, 0xB0, [5, 40]),
        (0, 0x90, [60, 90]),
        (q, 0x80, [60, 0]),
        (q, 0x90, [64, 90]),
        (q, 0x80, [64, 0]),
    ]
    ref["portamento-fromkey"] = [
        (0, 0xC0, [0]),
        (0, 0xB0, [65, 127]),
        (0, 0xB0, [5, 40]),
        (0, 0xB0, [84, 55]),          # portamento control: glide from key 55
        (0, 0x90, [64, 90]),
        (q * 3, 0x80, [64, 0]),
    ]

    # per-channel solos for channel balance, timbre and the effect sends.
    for ch in range(4):
        ref["balance-solo%d" % ch] = _solo_events(balance, ch)
    ref["pvs-solo0"] = _solo_events(checks["per-voice-sends"], 0)
    ref["pvs-solo1"] = _solo_events(checks["per-voice-sends"], 1)
    return ref


def _default_out_dir():
    """out/corpus next to this script, never relative to the caller's cwd."""
    here = os.path.dirname(os.path.abspath(__file__))
    return os.path.join(here, "out", "corpus")


def generate_corpus(out_dir=None):
    if out_dir is None:
        out_dir = _default_out_dir()
    os.makedirs(out_dir, exist_ok=True)
    write_font(os.path.join(out_dir, "test-font.sf2"))
    checks, balance = _build_checks()
    for name, events in checks.items():
        write_midi(os.path.join(out_dir, name + ".mid"), [events])
    write_midi(os.path.join(out_dir, "balance.mid"), [balance])
    ref = _reference_files(checks, balance)
    for name, events in ref.items():
        write_midi(os.path.join(out_dir, name + ".mid"), [events])
    return out_dir


if __name__ == "__main__":
    import sys
    written = generate_corpus(sys.argv[1] if len(sys.argv) > 1 else None)
    print("corpus written to %s" % written)
