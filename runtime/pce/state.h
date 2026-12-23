/*
 * Save states: the whole console (CPU, RAM, video, sound, CD drive) written to a block of memory and read back,
 * so that it goes on exactly from there. It knows nothing about files, slots or games: whoever uses it stores the
 * block and adds what it needs around it.
 *
 * When: between two frames (after pce_run_frame), with the CPU between two instructions and the frame's sound
 * already taken. In the middle of a frame pce_state_save refuses (PCE_STATE_NOT_FRAME_END).
 *
 * Format: "PCESTATE", format number, number of sections, total size; then the sections, always in the same order:
 * name (4 letters), length, contents, CRC32 (of the name, the length and the contents). Little-endian, every field
 * with a fixed width, floating point as its bits, no pointers and no padding: the same on every system. Any change to
 * the saved fields must raise PCE_STATE_FORMAT; a state with another number is refused (no conversion).
 *
 * Loading decodes and checks everything in a copy and only then changes the console: a refused state leaves the
 * console exactly as it was. The values used as indexes or divisors are checked too, not only the CRCs.
 *
 * What does not come from the state (it stays as it is in the running console):
 *  - the ROM, the disc, the recompiled code, hooks, observers and the PC version's settings (mix, game_patch...);
 *    the chip filter follows the current setting (psg_set_filter);
 *  - the last finished image and its sound: the next frame replaces them;
 *  - the RAM write counters (ram_gen): they all go up by 1 instead of going back, so that the recompiled code checks
 *    its bytes again (HuRamSig). Going back could repeat an old sum over different bytes;
 *  - what the PC version did to the CD music (pc_skip, pc_mute): zeroed.
 * Observers that follow the console from outside (coverage, RAM origin, the scanline log) are not told: whoever turned
 * them on starts them again.
 */
#ifndef PCE_STATE_H
#define PCE_STATE_H

#include <stddef.h>
#include <stdint.h>

#include "pce/pce.h"

#define PCE_STATE_FORMAT 1

typedef enum PceStateResult {
    PCE_STATE_OK,
    PCE_STATE_NOT_FRAME_END, /* save: the console is in the middle of a frame */
    PCE_STATE_NO_MEMORY,
    PCE_STATE_DAMAGED,       /* not a state, cut short, or with wrong contents */
    PCE_STATE_OTHER_FORMAT,  /* made by a version of the program with another format number */
    PCE_STATE_OTHER_CONSOLE, /* another ROM/BIOS, region or kind of BIOS (real, or rewritten in C) */
    PCE_STATE_OTHER_DISC     /* another disc (table of contents), or with and without a CD drive */
} PceStateResult;

/* pce_state_load: the CD save RAM (BRAM) keeps what it has now, instead of the state's contents */
#define PCE_STATE_KEEP_BRAM 1u

/* Writes the console's state to a new block (*data, freed with free()) of *size bytes. Does not change the console. */
PceStateResult pce_state_save(const Pce *pce, uint8_t **data, size_t *size);
/* Loads a state into a console that has already been reset, with the same ROM and disc. Anything other than
 * PCE_STATE_OK: the console has not changed. */
PceStateResult pce_state_load(Pce *pce, const uint8_t *data, size_t size, unsigned flags);
/* Would pce_state_load accept it? Only reads what never changes in a running console (ROM, region, disc), so it can
 * be called while another thread runs it. */
PceStateResult pce_state_check(const Pce *pce, const uint8_t *data, size_t size);
/* The result in English, for logs */
const char *pce_state_message(PceStateResult result);

#endif
