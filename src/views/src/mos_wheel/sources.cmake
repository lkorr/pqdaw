# MOS wheel (T3.13 region chart; T3.14 the circle view, the popover and the tuning chip).
set(PQ_VIEWS_MOS_WHEEL_SOURCES
  src/mos_wheel/mos_chart.cpp
  src/mos_wheel/circle_paint.cpp  # GL.2: the circle's drawing helpers (shared with the groove circle)
  src/mos_wheel/mos_circle.cpp
  src/mos_wheel/mos_wheel.cpp
  src/mos_wheel/ji_pane.cpp      # TW.2b: just intonation
  src/mos_wheel/tuning_ring.cpp  # TW.2b: the notes of a scale
  src/mos_wheel/circle_notes.cpp)  # TU.2: the circle's lit notes
