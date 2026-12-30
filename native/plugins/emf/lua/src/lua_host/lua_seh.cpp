// SPDX-License-Identifier: MIT
// gate: binder hosted (EMF's Lua host: the guarded copy that bindings.cpp reads component buffers with; it writes no game memory)
// Structured-exception guards for the Lua host. The VM and the callback catch-all are compiled with /EHsc.
// Every function here that holds a __try keeps no C++ object with a destructor in its frame.
#include "lua_seh.h"

#include <intrin.h>
#include <windows.h>

#include <cstdlib>

#include "lua.h"

namespace emf::lua {

namespace {

constexpr unsigned long kMsvcCxxException = 0xE06D7363u;

int pcall_filter(EXCEPTION_POINTERS* ep, unsigned long* out_code, uintptr_t* out_addr) {
    const unsigned long code = ep->ExceptionRecord->ExceptionCode;
    if (out_code) *out_code = code;
    if (out_addr) *out_addr = reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress);
    // A stack overflow cannot be survived reliably: let it reach the crash handler.
    if (code == EXCEPTION_STACK_OVERFLOW) return EXCEPTION_CONTINUE_SEARCH;
    // MSVC C++ exceptions stay on the C++ EH path.
    if (code == kMsvcCxxException) return EXCEPTION_CONTINUE_SEARCH;
    return EXCEPTION_EXECUTE_HANDLER;
}

int copy_filter(unsigned long code) {
    if (code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR) return EXCEPTION_EXECUTE_HANDLER;
    return EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace

bool seh_pcall(lua_State* L, int nargs, int* out_rc, unsigned long* out_code, uintptr_t* out_addr) {
    if (out_rc) *out_rc = 0;
    if (out_code) *out_code = 0;
    if (out_addr) *out_addr = 0;
    __try {
        const int r = lua_pcall(L, nargs, 0, 0);
        if (out_rc) *out_rc = r;
        return true;
    } __except (pcall_filter(GetExceptionInformation(), out_code, out_addr)) {
        return false;
    }
}

bool seh_copy(void* dst, const void* src, size_t n) {
    if (!dst || !src) return false;
    __try {
        __movsb(static_cast<unsigned char*>(dst), static_cast<const unsigned char*>(src), n);
        return true;
    } __except (copy_filter(GetExceptionCode())) {
        return false;
    }
}

[[noreturn]] void seh_unwind_fault() {
    RaiseException(kLuaFaultUnwind, 0, 0, nullptr);
    std::abort();
}

}  // namespace emf::lua
