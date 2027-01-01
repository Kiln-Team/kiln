// SPDX-License-Identifier: MIT
// Process-wide Windows long-path awareness (paths >= 260 UTF-16 code units, directories >= 248).
//
// Like Go's runtime (src/runtime/os_windows.go, initLongPathSupport): on Windows 10.0.15063 (1703) or later,
// sets PEB->BitField bit 0x80 (IsLongPathAwareProcess, offset 3) for the current process, then verifies it by
// probing a >260-character path that cannot exist inside an existing directory. Without long-path support,
// Windows rejects that path with ERROR_PATH_NOT_FOUND (3); with it, Windows reaches the filesystem and returns
// ERROR_FILE_NOT_FOUND (2). Shared by kiln-core and Kiln's standalone native tools (C and C++).
#pragma once
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <wchar.h>
#include <windows.h>
#endif

#define KILN_WIN32_MAX_PATH 260u

typedef struct KilnLongPathsResult {
    int enabled;           /* 1 if paths > 260 characters work in this process (verified by probe), 0 otherwise */
    int flag_set;          /* 1 if PEB IsLongPathAwareProcess (0x80) is set after the attempt */
    int already_set;       /* 1 if PEB IsLongPathAwareProcess was already set before we touched it */
    int supported_version; /* 1 if Windows >= 10.0.15063 (or non-Windows), 0 otherwise */
    int probed;            /* 1 if the >260-character verification probe ran */
    unsigned long major;
    unsigned long minor;
    unsigned long build;
    unsigned long probe_error; /* GetLastError() on the probe (2 = ERROR_FILE_NOT_FOUND when long paths work) */
    unsigned int probe_length; /* UTF-16 length of the probed path */
} KilnLongPathsResult;

#ifdef _WIN32
#ifdef __cplusplus
#define KILN_LP_PROC(type, mod, name) reinterpret_cast<type>(reinterpret_cast<void*>(GetProcAddress((mod), (name))))
#else
#define KILN_LP_PROC(type, mod, name) ((type)(void*)GetProcAddress((mod), (name)))
#endif
#endif

static inline void kiln_enable_long_paths_flag(KilnLongPathsResult* out) {
    KilnLongPathsResult r;
    memset(&r, 0, sizeof(r));
#ifdef _WIN32
    {
        typedef LONG(WINAPI* RtlGetVersionFn)(OSVERSIONINFOW*);
        typedef void*(WINAPI* RtlGetCurrentPebFn)(void);
        const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        const RtlGetVersionFn rtl_get_version =
            ntdll ? KILN_LP_PROC(RtlGetVersionFn, ntdll, "RtlGetVersion") : (RtlGetVersionFn)NULL;
        const RtlGetCurrentPebFn rtl_get_current_peb =
            ntdll ? KILN_LP_PROC(RtlGetCurrentPebFn, ntdll, "RtlGetCurrentPeb") : (RtlGetCurrentPebFn)NULL;
        if (rtl_get_version) {
            OSVERSIONINFOW vi;
            memset(&vi, 0, sizeof(vi));
            vi.dwOSVersionInfoSize = (DWORD)sizeof(vi);
            if (rtl_get_version(&vi) == 0) {
                r.major = (unsigned long)vi.dwMajorVersion;
                r.minor = (unsigned long)vi.dwMinorVersion;
                r.build = (unsigned long)vi.dwBuildNumber;
                if (r.major > 10ul || (r.major == 10ul && (r.minor > 0ul || r.build >= 15063ul))) {
                    r.supported_version = 1;
                }
            }
        }
        if (r.supported_version && rtl_get_current_peb) {
            unsigned char* peb = (unsigned char*)rtl_get_current_peb();
            if (peb) {
                volatile unsigned char* bit_field = (volatile unsigned char*)(peb + 3);
                if ((*bit_field & 0x80u) != 0u) {
                    r.already_set = 1;
                    r.flag_set = 1;
                } else {
                    /* PEB is page-aligned; byte 3 bit 7 is bit 31 of the first little-endian LONG. */
                    InterlockedOr((volatile LONG*)(void*)peb, (LONG)0x80000000u);
                    r.flag_set = ((*bit_field & 0x80u) != 0u) ? 1 : 0;
                }
            }
        }
    }
#else
    r.supported_version = 1;
    r.enabled = 1;
#endif
    if (out) *out = r;
}

static inline void kiln_verify_long_paths(const wchar_t* existing_dir, KilnLongPathsResult* out) {
    if (!out) return;
#ifdef _WIN32
    {
        wchar_t base[512];
        size_t base_len = 0u;
        if (existing_dir && existing_dir[0] != L'\0') {
            const size_t raw_len = wcslen(existing_dir);
            if (raw_len >= 15u && raw_len < 480u) {
                const int is_drive =
                    (existing_dir[1] == L':' && (existing_dir[2] == L'\\' || existing_dir[2] == L'/'));
                const int is_unc = (existing_dir[0] == L'\\' && existing_dir[1] == L'\\' &&
                                    existing_dir[2] != L'?' && existing_dir[2] != L'.');
                if (is_drive || is_unc) {
                    size_t n = raw_len;
                    while (n > 3u && (existing_dir[n - 1u] == L'\\' || existing_dir[n - 1u] == L'/')) --n;
                    memcpy(base, existing_dir, n * sizeof(wchar_t));
                    base[n] = L'\0';
                    {
                        const DWORD da = GetFileAttributesW(base);
                        if (da != INVALID_FILE_ATTRIBUTES && (da & FILE_ATTRIBUTE_DIRECTORY) != 0u) {
                            base_len = n;
                        }
                    }
                }
            }
        }
        if (base_len == 0u) {
            const UINT sn = GetSystemDirectoryW(base, 512u);
            if (sn > 0u && sn < 512u) {
                base_len = (size_t)sn;
                while (base_len > 3u && (base[base_len - 1u] == L'\\' || base[base_len - 1u] == L'/')) --base_len;
                base[base_len] = L'\0';
            }
        }
        if (base_len == 0u) {
            out->probed = 0;
            out->probe_length = 0u;
            out->probe_error = (unsigned long)GetLastError();
            out->enabled = 0;
            return;
        }
        {
            static const wchar_t kPrefix[] = L"\\kiln_long_path_probe_";
            static const wchar_t kSuffix[] = L".tmp";
            const size_t prefix_len = (sizeof(kPrefix) / sizeof(kPrefix[0])) - 1u;
            const size_t suffix_len = (sizeof(kSuffix) / sizeof(kSuffix[0])) - 1u;
            const size_t target_len = 265u;
            wchar_t probe[1024];
            size_t len = base_len;
            memcpy(probe, base, len * sizeof(wchar_t));
            if (len > 0u && probe[len - 1u] == L'\\') --len;
            if (len < 15u) {
                while (len < 240u) {
                    probe[len++] = L'\\';
                    probe[len++] = L'.';
                }
            }
            memcpy(probe + len, kPrefix, prefix_len * sizeof(wchar_t));
            len += prefix_len;
            while (len + suffix_len < target_len) probe[len++] = L'0';
            memcpy(probe + len, kSuffix, suffix_len * sizeof(wchar_t));
            len += suffix_len;
            probe[len] = L'\0';

            SetLastError(0);
            {
                const DWORD attr = GetFileAttributesW(probe);
                const DWORD err = (attr == INVALID_FILE_ATTRIBUTES) ? GetLastError() : 0ul;
                out->probed = 1;
                out->probe_length = (unsigned int)len;
                out->probe_error = (unsigned long)err;
                out->enabled = (attr != INVALID_FILE_ATTRIBUTES || err == ERROR_FILE_NOT_FOUND) ? 1 : 0;
            }
        }
    }
#else
    (void)existing_dir;
    out->enabled = 1;
#endif
}

static inline KilnLongPathsResult kiln_enable_long_paths(const wchar_t* existing_dir) {
    KilnLongPathsResult r;
    kiln_enable_long_paths_flag(&r);
    kiln_verify_long_paths(existing_dir, &r);
    return r;
}

static inline int kiln_long_path_read_failed(size_t path_len, unsigned long win_error) {
    if (path_len < KILN_WIN32_MAX_PATH) return 0;
#ifdef _WIN32
    if (win_error == ERROR_FILENAME_EXCED_RANGE) return 1;
    {
        KilnLongPathsResult probe;
        memset(&probe, 0, sizeof(probe));
        kiln_verify_long_paths((const wchar_t*)NULL, &probe);
        if (!probe.enabled) return 1;
    }
#else
    (void)win_error;
#endif
    return 0;
}

static inline void kiln_format_long_path_error(size_t path_len, char* buf, size_t cap) {
    if (!buf || cap == 0u) return;
    snprintf(buf, cap,
             "its full path is %zu characters long, and this Windows can't open paths of 260 characters or more; "
             "a shorter game folder helps",
             path_len);
}

#ifdef _WIN32
#undef KILN_LP_PROC
#endif
