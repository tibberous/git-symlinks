/* ================================================================
 *  File:       tar.c
 *  Tool:       git-symlinks (C port)
 *  Coded by:   Claude Opus 4.7
 *  Copyright:  2026 Trenton Tompkins
 *  Email:      TrentTompkins@gmail.com
 *  Web:        trentontompkins.com  ·  tristate.digital
 *  GitHub:     github.com/tibberous/git-symlinks
 *  Phone:      (724) 431-5207
 * ================================================================ */
/* POSIX feature macros for opendir/readdir/mkdir/lstat under -std=c11. */
#ifndef _WIN32
  #define _POSIX_C_SOURCE 200809L
  #define _DEFAULT_SOURCE
#endif

#include "tar.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#ifdef _WIN32
  #include <windows.h>
  #include <direct.h>
#else
  #include <dirent.h>
  #include <sys/stat.h>
  #include <sys/types.h>
#endif

#define BLOCK 512

/* ── growable buffer ─────────────────────────────────────────────── */
void gsl_buf_init(gsl_buf *b) { b->data = NULL; b->len = 0; b->cap = 0; }

void gsl_buf_free(gsl_buf *b) {
    free(b->data);
    b->data = NULL; b->len = 0; b->cap = 0;
}

int gsl_buf_append(gsl_buf *b, const void *src, size_t n) {
    if (n == 0) return 0;
    if (b->len + n > b->cap) {
        size_t nc = b->cap ? b->cap : 64;
        while (nc < b->len + n) nc *= 2;
        uint8_t *p = (uint8_t *)realloc(b->data, nc);
        if (!p) return -1;
        b->data = p; b->cap = nc;
    }
    if (src) memcpy(b->data + b->len, src, n);
    else     memset(b->data + b->len, 0, n);
    b->len += n;
    return 0;
}

static int buf_append_zero(gsl_buf *b, size_t n) {
    return gsl_buf_append(b, NULL, n);
}

/* ── ustar header writing ────────────────────────────────────────── */
static void write_octal(char *dst, size_t fieldlen, uint64_t value) {
    /* POSIX ustar fields are octal, zero-padded, NUL-terminated. */
    char tmp[32];
    size_t slen;
    memset(dst, '0', fieldlen);
    if (value == 0) {
        tmp[0] = '0'; tmp[1] = '\0';
    } else {
        snprintf(tmp, sizeof(tmp), "%llo", (unsigned long long)value);
    }
    slen = strlen(tmp);
    if (slen >= fieldlen) {
        /* Keep the low fieldlen-1 digits (matches the C++ substr). */
        memmove(tmp, tmp + (slen - (fieldlen - 1)), fieldlen - 1);
        slen = fieldlen - 1;
        tmp[slen] = '\0';
    }
    memcpy(dst + (fieldlen - 1 - slen), tmp, slen);
    dst[fieldlen - 1] = '\0';
}

static void compute_checksum(char hdr[BLOCK]) {
    uint32_t sum = 0;
    size_t i;
    char buf[8];
    memset(hdr + 148, ' ', 8);
    for (i = 0; i < BLOCK; ++i) sum += (unsigned char)hdr[i];
    snprintf(buf, sizeof(buf), "%06o", sum);
    memcpy(hdr + 148, buf, 6);
    hdr[154] = '\0';
    hdr[155] = ' ';
}

static int emit_header(gsl_buf *out, const char *name, char typeflag,
                       uint64_t size, uint32_t mode) {
    char hdr[BLOCK];
    size_t nlen = strlen(name);
    memset(hdr, 0, BLOCK);
    if (nlen > 100) {
        fprintf(stderr, "tar: path too long (> 100 chars): %s\n", name);
        return -1;
    }
    memcpy(hdr, name, nlen);
    write_octal(hdr + 100, 8,  mode);   /* mode  */
    write_octal(hdr + 108, 8,  0);      /* uid   */
    write_octal(hdr + 116, 8,  0);      /* gid   */
    write_octal(hdr + 124, 12, size);   /* size  */
    write_octal(hdr + 136, 12, 0);      /* mtime */
    hdr[156] = typeflag;
    memcpy(hdr + 257, "ustar", 5);      /* magic   */
    hdr[262] = '\0';
    memcpy(hdr + 263, "00", 2);         /* version */
    compute_checksum(hdr);
    return gsl_buf_append(out, hdr, BLOCK);
}

static int emit_padding(gsl_buf *out, uint64_t size) {
    size_t pad = (size_t)((BLOCK - (size % BLOCK)) % BLOCK);
    if (pad) return buf_append_zero(out, pad);
    return 0;
}

/* ── gzip via zlib ───────────────────────────────────────────────── */
static int gzip_compress(const uint8_t *raw, size_t raw_len, gsl_buf *out) {
    z_stream zs;
    uint8_t chunk[1 << 16];
    int ret;
    memset(&zs, 0, sizeof(zs));
    if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED,
                     15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
        fprintf(stderr, "tar: deflateInit2 failed\n");
        return -1;
    }
    zs.next_in  = (Bytef *)raw;
    zs.avail_in = (uInt)raw_len;
    do {
        zs.next_out  = chunk;
        zs.avail_out = (uInt)sizeof(chunk);
        ret = deflate(&zs, Z_FINISH);
        if (ret == Z_STREAM_ERROR) { deflateEnd(&zs); return -1; }
        if (gsl_buf_append(out, chunk, sizeof(chunk) - zs.avail_out) != 0) {
            deflateEnd(&zs); return -1;
        }
    } while (ret != Z_STREAM_END);
    deflateEnd(&zs);
    return 0;
}

static int gzip_decompress(const uint8_t *gz, size_t gz_len, gsl_buf *out) {
    z_stream zs;
    uint8_t chunk[1 << 16];
    int ret;
    memset(&zs, 0, sizeof(zs));
    if (inflateInit2(&zs, 15 + 16) != Z_OK) {
        fprintf(stderr, "tar: inflateInit2 failed\n");
        return -1;
    }
    zs.next_in  = (Bytef *)gz;
    zs.avail_in = (uInt)gz_len;
    do {
        zs.next_out  = chunk;
        zs.avail_out = (uInt)sizeof(chunk);
        ret = inflate(&zs, Z_NO_FLUSH);
        if (ret == Z_STREAM_ERROR || ret == Z_NEED_DICT ||
            ret == Z_DATA_ERROR || ret == Z_MEM_ERROR) {
            inflateEnd(&zs);
            fprintf(stderr, "tar: inflate error %d\n", ret);
            return -1;
        }
        if (gsl_buf_append(out, chunk, sizeof(chunk) - zs.avail_out) != 0) {
            inflateEnd(&zs); return -1;
        }
    } while (ret != Z_STREAM_END);
    inflateEnd(&zs);
    return 0;
}

/* ── recursive directory walk (matches C++ recursive_directory_iterator
 *    output: dirs emit a trailing '/', files carry their bytes) ─────── */

/* Read entire file at `path` into *body. Returns 0 on success. */
static int read_whole_file(const char *path, gsl_buf *body) {
    FILE *f = fopen(path, "rb");
    uint8_t chunk[1 << 16];
    size_t n;
    if (!f) return -1;
    for (;;) {
        n = fread(chunk, 1, sizeof(chunk), f);
        if (n == 0) break;
        if (gsl_buf_append(body, chunk, n) != 0) { fclose(f); return -1; }
    }
    fclose(f);
    return 0;
}

/* Recurse over `disk_dir`; `rel` is the archive-relative path (POSIX
 * separators) of disk_dir without a trailing slash, "" for the root. */
static int walk_dir(gsl_buf *tar, const char *disk_dir, const char *rel) {
#ifdef _WIN32
    WIN32_FIND_DATAW fd;
    HANDLE h;
    wchar_t wpat[32768];
    char patbuf[32768];
    int wn;
    snprintf(patbuf, sizeof(patbuf), "%s\\*", disk_dir);
    wn = MultiByteToWideChar(CP_UTF8, 0, patbuf, -1, wpat, 32768);
    if (wn == 0) return -1;
    h = FindFirstFileW(wpat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0; /* empty dir is fine */
    do {
        char name8[1024];
        char child_disk[32768];
        char child_rel[32768];
        int is_dir;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
            continue;
        WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1,
                            name8, sizeof(name8), NULL, NULL);
        snprintf(child_disk, sizeof(child_disk), "%s\\%s", disk_dir, name8);
        if (rel[0])
            snprintf(child_rel, sizeof(child_rel), "%s/%s", rel, name8);
        else
            snprintf(child_rel, sizeof(child_rel), "%s", name8);
        is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (is_dir) {
            char arc[32768];
            snprintf(arc, sizeof(arc), "./%s/", child_rel);
            if (emit_header(tar, arc, '5', 0, 0755) != 0) { FindClose(h); return -1; }
            if (walk_dir(tar, child_disk, child_rel) != 0) { FindClose(h); return -1; }
        } else {
            char arc[32768];
            gsl_buf body;
            gsl_buf_init(&body);
            if (read_whole_file(child_disk, &body) != 0) { gsl_buf_free(&body); continue; }
            snprintf(arc, sizeof(arc), "./%s", child_rel);
            if (emit_header(tar, arc, '0', body.len, 0644) != 0 ||
                gsl_buf_append(tar, body.data, body.len) != 0 ||
                emit_padding(tar, body.len) != 0) {
                gsl_buf_free(&body); FindClose(h); return -1;
            }
            gsl_buf_free(&body);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return 0;
#else
    DIR *d = opendir(disk_dir);
    struct dirent *ent;
    if (!d) return 0;
    while ((ent = readdir(d)) != NULL) {
        char child_disk[8192];
        char child_rel[8192];
        struct stat st;
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        snprintf(child_disk, sizeof(child_disk), "%s/%s", disk_dir, ent->d_name);
        if (rel[0])
            snprintf(child_rel, sizeof(child_rel), "%s/%s", rel, ent->d_name);
        else
            snprintf(child_rel, sizeof(child_rel), "%s", ent->d_name);
        if (lstat(child_disk, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            char arc[8192];
            snprintf(arc, sizeof(arc), "./%s/", child_rel);
            if (emit_header(tar, arc, '5', 0, 0755) != 0) { closedir(d); return -1; }
            if (walk_dir(tar, child_disk, child_rel) != 0) { closedir(d); return -1; }
        } else if (S_ISREG(st.st_mode)) {
            char arc[8192];
            gsl_buf body;
            gsl_buf_init(&body);
            if (read_whole_file(child_disk, &body) != 0) { gsl_buf_free(&body); continue; }
            snprintf(arc, sizeof(arc), "./%s", child_rel);
            if (emit_header(tar, arc, '0', body.len, 0644) != 0 ||
                gsl_buf_append(tar, body.data, body.len) != 0 ||
                emit_padding(tar, body.len) != 0) {
                gsl_buf_free(&body); closedir(d); return -1;
            }
            gsl_buf_free(&body);
        }
    }
    closedir(d);
    return 0;
#endif
}

int gsl_build_targz(const char *source_dir, gsl_buf *out) {
    gsl_buf tar;
    int rc;
    gsl_buf_init(&tar);
    /* Always emit a "./" directory entry first so the archive is
     * self-describing — matches the C++ writer. */
    if (emit_header(&tar, "./", '5', 0, 0755) != 0) { gsl_buf_free(&tar); return -1; }
    if (walk_dir(&tar, source_dir, "") != 0) { gsl_buf_free(&tar); return -1; }
    /* Two zero blocks signal end-of-archive. */
    if (buf_append_zero(&tar, 2 * BLOCK) != 0) { gsl_buf_free(&tar); return -1; }
    rc = gzip_compress(tar.data, tar.len, out);
    gsl_buf_free(&tar);
    return rc;
}

/* ── extraction ──────────────────────────────────────────────────── */
static void make_dirs(const char *path) {
    /* mkdir -p over a copy of path, using the platform separators. */
    char buf[8192];
    size_t i, n;
    strncpy(buf, path, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    n = strlen(buf);
    for (i = 1; i < n; ++i) {
        if (buf[i] == '/' || buf[i] == '\\') {
            char sep = buf[i];
            buf[i] = '\0';
#ifdef _WIN32
            _mkdir(buf);
#else
            mkdir(buf, 0755);
#endif
            buf[i] = sep;
        }
    }
#ifdef _WIN32
    _mkdir(buf);
#else
    mkdir(buf, 0755);
#endif
}

/* Drop the file name component, return the parent dir into out. */
static void parent_of(const char *path, char *out, size_t outsz) {
    size_t i, last = 0;
    strncpy(out, path, outsz - 1);
    out[outsz - 1] = '\0';
    for (i = 0; out[i]; ++i) if (out[i] == '/' || out[i] == '\\') last = i;
    out[last] = '\0';
}

int gsl_extract_targz(const uint8_t *data, size_t len, const char *dest_dir) {
    gsl_buf tar;
    size_t pos = 0;
    gsl_buf_init(&tar);
    make_dirs(dest_dir);
    if (gzip_decompress(data, len, &tar) != 0) { gsl_buf_free(&tar); return -1; }

    while (pos + BLOCK <= tar.len) {
        const char *hdr = (const char *)(tar.data + pos);
        int all_zero = 1;
        size_t i;
        char name[101];
        const char *rel;
        uint64_t size = 0;
        char typeflag;
        char out_path[8192];

        for (i = 0; i < BLOCK; ++i) { if (hdr[i] != 0) { all_zero = 0; break; } }
        if (all_zero) break;

        memcpy(name, hdr, 100); name[100] = '\0';
        for (i = 0; i < 12; ++i) {
            char ch = hdr[124 + i];
            if (ch == ' ' || ch == '\0') break;
            if (ch < '0' || ch > '7') break;
            size = size * 8 + (uint64_t)(ch - '0');
        }
        typeflag = hdr[156];
        pos += BLOCK;

        /* Strip leading "./" if present. */
        rel = name;
        if (rel[0] == '.' && rel[1] == '/') rel += 2;

        if (rel[0] == '\0') {
            /* The "./" root entry — nothing to create beyond dest_dir. */
        } else {
            snprintf(out_path, sizeof(out_path), "%s/%s", dest_dir, rel);
            if (typeflag == '5') {
                make_dirs(out_path);
            } else if (typeflag == '0' || typeflag == '\0') {
                char par[8192];
                parent_of(out_path, par, sizeof(par));
                if (par[0]) make_dirs(par);
                {
                    FILE *f = fopen(out_path, "wb");
                    if (f) {
                        if (size && pos + size <= tar.len) {
                            fwrite(tar.data + pos, 1, (size_t)size, f);
                        }
                        fclose(f);
                    }
                }
            }
        }

        pos += (size_t)size;
        if (size % BLOCK) pos += BLOCK - (size_t)(size % BLOCK);
    }

    gsl_buf_free(&tar);
    return 0;
}
