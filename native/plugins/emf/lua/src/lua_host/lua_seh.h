// SPDX-License-Identifier: MIT
// gate: binder hosted (EMF's Lua host: the guarded copy that bindings.cpp reads component buffers with; it writes no game memory)
#pragma once

#include <cstddef>
#include <cstdint>

struct lua_State;

namespace emf::lua {

// EMF callback entry. Only the out-of-line catch is /EHsc, so a hardware fault still unwinds the binding's
// C++ objects. The callable stays on the caller's stack.
bool catch_cpp(void (*fn)(void*), void* data);
template <class Fn>
bool run_callback(Fn fn) {
    return catch_cpp([](void* data) { (*static_cast<Fn*>(data))(); }, &fn);
}

// Dedicated SEH exception code raised when a nested callback already faulted and detached this script's lua_State*,
// so the outer call_lua unwinds past the dead outer Lua VM frames without touching L again.
// Distinct from MSVC C++ exceptions (0xE06D7363) so Lua's /EHsc catch(...) in luaD_rawrunprotected does not catch it.
inline constexpr unsigned long kLuaFaultUnwind = 0xE0454D46u;

// Calls lua_pcall(L, nargs, 0, 0) inside an SEH __try/__except guard (compiled with /EHa in lua_seh.cpp).
// Returns true when lua_pcall returned normally (*out_rc holds Lua's status code).
// Returns false when a hardware fault or kLuaFaultUnwind occurred (*out_code and *out_addr describe it).
// Stack overflow (EXCEPTION_STACK_OVERFLOW) and MSVC C++ exceptions (0xE06D7363) propagate untouched.
bool seh_pcall(lua_State* L, int nargs, int* out_rc, unsigned long* out_code, uintptr_t* out_addr);

// Guarded memory copy for game pointers read by bindings.cpp.
bool seh_copy(void* dst, const void* src, size_t n);

// Unwinds an outer call_lua after an inner nested callback already faulted and detached this script's lua_State*.
// Lua's /EHsc frames let this through. Binding frames that own objects are compiled with /EHa.
[[noreturn]] void seh_unwind_fault();

}  // namespace emf::lua
