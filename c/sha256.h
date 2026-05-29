/* ================================================================
 *  File:       sha256.h
 *  Tool:       git-symlinks (C port)
 *  Coded by:   Claude Opus 4.7
 *  Copyright:  2026 Trenton Tompkins
 *  Email:      TrentTompkins@gmail.com
 *  Web:        trentontompkins.com  ·  tristate.digital
 *  GitHub:     github.com/tibberous/git-symlinks
 *  Phone:      (724) 431-5207
 * ================================================================
 *
 *  Minimal SHA-256 implementation in C (FIPS-180-4). Used to hash the
 *  snapshot body before encoding it into the git-symlinks marker
 *  header. No dependencies beyond stdint. Plain C port of the C++
 *  gsl::Sha256 class — bit-identical output.
 */
#ifndef GSL_SHA256_H
#define GSL_SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t state[8];
    uint64_t bitcount;
    uint8_t  buffer[64];
    size_t   buffer_len;
} gsl_sha256;

void gsl_sha256_init(gsl_sha256 *s);
void gsl_sha256_update(gsl_sha256 *s, const void *data, size_t len);
void gsl_sha256_final(gsl_sha256 *s, uint8_t out[32]);

/* Convenience: one-shot. Writes 64-char lowercase hex + NUL into out_hex
 * (which must hold at least 65 bytes). */
void gsl_sha256_hex(const void *data, size_t len, char out_hex[65]);

#endif /* GSL_SHA256_H */
