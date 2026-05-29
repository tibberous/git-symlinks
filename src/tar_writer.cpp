// ================================================================
//  File:       tar_writer.cpp
//  Coded by:   Claude Opus 4.7
//  Copyright:  2026 Trenton Tompkins
//  Email:      TrentTompkins@gmail.com
//  Web:        trentontompkins.com  ·  tristate.digital
//  GitHub:     github.com/tibberous/git-symlinks
//  Phone:      (724) 431-5207
// ================================================================
#include "tar_writer.h"
#include <zlib.h>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace gsl {

namespace {

constexpr std::size_t BLOCK = 512;

void write_octal(char* dst, std::size_t fieldlen, std::uint64_t value) {
    // POSIX ustar fields are octal, zero-padded, null-terminated.
    std::memset(dst, '0', fieldlen);
    std::string s;
    if (value == 0) s = "0";
    else {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%llo", static_cast<unsigned long long>(value));
        s = buf;
    }
    if (s.size() >= fieldlen) s = s.substr(s.size() - fieldlen + 1);
    std::memcpy(dst + (fieldlen - 1 - s.size()), s.data(), s.size());
    dst[fieldlen - 1] = '\0';
}

void compute_checksum(char hdr[BLOCK]) {
    // Treat the 8-byte checksum field as spaces, sum all bytes, write
    // the sum as a 6-digit octal followed by NUL + space.
    std::memset(hdr + 148, ' ', 8);
    std::uint32_t sum = 0;
    for (std::size_t i = 0; i < BLOCK; ++i) sum += static_cast<unsigned char>(hdr[i]);
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%06o", sum);
    std::memcpy(hdr + 148, buf, 6);
    hdr[154] = '\0';
    hdr[155] = ' ';
}

void emit_header(std::vector<std::uint8_t>& out,
                 const std::string& name, char typeflag,
                 std::uint64_t size, std::uint32_t mode) {
    char hdr[BLOCK]; std::memset(hdr, 0, BLOCK);
    // name: up to 100 bytes. Anything longer would need ustar prefix
    // (155-byte field at offset 345) — we punt on that for now.
    if (name.size() > 100) {
        throw std::runtime_error("tar_writer: path too long (> 100 chars): " + name);
    }
    std::memcpy(hdr, name.data(), name.size());
    write_octal(hdr + 100, 8,  mode);          // mode
    write_octal(hdr + 108, 8,  0);             // uid
    write_octal(hdr + 116, 8,  0);             // gid
    write_octal(hdr + 124, 12, size);          // size
    write_octal(hdr + 136, 12, 0);             // mtime
    hdr[156] = typeflag;
    std::memcpy(hdr + 257, "ustar", 5);        // magic
    hdr[262] = '\0';
    std::memcpy(hdr + 263, "00", 2);           // version
    compute_checksum(hdr);
    out.insert(out.end(), hdr, hdr + BLOCK);
}

void emit_padding(std::vector<std::uint8_t>& out, std::uint64_t size) {
    std::size_t pad = (BLOCK - (size % BLOCK)) % BLOCK;
    if (pad) out.insert(out.end(), pad, std::uint8_t(0));
}

// Run zlib deflate over `raw`, returning gzip-wrapped bytes.
std::vector<std::uint8_t> gzip_compress(const std::vector<std::uint8_t>& raw) {
    z_stream zs{};
    if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED,
                     15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
        throw std::runtime_error("deflateInit2 failed");
    }
    zs.next_in   = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(raw.data()));
    zs.avail_in  = static_cast<uInt>(raw.size());
    std::vector<std::uint8_t> out;
    std::vector<std::uint8_t> chunk(1 << 16);
    int ret = Z_OK;
    do {
        zs.next_out  = chunk.data();
        zs.avail_out = static_cast<uInt>(chunk.size());
        ret = deflate(&zs, Z_FINISH);
        if (ret == Z_STREAM_ERROR) { deflateEnd(&zs); throw std::runtime_error("deflate error"); }
        out.insert(out.end(), chunk.data(), chunk.data() + (chunk.size() - zs.avail_out));
    } while (ret != Z_STREAM_END);
    deflateEnd(&zs);
    return out;
}

std::vector<std::uint8_t> gzip_decompress(const std::vector<std::uint8_t>& gz) {
    z_stream zs{};
    if (inflateInit2(&zs, 15 + 16) != Z_OK) {
        throw std::runtime_error("inflateInit2 failed");
    }
    zs.next_in  = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(gz.data()));
    zs.avail_in = static_cast<uInt>(gz.size());
    std::vector<std::uint8_t> out;
    std::vector<std::uint8_t> chunk(1 << 16);
    int ret = Z_OK;
    do {
        zs.next_out  = chunk.data();
        zs.avail_out = static_cast<uInt>(chunk.size());
        ret = inflate(&zs, Z_NO_FLUSH);
        if (ret == Z_STREAM_ERROR || ret == Z_NEED_DICT ||
            ret == Z_DATA_ERROR || ret == Z_MEM_ERROR) {
            inflateEnd(&zs); throw std::runtime_error("inflate error " + std::to_string(ret));
        }
        out.insert(out.end(), chunk.data(), chunk.data() + (chunk.size() - zs.avail_out));
    } while (ret != Z_STREAM_END);
    inflateEnd(&zs);
    return out;
}

} // namespace

std::vector<std::uint8_t> build_targz(const fs::path& source_dir) {
    if (!fs::is_directory(source_dir)) {
        throw std::runtime_error("build_targz: not a directory: " + source_dir.string());
    }
    std::vector<std::uint8_t> tar;

    // We always emit a "./" directory entry first so the archive is
    // self-describing.
    emit_header(tar, "./", '5', 0, 0755);

    for (auto it = fs::recursive_directory_iterator(source_dir);
         it != fs::recursive_directory_iterator(); ++it) {
        const fs::path& p = it->path();
        std::string rel  = "./" + fs::relative(p, source_dir).generic_string();
        if (fs::is_directory(p)) {
            rel += "/";
            emit_header(tar, rel, '5', 0, 0755);
        } else if (fs::is_regular_file(p)) {
            std::ifstream in(p, std::ios::binary);
            if (!in) continue;
            std::vector<std::uint8_t> body((std::istreambuf_iterator<char>(in)),
                                            std::istreambuf_iterator<char>());
            emit_header(tar, rel, '0', body.size(), 0644);
            tar.insert(tar.end(), body.begin(), body.end());
            emit_padding(tar, body.size());
        }
    }

    // Two zero blocks signal end-of-archive.
    tar.insert(tar.end(), 2 * BLOCK, std::uint8_t(0));
    return gzip_compress(tar);
}

void extract_targz(const std::vector<std::uint8_t>& data,
                   const fs::path& dest_dir) {
    if (!fs::is_directory(dest_dir)) fs::create_directories(dest_dir);
    std::vector<std::uint8_t> tar = gzip_decompress(data);
    std::size_t pos = 0;
    while (pos + BLOCK <= tar.size()) {
        const char* hdr = reinterpret_cast<const char*>(tar.data() + pos);
        // End-of-archive: a zero block.
        bool all_zero = true;
        for (std::size_t i = 0; i < BLOCK; ++i) {
            if (hdr[i] != 0) { all_zero = false; break; }
        }
        if (all_zero) break;
        char name[101]; std::memcpy(name, hdr, 100); name[100] = '\0';
        std::string rel(name);
        std::uint64_t size = 0;
        for (int i = 0; i < 12; ++i) {
            char c = hdr[124 + i];
            if (c == ' ' || c == '\0') break;
            if (c < '0' || c > '7') break;
            size = size * 8 + (c - '0');
        }
        char typeflag = hdr[156];
        pos += BLOCK;
        // Strip leading "./" if present.
        if (rel.rfind("./", 0) == 0) rel = rel.substr(2);
        fs::path out_path = rel.empty() ? dest_dir : (dest_dir / rel);
        if (typeflag == '5') {
            fs::create_directories(out_path);
        } else if (typeflag == '0' || typeflag == '\0') {
            fs::create_directories(out_path.parent_path());
            std::ofstream out(out_path, std::ios::binary);
            if (size && pos + size <= tar.size()) {
                out.write(reinterpret_cast<const char*>(tar.data() + pos), size);
            }
        }
        pos += size;
        if (size % BLOCK) pos += BLOCK - (size % BLOCK);
    }
}

} // namespace gsl
