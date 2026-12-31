// SPDX-License-Identifier: MIT
// The solid surface kit for mods, part 2: the hook module's entry. It names the mod's KILN_SOLID function kiln_solid_hook, the function
// Kiln's cook links into its solid surface module, and its KILN_CUT function kiln_solid_cut (since 1.1.1). The entry itself is a stub: it
// never runs in the game (the cook drops it), it only keeps the compiler from dropping the functions. Build it with kiln-vfxcook surface build (glslangValidator -Od, which keeps functions apart).
// Guide: docs/kiln/modding/materials.md.
#include "kiln_solid.hlsl"

#if !defined(KILN_SOLID) && !defined(KILN_CUT)
#error define KILN_SOLID as your function, void f(inout KilnSolid s, KilnSolidContext c), before including kiln_solid_main.hlsl
#endif
#ifdef KILN_CUT
float kiln_solid_cut(KilnCutContext c) { return KILN_CUT(c); }
// The game loads a picture as fine as its G-buffer pass asks for, and the passes that cut can't ask. So the look runs the cut function once
// for what that reads. Kiln's cook empties this one when it reads no picture (cook/spvlink.cpp, by name).
void kiln_solid_asks(KilnSolidContext c) { KILN_CUT(kiln_cut_context(c)); }
#endif
void kiln_solid_hook(inout KilnSolid s, KilnSolidContext c)
{
#ifdef KILN_CUT
    kiln_solid_asks(c);
#endif
#ifdef KILN_SOLID
    KILN_SOLID(s, c);
#endif
}

[numthreads(32, 1, 1)]
void cs_main()
{
    KilnSolid s = (KilnSolid)0;
    KilnSolidContext c = (KilnSolidContext)0;
    kiln_solid_hook(s, c);
#ifdef KILN_CUT
    kiln_solid_cut(kiln_cut_context(c));
#endif
}
