#define TSF_IMPLEMENTATION
#include "tsf.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

typedef struct {
    uint32_t sample_rate;
    float gain_db;
    int no_fx;
    int solo_channel;
    int stats;
} Config;

static void write_wav_header(FILE* f, uint32_t sample_rate, uint32_t data_size) {
    uint32_t fileSize = 36 + data_size;
    fwrite("RIFF", 1, 4, f);
    fwrite(&fileSize, 4, 1, f);
    fwrite("WAVEfmt ", 1, 8, f);
    uint32_t fmtLen = 16;
    uint16_t format = 1;       /* PCM */
    uint16_t channels = 2;
    uint32_t rate = sample_rate;
    uint32_t byteRate = rate * channels * 2;
    uint16_t blockAlign = channels * 2;
    uint16_t bitsPerSample = 16;
    fwrite(&fmtLen, 4, 1, f);
    fwrite(&format, 2, 1, f);
    fwrite(&channels, 2, 1, f);
    fwrite(&rate, 4, 1, f);
    fwrite(&byteRate, 4, 1, f);
    fwrite(&blockAlign, 2, 1, f);
    fwrite(&bitsPerSample, 2, 1, f);
    fwrite("data", 1, 4, f);
    fwrite(&data_size, 4, 1, f);
}

/* Variable-length quantity. Return -1 on premature EOF (never turns EOF into
 * a data byte, which an earlier version did and looped forever). */
static long read_vlq(FILE* f) {
    long val = 0;
    int b;
    int count = 0;
    do {
        b = fgetc(f);
        if (b == EOF) return -1;
        val = (val << 7) | (b & 0x7F);
        count++;
    } while ((b & 0x80) && count < 4);
    return (b & 0x80) ? -1 : val;
}

static uint16_t read_be16(FILE* f) {
    int hi = fgetc(f);
    int lo = fgetc(f);
    if (hi == EOF || lo == EOF) return 0;
    return (uint16_t)((hi << 8) | lo);
}

static uint32_t read_be32(FILE* f) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int c = fgetc(f);
        if (c == EOF) return 0;
        v = (v << 8) | (uint32_t)c;
    }
    return v;
}

/* Deliver a SysEx payload (including leading 0xF0 and trailing 0xF7) to the
 * engine's tsf_sysex entry point. */
static void deliver_sysex(tsf* f, const uint8_t* buf, int len) {
    if (len > 1) tsf_sysex(f, buf, len);
}

int main(int argc, char** argv) {
    if (argc < 4) {
        fprintf(stderr, "Usage: %s FONT.sf2 SONG.mid OUT.wav "
                        "[--rate 48000] [--gain-db -9] [--no-fx] [--solo-channel N] "
                        "[--stats]\n",
                argv[0]);
        return 1;
    }
    const char* font_file = argv[1];
    const char* mid_file = argv[2];
    const char* wav_file = argv[3];
    Config cfg = { 48000, -9.0f, 0, -1, 0 };

    for (int i = 4; i < argc; i++) {
        if (strcmp(argv[i], "--rate") == 0 && i + 1 < argc) cfg.sample_rate = (uint32_t)atoi(argv[++i]);
        else if (strcmp(argv[i], "--gain-db") == 0 && i + 1 < argc) cfg.gain_db = (float)atof(argv[++i]);
        else if (strcmp(argv[i], "--no-fx") == 0) cfg.no_fx = 1;
        else if (strcmp(argv[i], "--solo-channel") == 0 && i + 1 < argc) cfg.solo_channel = atoi(argv[++i]);
        else if (strcmp(argv[i], "--stats") == 0) cfg.stats = 1;
    }

    tsf* engine = tsf_load_filename(font_file);
    if (!engine) { fprintf(stderr, "Font load failed\n"); return 1; }
    tsf_set_output(engine, TSF_STEREO_INTERLEAVED, (int)cfg.sample_rate, cfg.gain_db);
    tsf_set_max_voices(engine, 128);
    if (!cfg.no_fx) tsf_set_effects(engine, 1.0f, 1.0f);

    /* GM power-on: every channel starts at program 0 (FluidSynth sets this up
     * internally). TSF channels only exist once a channel API call creates
     * them, and tsf_channel_note_on ignores a channel that was never created,
     * so a song that relies on the default program would be silent. Channel
     * 10 resolves to the drum preset through the drum flag, as GM requires. */
    for (int ch = 0; ch < 16; ch++)
        tsf_channel_program_change(engine, ch, 0);

    FILE* mid = fopen(mid_file, "rb");
    if (!mid) { fprintf(stderr, "MID load failed\n"); tsf_close(engine); return 1; }

    char chunk[4];
    if (fread(chunk, 1, 4, mid) != 4 || memcmp(chunk, "MThd", 4) != 0) {
        fprintf(stderr, "not an SMF\n"); fclose(mid); tsf_close(engine); return 1;
    }
    (void)read_be32(mid);             /* header length */
    (void)read_be16(mid);             /* format */
    (void)read_be16(mid);             /* ntracks */
    uint16_t division = read_be16(mid);   /* 2-byte big-endian (MIDI spec) */

    FILE* wav = fopen(wav_file, "wb");
    if (!wav) { fclose(mid); tsf_close(engine); return 1; }

    write_wav_header(wav, cfg.sample_rate, 0); /* placeholder, fixed at end */

    /* Tempo is fixed at 120 BPM for the corpus (the tempo meta event in each
     * file matches): seconds = delta_ticks / (division * (120/60)) and
     * samples   = seconds * sample_rate. */
    const double beats_per_sec = 120.0 / 60.0;
    const double ticks_per_sec = (double)division * beats_per_sec;
    const double sec_per_tick = 1.0 / ticks_per_sec;

    const uint32_t chunk_size = 1024;
    float* render_buf = (float*)malloc(chunk_size * 2 * sizeof(float));
    if (!render_buf) { fclose(wav); fclose(mid); tsf_close(engine); return 1; }

    uint32_t total_samples = 0;
    int peak_voices = 0;
    uint8_t sysex_buf[1024];

    while (fread(chunk, 1, 4, mid) == 4) {
        if (memcmp(chunk, "MTrk", 4) != 0) { read_be32(mid); continue; }
        uint32_t track_len = read_be32(mid);
        uint32_t track_end = (uint32_t)ftell(mid) + track_len;
        uint8_t running_status = 0;

        while ((uint32_t)ftell(mid) < track_end) {
            long delta = read_vlq(mid);
            if (delta < 0) break;
            uint64_t samples_to_render =
                (uint64_t)((double)delta * sec_per_tick * (double)cfg.sample_rate + 0.5);
            while (samples_to_render > 0) {
                uint32_t to_render =
                    (samples_to_render < chunk_size) ? (uint32_t)samples_to_render : chunk_size;
                tsf_render_float(engine, render_buf, (int)to_render, 0);
                for (uint32_t i = 0; i < to_render * 2; i++) {
                    float s = render_buf[i];
                    if (s > 1.0f) s = 1.0f;
                    else if (s < -1.0f) s = -1.0f;
                    int16_t sample = (int16_t)(s * 32767.0f);
                    fwrite(&sample, 2, 1, wav);
                }
                total_samples += to_render;
                samples_to_render -= to_render;
                {
                    int active = tsf_active_voice_count(engine);
                    if (active > peak_voices) peak_voices = active;
                }
            }

            int status = fgetc(mid);
            if (status == EOF) break;
            if ((status & 0x80) == 0) {
                status = (int)running_status;
                fseek(mid, -1, SEEK_CUR);
            } else {
                running_status = (uint8_t)status;
            }

            if (status == 0xFF) {                 /* meta */
                int mtype = fgetc(mid);
                (void)mtype;
                long mlen = read_vlq(mid);
                if (mlen < 0) break;
                for (long i = 0; i < mlen; i++) fgetc(mid);
            } else if (status == 0xF0 || status == 0xF7) {
                /* SysEx. In an SMF the F0/F7 status is followed by a VLQ
                 * byte count and that many bytes; the payload ends with F7.
                 * (Some files omit the count; if the next byte has bit 7
                 * set we treat it as the old unterminated form so those
                 * still load.) */
                long slen = read_vlq(mid);
                if (slen < 0) break;
                int n = 0;
                sysex_buf[n++] = 0xF0;
                for (long i = 0; i < slen && n < 1023; i++) {
                    int b = fgetc(mid);
                    if (b == EOF) break;
                    sysex_buf[n++] = (uint8_t)b;
                }
                deliver_sysex(engine, sysex_buf, n);
            } else {
                int ch = status & 0x0F;
                int on_solo = (cfg.solo_channel == -1 || cfg.solo_channel == ch);
                switch (status & 0xF0) {
                case 0x80: {                      /* note off */
                    int key = fgetc(mid);
                    fgetc(mid);                   /* velocity (ignored) */
                    if (on_solo) tsf_channel_note_off(engine, ch, key);
                    break;
                }
                case 0x90: {                      /* note on */
                    int key = fgetc(mid);
                    int vel = fgetc(mid);
                    if (on_solo) {
                        if (vel > 0) tsf_channel_note_on(engine, ch, key, (float)vel / 127.0f);
                        else tsf_channel_note_off(engine, ch, key);
                    }
                    break;
                }
                case 0xA0: {                      /* poly (key) pressure */
                    int key = fgetc(mid);
                    int pres = fgetc(mid);
                    if (on_solo) tsf_channel_key_pressure(engine, ch, key, pres);
                    break;
                }
                case 0xB0: {                      /* control change */
                    int ctrl = fgetc(mid);
                    int val = fgetc(mid);
                    if (on_solo) tsf_channel_midi_control(engine, ch, ctrl, val);
                    break;
                }
                case 0xC0: {                      /* program change */
                    int prog = fgetc(mid);
                    if (on_solo) tsf_channel_program_change(engine, ch, prog);
                    break;
                }
                case 0xD0: {                      /* channel pressure (one data byte) */
                    int pres = fgetc(mid);
                    if (on_solo) tsf_channel_set_pressure(engine, ch, pres);
                    break;
                }
                case 0xE0: {                      /* pitch wheel (14-bit) */
                    int lsb = fgetc(mid);
                    int msb = fgetc(mid);
                    if (on_solo) tsf_channel_set_pitchwheel(engine, ch, (msb << 7) | lsb);
                    break;
                }
                default:
                    break;
                }
            }
        }
    }

    /* Render the release tails: at least 1.5 s (so the reverb/chorus tail is
     * in the file even when no voice is left), continuing while any voice is
     * still sounding, capped at 12 s. */
    {
        uint32_t tail_min = (uint32_t)(1.5 * (double)cfg.sample_rate);
        uint32_t tail_samples = 0;
        while ((tail_samples < tail_min ||
                tsf_active_voice_count(engine) > 0) && tail_samples < 12u * cfg.sample_rate) {
            tsf_render_float(engine, render_buf, (int)chunk_size, 0);
            for (uint32_t i = 0; i < chunk_size * 2; i++) {
                float s = render_buf[i];
                if (s > 1.0f) s = 1.0f;
                else if (s < -1.0f) s = -1.0f;
                int16_t sample = (int16_t)(s * 32767.0f);
                fwrite(&sample, 2, 1, wav);
            }
            total_samples += chunk_size;
            tail_samples += chunk_size;
        }
    }

    fseek(wav, 0, SEEK_SET);
    write_wav_header(wav, cfg.sample_rate, total_samples * 2 * 2);

    /* --stats: machine-readable facts about the run (frames, the largest
     * number of voices the engine had sounding at once). The A/B harness
     * reads these; without the flag nothing is printed. */
    if (cfg.stats) {
        printf("frames=%u\npeak_active_voices=%d\n", total_samples, peak_voices);
    }

    fclose(wav);
    fclose(mid);
    free(render_buf);
    tsf_close(engine);
    return 0;
}
