// ================================================================
//  File:       sha256.h
//  Coded by:   Claude Opus 4.7
//  Copyright:  2026 Trenton Tompkins
//  Email:      TrentTompkins@gmail.com
//  Web:        trentontompkins.com  ·  tristate.digital
//  GitHub:     github.com/tibberous/git-symlinks
//  Phone:      (724) 431-5207
// ================================================================
//
//  Minimal SHA-256 implementation, header-only public API.
//  Used to hash the snapshot body before encoding it into the
//  git-symlinks marker header. Standard FIPS-180-4 specification;
//  no dependencies beyond stdint.
//
#pragma once
#include <cstdint>
#include <cstddef>
#include <string>

namespace gsl {

class Sha256 {
public:
    Sha256();
    void update(const void* data, std::size_t len);
    void final(std::uint8_t out[32]);
    static std::string hex(const std::uint8_t in[32]);

private:
    void transform_(const std::uint8_t* block);
    std::uint32_t state_[8];
    std::uint64_t bitcount_;
    std::uint8_t  buffer_[64];
    std::size_t   buffer_len_;
};

// Convenience: one-shot. Returns 64-char lowercase hex.
std::string sha256_hex(const void* data, std::size_t len);

} // namespace gsl
