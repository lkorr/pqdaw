#pragma once

#include <string>
#include <string_view>

#include "pq/core/result.h"

namespace pq::plugins::detail {

std::wstring widen(std::string_view utf8);
std::string narrow(std::wstring_view w);

// VP.6b: OLE on the calling thread before any plugin code runs there (a module load, an instance, an editor). Plugins
// assume the host's main thread is an OLE STA (JUCE / VSTGUI drag and drop, the shell's file dialogs, WebView2 /
// D2D factories): Serum 2, LHI st1b and Lucid dereference null in their initialisation on a thread without it. The
// first call on a thread runs OleInitialize (kept until the thread ends; OleUninitialize then), later ones are a
// thread-local check. A thread already in the multithreaded apartment cannot become an STA: Unsupported (the
// plugin is not loaded there) instead of a crash in it. Main thread only (never the audio thread).
Status enterPluginApartment();

}  // namespace pq::plugins::detail
