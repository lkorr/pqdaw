// SW.U2: the built-in modules' controls, in a line each, for the info view (modules.h controlHelp). What a control does
// in plain words; the value, its units and its range the info view adds from the control itself (views Element::
// describe), so a line here never repeats a number that could drift from the code. Keyed by the module's definition key
// (Device::module) and the control's name: a value block's name, else the engine's param / setting name.
#include <algorithm>
#include <string>
#include <string_view>

#include "pq/document/modules.h"

namespace pq::doc {

namespace {

struct Help {
  std::string_view module, control, text;
};

// (Lines end without a full stop: the info view adds ". Now: <value> …".)
constexpr Help kHelp[] = {
    // ---- The strip under every group's face (BR21.B; panel.h "The strip"): module "*" ----
    {"*", "strip mix", "The mix of what goes into the module and what comes out of it (100 %: only the processed signal)"},
    {"*", "oversample", "Runs the module at 2, 4 or 8 times the sample rate (less aliasing, more CPU, a little latency)"},
    // ---- Phase Accumulator / VCA (GU.4) ----
    {"phase_acc", "Frequency", "The phase's rate, added to what reaches In (a note's Hz); a cable may take it below 0, running the phase backwards"},
    {"phase_acc", "Pitch", "Transposes the frequency in cents (1200 = an octave)"},
    {"phase_acc", "Phase", "Offsets the phase (a whole turn is 1); wire a signal here for phase modulation"},
    {"phase_acc", "Amplitude", "Scales the phase ramp at Out (1: 0 … 1 per turn)"},
    {"vca", "Value", "The gain the input is multiplied by (1: unchanged, 0: silent, negative: inverted); the knob is finest near ±1"},
    {"vca", "DC", "Feeds a constant 1 into the input while no cable reaches it, so the VCA outputs its gain: a DC offset or an adder"},
    // ---- Wavetable (engine) ----
    {"wavetable", "phase", "Offsets where in the cycle the wave is read (a whole cycle is 1)"},
    {"wavetable", "fold", "Wavefolds the wave: louder peaks fold back on themselves, adding bright harmonics"},
    {"wavetable", "warp", "Bends the wave's phase (the warp-mode glyphs pick Bend, Mirror or Pulse width): negative and positive bend opposite ways"},
    {"wavetable", "sync", "Hard-sync: replays the start of the wave faster within each cycle, for the classic swept-sync sound"},
    {"wavetable", "pd", "Phase distortion: speeds up one half of the cycle and slows the other, Casio-CZ style"},
    {"wavetable", "drive", "Saturates the wave (a level-compensated tanh): rounder and denser at the top"},
    {"wavetable", "bias", "Bends the wave asymmetrically (even harmonics; into the drive too) and offsets the fold"},
    // ---- Envelope (engine) ----
    {"envelope", "attack", "Time to rise from 0 to the peak when the gate opens"},
    {"envelope", "decay", "Time to fall from the peak to the sustain level"},
    {"envelope", "sustain", "The level held while the gate stays open (a fraction of the peak)"},
    {"envelope", "release", "Time to fall to 0 after the gate closes"},
    {"envelope", "amount", "Scales the envelope's peak: the output is In × the envelope × this"},
    {"envelope", "mode", "Gate: the envelope holds at sustain while the gate is open; Trigger: each rising gate plays attack, decay and release in one go"},
    // ---- Noise (engine) ----
    {"noise", "rate", "How many new random values are drawn per second; at the top a new one every sample (plain noise)"},
    {"noise", "sync", "The note value a new random value is drawn on, locked to the song"},
    {"noise", "smooth", "Glides from one value to the next over this share of a step (0: stepped)"},
    {"noise", "colour", "The noise's spectral slope in dB per octave: negative darker (pink, brown), 0 white, positive brighter (blue, violet)"},
    {"noise", "density", "Roughly how many steps per second keep their value, the rest output 0 (sparse clicks and dust); at the top every step keeps it"},
    {"noise", "steps", "Quantises the output to this many levels across Min … Max (0: off)"},
    {"noise", "min", "The lowest value the output reaches"},
    {"noise", "max", "The highest value the output reaches"},
    {"noise", "seed", "Which random stream is played: the same seed gives the same values"},
    {"noise", "clock", "What draws a new value: Rate (per second), Sync (the song's grid) or Note (each note-on); a cable into In overrides it"},
    {"noise", "dist", "Uniform: every value in the range equally likely; Gaussian: values cluster round the middle"},
    {"noise", "restart", "On play: every playback and bounce draws the same values; Free: never restarts; On note: every note the same pattern"},
    {"noise", "voices", "Per voice: each note draws its own values; Shared: one stream for all voices"},
    // ---- Sampler (engine + group) ----
    {"sampler", "mode", "Classic: loops while the key is held; One-Shot: plays start to end; Slice: a slice per key from C1; Granular: plays it as grains"},
    {"sampler", "warp", "How the sample follows the song's tempo: Off (plays at the note's pitch), Re-Pitch (speed follows tempo), or a time-stretch mode (Beats, Tones, Texture, Complex, Complex Pro)"},
    {"sampler", "loop", "Classic's loop while the key is held: Off, Forward, or Ping-pong (back and forth)"},
    {"sampler", "trigger", "Trigger: a note plays the sample to its end; Gate: the note's release ends it"},
    {"sampler", "beatsLoop", "Beats: what a slice does past its natural end: Off (silence), Forward (loops it) or Back-Forward"},
    {"sampler", "granMode", "Classic: pitch-synchronous grains; Loop: grains loop the position; Cloud: grains scattered at Density"},
    {"sampler", "grains", "How many grains each voice can play at once"},
    {"sampler", "harmonic", "Each new grain takes the next harmonic ratio (the n/d chips) instead of the note's pitch"},
    {"sampler", "transpose", "Transposes the sample in semitones of 100 cents (not steps of the track's tuning)"},
    {"sampler", "detune", "Fine-tunes the sample in cents"},
    {"sampler", "gain", "The sample's level in dB"},
    {"sampler", "sampleBpm", "The sample's own tempo: Re-Pitch and the stretch modes play it at the song's tempo relative to this"},
    {"sampler", "fadeIn", "One-Shot / Slice: a fade at the start of the sample"},
    {"sampler", "fadeOut", "One-Shot / Slice: a fade before the end of the sample"},
    {"sampler", "loopFade", "An equal-power crossfade across the loop point, hiding the click"},
    {"sampler", "grain", "Tones / Texture: the length of each grain"},
    {"sampler", "flux", "Texture: random jitter of each grain's position"},
    {"sampler", "envelope", "Beats: holds each slice for this share of the gap to the next transient, then fades it"},
    {"sampler", "formants", "Complex Pro: how far the formants are kept where they were when the pitch moves"},
    {"sampler", "formantOrder", "Complex Pro: the detail of the spectral envelope it keeps (higher: finer)"},
    {"sampler", "grainPosition", "Where in the sample (start … end) the grains are taken from"},
    {"sampler", "scan", "How fast the grain position moves through the sample (1: the sample's own speed, negative: backwards)"},
    {"sampler", "grainSize", "The length of each grain"},
    {"sampler", "density", "Grains started per second (Loop / Cloud)"},
    {"sampler", "sprayTime", "Random offset of each grain's position"},
    {"sampler", "sprayPitch", "Random detune of each grain, up to this many 100-cent semitones either way"},
    {"sampler", "sprayPan", "Random pan of each grain"},
    {"sampler", "freeze", "Holds the grain position where it is while grains keep playing"},
    {"sampler", "Filter", "Switches on the filter after the sample (off, it costs nothing)"},
    {"sampler", "LFO", "Switches on the LFO that sweeps the filter's frequency"},
    {"sampler", "Pitch Envelope", "Switches on the pitch envelope, which bends each note's pitch by Pitch Amount"},
    // ---- Utility ----
    {"utility", "Channel Mode", "Which channels pass: Stereo, Left (both sides play L), Right (both play R) or Swap (L and R exchanged)"},
    {"utility", "Phase L", "Inverts the polarity of the left channel"},
    {"utility", "Phase R", "Inverts the polarity of the right channel"},
    {"utility", "Mono", "Sums the channels to mono"},
    {"utility", "Mid/Side Mode", "Swaps the Width knob for Mid/Side, which balances the mid against the side"},
    {"utility", "Width", "Scales the stereo side signal: 0 mono, 100 % as it is, above 100 % wider"},
    {"utility", "Mid/Side", "Balances mid against side: −1 mid only (mono), 0 both, +1 side only"},
    {"utility", "Balance", "Turns one channel down: negative toward the left, positive toward the right"},
    {"utility", "Gain", "The output level in dB; at the bottom of the range it is silent"},
    {"utility", "Mute", "Silences the output"},
    // ---- Saturator ----
    {"saturator", "Type", "The saturation curve: Analog Clip, Soft Sine, Bass Shaper, Medium, Hard, Sinoid Fold or Digital Clip"},
    {"saturator", "Drive", "Gain into the curve: more drive, more distortion"},
    {"saturator", "Output", "Gain after the curve"},
    {"saturator", "Soft Clip", "A soft clipper after the output, keeping peaks under full scale"},
    // ---- LFO ----
    {"lfo", "Shape", "The wave: Sine, Triangle, Saw Up, Saw Down, Square, Random (a value held per cycle) or Wander (gliding random)"},
    {"lfo", "Sync", "Hz: a free rate; ♪: locked to the song in note values"},
    {"lfo", "Range", "LFO: slow modulation rates; Audio: audible rates, so the LFO works as an oscillator"},
    {"lfo", "Rate", "Cycles per second"},
    {"lfo", "Audio Rate", "Cycles per second at the Audio range"},
    {"lfo", "Sync Rate", "The length of one cycle as a note value of the song"},
    {"lfo", "Depth", "How far the output swings (the shape is scaled by it)"},
    {"lfo", "Offset", "Shifts the whole output up or down"},
    {"lfo", "Phase", "Where in the cycle the wave starts (a whole cycle is 1)"},
    {"lfo", "Jitter", "Adds a gliding random wobble to the output"},
    {"lfo", "Smooth", "Smooths the output's corners and jumps (a lag over part of a cycle)"},
    {"lfo", "Hold", "Freezes the LFO where it is"},
    {"lfo", "Retrigger", "Restarts the cycle: Off, on each Note (or a gate cabled into Trig) or each Bar"},
    {"lfo", "Stereo Phase", "The right channel's phase offset from the left's (0.5: opposite); random shapes: 0 the same in both, from 0.5 on each its own"},
    {"lfo", "Spin", "Runs the right channel at a faster rate than the left (by this share); 0: off, Stereo Phase applies"},
    // ---- Auto Pan / Auto Filter / Chorus / Phaser / EQ Three ----
    {"auto_pan", "Mode", "Panning: the LFO moves the sound between left and right; Tremolo: it moves the volume of both"},
    {"auto_pan", "Amount", "How deep the LFO pans or tremolos"},
    {"auto_pan", "Invert", "Flips the LFO's sign: the movement runs the other way"},
    {"auto_filter", "Drive", "Pushes the input into a soft clip before the filter (0: off)"},
    {"auto_filter", "LFO Amount", "How far the LFO sweeps the filter's frequency (0: off)"},
    {"auto_filter", "Env Amount", "How far the input's envelope sweeps the filter's frequency, up or down (0: off)"},
    {"chorus", "Mode", "Classic: one modulated delay; Ensemble: three voices at spread phases; Vibrato: only the modulated pitch"},
    {"chorus", "Amount", "How far the LFO moves the delay time: the depth of the chorus"},
    {"chorus", "Delay", "The delay time the LFO moves around"},
    {"chorus", "Feedback", "Feeds the delayed signal back into the delay (0: off)"},
    {"chorus", "Invert", "Inverts the feedback's polarity"},
    {"chorus", "Width", "The stereo width of the wet signal"},
    {"chorus", "High-pass", "Cuts the lows from the wet signal below this frequency"},
    {"chorus", "Warmth", "Soft distortion and a low pass on the wet signal (0: off)"},
    {"phaser", "Mode", "Phaser: swept notches; Flanger: a swept short delay with feedback; Doubler: a short swept delay without feedback"},
    {"phaser", "Notches", "How many notches the phaser sweeps"},
    {"phaser", "Center", "The frequency the phaser's notches sweep around"},
    {"phaser", "Spread", "The notches' width (low: wide notches, high: narrow)"},
    {"phaser", "Time", "Flanger / Doubler: the delay time the sweep moves around"},
    {"phaser", "Feedback", "Feeds the output back through the effect for a stronger, ringing sweep (0: off)"},
    {"phaser", "Invert", "Inverts the feedback's polarity"},
    {"phaser", "LFO Amount", "How far the LFO sweeps the effect"},
    {"phaser", "Env Amount", "How far the input's envelope sweeps the effect, up or down"},
    {"phaser", "Safe Bass", "Keeps the lows below this frequency out of the effect"},
    {"phaser", "Warmth", "Soft distortion and a low pass on the wet signal (0: off)"},
    {"eq_three", "Low", "The gain of the band below FreqLow"},
    {"eq_three", "Mid", "The gain of the band between FreqLow and FreqHigh"},
    {"eq_three", "High", "The gain of the band above FreqHigh"},
    {"eq_three", "Kill Low", "Silences the low band"},
    {"eq_three", "Kill Mid", "Silences the mid band"},
    {"eq_three", "Kill High", "Silences the high band"},
    {"eq_three", "FreqLow", "The crossover between the low and the mid band"},
    {"eq_three", "FreqHigh", "The crossover between the mid and the high band"},
    {"eq_three", "Slope", "How steeply the bands cross over, in dB per octave"},
    // ---- EQ band / EQ ----
    {"eq_band", "Type", "The filter's shape: bell, low / high cut, low / high shelf, band pass, notch or all pass"},
    {"eq_band", "Frequency", "The band's centre or cutoff frequency"},
    {"eq_band", "Q", "The band's width (high Q: narrow) or a cut's resonance"},
    {"eq_band", "Gain", "Boosts or cuts a bell or shelf band"},
    {"eq_band", "Stages", "Filters in series: each stage makes a cut steeper (bell and notch use one)"},
    {"eq", "Mode", "Stereo: one chain for both channels; L/R or M/S: a second chain for the right or the side"},
    {"eq", "Output", "Gain after the EQ"},
    {"eq", "Edit Chain", "Which chain the band strip shows: the left / mid one or the right / side one"},
    {"eq", "oversample", "Runs the EQ at 2, 4 or 8 times the sample rate (truer curves near the top, more CPU, a little latency)"},
    {"eq_band", "oversample", "Runs the band at 2, 4 or 8 times the sample rate (truer curve near the top, more CPU, a little latency)"},
    // ---- Dynamics ----
    {"compressor", "Threshold", "The level above which the gain is reduced (below which, in Expand)"},
    {"compressor", "Ratio", "How strongly: at 4, a signal 4 dB over the threshold comes out 1 dB over"},
    {"compressor", "Attack", "How fast the reduction sets in"},
    {"compressor", "Release", "How fast the reduction lets go"},
    {"compressor", "Auto", "Auto release: short peaks recover fast, long compression lets go slowly"},
    {"compressor", "Knee", "Softens the turn at the threshold over this many dB"},
    {"compressor", "Makeup", "Gain after the compression, to bring the level back up"},
    {"compressor", "Detector", "Peak: follows each sample's peak; RMS: follows the average power over 5 ms"},
    {"compressor", "Law", "Compress: reduces above the threshold; Expand: reduces below it (downward expansion)"},
    {"compressor", "Envelope", "Log: the attack and release run in dB (smooth on loud peaks); Lin: on the level itself"},
    {"compressor", "Lookahead", "Delays the audio so the reduction starts before a peak (adds that latency)"},
    {"compressor", "Sidechain", "On when a sidechain source is picked: the detector listens to that cable"},
    {"compressor", "Mix", "How much the detector hears the sidechain rather than the input (100 %: only the sidechain)"},
    {"compressor", "EQ On", "Filters the sidechain through its EQ band before the detector"},
    {"compressor", "Listen", "Outputs what the detector hears instead of the compressed audio"},
    {"limiter", "Gain", "Gain into the limiter"},
    {"limiter", "Ceiling", "The level no output sample passes"},
    {"limiter", "Release", "How fast the reduction lets go"},
    {"limiter", "Auto", "Auto release: fast after a transient, slow under sustained limiting"},
    {"limiter", "Lookahead", "How far ahead it looks for peaks (the latency it adds); longer is smoother"},
    {"limiter", "Link", "Stereo: one gain for both channels; L-R: each channel limited on its own"},
    {"limiter", "True Peak", "Also catches the peaks between samples (what a converter would play)"},
    {"envelope_follower", "Gain", "Gain into the follower"},
    {"envelope_follower", "Attack", "How fast Env rises with the level"},
    {"envelope_follower", "Release", "How fast Env falls when the level drops"},
    {"envelope_follower", "Detector", "Peak: follows each sample's peak; RMS: the average power over 5 ms"},
    {"envelope_follower", "Scale", "Lin: Env is the level itself; dB: −60 … 0 dB spread over 0 … 1"},
    {"envelope_follower", "Lookahead", "Delays the audio that meets Env, so a duck starts before the hit (adds that latency)"},
    {"envelope_follower", "Sidechain", "On when a sidechain source is picked: the follower listens to that cable"},
    {"envelope_follower", "Mix", "How much the follower hears the sidechain rather than the input (100 %: only the sidechain)"},
    {"envelope_follower", "EQ On", "Filters the sidechain through its EQ band before the follower"},
    {"transient_detector", "Threshold", "How strong a transient must be to fire a bang"},
    {"transient_detector", "Retrigger", "The shortest time between two bangs"},
    {"transient_detector", "Focus", "The frequency the detector listens around"},
    {"transient_detector", "Lookahead", "Delays the audio that meets the outputs, so the bang lands on the hit (adds that latency)"},
    {"transient_detector", "Sidechain", "On when a sidechain source is picked: it listens to that cable"},
    {"transient_detector", "Mix", "How much it hears the sidechain rather than the input (100 %: only the sidechain)"},
    {"transient_detector", "EQ On", "Filters the sidechain through its EQ band before the detector"},
    // (the Sidechain section's own group, shared by the Compressor, the Envelope Follower and the Transient Detector)
    {"Sidechain", "Gain", "The sidechain signal's level into the detector"},
    // ---- Lanes / Matrix / Reverb / Convolution / Imager / Multiband ----
    {"matrix", "Mix", "How much the lanes mix into each other: 0 keeps them apart, 1 is the full (Hadamard) mix; energy is always kept"},
    {"matrix", "Smear", "The longest of the short per-lane delays between the mix stages (diffusion)"},
    {"matrix", "Guard", "A soft clip that is exactly linear up to ±1, keeping a feedback loop from running away"},
    {"reverb", "Size", "The room's size: the delay lengths of the reverb's lanes"},
    {"reverb", "Decay", "The time the tail takes to fall 60 dB"},
    {"reverb", "Damp", "How much faster the highs die away than the lows"},
    {"reverb", "Mod", "How deep the delay times wobble: a little smooths metallic ringing, a lot detunes the tail"},
    {"reverb", "Mod Rate", "How fast the delay times wobble"},
    {"reverb", "Mod Spread", "How far apart the lanes wobble: at 0 % all together (a vibrato), at 100 % each on its own"},
    {"reverb", "Damp Freq", "The frequency above which Damp works"},
    {"reverb", "Low Cut", "Cuts the lows going into the reverb below this frequency"},
    {"reverb", "High Cut", "Cuts the highs going into the reverb above this frequency"},
    {"reverb", "Predelay", "A delay before the reverb starts"},
    {"reverb", "Mix", "The mix of the dry and the reverberated signal"},
    {"convolution", "Mix", "The mix of the dry and the reverberated signal (equal power)"},
    {"convolution", "Predelay", "A delay before the reverb starts"},
    {"convolution", "Low Cut", "Cuts the reverb's lows below this frequency"},
    {"convolution", "High Cut", "Cuts the reverb's highs above this frequency"},
    {"convolution", "Width", "The reverb's stereo width: 0 mono, 100 % as recorded, above 100 % wider"},
    {"convolution", "Gain", "The reverb's level"},
    {"convolution", "start", "Skips the impulse response's beginning (its direct sound or early reflections)"},
    {"convolution", "length", "How much of the impulse response is kept from Start (Full: all of it)"},
    {"convolution", "stretch", "Plays the impulse response this many times as long: a bigger or smaller space"},
    {"convolution", "decay", "An extra fade that makes the tail fall 60 dB in this time (Off: the recording's own decay)"},
    {"convolution", "reverse", "Plays the impulse response backwards (a swelling reverse reverb)"},
    {"stereo_imager", "Swap", "Exchanges left and right"},
    {"stereo_imager", "mode", "The pan curve's EQ: Lin keeps the phase (adds latency), Min adds no latency"},
    {"stereo_imager", "boost", "On: each band is moved at constant power (one side cut, the other boosted); off: cut only"},
    {"stereo_imager", "Scale", "Scales the drawn pan curve: 100 % as drawn, 0 flat, negative mirrors it"},
    {"stereo_imager", "Wide", "Spreads the mid with a decorrelated copy that cancels in mono (negative narrows)"},
    {"stereo_imager", "Pan", "Balances the result between left and right"},
    {"stereo_imager", "Mono Low", "Everything below this frequency is mono (at 20 Hz: nothing is); a Mix below 100 % lets the dry side back in and colours the sound a little around it"},
    {"stereo_imager", "Mono High", "Everything above this frequency is mono (at 20 kHz: nothing is); a Mix below 100 % lets the dry side back in and colours the sound a little around it"},
    {"multiband_split", "Slope", "How steeply the bands cross over, in dB per octave"},
    {"multiband_split", "Gain", "Raises or lowers this band's level"},
    {"multiband_split", "Mute", "Silences the band"},
    {"multiband_split", "Solo", "Plays only the soloed bands"},
    // MC.1: a band's controls sit in its group "Dynamics" (its Gain, Mute and Solo beside it).
    {"multiband_compressor", "Slope", "How steeply the bands cross over, in dB per octave"},
    {"multiband_compressor", "Amount", "Scales what every band's dynamics do: 0 only splits and sums"},
    {"multiband_compressor", "Time", "Scales every band's Attack and Release"},
    {"multiband_compressor", "Knee", "How gradually both stages set in round their thresholds (0: at once)"},
    {"multiband_compressor", "Detector", "What the bands hear: Peak, the highest sample, or RMS, the average level"},
    {"multiband_compressor", "Output", "The level of all bands together"},
    {"multiband_compressor", "Gain", "Raises or lowers this band after its dynamics"},
    {"multiband_compressor", "Mute", "Silences the band"},
    {"multiband_compressor", "Solo", "Plays only the soloed bands"},
    {"Dynamics", "Active", "Off: the band's dynamics and its Input are out of the way and cost nothing; its Gain stays"},
    {"Dynamics", "Input", "The band's level before the thresholds"},
    {"Dynamics", "Above Threshold", "Over this level the upper stage works"},
    {"Dynamics", "Above Ratio", "dB of gain per dB over the threshold: negative turns loud parts down (-0.5 is 2:1, -1 a limiter), positive turns them up"},
    {"Dynamics", "Below Threshold", "Under this level the lower stage works"},
    {"Dynamics", "Below Ratio", "dB of gain per dB under the threshold: positive lifts quiet parts (0.5 is 1:2, 1 lifts them all the way), negative closes them like a gate"},
    {"Dynamics", "Attack", "How fast the gain follows when the band gets louder"},
    {"Dynamics", "Release", "How fast the gain follows when the band gets quieter"},
    // ---- Operator / Wavetable Synth / Drum Sampler ----
    {"operator", "Coarse A", "Operator A's frequency as a multiple of the note's"},
    {"operator", "Coarse B", "Operator B's frequency as a multiple of the note's"},
    {"operator", "Coarse C", "Operator C's frequency as a multiple of the note's"},
    {"operator", "Coarse D", "Operator D's frequency as a multiple of the note's"},
    {"operator", "Pitch", "Fine-tunes the operator in cents"},
    {"operator", "amount", "Scales the operator's envelope; A's is the output level"},
    {"operator", "Level B", "How far operator B phase-modulates operator A (0: off)"},
    {"operator", "Level C", "How far operator C phase-modulates operator B (0: off)"},
    {"operator", "Level D", "How far operator D phase-modulates operator C (0: off)"},
    {"wavetable_synth", "Pitch", "Transposes the oscillator in cents (1200 = an octave)"},
    {"wavetable_synth", "Depth", "How far this tab's LFO moves its target: LFO 1 the wavetable position, LFO 2 the pitch in cents"},
    {"drum_sampler", "Volume", "Sets this pad's level"},
    {"drum_sampler", "Pan", "Pans this pad between left and right"},
    {"drum_machine", "Volume", "Sets this pad's level"},
    {"drum_machine", "Pan", "Pans this pad between left and right"},
    {"sampler", "Pitch Amount", "How far the pitch envelope bends the pitch at its peak, in cents"},
    {"drum_sampler", "choke", "The pad's choke group: a note on any pad of the group cuts the others (0: none)"},
    {"drum_machine", "choke", "The pad's choke group: a note on any pad of the group cuts the others (0: none)"},
};


// SW.U3: the modules' ports (portHelp): "In" / "Out" for every module's main input and output (the project patch's
// pins on its block), else a jack's key (jackKey: "Low", "Amount", "B" ...; a trailing '*' matches a prefix). Shared
// texts for the families whose ports mean the same.
constexpr std::string_view kMeterIn = "The signal it shows (measured, not changed)";
constexpr std::string_view kMeterOut = "Its input, unchanged: a meter can sit anywhere in a chain";
constexpr std::string_view kFxIn = "The audio it processes";
constexpr std::string_view kNotesIn = "The track's notes (or a note cable): each note plays a voice";
constexpr std::string_view kInstrumentOut = "The instrument's audio, every voice summed";
constexpr std::string_view kLaneIn = "A lane cable: every lane is processed";

constexpr Help kPorts[] = {
    {"phase_acc", "In", "A frequency in Hz added to Frequency (a note's pitch from a notes cable)"},
    {"phase_acc", "Out", "The phase: a ramp from 0 to Amplitude once per cycle, to read a Wavetable with"},
    {"vca", "In", "The signal multiplied by Value (with DC on and nothing cabled: a constant 1)"},
    {"vca", "Out", "The input times the gain"},
    {"wavetable", "In", "The phase to read the wave at (0 to 1 is one cycle): a Phase Accumulator's output"},
    {"wavetable", "Out", "The wave at that phase"},
    {"envelope", "In", "The signal the envelope multiplies, as a VCA (unwired: a constant 1); the note's gate drives the envelope"},
    {"envelope", "Out", "In times the envelope (unwired: the envelope itself, 0 to 1, to cable onto any control)"},
    {"oscilloscope", "In", kMeterIn},          {"oscilloscope", "Out", kMeterOut},
    {"spectrum", "In", kMeterIn},              {"spectrum", "Out", kMeterOut},
    {"spectrogram", "In", kMeterIn},           {"spectrogram", "Out", kMeterOut},
    {"level_meter", "In", kMeterIn},           {"level_meter", "Out", kMeterOut},
    {"lufs_meter", "In", kMeterIn},            {"lufs_meter", "Out", kMeterOut},
    {"loudness_history", "In", kMeterIn},      {"loudness_history", "Out", kMeterOut},
    {"stereo_field", "In", kMeterIn},          {"stereo_field", "Out", kMeterOut},
    {"stereo_image", "In", kMeterIn},          {"stereo_image", "Out", kMeterOut},
    {"phase_scope", "In", kMeterIn},           {"phase_scope", "Out", kMeterOut},
    {"band_levels", "In", kMeterIn},           {"band_levels", "Out", kMeterOut},
    {"waveform", "In", kMeterIn},              {"waveform", "Out", kMeterOut},
    {"waterfall", "In", kMeterIn},             {"waterfall", "Out", kMeterOut},
    {"stereo_spectrogram", "In", kMeterIn},    {"stereo_spectrogram", "Out", kMeterOut},
    {"tuner", "In", "The signal whose pitch it names (passed on unchanged)"},
    {"tuner", "Out", kMeterOut},
    {"wavetable_synth", "In", kNotesIn},       {"wavetable_synth", "Out", kInstrumentOut},
    {"operator", "In", kNotesIn},              {"operator", "Out", kInstrumentOut},
    {"sampler", "In", kNotesIn},               {"sampler", "Out", kInstrumentOut},
    {"drum_sampler", "In", "The notes: each key from C1 up plays its pad"},
    {"drum_sampler", "Out", "Every pad's audio, summed"},
    {"drum_machine", "In", "The notes: a held note runs the sequencer"},
    {"drum_machine", "Out", "The kit's audio"},
    {"utility", "In", kFxIn},                  {"utility", "Out", "The input after the channel matrix, gain and mute"},
    {"saturator", "In", kFxIn},                {"saturator", "Out", "The driven, shaped signal mixed with the dry one"},
    {"eq_band", "In", kFxIn},                  {"eq_band", "Out", "The filtered signal"},
    {"eq", "In", kFxIn},                       {"eq", "Out", "The equalised signal"},
    {"eq_three", "In", kFxIn},                 {"eq_three", "Out", "The equalised signal"},
    {"delay_tap", "In", "The signal to delay (feed the output back here through a VCA for echoes)"},
    {"delay_tap", "Out", "The input, delayed by Time: nothing else"},
    {"compressor", "In", kFxIn},               {"compressor", "Out", "The compressed signal (with makeup and dry/wet)"},
    {"limiter", "In", kFxIn},                  {"limiter", "Out", "The limited signal: no sample above the ceiling"},
    {"reverb", "In", kFxIn},                   {"reverb", "Out", "The dry signal and the reverb's tail, mixed"},
    {"convolution", "In", kFxIn},              {"convolution", "Out", "The dry signal and the convolved one, mixed"},
    {"stereo_imager", "In", kFxIn},            {"stereo_imager", "Out", "The signal with its new stereo image"},
    {"auto_pan", "In", kFxIn},                 {"auto_pan", "Out", "The panned (or tremolo) signal"},
    {"auto_filter", "In", kFxIn},              {"auto_filter", "Out", "The swept filter's output mixed with the dry signal"},
    {"chorus", "In", kFxIn},                   {"chorus", "Out", "The chorused signal mixed with the dry one"},
    {"phaser", "In", kFxIn},                   {"phaser", "Out", "The phased (or flanged) signal mixed with the dry one"},
    {"lfo", "In", "The LFO's main input (the wave does not depend on it)"},
    {"lfo", "Out", "The LFO's wave: cable it (or drag from its jack) onto any control"},
    {"noise", "In", "A clock: while cabled, each rising edge here draws a new value, overriding Clock"},
    {"noise", "Out", "The noise, or the random value of each step"},
    {"envelope_follower", "In", "The audio it follows (unless the sidechain is on), passed on (delayed by Lookahead)"},
    {"envelope_follower", "Out", "Env: the followed level, 0 to 1, a modulation source for any control"},
    {"transient_detector", "In", "The audio it listens to (unless the sidechain is on), passed on (delayed by Lookahead)"},
    {"transient_detector", "Out", "Bang: a one-sample 1 at each transient"},
    {"transient_detector", "Detector", "Amount: how strongly the signal is attacking, 0 to 1, a modulation source"},
    {"lfo", "Trigger", "The note gate that restarts the wave (with Retrigger on Note)"},
    {"multiband_split", "*", "This band's audio, a stereo output of its own: cable it into any chain"},
    {"unpack", "*", "One lane of the cable, as a mono signal"},
    {"lane_pack", "*", "The signal that becomes this lane of the cable"},
    {"math", "In", "The chain input: the equation's first letter"},
    {"math", "Out", "The equation's result"},
    {"multiband_compressor", "*", "This band's audio after its dynamics and gain, a stereo output of its own"},
    {"multiband_compressor", "In", "The audio to compress"},
    {"multiband_compressor", "Out", "The bands summed back, each at the level its dynamics give it"},
    {"multiband_split", "In", "The audio to split into bands"},
    {"multiband_split", "Out", "The bands summed back (the input with its band gains and mutes)"},
    {"lanes", "In", "The stereo (or mono) signal to fan out to the lanes"},
    {"lanes", "Out", "The lane cable: N lanes, left on the even ones, right on the odd ones"},
    {"merge", "In", kLaneIn},
    {"merge", "Out", "Stereo: the even lanes to the left, the odd ones to the right"},
    {"unpack", "In", "The lane cable to split into its lanes"},
    {"unpack", "Out", "The lane cable, passed on"},
    {"lane_pack", "In", "The first lane's input"},
    {"lane_pack", "Out", "The lane cable made of the inputs"},
    {"spread", "In", "Not used: Spread is a source"},
    {"spread", "Out", "A lane cable with a value per lane, between Min and Max"},
    {"matrix", "In", kLaneIn},
    {"matrix", "Out", "The lanes mixed into each other (their energy kept)"},
};

}  // namespace

std::string_view controlHelp(std::string_view module, std::string_view control) noexcept {
  // A Math module's letters (A … Z): each one's typed value.
  if (module == "math" && control.size() == 1 && control[0] >= 'A' && control[0] <= 'Z')
    return "This letter's value in the equation while no cable reaches its jack (a cable replaces it; Depth cables add to it)";
  const auto it = std::find_if(std::begin(kHelp), std::end(kHelp), [&](const Help& h) { return h.module == module && h.control == control; });
  return it != std::end(kHelp) ? it->text : std::string_view{};
}

std::string_view portHelp(std::string_view module, std::string_view port) noexcept {
  for (const Help& h : kPorts)
    if (h.module == module && h.control == port) return h.text;
  for (const Help& h : kPorts)  // ("Lane *")
    if (h.module == module && h.control.ends_with('*') && port.starts_with(h.control.substr(0, h.control.size() - 1))) return h.text;
  return {};
}

std::string jackKey(const Project& p, const Device& g, const Binding& b) {
  const bool input = b.kind == BindingKind::Input;
  // (a group's main ports: its input "" and its output "y", the project patch's x / y pins)
  if (b.device == g.id) return b.name.empty() || (!input && b.name == "y") ? std::string(input ? "In" : "Out") : b.name;
  const Device* d = findDevice(p, b.device).device;
  return d != nullptr && !d->name.empty() ? d->name : b.name;
}

std::string_view jackHelp(const Project& p, const Device& g, const Binding& b) {
  const std::string key = jackKey(p, g, b);
  if (const std::string_view h = portHelp(g.module, key); !h.empty()) return h;
  // BR21.G: every dynamics' sidechain input (modules.cpp sidechainPanel's jack, and its hosts' copies) says the same.
  if (key == "Sidechain" && b.kind == BindingKind::Input)
    return "The sidechain input: what the detector hears instead of In while Sidechain is on. Drag a cable here from an "
           "earlier block of this chain or from another track (that switches Sidechain on), or pick it under Source";
  const Device* d = findDevice(p, b.device).device;
  const Device* holder = d != nullptr && d->group.valid() ? findDevice(p, d->group).device : nullptr;
  return holder != nullptr && holder != &g ? portHelp(holder->module, key) : std::string_view{};
}

}  // namespace pq::doc
