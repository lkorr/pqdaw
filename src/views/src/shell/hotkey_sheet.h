#pragma once

// HK.1: the hotkey sheet (Help > Hotkeys, F1): the keys of the whole app in one floating window, the piano roll help's
// widget (../piano_roll/roll_help.h) over a table of its own (hotkey_sheet.cpp). Keys are read from the loaded keymap when
// it opens, never written in the table. Its place, size and section last for the session (ViewContext::hotkeySheetView).
// UI thread only.

#include "../piano_roll/roll_help.h"
#include "pq/views/shelved.h"

namespace pq::views::shell {

// The table for a context's views (ViewContext::shelved): without the keys of shelved ones (SV.1).
const roll::HelpDoc& hotkeySheetDoc(const ShelvedViews& shelved);
// Opens the sheet (the first time in the middle of the main window), or closes the one that is open.
void toggleHotkeySheet(ui::Widget& from, ViewContext& ctx);

}  // namespace pq::views::shell
