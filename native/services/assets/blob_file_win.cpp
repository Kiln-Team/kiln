// SPDX-License-Identifier: MIT
// gate: exempt process plumbing (a mod's own cooked files: CreateFileW, ReadFile and GetFileInformationByHandle through Kiln's own imports; no game memory or game function)
// kiln.assets: the Windows half of blob_file.h. One handle per blob, kept open while the blob is registered:
//   CreateFileW(GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, OPEN_EXISTING)
// Held, not opened per read: what the game was told about stays readable when the mod's folder is removed or replaced
// while the game runs (Linux keeps an open file; Windows lets it be renamed or deleted and keeps its bytes until the last
// handle closes), no open costs the read path, and no write sharing means Windows refuses to change the file meanwhile.
// On Linux (Wine, Proton) nothing refuses a write, so each read checks the size and the write time it opened with.
#include "blob_file_win.h"
#include <winioctl.h>
#include <map>
#include <mutex>

namespace ka {
namespace {

BlobBudget budget;

bool on_wine() {
    static const bool wine = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != nullptr;
    return wine;
}

// Only the startup manifest pass probes a new volume. Using the final volume also handles mounted
// folders and drive letters pointing elsewhere. Remote or inaccessible volumes keep the ordinary queue.
Drive medium(HANDLE h, DWORD serial, bool boot) {
    if (on_wine()) return Drive::Wine;
    static std::mutex mu;
    static std::map<DWORD, Drive> known;
    std::lock_guard lock(mu);
    if (auto it = known.find(serial); it != known.end()) return it->second;
    if (!boot) return Drive::Unknown;
    auto& result = known[serial];
    std::wstring path(32768, L'\0');
    const DWORD n = GetFinalPathNameByHandleW(h, path.data(), static_cast<DWORD>(path.size()), VOLUME_NAME_GUID);
    if (!n || n >= path.size() || !path.starts_with(L"\\\\?\\Volume{")) return result;
    const auto end = path.find(L'}');
    if (end == std::wstring::npos) return result;
    path.resize(end + 1);
    HANDLE volume = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (volume == INVALID_HANDLE_VALUE) return result;
    STORAGE_PROPERTY_QUERY q{};
    q.PropertyId = StorageDeviceSeekPenaltyProperty;
    q.QueryType = PropertyStandardQuery;
    DEVICE_SEEK_PENALTY_DESCRIPTOR d{};
    DWORD got = 0;
    if (DeviceIoControl(volume, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &d, sizeof d, &got, nullptr) &&
        got >= sizeof d && d.Size >= sizeof d)
        result = d.IncursSeekPenalty ? Drive::Rotating : Drive::Solid;
    CloseHandle(volume);
    return result;
}

bool unchanged(HANDLE h, const BY_HANDLE_FILE_INFORMATION& opened) {
    BY_HANDLE_FILE_INFORMATION now{};
    return GetFileInformationByHandle(h, &now) && now.nFileSizeLow == opened.nFileSizeLow &&
           now.nFileSizeHigh == opened.nFileSizeHigh && CompareFileTime(&now.ftLastWriteTime, &opened.ftLastWriteTime) == 0;
}

class WinBlobFile final : public BlobFile {
    HANDLE h_;
    BY_HANDLE_FILE_INFORMATION opened_;

public:
    WinBlobFile(HANDLE h, const BY_HANDLE_FILE_INFORMATION& info, std::string what, Drive medium)
        : BlobFile(std::move(what), medium), h_(h), opened_(info) {}
    ~WinBlobFile() override { CloseHandle(h_); budget.release(); }

    bool read(uint64_t off, uint8_t* dst, size_t n, std::string* why) const override {
        while (n) {  // positional on a synchronous handle: no file pointer is relied on
            OVERLAPPED at{};
            at.Offset = static_cast<DWORD>(off);
            at.OffsetHigh = static_cast<DWORD>(off >> 32);
            const DWORD want = n > (1u << 24) ? (1u << 24) : static_cast<DWORD>(n);
            DWORD got = 0;
            if (!ReadFile(h_, dst, want, &got, &at)) {
                const DWORD err = GetLastError();
                if (err != ERROR_HANDLE_EOF) return *why = "reading it failed (error " + std::to_string(err) + ")", false;
                got = 0;
            }
            if (!got) return *why = "it is shorter than when the mod loaded", false;
            off += got, dst += got, n -= got;
        }
        if (drive == Drive::Wine && !unchanged(h_, opened_))
            return *why = "it was written again while the game runs", false;
        return true;
    }
};

}  // namespace

unsigned blob_file_room() { return budget.room(on_wine()); }

std::shared_ptr<const BlobFile> adopt_blob_file(HANDLE h, const BY_HANDLE_FILE_INFORMATION& info,
                                                std::string name, bool boot, std::string* why) {
    if (!unchanged(h, info)) {
        *why = "the file changed during loading";
        return {};
    }
    if (!budget.take(on_wine())) {
        static std::atomic<bool> said{false};
        if (!said.exchange(true)) *why = "already holding " + std::to_string(BlobBudget::limit(on_wine())) +
                                         " mod files, additional blobs stay in memory";
        return {};
    }
    try {
        return std::make_shared<WinBlobFile>(h, info, std::move(name), medium(h, info.dwVolumeSerialNumber, boot));
    } catch (...) {
        budget.release();
        *why = "out of memory";
        return {};
    }
}

}  // namespace ka
