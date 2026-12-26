pq_add_module(pq_doc
  SOURCES
    src/note_seq.cpp
    src/model.cpp
    src/scala_export.cpp  # VP.8: any tuning as .scl + .kbm
    src/audio_clip.cpp
    src/audio_sequence.cpp
    src/change_set.cpp
    src/checks.cpp
    src/commands.cpp  # BS.1: Command's members, out of line (compile time)
    src/apply.cpp
    src/circuit_places.cpp  # IS.7: where things stand in the circuit view's layouts
    src/store.cpp
    src/json_io.cpp
    src/serialize.cpp
    src/project_io.cpp
    src/library_io.cpp
    src/samples.cpp
    src/edit_common.cpp
    src/edit_tracks.cpp
    src/track_colour.cpp  # BR25.B: the colour a new track gets
    src/edit_circuit.cpp  # IS.7: Reset Layout
    src/edit_track_copy.cpp  # BR25.B: tracks duplicated, copied and pasted
    src/edit_clips.cpp
    src/edit_notes.cpp
    src/edit_transform.cpp  # TF.1: note transformations
    src/edit_time.cpp
    src/edit_automation.cpp
    src/edit_mixer.cpp
    src/edit_tunings.cpp
    src/tuning_notes.cpp  # TW.1: the notes through a change of their tuning
    src/edit_audio.cpp
    src/edit_slide.cpp  # BR25.D: what clips play slid under their bounds
    src/edit_takes.cpp
    src/edit_render.cpp  # FZ.4: flatten, bounce to a new track, consolidate audio
    src/edit_devices.cpp
    src/edit_cables.cpp  # DY.2: cable sources (the sidechain picker)
    src/edit_racks.cpp
    src/edit_eq.cpp
    src/paint_eq.cpp  # VS.4: the paint EQ (the bands drawn in the Visualizer)
    src/paint_mixer.cpp  # VS.34: what volume, mute and pan do to a print
    src/eq_brush.cpp  # VS.5: a brush stroke as bells (mask, fit, lanes)
    src/eq_brush_live.cpp  # VS.49: the bells of a stroke while it is painted
    src/edit_eq_brush.cpp  # VS.5: brush strokes in the paint EQ's lanes
    src/edit_eq_path.cpp  # VS.42: a filter's movement drawn over time, as a stroke
    src/eq_eraser.cpp  # VS.41: the eraser: what it takes away from them
    src/edit_math.cpp
    src/edit_reset.cpp  # RD.1: Reset to Default (a module group back to its definition)
    src/module_presets.cpp  # PS.1: the presets that ship with the program; the preset a module has
    src/edit_multiband.cpp  # MB.1: the Multiband Split's band count
    src/math_expr.cpp
    src/math_plot.cpp  # MX.12: the Math face's plot (static curve, magnitude response)
    src/racks.cpp
    src/drum_kit.cpp  # DR.1: drum kits (pads = rack chains with a Pad Key; roles, choke groups)
    src/edit_groups.cpp
    src/carry.cpp  # TB.9
    src/edit_blocks.cpp
    src/modules.cpp
    src/module_help.cpp
    src/edit_panels.cpp
    src/panel.cpp
    src/item_strip.cpp  # VS.45: a strip of items on a panel (the EQ's bands), folded to one or a window of them
    src/edit_paths.cpp
    src/edit_library.cpp
    src/edit_meta.cpp
    src/devices.cpp
    src/meta.cpp
    src/main_path.cpp
    src/note_flatten.cpp  # AP.7: Flatten to clip (the generated notes of a track's note devices)
    src/plugin_devices.cpp  # VP.4: plugin devices (the sixth block kind)
    src/note_devices.cpp  # AP.2: note devices (the arpeggiator): its params from pq/engine/arp.h's table
    src/note_pattern.cpp  # AP.10: the resolved pattern of a note device (engine sketchArp over its values)
    src/drum_pattern_view.cpp  # DR.4: the Drum Sequencer bar for its panel (the stage functions run offline)
    src/audio_in.cpp  # RT.1: Audio In (record from a track): AudioFrom, the menus' filter, setAudioFrom
    src/wire_types.cpp  # WI.3: declared-type clashes a wiring gesture refuses
    src/wire_depth.cpp  # MD.1: declared source ranges, the Depth law's normalisation
    src/lanes.cpp  # FD.2: lane cables (the estimated width of every wire)
    src/lane_replicate.cpp  # SL.3: a stereo-bound group played once per stereo lane
    src/edit_lanes.cpp  # FD.2: the lane modules' N (Lanes, Merge, Unpack, Pack rebuilt)
    src/instrument_groups.cpp
    src/audibility.cpp
    src/lower.cpp
    src/group_response.cpp
    src/pitch_resolve.cpp
    src/note_bend.cpp  # T7.11a: derived bends between notes (the effective note curve)
    src/edit_ji.cpp    # T7.13: JI group, warp and note-curve edit operations
    src/input_map.cpp
    src/clip_mode.cpp  # VP.1: a note clip in the other mode (Hz / MIDI)
    src/groove.cpp  # GR.1: the document groove (generators, validation, compile entry)
    src/region_groove.cpp  # GR.6: groove sections compiled into per-track warps
    src/edit_groove.cpp  # GR.2: groove ops (track groove sections)
    src/groove_reach.cpp  # BR25.C: what a groove moves, and what holds the rest back
    src/midi_file.cpp  # MF.1: Standard MIDI File reader / writer, note resolution
    src/midi_import.cpp  # MF.2: MIDI file import (resolved notes → clips, tempo, signatures)
    src/midi_export.cpp  # MF.3: MIDI file export (clips → SMF: 12edo, MPE, Degrees)
    src/midi_key.cpp  # SM.1: a note's MIDI key (voice.key, MIDI export's Degrees / 12edo keys)
    src/als_import.cpp  # AL.1: Ableton Live Sets (.als) → tracks, clips, mixer, timing
  # nlohmann/json: only for the tests that link pq_doc (serialize.cpp reads and writes JSON by itself).
  # pq_graph: project → graph lowering (lower.h, T3.17).
  # pq_meta (TMM.3): meta-module state in the model, their expansions in the lowering.
  # pq_engine (AP.2, private): the note devices' param table (pq/engine/arp.h kArpParamInfo, header data only).
  DEPS pq_tuning pq_core pq_graph pq_meta nlohmann_json::nlohmann_json
  # pugixml + zlib (AL.1, private): the .als reader.
  PRIVATE_DEPS pq_engine pugixml::pugixml zlibstatic
)
