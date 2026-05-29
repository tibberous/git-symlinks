// ================================================================
//  File:       main.cpp
//  Tool:       git-symlinks
//  Coded by:   Claude Opus 4.7
//  Copyright:  2026 Trenton Tompkins
//  Email:      TrentTompkins@gmail.com
//  Web:        trentontompkins.com  ·  tristate.digital
//  GitHub:     github.com/tibberous/git-symlinks
//  Phone:      (724) 431-5207
// ================================================================
//
//  Entry point + every subcommand for `git-symlinks`. See README.md
//  and WHITEPAPER.md at the project root for the architectural
//  rationale and the consent-UX security model.
//
//  Surfaces only documented, frozen Git APIs:
//   - `git rev-parse --show-toplevel`        (locate repo root)
//   - `git rev-parse --git-dir`              (locate .git dir)
//   - `git hash-object -w <file>`            (write marker blob)
//   - `git update-index --add --cacheinfo`   (stage marker by SHA)
//   - `git ls-files`                         (walk tracked paths)
//   - `git show :<path>`                     (read staged blob)
//   - `.git/hooks/post-checkout`             (rebuild dispatch)
//
#include "sha256.h"
#include "tar_writer.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
  #include <windows.h>
  #include <fcntl.h>
  #include <io.h>
  #define POPEN  _popen
  #define PCLOSE _pclose
#else
  #include <unistd.h>
  #define POPEN  popen
  #define PCLOSE pclose
#endif

namespace fs = std::filesystem;
using std::string;
using std::vector;

// ── constants ──────────────────────────────────────────────────────────
static const string MARKER_PREFIX = "__GIT_SYMLINKS__\n";
static const string MARKER_END    = "--END-HEADER--\n";
static const string CONFIG_DIR    = "info/git-symlinks";  // under .git/

// ── shell-out helpers ──────────────────────────────────────────────────
struct Run {
    int    rc;
    string out;
    string err;
};

// Run a command, capture stdout (stderr merged in via 2>&1). Fine for
// commands whose entire output we want to read back.
static Run run_capture(const string& cmd) {
    Run r{-1, "", ""};
    FILE* p = POPEN((cmd + " 2>&1").c_str(), "r");
    if (!p) return r;
    char buf[4096];
    while (std::size_t n = std::fread(buf, 1, sizeof(buf), p)) {
        r.out.append(buf, n);
    }
    int closed = PCLOSE(p);
    r.rc = closed;
    return r;
}

// Run a command, capture STDOUT ONLY (stderr flows to the terminal).
// Required where git writes warnings to stderr that would otherwise
// pollute a captured value — e.g. `git hash-object` prints the
// "LF will be replaced by CRLF" warning to stderr; merging it via 2>&1
// makes trim() return the warning text instead of the object SHA.
static Run run_capture_out(const string& cmd) {
    Run r{-1, "", ""};
    FILE* p = POPEN(cmd.c_str(), "r");
    if (!p) return r;
    char buf[4096];
    while (std::size_t n = std::fread(buf, 1, sizeof(buf), p)) {
        r.out.append(buf, n);
    }
    r.rc = PCLOSE(p);
    return r;
}

// Quote a single path argument for the shell. POSIX: single-quote with
// embedded single-quotes escaped. Windows cmd.exe: double-quote.
static string shquote(const string& s) {
#ifdef _WIN32
    string out = "\"";
    for (char c : s) {
        if (c == '"') out += "\\\"";
        else out += c;
    }
    out += '"';
    return out;
#else
    string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    out += '\'';
    return out;
#endif
}

static string trim(const string& s) {
    auto a = s.find_first_not_of(" \t\r\n");
    auto b = s.find_last_not_of(" \t\r\n");
    if (a == string::npos) return "";
    return s.substr(a, b - a + 1);
}

// ── repo discovery ─────────────────────────────────────────────────────
static fs::path repo_root() {
    Run r = run_capture("git rev-parse --show-toplevel");
    if (r.rc != 0 || r.out.empty()) {
        std::fprintf(stderr, "ERR: not inside a git repo (or `git` not on PATH)\n");
        std::exit(1);
    }
    return fs::path(trim(r.out));
}

static fs::path git_dir() {
    Run r = run_capture("git rev-parse --git-dir");
    if (r.rc != 0 || r.out.empty()) {
        std::fprintf(stderr, "ERR: not inside a git repo\n");
        std::exit(1);
    }
    fs::path d(trim(r.out));
    if (!d.is_absolute()) d = fs::current_path() / d;
    return fs::weakly_canonical(d);
}

// ── config ─────────────────────────────────────────────────────────────
struct Config {
    bool          always_continue = false;
    vector<string> approved_links;
};

static fs::path config_file() { return git_dir() / CONFIG_DIR / "config.ini"; }

static Config load_config() {
    Config c;
    std::ifstream in(config_file());
    if (!in) return c;
    string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        auto eq = line.find('=');
        if (eq == string::npos) continue;
        string k = trim(line.substr(0, eq));
        string v = trim(line.substr(eq + 1));
        if (k == "always_continue") c.always_continue = (v == "true" || v == "1");
        else if (k == "approved")   c.approved_links.push_back(v);
    }
    return c;
}

static void save_config(const Config& c) {
    fs::path p = config_file();
    fs::create_directories(p.parent_path());
    std::ofstream out(p);
    out << "# git-symlinks per-repo consent state\n";
    out << "version=1\n";
    out << "always_continue=" << (c.always_continue ? "true" : "false") << "\n";
    for (auto& a : c.approved_links) out << "approved=" << a << "\n";
}

// ── symlink + target helpers ───────────────────────────────────────────
static bool is_link(const fs::path& p) {
#ifdef _WIN32
    // MinGW's std::filesystem::is_symlink misses Windows reparse-point
    // symlinks (the ones created by os.symlink / `mklink /D`). Go around it
    // with the Win32 attribute check, which catches both real symlinks and
    // junctions (both are reparse points).
    DWORD attrs = GetFileAttributesW(p.wstring().c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return false;
    return (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    std::error_code ec; return fs::is_symlink(fs::symlink_status(p, ec));
#endif
}

#ifdef _WIN32
// MinGW's std::filesystem::read_symlink throws "Function not implemented"
// for Windows reparse-point symlinks. Implement directly via Win32.
namespace win32 {
    // Locally-declared REPARSE_DATA_BUFFER (avoids ntifs.h dependency).
    struct ReparseData {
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
        };
    };
    constexpr ULONG TAG_SYMLINK     = 0xA000000C;
    constexpr ULONG TAG_MOUNT_POINT = 0xA0000003;
    constexpr DWORD FSCTL_GET_REPARSE = 0x900a8;
    constexpr DWORD MAX_REPARSE = 16384;

    static std::wstring narrow_to_wide_drop_nt_prefix(const std::wstring& s) {
        // Strip "\??\" if present.
        if (s.size() > 4 && s.substr(0, 4) == L"\\??\\") return s.substr(4);
        return s;
    }

    static std::string read_symlink_target(const fs::path& p) {
        std::wstring wp = p.wstring();
        HANDLE h = CreateFileW(
            wp.c_str(), 0,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
            nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            throw std::runtime_error("CreateFileW on symlink failed");
        }
        std::vector<BYTE> buf(MAX_REPARSE);
        DWORD bytes = 0;
        BOOL ok = DeviceIoControl(h, FSCTL_GET_REPARSE,
                                  nullptr, 0,
                                  buf.data(), MAX_REPARSE,
                                  &bytes, nullptr);
        CloseHandle(h);
        if (!ok) throw std::runtime_error("DeviceIoControl(FSCTL_GET_REPARSE_POINT) failed");
        auto* rb = reinterpret_cast<ReparseData*>(buf.data());
        std::wstring target;
        if (rb->ReparseTag == TAG_SYMLINK) {
            const WCHAR* base = rb->Symlink.PathBuffer
                              + rb->Symlink.PrintNameOffset / sizeof(WCHAR);
            std::size_t len = rb->Symlink.PrintNameLength / sizeof(WCHAR);
            target.assign(base, len);
        } else if (rb->ReparseTag == TAG_MOUNT_POINT) {
            const WCHAR* base = rb->MountPoint.PathBuffer
                              + rb->MountPoint.PrintNameOffset / sizeof(WCHAR);
            std::size_t len = rb->MountPoint.PrintNameLength / sizeof(WCHAR);
            target.assign(base, len);
        } else {
            throw std::runtime_error("unknown reparse tag");
        }
        target = narrow_to_wide_drop_nt_prefix(target);
        // Convert wide → UTF-8.
        if (target.empty()) return "";
        int n = WideCharToMultiByte(CP_UTF8, 0, target.c_str(),
                                    int(target.size()),
                                    nullptr, 0, nullptr, nullptr);
        std::string out(n, '\0');
        WideCharToMultiByte(CP_UTF8, 0, target.c_str(), int(target.size()),
                            out.data(), n, nullptr, nullptr);
        return out;
    }
} // namespace win32
#endif

static fs::path read_link(const fs::path& p) {
#ifdef _WIN32
    return fs::path(win32::read_symlink_target(p));
#else
    return fs::read_symlink(p);
#endif
}

// Cross-platform create_symlink. On MinGW std::filesystem::create_symlink
// returns "Function not implemented" so we go direct via Win32.
static void create_link(const fs::path& target, const fs::path& link, bool is_dir) {
#ifdef _WIN32
    DWORD flags = (is_dir ? 0x1 : 0)  // SYMBOLIC_LINK_FLAG_DIRECTORY
                | 0x2;                 // SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE (Dev Mode)
    if (!CreateSymbolicLinkW(link.wstring().c_str(),
                             target.wstring().c_str(), flags)) {
        DWORD err = GetLastError();
        throw std::runtime_error("CreateSymbolicLinkW failed (err " +
                                 std::to_string(err) +
                                 "; need Windows Developer Mode or admin)");
    }
#else
    if (is_dir) fs::create_directory_symlink(target, link);
    else        fs::create_symlink(target, link);
#endif
}

static fs::path resolve_target(const fs::path& link) {
    fs::path t = read_link(link);
    if (t.is_absolute()) return t;
    return fs::weakly_canonical(link.parent_path() / t);
}

struct TargetInfo { std::uint64_t files = 0; std::uint64_t bytes = 0; };

static TargetInfo count_target(const fs::path& target) {
    TargetInfo t;
    std::error_code ec;
    if (fs::is_regular_file(target, ec)) {
        t.files = 1;
        t.bytes = fs::file_size(target, ec);
        return t;
    }
    if (!fs::is_directory(target, ec)) return t;
    for (auto it = fs::recursive_directory_iterator(target, ec);
         it != fs::recursive_directory_iterator(); ++it) {
        if (it->is_regular_file(ec)) {
            t.files++;
            t.bytes += it->file_size(ec);
        }
    }
    return t;
}

// ── marker format ──────────────────────────────────────────────────────
struct Marker {
    string target_raw;
    string target_resolved;
    string kind;            // "dir" or "file"
    string sha256_hex;
    std::uint64_t size = 0;
    vector<std::uint8_t> body;
};

static vector<std::uint8_t> build_marker(const fs::path& link) {
    string raw = read_link(link).generic_string();
    fs::path abs = resolve_target(link);
    string kind;
    vector<std::uint8_t> body;
    std::error_code ec;
    if (fs::is_directory(abs, ec)) {
        kind = "dir";
        body = gsl::build_targz(abs);
    } else if (fs::is_regular_file(abs, ec)) {
        kind = "file";
        std::ifstream in(abs, std::ios::binary);
        body.assign(std::istreambuf_iterator<char>(in),
                    std::istreambuf_iterator<char>());
    } else {
        kind = "missing";
    }
    string sha = gsl::sha256_hex(body.data(), body.size());

    std::ostringstream hdr;
    hdr << MARKER_PREFIX
        << "target=" << raw << "\n"
        << "target_resolved=" << abs.generic_string() << "\n"
        << "kind=" << kind << "\n"
        << "sha256=" << sha << "\n"
        << "size=" << body.size() << "\n";
    {
        std::time_t now = std::time(nullptr);
        char buf[32];
        std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", std::localtime(&now));
        hdr << "created=" << buf << "\n";
    }
    hdr << MARKER_END;

    string head = hdr.str();
    vector<std::uint8_t> out(head.begin(), head.end());
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

static std::optional<Marker> parse_marker(const vector<std::uint8_t>& blob) {
    if (blob.size() < MARKER_PREFIX.size()) return std::nullopt;
    if (!std::equal(MARKER_PREFIX.begin(), MARKER_PREFIX.end(), blob.begin())) {
        return std::nullopt;
    }
    auto endpos = std::search(blob.begin(), blob.end(),
                              MARKER_END.begin(), MARKER_END.end());
    if (endpos == blob.end()) return std::nullopt;
    string hdr(blob.begin() + MARKER_PREFIX.size(), endpos);
    Marker m;
    std::istringstream iss(hdr);
    string line;
    while (std::getline(iss, line)) {
        auto eq = line.find('=');
        if (eq == string::npos) continue;
        string k = trim(line.substr(0, eq));
        string v = trim(line.substr(eq + 1));
        if      (k == "target")          m.target_raw = v;
        else if (k == "target_resolved") m.target_resolved = v;
        else if (k == "kind")            m.kind = v;
        else if (k == "sha256")          m.sha256_hex = v;
        else if (k == "size")            m.size = std::stoull(v);
    }
    m.body.assign(endpos + MARKER_END.size(), blob.end());
    return m;
}

// ── git plumbing wrappers ──────────────────────────────────────────────
static string hash_object_from_file(const fs::path& tmp) {
    // stdout-only: git's CRLF warning goes to stderr and must not be
    // captured as the SHA.
    string cmd = "git hash-object -w " + shquote(tmp.string());
    Run r = run_capture_out(cmd);
    if (r.rc != 0) {
        std::fprintf(stderr, "git hash-object failed: %s\n", r.out.c_str());
        std::exit(1);
    }
    return trim(r.out);
}

static void update_index_add(const string& path_rel, const string& sha) {
    string cmd = "git update-index --add --cacheinfo 100644,"
               + sha + "," + shquote(path_rel);
    Run r = run_capture(cmd);
    if (r.rc != 0) {
        std::fprintf(stderr, "git update-index failed: %s\n", r.out.c_str());
        std::exit(1);
    }
}

// ── consent prompt ─────────────────────────────────────────────────────
static string prompt_warning(
    const vector<std::tuple<fs::path, fs::path, std::uint64_t, std::uint64_t>>& links)
{
    static const int W = 71;
    std::string bar; for (int i = 0; i < W; ++i) bar += "─";

    auto pline = [](const string& s) {
        int W = 71;
        std::cout << "│ " << s;
        int pad = W - 1 - static_cast<int>(s.size());
        for (int i = 0; i < pad; ++i) std::cout << ' ';
        std::cout << "│\n";
    };

    std::cout << "┌" << bar << "┐\n";
    pline("WARNING: this repo is about to follow the following symbolic links:");
    pline("");
    for (auto& t : links) {
        const fs::path& link   = std::get<0>(t);
        const fs::path& target = std::get<1>(t);
        std::uint64_t   files  = std::get<2>(t);
        std::uint64_t   bytes  = std::get<3>(t);
        std::ostringstream os;
        os << "  " << link.filename().string() << "  →  " << target.string()
           << "  (" << files << " files, "
           << (bytes >= 1024 ? bytes / 1024 : bytes) << ' '
           << (bytes >= 1024 ? "KB" : "bytes") << ")";
        pline(os.str());
    }
    pline("");
    pline("All files under those targets will be included in commits made");
    pline("from this repo. Proceed?");
    pline("");
    pline("  [1] add the link path to .gitignore");
    pline("  [2] continue once (approve only the link(s) shown above)");
    pline("  [3] continue always (do not ask again on this repo)");
    std::cout << "└" << bar << "┘\n";

    while (true) {
        std::cout << "Choice [1/2/3]: " << std::flush;
        string in;
        if (!std::getline(std::cin, in)) return "gitignore";
        in = trim(in);
        if (in == "1") return "gitignore";
        if (in == "2") return "once";
        if (in == "3") {
            std::cout << "\n  Setting [3] means a future commit could add a NEW symlink\n"
                         "  pointing at ~/.ssh, /etc/passwd, or any path on this machine,\n"
                         "  and it will be followed silently with no prompt.\n"
                         "  Are you sure? [y/N]: " << std::flush;
            string yn; std::getline(std::cin, yn); yn = trim(yn);
            if (yn == "y" || yn == "Y") return "always";
        } else {
            std::cout << "Please enter 1, 2, or 3.\n";
        }
    }
}

// ── subcommands ────────────────────────────────────────────────────────
static int cmd_init() {
    fs::path root = repo_root();
    fs::path gd   = git_dir();
    fs::create_directories(gd / CONFIG_DIR);
    save_config(load_config());

    fs::path hook_path = gd / "hooks" / "post-checkout";
    fs::create_directories(hook_path.parent_path());

    string body =
        "#!/bin/sh\n"
        "# Installed by git-symlinks. Rebuilds symlinks from marker files.\n"
        "exec git symlinks post-checkout \"$@\"\n";

    if (fs::exists(hook_path)) {
        std::ifstream in(hook_path);
        string existing((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
        if (existing.find("git symlinks post-checkout") == string::npos) {
            std::ofstream out(hook_path, std::ios::app);
            out << "\n\n" << body;
            std::cout << "  appended dispatch to existing " << hook_path << "\n";
        } else {
            std::cout << "  hook already wired at " << hook_path << "\n";
        }
    } else {
        std::ofstream out(hook_path); out << body;
        std::cout << "  wrote " << hook_path << "\n";
    }

#ifndef _WIN32
    // chmod +x on POSIX so the hook is executable.
    std::error_code ec;
    fs::permissions(hook_path,
        fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec |
        fs::perms::others_read | fs::perms::others_exec,
        fs::perm_options::replace, ec);
#endif

    std::cout << "\ngit-symlinks initialized in " << root << "\n"
              << "  config: " << (gd / CONFIG_DIR) << "\n"
              << "  post-checkout hook installed\n\n"
              << "Next: `git symlinks add <path>` to stage a symbolic link.\n";
    return 0;
}

static int cmd_add(const vector<string>& paths_in) {
    fs::path root = repo_root();
    Config cfg = load_config();

    vector<fs::path> paths;
    for (auto& p : paths_in) {
        // Use absolute(), NOT canonical() — we don't want to resolve symlinks.
        paths.push_back(fs::absolute(p));
    }

    vector<fs::path> links, plain;
    for (auto& p : paths) {
        if (is_link(p)) links.push_back(p);
        else               plain.push_back(p);
    }

    if (!links.empty()) {
        std::vector<string> approved_set = cfg.approved_links;
        auto already_approved = [&](const fs::path& p) {
            string s = p.generic_string();
            for (auto& a : approved_set) if (a == s) return true;
            return false;
        };

        vector<fs::path> novel;
        for (auto& p : links) if (!already_approved(p)) novel.push_back(p);

        if (!novel.empty() && !cfg.always_continue) {
            vector<std::tuple<fs::path, fs::path, std::uint64_t, std::uint64_t>> info;
            for (auto& link : novel) {
                fs::path tgt = resolve_target(link);
                TargetInfo t = count_target(tgt);
                info.emplace_back(link, tgt, t.files, t.bytes);
            }
            string choice = prompt_warning(info);
            if (choice == "gitignore") {
                std::ofstream gi(root / ".gitignore", std::ios::app);
                for (auto& link : novel) {
                    fs::path rel = link.lexically_relative(root);
                    if (rel.empty() || rel.string().rfind("..", 0) == 0) rel = link;
                    gi << rel.generic_string() << "\n";
                    std::cout << "  added " << rel.generic_string() << " to .gitignore\n";
                }
                return 0;
            }
            if (choice == "always") cfg.always_continue = true;
            for (auto& link : novel) cfg.approved_links.push_back(link.generic_string());
            save_config(cfg);
        }

        for (auto& link : links) {
            // lexically_relative() is PURE string math — it must NOT resolve
            // the symlink. fs::relative() canonicalizes, which follows the
            // link to its target and yields "../<target>" (outside the repo),
            // making us wrongly skip every symlink on Linux. (MinGW's
            // fs::relative happened not to follow it; libstdc++ does.)
            fs::path rel = link.lexically_relative(root);
            if (rel.empty() || rel.string().rfind("..", 0) == 0) {
                std::fprintf(stderr, "  SKIP %s: outside repo root\n", link.string().c_str());
                continue;
            }
            string rel_posix = rel.generic_string();

            vector<std::uint8_t> blob = build_marker(link);

            // Write to a temp file under .git/info/git-symlinks/ so we don't
            // pollute /tmp on systems where permissions matter.
            fs::path tmp = git_dir() / CONFIG_DIR / "_pending_marker.bin";
            fs::create_directories(tmp.parent_path());
            {
                std::ofstream out(tmp, std::ios::binary);
                out.write(reinterpret_cast<const char*>(blob.data()), blob.size());
            }
            string sha = hash_object_from_file(tmp);
            std::error_code ec2; fs::remove(tmp, ec2);
            update_index_add(rel_posix, sha);

            // Mark the marker path as `binary` so git never CRLF-translates
            // it. Without this, a marker whose body is text gets its
            // `__GIT_SYMLINKS__\n` header mangled to `\r\n` on checkout and
            // post-checkout no longer recognizes it. (dir markers survive by
            // luck because gzip bodies read as binary.)
            {
                fs::path ga = root / ".gitattributes";
                string want = rel_posix + " binary";
                bool present = false;
                if (fs::exists(ga)) {
                    std::ifstream gin(ga);
                    string l;
                    while (std::getline(gin, l)) { if (trim(l) == want) { present = true; break; } }
                }
                if (!present) {
                    { std::ofstream gout(ga, std::ios::app); gout << want << "\n"; }
                    // gout closed above — git must read the flushed file.
                    run_capture("git add " + shquote((root / ".gitattributes").string()));
                }
            }

            std::cout << "  staged " << rel_posix
                      << "  (marker " << sha.substr(0, 10) << ", "
                      << (blob.size() >= 1024 ? blob.size() / 1024 : blob.size())
                      << ' ' << (blob.size() >= 1024 ? "KB" : "bytes") << ")\n";
        }
    }

    if (!plain.empty()) {
        string cmd = "git add";
        for (auto& p : plain) cmd += " " + shquote(p.string());
        Run r = run_capture(cmd);
        if (r.rc != 0) std::fprintf(stderr, "git add: %s\n", r.out.c_str());
    }
    return 0;
}

static int cmd_post_checkout() {
    fs::path root = repo_root();
    Run ls = run_capture("git ls-files");
    int fixed = 0, mat_files = 0, mat_dirs = 0;

    std::istringstream iss(ls.out);
    string line;
    while (std::getline(iss, line)) {
        if (line.empty()) continue;
        fs::path path = root / line;
        std::error_code ec;
        if (!fs::exists(path, ec) || is_link(path)) continue;

        // Read the marker fully + CLOSE the handle before we try to remove
        // the file. Windows refuses to delete a file with an open handle.
        vector<std::uint8_t> blob;
        {
            std::ifstream in(path, std::ios::binary);
            if (!in) continue;
            blob.assign(std::istreambuf_iterator<char>(in),
                        std::istreambuf_iterator<char>());
        }
        if (blob.size() < MARKER_PREFIX.size()) continue;
        if (!std::equal(MARKER_PREFIX.begin(), MARKER_PREFIX.end(), blob.begin())) {
            continue;
        }
        auto m = parse_marker(blob);
        if (!m) continue;
        if (m->target_raw.empty()) continue;

        fs::path target(m->target_raw);
        fs::path target_abs = target.is_absolute()
            ? target
            : fs::weakly_canonical(path.parent_path() / target);

        if (fs::exists(target_abs, ec)) {
            std::error_code ec2;
            fs::remove_all(path, ec2);
            try {
                create_link(target, path, m->kind == "dir");
                fixed++;
                continue;
            } catch (const std::exception& e) {
                std::cout << "  could not symlink " << path << " -> " << target
                          << " (" << e.what() << "); using content\n";
            }
        }

        // Fallback: materialize content. remove_all handles either a leftover
        // dir from a failed symlink attempt or the original marker file.
        try {
            std::error_code ec3;
            fs::remove_all(path, ec3);
            if (m->kind == "dir") {
                fs::create_directory(path);
                gsl::extract_targz(m->body, path);
                mat_dirs++;
            } else if (m->kind == "file") {
                std::ofstream out(path, std::ios::binary);
                out.write(reinterpret_cast<const char*>(m->body.data()),
                          static_cast<std::streamsize>(m->body.size()));
                mat_files++;
            }
        } catch (const std::exception& e) {
            std::fprintf(stderr, "  ERR materializing %s: %s\n",
                         path.string().c_str(), e.what());
        }
    }

    if (fixed || mat_files || mat_dirs) {
        std::cout << "git-symlinks: rebuilt " << fixed << " symlink(s), "
                  << "extracted " << mat_dirs << " dir(s), "
                  << "wrote " << mat_files << " file(s)\n";
    }
    return 0;
}

static int cmd_status() {
    fs::path root = repo_root();
    Run ls = run_capture("git ls-files");
    std::istringstream iss(ls.out);
    string line;
    std::vector<std::array<string, 4>> rows;
    while (std::getline(iss, line)) {
        if (line.empty()) continue;
        fs::path full = root / line;
        std::error_code ec;
        if (!fs::exists(full, ec)) continue;
        if (is_link(full)) {
            fs::path tgt = resolve_target(full);
            rows.push_back({line, "symlink", tgt.generic_string(),
                            fs::exists(tgt, ec) ? "ok" : "broken-target"});
            continue;
        }
        std::ifstream in(full, std::ios::binary);
        vector<char> head(MARKER_PREFIX.size());
        in.read(head.data(), head.size());
        if (!std::equal(MARKER_PREFIX.begin(), MARKER_PREFIX.end(), head.begin())) {
            continue;
        }
        in.clear(); in.seekg(0);
        vector<std::uint8_t> blob((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
        auto m = parse_marker(blob);
        if (!m) continue;
        fs::path target(m->target_raw);
        if (!target.is_absolute()) target = fs::weakly_canonical(full.parent_path() / target);
        string state = fs::exists(target, ec) ? "marker-here-target-ok"
                                              : "marker-here-target-missing";
        rows.push_back({line, m->kind, target.generic_string(), state});
    }

    if (rows.empty()) {
        std::cout << "no tracked symlinks or markers in this repo\n";
        return 0;
    }
    std::cout << "path                                      kind      target                                              state\n";
    std::cout << "----------------------------------------------------------------------------------------------------------------\n";
    for (auto& r : rows) {
        std::cout
            << r[0].substr(0, 40) << string(std::max<int>(0, 40 - int(r[0].size())), ' ')
            << "  " << r[1] << string(std::max<int>(0, 8 - int(r[1].size())), ' ')
            << "  " << r[2].substr(0, 48) << string(std::max<int>(0, 48 - int(r[2].size())), ' ')
            << "  " << r[3] << "\n";
    }
    return 0;
}

static int cmd_uninstall() {
    fs::path hook = git_dir() / "hooks" / "post-checkout";
    if (fs::exists(hook)) {
        std::ifstream in(hook);
        string content((std::istreambuf_iterator<char>(in)),
                        std::istreambuf_iterator<char>());
        // Strip every line containing our marker.
        std::ostringstream out;
        std::istringstream iss(content);
        string line;
        while (std::getline(iss, line)) {
            if (line.find("git symlinks post-checkout") == string::npos) {
                out << line << "\n";
            }
        }
        string stripped = trim(out.str());
        if (stripped.empty() || stripped == "#!/bin/sh") {
            fs::remove(hook);
            std::cout << "  removed " << hook << "\n";
        } else {
            std::ofstream o(hook); o << stripped;
            std::cout << "  stripped dispatch from " << hook << "\n";
        }
    }
    std::cout << "git-symlinks uninstalled.\n"
              << "Markers stay in the index; symlinks stay in the worktree.\n";
    return 0;
}

// ── usage + help ───────────────────────────────────────────────────────
static const char* USAGE = R"(git-symlinks — make git follow symbolic links, opt-in, future-proof

QUICK EXAMPLES
  One-time setup in a repo       git symlinks init
  Stage a symlink (with prompt)  git symlinks add hooks
  See what's tracked             git symlinks status
  Tear down                      git symlinks uninstall

INTERNAL (called by git's post-checkout hook)
  git symlinks post-checkout     — rebuild symlinks from markers after checkout

HOW DATA FLOWS
  add       → snapshot target → marker blob staged via git plumbing
                                (working-tree symlink untouched)
  commit    → marker tracked as plain file content
  checkout  → marker arrives at symlink path → post-checkout hook fires:
                if target resolves → rm marker, recreate symlink
                else               → extract content (untar dir, write file)

WHERE STATE LIVES
  .git/info/git-symlinks/config.ini    per-repo consent settings
  .git/hooks/post-checkout             dispatches to `git symlinks post-checkout`
)";

static const char* HELP = R"(usage: git-symlinks <action> [args...]

actions:
  init                      Install post-checkout hook in current repo
  add <path>...             Stage path(s); shows consent prompt for symlinks
  status                    List tracked symlinks + markers + their state
  uninstall                 Remove the post-checkout hook
  post-checkout             [internal] called by the hook

flags:
  --usage   show worked examples
  -h, --help, -?, /?  show this help
)";

// ── main ───────────────────────────────────────────────────────────────
int main(int argc, char** argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    // Force line-buffered stdout so the consent prompt actually flushes
    // when stdin is a pipe (otherwise stdout becomes fully-buffered and
    // the prompt never appears before the program reads input).
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    vector<string> args(argv + 1, argv + argc);
    for (auto& a : args) {
        if (a == "--usage") { std::puts(USAGE); return 0; }
        if (a == "-h" || a == "--help" || a == "-?" || a == "/?") {
            std::puts(HELP); return 0;
        }
    }
    if (args.empty()) { std::puts(HELP); return 2; }

    string cmd = args[0];
    vector<string> rest(args.begin() + 1, args.end());

    if (cmd == "init")             return cmd_init();
    if (cmd == "add")              return cmd_add(rest);
    if (cmd == "status")           return cmd_status();
    if (cmd == "uninstall")        return cmd_uninstall();
    if (cmd == "post-checkout")    return cmd_post_checkout();

    std::fprintf(stderr, "unknown action: %s\n\n%s", cmd.c_str(), HELP);
    return 2;
}
