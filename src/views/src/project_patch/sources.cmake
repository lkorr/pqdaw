# T4.13 the project patch view: the model (lowered graph -> bands, nodes, edges, layout), its scene, the view.
set(PQ_VIEWS_PROJECT_PATCH_SOURCES
  src/project_patch/model.cpp
  src/project_patch/layouts.cpp  # IS.1: which class does which layout (LayoutOptions::layout)
  src/project_patch/arrange_strips.cpp  # IS.1: Strips: the bands under each other, their lanes, the buses round them
  src/project_patch/arrange_islands.cpp  # IS.4: Islands: each group, track and module an outline round what is in it
  src/project_patch/island_shapes.cpp  # IS.16: … where they lie: the row of a group and the master on a side of it, the ways of the cables
  src/project_patch/scene.cpp
  src/project_patch/view.cpp
  src/project_patch/group_pack.cpp  # BR22.B: Ctrl+G packs what it groups; its undo / redo of places
  src/project_patch/circuit_window.cpp  # CW.1: the floating circuit window (setting In place / Floating, shared selection, tether)
  src/project_patch/inline_circuit.cpp  # CI.1: the clicked device's circuit in its frame / under its track's row
  src/project_patch/canvas.cpp
  src/project_patch/ground.cpp  # IS.2: what lies under the blocks, by layout (ground.h)
  src/project_patch/ground_strips.cpp  # IS.2: … Strips: band strips, capsules, the pinned column, live growth
  src/project_patch/ground_islands.cpp  # IS.4: … Islands: soft outlines round the tracks, the groups and the opened devices
  src/project_patch/island_outline.cpp  # IS.4: … the outlines themselves
  src/project_patch/levels.cpp  # IS.5: the whole song: the camera to a level (track, group, module's inside), one out, the picture held over an edit
  src/project_patch/path_bar.cpp  # IS.5: … the bar over the canvas: Zoom out, where the view is, what is beside it; the layout switch
  src/project_patch/space_geo.cpp  # SS.1: the other songs round this one: where each lies in its world, the outlines
  src/project_patch/space_layer.cpp  # SS.1: … going about there, to another song, places by hand, the glide
  src/project_patch/space_paint.cpp  # SS.1: … drawn
  src/project_patch/root.cpp  # MX.18: unbounded zoom into nested circuit areas (the view roots itself in the interior it is inside)
  src/project_patch/panels.cpp  # TX.panel-faces: closed stock devices as their Device-view panels
  src/project_patch/panel_windows.cpp  # GU.5: the groups' panel windows, send-to-panel, link lines
  src/project_patch/mixer_face.cpp  # TX.mixer-look: a track's mixer drawn as a face
  src/project_patch/tree_face.cpp  # GL.2: a band block hosting a widget tree when opened (the tuning and groove blocks)
  src/project_patch/tuning_face.cpp  # BR.tuning-block: a MIDI band's tuning block (closed panel / opened MOS wheel)
  src/project_patch/groove_face.cpp  # GL.2: a MIDI / audio band's groove block (closed plate / opened groove circle)
  src/project_patch/track_face.cpp  # IS.4: the track as a node: what plays there, M / S / arm
  src/project_patch/clip_miniature.cpp  # IS.4: a clip drawn small, for that node and for a lane without an arrangement
  src/project_patch/lane_window.cpp  # T5.x-one-circuit: the MIDI / audio sources as windows onto their lanes
  src/project_patch/lane_edit.cpp  # TX.lane-edit: the windows as an edit surface of the arrangement
  src/project_patch/node_menu_edits.cpp  # TX.node-menu: spawn, insert on a cable, dissolve, push-apart
  src/project_patch/chain_buttons.cpp  # SV.2: a rack's chain: M and S on its block and in its menu, a silent one veiled
  src/project_patch/island_label.cpp  # IS.8: an opened group's name and buttons on its island's line; names typed over it
  src/project_patch/island_drag.cpp  # IS.7a: drags where the layout has the places: onto another island, a copy, a track
  src/project_patch/island_places.cpp  # IS.7b: … and on its own ground: places by hand, Reset Layout, the picture at an undo
  src/project_patch/step_in.cpp  # NV.1: a click on another track's island goes there, a double click all the way
  src/project_patch/island_light.cpp  # PL.1: what sounds shows it with its level
  src/project_patch/island_ripple.cpp  # PL.3: … the lines that run out of it: the field round an island, their pattern
  src/project_patch/warnings.cpp  # IS.8d: the marks of what is wrong with a block, and the snowflake, at every zoom
  src/project_patch/island_live.cpp  # IS.7b: the lines around what is held, as they will be
  src/project_patch/series_drop.cpp  # CD.1: blocks dropped on a block or a cable go into the signal path there
  src/project_patch/sample_place.cpp  # SM.8: audio files dropped on the circuit place Samplers
  src/project_patch/editor_face.cpp  # VP.6: a plugin device in Node mode drawn as its captured editor
  src/project_patch/plugin_face.cpp  # PB.4: any other plugin block: name, vendor / format, Open editor, its params
  src/project_patch/sketch.cpp)
