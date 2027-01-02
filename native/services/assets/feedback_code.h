// SPDX-License-Identifier: MIT
// gate: binder assets (the changes of feedback_room.h, through kiln.hooks)
// Kiln's hook service puts an owner's changes back when that owner is retired. These have to stay as long as a cache is there, whatever is
// retired: so they belong to an owner of their own, whose number nobody else is told. native/core/tests/hooks_v2_test.cpp ("lists") retires
// every other owner and reads the 18 numbers.
#pragma once

#include "../../core/src/hooks_protect_internal.h"
#include "feedback_room.h"
#include "services/kiln_hooks.h"

namespace ka::feedback_room {
struct Code final : PatchTarget {
    const KilnHooksApi* hooks;
    const KilnHooksInternalApi* code;
    KilnOwner owner;

    Code(const KilnHooksApi* h, const KilnHooksInternalApi* c, KilnOwner own) : hooks(h), code(c), owner(own) {}
    bool read_bytes(uintptr_t at, void* out, size_t n) override { return hooks->read(at, out, n) == KILN_OK; }
    bool apply_patch(uintptr_t at, const void* bytes, size_t n, KilnHandle* out) override { return code->patch_code(owner, at, bytes, n, out) == KILN_OK; }
    bool revert_patch(KilnHandle h) override { return code->unpatch_code(h) == KILN_OK; }
    bool fallback_restore(uintptr_t at, const void* bytes, size_t n) override { return hooks->write(at, bytes, n) == KILN_OK; }
};
}  // namespace ka::feedback_room
