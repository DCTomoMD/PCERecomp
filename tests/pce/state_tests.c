/*
 * Save state tests (runtime/pce/state.h), with a synthetic ROM and a synthetic disc: no game and no BIOS needed.
 *
 *  1. Fields: every byte of the console's structures is either brought back by a load or in the lists below
 *     (KEPT, SET, HOLE). A new field fails here until it is saved or listed. A new field small enough to fall in the
 *     padding between two others is caught by tests/pce/check_state_fields.py, which compares the names.
 *  2. Continuing: from a state, the image, the sound and the memory go on the same, in the same console and in another.
 *  3. Refusals: damaged, cut, other format, other BIOS, other disc: refused, and the console does not change.
 *  4. RAM write counters: after a load the recompiled code always checks its bytes again.
 *
 * Usage: state_tests [folder for the synthetic disc]
 * Exit code 0 = all passed.
 */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bios/hle.h"
#include "cd/cdrom.h"
#include "cpu/recomp_sig.h"
#include "pce/pce.h"
#include "pce/state.h"

static int g_fails;

#define CHECK(cond, ...)                              \
    do {                                              \
        if (!(cond)) {                                \
            printf("  FAILED (line %d): ", __LINE__); \
            printf(__VA_ARGS__);                      \
            printf("\n");                             \
            g_fails++;                                \
        }                                             \
    } while (0)

/* ---- 1. Fields ---- */

enum { SAVED, KEPT_BYTE, SET_BYTE, HOLE_BYTE };

typedef struct Map {
    const char *name;
    uint8_t *kind;
    size_t size;
} Map;

static void mark(Map *m, size_t from, size_t size, uint8_t kind)
{
    for (size_t i = from; i < from + size; i++)
        m->kind[i] = kind;
}

/* Bytes between two fields that follow each other: padding, always less than 8 bytes */
static void mark_hole(Map *m, size_t from, size_t to, int line)
{
    CHECK(to >= from && to - from < 8, "%s: %d bytes between two fields (listed on line %d): not padding", m->name,
          (int)(to - from), line);
    if (to > from)
        mark(m, from, to - from, HOLE_BYTE);
}

#define FIELD_SIZE(type, field) sizeof(((type *)0)->field)
#define FIELD_END(type, field) (offsetof(type, field) + FIELD_SIZE(type, field))
/* Not in the state: the load leaves what the console had */
#define KEPT(type, field) mark(m, base + offsetof(type, field), FIELD_SIZE(type, field), KEPT_BYTE)
/* Given a value by the load, checked apart (check_set_fields) */
#define SET(type, field) mark(m, base + offsetof(type, field), FIELD_SIZE(type, field), SET_BYTE)
/* Padding between two consecutive fields, and after the last one */
#define HOLE(type, field, next) mark_hole(m, base + FIELD_END(type, field), base + offsetof(type, next), __LINE__)
#define TAIL(type, field) mark_hole(m, base + FIELD_END(type, field), base + sizeof(type), __LINE__)

static void map_cpu(Map *m, size_t base)
{
    HOLE(HuC6280, p, pc);
    HOLE(HuC6280, speed, cycles);
    HOLE(HuC6280, irq_pending, irq_count);
    HOLE(HuC6280, irq_return_pc, instr_cycles);
    HOLE(HuC6280, hle_irq_req, ctx);
    KEPT(HuC6280, ctx);
    KEPT(HuC6280, read);
    KEPT(HuC6280, write);
    KEPT(HuC6280, vdc_write);
    KEPT(HuC6280, clock);
    KEPT(HuC6280, hook);
    TAIL(HuC6280, yield);
}

static void map_vce(Map *m, size_t base)
{
    HOLE(Vce, control, color_address);
    HOLE(Vce, color, speed);
    /* Only the first pixel_index dots (from the source console) are in the state */
    KEPT(Vce, buffer);
    KEPT(Vce, index_buffer);
    KEPT(Vce, frame_index);
    KEPT(Vce, frame);
    KEPT(Vce, frame_width);
    KEPT(Vce, frame_height);
    HOLE(Vce, frame_height, frame_count);
    HOLE(Vce, buffer, pixel_index);
    HOLE(Vce, frame_index, frame);
}

static void map_sprite(Map *m, size_t base)
{
    HOLE(VdcSprite, palette, data);
    TAIL(VdcSprite, data);
}

static void map_vdc(Map *m, size_t base)
{
    HOLE(Vdc, vram_openbus, pending_read);
    HOLE(Vdc, sat_transfer_pending, sat_copies);
    HOLE(Vdc, sat_copy_base, vram_transfer_pending);
    HOLE(Vdc, latched_cr, v_state);
    for (int i = 0; i < 128; i++)
        map_sprite(m, base + offsetof(Vdc, sprites) + (size_t)i * sizeof(VdcSprite));
    HOLE(Vdc, sprites, vce);
    KEPT(Vdc, vce);
    KEPT(Vdc, cpu);
    KEPT(Vdc, line_log);
    KEPT(Vdc, write_hook);
    KEPT(Vdc, write_hook_ctx);
}

static void map_channel(Map *m, size_t base)
{
    HOLE(PsgChannel, enabled, frequency);
    HOLE(PsgChannel, vol_right, gain_left);
    HOLE(PsgChannel, noise_enabled, noise_freq);
    KEPT(PsgChannel, output); /* sound of the frame in progress: empty between frames */
    TAIL(PsgChannel, right_sample);
}

static void map_psg(Map *m, size_t base)
{
    for (int i = 0; i < 6; i++)
        map_channel(m, base + offsetof(Psg, ch) + (size_t)i * sizeof(PsgChannel));
    HOLE(Psg, lfo_enabled, lfo_frequency);
    HOLE(Psg, lfo_control, elapsed_cycles);
    SET(Psg, buffer_index);
    KEPT(Psg, volume_lut); /* constant */
    HOLE(Psg, hpf_prev_output, sample_clock_counter);
    HOLE(Psg, cycle_counter, extra_clock);
    KEPT(Psg, extra_clock);
    KEPT(Psg, extra_sample);
    KEPT(Psg, extra_ctx);
    KEPT(Psg, sfx_channels);
    KEPT(Psg, sfx_ctx);
    KEPT(Psg, sfx_mask);
    SET(Psg, filter);
    HOLE(Psg, filter, sub_index);
    HOLE(Psg, sub_master, acc);
    KEPT(Psg, fir); /* constant */
    TAIL(Psg, fir);
}

static void map_pce(Map *m)
{
    size_t base = 0;
    map_cpu(m, offsetof(Pce, cpu));
    map_vce(m, offsetof(Pce, vce));
    map_vdc(m, offsetof(Pce, vdc));
    map_psg(m, offsetof(Pce, psg));
    HOLE(Pce, video_quiet, rom);
    KEPT(Pce, rom);
    KEPT(Pce, rom_size);
    KEPT(Pce, rom_crc32);
    HOLE(Pce, rom_crc32, rom_map);
    KEPT(Pce, rom_map);
    KEPT(Pce, region_japan); /* compared, as part of which console it is */
    KEPT(Pce, cd_attached);  /* the same */
    HOLE(Pce, cd_attached, timer_enabled);
    HOLE(Pce, timer_counter, timer_cycles);
    KEPT(Pce, audio);
    KEPT(Pce, audio_count);
    KEPT(Pce, mix);
    SET(Pce, ram_gen);
    KEPT(Pce, ram_epoch);
    HOLE(Pce, ram_epoch, cd);
    KEPT(Pce, cd);
    KEPT(Pce, cd_image);
    KEPT(Pce, coverage);
    KEPT(Pce, origin);
    KEPT(Pce, bios_profile);
    KEPT(Pce, hle);
    KEPT(Pce, hle_owned);
    HOLE(Pce, hle_owned, bios_reads);
    KEPT(Pce, bios_reads);
    KEPT(Pce, io_log);
    KEPT(Pce, on_instruction);
    KEPT(Pce, user);
    KEPT(Pce, game_patch);
    KEPT(Pce, recomp_lookup);
    KEPT(Pce, recomp_calls);      /* how this program ran, not the console */
    KEPT(Pce, interpreted_steps); /* the same */
    KEPT(Pce, interp_hist);
}

static void map_cdrom(Map *m)
{
    size_t base = 0;
    KEPT(CdRom, image);
    KEPT(CdRom, cpu);
    KEPT(CdRom, master_cycles);
    HOLE(CdRom, enabled_irqs, cdaudio_sample_toggle);
    HOLE(CdRom, cdaudio_sample, cdaudio_sample_last_clock);
    HOLE(CdRom, fader, fader_enabled);
    HOLE(CdRom, fader_fast, fader_start_cycles);
    KEPT(CdRom, fader_geargrafx); /* setting of the comparison tests */
    HOLE(CdRom, fader_geargrafx, scsi);
    TAIL(CdRom, unimplemented);

    base = offsetof(CdRom, scsi);
    KEPT(Scsi, cd);
    HOLE(Scsi, db, db_origin);
    HOLE(Scsi, signals, phase);
    HOLE(Scsi, data_bus_latch, current_sector);
    TAIL(Scsi, current_sector);

    base = offsetof(CdRom, audio);
    KEPT(CdAudio, cd);
    KEPT(CdAudio, buffer); /* sound of the frame in progress */
    SET(CdAudio, buffer_index);
    HOLE(CdAudio, buffer_index, played_samples);
    SET(CdAudio, pc_mute);
    KEPT(CdAudio, pc_hide);  /* setting */
    KEPT(CdAudio, pc_mutes); /* counts what the PC version did */
    HOLE(CdAudio, pc_mutes, pc_skip);
    SET(CdAudio, pc_skip);
    KEPT(CdAudio, pc_sector); /* unused without pc_sector_ok */
    KEPT(CdAudio, pc_sector_lba);
    SET(CdAudio, pc_sector_ok);
    TAIL(CdAudio, pc_sector_ok);

    base = offsetof(CdRom, adpcm);
    KEPT(Adpcm, cd);
    KEPT(Adpcm, step_delta); /* constant */
    KEPT(Adpcm, read_latency); /* constant */
    KEPT(Adpcm, write_latency); /* constant */
    HOLE(Adpcm, write_value, read_cycles);
    HOLE(Adpcm, sample_rate, cycles_per_sample);
    HOLE(Adpcm, dma, dma_cycles);
    HOLE(Adpcm, step_index, cycle_counter);
    KEPT(Adpcm, pc_filter); /* setting */
    HOLE(Adpcm, pc_filter, area);
    KEPT(Adpcm, lp_c1); /* constant */
    KEPT(Adpcm, lp_c2); /* constant */
    KEPT(Adpcm, lp_g); /* constant */
    KEPT(Adpcm, buffer); /* sound of the frame in progress */
    SET(Adpcm, buffer_index);
    HOLE(Adpcm, buffer_index, played_samples);
}

static void map_hle(Map *m)
{
    size_t base = 0;
    KEPT(Hle, fn);
    KEPT(Hle, calls); /* how this program ran */
    KEPT(Hle, synthetic); /* compared, as part of which console it is */
    HOLE(Hle, missing, bram_t);
    HOLE(Hle, ram_free, calls);
    TAIL(Hle, font_fa);
}

/* A console with everything in it (CD drive with a disc without files, C BIOS): only its data, it cannot run */
typedef struct Console {
    Pce *pce;
    CdRom *cd;
    CdImage *image;
    Hle *hle;
    uint8_t *rom;
} Console;

static void *zeroed(size_t size)
{
    void *p = calloc(1, size);
    if (!p) {
        printf("out of memory\n");
        exit(1);
    }
    return p;
}

static void fake_disc(CdImage *img, uint32_t data_sectors)
{
    memset(img, 0, sizeof(*img));
    img->track_count = 2;
    img->tracks[0].type = CD_TRACK_AUDIO;
    img->tracks[0].end_lba = 299;
    img->tracks[0].sector_count = 300;
    img->tracks[1].type = CD_TRACK_MODE1_2352;
    img->tracks[1].start_lba = 300;
    img->tracks[1].end_lba = 300 + data_sectors - 1;
    img->tracks[1].sector_count = data_sectors;
    img->sector_count = 300 + data_sectors;
}

static Console data_console(uint8_t pattern)
{
    Console c;
    c.pce = (Pce *)zeroed(sizeof(Pce));
    c.cd = (CdRom *)zeroed(sizeof(CdRom));
    c.image = (CdImage *)zeroed(sizeof(CdImage));
    c.hle = (Hle *)zeroed(sizeof(Hle));
    c.rom = (uint8_t *)zeroed(16);
    fake_disc(c.image, 1000);
    /* Every byte, padding included: what a load does not write is then visible */
    memset(c.pce, pattern, sizeof(Pce));
    memset(c.cd, pattern, sizeof(CdRom));
    memset(c.hle, pattern, sizeof(Hle));
    c.pce->rom = c.rom;
    c.pce->rom_size = 16;
    c.pce->rom_crc32 = 0x12345678;
    c.pce->region_japan = 1;
    c.pce->cd = c.cd;
    c.pce->cd_image = c.image;
    c.pce->hle = c.hle;
    c.cd->image = c.image;
    c.hle->synthetic = 1;
    return c;
}

static void data_console_free(Console *c)
{
    free(c->pce);
    free(c->cd);
    free(c->image);
    free(c->hle);
    free(c->rom);
}

/* The fields the load checks need values it accepts. n = 0 or 1: a different value in each console. */
static void valid_values(Console *c, int n)
{
    Pce *p = c->pce;
    p->cpu.speed = (uint8_t)n;
    p->vce.speed = n;
    p->vce.clock_divider = n ? 3 : 4;
    p->vce.color_address = (uint16_t)(10 + n);
    p->vce.hpos = 100 + n;
    p->vce.vpos = 200 + n;
    p->vce.pixel_x = 20 + n;
    p->vce.screen_start_x = 48 + n;
    p->vce.screen_end_x = 304 + n;
    p->vce.pixel_index = n ? 300 : 100;
    for (int i = 0; i < VCE_MAX_WIDTH * VCE_ACTIVE_LINES; i++)
        p->vce.index_buffer[i] = (uint16_t)(n ? VCE_PIXEL_BLACK : 5);
    p->vdc.sat_transfer_pending = (uint16_t)(30 + n);
    p->vdc.v_state = 1 + n;
    p->vdc.h_state = 2 + n;
    p->vdc.next_event = 3 + n;
    p->vdc.sprite_count = 7 + n;
    p->vdc.line_buffer_index = 40 + n;
    p->psg.ring_pos = 60 + n;
    p->psg.sub_index = (uint32_t)(2 + n);
    p->psg.cycle_counter = (uint32_t)(3 + n);
    p->psg.sample_clock_counter = 5000u + (uint32_t)n;
    p->psg.sub_clock_counter = 6000u + (uint32_t)n;
    p->psg.filter = 1; /* the same in both: another setting changes the rest of the filter (test_settings) */
    p->psg.lfo_frequency = (uint16_t)(8 + n);
    p->psg.buffer_index = n ? 0 : 6;
    for (int i = 0; i < 6; i++) {
        p->psg.ch[i].wave_index = (uint8_t)(12 + n);
        p->psg.ch[i].noise_freq = 64u + (uint32_t)n;
        p->psg.ch[i].frequency = (uint16_t)(0x100 + n);
    }
    CdRom *cd = c->cd;
    cd->fader_start_level = n ? 0.25 : 0.75;
    cd->scsi.phase = n ? SCSI_PHASE_DATA_IN : SCSI_PHASE_STATUS;
    cd->scsi.next_event = n ? SCSI_EVENT_SET_REQ_SIGNAL : SCSI_EVENT_SET_GOOD_STATUS;
    cd->scsi.command_size = 4 + n;
    cd->scsi.data_size = 2000u + (uint32_t)n;
    cd->scsi.data_offset = 1000u + (uint32_t)n;
    cd->scsi.current_sector = 700u + (uint32_t)n;
    cd->audio.state = n ? CD_AUDIO_PLAYING : CD_AUDIO_PAUSED;
    cd->audio.stop_event = n ? CD_AUDIO_STOP_EVENT_LOOP : CD_AUDIO_STOP_EVENT_IRQ;
    cd->audio.current_sample = 400u + (uint32_t)n;
    cd->audio.buffer_index = n ? 0 : 6;
    cd->adpcm.step_index = (uint8_t)(20 + n);
    cd->adpcm.buffer_index = n ? 0 : 6;
}

/* after = the console after the load; before = the same one before it; source = the one that was saved */
static void compare_bytes(const Map *m, const void *after, const void *before, const void *source)
{
    const uint8_t *a = (const uint8_t *)after, *b = (const uint8_t *)before, *s = (const uint8_t *)source;
    int reported = 0;
    for (size_t i = 0; i < m->size; i++) {
        const char *problem = NULL;
        if (m->kind[i] == SAVED && a[i] != s[i])
            problem = "not brought back by the load, and not in the lists of this test";
        else if ((m->kind[i] == KEPT_BYTE || m->kind[i] == HOLE_BYTE) && a[i] != b[i])
            problem = "changed by the load, but listed as kept";
        if (!problem)
            continue;
        size_t end = i;
        while (end < m->size && m->kind[end] == m->kind[i] && a[end] != (m->kind[i] == SAVED ? s[end] : b[end]))
            end++;
        if (reported++ < 10)
            CHECK(!problem, "%s, bytes %d to %d: %s", m->name, (int)i, (int)end - 1, problem);
        i = end;
    }
}

static void test_fields(void)
{
    printf("Fields\n");
    Console src = data_console(0xA5), dst = data_console(0x5A);
    valid_values(&src, 1);
    valid_values(&dst, 0);
    Pce *pce_before = (Pce *)zeroed(sizeof(Pce)), *pce_source = (Pce *)zeroed(sizeof(Pce));
    CdRom *cd_before = (CdRom *)zeroed(sizeof(CdRom));
    Hle *hle_before = (Hle *)zeroed(sizeof(Hle));
    memcpy(pce_before, dst.pce, sizeof(Pce));
    memcpy(cd_before, dst.cd, sizeof(CdRom));
    memcpy(hle_before, dst.hle, sizeof(Hle));
    memcpy(pce_source, src.pce, sizeof(Pce));

    uint8_t *data;
    size_t size;
    PceStateResult r = pce_state_save(src.pce, &data, &size);
    CHECK(r == PCE_STATE_OK, "save: %s", pce_state_message(r));
    CHECK(memcmp(pce_source, src.pce, sizeof(Pce)) == 0, "saving changed the console");
    r = pce_state_load(dst.pce, data, size, 0);
    CHECK(r == PCE_STATE_OK, "load: %s", pce_state_message(r));

    Map pce = {"Pce", (uint8_t *)zeroed(sizeof(Pce)), sizeof(Pce)};
    Map cd = {"CdRom", (uint8_t *)zeroed(sizeof(CdRom)), sizeof(CdRom)};
    Map hle = {"Hle", (uint8_t *)zeroed(sizeof(Hle)), sizeof(Hle)};
    map_pce(&pce);
    map_cdrom(&cd);
    map_hle(&hle);
    /* The part of the next image already drawn */
    size_t drawn = (size_t)src.pce->vce.pixel_index * 2;
    mark(&pce, offsetof(Pce, vce) + offsetof(Vce, buffer), drawn, SAVED);
    mark(&pce, offsetof(Pce, vce) + offsetof(Vce, index_buffer), drawn, SAVED);
    compare_bytes(&pce, dst.pce, pce_before, src.pce);
    compare_bytes(&cd, dst.cd, cd_before, src.cd);
    compare_bytes(&hle, dst.hle, hle_before, src.hle);

    /* SET */
    CHECK(dst.pce->psg.buffer_index == 0 && dst.cd->audio.buffer_index == 0 && dst.cd->adpcm.buffer_index == 0,
          "sound left over from the frame before the load");
    CHECK(dst.pce->psg.filter == 1, "chip filter setting changed");
    CHECK(dst.cd->audio.pc_mute == 0 && dst.cd->audio.pc_skip == 0 && dst.cd->audio.pc_sector_ok == 0,
          "the PC version's CD music position was not cleared");
    int wrong = 0;
    for (int i = 0; i < PCE_RAM_GEN_PAGES; i++)
        wrong += dst.pce->ram_gen[i] != pce_before->ram_gen[i] + 1;
    CHECK(wrong == 0, "%d RAM write counters did not go up by 1", wrong);

    /* The same fields written again give the same block */
    uint8_t *again;
    size_t again_size;
    r = pce_state_save(dst.pce, &again, &again_size);
    CHECK(r == PCE_STATE_OK && again_size == size && memcmp(again, data, size) == 0,
          "the state saved after the load is not the one loaded");
    printf("  state of %d bytes\n", (int)size);

    /* Only in the middle of a frame there is sound waiting */
    uint8_t *none;
    size_t none_size;
    int32_t *waiting[3] = {&src.pce->psg.buffer_index, &src.cd->audio.buffer_index, &src.cd->adpcm.buffer_index};
    for (int i = 0; i < 3; i++) {
        *waiting[i] = 2;
        CHECK(pce_state_save(src.pce, &none, &none_size) == PCE_STATE_NOT_FRAME_END && !none && !none_size,
              "saved in the middle of a frame (%d)", i);
        *waiting[i] = 0;
    }

    free(again);
    free(data);
    free(pce.kind);
    free(cd.kind);
    free(hle.kind);
    free(pce_before);
    free(pce_source);
    free(cd_before);
    free(hle_before);
    data_console_free(&src);
    data_console_free(&dst);
}

/* ---- A console that runs ---- */

/* A program that keeps every part busy: the background map and the palette written all the time, scrolling and the chip's
 * note changed at each VBlank, a counter changed by the timer. */
static void build_rom(uint8_t *rom)
{
    static const uint8_t start[] = {
        0x78, 0xD4, 0xD8, 0xA2, 0xFF, 0x9A,             /* SEI, CSH, CLD, LDX #$FF, TXS */
        0xA9, 0xFF, 0x53, 0x01, 0xA9, 0xF8, 0x53, 0x02, /* window 0 = hardware, window 1 = RAM */
        0x03, 0x0A, 0x13, 0x02, 0x23, 0x02,             /* VDC: HSR, HDR, VSR, VDR, VCR, MWR */
        0x03, 0x0B, 0x13, 0x1F, 0x23, 0x04,
        0x03, 0x0C, 0x13, 0x02, 0x23, 0x0D,
        0x03, 0x0D, 0x13, 0xEF, 0x23, 0x00,
        0x03, 0x0E, 0x13, 0x04, 0x23, 0x00,
        0x03, 0x09, 0x13, 0x10, 0x23, 0x00,
        0x03, 0x05, 0x13, 0x88, 0x23, 0x00,             /* CR: background on, VBlank interrupt */
        0x03, 0x02,                                     /* VRAM writes */
        0x9C, 0x00, 0x08,                               /* chip: STZ $0800 (channel 1) */
        0xA9, 0xFF, 0x8D, 0x01, 0x08, 0x8D, 0x05, 0x08, /* volumes */
        0xA9, 0x02, 0x8D, 0x03, 0x08,                   /* frequency */
        0xA2, 0x20, 0x8E, 0x06, 0x08, 0xCA, 0xD0, 0xFA, /* wave: 32 falling steps */
        0xA9, 0x9F, 0x8D, 0x04, 0x08,                   /* on */
        0xA9, 0x0A, 0x8D, 0x00, 0x0C, 0xA9, 0x01, 0x8D, 0x01, 0x0C, /* timer */
        0x8D, 0x02, 0x14,                               /* interrupt from the CD off */
        0x58,                                           /* CLI */
        /* loop: */
        0xE6, 0x00, 0xD0, 0x02, 0xE6, 0x01,             /* 16-bit counter at $2000 */
        0xE8, 0xA5, 0x00, 0x9D, 0x00, 0x22,             /* INX, LDA $00, STA $2200,X */
        0x8D, 0x02, 0x00, 0x45, 0x01, 0x29, 0x07, 0x8D, 0x03, 0x00, /* one word of VRAM */
        0x8D, 0x04, 0x04, 0x8D, 0x05, 0x04,             /* one color */
        0x80, 0xE2,                                     /* BRA loop */
    };
    static const uint8_t vblank[] = {
        0x48, 0xAD, 0x00, 0x00, 0xE6, 0x10, 0xA5, 0x10, 0x8D, 0x02, 0x08, /* the note follows the frame counter */
        0x03, 0x07, 0x8D, 0x02, 0x00, 0x03, 0x02, 0x68, 0x40,             /* and so does the scroll */
    };
    static const uint8_t timer[] = {0x48, 0x8D, 0x03, 0x14, 0xE6, 0x11, 0x68, 0x40};
    memset(rom, 0xFF, PCE_BANK_SIZE);
    memcpy(rom, start, sizeof(start));
    memcpy(rom + 0x100, vblank, sizeof(vblank));
    memcpy(rom + 0x140, timer, sizeof(timer));
    rom[0x180] = 0x40; /* RTI */
    static const uint16_t vectors[5] = {0xE180, 0xE100, 0xE140, 0xE180, 0xE000};
    for (int i = 0; i < 5; i++) {
        rom[0x1FF6 + i * 2] = (uint8_t)vectors[i];
        rom[0x1FF7 + i * 2] = (uint8_t)(vectors[i] >> 8);
    }
}

#define TRACK_SECTORS 200
static char g_cue[1000], g_bin[1000];

/* One audio track whose samples never repeat */
static int write_disc(const char *folder)
{
    snprintf(g_cue, sizeof(g_cue), "%s/state_tests.cue", folder);
    snprintf(g_bin, sizeof(g_bin), "%s/state_tests.bin", folder);
    FILE *f = fopen(g_cue, "wb");
    if (!f)
        return 0;
    fputs("FILE \"state_tests.bin\" BINARY\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n", f);
    fclose(f);
    f = fopen(g_bin, "wb");
    if (!f)
        return 0;
    uint32_t v = 1;
    for (int i = 0; i < TRACK_SECTORS * CD_SECTOR_RAW; i++) {
        v = v * 1103515245u + 12345u;
        fputc((int)(v >> 24) & ((i & 1) ? 0x1F : 0xFF), f);
    }
    return fclose(f) == 0;
}

static void remove_disc(void)
{
    remove(g_cue);
    remove(g_bin);
}

static Pce *running_console(void)
{
    static uint8_t rom[PCE_BANK_SIZE];
    build_rom(rom);
    Pce *pce = (Pce *)zeroed(sizeof(Pce));
    CdRom *cd = (CdRom *)zeroed(sizeof(CdRom));
    CdImage *image = (CdImage *)zeroed(sizeof(CdImage));
    if (pce_load_rom_memory(pce, rom, sizeof(rom)) != 0 || cd_open(image, g_cue) != 0) {
        printf("could not prepare the console: %s\n", image->error);
        exit(1);
    }
    cdrom_init(cd, image, &pce->cpu, &pce->master_cycles);
    pce->cd = cd;
    pce->cd_image = image;
    pce_reset(pce);
    return pce;
}

static void running_console_free(Pce *pce)
{
    pce_free(pce);
    free(pce);
}

static void run_frames(Pce *pce, int n)
{
    for (int i = 0; i < n; i++)
        CHECK(pce_run_frame(pce, 1000000), "the frame did not finish");
}

/* Music and a voice playing */
static void start_sound(Pce *pce)
{
    Adpcm *a = &pce->cd->adpcm;
    for (int i = 0; i < 0x8000; i++)
        a->ram[i] = (uint8_t)(i * 37 + (i >> 5));
    cdrom_write(pce->cd, 0x0E, 0x0E);
    cdrom_write(pce->cd, 0x08, 0xFF);
    cdrom_write(pce->cd, 0x09, 0x7F);
    cdrom_write(pce->cd, 0x0D, 0x10); /* length, taken when the ADPCM next runs */
    adpcm_clock(a, 1);
    cdrom_write(pce->cd, 0x0D, 0x00);
    cdrom_write(pce->cd, 0x0D, 0x60); /* plays */
    cdaudio_start(&pce->cd->audio, 0, 0);
    cdaudio_set_stop_lba(&pce->cd->audio, TRACK_SECTORS - 1, CD_AUDIO_STOP_EVENT_LOOP);
}

static uint64_t hash_bytes(uint64_t h, const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < n; i++)
        h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

typedef struct Frame {
    uint64_t image, sound, rest;
} Frame;

static Frame next_frame(Pce *pce)
{
    const uint64_t seed = 0xCBF29CE484222325ull;
    Frame f;
    run_frames(pce, 1);
    size_t dots = (size_t)pce->vce.frame_width * (size_t)pce->vce.frame_height;
    f.image = hash_bytes(hash_bytes(seed, pce->vce.frame, dots * 4), pce->vce.frame_index, dots * 2);
    f.sound = hash_bytes(seed, pce->audio, (size_t)pce->audio_count * 2);
    uint8_t *data;
    size_t size;
    f.rest = seed;
    PceStateResult r = pce_state_save(pce, &data, &size);
    CHECK(r == PCE_STATE_OK, "could not save after a frame: %s", pce_state_message(r));
    if (r == PCE_STATE_OK)
        f.rest = hash_bytes(seed, data, size); /* everything the state has: memory, clocks, registers */
    free(data);
    return f;
}

#define FRAMES 60

/* First frame that differs (FRAMES = none) */
static int compare_frames(Pce *pce, const Frame *expected)
{
    int first = FRAMES;
    for (int i = 0; i < FRAMES; i++) {
        Frame f = next_frame(pce);
        if (first == FRAMES && memcmp(&f, &expected[i], sizeof(f)) != 0)
            first = i;
    }
    return first;
}

static void test_continuing(int mix_on)
{
    printf("Continuing from a state (%s)\n", mix_on ? "PC sound mix and chip filter" : "plain mix");
    Pce *a = running_console(), *b = running_console();
    if (mix_on) {
        AudioVolumes vol = {100, 100, 100, 100, 100, 1};
        audio_mix_mednafen(&a->mix, &vol);
        b->mix = a->mix;
    }
    run_frames(a, 20);
    start_sound(a);
    run_frames(a, 45); /* past the 224 ms before the music starts */
    CHECK(a->cd->audio.played_samples > 0 && a->cd->adpcm.playing, "the test's music or voice is not playing");

    uint8_t *data;
    size_t size;
    CHECK(pce_state_save(a, &data, &size) == PCE_STATE_OK, "save");
    static Frame expected[FRAMES];
    int images = 0, sounds = 0;
    for (int i = 0; i < FRAMES; i++) {
        expected[i] = next_frame(a);
        images += i > 0 && expected[i].image != expected[i - 1].image;
        sounds += i > 0 && expected[i].sound != expected[i - 1].sound;
    }
    CHECK(images == FRAMES - 1 && sounds == FRAMES - 1, "the test's program is too still: %d images, %d sounds", images,
          sounds);

    CHECK(pce_state_load(a, data, size, 0) == PCE_STATE_OK, "load in the same console");
    int first = compare_frames(a, expected);
    CHECK(first == FRAMES, "same console: frame %d differs", first);
    run_frames(b, 33); /* somewhere else, and nothing playing */
    CHECK(pce_state_load(b, data, size, 0) == PCE_STATE_OK, "load in another console");
    first = compare_frames(b, expected);
    CHECK(first == FRAMES, "another console: frame %d differs", first);

    /* The comparison does see a difference: one byte of RAM */
    CHECK(pce_state_load(b, data, size, 0) == PCE_STATE_OK, "load");
    b->ram[0] ^= 1;
    CHECK(compare_frames(b, expected) == 0, "a changed byte was not noticed");
    free(data);
    running_console_free(a);
    running_console_free(b);
}

/* Options of the running program: the save RAM kept, and the chip filter set differently from the state */
static void test_settings(void)
{
    printf("Save RAM and settings\n");
    Pce *a = running_console();
    run_frames(a, 5);
    a->cd->bram[100] = 0x11;
    uint8_t *data;
    size_t size;
    CHECK(pce_state_save(a, &data, &size) == PCE_STATE_OK, "save");
    a->cd->bram[100] = 0x22;
    a->cd->ram[100] = 0x22;
    CHECK(pce_state_load(a, data, size, PCE_STATE_KEEP_BRAM) == PCE_STATE_OK, "load");
    CHECK(a->cd->bram[100] == 0x22 && a->cd->ram[100] == 0, "KEEP_BRAM: save RAM %02X, CD RAM %02X", a->cd->bram[100],
          a->cd->ram[100]);
    CHECK(pce_state_load(a, data, size, 0) == PCE_STATE_OK, "load");
    CHECK(a->cd->bram[100] == 0x11, "without KEEP_BRAM: save RAM %02X", a->cd->bram[100]);

    for (int on = 1; on >= 0; on--) { /* off in the state and on now; then the opposite */
        free(data);
        CHECK(a->psg.filter == !on, "filter before the save");
        CHECK(pce_state_save(a, &data, &size) == PCE_STATE_OK, "save");
        psg_set_filter(&a->psg, on);
        CHECK(pce_state_load(a, data, size, 0) == PCE_STATE_OK && a->psg.filter == on,
              "the filter did not follow the current setting (%d)", on);
    }
    free(data);
    running_console_free(a);
}

/* ---- 3. Refusals ---- */

typedef struct Snapshot {
    Pce pce;
    CdRom cd;
    Hle hle;
} Snapshot;

static void snapshot(Snapshot *s, const Pce *pce)
{
    memcpy(&s->pce, pce, sizeof(Pce));
    if (pce->cd)
        memcpy(&s->cd, pce->cd, sizeof(CdRom));
    if (pce->hle)
        memcpy(&s->hle, pce->hle, sizeof(Hle));
}

static int unchanged(const Snapshot *s, const Pce *pce)
{
    return memcmp(&s->pce, pce, sizeof(Pce)) == 0 && (!pce->cd || memcmp(&s->cd, pce->cd, sizeof(CdRom)) == 0) &&
           (!pce->hle || memcmp(&s->hle, pce->hle, sizeof(Hle)) == 0);
}

static Snapshot *g_snap;
static int g_refusals;

/* The load and the check both give this result, and the console stays the same */
static void refused(Pce *pce, const uint8_t *data, size_t size, PceStateResult expected, const char *what, int detail)
{
    PceStateResult check = pce_state_check(pce, data, size);
    PceStateResult load = pce_state_load(pce, data, size, 0);
    int same = unchanged(g_snap, pce);
    g_refusals++;
    CHECK(load == expected && check == expected, "%s (%d): load \"%s\", check \"%s\", expected \"%s\"", what, detail,
          pce_state_message(load), pce_state_message(check), pce_state_message(expected));
    CHECK(same, "%s (%d): the console changed", what, detail);
    if (!same)
        snapshot(g_snap, pce);
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static void test_refusals(void)
{
    printf("Refusals\n");
    g_snap = (Snapshot *)zeroed(sizeof(Snapshot));
    Console src = data_console(0xA5), dst = data_console(0x5A);
    valid_values(&src, 1);
    valid_values(&dst, 0);
    uint8_t *data;
    size_t size;
    CHECK(pce_state_save(src.pce, &data, &size) == PCE_STATE_OK, "save");
    CHECK(pce_state_check(dst.pce, data, size) == PCE_STATE_OK, "the whole state should be accepted");
    snapshot(g_snap, dst.pce);

    size_t start[32];
    int sections = 0;
    for (size_t pos = 20; pos < size && sections < 31; pos += 12 + get32(data + pos + 4))
        start[sections++] = pos;
    start[sections] = size;
    CHECK(sections == 12 && get32(data + 12) == 12, "%d sections (expected 12)", sections);

    /* One bit changed: every byte of the headers, and 40 places in each section's contents */
    for (int i = 0; i < 20; i++) {
        data[i] ^= 0x04;
        refused(dst.pce, data, size, i >= 8 && i < 12 ? PCE_STATE_OTHER_FORMAT : PCE_STATE_DAMAGED, "header byte", i);
        data[i] ^= 0x04;
    }
    for (int s = 0; s < sections; s++) {
        size_t length = start[s + 1] - start[s], step = length > 60 ? length / 40 : 1;
        for (size_t i = 0; i < length; i += i < 8 || i + 5 > length ? 1 : step) {
            data[start[s] + i] ^= 0x04;
            refused(dst.pce, data, size, PCE_STATE_DAMAGED, "section byte", (int)(start[s] + i));
            data[start[s] + i] ^= 0x04;
        }
        data[start[s + 1] - 1] ^= 0x80; /* the last byte of the CRC */
        refused(dst.pce, data, size, PCE_STATE_DAMAGED, "last byte of section", s);
        data[start[s + 1] - 1] ^= 0x80;
    }

    /* Cut short: with the size in the header as it was, and also corrected (then only the sections tell) */
    uint8_t *copy = (uint8_t *)zeroed(size + 16);
    refused(dst.pce, data, 0, PCE_STATE_DAMAGED, "empty", 0);
    for (int s = 0; s <= sections; s++) {
        for (int d = -1; d <= 1; d++) {
            size_t cut = (s < sections ? start[s] : size) + (size_t)d;
            if (cut >= size)
                continue;
            memcpy(copy, data, size);
            refused(dst.pce, copy, cut, PCE_STATE_DAMAGED, "cut at", (int)cut);
            put32(copy + 16, (uint32_t)cut);
            refused(dst.pce, copy, cut, PCE_STATE_DAMAGED, "cut, with the size corrected, at", (int)cut);
            put32(copy + 12, (uint32_t)s);
            refused(dst.pce, copy, cut, PCE_STATE_DAMAGED, "cut, with size and count corrected, at", (int)cut);
        }
    }
    memcpy(copy, data, size);
    put32(copy + 16, (uint32_t)size + 1);
    refused(dst.pce, copy, size + 1, PCE_STATE_DAMAGED, "one byte more", 0);
    /* A section missing, or two in the wrong order: each one whole, with its CRC */
    for (int s = 0; s < sections; s++) {
        size_t length = start[s + 1] - start[s];
        memcpy(copy, data, start[s]);
        memcpy(copy + start[s], data + start[s + 1], size - start[s + 1]);
        put32(copy + 12, (uint32_t)sections - 1);
        put32(copy + 16, (uint32_t)(size - length));
        refused(dst.pce, copy, size - length, PCE_STATE_DAMAGED, "without section", s);
    }
    size_t first = start[2] - start[1], second = start[3] - start[2];
    memcpy(copy, data, size);
    memcpy(copy + start[1], data + start[2], second);
    memcpy(copy + start[1] + second, data + start[1], first);
    refused(dst.pce, copy, size, PCE_STATE_DAMAGED, "two sections swapped", 0);
    free(copy);

    /* Another console or another disc */
    dst.pce->rom_crc32 ^= 1;
    snapshot(g_snap, dst.pce);
    refused(dst.pce, data, size, PCE_STATE_OTHER_CONSOLE, "another BIOS", 0);
    dst.pce->rom_crc32 ^= 1;
    dst.pce->region_japan = 0;
    snapshot(g_snap, dst.pce);
    refused(dst.pce, data, size, PCE_STATE_OTHER_CONSOLE, "another region", 0);
    dst.pce->region_japan = 1;
    dst.pce->hle = NULL;
    snapshot(g_snap, dst.pce);
    refused(dst.pce, data, size, PCE_STATE_OTHER_CONSOLE, "without the C BIOS", 0);
    dst.pce->hle = dst.hle;
    dst.hle->synthetic = 0;
    snapshot(g_snap, dst.pce);
    refused(dst.pce, data, size, PCE_STATE_OTHER_CONSOLE, "C routines over a real BIOS", 0);
    dst.hle->synthetic = 1;
    dst.pce->cd = NULL;
    snapshot(g_snap, dst.pce);
    refused(dst.pce, data, size, PCE_STATE_OTHER_DISC, "without a CD drive", 0);
    dst.pce->cd = dst.cd;
    snapshot(g_snap, dst.pce);
    fake_disc(dst.image, 1001);
    refused(dst.pce, data, size, PCE_STATE_OTHER_DISC, "a longer disc", 0);
    fake_disc(dst.image, 1000);
    dst.image->tracks[1].start_lba++; /* same length */
    refused(dst.pce, data, size, PCE_STATE_OTHER_DISC, "a track elsewhere", 0);
    fake_disc(dst.image, 1000);
    free(data);

    /* Whole blocks, right CRCs, but a value that would read or write outside an array (or divide by zero) */
#define BAD_VALUE(field, type, value)                                                          \
    do {                                                                                       \
        type good_ = (field);                                                                  \
        (field) = (type)(value);                                                               \
        CHECK(pce_state_save(src.pce, &data, &size) == PCE_STATE_OK, "save");                  \
        refused(dst.pce, data, size, PCE_STATE_DAMAGED, "value out of range: " #field, 0);     \
        free(data);                                                                            \
        (field) = good_;                                                                       \
    } while (0)
    BAD_VALUE(src.pce->cpu.speed, uint8_t, 2);
    BAD_VALUE(src.pce->vce.speed, int, 4);
    BAD_VALUE(src.pce->vce.speed, int, -1);
    BAD_VALUE(src.pce->vce.clock_divider, int, 0);
    BAD_VALUE(src.pce->vce.color_address, uint16_t, 512);
    BAD_VALUE(src.pce->vce.hpos, int, VCE_LINE_LENGTH);
    BAD_VALUE(src.pce->vce.screen_end_x, int, 5000);
    BAD_VALUE(src.pce->vce.index_buffer[0], uint16_t, 0x200);
    BAD_VALUE(src.pce->vdc.sat_transfer_pending, uint16_t, 1025);
    BAD_VALUE(src.pce->vdc.sprite_count, int, 17);
    BAD_VALUE(src.pce->vdc.line_buffer_index, int, -1);
    BAD_VALUE(src.pce->psg.ring_pos, int, PSG_FILTER_TAPS);
    BAD_VALUE(src.pce->psg.ch[3].wave_index, uint8_t, 32);
    BAD_VALUE(src.pce->psg.ch[4].noise_freq, uint32_t, 0);
    BAD_VALUE(src.cd->scsi.command_size, int, SCSI_COMMAND_CAPACITY + 1);
    BAD_VALUE(src.cd->scsi.data_size, uint32_t, SCSI_DATA_CAPACITY + 1);
    BAD_VALUE(src.cd->scsi.data_offset, uint32_t, 2001);
    BAD_VALUE(src.cd->scsi.phase, ScsiPhase, 99);
    BAD_VALUE(src.cd->scsi.current_sector, uint32_t, 1300);
    BAD_VALUE(src.cd->audio.current_sample, uint32_t, 588);
    BAD_VALUE(src.cd->adpcm.step_index, uint8_t, 49);

    /* And after all that the good one still loads */
    CHECK(pce_state_save(src.pce, &data, &size) == PCE_STATE_OK, "save");
    CHECK(pce_state_load(dst.pce, data, size, 0) == PCE_STATE_OK, "the good state should load");
    CHECK(!unchanged(g_snap, dst.pce), "the good state changed nothing");
    printf("  %d refusals\n", g_refusals);
    free(data);
    free(g_snap);
    data_console_free(&src);
    data_console_free(&dst);
}

/* ---- 4. RAM write counters ---- */

static void write4(Pce *pce, uint32_t phys, const uint8_t *bytes)
{
    for (uint32_t i = 0; i < 4; i++)
        pce_bus_write(pce, phys + i, bytes[i]);
}

static void test_ram_counters(void)
{
    printf("RAM write counters\n");
    static const uint8_t code[4] = {0xA9, 0x01, 0x85, 0x20}, other[4] = {0xA9, 0x02, 0x85, 0x21};
    static const uint32_t place[2] = {(0xF8u << 13) + 0x1300, (0x81u << 13) + 0x0500}; /* work RAM, CD RAM */
    static const uint16_t page[2] = {256 + 0x13, 32 + 0x05};
    Pce *pce = running_console();
    run_frames(pce, 3);
    for (int i = 0; i < 2; i++) {
        HuRamRun run;
        HuRamSig sig;
        run.phys = place[i];
        run.len = 4;
        run.bytes = code;
        memset(&sig, 0, sizeof(sig));
        sig.runs = &run;
        sig.run_count = 1;
        sig.pages = &page[i];
        sig.page_count = 1;
        uint8_t *before, *with_code;
        size_t before_size, with_size;
        CHECK(pce_state_save(pce, &before, &before_size) == PCE_STATE_OK, "save");
        static uint32_t saved_gen[PCE_RAM_GEN_PAGES];
        memcpy(saved_gen, pce->ram_gen, sizeof(saved_gen));

        write4(pce, place[i], code);
        CHECK(recomp_ram_sig_ok(pce, &sig) == 1, "RAM %d: the code should be there", i);
        CHECK(pce_state_save(pce, &with_code, &with_size) == PCE_STATE_OK, "save");
        CHECK(recomp_ram_sig_changed(pce, &sig) == 0, "RAM %d: nothing was written, saving included", i);

        /* The state from before the code: the code is not there anymore */
        CHECK(pce_state_load(pce, before, before_size, 0) == PCE_STATE_OK, "load");
        CHECK(recomp_ram_sig_changed(pce, &sig) == 1, "RAM %d: the load went unnoticed", i);
        CHECK(recomp_ram_sig_ok(pce, &sig) == 0, "RAM %d: the code is gone and was taken as present", i);

        /* The state with the code, over a RAM without it */
        CHECK(pce_state_load(pce, with_code, with_size, 0) == PCE_STATE_OK, "load");
        CHECK(recomp_ram_sig_ok(pce, &sig) == 1, "RAM %d: the code is back and was not seen", i);

        /* The state from before again, then other bytes written there: as many writes as the code took */
        CHECK(pce_state_load(pce, before, before_size, 0) == PCE_STATE_OK, "load");
        write4(pce, place[i], other);
        CHECK(recomp_ram_sig_ok(pce, &sig) == 0, "RAM %d: other bytes taken as the code", i);

        /* Why the counters must not go back: with the ones of the state, the same steps repeat the old sum and the old
         * answer comes out over different bytes */
        memcpy(pce->ram_gen, saved_gen, sizeof(saved_gen));
        write4(pce, place[i], code);
        CHECK(recomp_ram_sig_ok(pce, &sig) == 1, "RAM %d: the code should be there", i);
        CHECK(pce_state_load(pce, before, before_size, 0) == PCE_STATE_OK, "load");
        memcpy(pce->ram_gen, saved_gen, sizeof(saved_gen)); /* the wrong way */
        write4(pce, place[i], other);
        CHECK(recomp_ram_sig_ok(pce, &sig) == 1, "RAM %d: counters put back no longer give the wrong answer: this test "
              "does not prove anything anymore", i);
        free(before);
        free(with_code);
    }
    running_console_free(pce);
}

int main(int argc, char **argv)
{
    if (!write_disc(argc > 1 ? argv[1] : ".")) {
        printf("could not write the synthetic disc\n");
        return 1;
    }
    test_fields();
    test_continuing(0);
    test_continuing(1);
    test_settings();
    test_refusals();
    test_ram_counters();
    remove_disc();
    printf(g_fails ? "\nRESULT: FAILED (%d)\n" : "\nRESULT: OK\n", g_fails);
    return g_fails ? 1 : 0;
}
