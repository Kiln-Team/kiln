// SPDX-License-Identifier: MIT
// gate: binder vfx (paired GPU buffer and MeshStore byte sizing for VFX mesh geometry; mesh_room.cpp writes via kiln.hooks)
// Pure portable logic for vfx.mesh.bytes (LIMITS.md row 1): checked sizing, offset/alignment verification, paired code
// patching via kiln::limits_util::PatchGroup, live store verification, retraction planning and late admission.
// Zero Windows headers, zero hardcoded build addresses; runs directly in host tests under ASan/UBSan.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "kiln_api.h"
#include "services/kiln_limits_util.hpp"

namespace kvx::mesh_room {

// kiln-game-value: sigdb vfx/mesh.gpu_bytes (verified equal to vfx/mesh.store_bytes and live bytes before patching)
inline constexpr uint32_t kStockMeshBytes = 0x1100000u;
// kiln-game-value: sigdb vfx/mesh.blocks (verified against live build before patching; physical table has 1,024 slots)
inline constexpr uint32_t kStockMeshBlocks = 0x400u;
// Slot 0 of VfxMeshLoader's 1,024-entry record table is reserved as the null record; 1,023 slots hold meshes.
inline constexpr uint32_t kStockUsableMeshRecords = kStockMeshBlocks - 1u;
inline constexpr uint64_t kMeshReserveBytes = 16384u;
inline constexpr uint64_t kMeshQuantumBytes = 65536u;
// Largest 64 KiB-aligned positive signed 32-bit immediate (mov qword ptr [rsp+0x78], imm32 sign-extends int32).
inline constexpr uint32_t kMaxMeshBytes = 0x7fff0000u;
// kiln-game-value: kept: 28-byte VFX mesh vertex record stride (build.cpp pad_mesh_blob and MeshLoad vertexOffset / 28)
inline constexpr uint32_t kMeshVertexStride = 28u;
// kiln-game-value: not a game value: x86-64 imm32 displacement within mov qword [rsp+0x78], imm32 and mov dword [rsp+0x7c], imm32
inline constexpr uint32_t kGpuBytesImmOffset = 5u;
// kiln-game-value: not a game value: x86-64 imm32 displacement within mov dword [rsp+0x7c], imm32
inline constexpr uint32_t kStoreBytesImmOffset = 4u;
// kiln-game-value: kept: OffsetAllocator header size/blocks+2 offsets (+8, +12) verified in data_store.cpp and MeshStoreInit
inline constexpr uint32_t kAllocSizeFieldOffset = 8u;
// kiln-game-value: kept: OffsetAllocator blocks+2 header offset (+12) verified in data_store.cpp and MeshStoreInit
inline constexpr uint32_t kAllocBlocksFieldOffset = 12u;

using PairHandles = std::array<KilnHandle, 2>;

// Game memory / sigdb abstraction (backed by kiln.hooks in runtime, in-memory buffer in host tests).
class Code : public kiln::limits_util::PatchTarget {
public:
    virtual bool symbol(const char* name, uintptr_t* address) = 0;
    virtual bool constant(const char* name, int64_t* value) = 0;

protected:
    ~Code() = default;
};

// Device VRAM policy ceiling: never ask a single VFX mesh buffer for more than a quarter of device VRAM
// (aligned down to 64 KiB, floored at stock, capped at kMaxMeshBytes). vram_bytes == 0 means unknown -> kMaxMeshBytes.
uint64_t device_max_bytes(uint64_t vram_bytes) noexcept;

// Checks offset encoding, 28-byte vertex alignment, u32 vertex/index offsets, and streaming transfer destination bounds.
bool offsets_fit(uint64_t capacity_bytes, uint64_t offset, uint64_t size, uint32_t vertex_count) noexcept;

enum class PlanStatus : uint8_t {
    Stock = 0,          // fits stock 17 MiB cleanly: zero patches, zero hooks
    Expand = 1,         // checked target > stock, ready to prepare & patch
    InvalidStock = 2,   // measured stock != 0x1100000
    UnknownArchive = 3, // archive census unreadable or unverified: no positive extended room
    Foreign = 4,        // live code operands differ from stock: do not overwrite foreign edits
    Unqualified = 5,    // build not qualified for vfx.mesh_room
    ExceedsMax = 6,     // demand exceeds architectural (0x7fff0000) or device policy ceiling
    Overflow = 7,       // 64-bit demand arithmetic overflow
};

struct PlanInput {
    uint64_t stock_bytes = kStockMeshBytes;
    uint64_t game_bytes = 0;
    uint64_t mod_added_bytes = 0;
    uint64_t reserve_bytes = kMeshReserveBytes;
    uint64_t device_vram_bytes = 0;   // 0: unknown -> kMaxMeshBytes
    uint64_t max_override_bytes = 0;  // 0: none; >0: tighter ceiling (e.g. policy / test)
    bool archive_known = true;
    bool qualified = true;
    bool foreign = false;
};

struct PlanResult {
    PlanStatus status = PlanStatus::Stock;
    uint64_t demand = 0;           // checked game + mod + reserve
    uint64_t eff_max = kMaxMeshBytes;
    uint32_t capacity = kStockMeshBytes;
    bool expanded = false;
    bool trimmed_headroom = false;
};

PlanResult compute_plan(const PlanInput& in) noexcept;

enum class PatchStatus : uint8_t {
    Installed = 0,      // both sites written and read back
    Late = 1,           // resources already started: nothing written
    InvalidTarget = 2,  // target out of bounds or unaligned
    Differs = 3,        // missing symbol/constant or stock mismatch: nothing written
    Foreign = 4,        // live bytes != stock: nothing written
    WriteFailed = 5,    // second (or first) write failed; prior writes cleanly rolled back
    RollbackFailed = 6, // write failed and rollback left Site 0 raised (safe invariant: gpu >= store)
};

struct PatchOutcome {
    PatchStatus status = PatchStatus::Installed;
    const char* what = nullptr;
};

// Writes Site 0 (gpu_bytes) BEFORE Site 1 (store_bytes) via PatchGroup::apply; rolls back in reverse on failure.
PatchOutcome apply_pair(Code& code, uint32_t target_bytes, bool already_started, PairHandles& handles);
// Undoes Site 1 BEFORE Site 0 via PatchGroup::restore.
bool restore_pair(Code& code, uint32_t target_bytes, PairHandles& handles);
// True if either live operand reads bytes != kStockMeshBytes.
bool pair_foreign(Code& code);

// Live renderer verification at VfxInitResources state 0 (before mesh enumeration).
struct LiveOffsets {
    int64_t init_state = 0;
    int64_t mesh_buf = 0;
    int64_t mesh_store = 0;
    int64_t base_offset = 0;
    int64_t alloc_offset = 0;
};
struct LiveStore {
    bool readable = false;
    uintptr_t gpu_buf = 0;
    uint32_t base_offset = 0;
    uint32_t alloc_size = 0;
    uint32_t alloc_blocks_plus2 = 0;
};

bool read_live_offsets(Code& code, LiveOffsets* out);
LiveStore read_live_store(Code& code, uintptr_t sys, const LiveOffsets& off);
// Verified usable capacity for this renderer instance (zero without proof of both the allocator and GPU buffer).
uint32_t verified_live_capacity(const LiveStore& live, uint32_t gpu_created_bytes) noexcept;

// Late definition admission after renderer construction.
enum class LateStatus : uint8_t {
    FitsCommitted = 0,    // fits within the active renderer's already-committed mesh room
    WaitForNextStart = 1, // exceeds active renderer; next start can grow to fit (timing allows pending)
    Refused = 2,          // cannot fit active renderer and either requires immediate registration or exceeds max
};

struct LateInput {
    uint64_t game_bytes = 0;
    uint64_t committed_mod_bytes = 0;
    uint64_t candidate_added_bytes = 0;
    uint64_t committed_capacity = kStockMeshBytes;
    uint64_t reserve_bytes = kMeshReserveBytes;
    uint64_t max_next_start_bytes = kMaxMeshBytes;
    bool next_start_growable = true;
    bool allow_next_start = true;
    bool archive_known = true;
};

struct LateDecision {
    LateStatus status = LateStatus::FitsCommitted;
    uint64_t committed_room = 0;
    uint64_t missing_bytes = 0;
    uint32_t next_start_capacity = kStockMeshBytes;
};

LateDecision admit_late(const LateInput& in) noexcept;

// Retraction planning when backing falls back to a smaller capacity (e.g. GPU alloc failure or unchanged second renderer).
struct MeshItem {
    std::array<uint8_t, 16> guid{};
    uint64_t bytes = 0;
    bool override_game = false;
    uint64_t replaced_bytes = 0;
};
struct ModMeshGroup {
    std::string mod;
    std::vector<MeshItem> items;
};
struct ModRefusal {
    std::string mod;
    uint64_t needed_bytes = 0;
    uint64_t room_bytes = 0;
    uint64_t missing_bytes = 0;
    bool records_over = false;
    uint32_t needed_records = 0;
    uint32_t room_records = 0;
};

// Walks mod groups in loader order, keeping whole mods that fit live_capacity (preserving reserve_bytes and max_meshes),
// and returning the list of mods that must be retracted along with exact missing-byte diagnostics.
std::vector<std::string> plan_retraction(const std::vector<ModMeshGroup>& groups, uint64_t game_bytes,
                                         uint64_t live_capacity, uint64_t reserve_bytes, uint32_t game_meshes,
                                         uint32_t max_meshes, std::vector<ModRefusal>* refusals = nullptr);

}  // namespace kvx::mesh_room
