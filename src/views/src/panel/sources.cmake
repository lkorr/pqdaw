# GU.3: group panels — the element registry and the generic kinds, the curve editor, the panel's face (and its
# element tile cache, the group inspector's panel, the PanelHost widget), the document's panel target.
set(PQ_VIEWS_PANEL_SOURCES
  src/panel/elements.cpp
  src/panel/glyphs.cpp  # PU.1: the live glyphs (knob / toggle icons, tab icons)
  src/panel/curve_element.cpp
  src/panel/rich_elements.cpp  # GU.5b: dial, arc, orbit
  src/panel/embed_element.cpp  # GU.6: an embedded child panel
  src/panel/engine_elements.cpp  # GU.7: the native engines' faces as elements, the meter
  src/panel/stroke_reach.cpp  # VS.53: how far a painted EQ goes over the song
  src/panel/response_elements.cpp  # EQ.4: the response and phase displays, the band type chooser
  src/panel/item_strip.cpp  # VS.45: a strip of items (the EQ's bands): its window on a face, its fold and its bar
  src/panel/band_gain.cpp  # VS.11: a dynamic EQ band's switch and the gain it applies now
  src/panel/transfer_element.cpp  # DY.3: the static transfer curve display
  src/panel/plot_element.cpp  # LF.1: the shape plot (a group's curve over its In, a live dot)
  src/panel/trace_element.cpp  # MX.3: the trace scope (a scope of several signals on one tap)
  src/panel/math_element.cpp  # MX.3: the Math module's op circle
  src/panel/math_program_editor.cpp  # MX.16: the Math module's program editor (the multi-line bubble)
  src/panel/circuit_element.cpp  # MX.11: a group's circuit area (its interior, drawn by the project patch)
  src/panel/math_plot_element.cpp  # MX.12: the Math face's function plot (static curve / magnitude response)
  src/panel/lane_element.cpp  # FD.2: the lane modules' N chip
  src/panel/reset_element.cpp  # MX.19: the Reset button (a block's running state, no undo step)
  src/panel/math_letter_element.cpp  # BR17.F: a Math variable's name, dragged to reorder the variables
  src/panel/matrix_route.cpp  # LV.2: the Matrix's routing view
  src/panel/conv_ir.cpp  # CV.2: the Convolution Reverb's IR display and IR menu
  src/panel/crossover_element.cpp  # MB.2: the Multiband Split's filter display and band rows
  src/panel/level_strip_element.cpp  # MC.1: the Multiband Compressor's level strip per band, a band's remove button
  src/panel/pan_curve.cpp  # SI.2: the pan curve drawn on a Stereo Image display (the Stereo Imager's face)
  src/panel/mono_edge.cpp  # SI.7: the handles of Mono Low / Mono High on it
  src/panel/spread_element.cpp  # FD.3: the Spread module's line (ticks between Min / Max handles) and shape cells
  src/panel/drum_elements.cpp  # DR.1: the Drum Sampler face's pad grid and role menu
  src/panel/drum_seq_elements.cpp  # DR.4: the Drum Sequencer panel's pattern view
  src/panel/arp_elements.cpp  # AP.6: the arpeggiator panel's step lanes, pattern view, glide shape, presets
  src/panel/tempo_slider.cpp  # DT.1: the tempo-marked time slider (the Delay Tap's face)
  src/panel/cable_source.cpp  # DY.2: the cable source picker (a sidechain's source track)
  src/panel/group_responses.cpp  # EQ.4: groups' analytic responses, one lowering per structural revision
  src/panel/group_panel_face.cpp
  src/panel/doc_target.cpp
  src/panel/block_frame.cpp  # GU.13: a leaf block's panel (and a rack's macros) in its Device-view frame
  src/panel/preset_element.cpp  # PS.1: a module's preset on its strip
  src/panel/style_schemas.cpp  # GU.8: named style sets per element kind
  src/panel/panel_window.cpp)  # GU.5: the panel window, its editor and inspector
