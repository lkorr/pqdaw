pq_add_module(pq_dsp
  SOURCES
    src/atoms.cpp
    src/kernels_math.cpp
    src/kernels_logic.cpp
    src/kernels_memory.cpp
    src/kernels_gen.cpp
    src/kernels_tuning.cpp
    src/kernels_gain.cpp
    src/kernels_ramp.cpp
    src/kernels_oversample.cpp
    src/tables.cpp
    src/fft.cpp
    src/spectrum.cpp
    src/transfer.cpp
    src/scope.cpp
    src/spectrogram.cpp
    src/source_analyzer.cpp  # VS.1: one source of the Visualizer: power, pan, width on 384 log rows
    src/chain_fit.cpp  # VS.12: what a chain does to all of its input alike, and what it adds
    src/chain_solo.cpp  # VS.52: what a chain adds, as a sound
    src/print_store.cpp  # VS.1: the print: the sources' columns on the song's grid
    src/stereo.cpp  # VZ.5: the cross-spectrum (Stereo Image, Phase Scope) and the goniometer state (Stereo Field)
    src/waterfall.cpp     # VZ.7: the waterfall analysis (slices of the spectrum analysis)
    src/stereo_cloud.cpp  # VZ.7: the stereo spectrogram analysis (reassigned stereo STFT, ribbon)
    src/loudness.cpp  # VZ.4: the loudness front end (Level Meter, LUFS Meter, Loudness History)
    src/tone_preview.cpp
    src/band_levels.cpp  # VZ.6: Band Levels (the LR crossover tree, band RMS over time)
    src/waveform.cpp  # VZ.6: the Waveform capture (bins, the beat-locked loop)
    src/resample.cpp
    src/frame_table.cpp
    src/frame_table_read.cpp
    src/frame_table_build.cpp
    src/frame_table_slot.cpp
    src/sample_slot.cpp  # SM.2: live sample slots (sample_read / sample_pos / sample_slice)
    src/kernels_sample.cpp
    src/kernels_sampler_warp.cpp
    src/kernels_granular.cpp  # SM.6: the granular atom (8 grains per AVX2 op)
    src/kernels_frame_table.cpp
    src/kernels_wave_live.cpp
    src/kernels_signal_tap.cpp
    src/kernels_curve.cpp
    src/kernels_svf.cpp
    src/kernels_dynamics.cpp
    src/svf_design.cpp
    src/kernels_noise_step.cpp
    src/noise_step.cpp
    src/curve.cpp
    src/fft_mixed.cpp
    src/warp.cpp
    src/warp_voice.cpp
    src/stretch_pool.cpp  # T6.5 (SM.5: moved from pq_engine): the phase-vocoder stretchers (signalsmith-stretch)
    src/sampler_stretch.cpp  # SM.5: the Sampler's Complex / Complex Pro voices (a stretcher per voice lane)
    src/convolve.cpp  # CV.1: the convolution engine (non-uniformly partitioned, PFFFT)
    src/conv_irs.cpp  # CV.2: the built-in IRs, RT60, IR summaries
    src/kernels_convolve.cpp  # CV.1: the convolve atom
    src/imager.cpp  # SI.1: the Stereo Imager's L / R FIR pair from its pan curve
    src/kernels_widen.cpp  # SI.1: the widen atom
    src/kernels_side_band.cpp  # SI.7: the side_band atom (Mono Low / Mono High)
    src/kernels_transient.cpp  # TD.1: the transient atom (ST4b's detector)
    src/kernels_crossover.cpp  # MB.1: the crossover atom (the Multiband Split's tree)
    src/kernels_band_dynamics.cpp  # VS.11: the band_dynamics atom (a dynamic EQ band's detector and gain law)
    src/kernels_level_gain.cpp  # MC.1: the level_gain atom (a band of the Multiband Compressor)
  DEPS pq_core
  PRIVATE_DEPS pq_signalsmith pq_pffft
)
# T6.5: signalsmith-stretch is third-party code instantiated in this TU alone: its warnings off there (/bigobj: the
# library's templates exceed MSVC's default section count).
set_source_files_properties(src/stretch_pool.cpp PROPERTIES COMPILE_OPTIONS "/W0;/bigobj")
