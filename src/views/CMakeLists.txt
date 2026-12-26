# pq_views (T3.7): the DAW's views, composed from ui + document (+ tuning, core; T5.5: media, for waveform overviews). Never depends on engine: the
# transport is reached through pq/views/transport_port.h, which app implements (docs/ARCHITECTURE.md §1).
#
# Layout (one subtree per view family, so parallel tasks do not touch each other's files):
#   include/pq/views/                                 context, transport port, view scenes (shared API)
#   include/pq/views/shell/        src/shell/         main window layout, control bar, info/detail/status (T3.7)
#   include/pq/views/arrangement/  src/arrangement/   arrangement, track headers, automation lanes (T3.8–T3.10, T3.15)
#   include/pq/views/mixer/        src/mixer/         mixer view (T3.10)
#   include/pq/views/piano_roll/   src/piano_roll/    clip view / piano roll (T3.11, T3.12)
#   include/pq/views/macro/        src/macro/         macro mode: keyboard interval entry into the piano roll (T8.1)
#   include/pq/views/audio_clip/   src/audio_clip/    the audio clip view (T5.6)
#   include/pq/views/browser/      src/browser/       the browser panel, its data and the preview port (T5.10)
#   include/pq/views/mos_wheel/    src/mos_wheel/     MOS wheel chart, circle, popover (T3.13, T3.14)
#   include/pq/views/prefs/        src/prefs/         preferences window (T3.18)
#   include/pq/views/tunings/      src/tunings/       Tunings panel (T3.19)
#   include/pq/views/circuit/      src/circuit/       circuit canvas, symbols, patch viewer (T4.2, T4.3)
#   include/pq/views/devices/      src/devices/       device panels, displays, the Device view (T4.6)
#   include/pq/views/device_chain/ src/device_chain/  the Device view: device chain, generic panels, panel hook (T4.1)
#   include/pq/views/project_patch/ src/project_patch/  the project patch view (T4.13)
#   include/pq/views/meta/         src/meta/          meta-module faces: the face toolkit, hosting, the faces (TMM.4)
#   include/pq/views/panel/        src/panel/         group panels: elements, the registry, the panel face (GU.3)
#   include/pq/views/bug_report/   src/bug_report/    the F12 bug report: report.md, writer, recent input, panel (T5.x-bugreport)
#   include/pq/views/export/       src/export/        the Export Audio window over ExportPort (EX.2)
#   (visualizer.h, visualizer_port.h) src/visualizer/ the Visualizer window: stereo image, spectrogram (VS.2)
#   src/common/                                       private drawing helpers shared by every view
# A subtree lists its sources in its own src/<subtree>/sources.cmake as
#   set(PQ_VIEWS_<SUBTREE>_SOURCES src/<subtree>/a.cpp ...)   # paths relative to this directory
# which is included below once it exists.
set(PQ_VIEWS_SOURCES
  src/clipboards.cpp  # TB.9
  src/song_space.cpp  # SS.1: the songs folder, read and kept
  src/song_picture.cpp  # SS.2: a song's circuit as a picture: its file
  src/song_painter.cpp  # ... and how it is drawn, without a window
  src/song_pictures.cpp  # ... and those of all songs, as they are seen
  src/view_context.cpp
  src/view_steps.cpp  # VS.32: undo steps of a view, among the document's
  src/common/menu_help.cpp  # SW.U3: the stock menu entries' hover help (pq/views/menu_help.h)
  src/common/groove_editor.cpp  # GR.7: the groove editor (the roll's Groove lane, GR.8's arrangement strip)
  src/common/groove_controls.cpp  # GM.2: the shared groove header controls (divisions, MOS, hardness, rotation, swing, amount, Reset)
  src/common/groove_circle.cpp  # GL.2: the groove circle (a section as a rhythm circle in the MOS circle's look)
  src/common/track_groove.cpp  # GL.2: one track's groove as the circuit's groove block edits it
  src/common/groove_layer.cpp  # GL.4: the groove editors' shared layer rules (period menu, an off layer's default)
  src/common/groove_chip.cpp  # GL.5: the groove chip (track header, groove block, strip) and its menu
  src/common/render_mark.cpp  # AF.5: the icon of a track's render (header, mixer strip)
  src/common/grid_menu.cpp  # GZ.1: the editing grid's menu (arrangement, piano roll, sample display, control bar)
  src/common/region_warp.cpp  # GR.8: one track's region warp for the editors' display
  src/face_type_in.cpp  # TI.1: the faces' type-ins as text fields (caret, selection, pointer, blink)
  src/plugin_editors.cpp  # VP.6: the plugin editors' Editor menu (Off / Window / Node)
  src/live_modulation.cpp  # bug-mod-ghost: where live modulation has each param now (every host's ghosts)
  src/depth_arcs.cpp  # MD.1: the depth arcs on knobs, the modulation focus, the cable menus' depth items
  src/computer_keyboard.cpp
  src/view_scenes.cpp
  src/waveforms.cpp
  src/rendered_waves.cpp  # SX.4: rendered clip waveforms (the render thread, the cache)
  src/sample_analysis.cpp
  src/file_probes.cpp
  src/note_preview.cpp  # AP.7: the roll preview's worker
  src/sample_drop.cpp
  src/browser/sample_picker.cpp  # SP.1: Tab in the arrangement
  src/browser/preview_source.cpp  # SP.2: the overview loader the browser and the picker share
  src/midi_import.cpp  # MF.2: MIDI files into the project (drops, the browser)
  src/als_import.cpp  # AL.1: Ableton Live Sets (File menu, the Open dialog, drops on the arrangement)
  src/midi_export.cpp  # MF.3: note clips → .mid files (the clip menu's Export MIDI, the app's drag-out)
  src/shell/shell.cpp
  src/shell/control_bar.cpp
  src/shell/menu_bar.cpp
  src/shell/panels.cpp
  src/shell/hotkey_sheet.cpp  # HK.1: Help > Hotkeys (F1), its table
  src/shell/tab_strip.cpp  # TB.6
  src/shell/tethers.cpp
  src/shell/default_content.cpp
  src/shell/recover_recordings.cpp
  src/shell/leave_card.cpp  # SS.4: Save and Go / Keep It Open / Don't Save, as another song is gone to
  src/shell/midi_map_list.cpp)
foreach(sub arrangement audio_clip browser mixer piano_roll macro mos_wheel prefs tunings circuit devices device_chain project_patch bug_report meta panel export visualizer)
  include(${CMAKE_CURRENT_SOURCE_DIR}/src/${sub}/sources.cmake OPTIONAL)
  string(TOUPPER ${sub} _sub)
  list(APPEND PQ_VIEWS_SOURCES ${PQ_VIEWS_${_sub}_SOURCES})
endforeach()

pq_add_module(pq_views
  SOURCES ${PQ_VIEWS_SOURCES}
  DEPS pq_ui pq_doc pq_meta pq_graph pq_dsp pq_tuning pq_media pq_library pq_core
  PRIVATE_DEPS nlohmann_json::nlohmann_json)  # T4.6: panel descriptions (JSON)
