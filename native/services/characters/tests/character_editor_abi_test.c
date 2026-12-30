/* SPDX-License-Identifier: MIT
 * C11 ABI check for native/core/abi/services/kiln_character_editor.h. */
#include <stddef.h>
#include <stdint.h>

#include "services/kiln_character_editor.h"

_Static_assert(KILN_CHAR_EDITOR_ROW_BUTTON == 6 && KILN_CHAR_EDITOR_ROW_CHOICE == 7, "append row kinds");
_Static_assert(sizeof(KilnCharEditorRow) == 88, "choice uses existing item fields");

_Static_assert(KILN_CHAR_EDITOR_ROW_TEXT_TABS == 4 && KILN_CHAR_EDITOR_ROW_SMALL == 2, "append row flags");
_Static_assert(KILN_CHAR_EDITOR_PLACE_NONE == 0 && KILN_CHAR_EDITOR_PLACE_FIRST == 1 && KILN_CHAR_EDITOR_PLACE_LAST == 2 &&
                   KILN_CHAR_EDITOR_PLACE_BEFORE == 3 && KILN_CHAR_EDITOR_PLACE_AFTER == 4,
               "tab place kinds");
_Static_assert(KILN_CHAR_EDITOR_TAB_REF_NONE == 0 && KILN_CHAR_EDITOR_TAB_REF_GAME == 1 && KILN_CHAR_EDITOR_TAB_REF_MOD == 2,
               "tab ref kinds");
_Static_assert(offsetof(KilnCharEditorTab, mod_id) == 72 && sizeof(KilnCharEditorTab) == 176, "additive KilnCharEditorTab");
_Static_assert(offsetof(KilnCharacterEditorApi, open) == 88 && offsetof(KilnCharacterEditorApi, cancel_open) == 96,
               "open requests retain their v2 slots");
_Static_assert(KILN_CHAR_EDITOR_EV_RESET == 8 && KILN_CHAR_EDITOR_OPEN_FRAMES == 30, "barber reset and open timeout");
_Static_assert(offsetof(KilnCharacterEditorApi, set_tab_order) == 136 &&
                   offsetof(KilnCharacterEditorApi, remove_tab_order) == 144 &&
                   offsetof(KilnCharacterEditorApi, get_tab_order) == 152 &&
                   offsetof(KilnCharacterEditorApi, get_slots) == 160 && sizeof(KilnCharacterEditorApi) == 168,
               "additive KilnCharacterEditorApi");

int main(void) {
    KilnCharEditorStatus st = {0};
    st.size = sizeof(st);
    KilnCharEditorState state = {0};
    state.size = sizeof(state);
    KilnCharEditorItem item = {0};
    item.size = sizeof(item);
    KilnCharEditorRow row = {0};
    row.size = sizeof(row);
    KilnCharEditorTabRef ref = {0};
    ref.size = sizeof(ref);
    KilnCharEditorTabOrder ord = {0};
    ord.size = sizeof(ord);
    KilnCharEditorTabOrderEntry ent = {0};
    ent.size = sizeof(ent);
    KilnCharEditorTab tab = {0};
    tab.size = sizeof(tab);
    KilnCharEditorPreview prev = {0};
    prev.size = sizeof(prev);
    KilnCharEditorEvent ev = {0};
    ev.size = sizeof(ev);
    return (st.size == 184u && state.size == 232u && item.size == 32u && row.size == 88u && ref.size == 64u &&
            ord.size == 48u && ent.size == 168u && tab.size == 176u && prev.size == 80u && ev.size == 256u &&
            sizeof(KilnCharEditorPresetTile) == 48u && sizeof(KilnCharEditorSlot) == 72u &&
            sizeof(KilnCharacterEditorApi) == 168u)
               ? 0
               : 1;
}
