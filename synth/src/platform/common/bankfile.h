/* Loader for bank.bin produced by tools/bank_build.py.
 *
 * Layout (little-endian):
 *   "LA32BANK" u32 version u32 n_waves u32 pcm_offset(bytes) u32 pcm_samples
 *   n_waves x { u32 offset, u32 length, u32 loop_start, u32 loop_len,
 *               i32 root_pitch(Q8.24), i32 gain(Q8.24), u8 codec, 3 pad }
 *   int16 pcm[pcm_samples]
 * Version 2 (tools/fit_bank.py bank_qx.bin) adds u32 code_offset, u32 code_bytes to the
 * header (32 bytes) and the coded streams after the PCM; codec 4 waves index them.
 */
#ifndef BANKFILE_H
#define BANKFILE_H

#include "la_bank.h"

typedef struct {
    la_bank_t  bank;
    la_wave_t *waves;
    int16_t   *pcm;
    uint8_t   *code;
    la_qx_state_t *qx_loop;
} bankfile_t;

/* Returns 0 on success; the bank is then usable via &bf->bank. */
int  bankfile_load(bankfile_t *bf, const char *path);
void bankfile_free(bankfile_t *bf);

#endif
