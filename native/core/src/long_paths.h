// SPDX-License-Identifier: MIT
// Process-wide Windows long-path awareness (paths >= 260 UTF-16 code units, directories >= 248).
//
// Like Go's runtime (src/runtime/os_windows.go, initLongPathSupport): on Windows 10.0.15063 (1703) or later,
// sets PEB->BitField bit 0x80 (IsLongPathAwareProcess, offset 3) for the current process, then verifies it by
// probing a >260-character path that cannot exist inside an existing directory. Without long-path support,
// Windows rejects that path with ERROR_PATH_NOT_FOUND (3); with it, the filesystem answers (ERROR_FILE_NOT_FOUND, 2).
// Shared by kiln-core and Kiln's standalone native tools (C and C++).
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
    int enabled;           /* 0 if Windows refused the probe for its length, else 1 */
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
#endif
    if (out) *out = r;
}

/* Whether a Windows error is the refusal of a path for its length: "path not found" (most calls), or "file name or extension too long" (creating a
 * folder). Every other answer, "access denied" too, comes from behind that check: Windows took the long path. */
static inline int kiln_long_path_refused(unsigned long win_error) {
#ifdef _WIN32
    return win_error == ERROR_PATH_NOT_FOUND || win_error == ERROR_FILENAME_EXCED_RANGE;
#else
    (void)win_error;
    return 0;
#endif
}

/* Asks Windows for a file of 265 characters that is not there, in a folder that is: System32. */
static inline void kiln_verify_long_paths(KilnLongPathsResult* out) {
    out->enabled = 1;
#ifdef _WIN32
    {
        static const wchar_t kName[] = L"\\kiln_long_path_probe_";
        const size_t name_len = sizeof(kName) / sizeof(kName[0]) - 1u;
        const size_t target_len = KILN_WIN32_MAX_PATH + 5u;
        wchar_t probe[KILN_WIN32_MAX_PATH + 6u];
        size_t len = GetSystemDirectoryW(probe, KILN_WIN32_MAX_PATH);
        if (len == 0u || len + name_len > target_len) return; /* no folder to ask in: nothing says that long paths fail */
        memcpy(probe + len, kName, name_len * sizeof(wchar_t));
        len += name_len;
        while (len < target_len) probe[len++] = L'0';
        probe[len] = L'\0';
        out->probed = 1;
        out->probe_length = (unsigned int)len;
        out->probe_error = GetFileAttributesW(probe) == INVALID_FILE_ATTRIBUTES ? GetLastError() : 0ul;
        out->enabled = !kiln_long_path_refused(out->probe_error);
    }
#endif
}

static inline KilnLongPathsResult kiln_enable_long_paths(void) {
    KilnLongPathsResult r;
    kiln_enable_long_paths_flag(&r);
    kiln_verify_long_paths(&r);
    return r;
}

static inline int kiln_long_path_read_failed(size_t path_len, unsigned long win_error) {
    if (path_len < KILN_WIN32_MAX_PATH) return 0;
#ifdef _WIN32
    if (win_error == ERROR_FILENAME_EXCED_RANGE) return 1;
    {
        KilnLongPathsResult probe;
        memset(&probe, 0, sizeof(probe));
        kiln_verify_long_paths(&probe);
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
