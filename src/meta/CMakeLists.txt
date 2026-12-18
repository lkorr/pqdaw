# pq_meta (TMM.3): meta modules — the type registry, state data, deterministic expansion to graph patches, the prelude
# loaders give `meta_<type>` calls, and the built-in types (the Wavetable, the Envelope, the analysers), the off-thread
# frame-table builder (TMM.5). docs/plans/MM.md "Architecture".
pq_add_module(pq_meta
  SOURCES
    src/data.cpp
    src/envelope.cpp
    src/expand.cpp
    src/noise.cpp
    src/registry.cpp
    src/sampler.cpp         # SM.2: the Sampler engine
    src/convolver.cpp       # CV.1: the Convolver engine (the Convolution Reverb's convolve atom)
    src/imager.cpp          # SI.1: the Imager EQ engine (the Stereo Imager's L / R FIR pair on the convolve atom)
    src/table_builder.cpp
    src/spectrum.cpp
    src/oscilloscope.cpp
    src/tuner.cpp           # FX.3: the Tuner (the Oscilloscope's tap; the face names the pitch in the track's tuning)
    src/spectrogram.cpp
    src/analysers.cpp       # VZ.4 / VZ.5: the L / R pass-through analysers (loudness, stereo)
    src/band_wave.cpp       # VZ.6: Band Levels, Waveform
    src/user_defaults.cpp   # VZ.1: saved defaults for new instances
    src/wavetable.cpp
    src/wavetable_factory.cpp  # WT.7: the generated factory tables
  DEPS pq_core pq_graph pq_dsp)
