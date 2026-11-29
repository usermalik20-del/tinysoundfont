/* Focused owner-thread controller regressions; no device timing claims. */
#include <assert.h>
#include <stdio.h>
#include <math.h>
#define TSF_IMPLEMENTATION
#include "../tsf.h"

static struct tsf_voice* note(tsf* f, int key) {
    assert(tsf_channel_note_on(f, 0, key, 0.8f));
    for (int i = 0; i < f->voiceNum; ++i)
        if (f->voices[i].playingPreset != -1 && f->voices[i].playingKey == key)
            return &f->voices[i];
    assert(0); return NULL;
}
static void file_modulators(void) {
    /* Minimal decoded hydra: one preset/instrument/sample, distinct pmod/imod
     * sources so neither record can be confused with the default vibrato pair. */
    struct tsf_hydra_phdr ph[2] = {{0}};
    struct tsf_hydra_pbag pb[2] = {{0, 0}, {1, 1}};
    struct tsf_hydra_pgen pg[1] = {{0}};
    struct tsf_hydra_pmod pm[1] = {{0x82, 6, 123, 0, 0}};
    struct tsf_hydra_inst in[2] = {{0}};
    struct tsf_hydra_ibag ib[2] = {{0, 0}, {1, 1}};
    struct tsf_hydra_igen ig[1] = {{0}};
    struct tsf_hydra_imod im[1] = {{0x83, 6, 234, 0, 0}};
    struct tsf_hydra_shdr sh[2] = {{0}};
    struct tsf_hydra h;
    TSF_MEMSET(&h, 0, sizeof(h));
    ph[1].presetBagNdx = 1; in[1].instBagNdx = 1;
    pg[0].genOper = 41; ig[0].genOper = 53;
    sh[0].end = 100; sh[0].sampleRate = 44100; sh[0].originalPitch = 60;
    h.phdrs = ph; h.phdrNum = 2; h.pbags = pb; h.pbagNum = 2;
    h.pgens = pg; h.pgenNum = 1; h.pmods = pm; h.pmodNum = 1;
    h.insts = in; h.instNum = 2; h.ibags = ib; h.ibagNum = 2;
    h.igens = ig; h.igenNum = 1; h.imods = im; h.imodNum = 1;
    h.shdrs = sh; h.shdrNum = 2;
    tsf* f = (tsf*)TSF_MALLOC(sizeof(tsf));
    assert(f); TSF_MEMSET(f, 0, sizeof(*f));
    assert(tsf_load_presets(f, &h, 128));
    assert(f->presetNum == 1 && f->presets[0].regionNum == 1);
    struct tsf_region* r = &f->presets[0].regions[0];
    int found = 0;
    for (int i = 0; i < r->modulatorNum; ++i) {
        struct tsf_modulator* m = &r->modulators[i];
        if (m->srcOper == 0x82) { assert(m->amount == 123); found |= 1; }
        if (m->srcOper == 0x83) { assert(m->amount == 234); found |= 2; }
    }
    assert(found == 3);
    assert(tsf_channel_set_presetindex(f, 0, 0));
    struct tsf_voice voice; TSF_MEMSET(&voice, 0, sizeof(voice));
    voice.region = r; voice.playingChannel = 0;
    tsf_channel_midi_control(f, 0, 2, 127);
    tsf_channel_midi_control(f, 0, 3, 127);
    tsf_voice_apply_modulators(f, &voice, 1);
    assert(voice.modVibLfoToPitchDyn == 357 * (127 / 128.0f));
    tsf_close(f);
}

int main(int argc, char** argv) {
    file_modulators();
    assert(argc == 2);
    tsf* f = tsf_load_filename(argv[1]);
    assert(f && tsf_set_max_voices(f, 16));
    assert(tsf_channel_set_presetindex(f, 0, 0));
    struct tsf_voice* v = note(f, 60);
    tsf_channel_midi_control(f, 0, 1, 127);
    tsf_voice_apply_modulators(f, v, 1);
    assert(v->modVibLfoToPitchDyn == 50 * (127 / 128.0f));
    tsf_channel_midi_control(f, 0, 1, 0);
    tsf_channel_set_pressure(f, 0, 127);
    tsf_voice_apply_modulators(f, v, 1);
    assert(v->modVibLfoToPitchDyn == 50 * (127 / 128.0f));
    tsf_channel_set_pressure(f, 0, 0);
    tsf_voice_apply_modulators(f, v, 1);
    assert(v->modVibLfoToPitchDyn == 0);
    tsf_channel_midi_control(f, 0, 64, 127);
    tsf_channel_note_off(f, 0, 60);
    assert(v->heldSustain && v->ampenv.segment < TSF_SEGMENT_RELEASE);
    tsf_channel_set_pitchwheel(f, 0, 16383);
    tsf_channel_set_pressure(f, 0, 127);
    tsf_channel_midi_control(f, 0, 1, 127);
    tsf_channel_midi_control(f, 0, 121, 0);
    assert(tsf_channel_get_pitchwheel(f, 0) == 8192);
    assert(tsf_channel_get_pressure(f, 0) == 0);
    assert(f->channels->channels[0].cc[1] == 0);
    assert(!f->channels->channels[0].sustain);
    assert(v->ampenv.segment >= TSF_SEGMENT_RELEASE);
    v = note(f, 61);
    double center = v->pitchInputTimecents;
    tsf_channel_set_pitchwheel(f, 0, 0);
    assert(v->pitchInputTimecents != center);
    tsf_channel_set_pitchwheel(f, 0, 8192);
    assert(v->pitchInputTimecents == center);
    tsf_channel_midi_control(f, 0, 91, 127);
    tsf_channel_midi_control(f, 0, 93, 127);
    assert(tsf_channel_get_reverb(f, 0) == 1 && tsf_channel_get_chorus(f, 0) == 1);
    tsf_channel_midi_control(f, 0, 123, 0);
    assert(v->ampenv.segment >= TSF_SEGMENT_RELEASE);
    float out[512];
    for (int n = 0; n < 2000; ++n) tsf_render_float(f, out, 256, 0);
    assert(tsf_active_voice_count(f) == 0);
    for (int i = 0; i < 512; ++i) assert(isfinite(out[i]));
    tsf_close(f);
    puts("CONTROLLER TESTS PASSED");
    return 0;
}
