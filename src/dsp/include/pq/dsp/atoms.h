#pragma once

// The native leaf atoms of SPEC §7.2 as kernels (T1.6): the list, their ports and semantics, kernel lookup and
// state initialisation. Calling convention, buffer layout and bool masks: kernel.h. State structs: atom_state.h.
// Tables: tables.h.
//
// Semantics (inputs in order; "edge" = rising edge, i.e. input high now and low on the previous sample; all
// edge-detecting atoms start with "previous = low"):
//
// Math (stateless, element-wise; float32 IEEE unless noted):
//   add sub mul div (a, b)            a+b, a−b, a·b, a/b
//   min max (a, b)                    a<b ? a : b, a>b ? a : b (so a NaN in either operand returns b)
//   mod (a, b)                        floored: a − b·floor(a/b) (sign of b; NaN for b = 0); a result that
//                                     rounds to exactly b (mod(−1e−9, 1)) is 0, so it lies in [0, b) for b > 0
//   pow (a, b) / fast_pow             a^b. fast_pow = exp2(b·log2 a): a < 0 → NaN, a = 0 → 0 for b > 0
//   atan2 (y, x)                      MX.2: the angle of (x, y) in [−π, π], pq/core/fast_math.h fastAtan2 (≤ 3e-6 rad;
//                                     a polynomial, one division): signed zeros and ±inf as std::atan2, never NaN
//                                     (a NaN operand gives some angle in [−π, π])
//   cents_to_hz (cents, ref)          ref · 2^(cents/1200); exact form evaluated in double
//   hz_to_cents (hz, ref)             1200·log2(hz/ref); exact form in double
//   neg abs (x)                       −x, |x|
//   sign (x)                          1, −1 or 0 (also 0 for NaN)
//   floor (x)                         floor
//   frac (x)                          x − floor(x), clamped to the largest float below 1
//   sqrt exp log sin tan tanh (x)     exact: SVML at every lane count (sqrt: the instruction), verified ≤ a few ulp
//                                     against double; 1 lane == 8 lanes bit for bit (Q94)
//   fast_sqrt (x)                     = sqrt: the hardware square root is exact and already cheaper
//                                     than an rsqrt + Newton step with zero/inf fix-ups
//   fast_exp fast_log fast_sin fast_tan fast_tanh   pq/core/fast_math.h (error bounds documented there).
//                                     fast_sin is accurate for |x| ≤ 65536 rad; the atom clamps its result to
//                                     [−1, 1], so any finite x gives a finite value (garbage beyond the domain:
//                                     use sine(phase) for unbounded phases); NaN and ±inf give NaN
//   db_to_gain gain_to_db (x)         exact in double; fast_ variants on pq/core/fast_math.h
//   clip (x, lo, hi)                  min(max(x, lo), hi) in that order (NaN x → lo)
//   lerp (a, b, t)                    a + t·(b − a) (one FMA)
//   select (cond:bool, a, b)          cond ? a : b
//   muladd (a, b, c)                  a·b + c, fused (one rounding); for the optimiser's op fusion
//   const (x)                         copy (fills a block from a Spl pattern)
// Logic (bool = lane mask):
//   and or xor nand nor (a, b), not (a)
//   gt lt ge le eq ne (a:real, b:real) → bool   ordered compares (false on NaN), ne is true on NaN
//   gate_to_real (b) → 0.0 / 1.0
//   mux (index, in0 … in{n−1})        in[clamp(floor(index), 0, n−1)] (NaN → in0); numIn = n + 1, n ≥ 1
//   demux (index, x) → out0 … out{n−1}  out_k = (k == clamp(floor(index), 0, n−1)) ? x : 0; numOut = n
//   schmitt (x, lo, hi)               q = x > hi ? true : x < lo ? false : q
//   rise fall change (b)              b∧¬prev, ¬b∧prev, b⊕prev
//   srff (s, r)                       q = r ? false : s ? true : q (reset wins)
//   dff (d, clk)                      on clk edge q = d; output q (the updated value at the edge sample)
//   tff (t, clk)                      on clk edge, if t then q = ¬q
//   counter (up, down, reset, n) → real   edges of up/down step ±1 (both at once: no change); reset (level)
//                                     forces 0 and wins. If n ≥ 1 the count wraps within [0, n−1] (stepping
//                                     past n−1 → 0, below 0 → n−1; a count left ≥ n by shrinking n → 0).
//                                     n < 1 or NaN: no wrap.
//   clockdiv (clk, n)                 pulse divider: out = clk ∧ (k == 0), where k counts clk edges mod n
//                                     (first edge → 0). n = 1 passes clk through; n < 1 or NaN acts as 1.
//   pulse (period)                    one-sample pulses: high on the first sample, then every P = round(period)
//                                     samples. P < 1, NaN or ≥ 2^31: a single pulse on the first sample.
//                                     A new period takes effect after the next pulse.
//   timer (trig, duration)            on trig edge: high for N = round(duration) samples, starting at the edge
//                                     sample (retriggerable; N ≤ 0 or NaN: no output; N ≤ 2147483520)
// Memory:
//   z1 (x)                            x delayed by one sample (initially StateInit::z1Init, default 0)
//   delay / delay_cubic / delay_allpass (x, delay)  delay in SAMPLES (the compiler multiplies a time in
//                                     seconds by sr), fractional, clamped to [1, max] linear, [1, max] cubic
//                                     (4-point Hermite from 2 samples; in [1, 2) linear between the taps 1 and 2
//                                     samples old, continuous at 2), [1.5, max] allpass (first-order allpass,
//                                     fractional part kept in [0.5, 1.5) by moving one sample into the integer part);
//                                     NaN → the minimum. Every tap is ≥ 1 sample old, so x is a DELAYED input
//                                     (a feedback loop through a delay line is legal). max =
//                                     StateInit::maxDelayFrames.
//   delay_whole (x, delay)            (FD.6) the same line read at a WHOLE number of samples: n = ⌊clamp(delay, 1, max)
//                                     + 0.5⌋, out = x[−n] — one tap, no interpolation, so the read is lossless at
//                                     every frequency (a time in seconds · sr that lands an ulp beside a whole number
//                                     reads that number); a moving delay steps a sample at a time. NaN → 1.
//   delay_fade (x, delay, fade, crossfade)  (DT.2) delay_cubic's line and read (the same clamp and taps) whose read
//                                     head never jumps. `fade` in FRAMES (the compiler multiplies seconds by sr; Spl;
//                                     whole, ≥ 1, NaN → 1). `crossfade` (DT.4; Spl, per lane): < 0.5 REPITCH: a change
//                                     to t glides the head from where it is (with its velocity, clamped to the
//                                     monotone range) along a cubic Hermite arriving at t at rest, over
//                                     N = ⌊clamp(|Δ|·(Δ > 0 ? 2 : 1/2), G, ⌊fade·100/3⌋)⌋ frames (Δ = t − h: the
//                                     read rate stays within 1/4 … 4 unless the cap shortens it); never a fade.
//                                     ≥ 0.5 (and NaN) CROSSFADE, DT.2's rule. Per lane the head starts at the delay;
//                                     in Crossfade a later change of the (clamped) delay to t, from where the head is
//                                     (h), with G = fade frames for a Spl delay and 1 for a Blk one:
//                                       −G ≤ t − h ≤ G/2  the head glides linearly to t over G frames (restarted from
//                                                     where it is by a later change): a pitch within one octave
//                                       otherwise      a CROSSFADE: a second head stays at h and fades out while the
//                                                     main one, at t, fades in, equal power (sin / cos) over `fade`
//                                                     frames; a change that cannot glide during a fade waits for its
//                                                     end (then glides or fades from where the head is).
//                                     At rest it is delay_cubic at the head (bit for bit); the second read runs only
//                                     during a fade. Split read: delay_fade:read (delay, fade, crossfade) → out with delay:write.
//   Split kernels for feedback loops scheduled per sample (same state block as the atom; not atoms):
//     z1:read () → out, z1:write (x): read emits the stored value, write stores x (last frame).
//     delay:read / delay_cubic:read / delay_allpass:read / delay_whole:read (delay) → out, delay_fade:read (delay, fade, crossfade) → out, and
//     delay:write (x).
//     Per sample: read at the start, write at the end; read(frames = k) requires delay ≥ k (it reads frames
//     not yet written otherwise — memory-safe, but stale). Reading then writing frame by frame produces
//     exactly the atom's output (tested bit-for-bit).
//   samplehold (x, trig)             on trig edge held = x; output held (initially 0)
//   latch (x, enable)                 while enable is high held = x; output held (initially 0)
// Dynamics (DY.1, kernels_dynamics.cpp; docs/plans/DY.md):
//   follow (x, attack, release)       one-pole envelope: y ← x > y ? y·ra + x·(1 − ra) : y·rr + x·(1 − rr) (one fma
//                                     each, the select last), r = exp(−1 / max(T, 1e−6)) for a time constant of T
//                                     SAMPLES (the compiler multiplies seconds by sr): 63 % of a step after T frames;
//                                     T ≤ 0 or NaN: r = 0, instant. x non-finite (NaN, ±inf) reads as 0
//                                     (AU.dsp: an inf no longer pins y at FLT_MAX). attack / release Spl: r once per
//                                     call; Blk: per frame (the same exp, so a ramp's held value gives the same bits).
//                                     Initially y = 0. Its state decays (hasDecayState): silent input → y → 0; on a
//                                     constant input it converges (hasConvergeState: y → x).
//   window (x)                        the extremum or mean of the last L inputs (this frame's included; before the
//                                     first frame the history is 0): op 0 max, 1 min, 2 mean (StateInit::windowOp),
//                                     L = StateInit::windowFrames (the compiler: max(1, round(time · sr))). x
//                                     non-finite reads as 0 (AU.dsp). max / min: van Herk–Gil-Werman, exact (any split
//                                     of the frames into calls gives the same bits); mean: a running sum in double,
//                                     recomputed from the ring every L frames (drift-free; bits independent of the
//                                     calls too), out = float(sum / L), clamped at ≥ 0 while the window holds no
//                                     negative input (AU.dsp, RB-DY L10: the sum's rounding residue). Bounded: ≤ 2
//                                     passes over L per L frames.
//                                     Its state decays (hasDecayState): silent for 2L frames → every value 0.
//   truepeak (x)                      DY.5: the ITU-R BS.1770-4 Annex 2 true-peak estimate about x[n − 6]: max of |x[n − 6]|
//                                     and |·| of the 4 polyphase interpolants of the standard's 48-tap 4× filter (12
//                                     taps per phase over x[n − 11 … n]; they sit at n − 5.875 … n − 5.125). A fixed
//                                     group delay of 6 frames that it does NOT report as latency (the Limiter delays
//                                     its audio by la + 6 itself). Each phase pair (0, 3) and (1, 2) is mirrored, so
//                                     the kernel takes s_j = x[n − j] + x[n − 11 + j], d_j = x[n − j] − x[n − 11 + j]
//                                     (j < 6) and max(|P + Q|, |P − Q|) = |P| + |Q| per pair. A NaN interpolant is
//                                     skipped (an inf input reads inf). History: 11 frames (initially 0); a FIR, so
//                                     silent for 11 frames → exactly 0 (tail 11; hasDecayState: the host checks all 11).
//   band_dynamics (xL, xR, cutoff, q, gain, threshold, ratio, attack, release, mode)
//                                     VS.11 (kernels_band_dynamics.cpp; pq/dsp/band_dynamics.h, the level, the law and the
//                                     share): the share 0 … 1 of an EQ band's filter that is applied, so that the band
//                                     (x + share · (svf(x) − x)) does min((1 − 1 / ratio) · (level − threshold), |gain|) dB
//                                     towards its gain (a linear amplitude, the svf's), after a one-pole follower. The
//                                     level is the louder channel's through a filter that fits the band (mode 4 bell: the
//                                     band-pass at cutoff and q; 5 low shelf, 6 high shelf: its own side): its
//                                     peak, held for half a wave. One control step every kBandDynamicsStep frames since the state's start
//                                     (any split of the frames into calls gives the same bits), the share on a line between.
//                                     xL … release any rate, all but the sound read at the steps (times in samples: the
//                                     compiler multiplies seconds by sr); mode Spl (structural). 1 or 8 lanes. Silence: a
//                                     Memory atom whose state decays (hasDecayState): flushed, the share is 0.
//   level_gain (xL, xR, input, above, aboveSlope, below, belowSlope, attack, release, amount, knee, detector)
//              → (out, right, level, change)
//                                     MC.1 (kernels_level_gain.cpp; pq/dsp/level_gain.h: the level, the two stages, the
//                                     followers): one band of the Multiband Compressor. x · input (a linear gain) by a gain
//                                     that follows the louder channel's level: over `above` dB aboveSlope dB per dB, under
//                                     `below` dB belowSlope dB per dB (a soft knee of `knee` dB), times `amount`; at most
//                                     kLevelGainMaxDb, nothing under kLevelGainFloorDb. `level`: what it hears (linear, after
//                                     input), `change`: the dB it applies; both of the last control step. xL, xR,
//                                     input … knee any rate (all but input read once per kLevelGainStep frames; attack and
//                                     release in samples); detector Spl (structural: 0 Peak, 1 RMS). One lane only. Any split
//                                     of the frames into calls gives the same bits. With both slopes 0 (or amount 0) out is
//                                     exactly x · input. Silence: a Memory atom whose state decays (hasDecayState): flushed,
//                                     every output is 0.
// Generators:
//   phasor (hz, reset)                uint32 phase; output phase/2^32 in [0, 1) (top 24 bits, truncated);
//                                     increment = round(hz · 2^32 / sr) with hz clamped to [−sr/2, sr/2]
//                                     (negative = backwards; NaN hz = 0 Hz). While reset is high the phase is 0. The output at
//                                     sample t is the phase before adding that sample's increment.
//   sine (phase)                      sin(2π·phase) for any real phase (fast_sin accuracy, ~1.5e-7 abs)
//   sine_hz (hz, reset)               sin(2π·phasor(hz, reset)) fused (same phase accumulator as phasor)
//   wavetable (phase)                 band-limited mipmapped table read, adjacent half-octave levels crossfaded
//                                     by the phase increment (tables.h)
//   noise ()                          uniform white noise in [−1, 1): hash(counter + seed[lane]) (lowbias32),
//                                     independent of block partitioning; lanes use different seeds
//   noise_step (rate, trig, beat, grid, reset, smooth, colour, density, steps, seed, dist, lanes)
//                                     NZ.1 (kernels_noise_step.cpp, pq/dsp/noise_step.h; the Noise module's engine):
//                                     a value DRAWN per step, held or glided between steps. A step happens on a frame
//                                     where any of: the rate's uint32 phase wraps (rate Hz, phase += round(rate ·
//                                     2^32/sr): fractional periods exact on average; ≥ sr: every frame; ≤ 0 / NaN:
//                                     never); trig rises; floor(beat / grid) changes (grid > 0 beats, the sync grid);
//                                     reset rises; or a lane runs its first frame (a fresh state, a voice's note-on).
//                                     A step by trig or a first frame puts the rate's phase at 0 (its next step a
//                                     period later); a rising reset also restarts the lane's stream (from its start)
//                                     and clears its colour history. The draw at frame t is
//                                     hash(key + t − origin) (lowbias32, t the state's frame counter, origin the
//                                     lane's last restart): uniform [−1, 1) (dist 0) or Irwin–Hall 4 at σ = 1/3,
//                                     |x| ≤ 1.155 (dist 1); key = hash(lane seed ^ voice group) (lanes 1) or the
//                                     node's seed for every lane (lanes 0), mixed with round(seed). Then per step:
//                                     colour (dB/oct, −6 … 6: the tilt cascade of noise_step.h on the drawn sequence;
//                                     0: none), fold into [−1, 1] by reflection (colours > 0: none — the cascade's
//                                     input is scaled by the design's bound, so it never leaves [−1, 1]: noise_step.h),
//                                     density (Hz: the step keeps its value
//                                     with probability density · period / sr, else outputs exactly 0; ≥ 100 kHz:
//                                     always), steps (round(steps) = N ≥ 2: N levels across [−1, 1]; 1: 0; ≤ 0: off),
//                                     then a glide from the current output over smooth · period frames (smooth 0 … 1,
//                                     smoothstep u²(3 − 2u): monotone, never past either value; 0: a jump; exactly
//                                     the new value once reached). The period: sr / rate where the rate runs, else
//                                     the frames since the lane's previous step (unknown before one: no glide,
//                                     density keeps). dist and lanes are consts; colour, steps, seed and grid are not
//                                     glided (TX.smooth: a colour change recomputes its design, bitwise compared);
//                                     every input any rate. Output in [−1, 1]. Any split of the frames into calls
//                                     gives the same bits.
// Tables:
//   shaper (x)                        transfer curve (tables.h)
//   SM.2: every sample atom reads a live SampleSlot (pq/dsp/sample_slot.h: Resource::Sample), mono or stereo.
//   sample_read_linear/_cubic (rate, reset, start, loopStart, loopEnd, fade, pingpong, end, fadeIn, fadeOut, units,
//                              tempo, sampleBpm) → (out, playing, right, pos)
//                                     32.32 fixed-point playhead in the sample's frames, advanced by rate × the entry's
//                                     file rate / engine rate (rate 1: the file's own speed) converted exactly
//                                     (floor(·2^32); |rate| ≤ 2^20). The output at t is the interpolated sample at the
//                                     playhead (out: left, right: right — a mono sample's left, copied), then the
//                                     playhead moves. While reset is high the playhead is set to `start`, forward, and
//                                     plays if start lies in [0, end); the lane takes the slot's NEWEST entry there and
//                                     plays that entry until its next reset (a sample swap never changes a sounding
//                                     note; sample_slot.h "Publication"). Initially stopped (silent until a reset).
//                                     Loop when loopEnd > loopStart (floored to frames): passing loopEnd forwards wraps
//                                     to loopStart + (overshoot mod length); passing loopStart backwards wraps to
//                                     loopEnd − 1 − (overshoot mod length), for any rate. pingpong > 0.5: the playhead
//                                     reflects at loopEnd − 1 and at loopStart instead (x → 2b − x) and turns (clamped
//                                     into the loop when |rate| exceeds its length). While the playhead is inside the
//                                     loop, the interpolation taps past the seam come from the other end of the loop
//                                     (ping-pong: are mirrored), so loops are seamless (M1 review L3). fade > 0 (forward
//                                     loops): inside the last F = min(fade, loop length, loopStart) frames before
//                                     loopEnd the output is the equal-power crossfade cos(u)·y(x) + sin(u)·y(x − len),
//                                     u = π/2 · (x − (loopEnd − F)) / F, of the playhead and the frames before
//                                     loopStart (continuous into the wrap); fade 0 is the plain read. Without a loop,
//                                     leaving [0, end) (end floored, at most the length) stops playback (out 0, playing
//                                     false) until the next reset. fadeIn / fadeOut > 0: the output × min(1, (x −
//                                     start)/fadeIn, (end − x)/fadeOut) (the sample's own time). pos: the playhead x.
//                                     Mip levels: a call reads each entry at the level mipLevelFor(the slowest |rate| of
//                                     its playing lanes at the call's first frame) (resample.h: rates above 2 read a
//                                     decimated copy at rate / 2^L; there, no loop seam handling). units (const) 0:
//                                     positions and fades in frames; 1: positions (start, loop points, end, pos) in
//                                     [0, 1] of the lane's sample, fades in seconds of the file. Taps outside the data
//                                     read 0. SM.15, Re-Pitch: tempo > 0 (BPM) multiplies the lane's rate by the
//                                     local speed of the entry's warp law at the playhead: tempo / 60 × the frames
//                                     per beat of the law's segment there (pq/dsp/warp.h WarpLaw over the entry's
//                                     markers) / the file rate — constant per marker segment, changing on the sample
//                                     the playhead enters the next; fewer than two markers: tempo / sampleBpm.
//                                     Everything after reset must be Spl.
//   sample_pos_linear/_cubic (pos)    stateless read of the newest entry's left channel at a position (float, in
//                                     frames); 0 outside [0, length). Sub-sample accurate to ~2^24 frames.
//   sample_slice (key, units) → (start, end)
//                                     the slice n = round(key) − 36 of the newest entry's slice table (sorted start
//                                     frames): [slices[n], slices[n + 1] or the length); no table: slice 0 is the
//                                     whole sample; out of range (or NaN): start = end = 0 (a read from it never
//                                     plays). units as sample_read's.
//   sampler_warp (rate, reset, start, end, loopStart, loopEnd, bpm, sampleBpm, mode, grain, flux, sliceLoop,
//                 envelope, sr, formants, formantOrder) → (out, playing, right, pos)
//                                     SM.4: a dsp::WarpVoice per lane (pq/dsp/warp_voice.h): mode is a
//                                     dsp::AudioWarp value (pq/dsp/warp.h): 2 Beats / 3 Tones / 4 Texture (anything
//                                     else: Tones) over the slot's entry from the lane's last reset (a high reset
//                                     restarts it at that sample on the newest entry, as sample_read). The content
//                                     follows the tempo from the reset: content beats = bpm / 60 per second since then
//                                     (re-anchored at tempo changes only) through the entry's markers (none: sampleBpm
//                                     beats per minute of the file) to a source frame; the pitch is rate × the entry's
//                                     rate scale, integrated per sample (glides move every grain / slice reader
//                                     continuously). start, end, loopStart, loopEnd in [0, 1] of the sample (loopEnd >
//                                     loopStart: the content loops there, the end ignored; else it stops at end with a
//                                     2 ms fade, playing false after it). grain s (Tones / Texture, taken at the reset),
//                                     flux % (Texture), sliceLoop 0 Off / 1 Forward / 2 Back-Forward and envelope %
//                                     (Beats; the slices are the entry's slice table). Cubic reads, the mip level per
//                                     grain / slice from its rate at its start. pos: where the content is, in [0, 1].
//                                     SM.5: mode 5 Complex / 6 Complex Pro: a phase vocoder per lane from the slot's
//                                     stretchers (SampleSlot::stretch, pq/dsp/sampler_stretch.h; none: Tones), read at
//                                     the integrated rate (Tones while it primes, then a 2 ms cross); Pro moves the
//                                     formants back by rate^(−formants %), envelope order formantOrder.
//                                     Everything after reset must be Spl.
//   granular (hz, reset, root, ratio, start, end, position, scan, size, density, sprayTime, sprayPitch, sprayPan,
//             freeze, shape, mode, grains, harmonic, sr) → (out, playing, right, pos)
//                                     SM.6 (pq/dsp/granular.h): ≤ `grains` (1 … 32) grains per lane over the slot's
//                                     entry from the lane's last reset: mode 0 Classic (onsets every sr / hz, read at
//                                     ratio × the file's speed), 1 Loop (every sr / density, read at hz / root ×
//                                     ratio), 2 Cloud (Poisson at density); the voice's position moves from start +
//                                     position · (end − start) by scan × the file's speed through [start, end) (start,
//                                     end, position in [0, 1]; freeze ≥ 0.5 holds it); grains of size s with the shape's
//                                     window (0 Hann, 1 Tukey, 2 Gauss, 3 Triangle, 4 Exp), sprays ± sprayTime s of
//                                     source, ± sprayPitch st, ± sprayPan; harmonic ≥ 0.5: each grain × the next n / d of
//                                     the entry's harmonic list. Randomness a counter hash (StateInit::seed, the voice
//                                     slot, the grain number): repeatable. hz per sample (read at each onset), reset
//                                     per sample, the rest Spl. pos: the voice's position in [0, 1]; playing: 1 from the
//                                     first reset. The slot's GrainTap (SampleSlot::grainTap) gets the live grains.
//   sample_scrub (pos) → (out, right)  (cubic) a read of the newest entry at pos ∈ [0, 1] of its length (outside: 0),
//                                     both channels, at the mip level of the block's fastest |Δpos| · length per sample.
//   convolve (xL, xR, pos) → (outL, outR)  CV.1 (pq/dsp/convolve.h): the convolution of x with the slot's engine's IR
//                                     (BR.AA: pos, a block or a Spl value, the engine's family position, read once per
//                                     64-frame tick: convolve.h "Families"; unwired 0)
//                                     (SampleSlot::convolver: built off the audio thread from the slot's sample and
//                                     the instance's prep params, or the built-in IR), zero latency, non-uniformly
//                                     partitioned (a direct 64-tap head, then FFT partitions 64 … 8192 whose work is
//                                     spread evenly over 64-frame ticks). Mono IR: both channels; stereo: L → L, R →
//                                     R. A swapped engine crossfades from the old one over kConvFadeFrames. No engine:
//                                     0. One lane only (an effect: a voice context finds no kernel), x Blk only. Silence:
//                                     a Memory atom whose state decays (hasDecayState): after the engine's tail
//                                     (ConvEngine::tailFrames, ≈ the IR's length + 2 periods of its largest partition)
//                                     of exactly silent input its output is exactly 0.
// Cubic = 4-point, 3rd-order Hermite (Catmull-Rom); linear = 2-point.
// Stereo (SI.1; kernels_widen.cpp; docs/plans/SI.md "Wide"):
//   widen (xL, xR, g) → (outL, outR)  outL = xL + g·D(M), outR = xR − g·D(M), M = (xL + xR) / 2, D a decorrelator: a
//                                     delay of kWidenDelaySeconds[0] (8 ms) through three Schroeder all-passes (w[n] =
//                                     x[n] + c·w[n − d], y[n] = w[n − d] − c·w[n], c = kWidenAllpassGain, d =
//                                     kWidenDelaySeconds[1 … 3]: 1.31, 2.17, 3.43 ms; whole samples at the node's rate),
//                                     so |D| = 1 at every frequency and a transient is smeared, not echoed. The two
//                                     outputs get the SAME term with opposite signs: outL + outR = xL + xR (the mono
//                                     sum is the input's, to the rounding of the two adds), and −g is +g with the
//                                     outputs' roles exchanged. Any input a block or a Spl value (a param g: its ramp block while it moves).
//                                     A call whose g is 0 throughout copies its input (bit-exact) and computes nothing;
//                                     the lines are then emptied once, so the effect returns from silence. One lane only
//                                     (an effect, like convolve). State: the four lines (sized by the rate:
//                                     stateBytes). Silence: a Memory atom whose state decays (hasDecayState): silent
//                                     input and every line word ≤ eps → flushed, output exactly 0.
//   side_band (xL, xR, lo, hi) → (outL, outR)
//                                     SI.7 (kernels_side_band.cpp): the side only between two frequencies: M = (xL + xR) / 2,
//                                     S = (xL − xR) / 2, outL = M' + S', outR = M' − S', so below `lo` and above `hi` (Hz)
//                                     the output is mono. Linkwitz-Riley, 24 dB/oct, no latency: S' = S through the LR4
//                                     high-pass at lo and the LR4 low-pass at hi; M' = M through the all-pass each pair sums
//                                     to, LP4 + HP4 = (s² − √2 s + 1) / (s² + √2 s + 1). The mid is therefore NOT the input's
//                                     while a filter is on: its level is, at every frequency; its phase turns by 180° at the
//                                     cutoff and 360° in all (peaks can grow by a dB or two). That is what keeps the image:
//                                     a filter on the side alone turns the side against the mid, and a sound panned hard left
//                                     leaned right by 15 dB at the cutoff (24 dB/oct Butterworth) or 3 dB (12 dB/oct).
//                                     Here S' / S over M' / M is k⁴ / (1 + k⁴), k = f / lo (hi / f), real and positive: side
//                                     −6.0 dB at the cutoff, −24.6 dB an octave outside, −0.5 dB an octave inside; hard left,
//                                     L − R = 0.1 / 1.0 / 9.5 / 30 / 54 dB at −2 / −1 / 0 / +1 / +2 octaves, never below 0, and
//                                     so up to Nyquist (one g for a cutoff's sections). Past an hi of 8 kHz: −42 / −38 / −27 dB
//                                     an octave up at 44.1 / 48 / 96 kHz (the bilinear transform squeezes the top).
//                                     lo ≤ 20 Hz and hi ≥ 20 kHz (or NaN): that filter is off; both off: the input bit
//                                     for bit and nothing computed. Read once per 32 frames. A cutoff that is on glides
//                                     (two one-poles of 10 ms, in octaves); a filter comes on at its cutoff, from silence,
//                                     and fades in and out over 60 ms, mid and side by one factor. In a model a
//                                     jump from off to 200 Hz or 2 kHz leaves ≤ −100 dB of a 200 Hz tone above 3 kHz, and
//                                     less beside a bass tone than a mute over 5 ms does (off to 21 Hz, 100 Hz: −28 dB of
//                                     it); a tone right at the cutoff dips for about 20 ms. Within half an octave of each other
//                                     the side fades out as well: met or crossed, the output is mono exactly (outL == outR).
//                                     Every input a block or a Spl value. One lane only (an effect, like widen). State: SideBandState. Silence: a Memory atom whose state decays
//                                     (hasDecayState).
//   transient (xL, xR, threshold, retrigger, focus) → (out, bang)
//                                     TD.1 (kernels_transient.cpp; pq/dsp/transient.h, docs/plans/TD.md): LHI Audio
//                                     ST4b's transient detector on each channel (its arithmetic in double, the pair in
//                                     one SSE2 vector; the prefilter keeps its 48 kHz shape at every rate), the
//                                     amounts linked by max(sL, sR): out = s ∈ [0, 0.995] (0 where the slow envelope is
//                                     exactly 0). bang (Bool) is true for one sample when out reaches `threshold`
//                                     (clamped 0 … 1; out > 0) while armed; it re-arms once out < max(threshold − 0.1,
//                                     threshold / 2) and `retrigger` frames (clamped 5 … 500 ms) have passed since the
//                                     last bang. `focus` the prefilter's centre in Hz (250 … 4000, ≤ 0.45·rate;
//                                     coefficients per call when it moves). xL, xR blocks; threshold, retrigger, focus
//                                     Spl (read once per call). One lane only. State: TransientState (fixed size; the
//                                     rate's coefficients from StateInit::sampleRate). Silence: a Memory atom whose
//                                     state decays (hasDecayState): flushed, a silent input gives out 0, bang false.
//   crossover (xL, xR, bands, slope, f1, f2, f3, f4) → (b1, b1r, b2, b2r, b3, b3r, b4, b4r, b5, b5r)
//                                     MB.1 (kernels_crossover.cpp; pq/dsp/crossover.h, docs/plans/TD.md "MB.1"): the
//                                     Multiband Split's phase-compensated crossover tree — `bands` (2 … 5) bands at
//                                     f1 < … (bands − 1 of them, Hz; sanitised per sample: ≥ 1/6 octave apart in
//                                     20 Hz … 20 kHz), `slope` 6 | 12 | 24 dB/oct (one-pole split | LR2 | LR4, Simper
//                                     TPT SVF sections), L and R in one SSE2 double pair. Band b's pair is (bb, bbr);
//                                     the pairs past `bands` are written 0. The bands sum to an allpass of the input
//                                     (exactly the input at 6 dB/oct). xL, xR, f1 … f4 blocks; bands, slope Spl
//                                     (structural consts). One lane only. State: CrossoverState (fixed size; a change
//                                     of bands or slope restarts the sections at rest). Silence: a Memory atom whose
//                                     state decays (hasDecayState).
// Tuning (T2.6, SPEC §3.3; pq/dsp/tuning_table.h):
//   tuning_hz (degree, equave, hz, cents, generator, period, stretch, reference) → (hz, cents)
//                                     the pitch of Degree `degree` of equave `equave` in the resource's EDO / MOS
//                                     linear form at the given (modulatable) generator, period (EDO: equave),
//                                     stretch and reference, computed in double and rounded once: out.hz =
//                                     reference · 2^(cents/1200), out.cents = the stretched cents from the reference.
//                                     A lane without a finite degree/equave, or whose `hz` input is 0 (a voice before
//                                     its onset), outputs its `hz` / `cents` inputs unchanged (the fallback). Region
//                                     crossings are found at the sample where the generator leaves its interval.
//                                     Reads KernelArgs::splMask at run time (one function per lane count).
//                                     T2.6-fix3: two more inputs, `select` (voice.tuning) and `node` (this node's
//                                     number): with node ≥ 1 a lane is this node's only if select == node, and a
//                                     lane of this node without a degree follows the reference (hz · reference /
//                                     reference₀); a Degree lane's hz input over its static degree pitch (a note's
//                                     ratio to its anchor, a glide) multiplies the computed pitch (kernels_tuning.cpp).
// Smoothed gains (T3.17-fix2, M3 review H1; the mixer's gain stages and sends, kernels_gain.cpp):
//   gain (x, g, time, start)          x · y, where y follows g as a one-pole with time constant `time` (samples;
//                                     ≤ 0: no smoothing): y_k = g + (y₀ − g)·e^(−k/time) over a block's frames
//                                     k = 0, 1, … (y₀ = the previous block's last value, so a frame reads y before
//                                     its update; 1 lane: frame by frame, y = g + d, d ← d·e^(−1/time), so any split
//                                     of the frames into calls gives the same bits, T4.x-fix-dsp). Within 3e-8 of g
//                                     (≈ −150 dB) y snaps onto g; a settled gain costs one multiply per sample (g = 0:
//                                     a zero fill).
//                                     `g` is normally a param (Spl): a block-rate target. A Blk (audio-rate) g is
//                                     used as it is plus the residual a param block left, decaying as above (TX.smooth:
//                                     a param ramp feeds g as a block while it moves; a ramp holding a constant g gives
//                                     the param path's bits; at g = 0 without residual the 1-lane output is exactly
//                                     acc or 0). Non-finite g counts as 0. With `start` 0, y starts
//                                     at 0, so a new instance (a voice lane after its reset) fades in from silence;
//                                     with `start` 1 (T4.x-fix-dsp: device params) its first block starts at g.
//                                     `time` and `start` must be Spl (start may be omitted: numIn 3 reads it as 0).
//   gain_add (acc, x, g, time, start) acc + x · y, y as in gain. Settled at g = 0 it is a copy of acc: nothing at
//                                     all when the output took the accumulator's buffer (in place), so a chain of
//                                     gain_adds (a return's sends) costs nothing for its closed inputs.
// Frame tables and voice taps (TMM.2; kernels_frame_table.cpp; resources frame_table_slot.h, pq/core/voice_tap.h):
//   wavetable_pos (phase, position)   the slot's frame table read by phase (frame_table.h: the level per lane and
//                                     sample from |Δphase|, frames blended at `position` ∈ [0, 1], 6-point read):
//                                     readFrameTableL1 / L8 exactly. One acquire load of the slot per call; when its
//                                     generation changed since the state's, the next 64 samples of this state's
//                                     frame count crossfade linearly from the previous table (out = old + g·(new −
//                                     old), g = (k + 1)/64, exactly new at g = 1; both read on the same phase history)
//                                     in a separate loop, taken only then. A fresh state (generation 0) does not
//                                     fade. Writes the slot's voice tap (the phases read, wrapped to [0, 1), the
//                                     position and |Δphase| per lane) only while a reader is registered. A Spl phase
//                                     is expanded in 64-frame chunks. Any split of a block into calls gives the same
//                                     bits (AQ.18: per occupied lane of a voice group; a free one's output is not
//                                     defined). TMM.12-fix1: a sine table reads as a sine (frame_table.h "Sine tables"); each
//                                     call leaves WavetablePosState::sineMask for the JIT's inline frames.
//   voice_tap (x) → (nothing)         a sink: samples x into the VoiceTap resource (null: nothing) while a reader is
//                                     registered; the record's increment is x's last difference, position 0.
// The Wavetable's live path and Shape mode (TMM.8; kernels_wave_live.cpp; pq/dsp/wave_live.h has the formulas):
//   wavetable_live (phase, position, warp, fold, sync, pd, drive, bias, mode, corr)   (WT.3: pd, drive, bias)
//                                     the slot's frame table read through sync → warp → fold applied per sample
//                                     (wave_warp.h), each tap at the level pair for its instantaneous speed
//                                     (crossfaded), param-rate controls ramped over the block, jumps and kinks
//                                     corrected with band-limited residuals when corr ≠ 0 (output delayed by
//                                     kLiveCorrHalf samples); mode and corr are consts. Every signal input may be
//                                     Spl or Blk (the kernel reads KernelArgs::splMask). Swaps and taps as
//                                     wavetable_pos (the tap at the base rate inside an oversample region).
//   wavetable_shape (x, position)     Shape mode: the table as a transfer curve of x ∈ [−1, 1] (clamped), first-order
//                                     ADAA from the table's antiderivative arrays (a table without them: silence).
// Oversample region converters (TMM.6; pq/dsp/oversample.h has the filters, the conventions and the numbers):
//   oversample_up / _down (x, factor)   polyphase IIR half-band cascade, ×factor up / down (factor Spl: 2, 4, 8, 16)
//   oversample_phase (x, factor)        a phase up by unwrapped linear interpolation (exact for ramps, keeps wraps)
//   oversample_hold / _any (x, factor)  bool up (each mask repeated) / down (any sub-sample high)
//                                     frames = the oversampled count: up-type kernels read frames / factor samples
//                                     and write frames, down-type read frames and write frames / factor.
// Param smoothing (TX.smooth; kernels_ramp.cpp; inserted by the compiler, pq/graph/schedule.h "Param ramps"):
//   param_ramp (x, frames) → out     x a param-rate value (Spl), frames the ramp length (Spl, a const ≥ 1). Per lane:
//                                     its first call starts at x; when x changes (bitwise) the lane ramps linearly
//                                     from where it is to x: over `frames` samples after a rest, to this call's end
//                                     when the call before had a change too (the points of a line, VS.47; no sooner
//                                     than the running ramp, at most twice as steep as lately: kernels_ramp.cpp); a non-finite x
//                                     or position jumps. The output (a block)
//                                     is written ONLY in a call where some lane ramps (ParamRampState::active), with
//                                     every lane's per-frame value: target − inc·(rem − k − 1) while frames remain,
//                                     then the target. A call where no lane ramps writes nothing (its consumers read
//                                     x as the pattern it is); paramRampHold fills the output with the lanes' values
//                                     (= x) when a consumer needs it as a block anyway. While x stands still any
//                                     split of a block into calls gives the same bits; how long a call is decides
//                                     when a line's next point is reached.
// Analysis taps (TX.spectrum; kernels_signal_tap.cpp; the ring pq/core/tap_ring.h, its readers pq/views/devices/
// analysis.h):
//   signal_tap (a, b, c, d) → (nothing)   a global sink: copies its four inputs (a device's input L / R and output
//                                     L / R) into the SignalTap resource's ring (null: nothing) while a reader is
//                                     registered (TapRing::wanted: unwatched one relaxed load per call). Every input
//                                     may be Spl or Blk (a param-rate input is repeated); 8 lanes: the lanes summed.
//   trace_tap (x0, x1, …) → (nothing)  MX.7a: the same sink for n inputs (1 ≤ n ≤ kTraceTapMaxChannels, fixed per
//                                     instance: the op's input count): input i goes to channel i of the SignalTap
//                                     resource's ring, all in ONE write per call, so the channels are sample-aligned
//                                     (a ring of fewer channels drops the rest, one of more repeats the last).
//                                     Unwatched: one relaxed load per call. Every input Spl or Blk (read from
//                                     KernelArgs::splMask); 8 lanes: the lanes summed.
// Control curves (GU.1; kernels_curve.cpp; the model, its double evaluator and the coefficient form in pq/dsp/curve.h):
//   curve (x, convert) → value        a driven control's curve at knob position x (any rate): the slot's CurveData
//                                     (Resource::Curve, a dsp::CurveSlot: one acquire load per call), clamp / wrap /
//                                     signed by its mode, the segment found by comparison (several segments: the
//                                     coefficients gathered per lane), the shape (exact expm1 / log1p / pow), then the
//                                     step and — when the const `convert` ≠ 0 — the output conversion (dB → gain:
//                                     exactly db_to_gain's). Element-wise and stateless; equals curve.h evalCurve to
//                                     float rounding. Without a slot (a lowering without the link's curve slots) it is
//                                     the identity on x.
// Filters (EQ.1; kernels_svf.cpp; the designer, the modes and the exact response in pq/dsp/svf_design.h):
//   svf (x, cutoff, q, gain, mode, stages, prewarp)
//                                     `stages` cascaded TPT state-variable sections (1 … 64; bell, notch: 1), each
//                                     with an output mix over hp / bp / lp / x, so every mode is one recursion per
//                                     section. cutoff in Hz (clamped to [1e−3, 0.49·sr]), q, gain a linear amplitude
//                                     (bell and shelves; ≤ 0 reads −120 dB); mode 0 … 7 = lowpass, highpass, bandpass,
//                                     notch, bell, lowshelf, highshelf, allpass (SvfMode, rounded and clamped);
//                                     prewarp 0 = matched (poles impulse-invariant, numerator magnitude-matched:
//                                     no cramping near Nyquist), 1 = bilinear (plain Simper). mode, stages, prewarp are
//                                     consts (Spl); x, cutoff, q, gain any rate. Per lane the coefficients are designed
//                                     (double, svfDesign) when that lane's inputs change bitwise: once per change at
//                                     param rate, per frame at audio rate. The output is exactly svfResponse of the
//                                     design (to float rounding of the recursion); any split of the frames into calls
//                                     gives the same bits. A non-finite or > 1e30 state is reset to 0 after each call.

#include <cstddef>
#include <cstdint>

#include "pq/dsp/atom_state.h"
#include "pq/dsp/kernel.h"

namespace pq::dsp {

enum class Atom : uint16_t {
  // math, binary
  Add, Sub, Mul, Div, Min, Max, Mod, Pow, PowFast, CentsToHz, CentsToHzFast, HzToCents, HzToCentsFast,
  // math, unary
  Neg, Abs, Sign, Floor, Frac, Sqrt, SqrtFast, Exp, ExpFast, Log, LogFast, Sin, SinFast, Tan, TanFast, Tanh, TanhFast,
  DbToGain, DbToGainFast, GainToDb, GainToDbFast, Const,
  // math, ternary
  Clip, Lerp, Select, MulAdd,
  // logic, stateless
  And, Or, Xor, Nand, Nor, Not, Gt, Lt, Ge, Le, Eq, Ne, GateToReal, Mux, Demux,
  // logic, stateful
  Schmitt, Rise, Fall, Change, SrFlipFlop, DFlipFlop, TFlipFlop, Counter, ClockDiv, Pulse, Timer,
  // memory
  Z1, DelayLinear, DelayCubic, DelayAllpass, SampleHold, Latch,
  // split kernels for per-sample feedback scheduling (not atoms; see above)
  Z1Read, Z1Write, DelayReadLinear, DelayReadCubic, DelayReadAllpass, DelayWrite,
  // generators
  Phasor, SinePhase, SineHz, Wavetable, Noise,
  // tables
  Shaper, SampleReadLinear, SampleReadCubic, SamplePosLinear, SamplePosCubic,
  // tuning as a signal (T2.6)
  TuningHz,
  // smoothed gains (T3.17-fix2: the mixer)
  Gain, GainAdd,
  // frame tables and voice taps (TMM.2: meta modules)
  WavetablePos, VoiceTap,
  // oversample region rate converters (TMM.6, pq/dsp/oversample.h; inserted by the compiler, not callable)
  OversampleUp, OversampleDown, OversamplePhase, OversampleHold, OversampleAny,
  // the Wavetable's live path and Shape mode (TMM.8, pq/dsp/wave_live.h)
  WavetableLive, WavetableShape,
  // TX.smooth: the compiler's param smoothing (inserted by schedule(), not callable; see ParamRamp below)
  ParamRamp,
  // TX.spectrum: the analysis-tap sink (see "Analysis taps" above)
  SignalTap,
  // GU.1: a driven control's curve (see "Control curves" above)
  Curve,
  // EQ.1: the state-variable filter cascade (see "Filters" above)
  Svf,
  // DT.2: the delay line whose read head glides or crossfades (see "Memory" above), and its split read
  DelayFade, DelayReadFade,
  // NZ.1: the noise module's stepped random source (see "Generators" above)
  NoiseStep,
  // DY.1: the dynamics atoms (see "Dynamics" above)
  Follow, Window,
  // DY.5: the BS.1770 true-peak estimator (see "Dynamics" above)
  TruePeak,
  // MX.2: math, binary (see "Math" above; appended, not with its siblings, so no table shifts)
  Atan2,
  // SM.2: the sampler's slice lookup and scrub read (see "Tables" above; appended)
  SampleSlice, SampleScrub,
  // SM.4: the Sampler's Beats / Tones / Texture voice (see "Tables" above; appended)
  SamplerWarp,
  // SM.6: the Sampler's granulator (see "Tables" above; appended)
  Granular,
  // FD.6: the whole-sample delay read and its split read (see "Memory" above; appended)
  DelayWhole, DelayReadWhole,
  // CV.1: partitioned convolution with the slot's IR (see "Tables" above; appended)
  Convolve,
  // SI.1: the stereo widener (see "Stereo" above; appended)
  Widen,
  // MX.7a: the n-input analysis tap (see "Analysis taps" above; appended)
  TraceTap,
  // TD.1: the transient detector (see "Stereo" above; appended)
  Transient,
  // MB.1: the Multiband Split's crossover tree (see "Stereo" above; appended)
  Crossover,
  // VS.11: what makes an EQ band dynamic (see "Dynamics" above; appended)
  BandDynamics,
  // SI.7: the side of a stereo pair between two frequencies (see "Stereo" above; appended)
  SideBand,
  // MC.1: a band of the Multiband Compressor (see "Dynamics" above; appended)
  LevelGain,
  Count_
};
inline constexpr uint32_t kAtomCount = static_cast<uint32_t>(Atom::Count_);
inline constexpr uint32_t kSignalTapChannels = 4;  // signal_tap's inputs: in L, in R, out L, out R
inline constexpr uint32_t kTraceTapMaxChannels = 32;  // MX.7a: trace_tap's inputs (the bits of KernelArgs::splMask)

// TMM.2: FrameTable = a dsp::FrameTableSlot (frame_table_slot.h), VoiceTap = a pq::VoiceTap (pq/core/voice_tap.h).
// TX.spectrum: SignalTap = a pq::TapRing (pq/core/tap_ring.h): kSignalTapChannels channels for signal_tap, the input
// count for trace_tap (MX.7a).
// GU.1: Curve = a dsp::CurveSlot (curve.h).
// SW.1: Plugin is no kernel's: a `plugin` op's slot (engine::PluginSlot), named only to ask its owner's keepAlive.
enum class Resource : uint8_t { None, Wavetable, Shaper, Sample, Tuning, FrameTable, VoiceTap, SignalTap, Curve, Plugin };

// Static description of an atom kernel (for the T1.1 registry and the interpreter).
struct KernelInfo {
  const char* name;       // patch-language name
  uint8_t numIn;          // fixed input count (mux: 1 + n, given at call time; this is the minimum, 2)
  uint8_t numOut;         // fixed output count (demux: n at call time; this is the minimum, 1)
  bool variadicIn;        // mux
  bool variadicOut;       // demux
  uint32_t boolIn;        // bit i: input i is bool
  uint32_t boolOut;       // bit i: output i is bool
  uint32_t splSpecMask;   // inputs whose Blk/Spl choice is a template specialisation (findKernel's mask bits)
  uint32_t splRequired;   // inputs that must be Spl (param rate only)
  uint32_t stateSize;     // sizeof the state struct (0: stateless; DelayState: header only, see stateBytes)
  Resource resource;
  bool inPlaceOk;         // output 0 may alias an input (element-wise stateless atoms)
  bool readsLanes = false;  // SM.14: reads KernelArgs::laneMask (stateful per-lane kernels that stop a freed lane)
  bool oneLane = false;     // CV.1: a 1-lane kernel only (convolve: global audio, its ports say so; 8 lanes: none)
};

const KernelInfo& kernelInfo(Atom a) noexcept;  // RT-safe

// OP.5: how code generated for a schedule can run an atom's ops, frame by frame, without a kernel call. The JIT's
// codegen generates exactly these inline (pq/jit/codegen.h) and the scheduler orders a stage by it (pq/graph/
// schedule.h "Order"): one list, so the two cannot drift apart.
enum class InlineForm : uint8_t {
  Call,         // a kernel call per block (or per sub-block / frame of a loop)
  Elementwise,  // stateless, one output per input frame: inline everywhere
  Exact,        // element-wise through the CRT / SVML (exact transcendentals): inline in per-frame code only, a
                // block-wise call in a slice (the call is the cost; inline it would spill every live register)
  Stateful,     // the simple stateful atoms (one state vector carried from frame to frame): inline in per-frame
                // code and in voice slices
};
InlineForm inlineForm(Atom a) noexcept;  // RT-safe

// Looks up the kernel for `lanes` (1 or 8) and the Spl input mask (bit i = input i is a Spl pattern). Inputs
// in KernelInfo::splRequired must have their bit set; for mux all inputs may be either (any mask). Returns
// nullptr for an unsupported combination. RT-safe (table lookup), though callers normally do it off-thread.
KernelFn findKernel(Atom a, uint32_t lanes, uint32_t splMask) noexcept;

// Whether a call may choose block or pattern for each of its `ramped` inputs (bits of splMask) by itself: the kernel is
// one function for every such mask, which it reads per call. Then only the inputs whose param ramp moves in a block are
// blocks there; for any other kernel one moving ramp makes blocks of them all (pq/graph/schedule.h "Param ramps").
// Both backends ask here. Off-thread. Only the inputs findKernel specialises on can change the function (a mux with 31
// ramped data inputs has none), so at most 2^(those) lookups.
inline bool rampsApart(Atom a, uint32_t lanes, uint32_t splMask, uint32_t ramped) noexcept {
  if (ramped == 0) return false;
  const KernelFn fn = findKernel(a, lanes, splMask);
  const uint32_t spec = ramped & kernelInfo(a).splSpecMask;
  for (uint32_t blocks = spec; blocks != 0; blocks = (blocks - 1) & spec)
    if (findKernel(a, lanes, splMask & ~blocks) != fn) return false;
  return fn != nullptr;
}

// CP.4 (ticket 2026-12-17_23-52-58): an optional PER-FRAME PAIR for a heavy kernel that a per-sample Loop region (a
// feedback loop through it, BR.B) calls one frame at a time. The generated code (pq/jit codegen "Per-frame pairs") calls
// `prepare` at the loop's first frame of each block and every kFramePairPrepareFrames base-rate frames from there, then
// `step` for every frame (those too), each with the KernelArgs the kernel's own call would get (frames 1). `prepare`
// may keep in the op's state what the block's frames share — read only from const inputs, the resource and the lane
// mask —, writes the op's voice tap (AQ.2: `step` does not), must not allocate and is safe to call at any frame (or not
// at all: `step` then works it out itself); `step` gives exactly what the kernel gives for that frame (the
// same bits, the same state after it), falling back to the kernel itself where its own path is needed. The interpreter
// calls the kernel. Either may be null; no `step`: no pair. RT-safe (table lookup), the same arguments as findKernel.
inline constexpr uint32_t kFramePairPrepareFrames = 8;  // a power of two (the voice taps' sample distance)
struct KernelFramePair {
  KernelFn prepare = nullptr;
  KernelFn step = nullptr;
};
KernelFramePair findKernelFramePair(Atom a, uint32_t lanes, uint32_t splMask) noexcept;

// SW.2 (SW-B-04): `n` consecutive 1-lane calls of one slice (calls[k] the KernelArgs its kernel would get, the same
// frames): `svf` calls, and `signal_tap` sinks where bit k of `sinks` is set, with their results. Svf calls of one float
// section at param rate (cutoff, q and gain Spl) run in one frame loop in their order, two independent neighbours (the
// later one's x is not the earlier one's output: a stereo node's channels) as the two lanes of one vector, the units skewed
// by a frame each so that their recursions overlap: the same arithmetic per lane, so exactly their bits.
// VS.40: calls whose cutoff, q and gain are lines (param ramps) join them in rows of up to 16 stereo sections (svf_glide.h),
// and a filter that does nothing (a bell or a shelf at 0 dB, an open pass) only passes its input's name on. Their results are the kernels' to an ear
// (below -78 dB apart, 27 racing bands in a row: a row designs its sections at other frames). A buffer that several calls of the run write
// holds after it what the last of them gives, as after the calls in order.
// A watched sink and any other svf call run their kernel at their place between such runs.
// AQ.5: or 8-lane calls of a voice slice (every svf call and tap 8 lanes). Two svf calls with nothing but taps between
// them, the same modes, Q and gain and a moving cutoff that is the same for both (a stereo filter's channels) run as one:
// a design per lane and frame instead of two, the same bits. Generated code calls it for such runs (pq/jit codegen
// emitSvfChain). RT-safe.
void svfChain(const KernelArgs* const* calls, uint32_t n, uint32_t sinks) noexcept;
inline constexpr uint32_t kSvfChainMax = 32;  // calls per svfChain call (codegen splits longer runs)

// FD.1b: the run-time tap age of a split delay read (DelayReadLinear / Cubic / Allpass / Fade, 1 lane; nullptr for
// every other atom). Called with the KernelArgs of the read op's next call — `in` at the first of the coming frames,
// `frames` the frames left in the block, `splMask` as the kernel will be called (a ramped time is a block), `state`
// — it returns a lower bound (≥ 1) on the age, in frames, of the NEWEST tap the kernel reads in any of those frames,
// however they are sliced into calls. A loop cut at that delay line may run that many frames between a read and its
// write (pq/graph/schedule.h "Run-time bounds"). The bound is taken from what the kernel will read: the time values
// themselves (every input must be complete for those frames) and, for delay_fade, where its gliding and fading heads
// are (kernels_memory.cpp delayFadeAge has the argument). Never optimistic; cost O(1) for a Spl time, one min / max
// pass over the frames for a block. Reads only: the state is not changed. RT-safe.
using DelayAgeFn = uint32_t (*)(const KernelArgs&) noexcept;
DelayAgeFn findDelayAge(Atom readKernel) noexcept;
// CX.3 (pq/graph/schedule.h "Pass-through outputs"): a kernel that, for some calls, only copies inputs to its outputs.
// findPassThrough(a, lanes): the predicate (null: never) — true when THIS call (these arguments, this block) would
// write output k as an exact copy of input passThroughInput(a, k) (a block, not a pattern), so the caller may skip
// the call and let the readers of output k read that input instead. passThroughInput: the input output k copies, or
// −1. tuning_hz (8 lanes): hz ← hz input, cents ← cents input while the tuning is unmodulated. RT-safe.
using PassThroughFn = bool (*)(const KernelArgs&) noexcept;
PassThroughFn findPassThrough(Atom a, uint32_t lanes) noexcept;
int32_t passThroughInput(Atom a, uint32_t out) noexcept;

// gain / gain_add, 1 lane, param g (T4.x-fix-dsp): what a call does before its frames (prepare the coefficient for
// `tau` samples, retarget to g, honour `start`), so that generated code can run the frames inline (the per-frame
// definition in kernels_gain.cpp: y = target + d; out = (d == 0 && target == 0) ? (acc or 0) : fma(x, y, acc or 0);
// d = d·r, snapped to 0 below kGainSettled). Idempotent within a block (same g, tau, start). RT-safe.
inline constexpr float kGainSettled = 3e-8f;  // |residual| below this (≈ −150 dB): settled (exactly the target)
void gainPrologue(void* state, float g, float tau, float start) noexcept;
// The same for the 8 lanes of a voice group (g, tau and start: 8-float patterns); its frames: param8 in kernels_gain.cpp,
// called a frame at a time. RT-safe.
void gainPrologue8(void* state, const float* g, const float* tau, const float* start) noexcept;
// TX.smooth: the same for a call whose g is a block (a param ramp, or audio rate): prepare; a first call honours
// `start` towards g0 (its first frame's g); a started gain keeps its residual (no retarget). RT-safe.
void gainAudioPrologue(void* state, float g0, float tau, float start) noexcept;

struct StateInit {
  double sampleRate = 48000.0;
  uint32_t lanes = 1;            // 1 or 8 (the delay line's ring layout and the svf's section layout depend on it)
  uint32_t maxDelayFrames = 0;   // delay lines: largest delay in samples (≤ maxDelayFramesLimit(lanes))
  uint32_t seed = 0;             // noise: per-node seed (e.g. the NodeId), mixed with the lane index
  float z1Init = 0.0f;           // z1, z1:read, z1:write: the output before the first input (the language's `init`
                                 // input, a const; for a bool z1 pass boolMask(true) or 0)
  uint32_t voiceGroup = 0;       // TMM.2: the voice group a voice-arena state block belongs to (the image host sets
                                 // it per group; 0 in schedules): wavetable_pos / voice_tap write their tap record there
  uint32_t svfSections = kSvfStateSections;  // EQ.1b, svf: the sections its state holds (1 … 64; the compiler gives
                                             // svfSectionCount of its mode / stages consts; the kernel clamps to it)
  uint32_t windowFrames = 1;     // DY.1, window: L (≥ 1, ≤ windowFramesLimit(lanes); the compiler: round(time · sr))
  uint32_t windowOp = 0;         // DY.1, window: 0 max, 1 min, 2 mean (others: max)
};

// Largest delay-line ring a state block may hold: 1 GiB. Keeps every ring float index (frame · lanes) far inside
// int32 (the gathers' index type) and every state block inside the compiler's uint32 arena offsets.
inline constexpr size_t kMaxDelayRingBytes = size_t{1} << 30;

// Largest StateInit::maxDelayFrames whose ring fits kMaxDelayRingBytes for `lanes` (1 or 8): 2^28 − 10 frames
// mono (93 min at 48 kHz), 2^25 − 10 per voice group (11.6 min). The compiler rejects a larger `max` with an
// error naming the node; stateBytes()/initState() clamp to it as a last line of defence, so the ring a state
// block is sized for is always the ring its kernels address.
uint32_t maxDelayFramesLimit(uint32_t lanes) noexcept;  // RT-safe
// The delay header's float copy of an integer maximum: rounded toward 0 (AU.1: to nearest, above 2^24 it could land
// past the ring's headroom). RT-safe.
float delayMaxFloat(uint32_t maxDelay) noexcept;
// DY.1: the largest StateInit::windowFrames (the values and, for 8 lanes, the scratch within kMaxDelayRingBytes).
uint32_t windowFramesLimit(uint32_t lanes) noexcept;  // RT-safe

// Bytes of state (0 for stateless atoms). For delay lines: header + ring (≤ sizeof(DelayState) + kMaxDelayRingBytes), computed in
// size_t. svf (EQ.1b): kSvfHeaderBytes + svfSections sections of `lanes` lanes (≤ sizeof(SvfState)). widen (SI.1): its
// header + four lines sized by StateInit::sampleRate. Not RT-relevant.
size_t stateBytes(Atom a, const StateInit& init) noexcept;

// Which bytes of an atom's 8-lane state block belong to one voice lane (M1 review L7): what the VoiceEngine resets at
// a note-on and moves when a voice changes group, without knowing the state structs. Per-lane fields are [8] arrays,
// so inside them word w belongs to lane w mod 8; they come first in every struct (atom_state.h). Declared for every
// stateful atom (tests/dsp/test_lane_state.cpp checks that, and checks each PerLane declaration by running the
// kernel on lane-permuted inputs).
enum class LaneState : uint8_t {
  None,       // stateless (or not declared: a stateful atom must never return this)
  PerLane,    // bytes [0, perLaneBytes) are per-lane [8] arrays; the rest is shared by the group's lanes (phasor's
              // incScale/halfSr, noise's counter; noise's per-lane seeds are constant from StateInit, so 0 bytes)
  DelayLine,  // DelayState: shared header, [8] arrays per lane (delay_fade heads, apY1), start[8] + the ring (VoiceEngine, O(1))
  Whole,      // every word of the entry (whatever its size: svf, sized by its sections) is per lane; the values the
              // group shares are replicated in each lane
};
struct LaneStateInfo {
  LaneState kind = LaneState::None;
  uint32_t perLaneBytes = 0;  // PerLane only
};
LaneStateInfo laneStateInfo(Atom a) noexcept;  // RT-safe

// ---- Silence (SPEC §7.7, T1.x-silence) ---------------------------------------------------------------------------
// Each atom's "silent in → silent out after tail T" declaration, from which the scheduler builds a program's sleep plan
// (pq/graph/schedule.h, "Sleep"). Silent = exactly ±0 (bools: false). Inputs a rule does not name are coefficients
// (any finite value). Checked for every atom by tests/dsp/test_silence.cpp, which runs each kernel on silent inputs.
enum class SilenceRule : uint8_t {
  None,      // no guarantee: generators, values that are not 0 at 0 (exp, cos, db_to_gain, ge/le/eq, not, nand),
             // tables, held values (sample&hold, latch, flip-flops, counters, schmitt)
  Any,       // the output is ±0 when ANY input named in `inputs` is ±0 (mul, and)
  All,       // the output is ±0 when ALL inputs named in `inputs` are ±0 (add, sub, min, max, neg, tanh, lerp(a, b, t), …)
  Clip,      // clip(x, lo, hi): All over {x} when lo ≤ 0 ≤ hi (the scheduler checks constant bounds)
  MulAdd,    // muladd(a, b, c): (a or b) and c
  Memory,    // z1, delay lines, rise/fall/change: the output is the stored history of `inputs` (the split reads: of the
             // write's input). Silent once `inputs` have been silent for silenceTail() frames: the TAIL. svf (EQ.1b):
             // its history decays (hasDecayState): silent once `inputs` are silent and decayStateSmall()
  Smoother,  // gain / gain_add: All over `inputs`; the state (target, residual) is settled once its residual is
             // exactly 0, and stays settled while the `settle` inputs (target, time) keep their values
};
struct SilenceInfo {
  SilenceRule rule = SilenceRule::None;
  uint32_t inputs = 0;  // bit i: input i (mux: every input after the index)
  uint32_t settle = 0;  // Smoother: the inputs whose change moves the state
};
SilenceInfo silenceInfo(Atom a) noexcept;  // RT-safe
// The tail: frames of history a stateful atom keeps (z1 and edge detectors 1; a delay line floor(max) + 3, its
// oldest tap; stateless atoms and smoothers 0).
uint32_t silenceTail(Atom a, const StateInit& init) noexcept;  // RT-safe
// EQ.1b: an atom whose history DECAYS rather than ends (svf: an IIR; DY.1: follow, and window, whose values are only
// all 0 again once a segment / ring wrap has passed) is a Memory atom with tail 0 whose state the host
// checks instead (DY.5: truepeak's history ENDS after its tail of 11, but it is 11 words per lane, so the host checks it
// the same way rather than as a one-word z1 memory): decayStateSmall = every state word (of every lane; the host's are global 1-lane blocks) is ≤ eps (NaN:
// false); decayStateFlush sets those words to exactly 0 (the block's output is then exactly 0 for a silent input) and
// returns whether one was not 0 yet. False / nothing for other atoms. RT-safe.
// AU.dsp (RB-DY L11): `historySmall` = this state was found ≤ eps at an earlier look and its input has been exactly
// silent since, so the history it holds is still ≤ eps (a window's ring then only gained zeros): its O(L) values are not
// scanned again (the O(1) words are).
bool hasDecayState(Atom a) noexcept;
bool decayStateSmall(Atom a, const void* state, float eps, bool historySmall = false) noexcept;
bool decayStateFlush(Atom a, void* state) noexcept;
// CP.7: phasor, sine_hz: what the phase of lane 0 (PhasorState::phase, 2^32 = one cycle) grows by per frame at `hz`, exactly
// as the kernel and the generated code step it. n frames at one rate add n times that, modulo 2^32. RT-safe.
uint32_t phaseIncrement(const PhasorState& state, float hz) noexcept;
// AU.dsp (RB-DY H4): an atom whose state CONVERGES on a constant input rather than decaying to 0 (follow: y → x). In
// float a one-pole stops moving at a fixed point (x itself, or an ulp-bound step short of it: the step (x − y)·(1 − r)
// rounds away; with a slow release that is up to ~0.5 dB short of a 70 dB target), so the host does not compare y with
// x: convergeStateStill = every lane's y is bit for bit what it was at the start of the last call (FollowState::y0).
// After a call on a constant input with constant coefficients that means a fixed point: every later frame gives the
// same y, so the state needs no flush. A follower decaying toward 0 never stops in float before it underflows, so a lane
// whose |y| ≤ eps and did not grow in that call (|y| ≤ |y0| ≤ eps) counts too, and is set to 0 (its constant is then 0,
// or so small that the call moved it less than eps: |c| ≲ eps / (frames · (1 − r)), the same order). False for other
// atoms. RT-safe.
bool hasConvergeState(Atom a) noexcept;
bool convergeStateStill(Atom a, void* state, float eps) noexcept;

// AU.dsp (RB-DY H4): what a stateless atom does to CONSTANT inputs known only by their bounds (the sleep plan's values
// under its hypothesis H: a silent input is [0, 0], fast_gain_to_db of it [−inf, −inf], a ranged param its range, a
// literal a point). rangeOf: true and `out` = bounds of every output the kernel can give for inputs within `in`
// (numIn of them, mux: the actual count), never NaN; false when the atom has no rule or a NaN could arise (0 · inf,
// inf − inf, x / [.. 0 ..], sqrt or log of a negative). The rules follow the kernels' own operations (correctly rounded
// ops are monotone, so the corners bound them; the approximations are widened by more than their error bounds), and
// tests/dsp/test_silence.cpp checks them against the kernels. Bool inputs (select's condition, mux's index) may be
// anything. Rules: add sub mul div min max neg abs floor sqrt(_fast) clip muladd lerp select mux const gain_to_db(_fast)
// db_to_gain(_fast).
struct ValueRange {
  float lo = 0.0f, hi = 0.0f;  // lo ≤ hi; ±inf allowed, NaN never
};
bool rangeOf(Atom a, const ValueRange* in, uint32_t numIn, ValueRange& out) noexcept;  // RT-safe

// Writes the initial state into `state` (stateBytes bytes, kStateAlign-aligned). No allocation: RT-safe, so it
// can also reset a voice's state on the audio thread (cost: proportional to the delay ring for delay lines; the
// VoiceEngine resets one lane of an 8-lane delay line in O(1) through DelayState::start instead).
void initState(Atom a, void* state, const StateInit& init) noexcept;  // RT-safe

// ---- Param smoothing (TX.smooth) ---------------------------------------------------------------------------------
// How long a param-rate value that stood still takes to ramp to a new value at an audio-rate input (pq/graph/schedule.h
// "Param ramps"; chosen by measurement, bench/RESULTS.md TX.smooth and QUESTIONS Q?-TX.smooth-a): 20 ms, linear. One that
// moves on with every call is followed one call behind (kernels_ramp.cpp, VS.47).
inline constexpr double kParamRampSeconds = 0.020;
// The inputs of atom `a` (numIn inputs, for mux the actual count) that the compiler may feed a ramp instead of a
// param-rate value: every real input that can be audio rate, except the ones whose value is a choice or a count
// (mux / demux index, counter / clockdiv n, pulse period, timer duration, tuning_hz entirely (pitch identities, and tuning automation is already per sample);),
// state-init or required-Spl inputs (times, factors, modes). Bit i = input i. RT-safe.
uint32_t rampableInputs(Atom a, uint32_t numIn) noexcept;
// Fills `out` (frames · lanes floats, lanes 1 or 8) with each lane's current value of a param_ramp state that did not
// ramp in this block (its target, i.e. its input): what a consumer reading the ramp as a block sees then. RT-safe.
void paramRampHold(const void* state, float* out, uint32_t frames, uint32_t lanes) noexcept;

}  // namespace pq::dsp
