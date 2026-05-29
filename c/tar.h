/* ================================================================
 *  File:       tar.h
 *  Tool:       git-symlinks (C port)
 *  Coded by:   Claude Opus 4.7
 *  Copyright:  2026 Trenton Tompkins
 *  Email:      TrentTompkins@gmail.com
 *  Web:        trentontompkins.com  ·  tristate.digital
 *  GitHub:     github.com/tibberous/git-symlinks
 *  Phone:      (724) 431-5207
 * ================================================================
 *
 *  Minimal POSIX-ustar tar reader + writer with gzip via zlib, in C.
 *  Used to snapshot a directory's contents into the body of a
 *  git-symlinks marker file, and to extract it again on the receiving
 *  side when the original symlink target is unavailable.
 *
 *  Only regular files and directories are supported. uid/gid/mtime are
 *  not preserved — the snapshot is content-oriented, not archival.
 *  Byte-compatible with the C++ implementation in ../cpp/tar_writer.cpp.
 */
#ifndef GSL_TAR_H
#define GSL_TAR_H

#include <stddef.h>
#include <stdint.h>

/* A growable byte buffer used everywhere we build/return binary blobs. */
typedef struct {
    uint8_t *data;
    size_t   len;
    size_t   cap;
} gsl_buf;

void gsl_buf_init(gsl_buf *b);
void gsl_buf_free(gsl_buf *b);
/* Append `n` bytes; returns 0 on success, -1 on allocation failure. */
int  gsl_buf_append(gsl_buf *b, const void *src, size_t n);

/* Build a gzip-wrapped tar of every regular file under source_dir.
 * Writes the result into *out (caller frees via gsl_buf_free).
 * Returns 0 on success, non-zero on I/O or zlib failure. */
int gsl_build_targz(const char *source_dir, gsl_buf *out);

/* Extract a tar.gz blob into dest_dir. dest_dir is created if needed; we
 * create subdirs as needed. Returns 0 on success, non-zero on a
 * malformed archive or zlib failure. */
int gsl_extract_targz(const uint8_t *data, size_t len, const char *dest_dir);

#endif /* GSL_TAR_H */
