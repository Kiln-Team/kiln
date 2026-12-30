// SPDX-License-Identifier: MIT
// Keep catch(...) outside the /EHa bindings. Hardware faults outside seh_pcall (and stack overflow)
// must still reach the core's guard or the game's crash handler.
#include "lua_seh.h"

namespace emf::lua {

__declspec(noinline) bool catch_cpp(void (*fn)(void*), void* data) {
    try {
        fn(data);
        return true;
    } catch (...) {
        return false;
    }
}

}  // namespace emf::lua
