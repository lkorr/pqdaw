# CV: Convolution Reverb module (user 2026-12-06: "add a convolution reverb module"; design by the orchestrator while the user was away — reversible choices, Qs filed)

## Design
- `module:convolution` ("Convolution Reverb"), a stock module like Reverb / Compressor: a group whose heavy part is one
  new native atom `convolve` (partitioned FFT convolution). Dry / wet, predelay, filters around it are existing atoms.
- **IR source**: a sample from the library (drop from the browser, or the face's IR picker reusing SP.1's
  `views::SamplePicker` filtered to samples). Built-in IRs generated procedurally (no binary assets): Room, Hall,
  Plate, Chamber, Spring-ish: band-split exponential-decay noise with per-band RT60 + early reflections; deterministic
  seed. Stored on the device like the Sampler stores its sample reference.
- **IR prep off-thread** (never on the audio workers): load → resample to the engine rate (`pq/dsp/resample.h`) →
  Start trim, Reverse, Stretch (resample by 0.5…2), Decay (multiply the tail by an extra exponential envelope),
  normalise to a fixed energy so presets level-match → partition + FFT → hand over lock-free like other prepared
  resources (follow how Sampler / frame tables hand over). Changing these = re-prep (off-thread), crossfade old→new.
- **Algorithm**: zero added latency. Head: direct time-domain FIR for the first block-size taps (AVX2), then
  non-uniformly partitioned overlap-save (Gardner / Wefers: e.g. sizes B, 4B, 16B … doubling groups), each partition
  size's work spread evenly over the blocks it spans so per-block CPU is flat (no spikes on big-partition boundaries).
  FFT: the existing `pq/dsp/fft.h` or signalsmith-linear (already a dependency) — measure, pick the faster; no new dep
  unless both are > 1.5× slower than pffft (then add pffft, BSD, pinned).
- **Channels**: mono IR → both channels; stereo IR → L→L, R→R. True-stereo (4-ch) not in v1 (Q).
- **Live params** (no re-prep): Dry/Wet (equal power), Predelay 0…250 ms, Low Cut / High Cut on the wet, Width (M/S on
  the wet), Gain. **Prep params**: IR, Start, Length, Stretch, Decay, Reverse.
- **Sleep**: the unit sleeps after IR-length of silent input (tail-aware), like the stock Reverb's rule.
- **Face**: IR waveform (decay envelope drawn, dims the trimmed parts), IR name + picker, knobs; consistent with
  Reverb's face; RT60 readout per IR.

## CV.1 Engine + module (DSP; verification -Affected -Slow + ship pq_bench_dsp link)
- `convolve` atom + prep path + module group + presets; ARCHITECTURE atom / module sections.
- Tests: impulse → IR (≤ −100 dB error) for IR lengths 1 sample, B−1, B, B+1, 10 s, at block sizes 16…2048 and odd
  sizes; white noise vs a double-precision direct convolution reference; zero latency; RtScope allocation trap;
  test_parallel scenario; prep swap mid-playback clickless; sleep after tail.
- Bench (pq_bench_dsp, `bench/RESULTS.md` from ship): 1 s / 3 s / 8 s stereo IR @ 48 kHz, block 128: mean and worst
  per-block ns; worst/mean ratio shows the spreading works.

## CV.2 Face + IR loading + built-in IRs (views; after CV.1)
- Panel, IR drop / picker, procedural IR set, golden of the face, real-dispatch test for dropping an IR.
