/*
 * Save states. See state.h.
 *
 * Each io_* function below lists the fields of one structure once, for writing and for reading, so the two cannot
 * disagree. A new field in one of these structures must be added here (and PCE_STATE_FORMAT raised) or to the list of
 * what is not saved in tests/pce/state_tests.c: tests pce_state and pce_state_fields fail until one of the two is done.
 */
#include "pce/state.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "bios/hle.h"
#include "cd/cdrom.h"

#define MASTER_CLOCK_RATE 21477273u
#define HEADER_SIZE 20 /* "PCESTATE", format, sections, total size */
#define SECTION_OVERHEAD 12 /* name, length, CRC32 */

static const char MAGIC[8] = {'P', 'C', 'E', 'S', 'T', 'A', 'T', 'E'};

/* ---- Bytes ---- */

/* Writing: data grows as needed. Reading: data is the caller's block and size its end. */
typedef struct Io {
    int writing;
    uint8_t *data;       /* writing */
    const uint8_t *src;  /* reading */
    size_t size, pos;
    int bad;             /* writing: out of memory; reading: past the end */
} Io;

static uint32_t crc32_of(const uint8_t *p, size_t n)
{
    /* 4 bits at a time: a constant table, usable from any thread */
    static const uint32_t table[16] = {
        0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C,
        0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C, 0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C,
    };
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        crc = (crc >> 4) ^ table[crc & 15];
        crc = (crc >> 4) ^ table[crc & 15];
    }
    return ~crc;
}

/* n bytes at the current position, or NULL (bad) */
static uint8_t *io_room(Io *io, size_t n)
{
    if (io->bad)
        return NULL;
    if (io->size - io->pos < n) {
        size_t size = io->size ? io->size : 1u << 20;
        while (size - io->pos < n)
            size *= 2;
        uint8_t *data = (uint8_t *)realloc(io->data, size);
        if (!data) {
            io->bad = 1;
            return NULL;
        }
        io->data = data;
        io->size = size;
    }
    uint8_t *p = io->data + io->pos;
    io->pos += n;
    return p;
}

static const uint8_t *io_take(Io *io, size_t n)
{
    if (io->bad || io->size - io->pos < n) {
        io->bad = 1;
        return NULL;
    }
    const uint8_t *p = io->src + io->pos;
    io->pos += n;
    return p;
}

static void put(uint8_t *p, uint64_t v, int bytes)
{
    for (int i = 0; i < bytes; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static uint64_t get(const uint8_t *p, int bytes)
{
    uint64_t v = 0;
    for (int i = 0; i < bytes; i++)
        v |= (uint64_t)p[i] << (8 * i);
    return v;
}

static void io_bytes(Io *io, uint8_t *v, size_t n)
{
    if (io->writing) {
        uint8_t *p = io_room(io, n);
        if (p)
            memcpy(p, v, n);
    } else {
        const uint8_t *p = io_take(io, n);
        if (p)
            memcpy(v, p, n);
    }
}

/* One function per type: writes *v or reads into it (when writing, *v is only read) */
#define IO_TYPE(name, type, bits_type, bytes)                       \
    static void io_##name##s(Io *io, type *v, size_t n)             \
    {                                                               \
        if (io->writing) {                                          \
            uint8_t *p = io_room(io, n * (bytes));                  \
            for (size_t i = 0; p && i < n; i++) {                   \
                bits_type b;                                        \
                memcpy(&b, &v[i], sizeof(b));                       \
                put(p + i * (bytes), b, (bytes));                   \
            }                                                       \
        } else {                                                    \
            const uint8_t *p = io_take(io, n * (bytes));            \
            for (size_t i = 0; p && i < n; i++) {                   \
                bits_type b = (bits_type)get(p + i * (bytes), (bytes)); \
                memcpy(&v[i], &b, sizeof(b));                       \
            }                                                       \
        }                                                           \
    }                                                               \
    static void io_##name(Io *io, type *v) { io_##name##s(io, v, 1); }

IO_TYPE(u16, uint16_t, uint16_t, 2)
IO_TYPE(i16, int16_t, uint16_t, 2)
IO_TYPE(u32, uint32_t, uint32_t, 4)
IO_TYPE(i32, int32_t, uint32_t, 4) /* also the "int" fields: 32 bits on every system we build for */
IO_TYPE(u64, uint64_t, uint64_t, 8)
IO_TYPE(i64, int64_t, uint64_t, 8)
IO_TYPE(f32, float, uint32_t, 4)
IO_TYPE(f64, double, uint64_t, 8)

static void io_u8(Io *io, uint8_t *v) { io_bytes(io, v, 1); }
static void io_i8(Io *io, int8_t *v) { io_bytes(io, (uint8_t *)v, 1); }

/* Enumerations: as a 32-bit number */
#define IO_ENUM(io, type, field)            \
    do {                                    \
        int32_t n_ = (int32_t)(field);      \
        io_i32((io), &n_);                  \
        if (!(io)->writing)                 \
            (field) = (type)n_;             \
    } while (0)

/* ---- The structures, field by field ---- */

static void io_cpu(Io *io, HuC6280 *c)
{
    io_u8(io, &c->a);
    io_u8(io, &c->x);
    io_u8(io, &c->y);
    io_u8(io, &c->s);
    io_u8(io, &c->p);
    io_u16(io, &c->pc);
    io_bytes(io, c->mpr, sizeof(c->mpr));
    io_u8(io, &c->mpr_buffer);
    io_u8(io, &c->speed);
    io_u64(io, &c->cycles);
    io_u8(io, &c->irq_request);
    io_u8(io, &c->irq_disable);
    io_u8(io, &c->irq_pending);
    io_u32(io, &c->irq_count);
    io_u16(io, &c->irq_return_pc);
    io_i32(io, &c->instr_cycles);
    io_u32(io, &c->extra_master);
    io_u32(io, &c->clocked_master);
    io_u8(io, &c->in_block_transfer);
    io_u8(io, &c->hle_masked);
    io_u8(io, &c->hle_irq_snap);
    io_u8(io, &c->hle_irq_req);
    io_u8(io, &c->yield);
}

static void io_pce(Io *io, Pce *p)
{
    io_u64(io, &p->master_cycles);
    io_i32(io, &p->frame_ready);
    io_u32(io, &p->video_pending);
    io_u32(io, &p->video_quiet);
    io_bytes(io, p->ram, sizeof(p->ram));
    io_u8(io, &p->io_buffer);
    io_u8(io, &p->pad_sel);
    io_u8(io, &p->pad_clr);
    io_u8(io, &p->pad_buttons);
    io_i32(io, &p->timer_enabled);
    io_u8(io, &p->timer_reload);
    io_u8(io, &p->timer_counter);
    io_i32(io, &p->timer_cycles);
    io_u32(io, &p->vdc_writes);
    io_u32(io, &p->vce_writes);
}

static void io_vce(Io *io, Vce *v)
{
    io_u8(io, &v->control);
    io_u16(io, &v->color_address);
    io_u16s(io, v->color, 512);
    io_i32(io, &v->speed);
    io_i32(io, &v->clock_divider);
    io_i32(io, &v->blur);
    io_i32(io, &v->hpos);
    io_i32(io, &v->vpos);
    io_i32(io, &v->pixel_x);
    io_i32(io, &v->active_line);
    io_i32(io, &v->screen_start_x);
    io_i32(io, &v->screen_end_x);
    io_i32(io, &v->multiple_speeds);
    io_u64(io, &v->frame_count);
    /* The part of the next image already drawn: usually nothing, but a long C BIOS routine can go past the end of the
     * frame */
    io_i32(io, &v->pixel_index);
    if (v->pixel_index < 0 || v->pixel_index > VCE_MAX_WIDTH * VCE_ACTIVE_LINES) {
        io->bad = 1;
        return;
    }
    io_u16s(io, v->buffer, (size_t)v->pixel_index);
    io_u16s(io, v->index_buffer, (size_t)v->pixel_index);
}

static void io_sprite(Io *io, VdcSprite *s)
{
    io_i32(io, &s->index);
    io_u16(io, &s->x);
    io_u16(io, &s->flags);
    io_u8(io, &s->palette);
    io_u16s(io, s->data, 4);
}

static void io_vdc(Io *io, Vdc *v)
{
    io_u16s(io, v->vram, VDC_VRAM_SIZE);
    io_u16s(io, v->sat, VDC_SAT_SIZE);
    io_u16s(io, v->reg, 20);
    io_u16(io, &v->ar);
    io_u16(io, &v->status);
    io_u16(io, &v->read_buffer);
    io_u16(io, &v->vram_openbus);
    io_i32(io, &v->pending_read);
    io_i32(io, &v->pending_write);
    io_i32(io, &v->transfer_delay);
    io_u32(io, &v->cpu_vram_cycles);
    io_i32(io, &v->load_bg_start_clock);
    io_i32(io, &v->load_bg_end_clock);
    io_i32(io, &v->hsync_start_clock);
    io_i32(io, &v->trigger_sat_transfer);
    io_u16(io, &v->sat_transfer_pending);
    io_u32(io, &v->sat_copies);
    io_u16(io, &v->sat_copy_base);
    io_u32(io, &v->vram_transfer_pending);
    io_u16(io, &v->vram_transfer_src);
    io_u16(io, &v->vram_transfer_dest);
    io_i32(io, &v->hpos);
    io_i32(io, &v->vpos);
    io_i32(io, &v->bg_offset_y);
    io_i32(io, &v->bg_counter_y);
    io_i32(io, &v->bg_scroll_y_update_pending);
    io_i32(io, &v->bxr_written_before_latch);
    io_i32(io, &v->byr_lsb_write_clock);
    io_i32(io, &v->increment_bg_counter_y);
    io_i32(io, &v->need_to_increment_raster_line);
    io_i32(io, &v->latch_clock_y);
    io_i32(io, &v->latch_clock_x);
    io_i32(io, &v->raster_line);
    io_u16(io, &v->latched_bxr);
    io_u16(io, &v->latched_hds);
    io_u16(io, &v->latched_hdw);
    io_u16(io, &v->latched_hde);
    io_u16(io, &v->latched_hsw);
    io_u16(io, &v->latched_vds);
    io_u16(io, &v->latched_vdw);
    io_u16(io, &v->latched_vcr);
    io_u16(io, &v->latched_vsw);
    io_u16(io, &v->latched_mwr);
    io_u16(io, &v->latched_cr);
    io_i32(io, &v->v_state);
    io_i32(io, &v->h_state);
    io_i32(io, &v->next_event);
    io_i32(io, &v->lines_to_next_v_state);
    io_i32(io, &v->clocks_to_next_h_state);
    io_i32(io, &v->clocks_to_next_event);
    io_i32(io, &v->vblank_triggered);
    io_i32(io, &v->active_line);
    io_i32(io, &v->burst_mode);
    io_u16s(io, v->line_buffer, VDC_MAX_WIDTH);
    io_u16s(io, v->line_buffer_sprites, VDC_MAX_WIDTH);
    io_i32(io, &v->line_buffer_index);
    io_i32(io, &v->sprite_count);
    io_i32(io, &v->sprite_overflow);
    for (int i = 0; i < 128; i++)
        io_sprite(io, &v->sprites[i]);
}

static void io_channel(Io *io, PsgChannel *c)
{
    io_u8(io, &c->enabled);
    io_u16(io, &c->frequency);
    io_u8(io, &c->control);
    io_u8(io, &c->amplitude);
    io_u8(io, &c->vol_left);
    io_u8(io, &c->vol_right);
    io_u16(io, &c->gain_left);
    io_u16(io, &c->gain_right);
    io_u8(io, &c->wave);
    io_u8(io, &c->wave_index);
    io_bytes(io, c->wave_data, sizeof(c->wave_data));
    io_u8(io, &c->noise_control);
    io_u8(io, &c->noise_enabled);
    io_u32(io, &c->noise_freq);
    io_u32(io, &c->noise_seed);
    io_i32(io, &c->noise_counter);
    io_i32(io, &c->counter);
    io_i8(io, &c->dda);
    io_i8(io, &c->dda_enabled);
    io_i16(io, &c->left_sample);
    io_i16(io, &c->right_sample);
}

static void io_psg(Io *io, Psg *p)
{
    for (int i = 0; i < 6; i++)
        io_channel(io, &p->ch[i]);
    io_u8(io, &p->channel_select);
    io_u8(io, &p->main_vol);
    io_u8(io, &p->main_vol_left);
    io_u8(io, &p->main_vol_right);
    io_u8(io, &p->lfo_enabled);
    io_u16(io, &p->lfo_frequency);
    io_u8(io, &p->lfo_control);
    io_i32(io, &p->elapsed_cycles);
    io_u16s(io, p->wave_sum, 6);
    io_f32s(io, p->hpf_prev_input, 2);
    io_f32s(io, p->hpf_prev_output, 2);
    io_u64(io, &p->sample_clock_counter);
    io_u32(io, &p->cycle_counter);
    /* The chip filter: loading then switches to the current setting (load_settings) */
    io_u8(io, &p->filter);
    io_u32(io, &p->sub_index);
    io_u64(io, &p->sub_clock_counter);
    io_u32(io, &p->sub_master);
    io_i64s(io, &p->acc[0][0], 6 * 2);
    io_f32s(io, &p->ring[0][0][0], 6 * 2 * 2 * PSG_FILTER_TAPS);
    io_i32(io, &p->ring_pos);
    io_bytes(io, &p->quiet[0][0], sizeof(p->quiet));
}

static void io_cdrom(Io *io, CdRom *cd)
{
    io_i32(io, &cd->bram_enabled);
    io_u8(io, &cd->reset);
    io_u8(io, &cd->active_irqs);
    io_u8(io, &cd->enabled_irqs);
    io_i32(io, &cd->cdaudio_sample_toggle);
    io_i16(io, &cd->cdaudio_sample);
    io_u64(io, &cd->cdaudio_sample_last_clock);
    io_u8(io, &cd->fader);
    io_i32(io, &cd->fader_enabled);
    io_i32(io, &cd->fader_adpcm);
    io_i32(io, &cd->fader_fast);
    io_u64(io, &cd->fader_start_cycles);
    io_u64(io, &cd->fader_cycles);
    io_f64(io, &cd->fader_start_level);
    io_i32(io, &cd->unimplemented);
    io_bytes(io, cd->ram, sizeof(cd->ram));
}

static void io_bram(Io *io, CdRom *cd)
{
    io_bytes(io, cd->bram, sizeof(cd->bram));
}

static void io_scsi(Io *io, Scsi *s)
{
    io_u8(io, &s->db);
    io_u32(io, &s->db_origin);
    io_u32(io, &s->data_lba);
    io_u16(io, &s->signals);
    IO_ENUM(io, ScsiPhase, s->phase);
    IO_ENUM(io, ScsiEvent, s->next_event);
    io_i32(io, &s->next_event_cycles);
    io_i32(io, &s->next_load_cycles);
    io_u32(io, &s->load_sector);
    io_u32(io, &s->load_sector_count);
    io_i32(io, &s->auto_ack_cycles);
    io_u32(io, &s->initial_read_phase_cycles);
    io_bytes(io, s->command, sizeof(s->command));
    io_i32(io, &s->command_size);
    io_bytes(io, s->data, sizeof(s->data));
    io_u32(io, &s->data_size);
    io_u32(io, &s->data_offset);
    io_i32(io, &s->bus_changed);
    io_u16(io, &s->previous_signals);
    io_u8(io, &s->data_bus_latch);
    io_u32(io, &s->current_sector);
}

static void io_cdaudio(Io *io, CdAudio *a)
{
    IO_ENUM(io, CdAudioState, a->state);
    io_u32(io, &a->start_lba);
    io_u32(io, &a->stop_lba);
    io_u32(io, &a->current_lba);
    io_u32(io, &a->seek_start_lba);
    io_u32(io, &a->current_sample);
    IO_ENUM(io, CdAudioStopEvent, a->stop_event);
    io_i32(io, &a->seek_cycles);
    io_i32(io, &a->playback_delay_cycles);
    io_i16(io, &a->left_sample);
    io_i16(io, &a->right_sample);
    io_i16s(io, a->sector, 2352 / 2);
    io_u32(io, &a->sector_lba);
    io_i32(io, &a->sector_attempted);
    io_i32(io, &a->sector_valid);
    io_u64(io, &a->played_samples);
}

static void io_adpcm(Io *io, Adpcm *a)
{
    io_bytes(io, a->ram, sizeof(a->ram));
    io_u8(io, &a->read_value);
    io_u8(io, &a->write_value);
    io_i32(io, &a->read_cycles);
    io_i32(io, &a->write_cycles);
    io_u16(io, &a->read_address);
    io_u16(io, &a->write_address);
    io_u16(io, &a->address);
    io_u8(io, &a->sample_rate);
    io_i32(io, &a->cycles_per_sample);
    io_u8(io, &a->control);
    io_u8(io, &a->dma);
    io_i32(io, &a->dma_cycles);
    io_i32(io, &a->end_irq);
    io_i32(io, &a->half_irq);
    io_i32(io, &a->playing);
    io_i32(io, &a->play_pending);
    io_i32(io, &a->nibble_toggle);
    io_u32(io, &a->length);
    io_i16(io, &a->sample);
    io_u8(io, &a->step_index);
    io_i32(io, &a->cycle_counter);
    io_f32(io, &a->filter_state);
    io_f32(io, &a->dc_prev_x);
    io_f32(io, &a->dc_prev_y);
    io_f32(io, &a->gain_smooth);
    io_i64(io, &a->area);
    io_u32(io, &a->area_cycles);
    io_f32(io, &a->lp_y1);
    io_f32(io, &a->lp_y2);
    io_u64(io, &a->played_samples);
}

static void io_hle(Io *io, Hle *h)
{
    io_i32(io, &h->cycles);
    io_i32(io, &h->ram_free);
    io_u16(io, &h->missing);
    io_i32(io, &h->bram_t);
    io_i32(io, &h->psg_t);
    io_u8(io, &h->font_fa);
}

/* ---- Which console ---- */

typedef struct Identity {
    uint32_t rom_crc32, rom_size;
    uint8_t region_japan;
    uint8_t bios; /* 0 = the ROM's own code only, 1 = with C routines, 2 = synthetic BIOS (all in C) */
    uint8_t has_cd;
    uint32_t sectors, toc_crc32;
} Identity;

static Identity identity_of(const Pce *pce)
{
    Identity id;
    memset(&id, 0, sizeof(id));
    id.rom_crc32 = pce->rom_crc32;
    id.rom_size = (uint32_t)pce->rom_size;
    id.region_japan = pce->region_japan != 0;
    id.bios = (uint8_t)(!pce->hle ? 0 : pce->hle->synthetic ? 2 : 1);
    id.has_cd = pce->cd != NULL;
    const CdImage *img = pce->cd ? pce->cd->image : NULL;
    if (img) {
        /* The table of contents: what the drive tells the program about the disc */
        uint8_t toc[4 + CD_MAX_TRACKS * 16];
        size_t n = 0;
        put(toc, (uint64_t)img->track_count, 4);
        n += 4;
        for (int t = 0; t < img->track_count && t < CD_MAX_TRACKS; t++, n += 16) {
            const CdTrack *track = &img->tracks[t];
            put(toc + n, (uint64_t)(track->type == CD_TRACK_AUDIO ? 0 : 1), 4);
            put(toc + n + 4, track->start_lba, 4);
            put(toc + n + 8, track->end_lba, 4);
            put(toc + n + 12, track->has_lead_in ? track->lead_in_lba : track->start_lba, 4);
        }
        id.sectors = img->sector_count;
        id.toc_crc32 = crc32_of(toc, n);
    }
    return id;
}

static void io_identity(Io *io, Identity *id)
{
    io_u32(io, &id->rom_crc32);
    io_u32(io, &id->rom_size);
    io_u8(io, &id->region_japan);
    io_u8(io, &id->bios);
    io_u8(io, &id->has_cd);
    io_u32(io, &id->sectors);
    io_u32(io, &id->toc_crc32);
}

/* ---- Sections ---- */

enum { NEEDS_NOTHING, NEEDS_CD, NEEDS_HLE };
enum { S_IDENTITY, S_CPU, S_PCE, S_VCE, S_VDC, S_PSG, S_CDROM, S_BRAM, S_SCSI, S_CDAUDIO, S_ADPCM, S_HLE, S_COUNT };

static const struct {
    char name[5];
    int needs;
} SECTIONS[S_COUNT] = {
    {"IDEN", NEEDS_NOTHING}, {"CPU ", NEEDS_NOTHING}, {"PCE ", NEEDS_NOTHING}, {"VCE ", NEEDS_NOTHING},
    {"VDC ", NEEDS_NOTHING}, {"PSG ", NEEDS_NOTHING}, {"CDRM", NEEDS_CD},      {"BRAM", NEEDS_CD},
    {"SCSI", NEEDS_CD},      {"CDDA", NEEDS_CD},      {"ADPC", NEEDS_CD},      {"HLE ", NEEDS_HLE},
};

static int section_used(int s, const Identity *id)
{
    return SECTIONS[s].needs == NEEDS_NOTHING || (SECTIONS[s].needs == NEEDS_CD && id->has_cd) ||
           (SECTIONS[s].needs == NEEDS_HLE && id->bios != 0);
}

static void io_section(Io *io, int s, Identity *id, Pce *pce, CdRom *cd, Hle *hle)
{
    switch (s) {
    case S_IDENTITY: io_identity(io, id); break;
    case S_CPU: io_cpu(io, &pce->cpu); break;
    case S_PCE: io_pce(io, pce); break;
    case S_VCE: io_vce(io, &pce->vce); break;
    case S_VDC: io_vdc(io, &pce->vdc); break;
    case S_PSG: io_psg(io, &pce->psg); break;
    case S_CDROM: io_cdrom(io, cd); break;
    case S_BRAM: io_bram(io, cd); break;
    case S_SCSI: io_scsi(io, &cd->scsi); break;
    case S_CDAUDIO: io_cdaudio(io, &cd->audio); break;
    case S_ADPCM: io_adpcm(io, &cd->adpcm); break;
    case S_HLE: io_hle(io, hle); break;
    default: break;
    }
}

/* ---- Saving ---- */

PceStateResult pce_state_save(const Pce *pce, uint8_t **data, size_t *size)
{
    *data = NULL;
    *size = 0;
    const CdRom *cd = pce->cd;
    if (pce->psg.buffer_index || (cd && (cd->adpcm.buffer_index || cd->audio.buffer_index)))
        return PCE_STATE_NOT_FRAME_END;

    Identity id = identity_of(pce);
    Io io;
    memset(&io, 0, sizeof(io));
    io.writing = 1;
    uint32_t count = 0;
    io_room(&io, HEADER_SIZE);
    for (int s = 0; s < S_COUNT; s++) {
        if (!section_used(s, &id))
            continue;
        size_t start = io.pos;
        io_room(&io, 8);
        /* writing only reads the fields: the casts change nothing */
        io_section(&io, s, &id, (Pce *)(uintptr_t)pce, (CdRom *)(uintptr_t)cd, (Hle *)(uintptr_t)pce->hle);
        if (io.bad)
            break;
        memcpy(io.data + start, SECTIONS[s].name, 4);
        put(io.data + start + 4, io.pos - start - 8, 4);
        uint32_t crc = crc32_of(io.data + start, io.pos - start);
        io_u32(&io, &crc);
        count++;
    }
    if (io.bad) {
        free(io.data);
        return PCE_STATE_NO_MEMORY;
    }
    memcpy(io.data, MAGIC, sizeof(MAGIC));
    put(io.data + 8, PCE_STATE_FORMAT, 4);
    put(io.data + 12, count, 4);
    put(io.data + 16, io.pos, 4);
    *data = io.data;
    *size = io.pos;
    return PCE_STATE_OK;
}

/* ---- Loading ---- */

static int in_range(int32_t v, int32_t first, int32_t last)
{
    return v >= first && v <= last;
}

static int all_finite(const float *v, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (!isfinite(v[i]))
            return 0;
    return 1;
}

/* The values the console uses as indexes, divisors or loop limits without checking them again. The CRCs already catch
 * a damaged block; this keeps a wrong one from reading or writing outside the arrays. */
static int console_values_ok(const Pce *p)
{
    const Vce *e = &p->vce;
    static const int divider[4] = {4, 3, 2, 2};
    if (p->cpu.speed > 1)
        return 0;
    if (!in_range(e->speed, 0, 3) || e->clock_divider != divider[e->speed] || e->color_address > 0x1FF ||
        !in_range(e->hpos, 0, VCE_LINE_LENGTH - 1) || !in_range(e->pixel_x, 0, 683) || e->vpos < 0 ||
        !in_range(e->screen_start_x, 0, 683) || !in_range(e->screen_end_x, e->screen_start_x + 1, 683) ||
        e->screen_end_x - e->screen_start_x > VCE_MAX_WIDTH)
        return 0;
    for (int i = 0; i < e->pixel_index; i++)
        if (e->index_buffer[i] > 0x1FF && e->index_buffer[i] != VCE_PIXEL_BLACK)
            return 0;

    const Vdc *v = &p->vdc;
    if (v->sat_transfer_pending > 1024 || !in_range(v->v_state, 0, 3) || !in_range(v->h_state, 0, 3) ||
        !in_range(v->next_event, 0, 4) || !in_range(v->sprite_count, 0, 16) || v->line_buffer_index < 0)
        return 0;

    const Psg *g = &p->psg;
    if (!in_range(g->ring_pos, 0, PSG_FILTER_TAPS - 1) || g->sub_index > 3 || g->cycle_counter > 5 ||
        g->sample_clock_counter >= MASTER_CLOCK_RATE || g->sub_clock_counter >= MASTER_CLOCK_RATE || g->filter > 1 ||
        g->lfo_frequency > 0xFF || !all_finite(&g->ring[0][0][0], 6 * 2 * 2 * PSG_FILTER_TAPS) ||
        !all_finite(g->hpf_prev_input, 2) || !all_finite(g->hpf_prev_output, 2))
        return 0;
    for (int i = 0; i < 6; i++)
        if (g->ch[i].wave_index > 31 || g->ch[i].noise_freq == 0 || g->ch[i].noise_freq > 0x1F << 6 ||
            g->ch[i].frequency > 0x0FFF)
            return 0;
    return 1;
}

static int cd_values_ok(const CdRom *cd, uint32_t sectors)
{
    const Scsi *s = &cd->scsi;
    if (!in_range((int32_t)s->phase, SCSI_PHASE_BUS_FREE, SCSI_PHASE_BUSY) ||
        !in_range((int32_t)s->next_event, SCSI_EVENT_NONE, SCSI_EVENT_SET_RESPONSE_REQ_SIGNAL) ||
        !in_range(s->command_size, 0, SCSI_COMMAND_CAPACITY) || s->data_size > SCSI_DATA_CAPACITY ||
        s->data_offset > SCSI_DATA_CAPACITY || (s->data_size > 0 && s->data_offset >= s->data_size) ||
        (s->current_sector > 0 && s->current_sector >= sectors))
        return 0;
    const CdAudio *a = &cd->audio;
    if (!in_range((int32_t)a->state, CD_AUDIO_PLAYING, CD_AUDIO_STOPPED) ||
        !in_range((int32_t)a->stop_event, CD_AUDIO_STOP_EVENT_STOP, CD_AUDIO_STOP_EVENT_IRQ) ||
        a->current_sample >= 2352 / 4)
        return 0;
    const Adpcm *d = &cd->adpcm;
    const float f[] = {d->filter_state, d->dc_prev_x, d->dc_prev_y, d->gain_smooth, d->lp_y1, d->lp_y2};
    return d->step_index <= 48 && all_finite(f, sizeof(f) / sizeof(f[0])) && cd->fader_start_level >= 0.0 &&
           cd->fader_start_level <= 1.0;
}

/* Reads the whole block into pce, cd and hle (cd and hle: used only if the console has them), checking everything.
 * own = which console this one is. */
static PceStateResult decode(const uint8_t *data, size_t size, const Identity *own, Pce *pce, CdRom *cd, Hle *hle)
{
    if (size < HEADER_SIZE || memcmp(data, MAGIC, sizeof(MAGIC)) != 0)
        return PCE_STATE_DAMAGED;
    if (get(data + 8, 4) != PCE_STATE_FORMAT)
        return PCE_STATE_OTHER_FORMAT;
    if (get(data + 16, 4) != size)
        return PCE_STATE_DAMAGED;

    /* 1. All the sections whole, before reading any value */
    uint32_t count = (uint32_t)get(data + 12, 4), found = 0;
    for (size_t pos = HEADER_SIZE; pos < size; found++) {
        if (size - pos < SECTION_OVERHEAD)
            return PCE_STATE_DAMAGED;
        size_t length = (size_t)get(data + pos + 4, 4);
        if (length > size - pos - SECTION_OVERHEAD ||
            crc32_of(data + pos, 8 + length) != (uint32_t)get(data + pos + 8 + length, 4))
            return PCE_STATE_DAMAGED;
        pos += SECTION_OVERHEAD + length;
    }
    if (found != count)
        return PCE_STATE_DAMAGED;

    /* 2. The contents. The first section says which console it is, and with it which sections must follow */
    size_t pos = HEADER_SIZE;
    Identity id;
    memset(&id, 0, sizeof(id));
    for (int s = 0; s < S_COUNT; s++) {
        if (!section_used(s, own))
            continue;
        if (pos == size || memcmp(data + pos, SECTIONS[s].name, 4) != 0)
            return PCE_STATE_DAMAGED;
        size_t length = (size_t)get(data + pos + 4, 4);
        Io io;
        memset(&io, 0, sizeof(io));
        io.src = data + pos + 8;
        io.size = length;
        io_section(&io, s, &id, pce, cd, hle);
        if (io.bad || io.pos != length)
            return PCE_STATE_DAMAGED;
        pos += SECTION_OVERHEAD + length;
        if (s == S_IDENTITY) {
            if (id.rom_crc32 != own->rom_crc32 || id.rom_size != own->rom_size ||
                id.region_japan != own->region_japan || id.bios != own->bios)
                return PCE_STATE_OTHER_CONSOLE;
            if (id.has_cd != own->has_cd || id.sectors != own->sectors || id.toc_crc32 != own->toc_crc32)
                return PCE_STATE_OTHER_DISC;
        }
    }
    if (pos != size || !console_values_ok(pce) || (own->has_cd && !cd_values_ok(cd, own->sectors)))
        return PCE_STATE_DAMAGED;
    return PCE_STATE_OK;
}

typedef struct Scratch {
    Pce *pce;
    CdRom *cd;
    Hle *hle;
} Scratch;

static void scratch_free(Scratch *t)
{
    free(t->pce);
    free(t->cd);
    free(t->hle);
}

static int scratch_alloc(Scratch *t, const Identity *id)
{
    t->pce = (Pce *)calloc(1, sizeof(Pce));
    t->cd = id->has_cd ? (CdRom *)calloc(1, sizeof(CdRom)) : NULL;
    t->hle = id->bios ? (Hle *)calloc(1, sizeof(Hle)) : NULL;
    if (t->pce && (t->cd || !id->has_cd) && (t->hle || !id->bios))
        return 1;
    scratch_free(t);
    return 0;
}

PceStateResult pce_state_check(const Pce *pce, const uint8_t *data, size_t size)
{
    Identity own = identity_of(pce);
    Scratch t;
    if (!scratch_alloc(&t, &own))
        return PCE_STATE_NO_MEMORY;
    PceStateResult r = decode(data, size, &own, t.pce, t.cd, t.hle);
    scratch_free(&t);
    return r;
}

/* What does not come from the state but cannot stay as it was either (see state.h) */
static void load_settings(const Pce *now, Pce *pce, CdRom *cd)
{
    pce->psg.buffer_index = 0;
    psg_set_filter(&pce->psg, now->psg.filter);
    for (int i = 0; i < PCE_RAM_GEN_PAGES; i++)
        pce->ram_gen[i] = now->ram_gen[i] + 1;
    if (cd) {
        cd->adpcm.buffer_index = 0;
        cd->audio.buffer_index = 0;
        cd->audio.pc_mute = 0;
        cd->audio.pc_skip = 0;
        cd->audio.pc_sector_ok = 0;
    }
}

PceStateResult pce_state_load(Pce *pce, const uint8_t *data, size_t size, unsigned flags)
{
    Identity own = identity_of(pce);
    Scratch t;
    if (!scratch_alloc(&t, &own))
        return PCE_STATE_NO_MEMORY;
    /* The copies start as the running console: the fields that are not saved (pointers, settings...) keep its values,
     * and the pointers inside them still point to it when the copies go back. */
    memcpy(t.pce, pce, sizeof(Pce));
    if (t.cd)
        memcpy(t.cd, pce->cd, sizeof(CdRom));
    if (t.hle)
        memcpy(t.hle, pce->hle, sizeof(Hle));
    PceStateResult r = decode(data, size, &own, t.pce, t.cd, t.hle);
    if (r == PCE_STATE_OK) {
        load_settings(pce, t.pce, t.cd);
        if (t.cd && (flags & PCE_STATE_KEEP_BRAM))
            memcpy(t.cd->bram, pce->cd->bram, sizeof(t.cd->bram));
        memcpy(pce, t.pce, sizeof(Pce));
        if (t.cd)
            memcpy(pce->cd, t.cd, sizeof(CdRom));
        if (t.hle)
            memcpy(pce->hle, t.hle, sizeof(Hle));
    }
    scratch_free(&t);
    return r;
}

const char *pce_state_message(PceStateResult result)
{
    switch (result) {
    case PCE_STATE_OK: return "ok";
    case PCE_STATE_NOT_FRAME_END: return "the console is in the middle of a frame";
    case PCE_STATE_NO_MEMORY: return "out of memory";
    case PCE_STATE_DAMAGED: return "not a save state, or a damaged one";
    case PCE_STATE_OTHER_FORMAT: return "made by another version of the program";
    case PCE_STATE_OTHER_CONSOLE: return "made with another ROM or BIOS";
    case PCE_STATE_OTHER_DISC: return "made with another disc";
    }
    return "unknown";
}
