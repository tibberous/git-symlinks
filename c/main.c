/* ================================================================
 *  File:       main.c
 *  Tool:       git-symlinks (C port)
 *  Coded by:   Claude Opus 4.7
 *  Copyright:  2026 Trenton Tompkins
 *  Email:      TrentTompkins@gmail.com
 *  Web:        trentontompkins.com  ·  tristate.digital
 *  GitHub:     github.com/tibberous/git-symlinks
 *  Phone:      (724) 431-5207
 * ================================================================
 *
 *  Entry point + every subcommand for `git-symlinks`, in plain C
 *  (C11). A mechanical port of ../cpp/main.cpp — same behavior, same
 *  byte-identical marker format, so a marker written by the C++ binary
 *  is readable by this one and vice versa. See README.md / WHITEPAPER.md
 *  at the project root for the architecture + consent-UX security model.
 *
 *  Surfaces only documented, frozen Git APIs:
 *   - `git rev-parse --show-toplevel`        (locate repo root)
 *   - `git rev-parse --git-dir`              (locate .git dir)
 *   - `git hash-object -w <file>`            (write marker blob)
 *   - `git update-index --add --cacheinfo`   (stage marker by SHA)
 *   - `git ls-files`                         (walk tracked paths)
 *   - `.git/hooks/post-checkout`             (rebuild dispatch)
 */
/* Expose POSIX functions (popen/pclose/lstat/readlink/symlink) on glibc.
 * Under strict -std=c11 these are hidden unless we request POSIX.1-2008.
 * Must precede every include. No-op on Windows (MinGW exposes them anyway). */
#ifndef _WIN32
  #define _POSIX_C_SOURCE 200809L
  #define _DEFAULT_SOURCE
#endif

#include "sha256.h"
#include "tar.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
  #include <windows.h>
  #include <direct.h>
  #include <io.h>
  #define POPEN  _popen
  #define PCLOSE _pclose
#else
  #include <unistd.h>
  #include <dirent.h>
  #include <sys/stat.h>
  #include <sys/types.h>
  #define POPEN  popen
  #define PCLOSE pclose
#endif

/* ── constants ────────────────────────────────────────────────────── */
static const char MARKER_PREFIX[] = "__GIT_SYMLINKS__\n";
static const char MARKER_END[]    = "--END-HEADER--\n";
#define MARKER_PREFIX_LEN 17  /* strlen("__GIT_SYMLINKS__\n") */
#define MARKER_END_LEN    15  /* strlen("--END-HEADER--\n")   */
static const char CONFIG_DIR[]    = "info/git-symlinks"; /* under .git/ */

/* ── small string buffer for command output ──────────────────────── */
typedef struct { int rc; char *out; size_t out_len; } Run;

/* Run a command, capture stdout (+stderr via 2>&1). Caller frees r.out. */
static Run run_capture(const char *cmd) {
    Run r; gsl_buf b; char full[8192]; char chunk[4096]; size_t n; FILE *p;
    r.rc = -1; r.out = NULL; r.out_len = 0;
    gsl_buf_init(&b);
    snprintf(full, sizeof(full), "%s 2>&1", cmd);
    p = POPEN(full, "r");
    if (!p) { r.out = (char *)calloc(1, 1); return r; }
    while ((n = fread(chunk, 1, sizeof(chunk), p)) > 0)
        gsl_buf_append(&b, chunk, n);
    r.rc = PCLOSE(p);
    gsl_buf_append(&b, "", 1); /* NUL terminate */
    r.out = (char *)b.data;
    r.out_len = b.len ? b.len - 1 : 0;
    return r;
}

/* ── string helpers ───────────────────────────────────────────────── */
/* Trim leading/trailing whitespace in place; returns the string. */
static char *trim(char *s) {
    size_t i, n;
    char *start = s;
    while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n')
        start++;
    n = strlen(start);
    if (start != s) memmove(s, start, n + 1);
    i = strlen(s);
    while (i > 0) {
        char c = s[i - 1];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') s[--i] = '\0';
        else break;
    }
    return s;
}

/* Convert backslashes to forward slashes in place (generic_string()). */
static void to_posix(char *s) {
    for (; *s; ++s) if (*s == '\\') *s = '/';
}

/* Quote a single path argument for the shell. */
static void shquote(const char *s, char *out, size_t outsz) {
    size_t o = 0;
#ifdef _WIN32
    if (o < outsz - 1) out[o++] = '"';
    for (; *s && o < outsz - 2; ++s) {
        if (*s == '"') { if (o < outsz - 3) { out[o++] = '\\'; out[o++] = '"'; } }
        else out[o++] = *s;
    }
    if (o < outsz - 1) out[o++] = '"';
#else
    if (o < outsz - 1) out[o++] = '\'';
    for (; *s && o < outsz - 5; ++s) {
        if (*s == '\'') { out[o++]='\''; out[o++]='\\'; out[o++]='\''; out[o++]='\''; }
        else out[o++] = *s;
    }
    if (o < outsz - 1) out[o++] = '\'';
#endif
    out[o] = '\0';
}

/* ── filesystem predicates ────────────────────────────────────────── */
static int path_exists(const char *p) {
#ifdef _WIN32
    return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES;
#else
    struct stat st; return stat(p, &st) == 0 || lstat(p, &st) == 0;
#endif
}

static int is_dir(const char *p) {
#ifdef _WIN32
    DWORD a = GetFileAttributesA(p);
    if (a == INVALID_FILE_ATTRIBUTES) return 0;
    return (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat st; if (stat(p, &st) != 0) return 0; return S_ISDIR(st.st_mode);
#endif
}

static int is_regular_file(const char *p) {
#ifdef _WIN32
    DWORD a = GetFileAttributesA(p);
    if (a == INVALID_FILE_ATTRIBUTES) return 0;
    return (a & FILE_ATTRIBUTE_DIRECTORY) == 0 &&
           (a & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
#else
    struct stat st; if (stat(p, &st) != 0) return 0; return S_ISREG(st.st_mode);
#endif
}

/* ── symlink detection / read / create ───────────────────────────── */
static int is_link(const char *p) {
#ifdef _WIN32
    /* MinGW's lstat misses Windows reparse-point symlinks. Use the Win32
     * attribute check, which catches both real symlinks and junctions. */
    DWORD attrs = GetFileAttributesA(p);
    if (attrs == INVALID_FILE_ATTRIBUTES) return 0;
    return (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    struct stat st; if (lstat(p, &st) != 0) return 0; return S_ISLNK(st.st_mode);
#endif
}

#ifdef _WIN32
/* Locally-declared REPARSE_DATA_BUFFER (avoids ntifs.h dependency). */
typedef struct {
    ULONG  ReparseTag;
    USHORT ReparseDataLength;
    USHORT Reserved;
    union {
        struct {
            USHORT SubstituteNameOffset;
            USHORT SubstituteNameLength;
            USHORT PrintNameOffset;
            USHORT PrintNameLength;
            ULONG  Flags;
            WCHAR  PathBuffer[1];
        } Symlink;
        struct {
            USHORT SubstituteNameOffset;
            USHORT SubstituteNameLength;
            USHORT PrintNameOffset;
            USHORT PrintNameLength;
            WCHAR  PathBuffer[1];
        } MountPoint;
        struct { UCHAR DataBuffer[1]; } Generic;
    } u;
} GslReparseData;

#define GSL_TAG_SYMLINK     0xA000000CUL
#define GSL_TAG_MOUNT_POINT 0xA0000003UL
#define GSL_FSCTL_GET_REPARSE 0x900a8UL
#define GSL_MAX_REPARSE 16384

/* Read a Windows reparse-point symlink target into out (UTF-8). Returns 0
 * on success, -1 on failure. */
static int read_symlink_target_win(const char *p, char *out, size_t outsz) {
    wchar_t wp[32768];
    HANDLE h;
    BYTE *buf;
    DWORD bytes = 0;
    BOOL ok;
    GslReparseData *rb;
    const WCHAR *base;
    size_t len;
    wchar_t target[16384];
    int n;

    if (MultiByteToWideChar(CP_UTF8, 0, p, -1, wp, 32768) == 0) return -1;
    h = CreateFileW(wp, 0,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING,
                    FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
                    NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    buf = (BYTE *)malloc(GSL_MAX_REPARSE);
    if (!buf) { CloseHandle(h); return -1; }
    ok = DeviceIoControl(h, GSL_FSCTL_GET_REPARSE, NULL, 0,
                         buf, GSL_MAX_REPARSE, &bytes, NULL);
    CloseHandle(h);
    if (!ok) { free(buf); return -1; }
    rb = (GslReparseData *)buf;
    if (rb->ReparseTag == GSL_TAG_SYMLINK) {
        base = rb->u.Symlink.PathBuffer + rb->u.Symlink.PrintNameOffset / sizeof(WCHAR);
        len  = rb->u.Symlink.PrintNameLength / sizeof(WCHAR);
    } else if (rb->ReparseTag == GSL_TAG_MOUNT_POINT) {
        base = rb->u.MountPoint.PathBuffer + rb->u.MountPoint.PrintNameOffset / sizeof(WCHAR);
        len  = rb->u.MountPoint.PrintNameLength / sizeof(WCHAR);
    } else {
        free(buf); return -1;
    }
    if (len >= 16384) len = 16383;
    memcpy(target, base, len * sizeof(WCHAR));
    target[len] = L'\0';
    free(buf);
    /* Strip "\??\" prefix if present. */
    {
        const wchar_t *t = target;
        if (len > 4 && t[0]==L'\\' && t[1]==L'?' && t[2]==L'?' && t[3]==L'\\')
            t = target + 4;
        n = WideCharToMultiByte(CP_UTF8, 0, t, -1, out, (int)outsz, NULL, NULL);
        return n > 0 ? 0 : -1;
    }
}
#endif

/* Read a symlink's raw target into out. Returns 0 on success. */
static int read_link(const char *p, char *out, size_t outsz) {
#ifdef _WIN32
    return read_symlink_target_win(p, out, outsz);
#else
    ssize_t n = readlink(p, out, outsz - 1);
    if (n < 0) return -1;
    out[n] = '\0';
    return 0;
#endif
}

/* Create a symlink link -> target. Returns 0 on success. */
static int create_link(const char *target, const char *link, int target_is_dir) {
#ifdef _WIN32
    wchar_t wl[32768], wt[32768];
    DWORD flags = (target_is_dir ? 0x1 : 0)  /* SYMBOLIC_LINK_FLAG_DIRECTORY */
                | 0x2;                        /* ALLOW_UNPRIVILEGED_CREATE (Dev Mode) */
    if (MultiByteToWideChar(CP_UTF8, 0, link,   -1, wl, 32768) == 0) return -1;
    if (MultiByteToWideChar(CP_UTF8, 0, target, -1, wt, 32768) == 0) return -1;
    if (!CreateSymbolicLinkW(wl, wt, flags)) return -1;
    return 0;
#else
    return symlink(target, link);
#endif
}

/* ── path joins / relativization (string-level, POSIX-ish) ────────── */
/* Make an absolute path from a possibly-relative one (does NOT resolve
 * symlinks — mirrors fs::absolute, not fs::canonical). */
static void make_absolute(const char *in, char *out, size_t outsz) {
#ifdef _WIN32
    if (GetFullPathNameA(in, (DWORD)outsz, out, NULL) == 0) {
        strncpy(out, in, outsz - 1); out[outsz - 1] = '\0';
    }
#else
    if (in[0] == '/') { strncpy(out, in, outsz - 1); out[outsz - 1] = '\0'; }
    else {
        char cwd[8192];
        if (getcwd(cwd, sizeof(cwd))) snprintf(out, outsz, "%s/%s", cwd, in);
        else { strncpy(out, in, outsz - 1); out[outsz - 1] = '\0'; }
    }
#endif
}

/* Compute path relative to base (both should be POSIX-normalized abs
 * paths). Returns 0 and writes into out on success; -1 if `p` is not
 * under `base`. Case-insensitive on Windows. */
static int relative_to(const char *p, const char *base, char *out, size_t outsz) {
    size_t bl = strlen(base);
    int match;
#ifdef _WIN32
    match = (_strnicmp(p, base, bl) == 0);
#else
    match = (strncmp(p, base, bl) == 0);
#endif
    if (!match) return -1;
    if (p[bl] == '/') {
        strncpy(out, p + bl + 1, outsz - 1); out[outsz - 1] = '\0';
    } else if (p[bl] == '\0') {
        out[0] = '\0';
    } else {
        return -1;
    }
    return 0;
}

/* Last path component (filename), into out. */
static void base_name(const char *p, char *out, size_t outsz) {
    const char *slash = p, *q;
    for (q = p; *q; ++q) if (*q == '/' || *q == '\\') slash = q + 1;
    strncpy(out, slash, outsz - 1); out[outsz - 1] = '\0';
}

/* Parent directory of p, into out. */
static void dir_name(const char *p, char *out, size_t outsz) {
    size_t i, last = 0; int found = 0;
    strncpy(out, p, outsz - 1); out[outsz - 1] = '\0';
    for (i = 0; out[i]; ++i) if (out[i] == '/' || out[i] == '\\') { last = i; found = 1; }
    if (found) out[last] = '\0'; else out[0] = '\0';
}

/* Resolve the absolute target of a symlink (read it, join to parent if
 * relative, normalize). */
static void resolve_target(const char *link, char *out, size_t outsz) {
    char raw[8192];
    if (read_link(link, raw, sizeof(raw)) != 0) { out[0] = '\0'; return; }
    {
        int absolute;
#ifdef _WIN32
        absolute = (raw[0] && raw[1] == ':') || (raw[0] == '\\' && raw[1] == '\\');
#else
        absolute = (raw[0] == '/');
#endif
        if (absolute) {
            make_absolute(raw, out, outsz);
        } else {
            char parent[8192], joined[8192];
            dir_name(link, parent, sizeof(parent));
            snprintf(joined, sizeof(joined), "%s/%s", parent, raw);
            make_absolute(joined, out, outsz);
        }
    }
    to_posix(out);
}

/* ── git dir / repo root ─────────────────────────────────────────── */
static int git_path_cached(const char *cmd, char *out, size_t outsz) {
    Run r = run_capture(cmd);
    if (r.rc != 0 || !r.out || r.out[0] == '\0') { free(r.out); return -1; }
    trim(r.out);
    strncpy(out, r.out, outsz - 1); out[outsz - 1] = '\0';
    free(r.out);
    return 0;
}

static void repo_root(char *out, size_t outsz) {
    if (git_path_cached("git rev-parse --show-toplevel", out, outsz) != 0) {
        fprintf(stderr, "ERR: not inside a git repo (or `git` not on PATH)\n");
        exit(1);
    }
    to_posix(out);
}

static void git_dir(char *out, size_t outsz) {
    char raw[8192];
    if (git_path_cached("git rev-parse --git-dir", raw, sizeof(raw)) != 0) {
        fprintf(stderr, "ERR: not inside a git repo\n");
        exit(1);
    }
    {
        int absolute;
#ifdef _WIN32
        absolute = (raw[0] && raw[1] == ':') || (raw[0] == '\\' && raw[1] == '\\') ||
                   (raw[0] == '/' && raw[1] == '/');
#else
        absolute = (raw[0] == '/');
#endif
        if (absolute) { strncpy(out, raw, outsz - 1); out[outsz - 1] = '\0'; }
        else make_absolute(raw, out, outsz);
    }
    to_posix(out);
}

/* ── config (.git/info/git-symlinks/config.ini, INI format like C++) ── */
typedef struct {
    int    always_continue;
    char **approved;
    size_t approved_n;
} Config;

static void config_init(Config *c) { c->always_continue = 0; c->approved = NULL; c->approved_n = 0; }
static void config_free(Config *c) {
    size_t i; for (i = 0; i < c->approved_n; ++i) free(c->approved[i]);
    free(c->approved); c->approved = NULL; c->approved_n = 0;
}
static void config_add_approved(Config *c, const char *s) {
    char **np = (char **)realloc(c->approved, (c->approved_n + 1) * sizeof(char *));
    if (!np) return;
    c->approved = np;
    c->approved[c->approved_n] = strdup(s);
    c->approved_n++;
}

static void config_file_path(char *out, size_t outsz) {
    char gd[8192]; git_dir(gd, sizeof(gd));
    snprintf(out, outsz, "%s/%s/config.ini", gd, CONFIG_DIR);
}

static void load_config(Config *c) {
    char path[8192]; FILE *f; char line[8192];
    config_init(c);
    config_file_path(path, sizeof(path));
    f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        char *eq, *k, *v;
        trim(line);
        if (line[0] == '\0' || line[0] == '#') continue;
        eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        k = trim(line);
        v = trim(eq + 1);
        if (strcmp(k, "always_continue") == 0)
            c->always_continue = (strcmp(v, "true") == 0 || strcmp(v, "1") == 0);
        else if (strcmp(k, "approved") == 0)
            config_add_approved(c, v);
    }
    fclose(f);
}

static void mkdirs(const char *path); /* fwd */

static void save_config(const Config *c) {
    char path[8192], parent[8192]; FILE *f; size_t i;
    config_file_path(path, sizeof(path));
    dir_name(path, parent, sizeof(parent));
    mkdirs(parent);
    f = fopen(path, "w");
    if (!f) return;
    fputs("# git-symlinks per-repo consent state\n", f);
    fputs("version=1\n", f);
    fprintf(f, "always_continue=%s\n", c->always_continue ? "true" : "false");
    for (i = 0; i < c->approved_n; ++i) fprintf(f, "approved=%s\n", c->approved[i]);
    fclose(f);
}

/* ── mkdir -p ─────────────────────────────────────────────────────── */
static void mkdirs(const char *path) {
    char buf[8192]; size_t i, n;
    strncpy(buf, path, sizeof(buf) - 1); buf[sizeof(buf) - 1] = '\0';
    n = strlen(buf);
    for (i = 1; i < n; ++i) {
        if (buf[i] == '/' || buf[i] == '\\') {
            char sep = buf[i]; buf[i] = '\0';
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

/* ── file read whole ─────────────────────────────────────────────── */
static int read_file_bytes(const char *path, gsl_buf *out) {
    FILE *f = fopen(path, "rb");
    uint8_t chunk[1 << 16]; size_t n;
    if (!f) return -1;
    for (;;) { n = fread(chunk, 1, sizeof(chunk), f); if (n == 0) break;
               if (gsl_buf_append(out, chunk, n) != 0) { fclose(f); return -1; } }
    fclose(f);
    return 0;
}

/* ── target size counting (for the consent box) ──────────────────── */
typedef struct { uint64_t files; uint64_t bytes; } TargetInfo;

static void count_target_rec(const char *dir, TargetInfo *t) {
#ifdef _WIN32
    WIN32_FIND_DATAA fd; HANDLE h; char pat[8192];
    snprintf(pat, sizeof(pat), "%s\\*", dir);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        char child[8192];
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
        snprintf(child, sizeof(child), "%s\\%s", dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            count_target_rec(child, t);
        } else {
            LARGE_INTEGER sz; sz.LowPart = fd.nFileSizeLow; sz.HighPart = (LONG)fd.nFileSizeHigh;
            t->files++; t->bytes += (uint64_t)sz.QuadPart;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir); struct dirent *e;
    if (!d) return;
    while ((e = readdir(d)) != NULL) {
        char child[8192]; struct stat st;
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        snprintf(child, sizeof(child), "%s/%s", dir, e->d_name);
        if (lstat(child, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) count_target_rec(child, t);
        else if (S_ISREG(st.st_mode)) { t->files++; t->bytes += (uint64_t)st.st_size; }
    }
    closedir(d);
#endif
}

static TargetInfo count_target(const char *target) {
    TargetInfo t; t.files = 0; t.bytes = 0;
    if (is_regular_file(target)) {
#ifdef _WIN32
        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (GetFileAttributesExA(target, GetFileExInfoStandard, &fad)) {
            LARGE_INTEGER sz; sz.LowPart = fad.nFileSizeLow; sz.HighPart = (LONG)fad.nFileSizeHigh;
            t.files = 1; t.bytes = (uint64_t)sz.QuadPart;
        }
#else
        struct stat st; if (stat(target, &st) == 0) { t.files = 1; t.bytes = (uint64_t)st.st_size; }
#endif
        return t;
    }
    if (!is_dir(target)) return t;
    count_target_rec(target, &t);
    return t;
}

/* ── marker build / parse ────────────────────────────────────────── */
typedef struct {
    char     target_raw[8192];
    char     target_resolved[8192];
    char     kind[16];
    char     sha256_hex[65];
    uint64_t size;
    const uint8_t *body;   /* points into the source blob */
    size_t   body_len;
} Marker;

/* Build a marker blob for the given symlink into *out. Returns 0. */
static int build_marker(const char *link, gsl_buf *out) {
    char raw[8192], abs[8192], kind[16];
    gsl_buf body; char sha[65]; char hdr[20000];
    gsl_buf_init(&body);

    if (read_link(link, raw, sizeof(raw)) != 0) raw[0] = '\0';
    to_posix(raw);
    resolve_target(link, abs, sizeof(abs));

    if (is_dir(abs)) {
        strcpy(kind, "dir");
        if (gsl_build_targz(abs, &body) != 0) { gsl_buf_free(&body); return -1; }
    } else if (is_regular_file(abs)) {
        strcpy(kind, "file");
        if (read_file_bytes(abs, &body) != 0) { gsl_buf_free(&body); return -1; }
    } else {
        strcpy(kind, "missing");
    }

    gsl_sha256_hex(body.data, body.len, sha);

    {
        time_t now = time(NULL);
        char tbuf[32];
        strftime(tbuf, sizeof(tbuf), "%Y-%m-%dT%H:%M:%S", localtime(&now));
        snprintf(hdr, sizeof(hdr),
                 "%s"
                 "target=%s\n"
                 "target_resolved=%s\n"
                 "kind=%s\n"
                 "sha256=%s\n"
                 "size=%llu\n"
                 "created=%s\n"
                 "%s",
                 MARKER_PREFIX, raw, abs, kind, sha,
                 (unsigned long long)body.len, tbuf, MARKER_END);
    }

    gsl_buf_append(out, hdr, strlen(hdr));
    gsl_buf_append(out, body.data, body.len);
    gsl_buf_free(&body);
    return 0;
}

/* Parse a marker blob. Returns 0 on success, -1 if not a marker. */
static int parse_marker(const uint8_t *blob, size_t len, Marker *m) {
    const uint8_t *endpos = NULL; size_t i;
    char hdr[20000]; size_t hdrlen; char *line, *save;
    memset(m, 0, sizeof(*m));
    if (len < MARKER_PREFIX_LEN) return -1;
    if (memcmp(blob, MARKER_PREFIX, MARKER_PREFIX_LEN) != 0) return -1;
    /* locate MARKER_END */
    for (i = MARKER_PREFIX_LEN; i + MARKER_END_LEN <= len; ++i) {
        if (memcmp(blob + i, MARKER_END, MARKER_END_LEN) == 0) { endpos = blob + i; break; }
    }
    if (!endpos) return -1;
    hdrlen = (size_t)(endpos - (blob + MARKER_PREFIX_LEN));
    if (hdrlen >= sizeof(hdr)) hdrlen = sizeof(hdr) - 1;
    memcpy(hdr, blob + MARKER_PREFIX_LEN, hdrlen);
    hdr[hdrlen] = '\0';

    for (line = strtok_r(hdr, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *eq = strchr(line, '=');
        char *k, *v;
        if (!eq) continue;
        *eq = '\0';
        k = trim(line);
        v = trim(eq + 1);
        if      (strcmp(k, "target") == 0)          { strncpy(m->target_raw, v, sizeof(m->target_raw)-1); }
        else if (strcmp(k, "target_resolved") == 0) { strncpy(m->target_resolved, v, sizeof(m->target_resolved)-1); }
        else if (strcmp(k, "kind") == 0)            { strncpy(m->kind, v, sizeof(m->kind)-1); }
        else if (strcmp(k, "sha256") == 0)          { strncpy(m->sha256_hex, v, sizeof(m->sha256_hex)-1); }
        else if (strcmp(k, "size") == 0)            { m->size = strtoull(v, NULL, 10); }
    }
    m->body = endpos + MARKER_END_LEN;
    m->body_len = (size_t)((blob + len) - m->body);
    return 0;
}

/* ── git plumbing wrappers ───────────────────────────────────────── */
static int hash_object_from_file(const char *tmp, char *sha_out, size_t outsz) {
    char q[8192], cmd[8192]; Run r; char *line, *save; const char *sha = NULL;
    shquote(tmp, q, sizeof(q));
    snprintf(cmd, sizeof(cmd), "git hash-object -w %s", q);
    r = run_capture(cmd);
    if (r.rc != 0) {
        fprintf(stderr, "git hash-object failed: %s\n", r.out ? r.out : "");
        free(r.out); return -1;
    }
    /* `git hash-object` may emit warnings (e.g. CRLF autocrlf) to stderr,
     * which run_capture folds into stdout via 2>&1. Pick the last line that
     * is purely lowercase hex (the object SHA), not the warning text. */
    for (line = strtok_r(r.out, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        const char *c; int hex = (*line != '\0');
        for (c = line; *c; ++c)
            if (!((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'f'))) { hex = 0; break; }
        if (hex && (c - line) >= 40) sha = line;
    }
    if (!sha) { fprintf(stderr, "git hash-object: no SHA in output\n"); free(r.out); return -1; }
    strncpy(sha_out, sha, outsz - 1); sha_out[outsz - 1] = '\0';
    free(r.out);
    return 0;
}

static int update_index_add(const char *path_rel, const char *sha) {
    char q[8192], cmd[8192]; Run r;
    shquote(path_rel, q, sizeof(q));
    snprintf(cmd, sizeof(cmd), "git update-index --add --cacheinfo 100644,%s,%s", sha, q);
    r = run_capture(cmd);
    if (r.rc != 0) {
        fprintf(stderr, "git update-index failed: %s\n", r.out ? r.out : "");
        free(r.out); return -1;
    }
    free(r.out);
    return 0;
}

/* ── consent prompt ──────────────────────────────────────────────── */
#define BOX_W 71

static void pline(const char *s) {
    int pad = BOX_W - 1 - (int)strlen(s);
    int i;
    fputs("\xE2\x94\x82 ", stdout); /* │ */
    fputs(s, stdout);
    if (pad < 0) pad = 0;
    for (i = 0; i < pad; ++i) fputc(' ', stdout);
    fputs("\xE2\x94\x82\n", stdout); /* │ */
}

static void print_bar(const char *left, const char *right) {
    int i;
    fputs(left, stdout);
    for (i = 0; i < BOX_W; ++i) fputs("\xE2\x94\x80", stdout); /* ─ */
    fputs(right, stdout);
    fputc('\n', stdout);
}

typedef struct {
    char     link[8192];
    char     target[8192];
    uint64_t files;
    uint64_t bytes;
} LinkInfo;

/* Returns "gitignore" | "once" | "always". */
static const char *prompt_warning(const LinkInfo *links, size_t n) {
    size_t i;
    print_bar("\xE2\x94\x8C", "\xE2\x94\x90"); /* ┌ ┐ */
    pline("WARNING: this repo is about to follow the following symbolic links:");
    pline("");
    for (i = 0; i < n; ++i) {
        char linkname[8192], buf[16384];
        uint64_t shown = links[i].bytes >= 1024 ? links[i].bytes / 1024 : links[i].bytes;
        const char *unit = links[i].bytes >= 1024 ? "KB" : "bytes";
        base_name(links[i].link, linkname, sizeof(linkname));
        snprintf(buf, sizeof(buf), "  %s  \xE2\x86\x92  %s  (%llu files, %llu %s)",
                 linkname, links[i].target,
                 (unsigned long long)links[i].files,
                 (unsigned long long)shown, unit);
        pline(buf);
    }
    pline("");
    pline("All files under those targets will be included in commits made");
    pline("from this repo. Proceed?");
    pline("");
    pline("  [1] add the link path to .gitignore");
    pline("  [2] continue once (approve only the link(s) shown above)");
    pline("  [3] continue always (do not ask again on this repo)");
    print_bar("\xE2\x94\x94", "\xE2\x94\x98"); /* └ ┘ */

    for (;;) {
        char in[256];
        fputs("Choice [1/2/3]: ", stdout); fflush(stdout);
        if (!fgets(in, sizeof(in), stdin)) return "gitignore";
        trim(in);
        if (strcmp(in, "1") == 0) return "gitignore";
        if (strcmp(in, "2") == 0) return "once";
        if (strcmp(in, "3") == 0) {
            char yn[256];
            fputs("\n  Setting [3] means a future commit could add a NEW symlink\n"
                  "  pointing at ~/.ssh, /etc/passwd, or any path on this machine,\n"
                  "  and it will be followed silently with no prompt.\n"
                  "  Are you sure? [y/N]: ", stdout);
            fflush(stdout);
            if (!fgets(yn, sizeof(yn), stdin)) return "gitignore";
            trim(yn);
            if (strcmp(yn, "y") == 0 || strcmp(yn, "Y") == 0) return "always";
        } else {
            fputs("Please enter 1, 2, or 3.\n", stdout);
        }
    }
}

/* ── recursive remove (for clearing a marker / leftover dir) ─────── */
static int remove_all(const char *path) {
#ifdef _WIN32
    if (is_dir(path) && !is_link(path)) {
        WIN32_FIND_DATAA fd; HANDLE h; char pat[8192];
        snprintf(pat, sizeof(pat), "%s\\*", path);
        h = FindFirstFileA(pat, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                char child[8192];
                if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
                snprintf(child, sizeof(child), "%s\\%s", path, fd.cFileName);
                remove_all(child);
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
        return _rmdir(path);
    }
    /* A reparse-point dir symlink must be removed with RemoveDirectory. */
    {
        DWORD a = GetFileAttributesA(path);
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY))
            return _rmdir(path);
    }
    return remove(path);
#else
    if (is_dir(path) && !is_link(path)) {
        DIR *d = opendir(path); struct dirent *e;
        if (d) {
            while ((e = readdir(d)) != NULL) {
                char child[8192];
                if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
                snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
                remove_all(child);
            }
            closedir(d);
        }
        return rmdir(path);
    }
    return remove(path);
#endif
}

/* ── subcommands ─────────────────────────────────────────────────── */
static int cmd_init(void) {
    char root[8192], gd[8192], cfgdir[8192], hook[8192], hookdir[8192];
    Config c;
    repo_root(root, sizeof(root));
    git_dir(gd, sizeof(gd));
    snprintf(cfgdir, sizeof(cfgdir), "%s/%s", gd, CONFIG_DIR);
    mkdirs(cfgdir);
    load_config(&c);
    save_config(&c);
    config_free(&c);

    snprintf(hook, sizeof(hook), "%s/hooks/post-checkout", gd);
    snprintf(hookdir, sizeof(hookdir), "%s/hooks", gd);
    mkdirs(hookdir);

    {
        const char *body =
            "#!/bin/sh\n"
            "# Installed by git-symlinks. Rebuilds symlinks from marker files.\n"
            "exec git symlinks post-checkout \"$@\"\n";
        if (path_exists(hook)) {
            gsl_buf existing; gsl_buf_init(&existing);
            read_file_bytes(hook, &existing);
            gsl_buf_append(&existing, "", 1);
            if (strstr((char *)existing.data, "git symlinks post-checkout") == NULL) {
                FILE *f = fopen(hook, "ab");
                if (f) { fputs("\n\n", f); fputs(body, f); fclose(f); }
                printf("  appended dispatch to existing %s\n", hook);
            } else {
                printf("  hook already wired at %s\n", hook);
            }
            gsl_buf_free(&existing);
        } else {
            FILE *f = fopen(hook, "wb");
            if (f) { fputs(body, f); fclose(f); }
            printf("  wrote %s\n", hook);
        }
    }

#ifndef _WIN32
    chmod(hook, 0755);
#endif

    printf("\ngit-symlinks initialized in %s\n", root);
    printf("  config: %s/%s\n", gd, CONFIG_DIR);
    printf("  post-checkout hook installed\n\n");
    printf("Next: `git symlinks add <path>` to stage a symbolic link.\n");
    return 0;
}

static int cmd_add(int n, char **paths_in) {
    char root[8192]; Config cfg; int i;
    char (*absp)[8192];
    int *is_l;
    int n_links = 0, n_plain = 0, n_novel = 0;
    char (*novel)[8192];

    repo_root(root, sizeof(root));
    load_config(&cfg);

    absp = malloc(sizeof(*absp) * (size_t)n);
    is_l = malloc(sizeof(int) * (size_t)n);
    novel = malloc(sizeof(*novel) * (size_t)n);
    if (!absp || !is_l || !novel) { free(absp); free(is_l); free(novel); config_free(&cfg); return 1; }

    for (i = 0; i < n; ++i) {
        make_absolute(paths_in[i], absp[i], sizeof(absp[i]));
        is_l[i] = is_link(absp[i]);
        /* Normalize to POSIX separators so relativization + approved-list
         * comparisons match the repo root (which is POSIX-normalized). */
        to_posix(absp[i]);
        if (is_l[i]) n_links++; else n_plain++;
    }

    if (n_links > 0) {
        /* compute novel links (against approved list) */
        for (i = 0; i < n; ++i) {
            size_t j; int approved = 0;
            if (!is_l[i]) continue;
            for (j = 0; j < cfg.approved_n; ++j)
                if (strcmp(cfg.approved[j], absp[i]) == 0) { approved = 1; break; }
            if (!approved) { strncpy(novel[n_novel], absp[i], sizeof(novel[n_novel])-1);
                             novel[n_novel][sizeof(novel[n_novel])-1]='\0'; n_novel++; }
        }

        if (n_novel > 0 && !cfg.always_continue) {
            LinkInfo *info = malloc(sizeof(LinkInfo) * (size_t)n_novel);
            const char *choice;
            for (i = 0; i < n_novel; ++i) {
                TargetInfo t;
                strncpy(info[i].link, novel[i], sizeof(info[i].link)-1);
                info[i].link[sizeof(info[i].link)-1]='\0';
                resolve_target(novel[i], info[i].target, sizeof(info[i].target));
                t = count_target(info[i].target);
                info[i].files = t.files; info[i].bytes = t.bytes;
            }
            choice = prompt_warning(info, (size_t)n_novel);
            free(info);

            if (strcmp(choice, "gitignore") == 0) {
                char gipath[8192]; FILE *gi;
                snprintf(gipath, sizeof(gipath), "%s/.gitignore", root);
                gi = fopen(gipath, "a");
                for (i = 0; i < n_novel; ++i) {
                    char rel[8192];
                    if (relative_to(novel[i], root, rel, sizeof(rel)) != 0)
                        strncpy(rel, novel[i], sizeof(rel)-1);
                    to_posix(rel);
                    if (gi) fprintf(gi, "%s\n", rel);
                    printf("  added %s to .gitignore\n", rel);
                }
                if (gi) fclose(gi);
                free(absp); free(is_l); free(novel); config_free(&cfg);
                return 0;
            }
            if (strcmp(choice, "always") == 0) cfg.always_continue = 1;
            for (i = 0; i < n_novel; ++i) config_add_approved(&cfg, novel[i]);
            save_config(&cfg);
        }

        for (i = 0; i < n; ++i) {
            char rel[8192], rel_posix[8192], gd[8192], tmp[8192], sha[256];
            gsl_buf blob;
            if (!is_l[i]) continue;
            if (relative_to(absp[i], root, rel, sizeof(rel)) != 0 ||
                rel[0] == '\0' || (rel[0] == '.' && rel[1] == '.')) {
                fprintf(stderr, "  SKIP %s: outside repo root\n", absp[i]);
                continue;
            }
            strncpy(rel_posix, rel, sizeof(rel_posix)-1); rel_posix[sizeof(rel_posix)-1]='\0';
            to_posix(rel_posix);

            gsl_buf_init(&blob);
            if (build_marker(absp[i], &blob) != 0) { gsl_buf_free(&blob); continue; }

            git_dir(gd, sizeof(gd));
            snprintf(tmp, sizeof(tmp), "%s/%s/_pending_marker.bin", gd, CONFIG_DIR);
            { char par[8192]; dir_name(tmp, par, sizeof(par)); mkdirs(par); }
            {
                FILE *f = fopen(tmp, "wb");
                if (f) { fwrite(blob.data, 1, blob.len, f); fclose(f); }
            }
            if (hash_object_from_file(tmp, sha, sizeof(sha)) != 0) {
                gsl_buf_free(&blob); remove(tmp); continue;
            }
            remove(tmp);
            update_index_add(rel_posix, sha);

            {
                char shortsha[11]; uint64_t shown = blob.len >= 1024 ? blob.len/1024 : blob.len;
                const char *unit = blob.len >= 1024 ? "KB" : "bytes";
                strncpy(shortsha, sha, 10); shortsha[10] = '\0';
                printf("  staged %s  (marker %s, %llu %s)\n",
                       rel_posix, shortsha, (unsigned long long)shown, unit);
            }
            gsl_buf_free(&blob);
        }
    }

    if (n_plain > 0) {
        char cmd[16384]; Run r;
        strcpy(cmd, "git add");
        for (i = 0; i < n; ++i) {
            char q[8192];
            if (is_l[i]) continue;
            shquote(absp[i], q, sizeof(q));
            strncat(cmd, " ", sizeof(cmd) - strlen(cmd) - 1);
            strncat(cmd, q, sizeof(cmd) - strlen(cmd) - 1);
        }
        r = run_capture(cmd);
        if (r.rc != 0) fprintf(stderr, "git add: %s\n", r.out ? r.out : "");
        free(r.out);
    }

    free(absp); free(is_l); free(novel); config_free(&cfg);
    return 0;
}

/* If a marker file was checked out under git's autocrlf=true, the working
 * tree copy has every "\n" smudged to "\r\n" (including the prefix). Reverse
 * that in place — strip each "\r" that immediately precedes a "\n" — so the
 * marker parses identically to how it was written. Harmless for clean LF
 * markers; `dir` bodies are binary gzip and git never smudges them. Returns
 * the new length. */
static size_t demangle_crlf(uint8_t *buf, size_t len) {
    size_t r = 0, w = 0;
    /* Only act if the blob was actually CRLF-mangled at the prefix. */
    if (len < 18 || buf[16] != '\r' || buf[17] != '\n') return len;
    while (r < len) {
        if (buf[r] == '\r' && r + 1 < len && buf[r + 1] == '\n') { r++; continue; }
        buf[w++] = buf[r++];
    }
    return w;
}

static int cmd_post_checkout(void) {
    char root[8192]; Run ls; char *line, *save;
    int fixed = 0, mat_files = 0, mat_dirs = 0;
    repo_root(root, sizeof(root));
    ls = run_capture("git ls-files");

    for (line = strtok_r(ls.out, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char path[8192]; gsl_buf blob; Marker m;
        char target_abs[8192]; int target_present;
        trim(line);
        if (line[0] == '\0') continue;
        snprintf(path, sizeof(path), "%s/%s", root, line);
        if (!path_exists(path) || is_link(path)) continue;

        /* Read the marker fully + close the handle before removing the file
         * (Windows refuses to delete a file with an open handle). */
        gsl_buf_init(&blob);
        if (read_file_bytes(path, &blob) != 0) { gsl_buf_free(&blob); continue; }
        blob.len = demangle_crlf(blob.data, blob.len);
        if (blob.len < MARKER_PREFIX_LEN ||
            memcmp(blob.data, MARKER_PREFIX, MARKER_PREFIX_LEN) != 0) {
            gsl_buf_free(&blob); continue;
        }
        if (parse_marker(blob.data, blob.len, &m) != 0 || m.target_raw[0] == '\0') {
            gsl_buf_free(&blob); continue;
        }

        /* Resolve the target relative to the marker's location. */
        {
            int absolute;
#ifdef _WIN32
            absolute = (m.target_raw[0] && m.target_raw[1] == ':') ||
                       (m.target_raw[0] == '/' && m.target_raw[1] == '/') ||
                       (m.target_raw[0] == '\\' && m.target_raw[1] == '\\');
#else
            absolute = (m.target_raw[0] == '/');
#endif
            if (absolute) { strncpy(target_abs, m.target_raw, sizeof(target_abs)-1);
                            target_abs[sizeof(target_abs)-1]='\0'; }
            else {
                char par[8192], joined[8192];
                dir_name(path, par, sizeof(par));
                snprintf(joined, sizeof(joined), "%s/%s", par, m.target_raw);
                make_absolute(joined, target_abs, sizeof(target_abs));
            }
        }
        target_present = path_exists(target_abs);

        if (target_present) {
            remove_all(path);
            if (create_link(m.target_raw, path, strcmp(m.kind, "dir") == 0) == 0) {
                fixed++; gsl_buf_free(&blob); continue;
            }
            printf("  could not symlink %s -> %s (using content)\n", path, m.target_raw);
        }

        /* Fallback: materialize content. */
        remove_all(path);
        if (strcmp(m.kind, "dir") == 0) {
            mkdirs(path);
            if (gsl_extract_targz(m.body, m.body_len, path) == 0) mat_dirs++;
            else fprintf(stderr, "  ERR materializing %s\n", path);
        } else if (strcmp(m.kind, "file") == 0) {
            FILE *f = fopen(path, "wb");
            if (f) { fwrite(m.body, 1, m.body_len, f); fclose(f); mat_files++; }
            else fprintf(stderr, "  ERR materializing %s\n", path);
        }
        gsl_buf_free(&blob);
    }
    free(ls.out);

    if (fixed || mat_files || mat_dirs) {
        printf("git-symlinks: rebuilt %d symlink(s), extracted %d dir(s), wrote %d file(s)\n",
               fixed, mat_dirs, mat_files);
    }
    return 0;
}

static int cmd_status(void) {
    char root[8192]; Run ls; char *line, *save; int any = 0;
    repo_root(root, sizeof(root));
    ls = run_capture("git ls-files");

    for (line = strtok_r(ls.out, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char full[8192];
        trim(line);
        if (line[0] == '\0') continue;
        snprintf(full, sizeof(full), "%s/%s", root, line);
        if (!path_exists(full)) continue;

        if (!any) {
            printf("path                                      kind      target                                              state\n");
            printf("----------------------------------------------------------------------------------------------------------------\n");
            any = 1;
        }

        if (is_link(full)) {
            char tgt[8192]; resolve_target(full, tgt, sizeof(tgt));
            printf("%-40.40s  %-8s  %-48.48s  %s\n",
                   line, "symlink", tgt, path_exists(tgt) ? "ok" : "broken-target");
            continue;
        }
        {
            gsl_buf blob; Marker m; char tgt[8192]; const char *state; int absolute;
            gsl_buf_init(&blob);
            if (read_file_bytes(full, &blob) != 0) { gsl_buf_free(&blob); continue; }
            blob.len = demangle_crlf(blob.data, blob.len);
            if (blob.len < MARKER_PREFIX_LEN ||
                memcmp(blob.data, MARKER_PREFIX, MARKER_PREFIX_LEN) != 0) {
                gsl_buf_free(&blob); continue;
            }
            if (parse_marker(blob.data, blob.len, &m) != 0) { gsl_buf_free(&blob); continue; }
#ifdef _WIN32
            absolute = (m.target_raw[0] && m.target_raw[1] == ':') ||
                       (m.target_raw[0] == '/' && m.target_raw[1] == '/');
#else
            absolute = (m.target_raw[0] == '/');
#endif
            if (absolute) { strncpy(tgt, m.target_raw, sizeof(tgt)-1); tgt[sizeof(tgt)-1]='\0'; }
            else {
                char par[8192], joined[8192];
                dir_name(full, par, sizeof(par));
                snprintf(joined, sizeof(joined), "%s/%s", par, m.target_raw);
                make_absolute(joined, tgt, sizeof(tgt));
            }
            to_posix(tgt);
            state = path_exists(tgt) ? "marker-here-target-ok" : "marker-here-target-missing";
            printf("%-40.40s  %-8s  %-48.48s  %s\n", line, m.kind, tgt, state);
            gsl_buf_free(&blob);
        }
    }
    free(ls.out);
    if (!any) printf("no tracked symlinks or markers in this repo\n");
    return 0;
}

static int cmd_uninstall(void) {
    char gd[8192], hook[8192];
    git_dir(gd, sizeof(gd));
    snprintf(hook, sizeof(hook), "%s/hooks/post-checkout", gd);
    if (path_exists(hook)) {
        gsl_buf content; gsl_buf out; char *line, *save; char *stripped;
        gsl_buf_init(&content);
        read_file_bytes(hook, &content);
        gsl_buf_append(&content, "", 1);
        gsl_buf_init(&out);
        for (line = strtok_r((char *)content.data, "\n", &save); line;
             line = strtok_r(NULL, "\n", &save)) {
            if (strstr(line, "git symlinks post-checkout") == NULL) {
                gsl_buf_append(&out, line, strlen(line));
                gsl_buf_append(&out, "\n", 1);
            }
        }
        gsl_buf_append(&out, "", 1);
        stripped = trim((char *)out.data);
        if (stripped[0] == '\0' || strcmp(stripped, "#!/bin/sh") == 0) {
            remove(hook);
            printf("  removed %s\n", hook);
        } else {
            FILE *f = fopen(hook, "wb");
            if (f) { fputs(stripped, f); fclose(f); }
            printf("  stripped dispatch from %s\n", hook);
        }
        gsl_buf_free(&content);
        gsl_buf_free(&out);
    }
    printf("git-symlinks uninstalled.\n");
    printf("Markers stay in the index; symlinks stay in the worktree.\n");
    return 0;
}

/* ── usage + help ────────────────────────────────────────────────── */
static const char *USAGE =
"git-symlinks — make git follow symbolic links, opt-in, future-proof\n"
"\n"
"QUICK EXAMPLES\n"
"  One-time setup in a repo       git symlinks init\n"
"  Stage a symlink (with prompt)  git symlinks add hooks\n"
"  See what's tracked             git symlinks status\n"
"  Tear down                      git symlinks uninstall\n"
"\n"
"INTERNAL (called by git's post-checkout hook)\n"
"  git symlinks post-checkout     — rebuild symlinks from markers after checkout\n"
"\n"
"HOW DATA FLOWS\n"
"  add       → snapshot target → marker blob staged via git plumbing\n"
"                                (working-tree symlink untouched)\n"
"  commit    → marker tracked as plain file content\n"
"  checkout  → marker arrives at symlink path → post-checkout hook fires:\n"
"                if target resolves → rm marker, recreate symlink\n"
"                else               → extract content (untar dir, write file)\n"
"\n"
"WHERE STATE LIVES\n"
"  .git/info/git-symlinks/config.ini    per-repo consent settings\n"
"  .git/hooks/post-checkout             dispatches to `git symlinks post-checkout`\n";

static const char *HELP =
"usage: git-symlinks <action> [args...]\n"
"\n"
"actions:\n"
"  init                      Install post-checkout hook in current repo\n"
"  add <path>...             Stage path(s); shows consent prompt for symlinks\n"
"  status                    List tracked symlinks + markers + their state\n"
"  uninstall                 Remove the post-checkout hook\n"
"  post-checkout             [internal] called by the hook\n"
"\n"
"flags:\n"
"  --usage   show worked examples\n"
"  -h, --help, -?, /?  show this help\n";

/* ── main ────────────────────────────────────────────────────────── */
int main(int argc, char **argv) {
    int i;
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    /* Line-buffer stdout so the consent prompt flushes when stdin is a
     * pipe (otherwise stdout is fully buffered and the prompt never
     * appears before we read input). */
    setvbuf(stdout, NULL, _IOLBF, 0);

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--usage") == 0) { fputs(USAGE, stdout); return 0; }
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0 ||
            strcmp(argv[i], "-?") == 0 || strcmp(argv[i], "/?") == 0) {
            fputs(HELP, stdout); return 0;
        }
    }
    if (argc < 2) { fputs(HELP, stdout); return 2; }

    if (strcmp(argv[1], "init") == 0)          return cmd_init();
    if (strcmp(argv[1], "add") == 0)           return cmd_add(argc - 2, argv + 2);
    if (strcmp(argv[1], "status") == 0)        return cmd_status();
    if (strcmp(argv[1], "uninstall") == 0)     return cmd_uninstall();
    if (strcmp(argv[1], "post-checkout") == 0) return cmd_post_checkout();

    fprintf(stderr, "unknown action: %s\n\n%s", argv[1], HELP);
    return 2;
}
