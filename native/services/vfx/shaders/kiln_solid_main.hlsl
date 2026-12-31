// SPDX-License-Identifier: MIT
// The solid surface kit for mods, part 2: the hook module's entry. It names the mod's KILN_SOLID function kiln_solid_hook, the function
// Kiln's cook links into its solid surface module. The entry itself is a stub: it never runs in the game (the cook drops it), it only
// keeps the compiler from dropping the hook. Build it with kiln-vfxcook surface build (glslangValidator -Od, which keeps functions apart).
// Guide: docs/kiln/modding/materials.md.
#include "kiln_solid.hlsl"

#ifndef KILN_SOLID
#error define KILN_SOLID as your function, void f(inout KilnSolid s, KilnSolidContext c), before including kiln_solid_main.hlsl
#endif
void kiln_solid_hook(inout KilnSolid s, KilnSolidContext c) { KILN_SOLID(s, c); }

[numthreads(32, 1, 1)]
void cs_main()
{
    KilnSolid s = (KilnSolid)0;
    KilnSolidContext c = (KilnSolidContext)0;
    kiln_solid_hook(s, c);
}
