# TMM.4 meta-module faces: the face base and registry, the document target and synthetic voices, the faces.
set(PQ_VIEWS_META_SOURCES
  src/meta/meta_face.cpp
  src/meta/face_targets.cpp
  src/meta/tap_voices.cpp       # TMM.5: the faces' reader over the engine's voice taps
  src/meta/wavetable_face.cpp   # TMM.7: the Wavetable face
  src/meta/envelope_face.cpp    # TMM.11: the Envelope face
  src/meta/spectrum_face.cpp    # TX.spectrum: the Spectrum face (the reusable spectrum display)
  src/meta/scope_face.cpp       # TX.scope: the Oscilloscope face (pq/dsp/scope.h; PQ Meter's oscilloscope)
  src/meta/spectrogram_face.cpp # TX.spectrogram: the Spectrogram face (pq/dsp/spectrogram.h; PQ Meter's spectrogram)
  src/meta/noise_face.cpp       # NZ.1: the Noise face (its display: the trace, the voices, the colour's slope)
  src/meta/sampler_face.cpp     # SM.10: the Sampler face (the oval, the waveform, the voices' playheads)
  src/meta/loudness_faces.cpp   # VZ.4: the Level Meter, LUFS Meter and Loudness History faces (PQ Meter's)
  src/meta/stereo_faces.cpp     # VZ.5: the Stereo Field, Stereo Image and Phase Scope faces (PQ Meter's)
  src/meta/stereo_ribbon.cpp    # VS.2: many stereo ribbons in one picture (the Visualizer's stereo pane)
  src/meta/band_wave_faces.cpp  # VZ.6: the Band Levels and Waveform faces (PQ Meter's multiband RMS and waveform)
  src/meta/waterfall_face.cpp   # VZ.7: the Waterfall face (PQ Meter's 3D waterfall, CPU-projected meshes)
  src/meta/stereo_spectrogram_face.cpp  # VZ.7: the Stereo Spectrogram face (PQ Meter's: the splat canvas, the ribbon)
  src/meta/tuner_face.cpp       # FX.3: the Tuner face (the scope's pitch tracker; the nearest degree of the track's tuning)
  src/meta/wavetable_edit.cpp   # TMM.9: its harmonic editor and draw tools (the math)
  src/meta/wavetable_model.cpp) # TMM.7: its display frames (keyframe spectra, dense frames, the bake at display resolution)
