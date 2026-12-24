# Arrangement view (T3.8; T3.9 editing, T3.10 headers/mixer and T3.15 automation lanes extend it).
set(PQ_VIEWS_ARRANGEMENT_SOURCES
  src/arrangement/arrangement_view.cpp
  src/arrangement/audio_paint.cpp
  src/arrangement/automation.cpp
  src/arrangement/automation_edit.cpp
  src/arrangement/automation_follow.cpp  # TL.6: automated controls follow the playhead (Device and band views)
  src/arrangement/automation_paint.cpp
  src/arrangement/automation_tiles.cpp
  src/arrangement/editing.cpp
  src/arrangement/file_drop.cpp
  src/arrangement/groove_strip.cpp  # GU2.1: the groove editing state and the rows' marks
  src/arrangement/groove_window.cpp  # GU2.1: the groove window
  src/arrangement/groove_reach.cpp  # BR25.C: the window's line that says what the groove moves
  src/arrangement/groove_overlay.cpp  # GR.14: groove mode, each row's groove over its clips
  src/arrangement/lanes.cpp
  src/arrangement/model.cpp
  src/arrangement/overview.cpp
  src/arrangement/ruler.cpp
  src/arrangement/takes.cpp  # T6.10: take lanes and comping
  src/arrangement/track_header.cpp
  src/arrangement/tracks.cpp)
