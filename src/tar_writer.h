// ================================================================
//  File:       tar_writer.h
//  Coded by:   Claude Opus 4.7
//  Copyright:  2026 Trenton Tompkins
//  Email:      TrentTompkins@gmail.com
//  Web:        trentontompkins.com  ·  tristate.digital
//  GitHub:     github.com/tibberous/git-symlinks
//  Phone:      (724) 431-5207
// ================================================================
//
//  Minimal POSIX-ustar tar reader + writer with gzip via zlib.
//  Used to snapshot a directory's contents into the body of a
//  git-symlinks marker file, and to extract it again on the
//  receiving side when the original symlink target is unavailable.
//
//  Only regular files and directories are supported. We do not
//  preserve uid/gid/mtime — the snapshot is content-oriented,
//  not archival.
//
#pragma once
#include <cstdint>
#include <filesystem>
#include <vector>

namespace gsl {

// Build a gzip-wrapped tar of every regular file under source_dir.
// Throws std::runtime_error on I/O or zlib failure.
std::vector<std::uint8_t> build_targz(const std::filesystem::path& source_dir);

// Extract a tar.gz blob into dest_dir. dest_dir must exist; we create
// subdirs as needed. Throws on malformed archives.
void extract_targz(const std::vector<std::uint8_t>& data,
                   const std::filesystem::path& dest_dir);

} // namespace gsl
