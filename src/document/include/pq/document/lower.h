#pragma once

// Project → graph lowering (T3.17; IR lowering with stable ids T3.17-fix2): a document snapshot as the per-track
// ProjectGraph (pq/graph/project.h) the engine compiles, plus the param map. `document` depends on `graph` for this
// (ARCHITECTURE §1); the note sequences and automation lanes are lowered by the app (they are engine plain-data
// types, and `document` never includes `engine`; pq/app/project_link.h).
//
// ---- How a track becomes a patch (T3.17-fix2, M3 review H2) ---------------------------------------------------------
// Every track's patch is built as graph::Patch IR directly (no generated text): each node gets a NodeId derived from
// the document — a fixed id for the role's own nodes (the mixer stage, the instrument call, the ports), and for nodes
// that exist per document entity (a tuning node per tuning, a send input per sending track) an id computed from that
// entity's document id (nodeIdFor). State keys are hashes of NodeId call paths (TypedPatch::stateKey), so a node's
// state follows its document entity: adding, removing or reordering other entities never moves it. A lowering that
// produces the same IR for a track (equal structure and ids: patchHash + operator==) shares the previous patch, so
// the link knows exactly which tracks changed. The printed form (patchText) is only a debug dump.
// Device chains (T4.1, QUESTIONS Q129): a device instance is a subcircuit call named `d<device id>` whose NodeId
// is nodeIdFor(NodeRole::Device, device id, 0); its ports are that callee's ports (T4.7's modulation wires feed their
// param pins: "Modulation wires" below), so editing a chain keeps the state of every device it does not touch. The chain is
// wired left → right: the signal so far → the device's first `in` (through `pack(x, x)`, k = 1, when a mono signal
// meets a stereo input), its first `out` → the next device. Its params are left unconnected, so each is a runtime
// param `d<id>__<name>` of the track patch, linked to the project param `dev<id>:<name>`: a param edit is a param
// write. Its settings (`real const` inputs the user set) are literal constants at the call (stateless; ids from a
// per-track pool below kEntityNodeBase): a change recompiles that track's unit. Deactivated devices are left out; a
// device whose patch is not in the library (or not of its kind) is bypassed and listed in missingDevices.
// Polyphony (T4.12-fix1): an instrument's setting named `voices` (Operator's) is its track's polyphony,
// ProjectTrack::maxVoices = round(voices) clamped to [1, kMaxPolyphony] (the user's value, else the patch's default);
// an instrument without one gets the link's default (LinkConfig::maxVoices). A change of it is a structural edit of
// that track whose unit restarts with a VoiceEngine of the new size (engine::ProjectCompiler::update / rebuild).
//
// ---- Racks (GU.9; model.h "Racks") --------------------------------------------------------------------------------
// A rack is a group of parallel chain groups wired by ordinary wires: it lowers as every group does (no path of its own).
//
// ---- Meta modules (TMM.3; model.h "Meta modules", pq/meta/type.h, pq/document/meta.h) --------------------------------
// A chain meta device (Device::patch "meta:<type>") calls its own expansion, `meta_<type>__d<id>__<key>`, its form from
// what reaches its chain input (TMM.10-fix1, pq/document/meta.h chainStages; never from its type or kind: ChainNotes at
// the note source — the input reads the note's signal of its meaning, per-voice out, done —, ChainVoice after a voiced
// stage, ChainAudio after audio or unplugged), built from its own settings (Device::settings), its type's chain input
// and the static-ness of its params (an automation lane, a modulation wire or a macro
// mapping on one makes it modulated); its params are the device's own (d<id>__<name>, dev<id>:<name>), so automation,
// macros and wires work as for any device. Names carry hashes of everything they depend on, so an unchanged state lowers to the same IR (the track patch is
// shared, its unit not recompiled); data never enters an expansion (MetaData edits never lower). An unnamed meta call
// plays the prelude's default state (pq/meta/registry.h). Resource slots (frame tables, voice taps) come from
// LowerOptions::metaSlotOf and are listed with the instance's data in LoweredProject::metaResources.
// VOICE CONTEXTS (IG.1-2; SPEC §15 2026-11-04 "instrument groups", 2026-11-06 "single-signal cables"; docs/plans/IG.md;
// pq/document/instrument_groups.h). What runs per note is decided by structure alone: a block inside an INSTRUMENT
// GROUP (a group whose main input is fed notes: it heads a MIDI track's path, or a notes cable enters it; behind a
// switched-off instrument only what is one itself: instrument_groups.h) runs per note
// of that group's notes source (GU.f7: the lone stock instruments that were contexts of their own are gone). Everything
// else is single-signal. (The TMM.10 voice runs — meta modules continuing the notes along a
// path, the ChainNotes / ChainVoice forms on a track, "a stock device ends the voices" — are gone: a meta module on a
// path is ChainAudio, global; heading a MIDI track's path it reads the NEWEST note, voice_last of the signal of its chain
// input's meaning. Rack chains keep their forms.)
//   lowering  a context is lowered in its SOURCE's track patch (its voices are that source's VoiceEngine's). When that
//             is another track than its own, its block and members are HOSTED in the source's patch; on its own track a
//             REMOTE placeholder stands on the path, its output imported (`export v<device>` → `in v<device>`, an Audio
//             wire); every cable between it and its own track crosses as any cross-track wire (export / in m<wire>).
//             One notes source per context: a notes cable from another MIDI track (lowest wire id) wins over the
//             block's own track; any other notes into it are Inactive. (TX.cross-track's guests — g<e>_<o>,
//             gp<X>_<pin>, phantoms, the 8-pin limit, the TwoInstruments refusal — are gone.)
//   group     its call is GroupNotes: In gives the note's Hz / phase by the meaning of the input it reaches, Out is
//             per voice.
//             Members run per note unless what they carry out is ONE SIGNAL — every input from inside the group that
//             decides is SINGLE-SIGNAL (a cable marked single, Wire::single, reduced by its reducer, or one from a member
//             that runs once; a control — a value block, arithmetic on them — decides nothing), or (SI.4) the member's
//             callee makes one signal of whatever reaches it (an atom with a declared global output: convolve, widen,
//             crossover, a reducer — the Stereo Imager's EQ, the Convolution Reverb's convolver) — then once (LDev::voice
//             false, a fixpoint over the cables and the callees' declarations: lower.cpp Carry, Callees::perNote; a
//             meta module is read from its type's default expansion). A nested group whose Out is fed one signal gives
//             one signal at its main output while it runs per note (Callees::singleOut). A voice's signal summed into a
//             member that runs once (or into Out through a single-signal cable) is faded by the group's release ramp
//             first, so it ends declicked with the voice. A per-note member's single-signal
//             inputs (and every signal from outside) are BROADCAST: the value marked shared, so a free-running source
//             behind it keeps one instance. A cable from a per-voice source to anything not per note of the same
//             context (outside, or single-signal) reduces by its reducer (sum, max = voice_highest, newest =
//             voice_last). The group's `y` (what its main output gives) = voice_sum of Out's per-note terms (× the
//             release ramp) + Out's single-signal terms added once (LWire::outGlobal).
//   end       a group's voices end when every ender is done: the device whose output alone reaches Out's per-note
//             terms (through pass-throughs: TX.scope-sound) when it is a voiceEnd meta type (the Envelope). Without
//             an ender reaching Out the voices get the 5 ms linear release after note-off (kMetaReleaseSeconds: env =
//             hold ? 1 : max(z1(env) − 1/(0.005·sr), 0), done = !hold && env ≤ 0) and that ends them; hold = gate,
//             or (BR.C) with enders BEHIND Out — voiceEnd members a per-note signal reaches Out from through other
//             blocks (an EQ, a fold after the Envelope; SI.4: through members that run once too, e.g. a Stereo
//             Imager or a chain's Utility after the instrument), followed back along the members' signal inputs, not
//             params, not past an ender — hold = gate || !(all of them done): their release is the note's, the ramp
//             only declicks what still sounds once they are done. The track's `done` is the AND of every context
//             lowered in its patch.
//   voices    a track plays voices when its notes are played or read anywhere (a context's source, a note output wire,
//             a notes cable into a meta module, a meta module heading its path); a unit whose patch then schedules no
//             voice stage runs as a plain unit (project_compile). Its polyphony is the largest of its groups' `voices`
//             settings (mono: 1); its stealing the first group's `steal` setting
//             (ProjectTrack::steal; model.h "Instrument groups").
//   loops     a delay-free loop entirely inside a context (per voice) or entirely outside plays (Delayed, z⁻¹); one
//             that crosses a voice sum — out of a group (or through a single-signal cable) and back into per-note
//             blocks — or that would put two instrument tracks into one unit is Refused (VoiceLoop: IG.3).
//
// ---- Plugins (VP.4; pq/document/plugin_devices.h, ARCHITECTURE "Plugin hosting") -----------------------------------
// A plugin device calls its own patch (pluginCalleePatch: x → plugin(slot, latency, x, sc, exposed params) → y), so it
// is wired, automated, mapped and modulated as every device is; its exposed params are its runtime params
// d<id>__p<pid> / dev<id>:p<pid>. It is global: on a main path a single-signal block; an instrument plugin heading a MIDI
// track's path makes that track an Instrument with an event slot whose unit runs no voices (its notes reach the plugin
// as the block's events: ProcessContext::events). Its latency is the `plugin` atom's const: the graph's PDC aligns it.
//
// ---- Audio In (RT.2; docs/plans/RT.md, pq/document/audio_in.h) ---------------------------------------------------------
// An audio track B's Audio In cable (Wire::recordInput; cablesOf keeps them apart from every other wire) lowers as an
// AUDIO ROUTE into B's monitor mix (Signal flow: Audio): B's patch reads `in m<wire>` (every channel) where Ext. In reads
// `trackInput`, and exports it again as `rec` — a bus ("<B>:rec", ProjectGraph::taps) the recorder captures
// (LoweredProject::audioInTaps; recorder.h "Capture"). The source:
//   a block's output     the source track's patch exports it as m<wire> (every channel, voices summed): a planned wire
//                        (planWires, LWire::toRecord; its state as any wire's)
//   a track's own signal the same from its source (`sourceX`: clips / input, sums, sends; Live's Pre FX)
//   a mixer out          the track's `post` export (after volume, pan, mute; not solo: Live's Post Mixer)
//   the master (Resampling)
//                        the master WITHOUT B: every group on B's output route and the master are lowered again as a
//                        SHADOW graph track (LoweredProject::ownTracks: the same patch and params, its own id), each
//                        reading what its original reads except B's route (the previous shadow's out instead), and B
//                        reads the master's shadow's `out`. B reaching no master reads the master's own `out`. (AQ.8: a
//                        shadow writes no displays, ProjectTrack::shadow: its original does.)
//                        BR22.Q: made only while B is armed or monitors In (resampleShadows): otherwise B's input reads
//                        0 and nothing is paid. Unless B monitors In, B itself reads nothing: a graph track of its own (the
//                        CAPTURE, after the shadows: `in m<wire>` → `export rec`) reads the master's shadow and is what
//                        the recorder captures, so arming changes no patch, no unit and no latency of what is heard.
//                        What holds sound outside the images is the shadow's own: a plugin's instance (LowerOptions::
//                        shadowPluginSlotOf) and a convolution's / stretcher's sample slot (metaSlotOf at
//                        shadowMetaPath). A route track without either shares its original's patch.
// Every such wire is graph::WireKind::Audio: a bus between units (no merge), latency-compensated like a send, so B's
// input arrives at its unit's arrival A_u — the song time the recorder places it at (no device latency). Nothing is
// lowered (no node, no bus, no shadow) without an Audio In cable; a cable whose source is not lowered is Inactive (B's
// input reads 0). Loops are the document's to refuse (audio_in.h "Loops"). BR22.M: a cable is mixed into B only under
// Monitor In (else B only exports `rec`, no gate): the switch to or from In is a compile (conditionalSendsKey).
//
// ---- Signal flow --------------------------------------------------------------------------------------------------
//   MIDI track    its instrument (the first device, normally BasicSynth, the M3 default instrument,
//                 stdlib/instruments/basic_synth.pqp; QUESTIONS Q15 A) → voice_sum → its audio effects = x (mono, or
//                 stereo after a stereo effect) → (without an active instrument: x = 0, no voices, no event slot)
//                   out  = gain(x, (pl·g, pr·g)),  g  = vg · gate · m         (pl, pr: the track's pan law, below)
//                   post = gain(x, (pl·s, pr·s)),  s  = vg · sendGate · m     (export: what post-fader sends read)
//                   pre  = gain(x, (pl·q, pr·q)),  q  = sendGate · m          (export: what pre-fader sends read)
//                   meter = gain(x, (pl·vg, pr·vg))                          (export, a tap: what its meter reads;
//                                                                              BR.K: a muted or solo-muted track meters)
//                 vg = volume ≤ −70 dB ? 0 : 10^(volume/20); m = mute < 0.5 (the activator, a param: its lane plays).
//                 Pan law (TX.pan-laws, Mixer::panMode, the same on every kind of track, model.h PanMode for the
//                 gains): Balance pl = min(1, 1 − pan), pr = min(1, 1 + pan); Constant Power θ = (pan + 1)·π/4,
//                 pl = sin(θ + π/2), pr = sin θ; Linear pl = (1 − pan)/2, pr = (1 + pan)/2 — all block-rate math on the
//                 pan param, folded into each stage's one smoothed gain. True Stereo: x first goes through
//                 x' = gain(x, (cos a, cos b)) + gain(swap(x), (sin b, sin a)), a = max(pan, 0)·π/2,
//                 b = max(−pan, 0)·π/2 (one smoothed 2×2 matrix per sample), and pl = pr = 1. The law is structural
//                 (SetTrackPanMode recompiles that track; the exports stay, so nothing else does).
//   Audio         (T5.3) x = clipPlayer(clip: <slot>) (LowerOptions::clipSlotOf; global stereo audio: the engine's player of
//                 that slot's audio sequence, audio_sequence.h; a mono sample is duplicated). T6.1: with an input
//                 (Mixer::audioIn) x = gain(clips, 1 − monitor) + gain(input, monitor), `monitor` a runtime param
//                 "<id>:monitor" (monitorGate; ParamRef TrackMonitor), both gains smoothed (click-free); RT.2: `input`
//                 is the track's AUDIO IN ("Audio In" below) — Ext. In: `trackInput(slot)`, the slot the engine binds
//                 the device channels to (the track's clip slot; LoweredProject::audioInputs; a mono input is
//                 duplicated); a cable: its source's signal. Without an Audio In no input, no gate: nothing is paid.
//                 Then → its audio effects →
//                 its pan law and the same three stages as a MIDI track (sends, groups, solo, mute and
//                 audibility as for MIDI tracks). Its role is graph::TrackRole::Audio (no voices, no event slot). The
//                 clips themselves are not in the graph: an audio clip edit (gain, fades, transpose, reverse, warp,
//                 crossfade, bounds) changes only the sequence data (ChangeSet Sequence: no compile); creating the track
//                 or editing its chain compiles its unit. T5.4: the engine's clip player renders the slot's clips
//                 (pq/engine/clip_player.h), published by the app from lowerAudioTrack (audio_sequence.h).
//   Group         x = `in` (stereo: the sum of what is routed into it) → its audio effects, its pan law, the same
//                 three stages.
//   Return        x = the sum of its sends: for each track k that sends to it, `in s<k>` (that track's post or pre
//                 export) → gain_add(acc, s<k>, sg_k), sg_k = send<k> ≤ −70 ? 0 : 10^(send<k>/20). A send at −∞
//                 costs nothing (gain_add passes the accumulator through, in place). BR17.K: then every Send node's
//                 cable into this bus (`in m<wire>`, through z1 when it closes a loop) added at 0 dB — the one bus sum.
//                 Then its audio effects, its pan law → out / post / pre as a group.
//   Bus nodes (BR17.K; model.h "Bus nodes"): cablesOf makes a cable per node (withBusCables; the node's id as the wire
//   id): a Send X node's main output → return X's input (Wire::bus: a mixer cable, LWire::toBus, whose target is the
//   return's source, not its mixer: planned as every cross-track mixer cable — a graph Audio wire `m<wire>`, a loop
//   closed by z1 — and summed in the return's patch above); a Return X node's input `from` ← return X's own signal
//   (its bus sum: the DY.2 cable from a track's source into another track's block). So a Return node's track runs after
//   the return, and a node loop is closed by the one-sample feedback delay like every cross-track loop.
//   Master        x = `in` → its audio effects → its pan law → out = gain(x, (pl·vg, pr·vg)) (the device output).
//   gain / gain_add (pq/dsp/atoms.h) apply a param gain at block rate and smooth it per sample (one-pole,
//   smoothingMs) only while it moves, so a mixer move, a mute or a solo is click-free and a settled mixer costs one
//   multiply per sample per channel (M3 review H1).
//   The return set is NOT part of a track's patch: a track's patch has the same exports whatever returns exist, and
//   the sends live in the returns. Adding a return compiles the return and the master (whose input gains a wire);
//   no track changes (H2). Adding a track compiles the track, its destination and every return (each gains an
//   input).
//   Routing: Output::Default → the parent group, else the master; Master → the master; Track → that group if it is
//   active (a deactivated group: no output at all, M3 review L1; a return may output to a group, L2); None → no
//   output wire (sends only).
//   Sends: every main track (MIDI, group) has its implicit send to every active return (Live): a send level is a
//   param, so turning one up never recompiles. Return → return sends are lowered only when stored in the document
//   (Live keeps a return's sends to other returns disabled until used; QUESTIONS Q127). A send whose
//   target can reach the sender through the lowered routing (a return → return loop, a return routed into a group
//   that sends to it) would close a delay-free cycle: it is lowered only when stored, and gets an automatic 1-sample
//   delay (z1) on that send (SPEC §15 2026-10-24: a wire that closes a delay-free cycle gets an automatic z⁻¹);
//   LoweredProject::delayedSends lists them for the UI. Sends are added main tracks first, then returns, each in
//   track order: the send that closes a loop is the one delayed.
//   Deactivated tracks (Track::active = false, structural, Q15) and their members are left out of the graph.
//   Mute / solo: computeAudibility with mute ignored (audibility.h) → the `gate` (output) and `sendGate` params (FZ.6:
//   also the gate of the track's Send nodes, in the return's sum: a solo closes them, a mute does not); the
//   mute is its own param `mute` (0 / 1; ≥ 0.5 = muted), so a mute lane plays (M3 review M3).
//   Tuning signal (T2.6-fix1, SPEC §3.3; QUESTIONS Q100, Q105): a MIDI track gets one tuning node per main tuning
//                 with a linear form its clips follow (trackTuningSignals: the track-level tuning, then clip
//                 overrides to other main tunings, T2.6-fix3), chained before the instrument:
//                   tun_i = tuning_hz(voice.degree, voice.equave, hz_{i−1}, cents_{i−1}, <gen_i>, tper_i, <st_i>,
//                                     tref_i, table: k_i, select: voice.tuning, node: i);  tune_voices(hz_N, cents_N)
//                 Node i takes the voices whose voice.tuning is i and passes the others through (MOS params: tgen,
//                 tper, tst, tref; EDO: tper = the equave, tref). k = the table's index in Resources::tunings, from
//                 LowerOptions::tuningTableOf. The node's NodeIds come from its tuning's id, so a clip override
//                 added or removed elsewhere in the track keeps every other node's state. Degree notes, Ratio notes
//                 anchored (through notes) to them, and reference-relative Ratio / Cents notes follow the node
//                 (doc::PitchFollow); private, Scala and MODMOS tunings keep their static Hz.
//
// ---- Params ----------------------------------------------------------------------------------------------------
// One LoweredParam per (track, patch param) with a stable string key (a device param "dev<device id>:<name>", T4.1;
// a wire's amount "wire<wire id>:amount" (patch name w<wire id>, on the target's track), T4.7;
// "<track id>:volume", ":pan", ":gate",
// ":sendGate", ":mute", "<return id>:sendGate<Send node id>" (FZ.6: a Send node's solo gate, a param of the RETURN's
// patch), T6.1 ":monitor" (an audio track with an input); a send "<sender id>:send:<return id>", a param `send<sender id>` of the RETURN's patch; a
// tuning node's params "tuning:<tuning id>:reference", ":equave", ":generator", ":period", ":stretch" (patch names
// tref<i>, tper<i>, tgen<i>, tst<i> for node i), one entry per track that follows the tuning, all with the same key)
// that the app maps to a project param slot that never moves, and the current value; `ref` is the document ParamRef
// where there is one (automation lanes target it; gates are derived). SW-B-06: a value that a Param-class edit moves
// (a wire's amount, a ranged value block's value, the tuning params) is never the patch param's DEFAULT (the defaults
// are fixed), so such an edit leaves the patch, its unit hash and its JIT key as they were, and a later structural edit
// elsewhere recompiles only the units it changes.
//
// Not RT code.

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "pq/core/result.h"
#include "pq/dsp/curve.h"
#include "pq/document/change_set.h"
#include "pq/document/model.h"
#include "pq/graph/infer.h"
#include "pq/graph/param_curve.h"
#include "pq/graph/parse.h"
#include "pq/graph/project.h"
#include "pq/meta/registry.h"
#include "pq/meta/type.h"

namespace pq::engine {
struct DrumSeqImage;  // pq/engine/drum_seq.h (DR.3: LoweredNoteStage::drum)
}

namespace pq::doc {

// The largest polyphony an instrument's `voices` setting may ask for (T4.12-fix1).
inline constexpr uint32_t kMaxPolyphony = 128;

class DeviceLibrary;
struct LaneWidths;     // pq/document/lanes.h
struct VoiceContexts;  // pq/document/instrument_groups.h
// TMM.3: the meta-module expansions (and specialised device roots) a lowering calls ("Meta modules" below), kept alive
// with it (LoweredProject::metaPatches).
struct MetaPatches {
  std::deque<graph::Patch> patches;              // stable addresses (the callee library points into them)
  std::shared_ptr<const meta::Prelude> prelude;  // its `meta_<type>` patches are in the callee library too
};

struct LowerOptions {
  // The device library (devices.h: every patch a device may name, and what those import). Required.
  const graph::PatchLibrary* library = nullptr;
  // The block library whose library() is `library` (the native engines' descriptions); may be null.
  const DeviceLibrary* devices = nullptr;
  // The note-event slot of a MIDI track (Timeline::eventSource(k)); stable across lowerings (the app keeps the map).
  // kNone (graph::kNone): the track has no slot (more MIDI tracks than the engine has slots): it is lowered without
  // its notes.
  std::function<uint32_t(TrackId)> slotOf;
  // T5.3: the clip-player slot of an audio track (the engine's audio sequence its `clipPlayer` plays; stable across
  // lowerings: the app shares the event-slot allocator). Unset or kNone: the track is lowered without its clips (its
  // effects still run) and listed in LoweredProject::withoutSlot.
  std::function<uint32_t(TrackId)> clipSlotOf;
  float smoothingMs = 2.0f;                        // gain smoothing time constant
  // T2.6-fix1: the index into Resources::tunings of the tuning node's table for main tuning `id` with definition
  // `def` (always one with a signal). An index whose entry is null is allowed (the node then passes the static
  // pitches through). Unset: no tuning nodes (every note plays its static Hz, as before T2.6-fix1).
  std::function<uint32_t(TuningId, const TuningDef&)> tuningTableOf;
  // TMM.3: the slot id of resource `index` (meta::ResourceRequest::index) of the meta instance (device, path) — stable
  // while the instance exists (the link owns the slots, TMM.2 / TMM.5). Unset: 0.
  std::function<uint32_t(DeviceId, std::string_view path, uint32_t index)> metaSlotOf;
  // GU.1: the CurveSlot (engine Resources::curves index) of driven control (device, param): stable while the control is
  // driven (the link owns the slots and publishes LoweredProject::curves into them); 0: none (the `curve` atom is then
  // the identity on the position). Unset: the lowering numbers its driven controls 1, 2, … in LoweredProject::curves
  // order and owns their slots (graph.curveSlots: a compile given no Resources::curves reads them; tests, tools).
  std::function<uint32_t(DeviceId, std::string_view param)> curveSlotOf;
  // AQ.8: a modulated control's ring ("Modulation wires", ring) is in signal-tap slot ringSlotBase + its curve slot (one
  // numbering for both: the link makes and frees them together). 0: no rings (tests, tools, renders).
  uint32_t ringSlotBase = 0;
  // WI.2 ("Cut wires" below): the wires to leave out because the compile refused their signal (the playback link's cut
  // set). Unset (the default): none — the lowering never asks.
  std::function<bool(WireId)> cutWires;
  // FZ.1 ("Frozen tracks" below): the clip slot holding frozen track `id`'s render (the engine's audio sequence the app's
  // freeze service publishes, FZ.2; stable across lowerings). kNone or unset: no render yet — the track is lowered live.
  std::function<uint32_t(TrackId)> frozenSlotOf;
  // FZ.2: whether frozen track `id`'s render has ONE channel (its own sum was mono): its contribution is the clip
  // player's channel 0, so the mixer sees the width it saw live (a mono signal pans as mono). Unset: two channels.
  std::function<bool(TrackId)> frozenMono;
  // FZ.1: the tracks whose OWN mixer contribution is exported as `export own` (the freeze render's capture point; such a
  // track is lowered live, frozen or not). Set only by the freeze render's private link, never in playback. Unset: none.
  std::function<bool(TrackId)> captureOwn;
  // VP.4 ("Plugins" below; pq/document/plugin_devices.h): the plugin slot (engine Resources::plugins index) of plugin
  // device `id` and the latency its instance reports now. Unset / kNoPluginSlot: no slot (the device plays as a
  // pass-through effect, a silent instrument); unset latency: the description's.
  std::function<uint32_t(DeviceId)> pluginSlotOf;
  std::function<uint32_t(DeviceId)> pluginLatencyOf;
  // BR22.Q ("Audio In": Resampling): the same for the plugin's second instance, in the shadow made for recording track
  // `by`. Unset / kNoPluginSlot: it passes through there (never the original's slot: an instance runs once per block, and
  // what is heard has it).
  std::function<uint32_t(DeviceId, TrackId by)> shadowPluginSlotOf;
  std::function<uint32_t(DeviceId, TrackId by)> shadowPluginLatencyOf;
  // BR22.Q: whether this lowering may record (the playback link). False (an offline render): an armed track needs no
  // second master; one that monitors In is heard, and has it.
  bool recording = true;
  // BR22.Q: the tracks on Resampling a running take records: they need the second master until it ends, armed or not (a
  // disarmed track's take goes on, whatever its source).
  std::vector<TrackId> takes;
};

// BR22.Q ("Audio In": Resampling): the recording tracks that need the master without them now — on Resampling, reaching
// the master, monitoring In or (with `recording`) armed — and the tracks run a second time for each: the groups on its
// output route, then the master. What lower() makes shadows of, and what the plugin pool makes second instances for.
struct ResampleShadow {
  TrackId by;
  std::vector<TrackId> route;
};
// `takes`: LowerOptions::takes.
std::vector<ResampleShadow> resampleShadows(const Project& project, bool recording = true, std::span<const TrackId> takes = {});
// The path LowerOptions::metaSlotOf is asked with for the shadow's own slot of a resource (the listed MetaResource keeps
// the document's path), and whether a path is one (no instance path has a '#').
std::string shadowMetaPath(std::string_view path, TrackId by);
bool isShadowMetaPath(std::string_view path) noexcept;

// One track's patch (immutable once made; shared between lowerings while its IR is equal, so the link sees which
// tracks changed).
struct LoweredPatch {
  graph::Patch patch;
  uint64_t hash = 0;  // patchHash(patch)
};

// The canonical text of a lowered patch (graph::print): a debug dump (tools, tests), not what the engine compiles.
std::string patchText(const LoweredPatch& p);
// A hash of everything in a patch the program depends on, NodeIds included (sharing between lowerings).
uint64_t patchHash(const graph::Patch& p) noexcept;

// Which node a NodeId of a lowered patch stands for (T3.17-fix2). Fixed nodes of a role's own structure have ids
// below kEntityNodeBase; nodes that exist per document entity have nodeIdFor(role, entity id, k).
enum class NodeRole : uint8_t {
  TuningNode = 0,  // entity: the tuning id; k: its params, the tuning_hz node, its table / node constants
  SendInput = 1,   // entity: the sending track's id; k: its input port, level param, dB → gain, gain_add, z1
  Device = 2,      // T4.1: entity: a device id; k = 0: the device's call node, k = 1: its mono → stereo adapter
                   // (SW-B-09: a spread value block's fraction params also take ITS id's TuningNode and SendInput slots:
                   // a device id is no tuning's or track's, as with wires below; "Lane tabs")
  // T4.7: entity: a wire id; k < kWireNodeSlots. Every entity kind draws its id from the one IdSource, so a wire id is
  // never a tuning, track or device id: a wire's nodes take the k slots of all three role spaces (k / 16 picks it).
  // k 0–15: the wire's own nodes; k 16–47: the nodes of the param it modulates (keyed by its lowest wire id).
  Wire = 3,
  // entity: a device id; k: a node of a panel's tap on it, where the node that has this place by the older rule (TuningNode k,
  // SendInput k − 16) is one of the device's own: a group that plays the notes (its release ramp), a module that reads them,
  // a value block's lane spread. A range of its own: nothing else can meet it.
  Tap = 4,
};
inline constexpr uint32_t kEntityNodeBase = 1024;
inline constexpr uint32_t kEntityNodeSlots = 16;  // k < 16 per (role, entity)
inline constexpr uint32_t kWireNodeSlots = 48;    // NodeRole::Wire: k < 48
inline constexpr uint32_t kTapNodeBase = 0xC1000000u;  // NodeRole::Tap: from here up, no other role
inline constexpr uint32_t kTapNodeSlots = 32;
// Constants and other nodes without a state take the ids the fixed ones leave (lower.cpp kLiteralPool), and from here up when those are spent: a
// track with 128 painted EQ bands has 1300 (VS.49; it was an error before, and the project silent).
inline constexpr uint32_t kMorePoolBase = 0xFFF00000u;
// The NodeId (raw) of node k of `entity` in `role`, or 0 when it does not fit its range (entity ids above ≈ 67 million:
// lower() then fails with an error).
uint32_t nodeIdFor(NodeRole role, uint32_t entity, uint32_t k) noexcept;

// ---- Modulation wires (T4.7; model.h "Modulation wires") ----------------------------------------------------------
// How a wire is lowered:
//   Lowered   both ends on lowered devices (active, in the library, on active tracks), the source an `export` of its
//             patch, the target a real `param` of its patch.
//   Delayed   lowered, with an automatic 1-sample delay (z1) on the wire: it would close a delay-free cycle (SPEC §15
//             2026-10-24). Wires are taken in id order, so the wire that closes a loop is the one delayed. Whether a
//             path is delay-free is read from the device patches (an atom's PortSpec::delayed inputs — z1, delay
//             lines, phasor's frequency — break it; an LFO's output does not depend on its audio input, so a wire
//             from an LFO into an earlier device of its chain is not a loop), through the chains, the routing and the
//             sends (a delayed send breaks a loop). TX.groups-fix1: CHAIN LINKS (Wire::chain, a grouped series' links)
//             are taken first (in id order), then every other wire (in id order): a chain link stands for a link of the
//             chain, which is in the graph before any wire, so a loop through a grouped series keeps its delay on the
//             wire that had it in the chain.
//   Inactive  an end's device (or track) is deactivated, or its patch is missing: left out until it plays again.
//             TX.groups-fix1: also a wire from a group's In at the note source into an input that reads no note signal
//             (see GROUPS below), and a wire on a port of a switched-off free device other than its pass-through's two.
//   Invalid   the port or param is not one of the patch's (an edited patch lost it), or the param is a bool.
//   Refused   left out, and the status line and the views say why (WireState::reason):
//             VoiceLoop (TMM.13-fix1 H3; IG.1-2: also a cycle through two instrument tracks, formerly TwoInstruments):
//             it would close a loop through per-voice and global signals (a voice
//             reducer inside the loop, e.g. a later effect's output back into a meta voice run's Phase accumulator
//             `hz`), whose 1-sample delay needs the voices and the global part to alternate per sample: the
//             scheduler refuses that (schedule.h step 3), which silenced the whole track.
// The math, per modulated param of a device `d<id>` (all wires into it summed; the knob is the centre):
//   knob = param d<id>__<name> (the device's param, now a root param of the track patch: the same key and value as
//          an unmodulated param, dev<id>:<name>);  pk = its knob position (param rate: once per block)
//   s    = Σ w<wire>·n(src_i)  (MD.1, a Depth wire: w<wire> = its depth, a param "wire<id>:amount"; n = wk<wire>·src +
//          wc<wire>, its declared-range normalisation, params "wire<id>:scale" / ":offset" (wire_depth.h depthMap), lowered
//          as muladd(w·wk, src, w·wc) with the two products at param rate; src = the source export's first
//          channel — FD.2: of a lane cable on its own track every lane, "Lane cables" below —, reduced over voices by
//          the wire's reducer when a voice signal meets a global target, through a z1
//          when delayed, arriving as the root `in m<wire>` / leaving as the root `export m<wire>` across tracks)
//   p    = clip(pk + s, 0, 1);  value = lo + p·(hi − lo)  (Linear)  or  lo·e^(p·ln(hi/lo))  (Log: @curve(exp), dB
//          gains with a positive floor), rounded for @steps params → the device's param pin
//   ring = trace_tap(slot, voice_last(p − pk)): how far the modulation moves the param, up (> 0) or down (bug-mod-ghost:
//          per voice the newest sounding voice's; on a global value voice_last is an alias), on a display ring of its own
//          (pq/core/tap_ring.h; LowerOptions::ringSlotBase, LoweredProject::taps) the views read for the knob's live ring
//          (its sweep) and its ghost (the newest value). AQ.8: like any display it costs nothing while nobody asks for it
//          (schedule.h "Watched taps") and keeps nothing awake; it was an `export` on a metered bus of its own, computed
//          for every voice in every block whether a panel showed the knob or not. One: lane 0's (FD.2).
// TMM.10-fix2: a wire from a MIDI track's NOTE SOURCE (Wire::noteSource; its port a model.h kNoteOutputs entry) is the
// same math with src = that track's voice terminal (NodeRole::Wire slot kWNote): "hz" the pitch the devices hear (the
// last tuning node's `hz` when the patch has tuning nodes, else voice.hz), "gate" gate_to_real(voice.gate) (kWNoteReal),
// "velocity" voice.velocity (BR.AL: a Depth cable from "hz" — or from an instrument group's In into a knob — reads it
// in cents from middle C first, max(hz, 1) → hz_to_cents: wire_depth.h's pitch normalisation). Per voice into a
// device of its own track that runs per voice (the instrument, a meta voice
// run's stage, a per-voice rack chain's effect); through the wire's reducer into any other device (a global one of the
// track, or across tracks: `export m<wire>` as for an export's wire). Inactive while the track plays no voices (no
// lowered instrument at the start of its chain: voice terminals exist only in a voice context). It never closes a
// cycle (the note source depends on nothing); across tracks the cycle-through-two-instruments rule applies as above.
// TX.patching (SPEC §15 2026-11-01 "a wire adds its value in the target param's own units", "free patching in the
// circuit"; model.h "Modulation wires"; QUESTIONS Q?-TX.patching-a). The source is ANY output of its device's callee
// (an `out` — not a bool one such as `done` — or an export; a rack has none), the target a real param or a non-const
// real `in` of the target's callee. MD.1: Depth wires into a param are the position math above (a Depth wire that
// reaches an input adds raw there, as below); RAW wires (TX.patching's Add law):
//   param   value = clip(centre + Σ src_i, lo, hi) in the param's normalised unit (Hz, seconds, linear gain for a dB
//           param, cents …; lo / hi its declared range; no clip for a param marked @wrap — a phase its patch wraps;
//           TMM.18: ±max(|lo|, |hi|) for a param marked @signed — the Phase accumulator's freq, a negative
//           frequency running its phase backwards),
//           rounded for @steps; centre = the knob (the root param d<id>__<name>, param rate) or the mapped value, or the
//           Depth wires' result when a param has both kinds. No amount param, no multiply. The ring is then in units:
//           v − centre (ModulationTap::Domain::Curve; the views convert it to knob travel).
//   input   the pin reads what it read before (the chain's signal) + Σ src_i in id order (TX.groups-fix1: chain links
//           first, as the chain's signal is first); an input nothing drove takes
//           the wires alone (an unpatched input's default is what it reads only while no wire reaches it). On the
//           source's own track the source keeps every channel (a stereo output into a stereo input); across tracks
//           its first channel (export m<wire> / in m<wire>, as for params). No ring.
//   GU.1 (docs/plans/GU.md "Curves"; model.h ControlCurve, WireLaw): a DRIVEN control — a param with a lowered wire,
//           an automation lane (even an empty one: a lane is structural) or a macro mapping — is lowered as its knob
//           POSITION (the root param d<id>__<name>, now in [0, 1] — the mapped position for a mapped param), then
//           stage 1 in position: + Σ depth·n(src) of the Depth wires + Σ src of the Raw wires when the control's
//           curve is not linear (dsp::curveIsLinear); then ONE native `curve` atom (pq/dsp/atoms.h; its CurveSlot from
//           LowerOptions::curveSlotOf, listed in LoweredProject::curves) maps the position through the control's
//           curve (clamp / wrap / mirror for a signed curve, the segments, the step, the output conversion); stage
//           2, on a linear curve: + Σ src of the Raw wires in the curve's units, clamped to the curve's range (not
//           for wrap; ±max(|min|, |max|) for signed), stepped, then the output conversion (`curve` with convert 0,
//           then db_to_gain: a dB gain adds in dB). The ring is the last stage's (ModulationTap: position or curve
//           units). An UNDRIVEN control has no op at all: its value is the curve at its position, evaluated on the UI
//           thread (lowerParams: dsp::evalCurve) and written as the runtime param, as before GU.1 (inside instrument
//           groups too). A rack's params (macros, the selector) are not curves: values 0 … 127, lowered as before.
//   units   a param whose patch adds its wires after its own law — an `in <param>_add` beside it in its text — takes
//           its Raw wires there: the param stays the knob (param rate). (GU.4: the VCA, whose `value` was the
//           one meta param of this kind, is a group preset now: in → mul ← a value block with the VCA's curve.)
//   meta    a chain meta device's inputs that wires reach become `in`s of its expansion (meta::ExpandContext::
//           wired: an unwired chain keeps its expansion and key; under ChainNotes the chain input reads the note's
//           signal plus the wires).
// Audio rate end to end: a wire's signal reaches the pin as it is (the compiler raises the param's path to audio rate
// where the source is; an unwired param stays a param-rate runtime param, its memoised path unchanged).
// THE MAIN PATH (TX.all-free; SPEC §15 2026-11-03 "everything is free; the chain is just cables"; main_path.h): a
// track's blocks are a set and its series is ordinary cables. The lowering follows the main links from the source
// (doc::mainPath) and compiles the blocks on that path exactly as the chain was compiled (the same IR, the same NodeIds:
// a schema-16 project migrates to the same patch, tests/app/test_all_free.cpp); the path's links are consumed by that
// (they are not lowered as wires: their state is Lowered while the path runs, Inactive past a break). Every other wire
// is lowered as a wire (its "" main ports resolved to the block's main output / input, model.h kMainPort), and every
// block off the path as below. The MIXER takes the path's end when the path reaches it (else nothing: a broken path is
// silent past the break, its mixer input a constant 0) plus Σ the other wires into it (Wire::mixer; its own track's
// blocks; TX.all-free-fix1: another track's too, below; one into it that would close a delay-free cycle gets the
// 1-sample delay; a per-voice source goes through the wire's reducer). A wire from a track's SOURCE with port "" is that
// track's own signal (an audio track's clips, a group's / return's summed input; a MIDI track's notes: a notes cable,
// below).
// NOTES CABLES (TX.all-free-fix1; GU.f7: the stock instruments and racks that played them are gone): a notes cable (a
// wire from a MIDI track's source, port "") into an instrument group's main input plays it (instrument_groups.h). A notes
// cable into an input of a meta module off the path runs it in the track's voice context: a Frequency input reads the
// note's Hz (the tuned pitch, as a note source's "hz" wire), a Phase input its phase (phasor of it, NodeRole::Wire slot
// 15), a Gate or Signal input its own default (the voice's gate, or the default: as a chain input at the note source);
// it holds no voice (no `done`). Into anything else (a param) a notes cable is Inactive. Several voice contexts lowered
// in one patch share the track's voices; its `done` is then the AND of theirs (nodeIdFor(Device, id, 7); none when one
// has none: the engine's own end).
// A cable into ANOTHER TRACK'S MIXER (from a block or a track's own signal) is a send-like route: its every channel (voices
// summed by its reducer) leaves as `export m<wire>`, arrives as `in m<wire>` (width inferred) and is summed into that
// mixer; graph::WireKind::Audio between the tracks. SIDECHAINS (DY.2; SPEC §8, §15): a cable from another track (a
// block's output, or the track's own signal: a wire from its source with port "", any non-MIDI track) into a block's
// SIGNAL input (an `in` of its callee that is not a param nor a param's `_add`) is graph::WireKind::Sidechain: every
// channel leaves as `export m<wire>` and arrives as `in m<wire>` (width inferred; into a fixed-width-output meta module's input its mid),
// the partition merges the tracks (graph/project.h) and the compiler compensates it like audio (pq/engine
// latency_plan.h: the reader's sources play as late as the latent input). A cable into a param (or `_add`) stays
// graph::WireKind::Modulation, its first channel, never delayed (SPEC §15 2026-10-24). TX.cross-track (SPEC §15 2026-11-03 "tracks are not walls"): one that
// closes a cycle between tracks (the target's output reaches the source's track through routing, sends or other
// cross-track wires) is planned like every wire: Delayed (its z⁻¹, per sample) when the loop is delay-free, Refused only
// through two instrument tracks or across a voice sum (VoiceLoop). See "Loops between tracks" below.
// LOOPS BETWEEN TRACKS (TX.cross-track; SPEC §15 2026-11-03 "tracks are not walls"): the project is one circuit. A wire
// that closes a delay-free loop through other tracks — a cable into another track's mixer, a modulation or input wire,
// a send (Plan's sends: a looping send has its z1, never a block delay) — gets the circuit editor's rule: the wire that
// closes it (taken in id order; sends before wires) has the one-sample z1, deterministic, and the loop runs PER SAMPLE:
// the partition merges the loop's tracks into one unit (graph/project.h: cycles between units merge) and the scheduler
// runs the loop's strongly connected part as one per-sample Loop region (graph/schedule.h step 4); the rest of every
// track keeps block processing, and a project without such loops lowers exactly as before. Refused only where the
// engine cannot run it yet: through two instrument tracks (VoiceLoop: one voice table per unit, Q84; QUESTIONS
// Q?-TX.cross-track-a) or through the voices' sum (VoiceLoop: TX.voice-loop).
// CROSS-TRACK NOTES CABLES: see "Voice contexts" above (IG.1-2: a context is lowered in its notes source's patch).
// FREE devices (blocks off the main path; before TX.all-free model.h Device::free): called in their track patch after
// the series (TrackDevs::offPath), never chained:
// a stock device's first audio `in` reads −0 until a wire reaches it; a meta device plays its Nested form (every input
// an `in` with its default, outputs of any poly) in the track's voice context when the track plays voices, so the
// compiler runs it per voice exactly when a per-voice signal reaches it or its output feeds voice processing (pq/graph/
// infer.h free-running sources); wires out of it into global targets go through their reducer (a reducer of a global
// value is the value). A free device nothing reads is dropped by the compiler (its face's voice tap keeps a meta one).
// TX.groups-fix1: a SWITCHED-OFF free device passes what reaches its chain input (a meta module's chain input, else its
// first non-const `in`) to its main output (its first `out`), as the chain passes a switched-off device by — called as
// `pass__<in>__<out>` (in → out, any poly, any width — FD.2: on a lane cable it passes every lane —: no state, nothing
// computed; LDev::bypass), only while a wire
// reads that output. Its other ports' wires are Inactive (it plays nothing else), and so is it without a chain input
// (unplugged) or an output. Before fix1 a switched-off free device was silent: a project with a wire both into its chain
// input and out of its main output now hears the pass-through (QUESTIONS Q?-TX.groups-fix1-a).
// BP.1 (the Bypass button on every face): only where the main input takes the SAME SIGNAL SHAPE as the main output gives
// (main_path.h mainInputPasses, one rule keyed on declarations): a meta module's chain input a real Reads::Signal (not a
// gate, phase or frequency: an oscillator or envelope switched off gives its default, silence); a group's In terminal
// feeding only such inputs (nested groups followed; an In feeding nothing: no main input); any other block's first `in`
// and `out` of one kind and width (CP.8: not a `channel` block's: any width in, mono out; but one in LaneWidths::whole
// passes its lane cable: the lowering itself switched it off for that, withGroupsOff). A block inside a switched-off group
// is left out with it (no pass of its own), so the group's other outputs (a Multiband Split's band jacks) are Inactive. A
// bypassed block reports no latency (nothing of it runs).
// NESTED GROUPS (GU.2; docs/plans/GU.md "Nesting and instrument groups"): only the OUTERMOST group fed notes is an
// instrument group (instrument_groups.h); every device inside it at any depth is its member, a nested group too. A
// nested group that runs per note (Callees::perNote, the same fixpoint as any member) plays groupVoicePatch() (its
// terminals per voice), else groupPatch(); it never voices again (no GroupNotes, no voice sum, no end of its own: an
// Envelope behind a nested group's Out still ends the voices, followed through it as a pass-through). Cables across a
// nested capsule's edge are ordinary wires (single-signal ones too). A group of blocks is the same graph as the blocks
// ungrouped: the group's own call is an identity the compiler flattens (tests/app/test_nested_groups.cpp).
// ATOM AND VALUE BLOCKS (GU.2; model.h "Atom blocks and value blocks"): an atom block calls atomBlockPatch() (devices.h:
// the atom between its `in`s and `out`s), a value block valuePatch() (`y = value`); both flatten, so a module built of
// atom blocks schedules exactly its atoms. A value block's `value` is a control like any device param: undriven a
// runtime param written in units (no op), driven the GU.1 curve atom after the sum of position and wires.
// GROUPS (TX.groups; model.h "Groups"): nothing of their own. A group device is a call of the fixed patch
// groupPatch() (devices.h; `in x`, `in output`, `out y = output`, `out input = x`; the callee library holds it while a
// group plays) at its place in the chain like any audio effect (or free); its members are free devices of the track,
// called as above. Its In terminal is the source port `input` (what reaches the group: the summed audio a stock effect
// there would receive; nothing for a free group), its Out terminal the input `output` (the Add law: the sum of the
// wires into it); every wire, inside the capsule or across its edge, is an ordinary wire, so a grouped series is the
// same graph as the series with the chain's links as wires: tests/app/test_groups.cpp renders both bit for bit
// (interpreter and JIT). A wide signal (or one whose width only inference knows: the In terminal) into the input of a
// meta module whose `out` has a fixed width (Noise, the Sampler) arrives as its mid (l + r) / 2, as the chain gives it (effectCall);
// on a mono signal that is the signal itself. BR.K: the others (Envelope, Wavetable, the analysers: `out` of the
// inferred width) process every channel, so a stereo Sampler stays stereo through an instrument group.
// (FD.2: no port of the group patches declares a width, so a lane cable passes a group; a lane cable gets no mid — it
// reaches the engine as it is and a fixed-width one refuses it: "Lane cables" below.)
// NZ.1: an UNFED group — a free one (off its track's path; not an instrument group, which its notes play) with no wire
// into its main input, or only wires from the In of a group that is itself unfed — carries nothing at its In (a group on
// the path is fed by the path, wired or not): a wire from that In into a native engine's input is Inactive (planWires), so the input
// reads its own default as a free engine's inputs do (a free Noise module's clock is unwired; a free Envelope module's
// `in` reads 1, the envelope itself). Into any other block such a wire still delivers the In's zero.
// TX.groups-fix1 (SPEC §15 2026-11-01 "notes are a signal"; QUESTIONS Q?-TX.groups-fix1-a): the In terminal carries what
// reaches the group's place — its chain stage (meta.h chainStages: a group passes Notes / Voices on as Voices) picks
// what it plays (Callees::groupCallee):
//   Audio    groupPatch() (`global` ports: as above, unchanged).
//   Voices   groupVoicePatch() (the same ports without the `global` bound): In is the previous stage's per-voice signal,
//            Out passes the voices on; the group is a stage of the meta voice run (LDev::metaVoice: its first `in` x
//            takes the run's signal, its `y` gives it on), and the run goes on after it.
//   Notes    groupNotesPatch() at a MIDI track's note source: the group is the track's INSTRUMENT (lowerList: it takes
//            the notes as a meta device there does; free members then run in the voice context). A wire from its In
//            gives the input it reaches the note's signal of that input's meaning (meta::Reads, planWires): a
//            Frequency input the note's Hz (`input` = voice.hz inside the group's call: the tuned pitch), a Phase input
//            the note's phase (`phase` = phasor(voice.hz), 0 at note-on), BR.AL a KNOB (a real param) the note's Hz
//            (keytracking, per voice; a Depth cable normalises it as a pitch: wire_depth.h), anything else nothing
//            (Inactive: an Envelope's `in`, a stock device's input) — what a chain input at the note source reads.
//            An atom block's input has no meaning of its own: the note's Hz (GU.4). A nested group's main input means
//            what the group's own In reaches inside it, followed through nested groups (MD.2: an Envelope module fed
//            from In is its envelope, not the note's Hz times it; a Phase Accumulator preset's In → hz + freq: Hz).
//            BR20.A: a cable from a group's In to its OWN Out (a pass-through: a Math module's X, `y = X`) means what
//            that group's output reaches outside it, followed the same way at any depth (its out-wires: an atom, a meta
//            input's meaning, a nested group's main input, or its parent's Out in turn) — Math `X * B` between In and
//            a Phase Accumulator gets the note's Hz and gives Hz × B, per voice. Such a cable made Inactive by these
//            rules (the input reads no note signal, or MD.5 below) is listed with WireRefusal::Notes, so the views
//            mark it ("!" at its input, kNotesRefusal on hover) and the status line names it: never silent.
// A voice run ending in a group ends as the device whose output alone reaches the group's Out (one lowered wire from a
// device of the track, not delayed) would end it: by its `done` when its type decides its voices' end (the Envelope),
// else 5 ms after note-off (the run's release ramp on the group's `y`); its width is that device's. So a grouped stretch
// of a voice run is the run's graph with its links as wires: rendered bit for bit equal, interpreter and JIT
// (tests/app/test_groups.cpp, "groups-fix1"). A hand-built group there follows the same rules whatever is inside it (a
// stock device inside sums what reaches it, as everywhere; ops::groupInCircuit only groups stretches of the run).
// OVERSAMPLED GROUPS (TX.group-oversample; model.h "Oversampled groups"): every device inside a group whose
// `oversample` setting is above 1× (at any depth), and the group's own call, is computed in one oversample region of
// the track patch (graph::OversampleRegion, PATCH_LANGUAGE §2.3) — one region per OUTERMOST oversampled group, its factor
// the largest of the oversampled groups nested in it (regions do not nest). Inside: the devices' own nodes (their call,
// their input adapters), the nodes of a wire between two devices of the region, and the nodes of a modulated param of a
// device inside (the knob, the wires' sum, its curve: at N×, so a loop through a delayed wire between members stays
// inside); a notes cable into a phase input inside computes the note's phase inside. Outside (base rate): the group's
// voice sum, release ramp and ends, panel taps, every wire to or from outside the region (its own nodes), sends,
// mixers. infer() puts the converters on every AUDIO-rate wire across the edge (polyphase IIR half-bands; a bool held /
// any); params and constants — an undriven control, a literal value block — pass as they are, so a knob costs nothing
// more. A device whose callee has a region of its own (the Wavetable's live path or Shape mode) cannot be inside
// another: it stays outside and runs at its own factor (its wires to the members cross down and up). A feedback loop
// through the group's edge (a member's output back into the group from outside) is refused by the compiler (a loop
// must be entirely inside a region or outside it). Instrument groups: the region runs per voice (8 voice lanes per
// converter). Latency: groupOversampleLatency, reported by the converters and compensated by the project's PDC (to the
// nearest sample; pq/graph/latency.h, pq/engine/latency_plan.h).
// GROUP MIX (BR21.B; model.h kGroupMixSetting; panel.h "The strip"): a group with a Mix block that is below 100 % or
// driven (a cable or an automation lane on it) has its main output replaced by dry + Mix · (wet − dry): wet its output
// (behind its lane mask), dry its In (the callee's `input`) through a `latency` whose frames the compiler sets to the wet's
// arrival (a graph::AlignSet of the two: a lookahead, plugin latency or an oversample region's converters are matched to
// the nearest sample). Three nodes, NodeRole::Device slots 10 … 12 of the group (in a nested group's oversample region
// with it; the outermost oversampled group's at its edge, base rate). At 100 % undriven nothing is made: the Mix block is
// an unread value block and the optimiser drops it — a module at the strip's defaults (Mix 100 %, OS 1×) costs what it
// did without the strip. An instrument group (notes in) has none.
// BR25.A2: N lanes on the Mix: one signal through the module gives N, each with its own share of dry and wet. A stereo one runs
// per lane for it (lanes.h "REPLICATED GROUPS"); of the module itself one instance is played (lane_replicate.h).
// BR22.F: a pass-through analyser at the group's end (the Stereo Imager's displays; reading what the Out receives) reads
// the crossfade's output instead: it shows what the module puts out, at Mix 0 % the dry signal. No op is added (a
// replicated group's: the lanes merged, lane_replicate.h "analysers").
enum class WireStatus : uint8_t { Lowered, Delayed, Inactive, Invalid, Refused };
// (TX.all-free-fix1's Cycle — a cable into another track's mixer closing a cycle between tracks — is gone: TX.cross-track
// lowers that loop with its z⁻¹.)
// IG.1-2: VoiceLoop is every loop the engine cannot run per sample yet (IG.3): across a voice sum (a single-signal path
// back into per-note blocks, a cable leaving a group back into it) or through two instrument tracks (one voice table
// per unit); TX.cross-track's TwoInstruments is folded into it.
// WI.2: Type is a wire LowerOptions::cutWires named (see "Cut wires" below).
// SL.1: LaneKind is a cable on which mono lanes meet stereo lanes ("Lane cables" KINDS below; lanes.h
// LaneWidths::conflicts), left out by the lowering itself.
// BR25.A2: LaneControl is a lane cable into a control of a module that cannot run once per lane for it (lanes.h
// LaneWidths::refused), left out in the same way.
// BR20.A: Notes is an INACTIVE cable from a group's In that carries no note signal to what it reaches (the In-terminal
// rules: "Notes" above; MD.5): not refused, but marked, so it is never silent (kNotesRefusal).
enum class WireRefusal : uint8_t { None, VoiceLoop, Type, LaneKind, Notes, LaneControl };  // why a Refused wire is (see above)
inline constexpr std::string_view kNotesRefusal =
    "An instrument's In gives the note's Hz (or phase) only to an input that reads a frequency or a phase (an "
    "oscillator, a Phase Accumulator, a knob, or a Math or other module passing it on to one); this input reads "
    "neither, so the cable carries nothing";
struct WireState {
  WireId id;
  WireStatus status = WireStatus::Lowered;
  WireRefusal reason = WireRefusal::None;  // Refused; BR20.A: Notes on an Inactive cable
  friend bool operator==(const WireState&, const WireState&) = default;
};
// ---- Aligned cables (MX.5; docs/ARCHITECTURE.md "Aligned cables"; pq/graph/project.h AlignSet) ---------------------
// The cables of a track's TOP LEVEL — no group holds both ends: a source on another track, the track's own signal, or
// a block outside the target's outermost group — into one top-level block (a device, or a group with everything inside
// it at any depth) arrive ALIGNED: a set per (track, block) with at least two cables, one of them into a signal input.
// Not in a set: cables in a voice context, notes, delayed (z1) or single-signal reductions, into a mixer or an Audio In.
// Each cable's arrival is probed (graph::AlignCable::at); a cable into a signal input gets `latency(x, frames)` with
// frames a const 0 (a wire after optimise) that engine::ProjectCompiler sets to (the latest arrival in its set − its
// own) when a lead or a latent block makes them differ; a cable into a param (modulation) is never delayed, but its
// arrival counts. So Env (the Envelope Follower's `lead` of its Lookahead) into Math In B delays the audio into In A,
// and into a Utility's Gain the audio into the Utility. Inside a module nothing is aligned (its cables are inside its
// group): a Limiter's lookahead stays. VS.15: a track's own ways into its mixer (the path's end and its blocks' cables, a
// rack's chains at the end of a track) are a set too; another track's cable into the mixer is not.
// ---- Lane cables (FD.2; docs/plans/FD.md; pq/document/lanes.h) -----------------------------------------------------
// A LANE CABLE is a cable wider than stereo (N = 3, 4, 8, 16 … channels: `pack` blocks make one — the Lanes and Pack
// modules, modules.h). The compiler runs every block on it once per channel (state per channel), so the lowering has
// only to let the lanes through and to merge them where one stereo signal is taken. Widths are the compiler's (graph::infer, after the
// lowering); the lowering reads the document's estimate (lanes.h laneWidths, kept with the main paths: nothing without
// a pack block) and differs from the stereo rules above in four places only — a project without lane cables lowers to
// the IR it always did:
//   CONTROLS    a lane cable into a control ON ITS OWN TRACK carries every lane (no `channel(…, 0)`): the control's
//               site (the position sum, the curve atom, the add / units stages: all element-wise) is per lane, and so is
//               everything the control feeds — in every wire law. Its ring shows
//               the first lane. A mono or stereo cable gives its first channel as before (into a stereo value block, model.h
//               kValueStereoSetting, both: the control is per channel in the same way), and across tracks a wire
//               into a control always does (a control's m<wire> bus is one channel). (graph: a callee `param` bound at
//               the call takes any width, infer.h.)
//   MERGE       (BR25.A; ticket 2026-12-23_23-39-19, reversing FD.2's and FD.5's refusals) a lane cable that ends where
//               ONE STEREO SIGNAL is taken (lanes.h LaneWidths::merged: a group that takes a left / right pair and does
//               not run per lane — the Stereo Imager, the Compressor, the Utility … on mono lanes —, its Sidechain input,
//               a hosted plugin, a native engine of a fixed width — Noise, the Sampler: then its mid, as of any stereo signal —, a Send
//               node, a mixer, a bus, an Audio In) is merged to left / right as a Merge module on that cable would do
//               it: a call of `LanesMerge<W>` (devices.h laneMergePatch; flattened), with a WireEnd on it. So the sound
//               is that of the Merge put there by hand, each lane at the ear its place in the cable gives it, and the
//               device is computed ONCE, on the sum, not per lane. It is the cable's FIRST step, in its source's patch:
//               the voices' sum, the bus to another track, a loop's z⁻¹ and an alignment then run on two channels; a
//               main-path link's is before the block's call. Cost: W − 2 adds and 2 muls per sample.
//               The dry signal of a group whose Mix is below 100 % and whose lanes are merged inside it (lanes.h
//               LaneWidths::narrowed) is merged the same way ("Group Mix").
//               (The Wavetable, the Envelope and the analysers take their width from what they read: per lane.)
//   GROUPS      a group that reads its In terminal at a lane count of its own (lanes.h LaneWidths::bound: a Merge, an
//               Unpack, a Matrix) plays Group / GroupVoice with its main input bound to the width it takes (devices.h
//               groupInWidthPatch) while a cable of another number of lanes reaches it: refused at the group's own input,
//               where the user sees it.
//   FAN         (BR.Z2; user 2026-12-07, reversing FD.9's refusal) a STEREO cable (also from another track) into a signal
//               input where W > 2 channels are expected (lanes.h LaneWidths::fanned: the main input of a group that
//               reads its In at W channels and gets nothing wider — a Matrix / Merge / Unpack set to N lanes —, or an
//               input of a block or group side a lane cable of W also reaches: an atom's, a Delay Tap's, a per-lane
//               module's, a feedback sum's) is FANNED OUT as the Lanes module does it: the input reads
//               pack(channel(x, 0), channel(x, 1), … W / 2 times) — mono lanes: L on the even lanes, R on the odd;
//               stereo lanes: the pair on every lane. Aliases only: no op, no copy (the lanes read the source's two
//               buffers). A wire's fan is its last step (after its reducer, z⁻¹ and alignment: on two channels; node
//               ids: its mid slots); a main-path link's is before the block's call (the device's mid slots). A mono
//               cable needs none (inference broadcasts it). The cable stays a plain stereo cable everywhere else (the
//               views draw it so; it is not a lane cable for the three rules above). Still refused: lane cables of two
//               different widths meeting, a lane cable into a block that computes on one channel (`widen`'s x).
// Every refusal is the cut-wire path below: the cable is cut, drawn in the error colour, and says why in the document's
// words (lanes.h laneRefusal: "4 lanes into a module set to 8 lanes: set its lane count to 4"). Two widths meeting
// at one block ("8 lanes and a stereo signal meet here") are blamed by the compiler too (infer.h TypeBlame): the cable
// that brought the second width is cut.
// A switched-off block's pass__ patch declares no width either; the chain's width bookkeeping treats what leaves it and
// a group as "may be stereo", as while they declared it (lower.cpp chainWidthAfter).
// FD.5: a group may declare its input a left / right pair (lanes.h kStereoInputSetting: the Compressor, the Limiter, an
// EQ in L/R or M/S mode): MERGE above, or per stereo lane ("Replicated groups").
// NOT COVERED: Noise is one mono instance (broadcast onto a lane cable it is the same noise on every lane); across
// tracks a control gets a lane cable's first lane.
// KINDS (SL.1; docs/plans/SL.md; lanes.h "STEREO LANES"): a lane cable has MONO lanes (lane k = channel k) or STEREO
// lanes (lane k = channels 2k, 2k + 1; the lane modules' kLaneStereoSetting, ops::setLaneStereo). To the compiler both
// are a cable of W channels — every block still runs once per channel — so the kind changes nothing above; what it
// changes is which channels a LANE is, in the two per-lane features below ("Lane mask", "Lane tabs": a lane's bit /
// value on each of its channels, through lanes.h LaneShape / laneChannels) and in the lane modules' own circuits
// (modules.h). The estimate follows the kind along the cable (LaneWidths::shapeOf / onShape). Where a mono-lane cable
// MEETS a stereo-lane cable (LaneWidths::conflicts — the widths may well agree: 8 mono lanes and 4 stereo lanes are
// both 8 channels, so the compiler cannot refuse it) the lowering leaves that cable out, exactly as a cut wire is left
// out (the project is lowered as if it were not there), and lists it Refused / LaneKind in LoweredProject::wires; the
// playback link shows it like every cut cable, with lanes.h kLaneKindRefusal. A project without stereo lanes has no
// kinds to follow and lowers to the IR it always did.
// ---- Replicated groups (SL.3; docs/plans/SL.md "Every stereo-bound module runs per stereo lane"; lanes.h) ------------
// A group bound to a LEFT / RIGHT PAIR (FD.5 above: it declares kStereoInputSetting, or a `channel` block reads its In
// terminal and it takes 2) that a cable of N STEREO lanes reaches does not merge them: it runs ONCE PER LANE, on that
// lane's pair, and gives N stereo lanes back (LaneWidths::replicated). One mechanism, nothing per module: before
// anything else is looked at, the project is rewritten (src/lane_replicate.h, kept with the main paths) into the
// ordinary project "Unpack → N copies of the module → Pack" would be —
//     G.In → channel(2k), channel(2k + 1) → pack → INSTANCE k → channel 0, channel 1 → pack → … → pack → G.Out
// (all aliases: no op; channel 1 of a mono output is that output: a mono module gives its lane both channels) — and
// lowered as any project. Instance 0 is the document's blocks and cables (their ids, state, taps); instance k ≥ 1 a
// copy with ids base · k + the original's (base: a power of two above every id nodes are made from — a copy's state
// key is the same in every lowering), separate state, and cables planned where the cables they copy are (a loop's z⁻¹
// sits on the same cable in every lane). So lane k is, bit for bit, the module alone on lane k's signal.
//   SETTINGS   a control (a value block) is NOT copied: one knob, one runtime param, one automation lane, one tap. It
//              is per lane exactly as a control on a lane cable is ("Lane tabs", CONTROLS above: its lane offsets and
//              live spread, a lane cable into it, a cable from a block of the instances — lane k's signal on lane k);
//              instance k reads channel 2k of it (of a stereo control, model.h kValueStereoSetting, 2k and 2k + 1). A control with no lane value and no cable into it is read directly
//              (a literal one still folds: "Structural value blocks").
//              BR25.A2: the same happens for LANES ON A CONTROL, whatever reaches the main input, when they come to a
//              `pack` or a `channel` pick inside the module (lanes.h LaneWidths::replicated): a Utility with three lanes on
//              Gain is three Utilities. In then carries 2N channels all the same: a stereo cable is fanned out to every lane, N
//              mono lanes are lane k's signal on both its channels; N mono lanes into the control likewise (lanes.h
//              LaneWidths::fanned: aliases, no op).
//   ANALYSERS  a native engine that passes its input on (meta::Type::analyser) is not copied either: every lane is
//              wired into it (cables into one input add: its display shows the SUM of the lanes) and its readers read
//              its input's cables per lane. A display on a block's signal (a meter, a scope: panel taps) shows
//              instance 0 — the FIRST lane, as every display on a lane cable does (its tap reads channels 0 and 1).
//   RESOURCES  an engine of instance k asks LowerOptions::metaSlotOf for (the document's engine, path,
//              index | k << 8) and lists MetaResource::instance k: a slot of its own (its history, its table) named
//              by the document's device. What the slots can share is the link's: one prepared IR for the N
//              convolution engines of a Convolution Reverb or a Stereo Imager (dsp::ConvKernel).
//   EDGE       a cable of the same N stereo lanes into a block of the instances (same track) is split by lane; any
//              other cable goes to every instance; a cable out of a block of the instances carries the lanes packed
//              as pairs (N stereo lanes: a Compressor's reduction is per lane).
//   LANE MASK  the group is ON the cable: a masked-out lane passes its input, and its instance is not computed.
//   LATENCY    every instance is the same circuit: the group's latency is one instance's.
//   COST       the scheduler runs one op per channel either way, so N instances cost per sample exactly what widening
//              the inside to 2N channels would (and what N modules cost); widening would only save compile time, and
//              cannot be general (an engine's body, `convolve`, `widen` have fixed left / right ports).
// What names a cable or a block after the lowering names the document's (LoweredProject::wires, wireEnds,
// missingDevices, MetaResource::device). NOT replicated, but given the lanes merged ("Lane cables" MERGE): mono lanes; a
// lane module and the Reverb; a group holding a hosted plugin; and any group when the ids do not fit (ids past
// ≈ 8 million). A group that only passes its In on to a group or an engine inside it needs neither: the one inside does. A block with runtime params of its own inside a hand-built replicated group (a
// native engine's knobs: the stock modules have none — their controls are value blocks) is copied with its params
// (keys of its copies' ids, written at every compile and full param pass; a knob turn or automation reaches instance
// 0 between them).
// ---- Lane mask (FD.5; docs/plans/FD.md "FD.5"; pq/document/lanes.h "Lane mask") -------------------------------------
// A module on a lane cable (lanes.h LaneWidths::on: a group whose In and Out carry the N lanes, an atom block) with the
// setting kLaneMaskSetting processes only some lanes. The module itself is lowered as always — at the cable's width,
// every control and every inner cable as without a mask —, and its MAIN OUTPUT is replaced for everything that reads it
// (the chain, every wire: outOf) by
//     pack(lane 0, …, lane N − 1),   lane i = channel(the module's output, i)        when lane i is processed
//                                             channel(what drives its main input, i)  when it is not
// (SL.1: on a cable of stereo lanes the pack is over the 2N channels, channels 2i and 2i + 1 by lane i's bit)
// — `channel` and `pack` are scheduler aliases, so this is no op, and a lane that passes is its input bit for bit. The
// compiler then finds that nothing reads the module's other channels and emits NO op and NO state for them (graph
// schedule.h "Live channels": per-channel liveness, through the module's inside, its feedback loops included). So:
//   COST     a masked-out lane costs nothing, stateful or not; a lane that is processed costs what it cost.
//   STATE    the lanes that stay processed keep their channel index, so their state keeps its (key, channel) and is
//            carried over a mask change like any unchanged node's (a filter rings on, a delay line keeps its contents).
//            A lane switched out loses its state; switched in again it starts from silence.
//   CONTROLS a per-lane control (a lane cable into a control: a Spread into a Delay Tap's Time) keeps addressing its own
//            lane: lane 5's value is lane 5's whatever lanes 0–4 do. Nothing is narrowed, so no width changes inside.
//   EVERY LANE ON (no setting, or only bits at or above N): nothing is made — the IR without a mask.
//   NO LANE  every lane passes: the module's output is its input; the optimiser removes the module (a bypass).
//   SIDE OUTPUTS and cables that leave a group from a block inside it are not masked (they carry what the inside
//            computes; reading one keeps those lanes computed).
//   LOOPS    the passing lanes connect the module's main input to its main output without a delay, whatever is inside:
//            a feedback cable around a masked Delay Tap gets the automatic z⁻¹ (planWires), and its loop then runs per
//            sample — mask a filter in the loop instead and the Tap's own bound still sub-blocks it.
// The nodes are stateless (ids from the literal pool); the pick of a lane that passes is connected last (finishMasks),
// to whatever ended up driving the module's main input (the chain's signal, the sum of the wires into it; nothing:
// silence). A switched-off module passes every lane already: its mask is not looked at.
// ---- Lane tabs (FD.10 / FD.11 / FD.12; docs/plans/FD.md "FD.11", "FD.12"; pq/document/lanes.h "Lane tabs") ---------
// A value block whose module is on a lane cable (lanes.h laneTabsWidth: N) and that has LANE OFFSETS (params
// "value__l<i>", i < N: lane i's offset from All in knob position) or a LIVE SPREAD (params "value__sp_lo" / "_hi":
// its ends as offsets from All; "_shape", "_seed") plays N values instead of one. It is lowered as a DRIVEN control (a
// site, as a wire or an automation lane makes one: lower.h "Modulation wires"), wired or not:
//     position = clip(d<id>__value + lerp(lo, hi, pack(t 0, …, t N − 1)) + pack(o 0, …, o N − 1), 0, 1)
//       lo / hi = d<id>__value__sp_lo / _hi;  t i = d<id>__value__sp_t<i>               (the spread's term: with one)
//       o i     = d<id>__value__l<i>  (lane i's offset), 0 (none)                          (the offsets': with one)
// (SL.1: on a cable of N stereo lanes the two packs are 2N wide — t i and o i on channels 2i and 2i + 1 — and the
// params stay one per lane: N of each)
// then everything after (the wires' sum, the `curve` atom, the add / units stages) element-wise as for a lane cable into
// the control, which adds on top per lane; the ring shows the first lane. All (d<id>__value, the knob
// position: "@pos") broadcasts over the packs, so a knob turn on All, its automation and its macros move every lane and
// the whole spread by the same amount; the clip is at evaluation only (All to an edge and back gives the lanes' shape
// back). Each offset and each end of a spread is its own runtime param (LoweredParam "dev<id>:value__l<i>@pos",
// "dev<id>:value__sp_lo@pos", declared −1 … 1): a change of one is a param write (the link's applyDeviceParams), never a
// compile, exactly as a knob turn on All; making or removing one is structural (apply.cpp: one recompile). SW-B-09: so
// are the fractions t i = spreadFraction(shape, N, seed, i) (LoweredParam "dev<id>:value__sp_t<i>", lanes.h
// laneSpreadFractionName, declared 0 … 1): a shape or seed change is a Param edit whose new t i the link writes (its
// full param pass), never a compile. Their N param nodes and their pack take the device id's TuningNode slots 0 … 15
// and its SendInput slot 0 (a device id is never a tuning's or a track's), not the literal pool. The curve atom's slot is the control's (CurveSite::held false: the response
// displays evaluate it from the params, per lane, and do not hold it as a driven control). Not applied: a literal block
// (lower.h "Structural value blocks": one value for every lane — ops::setLaneParam / setLaneSpread refuse it), a
// switched-off block, one lowered in another track's patch (an instrument group's remote run), lanes at or above N; a
// block with neither lowers to the IR it always did. Cost: per such block one add per term and one clip on N lanes at
// param rate (a spread: one lerp and N param loads more), plus its curve atom at param rate; nothing per sample. Node
// ids come from the track's literal pool (768 per track, then on from kMorePoolBase): offsets take up to N + 3 per control,
// a spread 4 more (5 alone), beside the site's own few.
// ---- Cut wires (WI.2; docs/plans/RB.md D1) --------------------------------------------------------------------------
// A wire whose signal the compiler refused (type inference blamed it: graph::TypeBlame, engine::UnitTypeFailure) is CUT
// by the playback link: compile state, not document state. A cut wire (LowerOptions::cutWires) is lowered as if it were
// not in the document — the project's other wires, its main paths (a cut main-path link is a path break: mainPath over
// the remaining links) and its IR are exactly those of the project without it — and listed Refused / Type in
// LoweredProject::wires. Without cutWires nothing changes and nothing is spent.
// WIRE ENDS: where each lowered wire (and each main-path link into a block) meets the track patch its value is used in,
// so the link can map a blamed track-patch edge (consumer, source NodeIds) back to wires: `from` is the node whose
// output the connection reads (the source device's output, the wire's own last node, or the sum several wires into one
// input share), `to` the node it feeds (the target device's call). `entity`: the NodeRole::Wire entity whose nodes carry
// the wire's value at its target — its own id, or for a wire into a param the site's (its first wire's id: kWTarget
// slots), so a blame on a site node maps to every wire of that param. BR25.A: a merged lane cable has one on its
// merge ("Lane cables" above).
struct WireEnd {
  WireId wire;
  uint32_t track = 0;          // index into graph.tracks of the patch holding the connection
  uint32_t from = 0, to = 0;   // raw NodeIds in that patch
  uint32_t entity = 0;
};
// The (entity, slot) a NodeId of a lowered patch decodes to (nodeIdFor's inverse; slot < 48: for a wire entity its
// NodeRole::Wire k, for a device 32 + k); false for the fixed nodes below kEntityNodeBase and for what is pooled.
inline bool nodeEntity(uint32_t id, uint32_t& entity, uint32_t& slot) noexcept {
  if (id < kEntityNodeBase || id >= kMorePoolBase) return false;
  if (id >= kTapNodeBase) {  // (NodeRole::Tap: the slots it stands in for)
    entity = (id - kTapNodeBase) / kTapNodeSlots;
    slot = (id - kTapNodeBase) % kTapNodeSlots;
    return true;
  }
  entity = (id - kEntityNodeBase) / kWireNodeSlots;
  slot = (id - kEntityNodeBase) % kWireNodeSlots;
  return true;
}

// A modulated param's ring: the display ring in signal-tap slot `slot` (AQ.8), written by graph track `track`.
struct ModulationTap {
  DeviceId device;
  std::string param;
  uint32_t track = 0;  // index into graph.tracks
  uint32_t slot = 0;   // LowerOptions::ringSlotBase + its curve slot; 0: no ring (no base, or no curve slot)
  // GU.1: what the ring holds — how far the wires move the control, up or down — in knob POSITION (stage 1: Depth
  // wires, Raw wires on a curved control; not clamped), or in the curve's UNITS (stage 2: Raw wires on a linear curve;
  // dB for a dB gain).
  enum class Domain : uint8_t { Position, Curve };
  Domain domain = Domain::Position;
};

// AP.2b: a cable into a note device's param, lowered as an export `port` ("m<wire>") of graph track `track` (also in
// graph.taps: a bus "<track id>:<port>"), whose last value per block the note stage adds to the param.
struct LoweredNoteMod {
  WireId wire;
  uint32_t track = 0;  // index into graph.tracks
  std::string port;
};

struct LoweredParam {
  std::string key;      // "<track id>:<name>"
  uint32_t track = 0;   // index into graph.tracks
  std::string name;     // the param's name in the track patch
  float value = 0.0f;   // current value in the param's unit
  std::optional<ParamRef> ref;
  // GU.1: a driven control's knob (lower.h "Modulation wires"): `value` is its knob POSITION, the `curve` atom maps it
  // (an undriven device param's value is the curve at its position, in the param's units). Automation writes positions
  // into exactly these.
  bool position = false;
};

// GU.1: a driven control's curve (lower.h "Modulation wires"): the CurveSlot its `curve` atom reads (LowerOptions::
// curveSlotOf; 0: none, the atom is then the identity) and the curve to publish into it.
struct CurveSite {
  TrackId track;
  DeviceId device;
  std::string param;
  uint32_t slot = 0;
  dsp::Curve curve;
  // TX.mod-bands: the node (of the patch the control's nodes are lowered in: its NodeId) and output carrying the
  // control's final value — after every stage, what reaches the device's pin; the response displays hold it at the
  // live modulated value (graph::LinearResponse "SET PORTS").
  graph::NodeId value;
  uint16_t valuePort = 0;
  // FD.11: false for a control that is a site only for its lane offsets (lower.h "Lane tabs": no wire, no automation
  // lane): nothing modulates it, so a response display evaluates it from its params (per lane) instead of holding it.
  bool held = true;
};

// A send lowered with an automatic 1-sample delay because it closes a delay-free loop (see the file comment).
struct DelayedSend {
  TrackId from, to;
};

inline constexpr uint32_t kShadowTrackBase = 0x40000000u;  // RT.2: LoweredProject::ownTracks
inline constexpr uint32_t kCapturePosition = 63;           // BR22.Q (a route is at most kMaxTrackDepth + 1 long)
// T6.1: an audio track whose patch reads its Ext. In (`trackInput`), and the device input channels the engine binds to it
// (T6.7).
struct AudioInputBinding {
  TrackId track;
  AudioInput input;
  uint32_t slot = 0;  // RT.2: its `trackInput` slot (the track's clip slot; 0 without one)
};
// The value of an audio track's monitor gate "<id>:monitor" (lower.h "Signal flow": Audio): In 1, Off 0, Auto the arm
// — for Ext. In only. BR.Q (the user's call, QUESTIONS Q347): with an INTERNAL source (`internalSource`: the Audio
// In is a cable — another track, Resampling) Auto never monitors, armed or not: the source already sounds on its own
// track, so only In plays it through this one (the take records either way: `rec` is before the gate).
// T6.7's engine refines Ext. In's Auto with the transport (armed and stopped or recording).
float monitorGate(const Mixer& m, bool internalSource) noexcept;

struct LoweredProject {
  std::vector<std::shared_ptr<const LoweredPatch>> patches;  // per graph track
  std::vector<TrackId> trackIds;                              // per graph track
  graph::ProjectGraph graph;                                  // points into `patches` and LowerOptions::library
  std::vector<LoweredParam> params;
  uint32_t master = 0;                                        // graph index of the master
  std::vector<DelayedSend> delayedSends;
  std::vector<TrackId> withoutSlot;                           // MIDI / audio tracks lowered without notes / clips (no slot)
  std::vector<DeviceId> missingDevices;                       // bypassed: patch not in the library (or not its kind)
  std::vector<WireState> wires;                               // T4.7: every wire of the project, in id order
  std::vector<WireEnd> wireEnds;                              // WI.2: "Cut wires" above
  // MX.19 ("Replicated groups" above): ids at or above replicaBase and below replicaHelperBase are lane copies — of the
  // document entity id % replicaBase (0: nothing replicated); ids from replicaHelperBase are stateless helpers.
  uint32_t replicaBase = 0, replicaHelperBase = 0;
  std::vector<ModulationTap> taps;                            // T4.7: one per modulated param
  std::vector<LoweredNoteMod> noteMods;                       // AP.2b: one per lowered cable into a note-device param
  std::vector<CurveSite> curves;                              // GU.1: one per driven control (its `curve` atom's slot)
  std::vector<AudioInputBinding> audioInputs;                 // T6.1: the audio tracks reading `trackInput`
  // RT.2 (lower.h "Audio In"): the audio tracks recording a cable — bus "<id>:rec" of graph track `track` — and the
  // graph track its source is lowered in (a Resampling shadow for Resampling; graph::kNone: an Inactive cable). BR22.Q:
  // `track` is Resampling's capture track when the recording track does not monitor it (its bus: "<graph id>:rec").
  struct AudioInTap {
    TrackId id;
    uint32_t track = 0;
    uint32_t source = 0xFFFFFFFFu;
  };
  std::vector<AudioInTap> audioInTaps;
  // RT.2: graph tracks [ownTracks, size) are Resampling SHADOWS (a group / the master on the recording track's route,
  // again, without it: "Audio In" above): trackIds names the track each repeats, patches holds the same patch (BR22.Q:
  // or its copy with slots of its own), its ProjectTrack id is kShadowTrackBase | (recording track id << 6) | route
  // position. BR22.Q: and the captures (trackIds: the recording track; position kCapturePosition).
  uint32_t ownTracks = 0;
  std::vector<DeviceId> frozenKeep;  // FZ.1: blocks of frozen tracks lowered from their slot that still run (by id)
  // The combined library graph.library points into when the lowering added patches of its own (the native engines'
  // expansions, block patches LowerOptions::library lacks); null: graph.library is LowerOptions::library.
  std::shared_ptr<const graph::PatchLibrary> userLibrary;
  // Blocks that do not play (a native engine whose expansion failed): `message` says why (`stale` is always false).
  struct DeviceError {
    DeviceId device;
    std::string message;
    bool stale = false;
  };
  std::vector<DeviceError> deviceErrors;
  // TMM.3 ("Meta modules" above): every resource the project's meta instances read (per track, device and path: the
  // slots the link must create or keep, and the data to build them from), and the expansions the graph calls.
  struct MetaResource {
    TrackId track;
    DeviceId device;
    std::string path;
    std::string type;
    meta::ResourceRequest request;
    uint32_t slot = 0;
    // SL.3 ("Replicated groups" above): the lane instance this is the engine's resource of (0: the engine itself, or
    // its first lane). An instance k ≥ 1 names the same `device`, path, type and data; its slot is its own
    // (LowerOptions::metaSlotOf was asked for index | k << 8).
    uint32_t instance = 0;
    // SL.5: the N of the replicated group the engine runs in (0: not replicated). `data` is lane `instance`'s record
    // (lanes.h metaLaneData: its own record, data knobs' lane offsets and spread); the link resolves it the same way
    // after a data edit (no compile).
    uint32_t lanes = 0;
    meta::DataPtr data;  // the instance's (or the type's default)
    std::vector<uint8_t> modulated;  // TMM.8: per param of the type, 1 = modulated (its table must not bake it)
    // (TMM.8-fix: LowerOptions::metaSlotOf is asked for index | variant << 16, meta::Type::tableVariant; `request.index`
    // is the plain index.)
  };
  std::vector<MetaResource> metaResources;
  std::shared_ptr<const MetaPatches> metaPatches;
};

// T4.7: how every wire of `project` is lowered with `library` (the same answer lower() gives, without building the
// graph; the views draw the delayed and inactive ones). In id order. T4.4-fix1: with `devices`, user devices play
// their own patches (a wire to a port an edit removed is Invalid).
std::vector<WireState> wireStates(const Project& project, const graph::PatchLibrary& library);
std::vector<WireState> wireStates(const Project& project, const DeviceLibrary& devices);
// FZ.2: the same as lower() with LowerOptions::frozenSlotOf gives them: the frozen tracks with a slot lowered from their
// render (lower.h "Frozen tracks": their own mixer cables and the cables of blocks not lowered are Inactive). The playback
// link reports these (ProjectLink::wireStates). Unset or no frozen track with a slot: the plain answer.
std::vector<WireState> wireStates(const Project& project, const DeviceLibrary& devices,
                                  const std::function<uint32_t(TrackId)>& frozenSlotOf);
// VS.53: what is replaced by the renders that play now (the frozen tracks with a slot): their blocks that do not run, and the cables
// that carry nothing then. By id; empty when none plays. For a view, which can so draw them whatever lowering it has.
struct FrozenParts {
  std::vector<DeviceId> blocks;
  std::vector<WireId> cables;
  bool operator==(const FrozenParts&) const = default;
};
FrozenParts frozenParts(const Project& project, const std::function<uint32_t(TrackId)>& frozenSlotOf);
// VS.53: whether every track of `low` that was lowered from its render (none: all live) still plays that slot. O(tracks).
bool playsTheseRenders(const LoweredProject& low, const std::function<uint32_t(TrackId)>& frozenSlotOf);

// ---- Control curves (GU.1; docs/plans/GU.md "Curves"; model.h ControlCurve; pq/dsp/curve.h) ------------------------
// The curve a param's declaration gives: its range ([lo..hi]; none: [min(0, default), max(1, default)]), its @curve
// preset (`linear`; `octave` — or its old name `exp` — with lo > 0; `exponential` / `logarithmic` [, k]; `exp0`, k:
// exponential from exactly lo, the Phase accumulator's frequency), its unit (@unit or the literals': a dB gain with a
// positive floor is a curve in dB with the DbToGain output; Hz, s, %, cents the readout), @steps (step 1), a bool (0 …
// 1, step 1), @wrap (CurveMode::Wrap), @signed (CurveMode::Signed). What every param of the patch language plays unless
// its device stores another (Device::curves).
using graph::declaredCurve;  // dsp::Curve declaredCurve(const graph::ParamDecl&): pq/graph/param_curve.h
// The curve `device` plays for its param `param` declared by `decl`: its own (Device::curves), else the declared one.
dsp::Curve controlCurve(const Device& device, std::string_view param, const graph::ParamDecl& decl) noexcept;
// The knob position of `device`'s param: the stored one, else the declared default's through the DECLARED curve
// (dsp::curvePosition; a curve edit keeps the knob where it is). FD.11: a lane's param ("value__l3") is the lane's
// OFFSET from All (lanes.h "Lane tabs"), 0 when it has none; FD.12: so is a spread's ("value__sp_lo").
double paramPosition(const Device& device, std::string_view param, const graph::ParamDecl& decl) noexcept;
// FD.3: RANGED VALUE BLOCKS (model.h kValueRangedSetting, rangedValueBlock). An UNDRIVEN value block's `value` is a
// runtime param the patch `Value` declares without a range (its curve may run anywhere), so the compiler knows nothing
// of what it holds. A ranged one that nothing drives (no lowered wire into it, no automation lane) and that is no
// literal is lowered instead as a ROOT param of the track patch — the same name d<id>__value, so lowerParams writes it
// as before — declared [curve.min .. curve.max] (its default curve.min, SW-B-06: never the knob's value) and connected to the block's call (NodeRole::Device slot 8). The engine
// clamps a runtime param to its declared range, so the range holds whatever is written; a curve edit of the block is a
// structural change (apply: SetParamCurve), so the declaration never lags the curve. Driven, it is the `curve` atom as
// any control (no compile-time range: QUESTIONS Q?-FD.1-b); inside an instrument group lowered in its host's patch
// (remote) it stays unranged. Nothing changes for a block without the setting.
// The param's value in its units: controlCurve at paramPosition (an undriven control's runtime value).
double paramValue(const Device& device, std::string_view param, const graph::ParamDecl& decl) noexcept;
// GU.f4: STRUCTURAL VALUE BLOCKS. A value block whose control is stepped (its curve's step > 0: a menu, a switch) or a
// constant (min == max: a preset's number, such as the 1 in `type − 1` of a menu's mux chain), that
// nothing drives (no wire into it, no automation lane on it) and whose output reaches a choice — a mux / demux `index`
// or a select `cond`, directly or through atom blocks — lowers as the LITERAL of its value instead of a runtime param
// (AU.dsp, RB-DY H4: an undriven CONSTANT does wherever its output goes: its knob cannot move it, the optimiser folds
// it, and the sleep plan's ranges know its value),
// so the optimiser folds the choice and dead-codes the branches not taken (a Saturator computes its one curve, an LFO
// its one shape). Its value is then structural: SetDeviceParam on it (and a curve edit that makes or unmakes one) is a
// kChangeStructural edit that recompiles, and lowerParams lists no runtime param for it. Same answer for `project` and
// for the project as lowered (main-path links never reach an index input).
// EQ.3: two more structural uses of such blocks —
//   CONST INPUTS  a stepped / constant value block wired straight into an atom block's `real const` input (the svf's
//                 mode and stages from a band's Type and Stages) sets that input to its knob value: a literal at the
//                 call, as a setting (a setting of the same name is then ignored). The block is structural even when
//                 driven: a wire into it or an automation lane on it is IGNORED by the const input (it still drives the
//                 block's output wherever else that goes); lowersAsLiteral says true either way. A wire into a const
//                 input from anything else stays Invalid (left out: the input keeps its setting or default).
//   LITERAL MUX   a mux block whose `index` is one wire from a literal block and whose picked input is one wire lowers
//                 as that wire: the wires out of the mux start at the picked source (the mux block stays, unread). The
//                 choice is made before type inference, so each branch keeps its own width (the EQ's matrix: the
//                 stereo In in Stereo mode, a mono channel in L/R and M/S).
// LF.1: an OFF-AT-ZERO block (model.h kValueOffAtZeroSetting), continuous, is such a literal only while it gives 0.
//   ZERO PRODUCT  such a block wired straight into a mul block's `a` or `b` (one plain wire there) is one too: at 0 the
//                 product lowers as that 0 (its wires start at the block; a depth cable out of it keeps the product), so
//                 what is multiplied is not compiled where nothing else reads it (the Wavetable Synth's LFOs at Depth 0,
//                 the Operator's operators at Level 0).
bool lowersAsLiteral(const Project& project, const Device& device);
// OPT H2: that is asked of one block at every step of its knob, so it looks along that block's cables only. The lowering asks it of all
// of them, by an index of the project: every block it is true of that way, and how many of those indexes this thread has made (tests).
std::vector<DeviceId> blocksLoweringAsLiteral(const Project& project);
uint64_t literalIndexesMade() noexcept;
// The knob curve menus' presets (the "Knob Curve" submenus; the patch language's names): the curves `declared` can
// switch to, in menu order — Octave (min > 0 and not a dB gain, or a declared exp0 curve, which it keeps), Exponential,
// Logarithmic, Linear; none for a stepped or empty range. curveWithPreset builds one over the declared range, unit,
// step, mode and output (a dB gain stays in dB); the declared preset gives the declared curve itself.
std::vector<dsp::CurvePreset> curvePresets(const dsp::Curve& declared);
dsp::Curve curveWithPreset(const dsp::Curve& declared, dsp::CurvePreset preset) noexcept;
// Whether a Raw wire into a control on `curve` adds in its units (a linear curve) rather than in position.
inline bool addsInUnits(const dsp::Curve& curve) noexcept { return dsp::curveIsLinear(curve); }
// MX.5 (user 2026-12-06: Env modulating the Math module's B "explodes in volume, assumedly bc its normalized to go up to
// 20k"): whether a DEPTH wire into a control on `curve` adds in its UNITS — depth 1 (100 %) = ±1 unit × the normalised
// source — rather than in knob travel. True for a NUMBER curve: the VCA preset (dsp::CurvePreset::Vca: a fine ±1 zone
// out to ±20000, the VCA's gain, the Math module's A / B), whose range is a typed number's, not a knob's travel: 50 % of
// it is ±10000. The ring is then in the curve's units (ModulationTap::Domain::Curve), as a Raw wire's on a linear curve.
inline bool depthInUnits(const dsp::Curve& curve) noexcept { return curve.preset == dsp::CurvePreset::Vca; }
// The document's side: whether Depth wire `w`'s target control has such a curve (its own curve, Device::curves: every
// value block's, and any knob whose curve the user set; a declared one is a knob's travel).
bool depthInUnits(const Project& p, const Wire& w);
// The declaration of real param `param` of `patch` (null: none, or a bool).
const graph::ParamDecl* findParamDecl(const graph::Patch& patch, std::string_view param) noexcept;
// The declaration of any param `param` of `patch` (bools too; null: none).
const graph::ParamDecl* findAnyParamDecl(const graph::Patch& patch, std::string_view param) noexcept;

// ---- Note devices (AP.2; docs/plans/AP.md "Where it sits"; pq/document/note_devices.h) -------------------------------
// A note device (the arpeggiator) is not in the graph. Every lowering (lower, lowerParams, wireStates) first DISSOLVES
// the project's note devices (note_devices.h dissolveNoteDevices: the wire out of a note device's main output starts
// where the wire into its main input started), so the instrument after an arpeggiator reads the note source exactly as
// without it, and a track with note devices compiles to the same IR as without them (a note device added, removed,
// moved or switched off never recompiles its unit's graph). Wire states: the wire into a note device plays as the
// wire it was joined into. AP.2b (QUESTIONS Q?-AP.2-a): a CABLE INTO A RUNTIME (non-bool) PARAM of a note device
// plays at param rate, one block late: its source's first channel (reduced over voices by the wire's reducer, as into
// any global target) is exported on its own track as m<wire> (LoweredProject::noteMods, graph.taps: a bus), the
// program stores that bus's last sample of every block as a BUS VALUE (ProjectLayout::busValue, an index the playback
// link keeps per wire), and the stage adds it to the param's value (a Raw wire, in the param's units:
// value = min + position · (max − min) + Σ sources, then clamped / rounded like the param) at its next block start
// (ArpStage::Mapping::add, NoteStageBlock::mods). It never closes a cycle (the stage reads the previous block). Its
// other wires (into a structural setting, a bool, a second input) stay Inactive.
// Its runtime params are project params all the same: LoweredProject::params / lowerParams list each as its knob
// POSITION ("dev<id>:<name>@pos", position true; `track` graph::kNone: no track patch links it), so automation, a knob
// drag and a type-in write their slot without a compile. What plays them is the track's NOTE CHAIN:
//   lowerNoteChains   per active MIDI track whose main path's notes reach active note devices (chainStages: in Notes,
//                     in signal order), those devices — each its type, its params' current values (the structural ones
//                     are fixed in the stage) and its runtime params' keys with the line from position to value
//                     (value = offset + scale · position: the declared linear curve) — and its DEGREE TABLES (the
//                     track tuning's, effectiveTuning, and AP.8a one per tuning node its clips follow; each as cents of
//                     each degree within one equave, the equave and the reference Hz; a tuning that does not build:
//                     none, the stage's 12-EDO). A track without one is not listed.
// The playback link builds an engine::NoteStageChain from each (pq/engine/arp.h ArpStage: fixed params + mapping) and
// publishes it to the track's event slot (Engine::setNoteStages) when its structure changed (sameStructure: everything
// but the runtime params' current values and the degree table), null for a track whose chain went away; a new degree
// table alone goes to the running stages (engine::ArpTableMailbox: the pattern keeps its place), and a republished
// chain's matching stages adopt the old ones' running state (NoteStageChain::takeOver). Library-free;
// O(tracks + blocks).
// DR.3: a DRUM SEQUENCER stage (pq/engine/drum_seq.h) also carries its IMAGE (LoweredNoteStage::drum, doc::
// drumSeqImage in drum_kit.h): the track's groove sections as step figures and the pad keys of the kit after it
// (drumRoleKeys). Like the degree tables it is not structure: the link hands a changed one to the running stage
// (engine::DrumSeqMailbox), which plays it from the next bar.
// AP.8b (review L7): the engine stage a note device type plays as (NoteDeviceType::stage).
enum class NoteStageKind : uint8_t { Arpeggiator, DrumSequencer };
struct LoweredNoteStage {
  DeviceId device;
  std::string type;            // the NoteDeviceType id ("arpeggiator")
  NoteStageKind kind{};        // its type's stage
  std::shared_ptr<const engine::DrumSeqImage> drum;  // DR.3: DrumSequencer only (never null there)
  std::vector<double> values;  // per param of the type (its spec order = the engine's param ids): its value now
  struct Slot {
    uint32_t param = 0;  // the param's index in the type
    std::string key;     // its project param ("dev<id>:<name>@pos": a knob position)
    float scale = 1.0f, offset = 0.0f;  // value = offset + scale · arpTaper(taper, position)
    float taper = 0.0f;                 // AP.11: NoteParamSpec::taper (0: linear)
    std::vector<WireId> mods;           // AP.2b: the cables into it (LoweredProject::noteMods), in id order
  };
  std::vector<Slot> runtime;
};
// A degree table (engine::ArpDegreeTable): cents of each degree within equave 0 above the reference (cents[0]: degree
// 0's), the equave in cents, the reference Hz — degree D sounds referenceHz · 2^((q · equave + cents[D − q · N]) /
// 1200). Empty cents: none (the stage's 12-EDO).
struct NoteDegreeTable {
  std::vector<double> cents;
  double equaveCents = 1200.0;
  double referenceHz = 0.0;
  friend bool operator==(const NoteDegreeTable&, const NoteDegreeTable&) = default;
};
struct LoweredNoteChain {
  TrackId track;
  std::vector<LoweredNoteStage> stages;  // in signal order (never empty)
  // AP.8a (review H4): the degree tables its notes step in — `trackTable`: the track tuning's (notes that follow no tuning
  // node: static pitches); nodes[i]: the table of signals[i], the (i + 1)th tuning node of the track patch
  // (trackTuningSignals: the track-level one, then the clips' own tunings), which a note following it names as its
  // voice.tuning. So a clip with its own tuning steps in its degrees.
  NoteDegreeTable trackTable;
  std::vector<NoteDegreeTable> nodes;
  TuningId tuning;                // AP.2b: the track's main tuning (`trackTable`'s)
  std::vector<TuningId> signals;  // AP.8a: `nodes`' tunings. The playback link takes each table from the definition
                                  // its tuning node plays statically (a live drag moves the node, not static pitches)
  // Everything but the runtime params' current values and the degree tables (AP.2b: a tuning edit hands the running
  // stages the new tables, ArpTableMailbox; it never republishes the chain).
  bool sameStructure(const LoweredNoteChain& o) const noexcept;
  bool sameTable(const LoweredNoteChain& o) const noexcept { return trackTable == o.trackTable && nodes == o.nodes; }
  // DR.3: stage `i`'s drum image equals o's (true for a stage without one). Call when sameStructure(o).
  bool sameDrum(const LoweredNoteChain& o, size_t i) const noexcept;
};
std::vector<LoweredNoteChain> lowerNoteChains(const Project& project);
// AP.2b: the degree table of `def`; false: it does not build.
bool noteDegreeTable(const TuningDef& def, NoteDegreeTable& out);

// ---- Frozen tracks (FZ.1; docs/plans/RB.md D2; model.h "Frozen tracks") --------------------------------------------
// A frozen MIDI or audio track whose render is ready (LowerOptions::frozenSlotOf gives a slot; it is active, and not a
// captureOwn track) is lowered from the project with its circuit replaced by the render:
//   mixer     x = clipPlayer(slot) (its channel 0 when LowerOptions::frozenMono says the render is mono) + Σ the
//             cables from OTHER tracks into its mixer (in id order, as before); its own
//             contribution — the main path's end and every cable into its mixer from its own blocks or source — is the
//             render, so those cables are not lowered (not doubled). Then its mixer as every track's (volume, pan,
//             sends, mute, routing: live). PDC follows from the graph.
//   kept      its blocks whose output still reaches ANOTHER track (frozenKeep: through cables, transitively — a block
//             feeding a kept one is kept; a group's In and Out sides apart; a kept member keeps its enclosing groups, so
//             it runs per note as before) keep running with every cable among them and from other tracks into them;
//             a cable from another track's notes source into them, a voice context of another track played by its
//             notes (its source is then kept: its notes stay lowered) included.
//   the rest  not lowered (0 CPU: no call, no params, no meta resources); a cable with an end on a block that is not
//             lowered, and its own mixer cables, are Inactive in LoweredProject::wires. Its device lanes drive nothing
//             (their blocks are not in the graph, as a deactivated block's). Its notes play only when a kept block or
//             another track reads them (else the track has no voices and no event slot); an audio track's own clips
//             and input only when its source still reaches another track (else no clip player and no `track.in`).
// Without a slot (render not ready, or frozenSlotOf unset) the track lowers exactly as unfrozen (the same IR); a project
// without frozen tracks costs one walk over its tracks when frozenSlotOf is set, nothing when it is not.
// CAPTURE (captureOwn): the mixer sums the track's own contribution first and exports it as `export own` (NodeId
// fixed), then adds the cables from other tracks; without captureOwn the sum keeps its id order (the playback IR).
// FZ.2: the export is a bus of the graph (ProjectGraph::taps, "<id>:own"), which the freeze render captures.
// FZ.5: the cables the bus nodes stand for ("Bus nodes" above): one per Send X / Return X block that is on and names an
// active return, made as the lowering makes them and never stored. Whoever asks what a track hears or feeds adds these.
WireVec busCables(const Project& p);
struct FrozenKeep {
  std::vector<DeviceId> blocks;  // the track's blocks that keep running (list order)
  bool source = false;           // its own source (notes, clips, input) still feeds another track
};
// What of frozen track `t` keeps running (library-free: cables only). O(wires + its blocks); a Send X block that is on
// and names a live return counts as a cable to another track (FZ.5: O(the project's blocks) when `t` has one).
FrozenKeep frozenKeep(const Project& p, const Track& t);

// Errors: no master, no library, an entity id too large for nodeIdFor, more setting constants in one track than the
// pool holds. `previous` (optional): patches with equal IR are shared from it.
Result<LoweredProject> lower(const Project& project, const LowerOptions& options,
                             const LoweredProject* previous = nullptr);

// Every lowered param of a snapshot (keys, names, current values) without lowering the graph: the paramOnly fast
// path (O(tracks + sends): solo changes other tracks' gates). `track` is the index the track would have in lower().
// `tuningNodes`: as lower() with LowerOptions::tuningTableOf set (the tuning node params are included). `library`:
// the device library lower() used (device params are included only with it; T4.1).
std::vector<LoweredParam> lowerParams(const Project& project, bool tuningNodes = false,
                                      const graph::PatchLibrary* library = nullptr);
// T4.4-fix1: the same with user devices resolved through `devices` (its library()). VS.19: `soloed`: AudibilityOptions::soloed.
std::vector<LoweredParam> lowerParams(const Project& project, bool tuningNodes, const DeviceLibrary& devices,
                                      const std::vector<TrackId>* soloed = nullptr);

// VS.27: the CABLE PLAN of a project: what lowerParams and wireStates both work out first (each track's main path, the circuits of its
// blocks, the voice contexts, which cables lower and how) and nearly all of what either costs: 15 ms at 4,000 blocks. Whoever
// holds a snapshot keeps one (CablePlans) for all who ask about it (the playback link, the cable layer). Made on any thread, used
// by one at a time; it holds its project's parts, so what it points at stays.
// It outlives an edit that changes nothing it was made from: `serves`. That is by comparison, not by the kind of the edit: the two
// projects are equal in everything but the numbers of the mixers that a param carries (volume, pan, mute, solo, arm, the levels of
// the sends that are stored) and the values of the tunings (a drag of a generator, a reference ...), as long as each keeps its signal.
// Those it does not have: params and liveParams read them from the project they are given.
class CablePlan {
public:
  CablePlan(const Project& project, const DeviceLibrary& devices);
  ~CablePlan();
  CablePlan(const CablePlan&) = delete;
  CablePlan& operator=(const CablePlan&) = delete;
  bool serves(const Project& project) const;
  // lowerParams(project, true, devices, soloed) of a project it serves, ...
  std::vector<LoweredParam> params(const Project& project, const std::vector<TrackId>* soloed = nullptr) const;
  // ... those of the mixers and tunings alone (what an edit that it outlives can move) ...
  std::vector<LoweredParam> liveParams(const Project& project, const std::vector<TrackId>* soloed = nullptr) const;
  // ... and wireStates(project, devices).
  const std::vector<WireState>& wireStates() const noexcept;
  // SS.8b: what else it worked out on the way, for a project that is made of the very same parts (null: it is another one, or the plan first
  // took something out of it or put something in: note devices, bus and Audio In cables, stereo copies of groups): laneWidths(project)
  // and voiceContexts(project), which points into `project`. A view that has just lowered it need not walk the song for them again.
  const LaneWidths* laneWidths(const Project& project) const noexcept;
  const VoiceContexts* voiceContexts(const Project& project) const noexcept;

private:
  friend Result<LoweredProject> lower(const Project&, const LowerOptions&, const LoweredProject*, const CablePlan*);
  struct Impl;
  std::unique_ptr<const Impl> impl_;
};
// ... and lower(), given a plan (null: none): it takes the plan's work when it is of this very project and the options ask for nothing
// of the caller's own (cut or frozen parts, tables, slots): the lowering of a view. The result is the same.
Result<LoweredProject> lower(const Project& project, const LowerOptions& options, const LoweredProject* previous, const CablePlan* plan);
// A view's options (a circuit): the library, and nothing of a player's.
LowerOptions viewLowerOptions(const DeviceLibrary* devices);
// How many plans this thread has made, and taken apart: tests count them.
uint64_t cablePlansMade() noexcept;
uint64_t cablePlansFreed() noexcept;
// OPT H1: whether an edit `c` from `before` to `after` leaves every param what it was, and which there are, but for those of the mixers and
// tunings (CablePlan::liveParams of a plan of either project gives them for `after`) and the ones `c.params` names of blocks and cables,
// each its own new value. It is asked of the edit, not by comparison as `serves`: a note, a name, a knob or a depth makes another project
// that no plan of before serves. False in doubt.
bool paramsStayBut(const Project& before, const Project& after, const ChangeSet& c);
// The plan of the project asked about last: the same object while it serves.
class CablePlans {
public:
  std::shared_ptr<const CablePlan> of(const Project& project, const DeviceLibrary& devices);
  // One that is there already (made on another thread): of() gives it out for as long as it serves. Gives back the one before it: the
  // last who lets go of a plan takes it apart (1 to 2 ms at 4,000 blocks), and that need not be the thread it is replaced on.
  std::shared_ptr<const CablePlan> take(std::shared_ptr<const CablePlan> plan, const DeviceLibrary& devices);
  const CablePlan* last() const noexcept { return last_.get(); }  // (null: none made)

private:
  std::shared_ptr<const CablePlan> last_;
  const DeviceLibrary* devices_ = nullptr;
};

// What, besides structural changes, decides the lowered graph: the sends that are lowered only while stored (return
// → return sends, sends that close a loop) and which of them are delayed. A send level edit that changes this key
// (a return's send to another return turned up from −∞, or back) needs a compile (the link compares it on every
// Param change). BR22.M: and the audio tracks that hear an Audio In cable (Monitor In). BR22.Q: and the armed ones on
// Resampling (resampleShadows).
std::vector<uint64_t> conditionalSendsKey(const Project& project);
// The sends lower() gives an automatic 1-sample delay (LoweredProject::delayedSends), without lowering the graph.
std::vector<DelayedSend> delayedSends(const Project& project);

// The key of a document param, or "" for params that are not lowered (solo: derived into the gates; a device param,
// whose key needs its name: the lane form below). T4.18: a wire's "wire<id>:amount".
std::string paramKey(const ParamRef& ref);
// T4.18: the key an automation lane drives: paramKey(lane.param), and a device param's "dev<id>:<paramName>" (a key the
// lowered patch declares while the param is a runtime param of its own).
std::string paramKey(const AutomationLane& lane);
// GU.1: the key a DRIVEN control's knob position has ("dev<id>:<name>@pos": LoweredParam::position), apart from the
// undriven value's, so an image built before a control became driven (or after it stopped) never reads the other
// meaning; an automation lane on a device param drives that key (paramKey(project, lane)).
inline constexpr std::string_view kPositionKeySuffix = "@pos";
std::string paramKey(const Project& project, const AutomationLane& lane);
std::string paramKey(const Device* device, const AutomationLane& lane);  // the same: `device` is the lane's (null: gone, or no device's lane)

// The main tuning of a MIDI track's track-level effective tuning (effectiveTuningRef without a clip) when that is a
// main tuning with a linear form (hasTuningSignal); invalid otherwise.
TuningId trackTuningSignal(const Project& project, const TrackPath& path) noexcept;
// T2.6-fix3 (M3 review H4a): the tuning signals a MIDI track's clips follow, one tuning node each, in node order:
// the track-level one (trackTuningSignal) first, then the main tunings with a signal that clips override to, by
// tuning id. A note following signal t is voice.tuning = tuningNodeIndex(signals, t) (1-based; 0: none).
std::vector<TuningId> trackTuningSignals(const Project& project, const TrackPath& path);
uint32_t tuningNodeIndex(std::span<const TuningId> signals, TuningId tuning) noexcept;

}  // namespace pq::doc
