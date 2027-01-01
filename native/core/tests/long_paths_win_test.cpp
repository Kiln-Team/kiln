// SPDX-License-Identifier: MIT
// Tests native/core/src/long_paths.h on Windows (native Windows and headless Wine).
//
// Creates real files at exact UTF-16 path lengths 259, 260 and ~305 (plain and mixed '/' + '\\' slashes),
// plus a directory over 248 characters, strictly below the caller's scratch directory (or ./_long_paths_test_work).
// Verifies every Win32/C++ call Kiln's readers use:
//   std::filesystem::file_size, std::filesystem::exists, std::ifstream,
//   CreateFileW (+ ReadFile), GetFileAttributesW, std::filesystem::directory_iterator, and CreateDirectoryW.
//
// On real Windows:
//   - Before kiln_enable_long_paths(): 259 must succeed; 260, ~305 and folder > 248 MUST fail (else the test
//     proves nothing), kiln_verify_long_paths() must report enabled == 0 with ERROR_PATH_NOT_FOUND (3), and
//     kiln_long_path_read_failed() must return 1 with the plain-English long-path error text.
//   - After kiln_enable_long_paths(): kiln_enable_long_paths() must report enabled == 1 with
//     ERROR_FILE_NOT_FOUND (2), EVERY call on 259, 260, ~305 (plain and mixed slashes) and folder > 248 MUST
//     succeed, and kiln_long_path_read_failed() must return 0 for ordinary missing files at >= 260 chars.
//
// Under Wine:
//   - Wine has no 260-character limit, so pre-flag calls already succeed. The test verifies that
//     kiln_enable_long_paths() does no harm, all reads succeed, and prints explicitly what Wine could not prove.
#include "long_paths.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool cond, const char* what) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        std::printf("FAIL: %s\n", what);
    }
}

std::string detect_wine() {
    using WineVerFn = const char*(__cdecl*)();
    const HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    const auto fn =
        nt ? reinterpret_cast<WineVerFn>(reinterpret_cast<void*>(GetProcAddress(nt, "wine_get_version"))) : nullptr;
    if (!fn) return {};
    const char* v = fn();
    return v && *v ? std::string(v) : std::string("?");
}

int query_rtl_are_long_paths_enabled() {
    using RtlLpFn = BOOLEAN(WINAPI*)();
    const HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    const auto fn =
        nt ? reinterpret_cast<RtlLpFn>(reinterpret_cast<void*>(GetProcAddress(nt, "RtlAreLongPathsEnabled"))) : nullptr;
    return fn ? static_cast<int>(fn()) : -1;
}

unsigned char read_peb_bitfield() {
    using RtlPebFn = void*(WINAPI*)();
    const HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    const auto fn =
        nt ? reinterpret_cast<RtlPebFn>(reinterpret_cast<void*>(GetProcAddress(nt, "RtlGetCurrentPeb"))) : nullptr;
    if (!fn) return 0u;
    const auto* peb = static_cast<const unsigned char*>(fn());
    return peb ? peb[3] : 0u;
}

struct ReadProbe {
    bool attr_ok = false;
    DWORD attr_err = 0;
    bool create_file_ok = false;
    DWORD create_file_err = 0;
    bool exists_ok = false;
    int exists_ec = 0;
    bool file_size_ok = false;
    uintmax_t file_size_val = 0;
    int file_size_ec = 0;
    bool ifstream_ok = false;
    bool dir_iter_ok = false;
    int dir_iter_count = 0;
    int dir_iter_ec = 0;
};

ReadProbe probe_file(const std::wstring& file_path, const std::wstring& dir_path, const std::string& want_bytes) {
    ReadProbe r;
    SetLastError(0);
    const DWORD attr = GetFileAttributesW(file_path.c_str());
    r.attr_ok = attr != INVALID_FILE_ATTRIBUTES;
    r.attr_err = r.attr_ok ? 0ul : GetLastError();

    SetLastError(0);
    HANDLE h = CreateFileW(file_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        std::string buf(want_bytes.size(), '\0');
        DWORD got = 0;
        r.create_file_ok =
            ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr) != 0 && got == buf.size() && buf == want_bytes;
        r.create_file_err = r.create_file_ok ? 0ul : GetLastError();
        CloseHandle(h);
    } else {
        r.create_file_ok = false;
        r.create_file_err = GetLastError();
    }

    const fs::path fp(file_path);
    std::error_code ec_ex, ec_sz, ec_it;
    r.exists_ok = fs::exists(fp, ec_ex) && !ec_ex;
    r.exists_ec = ec_ex.value();

    r.file_size_val = fs::file_size(fp, ec_sz);
    r.file_size_ok = !ec_sz && r.file_size_val == want_bytes.size();
    r.file_size_ec = ec_sz.value();

    {
        std::ifstream ifs(fp, std::ios::binary);
        if (ifs) {
            const std::string got((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            r.ifstream_ok = (got == want_bytes);
        }
    }

    if (!dir_path.empty()) {
        for (auto it = fs::directory_iterator(fs::path(dir_path), ec_it); !ec_it && it != fs::directory_iterator();
             it.increment(ec_it)) {
            ++r.dir_iter_count;
        }
        r.dir_iter_ec = ec_it.value();
        r.dir_iter_ok = !ec_it && r.dir_iter_count > 0;
    }
    return r;
}

void print_probe(const char* phase, const char* name, size_t file_len, size_t dir_len, const ReadProbe& r) {
    std::printf("  [%s] %-10s file=%zu dir=%zu | attr=%s(%lu) cf=%s(%lu) exists=%s(%d) size=%s(%d) ifs=%s dir_it=%s(%d,n=%d)\n",
                phase, name, file_len, dir_len,
                r.attr_ok ? "OK" : "FAIL", static_cast<unsigned long>(r.attr_err),
                r.create_file_ok ? "OK" : "FAIL", static_cast<unsigned long>(r.create_file_err),
                r.exists_ok ? "OK" : "FAIL", r.exists_ec,
                r.file_size_ok ? "OK" : "FAIL", r.file_size_ec,
                r.ifstream_ok ? "OK" : "FAIL",
                r.dir_iter_ok ? "OK" : "FAIL", r.dir_iter_ec, r.dir_iter_count);
}

bool make_dir_ext(const std::wstring& abs_dir) {
    const std::wstring ext = L"\\\\?\\" + abs_dir;
    if (CreateDirectoryW(ext.c_str(), nullptr)) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS;
}

bool write_file_ext(const std::wstring& abs_file, const std::string& data) {
    const std::wstring ext = L"\\\\?\\" + abs_file;
    HANDLE h = CreateFileW(ext.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const BOOL ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) &&
                    written == static_cast<DWORD>(data.size());
    CloseHandle(h);
    return ok != 0;
}

void make_tree_at_len(const std::wstring& root, const wchar_t* tag, size_t target_file_len, size_t max_dir_len,
                      const std::string& payload, std::wstring* out_dir, std::wstring* out_file) {
    std::wstring d = root + L"\\" + tag;
    check(make_dir_ext(d), "setup: create tag dir");
    int idx = 0;
    while (d.size() + 45 < target_file_len && (max_dir_len == 0 || d.size() + 34 <= max_dir_len)) {
        d += L"\\s" + std::to_wstring(idx++) + L"_" + std::wstring(28, L'p');
        check(make_dir_ext(d), "setup: create intermediate dir");
    }
    const size_t need = target_file_len - d.size() - 1;
    check(need >= 5 && need <= 255, "setup: leaf filename fits component limits");
    const std::wstring fname = std::wstring(need - 4, L'f') + L".txt";
    const std::wstring f = d + L"\\" + fname;
    check(f.size() == target_file_len, "setup: exact target file path length");
    check(write_file_ext(f, payload), "setup: write test file via \\\\?\\");
    *out_dir = d;
    *out_file = f;
}

struct ScopedCleanup {
    std::wstring root;
    ~ScopedCleanup() {
        if (root.empty()) return;
        std::error_code ec;
        fs::remove_all(fs::path(L"\\\\?\\" + root), ec);
    }
};

}  // namespace

int wmain(int argc, wchar_t** argv) {
    const std::string wine = detect_wine();
    const bool is_wine = !wine.empty();

    std::wstring base;
    if (argc >= 2 && argv[1][0] != L'\0') {
        std::error_code ec;
        base = fs::weakly_canonical(fs::path(argv[1]), ec).wstring();
        if (ec || base.empty()) base = fs::absolute(fs::path(argv[1]), ec).wstring();
    } else {
        std::error_code ec;
        base = (fs::current_path(ec) / L"_kiln_long_paths_test_work").wstring();
    }
    while (base.size() > 3 && (base.back() == L'\\' || base.back() == L'/')) base.pop_back();
    const std::wstring work = base + L"\\lp_run_" + std::to_wstring(GetCurrentProcessId());
    ScopedCleanup cleanup{work};

    {
        std::error_code ec;
        fs::create_directories(fs::path(base), ec);
    }
    check(make_dir_ext(work), "setup: create work directory");

    const unsigned char bf_initial = read_peb_bitfield();
    const int rtl_initial = query_rtl_are_long_paths_enabled();
    std::printf("platform: %s | initial PEB+3=0x%02x | RtlAreLongPathsEnabled=%d\n",
                is_wine ? ("Wine " + wine).c_str() : "native Windows",
                static_cast<unsigned>(bf_initial), rtl_initial);

    const std::string payload = "kiln-long-path-payload";
    std::wstring d259, f259, d260, f260, d305, f305;
    make_tree_at_len(work, L"t259", 259, 230, payload, &d259, &f259);
    make_tree_at_len(work, L"t260", 260, 230, payload, &d260, &f260);
    make_tree_at_len(work, L"t305", 305, 0, payload, &d305, &f305);

    // Mixed '/' + '\\' version of f305, matching vfx/boot.cpp (mod.dir + "/" + rel).
    std::wstring f305_mixed = f305;
    if (const size_t p1 = f305_mixed.rfind(L'\\'); p1 != std::wstring::npos) {
        f305_mixed[p1] = L'/';
        if (const size_t p2 = f305_mixed.rfind(L'\\', p1 - 1); p2 != std::wstring::npos) f305_mixed[p2] = L'/';
    }

    // Folder over 248 characters (both existing for directory_iterator and a new leaf at 252 chars for CreateDirectoryW).
    std::wstring d252 = work + L"\\tdir";
    check(make_dir_ext(d252), "setup: create tdir");
    int didx = 0;
    while (d252.size() < 240) {
        const size_t add = std::min<size_t>(30, 244 - d252.size());
        d252 += L"\\d" + std::to_wstring(didx++) + L"_" + std::wstring(add > 4 ? add - 4 : 1, L'q');
        check(make_dir_ext(d252), "setup: create tdir intermediate");
    }
    const std::wstring d252_parent = d252;
    const size_t leaf_need = 252 > d252_parent.size() + 1 ? 252 - d252_parent.size() - 1 : 8;
    const std::wstring d252_new = d252_parent + L"\\" + std::wstring(leaf_need, L'n');
    const std::wstring d252_exist = d252_parent + L"\\" + std::wstring(leaf_need, L'e');
    check(d252_new.size() > 248 && d252_exist.size() > 248, "setup: test folders exceed 248 chars");
    check(make_dir_ext(d252_exist), "setup: create existing >248 dir");
    const std::wstring f_in_d252 = d252_exist + L"\\inside.txt";
    check(f_in_d252.size() >= 260, "setup: file inside >248 dir is >= 260 chars");
    check(write_file_ext(f_in_d252, payload), "setup: write file inside >248 dir");

    // Only these two errors are a refusal; the others come from the file system, after Windows took the path
    check(kiln_long_path_refused(ERROR_PATH_NOT_FOUND) && kiln_long_path_refused(ERROR_FILENAME_EXCED_RANGE),
          "path not found and name too long are a refusal");
    check(!kiln_long_path_refused(0) && !kiln_long_path_refused(ERROR_FILE_NOT_FOUND) && !kiln_long_path_refused(ERROR_ACCESS_DENIED) &&
              !kiln_long_path_refused(ERROR_SHARING_VIOLATION) && !kiln_long_path_refused(ERROR_INVALID_NAME),
          "file not found, access denied, in use and invalid name are no refusal");

    // ---- Phase A: before setting the PEB flag ----
    KilnLongPathsResult before_probe{};
    kiln_verify_long_paths(&before_probe);
    std::printf("before flag: probe len=%u enabled=%d err=%lu\n",
                before_probe.probe_length, before_probe.enabled, before_probe.probe_error);

    const ReadProbe b259 = probe_file(f259, d259, payload);
    const ReadProbe b260 = probe_file(f260, d260, payload);
    const ReadProbe b305 = probe_file(f305, d305, payload);
    const ReadProbe b305m = probe_file(f305_mixed, d305, payload);
    const ReadProbe bd252 = probe_file(f_in_d252, d252_exist, payload);
    print_probe("BEFORE", "len259", f259.size(), d259.size(), b259);
    print_probe("BEFORE", "len260", f260.size(), d260.size(), b260);
    print_probe("BEFORE", "len305", f305.size(), d305.size(), b305);
    print_probe("BEFORE", "len305mix", f305_mixed.size(), d305.size(), b305m);
    print_probe("BEFORE", "dir252", f_in_d252.size(), d252_exist.size(), bd252);

    SetLastError(0);
    const BOOL mkdir_before = CreateDirectoryW(d252_new.c_str(), nullptr);
    const DWORD mkdir_before_err = mkdir_before ? 0ul : GetLastError();
    std::printf("  [BEFORE] CreateDirectoryW(len=%zu): %s (err=%lu)\n",
                d252_new.size(), mkdir_before ? "OK" : "FAIL", static_cast<unsigned long>(mkdir_before_err));
    if (mkdir_before) RemoveDirectoryW((L"\\\\?\\" + d252_new).c_str());

    if (!is_wine) {
        check((bf_initial & 0x80u) == 0u, "Windows: PEB+3 bit 0x80 must start unset (else test proves nothing)");
        check(before_probe.probed == 1 && before_probe.enabled == 0 && before_probe.probe_error == ERROR_PATH_NOT_FOUND,
              "Windows before flag: probe must report disabled with ERROR_PATH_NOT_FOUND (3)");

        // 259 must work without the flag
        check(b259.attr_ok && b259.create_file_ok && b259.exists_ok && b259.file_size_ok && b259.ifstream_ok && b259.dir_iter_ok,
              "Windows before flag: 259-char path must succeed on all calls");

        // 260 must fail without the flag
        check(!b260.attr_ok && !b260.create_file_ok && !b260.exists_ok && !b260.file_size_ok && !b260.ifstream_ok,
              "Windows before flag: 260-char file must fail on all file calls");

        // ~305 (plain and mixed) must fail without the flag, including directory_iterator on d305
        check(!b305.attr_ok && !b305.create_file_ok && !b305.exists_ok && !b305.file_size_ok && !b305.ifstream_ok && !b305.dir_iter_ok,
              "Windows before flag: 305-char path and dir must fail on all calls");
        check(!b305m.attr_ok && !b305m.create_file_ok && !b305m.exists_ok && !b305m.file_size_ok && !b305m.ifstream_ok,
              "Windows before flag: 305-char mixed-slash path must fail on all calls");

        // Folder > 248 must fail CreateDirectoryW and file reads inside it
        check(!mkdir_before, "Windows before flag: CreateDirectoryW (>248 chars) must fail");
        check(!bd252.attr_ok && !bd252.create_file_ok && !bd252.file_size_ok && !bd252.ifstream_ok,
              "Windows before flag: file inside >248 dir must fail");

        // Error message helper before flag: reports long-path refusal for >= 260, not for 259
        check(kiln_long_path_read_failed(259, ERROR_FILE_NOT_FOUND) == 0, "Windows before flag: 259 is not a long-path error");
        check(kiln_long_path_read_failed(260, b260.attr_err) == 1, "Windows before flag: 260 triggers long-path error");
        check(kiln_long_path_read_failed(305, b305.attr_err) == 1, "Windows before flag: 305 triggers long-path error");
        char msg[256]{};
        kiln_format_long_path_error(264, msg, sizeof msg);
        const std::string text(msg);
        check(text.find("264") != std::string::npos && text.find("260") != std::string::npos &&
                  text.find("this Windows can't open") != std::string::npos &&
                  text.find("shorter game folder") != std::string::npos,
              "long-path error message names length, Windows limit, and shorter game folder");
    } else {
        std::printf("note: running under Wine %s; Wine has no 260-character path limit, so pre-flag refusal and "
                    "real-Windows PEB enforcement are not proven here (proven on native Windows win1)\n",
                    wine.c_str());
        check(before_probe.probed == 1 && before_probe.enabled == 1,
              "Wine before flag: probe succeeds because Wine allows long paths");
    }

    // ---- Phase B: enable process-wide long paths via the shared helper ----
    const KilnLongPathsResult after = kiln_enable_long_paths();
    const unsigned char bf_after = read_peb_bitfield();
    const int rtl_after = query_rtl_are_long_paths_enabled();
    std::printf("after flag: ver=%lu.%lu.%lu supported=%d flag_set=%d already=%d probed=%d len=%u err=%lu enabled=%d | PEB+3=0x%02x RtlAreLongPathsEnabled=%d\n",
                after.major, after.minor, after.build, after.supported_version, after.flag_set, after.already_set,
                after.probed, after.probe_length, after.probe_error, after.enabled,
                static_cast<unsigned>(bf_after), rtl_after);

    check(after.probed == 1 && after.enabled == 1 && after.probe_error == ERROR_FILE_NOT_FOUND,
          "after kiln_enable_long_paths: probe must succeed with ERROR_FILE_NOT_FOUND (2)");
    if (!is_wine || after.supported_version) {
        check(after.supported_version == 1 && after.flag_set == 1 && (bf_after & 0x80u) != 0u,
              "after kiln_enable_long_paths: PEB+3 bit 0x80 must be set on Windows >= 10.0.15063");
    }
    if (!is_wine && rtl_after >= 0) {
        check(rtl_after == 1, "Windows after flag: RtlAreLongPathsEnabled() must return 1");
    }

    // Idempotent second call
    const KilnLongPathsResult again = kiln_enable_long_paths();
    check(again.probed == 1 && again.enabled == 1 && again.probe_error == ERROR_FILE_NOT_FOUND,
          "second kiln_enable_long_paths(): probe must still succeed");
    if (after.flag_set) check(again.already_set == 1 && again.flag_set == 1, "second call sees flag already set");

    const ReadProbe a259 = probe_file(f259, d259, payload);
    const ReadProbe a260 = probe_file(f260, d260, payload);
    const ReadProbe a305 = probe_file(f305, d305, payload);
    const ReadProbe a305m = probe_file(f305_mixed, d305, payload);
    const ReadProbe ad252 = probe_file(f_in_d252, d252_exist, payload);
    print_probe("AFTER", "len259", f259.size(), d259.size(), a259);
    print_probe("AFTER", "len260", f260.size(), d260.size(), a260);
    print_probe("AFTER", "len305", f305.size(), d305.size(), a305);
    print_probe("AFTER", "len305mix", f305_mixed.size(), d305.size(), a305m);
    print_probe("AFTER", "dir252", f_in_d252.size(), d252_exist.size(), ad252);

    SetLastError(0);
    const BOOL mkdir_after = CreateDirectoryW(d252_new.c_str(), nullptr);
    const DWORD mkdir_after_err = mkdir_after ? 0ul : GetLastError();
    std::printf("  [AFTER]  CreateDirectoryW(len=%zu): %s (err=%lu)\n",
                d252_new.size(), mkdir_after ? "OK" : "FAIL", static_cast<unsigned long>(mkdir_after_err));

    check(a259.attr_ok && a259.create_file_ok && a259.exists_ok && a259.file_size_ok && a259.ifstream_ok && a259.dir_iter_ok,
          "after flag: 259-char path must succeed on all calls");
    check(a260.attr_ok && a260.create_file_ok && a260.exists_ok && a260.file_size_ok && a260.ifstream_ok && a260.dir_iter_ok,
          "after flag: 260-char path must succeed on all calls");
    check(a305.attr_ok && a305.create_file_ok && a305.exists_ok && a305.file_size_ok && a305.ifstream_ok && a305.dir_iter_ok,
          "after flag: 305-char path and dir must succeed on all calls");
    check(a305m.attr_ok && a305m.create_file_ok && a305m.exists_ok && a305m.file_size_ok && a305m.ifstream_ok,
          "after flag: 305-char mixed-slash path must succeed on all calls");
    check(ad252.attr_ok && ad252.create_file_ok && ad252.exists_ok && ad252.file_size_ok && ad252.ifstream_ok && ad252.dir_iter_ok,
          "after flag: >248-char dir and file inside it must succeed on all calls");
    check(mkdir_after != 0, "after flag: CreateDirectoryW (>248 chars) must succeed");

    // Error message helper after flag: missing files stay kNotInMod (returns 0); explicit ERROR_FILENAME_EXCED_RANGE returns 1
    check(kiln_long_path_read_failed(305, ERROR_FILE_NOT_FOUND) == 0,
          "after flag: genuinely missing 305-char file is not misclassified as long-path refusal");
    check(kiln_long_path_read_failed(305, ERROR_PATH_NOT_FOUND) == 0,
          "after flag: missing subdir at 305 chars is not misclassified as long-path refusal");
    check(kiln_long_path_read_failed(305, ERROR_FILENAME_EXCED_RANGE) == 1,
          "after flag: explicit ERROR_FILENAME_EXCED_RANGE still reports long-path error");
    {
        char msg[256]{};
        kiln_format_long_path_error(275, msg, sizeof msg);
        const std::string text(msg);
        check(text.find("275") != std::string::npos && text.find("260") != std::string::npos &&
                  text.find("this Windows can't open") != std::string::npos &&
                  text.find("shorter game folder") != std::string::npos,
              "formatted long-path error names length, Windows limit, and shorter game folder");
    }

    std::printf("%s: %d checks, %d failed\n", g_failures == 0 ? "PASS" : "FAIL", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
