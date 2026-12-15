#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bankfile.h"

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

int bankfile_load(bankfile_t *bf, const char *path)
{
    memset(bf, 0, sizeof *bf);
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    uint8_t hdr[32];
    if (fread(hdr, 1, 24, f) != 24 || memcmp(hdr, "LA32BANK", 8)) { fclose(f); return -1; }
    uint32_t ver = rd32(hdr + 8), hlen = ver == 2 ? 32u : 24u;
    if ((ver != 1 && ver != 2) || (ver == 2 && fread(hdr + 24, 1, 8, f) != 8)) { fclose(f); return -1; }
    uint32_t n = rd32(hdr + 12), pcm_off = rd32(hdr + 16), pcm_n = rd32(hdr + 20);
    uint32_t code_off = ver == 2 ? rd32(hdr + 24) : 0, code_n = ver == 2 ? rd32(hdr + 28) : 0;
    if (n == 0 || n > 4096 || pcm_off != hlen + 32 * n || pcm_n > (1u << 26) || code_n > (1u << 26)
        || (ver == 2 && code_off != pcm_off + 2 * pcm_n)) { fclose(f); return -1; }   /* MT-32 128 (+ CM-32L 128) + GM 256 */
    bf->waves = calloc(n, sizeof *bf->waves);
    bf->pcm = malloc((size_t)pcm_n * 2 + 2);
    uint8_t *tbl = malloc(32 * n);
    if (!bf->waves || !bf->pcm || !tbl) { free(tbl); bankfile_free(bf); fclose(f); return -1; }
    if (fread(tbl, 1, 32 * n, f) != 32 * n) { free(tbl); bankfile_free(bf); fclose(f); return -1; }
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *p = tbl + 32 * i;
        la_wave_t *w = &bf->waves[i];
        w->offset     = rd32(p);
        w->length     = rd32(p + 4);
        w->loop_start = rd32(p + 8);
        w->loop_len   = rd32(p + 12);
        w->root_pitch = (la_log_t)rd32(p + 16);
        w->gain       = (la_log_t)rd32(p + 20);
        w->codec      = p[24];
        int bad = w->loop_start + w->loop_len > w->length;
        if (w->codec == LA_CODEC_QOAX) bad |= w->offset >= code_n || (w->loop_len && w->loop_start + w->loop_len != w->length);
        else bad |= w->offset + w->length > pcm_n;
        if (bad) { free(tbl); bankfile_free(bf); fclose(f); return -1; }
    }
    free(tbl);
    uint8_t *raw = (uint8_t *)bf->pcm;
    if (fread(raw, 1, (size_t)pcm_n * 2, f) != (size_t)pcm_n * 2) { bankfile_free(bf); fclose(f); return -1; }
    for (uint32_t i = 0; i < pcm_n; i++)                 /* little-endian to host */
        bf->pcm[i] = (int16_t)((uint16_t)raw[2 * i] | ((uint16_t)raw[2 * i + 1] << 8));
    bf->pcm[pcm_n] = 0;
    if (code_n) {
        bf->code = malloc(code_n + 8);                      /* + slack: the bit reader may look a byte past a stream */
        bf->qx_loop = calloc(n, sizeof *bf->qx_loop);
        static la_qx_dec_t scratch;
        if (!bf->code || !bf->qx_loop || fread(bf->code, 1, code_n, f) != code_n) { bankfile_free(bf); fclose(f); return -1; }
        memset(bf->code + code_n, 0, 8);
        for (uint32_t i = 0; i < n; i++) {
            const la_wave_t *w = &bf->waves[i];
            if (w->codec == LA_CODEC_QOAX && w->loop_len)
                la_qx_snapshot(&bf->qx_loop[i], &scratch, bf->code + w->offset, w->length, w->loop_start);
        }
    }
    bf->bank.n_waves = n;
    bf->bank.waves = bf->waves;
    bf->bank.pcm = bf->pcm;
    bf->bank.code = bf->code;
    bf->bank.qx_loop = bf->qx_loop;
    fclose(f);
    return 0;
}

void bankfile_free(bankfile_t *bf)
{
    free(bf->waves);
    free(bf->pcm);
    free(bf->code);
    free(bf->qx_loop);
    memset(bf, 0, sizeof *bf);
}
