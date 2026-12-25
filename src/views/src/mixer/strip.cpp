// MixerStrip (T3.10): one track's mixer controls in the header layout (arrangement) or the vertical layout (mixer
// view); and the MixerController the strips share (edits, gestures, labels, menus, meter polling).

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "../common/paint.h"
#include "../common/render_mark.h"
#include "../common/selected_track.h"
#include "internal.h"
#include "pq/document/audio_in.h"
#include "pq/views/devices/knob_curve_menu.h"
#include "pq/views/mixer/audio_from.h"
#include "pq/views/prefs/audio_prefs.h"
#include "pq/document/edit_tracks.h"

namespace pq::views {

using namespace pq::ui;
namespace mm = mixer_metrics;
using mixer::Chooser;
using mixer::LiveBox;
using mixer::LiveToggle;
using mixer::TrackTuningChip;

// --- MixerController --------------------------------------------------------------------------------------------------

bool MixerController::apply(const doc::ops::EditResult& e, std::string_view what) {
  if (!e) {
    ctx.setStatus(std::string(what) + ": " + e.error().message);
    return false;
  }
  if (e->empty()) return false;
  if (Status s = ctx.store().dispatch(e->command); !s) {
    ctx.setStatus(std::string(what) + ": " + s.error().message);
    return false;
  }
  return true;
}

void MixerController::beginGesture(std::string_view label) {
  if (gesture_ || ctx.store().inGesture()) return;
  gesture_ = ctx.store().beginGesture(std::string(label)).ok();
}

void MixerController::change(const doc::Command& c) {
  if (Status s = ctx.store().dispatch(c); !s) ctx.setStatus(s.error().message);
}

void MixerController::endGesture() {
  if (!gesture_) return;
  gesture_ = false;
  (void)ctx.store().commitGesture();
}

void MixerController::cancelGesture() {
  if (!gesture_) return;
  gesture_ = false;
  (void)ctx.store().cancelGesture();  // the document goes back to the gesture's base: no history entry
}

void MixerController::activatorClicked(doc::TrackId id) {
  std::vector<doc::TrackId> tracks;
  if (selectedTracks) tracks = selectedTracks();
  if (std::find(tracks.begin(), tracks.end(), id) == tracks.end()) tracks = {id};
  (void)apply(doc::ops::toggleTracksMute(*ctx.doc(), tracks), "Track Activator");
}

std::string_view MixerController::activatorLabel(const doc::Snapshot& s, doc::TrackId id) {
  if (s != labelsFor_) {
    labelsFor_ = s;
    labels_.clear();
    uint32_t n = 0;
    struct Walk {
      std::vector<std::pair<uint32_t, std::string>>& out;
      uint32_t& n;
      void operator()(const std::vector<doc::TrackPtr>& list) {
        for (const doc::TrackPtr& t : list) {
          out.emplace_back(t->id.value, std::to_string(++n));
          (*this)(t->children);
        }
      }
    } walk{labels_, n};
    walk(s->tracks);
    for (size_t i = 0; i < s->returns.size(); ++i) {
      std::string l;
      for (size_t k = i + 1; k > 0; k = (k - 1) / 26) l.insert(l.begin(), static_cast<char>('A' + (k - 1) % 26));
      labels_.emplace_back(s->returns[i]->id.value, std::move(l));
    }
    std::sort(labels_.begin(), labels_.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  }
  const auto it = std::lower_bound(labels_.begin(), labels_.end(), id.value, [](const auto& e, uint32_t v) { return e.first < v; });
  return (it != labels_.end() && it->first == id.value) ? std::string_view(it->second) : std::string_view{};
}

void MixerController::openOutputMenu(Widget& chooser, doc::TrackId id) {
  const doc::Project& p = *ctx.doc();
  const auto path = doc::findTrack(p, id);
  if (!path) return;
  const doc::Track& t = doc::trackAt(p, *path);
  const doc::Track* parent = path->list == doc::TrackList::Main ? doc::parentOf(p, *path) : nullptr;
  // Groups the track may feed: not itself, not one of its own descendants (a cycle).
  std::vector<const doc::Track*> groups;
  struct Walk {
    std::vector<const doc::Track*>& out;
    doc::TrackId self;
    void operator()(const std::vector<doc::TrackPtr>& list) {
      for (const doc::TrackPtr& g : list) {
        if (g->id == self) continue;  // skips its subtree too
        if (g->kind == doc::TrackKind::Group) out.push_back(g.get());
        (*this)(g->children);
      }
    }
  } walk{groups, id};
  if (t.kind != doc::TrackKind::Return) walk(p.tracks);
  ViewContext* c = &ctx;
  auto route = [c, id](doc::Output o) {
    return [c, id, o] {
      if (Status s = c->store().dispatch(doc::SetTrackOutput{id, o}); !s) c->setStatus("Output: " + s.error().message);
    };
  };
  const doc::Output cur = t.mixer.output;
  // What each item stores: the default (parent group / master) is kept as Default.
  auto outFor = [&](const doc::Track* g) {
    if (g == parent) return doc::Output{};
    if (!g) return parent ? doc::Output{doc::OutputKind::Master, {}} : doc::Output{};
    return doc::Output{doc::OutputKind::Track, g->id};
  };
  auto isCurrent = [&](const doc::Track* g) {
    if (cur.kind == doc::OutputKind::Default) return g == parent;
    if (cur.kind == doc::OutputKind::Master) return g == nullptr;
    return cur.kind == doc::OutputKind::Track && g && g->id == cur.track;
  };
  std::vector<MenuItem> items;
  MenuItem master = MenuItem::item("Master", route(outFor(nullptr)));
  master.checked = isCurrent(nullptr);
  items.push_back(std::move(master));
  for (const doc::Track* g : groups) {
    MenuItem m = MenuItem::item(g->name, route(outFor(g)));
    m.checked = isCurrent(g);
    items.push_back(std::move(m));
  }
  items.push_back(MenuItem::sep());
  MenuItem none = MenuItem::item("Sends Only", route(doc::Output{doc::OutputKind::None, {}}));
  none.checked = cur.kind == doc::OutputKind::None;
  items.push_back(std::move(none));
  if (Menu* m = openContextMenu(chooser, {static_cast<float>(chooser.rect().x), static_cast<float>(chooser.rect().bottom())}, std::move(items)))
    m->setMinWidthPx(chooser.rect().w);
}

// ---- T6.4: the input section (MIDI tracks, mixer view) -----------------------------------------------------------------

namespace {
Menu* openUnder(Widget& chooser, std::vector<MenuItem> items) {
  Menu* m = openContextMenu(chooser, {static_cast<float>(chooser.rect().x), static_cast<float>(chooser.rect().bottom())},
                            std::move(items));
  if (m) m->setMinWidthPx(chooser.rect().w);
  return m;
}
}  // namespace

void MixerController::openMidiInMenu(Widget& chooser, doc::TrackId id) {
  const doc::Track* t = doc::findTrackPtr(*ctx.doc(), id);
  if (!t) return;
  const doc::MidiInput cur = t->mixer.midiIn;
  ViewContext* c = &ctx;
  auto pick = [c, id, cur](doc::MidiInputKind kind, std::string port) {
    return [c, id, cur, kind, port] {
      doc::MidiInput in{kind, kind == doc::MidiInputKind::Port ? port : std::string(), cur.channel};
      if (Status s = c->store().dispatch(doc::SetTrackMidiInput{id, in}); !s) c->setStatus("MIDI From: " + s.error().message);
    };
  };
  std::vector<MenuItem> items;
  MenuItem all = MenuItem::item("All Ins", pick(doc::MidiInputKind::All, {}));
  all.checked = cur.kind == doc::MidiInputKind::All;
  items.push_back(std::move(all));
  std::vector<std::string> ports{std::string(doc::kComputerKeyboardPort)};
  if (AudioPrefsPort* prefs = ctx.audioPrefs())
    for (const MidiPortEntry& m : prefs->midiInputs())
      if (m.track) ports.push_back(m.name);
  if (cur.kind == doc::MidiInputKind::Port && std::find(ports.begin(), ports.end(), cur.port) == ports.end())
    ports.push_back(cur.port);  // a port that is not connected now stays visible (and chosen)
  for (const std::string& name : ports) {
    MenuItem m = MenuItem::item(name, pick(doc::MidiInputKind::Port, name));
    m.checked = cur.kind == doc::MidiInputKind::Port && cur.port == name;
    items.push_back(std::move(m));
  }
  items.push_back(MenuItem::sep());
  MenuItem none = MenuItem::item("No Input", pick(doc::MidiInputKind::None, {}));
  none.checked = cur.kind == doc::MidiInputKind::None;
  items.push_back(std::move(none));
  (void)openUnder(chooser, std::move(items));
}

void MixerController::openChannelMenu(Widget& chooser, doc::TrackId id) {
  const doc::Track* t = doc::findTrackPtr(*ctx.doc(), id);
  if (!t) return;
  const doc::MidiInput cur = t->mixer.midiIn;
  ViewContext* c = &ctx;
  std::vector<MenuItem> items;
  for (uint8_t ch = 0; ch <= 16; ++ch) {
    doc::MidiInput in = cur;
    in.channel = ch;
    MenuItem m = MenuItem::item(ch == 0 ? std::string("All Channels") : "Channel " + std::to_string(ch), [c, id, in] {
      if (Status s = c->store().dispatch(doc::SetTrackMidiInput{id, in}); !s) c->setStatus("MIDI channel: " + s.error().message);
    });
    m.checked = cur.channel == ch;
    items.push_back(std::move(m));
  }
  (void)openUnder(chooser, std::move(items));
}

void MixerController::openNoteInputMenu(Widget& chooser, doc::TrackId id) {
  const doc::Track* t = doc::findTrackPtr(*ctx.doc(), id);
  if (!t) return;
  const doc::NoteInput cur = t->noteInput;
  ViewContext* c = &ctx;
  auto set = [c, id](doc::NoteInput in) {
    return [c, id, in] {
      if (Status s = c->store().dispatch(doc::SetNoteInput{id, in}); !s) c->setStatus("Note input: " + s.error().message);
    };
  };
  std::vector<MenuItem> items;
  doc::NoteInput keys = cur, hz = cur;
  keys.mode = doc::NoteInputMode::Keys;
  hz.mode = doc::NoteInputMode::Hz;
  MenuItem k = MenuItem::item("Keys (degrees of the tuning)", set(keys));
  k.checked = cur.mode == doc::NoteInputMode::Keys;
  items.push_back(std::move(k));
  MenuItem h = MenuItem::item("Hz (raw pitch)", set(hz));
  h.checked = cur.mode == doc::NoteInputMode::Hz;
  items.push_back(std::move(h));
  items.push_back(MenuItem::sep());
  const std::pair<doc::InputKeyMap, const char*> maps[] = {
      {doc::InputKeyMap::Tuning, "Key map: the tuning's (.kbm, else consecutive)"},
      {doc::InputKeyMap::Consecutive, "Key map: consecutive degrees"},
      {doc::InputKeyMap::TwelveTetNearest, "Key map: nearest to 12-TET"},
      {doc::InputKeyMap::TwelveTetHz, "Key map: 12-TET Hz (A4 = 440)"}};
  for (const auto& [map, label] : maps) {
    doc::NoteInput in = cur;
    in.keyMap = map;
    MenuItem m = MenuItem::item(label, set(in));
    m.checked = cur.keyMap == map;
    items.push_back(std::move(m));
  }
  (void)openUnder(chooser, std::move(items));
}

void MixerController::openMonitorMenu(Widget& chooser, doc::TrackId id) {
  const doc::Track* t = doc::findTrackPtr(*ctx.doc(), id);
  if (!t) return;
  ViewContext* c = &ctx;
  std::vector<MenuItem> items;
  for (const doc::MonitorMode m : {doc::MonitorMode::In, doc::MonitorMode::Auto, doc::MonitorMode::Off}) {
    // BR.Q: Auto monitors Ext. In while armed; a track / Resampling source is never played through under Auto.
    const bool internal = t->kind == doc::TrackKind::Audio && ctx.audioInWire(id) != nullptr;
    const char* label = m == doc::MonitorMode::In ? "Monitor In (always)"
                        : m == doc::MonitorMode::Auto ? (internal ? "Monitor Auto (off: records silently)" : "Monitor Auto (while armed)")
                                                      : "Monitor Off";
    MenuItem it = MenuItem::item(label, [c, id, m] {
      if (Status s = c->store().dispatch(doc::SetTrackMonitor{id, m}); !s) c->setStatus("Monitor: " + s.error().message);
    });
    it.checked = t->mixer.monitor == m;
    items.push_back(std::move(it));
  }
  (void)openUnder(chooser, std::move(items));
}

// RT.3: an audio track's Audio From and its channel (audio_from.h: the menus the circuit's Audio In terminal shares).
void MixerController::openAudioInMenu(Widget& chooser, doc::TrackId id) { (void)openUnder(chooser, audio_from::fromItems(ctx, id)); }

void MixerController::openAudioChannelMenu(Widget& chooser, doc::TrackId id) {
  std::vector<MenuItem> items = audio_from::channelItems(ctx, id);
  if (!items.empty()) (void)openUnder(chooser, std::move(items));
}

void MixerController::addStrip(MixerStrip* s) { strips_.push_back(s); }

void MixerController::removeStrip(MixerStrip* s) noexcept { std::erase(strips_, s); }

bool MixerController::pollMeters() {
  if (!source) return false;
  const bool viewShown = view && view->shown();
  auto wanted = [&](const MixerStrip* s) {
    if (!s->meter() || !s->tree()) return false;
    if (s->layoutKind() == StripLayout::Bar) return s->metered();
    return s->layoutKind() == StripLayout::Vertical ? viewShown : !viewShown;
  };
  ids_.clear();
  for (const MixerStrip* s : strips_)
    if (wanted(s)) ids_.push_back(s->trackId());
  levels_.resize(ids_.size());
  source->read(ids_, levels_);
  size_t k = 0;
  for (MixerStrip* s : strips_)
    if (wanted(s)) {
      s->meter()->setLevels(levels_[k++]);
      s->refreshLatency();  // T6.6: a compile after an edit changes it while the engine runs
    }
  if (updateLatencyRow())
    for (MixerStrip* s : strips_)
      if (s->layoutKind() == StripLayout::Vertical) s->invalidateArrange();
  ++stats.polls;
  stats.metersUpdated += k;
  return source->live();
}

bool MixerController::updateLatencyRow() {
  bool any = false;
  for (const MixerStrip* s : strips_)
    if (s->layoutKind() == StripLayout::Vertical && s->hasLatency()) any = true;
  if (any == rows.latency) return false;
  rows.latency = any;
  return true;
}

// --- MixerStrip --------------------------------------------------------------------------------------------------------

MixerStrip::MixerStrip(std::string name, std::shared_ptr<MixerController> controller, StripLayout layout)
    : Widget(std::move(name)), ctl_(std::move(controller)), layout_(layout) {
  setLayout(LayoutKind::Custom);
  if (layout_ != StripLayout::Vertical) setHittable(false);  // RT.4: it covers the header's title (mixer.h); VS.34: the bar's names
  ctl_->addStrip(this);
}

MixerStrip::~MixerStrip() { ctl_->removeStrip(this); }

void MixerStrip::change(const doc::Command& c) {
  turned_ = true;
  if (live_) ctl_->change(c);
}

void MixerStrip::build(doc::TrackKind kind) {
  clearChildren();
  volume_ = nullptr;
  fader_ = nullptr;
  pan_ = nullptr;
  activator_ = solo_ = arm_ = post_ = nullptr;
  sends_.clear();
  output_ = nullptr;
  midiIn_ = channel_ = noteInput_ = monitor_ = audioIn_ = audioChannel_ = nullptr;
  audioChannelShown_ = true;
  delay_ = nullptr;
  latency_ = nullptr;
  latencyShown_ = -1.0;
  chip_ = nullptr;
  meter_ = nullptr;
  mark_ = nullptr;
  reason_ = nullptr;
  MixerController* ctl = ctl_.get();
  if (layout_ == StripLayout::Vertical && (kind == doc::TrackKind::Midi || kind == doc::TrackKind::Audio)) {  // AF.5
    reason_ = &add<RenderReason>(ctl->ctx);
    auto& mark = add<RenderMark>(ctl->ctx);
    mark.onTaken = [this] {
      if (tree()) tree()->damagePart(*this, {rect().x, rect().y, rect().w, tree()->uiScale().px(20.0f)});  // the name ends before it
    };
    mark_ = &mark;
  }
  const bool master = kind == doc::TrackKind::Master, bar = layout_ == StripLayout::Bar;
  // T4.16a: in the arrangement's headers the wheel scrolls the tracks (it would otherwise change whatever box passes
  // under the pointer); the mixer view's controls take it, as Live's mixer does.
  const bool wheel = layout_ != StripLayout::Header;
  auto valueHooks = [this, ctl, wheel](ValueControl& v, const char* label) {
    v.setWheelAdjusts(wheel);
    v.onGestureBegin = [this, ctl, label] {
      turned_ = false;
      ctl->beginGesture(label);
    };
    v.onGestureEnd = [this, ctl] {
      ctl->endGesture();
      const Widget* held = tree() != nullptr ? tree()->captured() : nullptr;  // (not by the keys)
      if (turned_ && onWorked && held != nullptr && isAncestorOf(*held)) onWorked();
    };
    v.onGestureCancel = [ctl] { ctl->cancelGesture(); };
  };

  volume_ = &add<LiveBox>("volume", LiveBox::Kind::Volume);
  valueHooks(*volume_, "Track Volume");
  volume_->onChange = [this](double pos) {
    change(doc::SetTrackVolume{id_, static_cast<float>(faderToVolume(pos))});
    if (fader_ && !fader_->inGesture()) fader_->setValue(pos);
  };
  if (layout_ != StripLayout::Header) {
    ValueSpec s;
    s.min = 0.0;
    s.max = 1.0;
    s.def = volumeToFader(0.0);
    s.keyStep = 0.01;
    fader_ = &add<Fader>("fader", s, Fader::Orientation::Vertical);
    fader_->formatter = [](double pos) { return formatVolume(faderToVolume(pos)); };
    fader_->parser = [](std::string_view t) -> std::optional<double> {  // (dB, as the box: its own value is a position)
      const std::optional<double> db = parseVolume(t);
      return db ? std::optional<double>(volumeToFader(*db)) : std::nullopt;
    };
    fader_->setInfo("Track Volume", "Drag the fader (Shift: fine); Delete for 0 dB.");
    valueHooks(*fader_, "Track Volume");
    fader_->onChange = [this](double pos) {
      change(doc::SetTrackVolume{id_, static_cast<float>(faderToVolume(pos))});
      if (volume_ && !volume_->inGesture()) volume_->setValue(pos);
    };
    // The keys stay with the picture (Delete is the selected EQ line's there); a number is typed into the box.
    if (bar) fader_->setFocusable(false), fader_->setKeepsFocus(true);
  }
  pan_ = &add<LiveBox>("pan", LiveBox::Kind::Pan);
  valueHooks(*pan_, "Track Panning");
  pan_->onChange = [this](double v) { change(doc::SetTrackPan{id_, static_cast<float>(v)}); };

  if (!master) {
    activator_ = &add<LiveToggle>("activator", LiveToggle::Kind::Activator);
    activator_->onToggle = [this, ctl](bool) {
      ctl->activatorClicked(id_);
      resyncToggles();
    };
    solo_ = &add<LiveToggle>("solo", LiveToggle::Kind::Solo);
    solo_->onToggle = [this, ctl](bool) {
      const bool additive = (static_cast<LiveToggle*>(solo_)->pressMods() & mod::kCtrl) != 0;
      (void)ctl->apply(ctl->ctx.pressSolo({&id_, 1}, additive), "Solo");
      resyncToggles();
    };
  }
  if (bar)
    for (Widget* w : {static_cast<Widget*>(activator_), static_cast<Widget*>(solo_)})
      if (w != nullptr) w->setKeepsFocus(true);
  if (!master && !bar) {
    if (kind == doc::TrackKind::Midi || kind == doc::TrackKind::Audio) {  // T6.7: audio tracks record too
      arm_ = &add<LiveToggle>("arm", LiveToggle::Kind::Arm);
      arm_->onToggle = [this, ctl](bool) {
        const bool additive = (static_cast<LiveToggle*>(arm_)->pressMods() & mod::kCtrl) != 0;
        (void)ctl->apply(doc::ops::armTrack(*ctl->ctx.doc(), id_, additive), "Arm");
        resyncToggles();
      };
    }
    if (kind == doc::TrackKind::Return) {
      post_ = &add<LiveToggle>("post", LiveToggle::Kind::Post);
      post_->onToggle = [this, ctl](bool on) {
        (void)ctl->apply(doc::ops::setReturnSendsPreFader(*ctl->ctx.doc(), id_, !on), "Pre/Post");
        resyncToggles();
      };
    }
    if (kind == doc::TrackKind::Midi && layout_ == StripLayout::Vertical) {  // T6.4: the input section
      auto& in = add<Chooser>("midi-in");
      in.setInfo("MIDI From", "Where this track's notes come from while it is armed (or Monitor In): All Ins (every "
                              "MIDI port and the computer keyboard), one port, or none.");
      in.onOpen = [this, ctl](Widget& self) { ctl->openMidiInMenu(self, id_); };
      midiIn_ = &in;
      auto& ch = add<Chooser>("midi-channel");
      ch.setInfo("MIDI Channel", "All channels, or one MIDI channel of the input.");
      ch.onOpen = [this, ctl](Widget& self) { ctl->openChannelMenu(self, id_); };
      channel_ = &ch;
      auto& mode = add<Chooser>("note-input");
      mode.setInfo("Note Input", "Keys: incoming keys are degrees of the track's tuning (they follow it, tuning "
                                 "automation included). Hz: they are raw pitches (the key's Hz, kept exactly).");
      mode.onOpen = [this, ctl](Widget& self) { ctl->openNoteInputMenu(self, id_); };
      noteInput_ = &mode;
      auto& mon = add<Chooser>("monitor");
      mon.setInfo("Monitor", "In: always hear the input. Auto: hear it while the track is armed. Off: never.");
      mon.onOpen = [this, ctl](Widget& self) { ctl->openMonitorMenu(self, id_); };
      monitor_ = &mon;
    }
    if (kind == doc::TrackKind::Audio) {  // T6.7: an audio track's input; RT.3: Audio From over its channel (both layouts)
      auto& in = add<Chooser>("audio-in");
      in.setInfo("Audio From", "What this track records while armed (and plays through under Monitor): Ext. In (the audio device's "
                               "inputs, Preferences: Audio), Resampling (the master), No Input, or another track. The "
                               "same setting is the cable into the track's Audio In in the circuit.");
      in.onOpen = [this, ctl](Widget& self) { ctl->openAudioInMenu(self, id_); };
      audioIn_ = &in;
      auto& ch = add<Chooser>("audio-channel");
      ch.setInfo("Input Channel", "Ext. In: one input (mono) or a pair (stereo). A track: which of its audio outputs - its "
                                  "clips, a device, a rack chain, or its mixer (after volume and pan).");
      ch.onOpen = [this, ctl](Widget& self) { ctl->openAudioChannelMenu(self, id_); };
      audioChannel_ = &ch;
      auto& mon = add<Chooser>("monitor");
      mon.setInfo("Monitor", "In: always hear the input through this track. Auto: Ext. In is heard while the track is "
                             "armed (unless it plays a clip while the transport plays without recording); another "
                             "track or Resampling is recorded without being played through. Off: never.");
      mon.onOpen = [this, ctl](Widget& self) { ctl->openMonitorMenu(self, id_); };
      monitor_ = &mon;
    }
    auto& out = add<Chooser>("output");
    out.onOpen = [this, ctl](Widget& self) { ctl->openOutputMenu(self, id_); };
    output_ = &out;
    // Header strips leave the chip to the header's chip section (under the title: bindHeaderChip).
    if (layout_ == StripLayout::Vertical && (kind == doc::TrackKind::Midi || kind == doc::TrackKind::Group)) {
      chip_ = &add<TrackTuningChip>(ctl->ctx, ctl_);
    }
    if (layout_ == StripLayout::Vertical) {  // T6.6: Track Delay and the latency readout
      delay_ = &add<LiveBox>("track-delay", LiveBox::Kind::Delay);
      valueHooks(*delay_, "Track Delay");
      delay_->onChange = [this, ctl](double ms) { ctl->change(doc::SetTrackDelay{id_, static_cast<float>(ms)}); };
      latency_ = &add<Label>("latency", "", FontRoleId::Small, TextTone::Secondary, TextAlign::Center);
      latency_->setInfo("Track Latency", "How late this track's output is behind the transport: the latency of its "
                                         "devices and of what it receives (Track Delay not included). The other tracks "
                                         "are delayed to match the latest one, so everything stays in time.");
    }
  }
  meter_ = &add<Meter>("meter");
  meter_->setInfo("Track Meter", "Peak and RMS level of the track's output (PQ Meter style). Click to reset the clip lamps.");
  meter_->onResetClip = [this] {  // T4.16-fix1: the lamps latch until this click
    if (!ctl_->source) return;
    ctl_->source->resetClip(id_);
    ctl_->pollMeters();
  };
}

void MixerStrip::refreshLatency() {  // T6.6
  if (!latency_) return;
  const double ms = ctl_->ctx.transport().trackLatencyMs(id_.value);
  if (ms == latencyShown_) return;
  latencyShown_ = ms;
  if (std::abs(ms) < 0.05) {  // M6 review L21: nothing to say (the info text explains the row)
    latencyShown_ = 0.0;
    latency_->setText("");
    return;
  }
  char buf[48];
  std::snprintf(buf, sizeof buf, "Lat %.1f ms", ms);
  latency_->setText(buf);
}

int32_t MixerStrip::ioRowCount() const noexcept {
  int32_t n = 0;
  for (const Widget* w : {static_cast<const Widget*>(midiIn_), static_cast<const Widget*>(audioIn_),
                          static_cast<const Widget*>(audioChannel_), static_cast<const Widget*>(channel_), static_cast<const Widget*>(noteInput_),
                          static_cast<const Widget*>(monitor_), static_cast<const Widget*>(output_),
                          static_cast<const Widget*>(chip_)})
    if (w) ++n;
  return n;
}

void MixerStrip::resyncToggles() {
  const doc::Track* t = doc::findTrackPtr(*ctl_->ctx.doc(), id_);
  if (!t) return;
  if (activator_) activator_->setOn(t->active && !t->mixer.mute);
  if (solo_) static_cast<LiveToggle*>(solo_)->setSolo(ctl_->ctx.soloHeard(*t), t->mixer.solo);
  if (arm_) {
    arm_->setOn(ctl_->ctx.armShown(*t));  // KB.1: lit while auto-armed too
    arm_->setEnabled(!t->frozen);         // FZ.3: a frozen track records nothing (its commit would be refused)
  }
  if (post_) post_->setOn(!doc::ops::returnSendsPreFader(*ctl_->ctx.doc(), id_));
}

void MixerStrip::syncSends(const doc::Project& p, const doc::Track& t) {
  if (layout_ == StripLayout::Bar) return;
  // Targets: every return but itself (the master has no sends).
  bool same = true;
  size_t n = 0;
  if (t.kind != doc::TrackKind::Master)
    for (const doc::TrackPtr& r : p.returns) {
      if (r->id == t.id) continue;
      same = same && n < sends_.size() && sends_[n].target == r->id;
      ++n;
    }
  same = same && n == sends_.size();
  if (!same) {
    for (SendBox& s : sends_) (void)removeChild(*s.box);
    sends_.clear();
    MixerController* ctl = ctl_.get();
    size_t letter = 0;
    if (t.kind != doc::TrackKind::Master)
      for (const doc::TrackPtr& r : p.returns) {
        ++letter;
        if (r->id == t.id) continue;
        std::string l;
        for (size_t k = letter; k > 0; k = (k - 1) / 26) l.insert(l.begin(), static_cast<char>('A' + (k - 1) % 26));
        auto& box = add<LiveBox>("send[" + std::to_string(sends_.size()) + "]", LiveBox::Kind::Send, l);
        const doc::TrackId target = r->id;
        box.setWheelAdjusts(layout_ == StripLayout::Vertical);  // as build(): the headers leave the wheel to the scroll
        box.onGestureBegin = [ctl] { ctl->beginGesture("Send Level"); };
        box.onGestureEnd = [ctl] { ctl->endGesture(); };
        box.onGestureCancel = [ctl] { ctl->cancelGesture(); };
        box.onChange = [this, ctl, target](double pos) {
          ctl->change(doc::SetSendLevel{id_, target, static_cast<float>(faderToVolume(pos))});
        };
        sends_.push_back({target, &box});
      }
    invalidateArrange();
    markDirty();
  }
  for (SendBox& s : sends_) {
    if (s.box->inGesture()) continue;
    float db = doc::kMinVolumeDb;
    for (const doc::Send& sd : t.mixer.sends)
      if (sd.target == s.target) db = sd.levelDb;
    s.box->setValue(volumeToFader(db));
  }
}

void MixerStrip::bind(const doc::Project& p, const doc::Track& t) {
  id_ = t.id;
  live_ = true;
  if (!built_ || kind_ != t.kind) {
    kind_ = t.kind;
    built_ = true;
    build(kind_);
    invalidateArrange();
    markDirty();
  }
  if (layout_ == StripLayout::Vertical && (title_ != t.name || colour_ != t.colour.rgb)) {
    title_ = t.name;
    colour_ = t.colour.rgb;
    markDirty();
  }
  if (mark_) {
    static_cast<RenderMark*>(mark_)->show(t.id, t.frozen, hex(t.colour.rgb));
    static_cast<RenderReason*>(reason_)->show(t.id, t.frozen);
  }
  const double vol = volumeToFader(t.mixer.volumeDb);
  if (volume_ && !volume_->inGesture() && !(fader_ && fader_->inGesture())) volume_->setValue(vol);
  if (fader_ && !fader_->inGesture() && !volume_->inGesture()) fader_->setValue(vol);
  if (pan_ && !pan_->inGesture()) pan_->setValue(t.mixer.pan);
  if (activator_) {
    activator_->setOn(t.active && !t.mixer.mute);
    static_cast<LiveToggle*>(activator_)->setLabel(ctl_->activatorLabel(ctl_->ctx.doc(), t.id));
  }
  if (solo_) static_cast<LiveToggle*>(solo_)->setSolo(ctl_->ctx.soloHeard(t), t.mixer.solo);
  if (arm_) {
    arm_->setOn(ctl_->ctx.armShown(t));  // KB.1: lit while auto-armed too
    arm_->setEnabled(!t.frozen);         // FZ.3: a frozen track records nothing (its commit would be refused)
  }
  if (post_) post_->setOn(!doc::ops::returnSendsPreFader(p, t.id));
  syncSends(p, t);
  if (output_) static_cast<Chooser*>(output_)->setText(mixer::outputLabel(p, t));
  if (midiIn_) static_cast<Chooser*>(midiIn_)->setText(mixer::midiInLabel(t.mixer.midiIn));  // T6.4
  if (audioIn_) {  // RT.3: read back from the wire (a cable drawn in the circuit reads "<Track>" over "<output>")
    ViewContext& vc = ctl_->ctx;  // (`p`: the context's document, but for a view that shows another one)
    const doc::AudioFrom from = doc::audioFromOf(p, t, &p == vc.doc().get() ? vc.audioInWire(t.id) : doc::audioInWireOf(p, t.id));
    static_cast<Chooser*>(audioIn_)->setText(audio_from::fromLabel(ctl_->ctx, from));
    if (audioChannel_) {
      static_cast<Chooser*>(audioChannel_)->setText(audio_from::channelLabel(ctl_->ctx, from));
      if (audioChannelShown_ != audio_from::channelShown(from)) {
        audioChannelShown_ = audio_from::channelShown(from);
        invalidateArrange();
      }
    }
  }
  if (channel_) static_cast<Chooser*>(channel_)->setText(mixer::channelLabel(t.mixer.midiIn));
  if (noteInput_) static_cast<Chooser*>(noteInput_)->setText(mixer::noteInputLabel(t.noteInput));
  if (monitor_) static_cast<Chooser*>(monitor_)->setText(mixer::monitorLabel(t.mixer.monitor));
  if (delay_ && !delay_->inGesture()) delay_->setValue(t.mixer.trackDelayMs);  // T6.6
  refreshLatency();
  if (chip_) {
    static_cast<TrackTuningChip*>(chip_)->setTrack(t.id);
  }
  // T3.15: which controls are automated (a track parameter's lane lives on its own track) and overridden.
  uint32_t automated = 0, overridden = 0;
  for (const doc::LanePtr& l : t.lanes) {
    int32_t bit = -1;
    switch (l->param.kind) {
      case doc::ParamKind::TrackVolume: bit = 0; break;
      case doc::ParamKind::TrackPan: bit = 1; break;
      case doc::ParamKind::TrackMute: bit = 2; break;
      case doc::ParamKind::TrackSend:
        for (size_t i = 0; i < sends_.size() && i < 29; ++i)
          if (sends_[i].target.value == l->param.target) bit = 3 + static_cast<int32_t>(i);
        break;
      default: break;
    }
    if (bit < 0) continue;
    automated |= 1u << bit;
    if (ctl_->ctx.automationOverridden(l->param)) overridden |= 1u << bit;
  }
  if (automated != automated_ || overridden != overridden_) {
    automated_ = automated;
    overridden_ = overridden;
    markDirty();
  }
}

namespace mixer {

void bindHeaderChip(Widget& section, const std::shared_ptr<MixerController>& ctl, const doc::Project&, const doc::Track& t) {
  if (t.kind != doc::TrackKind::Midi && t.kind != doc::TrackKind::Group) {
    if (section.childCount()) section.clearChildren();
    return;
  }
  auto* chip = section.childCount() ? static_cast<TrackTuningChip*>(&section.child(0)) : &section.add<TrackTuningChip>(ctl->ctx, ctl);
  chip->setTrack(t.id);
}

}  // namespace mixer

// --- layout -------------------------------------------------------------------------------------------------------------

namespace {

// Places `w` at logical (x, y, w, h) inside `r`, or hides it when it does not fit vertically.
void put(LayoutPass& pass, Widget* w, const IRect& r, float x, float y, float width, float height) {
  if (!w) return;
  const UiScale s(pass.scale());
  const bool fits = s.px(y + height) <= r.h;
  if (w->visible() != fits) w->setVisible(fits);
  if (!fits) return;
  const int32_t x0 = r.x + s.px(x), y0 = r.y + s.px(y);
  pass.place(*w, {x0, y0, r.x + s.px(x + width) - x0, r.y + s.px(y + height) - y0});
}

}  // namespace

void MixerStrip::arrange(LayoutPass& pass) {
  if (layout_ == StripLayout::Header) arrangeHeader(pass);
  else if (layout_ == StripLayout::Bar) arrangeBar(pass);
  else arrangeVertical(pass);
}

// VS.34: the Visualizer's bar (logical px; the rule at the right is one device px). A channel: the name 0..17; the fader
// 2..20 and the meter 23..32 from 19 to the bottom; from 35 the volume, the pan and the two buttons in rows of 15. One
// line, from the right: S, the activator, the volume, the meter; the name has the rest.
namespace {
constexpr float kBarS = 16.0f, kBarOn = 18.0f, kBarDb = 44.0f, kBarMeter = 7.0f, kBarPad = 3.0f, kBarGap = 2.0f;
bool oneLine(const IRect& r, UiScale s) noexcept { return r.h < s.px(0.5f * (mm::kBarLineH + mm::kBarChannelH)); }
}  // namespace

IRect mixer::barSoloRect(const IRect& r, UiScale s) noexcept {
  const int32_t end = r.right() - std::max(1, s.px(1.0f)) - s.px(kBarPad);
  if (oneLine(r, s)) return {end - s.px(kBarS), r.y + (r.h - s.px(16.0f)) / 2, s.px(kBarS), s.px(16.0f)};
  const int32_t half = (end - r.x - s.px(35.0f) - s.px(kBarGap)) / 2;
  return {end - half, r.y + s.px(mm::kBarNameH + 2.0f) + 2 * s.px(15.0f), half, s.px(14.0f)};
}

IRect MixerStrip::nameRect() const noexcept {
  const IRect r = rect();
  const UiScale s = tree() != nullptr ? tree()->uiScale() : UiScale{};
  const int32_t w = std::max(0, r.w - std::max(1, s.px(1.0f)));
  if (!oneLine(r, s)) return {r.x, r.y, w, std::min(r.h, s.px(mm::kBarNameH))};
  const float controls = kBarPad + (kind_ == doc::TrackKind::Master ? 0.0f : kBarS + kBarGap + kBarOn + kBarGap) + kBarDb + kBarGap + kBarMeter + kBarGap;
  return {r.x, r.y, std::max(0, w - s.px(controls)), r.h};
}

void MixerStrip::arrangeBar(LayoutPass& pass) {
  const IRect r = rect();
  const UiScale s(pass.scale());
  const int32_t right = r.right() - std::max(1, s.px(1.0f));
  const auto show = [&](Widget* w, IRect at) {
    if (w == nullptr) return;
    const bool fits = at.w >= s.px(6.0f) && at.h >= s.px(6.0f) && at.x >= r.x && at.bottom() <= r.bottom();
    if (w->visible() != fits) w->setVisible(fits);
    if (fits) pass.place(*w, at);
  };
  if (oneLine(r, s)) {
    const int32_t h = s.px(16.0f), y = r.y + (r.h - h) / 2;
    int32_t x = right - s.px(kBarPad);
    const auto next = [&](Widget* w, float width) {
      if (w == nullptr) return;
      show(w, {x - s.px(width), y, s.px(width), h});
      x -= s.px(width) + s.px(kBarGap);
    };
    next(solo_, kBarS), next(activator_, kBarOn), next(volume_, kBarDb);
    show(meter_, {x - s.px(kBarMeter), r.y + s.px(2.0f), s.px(kBarMeter), r.h - 2 * s.px(2.0f)});
    for (Widget* w : {static_cast<Widget*>(pan_), static_cast<Widget*>(fader_)})
      if (w->visible()) w->setVisible(false);
    return;
  }
  const int32_t top = r.y + s.px(mm::kBarNameH + 2.0f), low = r.bottom() - std::max(1, s.px(1.0f));
  show(fader_, {r.x + s.px(2.0f), top, s.px(18.0f), low - top});
  show(meter_, {r.x + s.px(23.0f), top, s.px(9.0f), low - top});
  const int32_t x = r.x + s.px(35.0f), w = right - s.px(kBarPad) - x, box = s.px(14.0f), row = s.px(15.0f), half = (w - s.px(kBarGap)) / 2;
  show(volume_, {x, top, w, box});
  show(pan_, {x, top + row, w, box});
  show(activator_, {x, top + 2 * row, w - s.px(kBarGap) - half, box});
  show(solo_, mixer::barSoloRect(r, s));
}

// RT.4 header (logical px; the strip spans the header right of the group stripes, sides as in mixer.h's comment):
// the name column from the left (line 0 is the header's title; line 1 volume 4..68 and pan 72..136; line 2 an
// audio track's Audio From 4..68 and channel 72..160, or the header's tuning chip; sends from line 3, three per
// line at 54 px), each box clipped to end 2 px before the side column; the side column the last kHeaderSideWidth px
// (its separator 0..2; activator 4..42, S 44..62, arm / Pre-Post 64..92; output on line 1, Monitor on line 2; the
// meter 96..104, full height).
void MixerStrip::arrangeHeader(LayoutPass& pass) {
  const IRect r = rect();
  const UiScale s(pass.scale());
  const float L = mm::kLine, T = mm::kBoxTop, B = mm::kBox;
  const int32_t side = std::max(0, r.w - s.px(mm::kHeaderSideWidth));  // device px from r.x
  const int32_t nameRight = std::max(0, side - s.px(2.0f));
  // Places `w` at logical (x, y, width, height) from device-px column origin `x0`, its right edge at most `right`;
  // hidden when it does not fit the row height or the column.
  auto at = [&](Widget* w, int32_t x0, int32_t right, float x, float y, float width, float height) {
    if (!w) return;
    const int32_t px0 = x0 + s.px(x), px1 = std::min(x0 + s.px(x + width), right);
    const bool fits = s.px(y + height) <= r.h && px1 - px0 >= s.px(12.0f);
    if (w->visible() != fits) w->setVisible(fits);
    if (!fits) return;
    const int32_t y0 = r.y + s.px(y);
    pass.place(*w, {r.x + px0, y0, px1 - px0, r.y + s.px(y + height) - y0});
  };
  auto name = [&](Widget* w, float x, float y, float width) { at(w, 0, nameRight, x, y, width, B); };
  auto right = [&](Widget* w, float x, float y, float width) { at(w, side, r.w, x, y, width, B); };
  right(activator_, 4, T, 38);
  right(solo_, 44, T, 18);
  right(arm_, 64, T, 28);
  right(post_, 64, T, 28);
  name(volume_, 4, L + T, 64);
  name(pan_, 72, L + T, 64);
  right(output_, 4, L + T, 88);
  // RT.3: an audio track's input section (Live's In/Out): Audio From and its channel on the name column's line 2,
  // Monitor beside them. RT.4: the automation-mode parameter chooser takes that name-column line (inputLineHidden_).
  // BR22.A: under the input line (MIDI / group: the tuning chip's), or on it in a low row (the row's height: r.h + 1).
  const float sendLine = mm::headerSendLine(kind_ == doc::TrackKind::Return, sends_.size(), static_cast<float>(r.h + 1) / pass.scale(),
                                           inputLineHidden_);
  if (audioIn_) {
    if (inputLineHidden_ || (!sends_.empty() && sendLine < 3.0f)) {
      audioIn_->setVisible(false);
      if (audioChannel_) audioChannel_->setVisible(false);
    } else {
      name(audioIn_, 4, 2 * L + T, 64);
      // SW.6: showing then hiding the chooser in one pass re-dirtied the layout every frame (an idle audio track
      // redrew at the display rate); a hidden chooser is only ever hidden.
      if (audioChannelShown_) name(audioChannel_, 72, 2 * L + T, 88);
      else if (audioChannel_) audioChannel_->setVisible(false);
    }
    right(monitor_, 4, 2 * L + T, 88);
  }
  for (size_t i = 0; i < sends_.size(); ++i) {
    const auto line = sendLine + static_cast<float>(i / mm::kSendsPerLine);
    name(sends_[i].box, 4 + 54.0f * static_cast<float>(i % mm::kSendsPerLine), line * L + T, 50);
  }
  if (meter_) {
    const int32_t top = s.px(T), h = std::max(s.px(B), r.h - 2 * top);
    if (!meter_->visible()) meter_->setVisible(true);
    pass.place(*meter_, {r.x + side + s.px(96), r.y + top, s.px(104) - s.px(96), h});
  }
}

void MixerStrip::setInputLineHidden(bool hidden) {
  if (hidden == inputLineHidden_) return;
  inputLineHidden_ = hidden;
  if (layout_ == StripLayout::Header) invalidateArrange();
}

// Vertical strip (logical px, width kStripWidth): title 0..20, output, tuning, sends, pan, volume, then fader + meter
// filling down to the buttons at the bottom (activator, S, arm / Pre-Post).
void MixerStrip::arrangeVertical(LayoutPass& pass) {
  const IRect r = rect();
  const UiScale s(pass.scale());
  const float W = mm::kStripWidth, B = 16.0f, G = 3.0f;
  const float H = static_cast<float>(r.h) / pass.scale();
  if (mark_) {
    const IRect title{r.x, r.y, r.w - std::max(1, s.px(1.0f)), s.px(20.0f)};
    pass.place(*reason_, title);
    pass.place(*mark_, RenderMark::placeIn(title, s, 3.0f));
  }
  float y = 24.0f;
  auto row = [&](Widget* w) {
    if (!w) return;
    put(pass, w, r, 4, y, W - 8, B);
    y += B + G;
  };
  // M6 review L21: the rows are shared by every strip of the view (MixerController::rows), so sends, pan and volume
  // line up across track, group, return and master strips; a strip without a control leaves its cell empty.
  const MixerController::VerticalRows& plan = ctl_->rows;
  row(midiIn_);  // T6.4: the input section first (Live's In/Out), then the output
  row(audioIn_);  // T6.7
  if (audioChannel_ && !audioChannelShown_) {  // RT.3: its cell stays when hidden (the rows line up across strips)
    audioChannel_->setVisible(false);  // SW.6: never shown first (that re-dirtied the layout every frame)
    y += B + G;
  } else {
    row(audioChannel_);
  }
  row(channel_);
  row(noteInput_);
  row(monitor_);
  row(output_);
  row(chip_);
  y = 24.0f + static_cast<float>(std::max(plan.io, ioRowCount())) * (B + G);
  if (delay_) row(delay_);  // T6.6 (the master has none: an empty cell)
  else y += B + G;
  if (latency_ && latency_->visible() != plan.latency) latency_->setVisible(plan.latency);
  if (plan.latency) {
    if (latency_) row(latency_);
    else y += B + G;
  }
  for (const doc::TrackId ret : plan.returns) {  // one row per return: a strip's own return (or none) stays empty
    const auto it = std::find_if(sends_.begin(), sends_.end(), [ret](const SendBox& sb) { return sb.target == ret; });
    if (it != sends_.end()) row(it->box);
    else y += B + G;
  }
  for (const SendBox& sb : sends_)  // a send to a return the plan does not know yet (before the next sync)
    if (std::find(plan.returns.begin(), plan.returns.end(), sb.target) == plan.returns.end()) row(sb.box);
  row(pan_);
  row(volume_);
  const float buttonsY = H - 4 - B;
  put(pass, activator_, r, 4, buttonsY, 24, B);
  put(pass, solo_, r, 31, buttonsY, 17, B);
  put(pass, arm_, r, 51, buttonsY, W - 55, B);
  put(pass, post_, r, 51, buttonsY, W - 55, B);
  const float fy0 = y + 2, fy1 = (kind_ == doc::TrackKind::Master ? H - 4 : buttonsY - 6);
  const float fh = std::max(0.0f, fy1 - fy0);
  if (fader_) {
    if (fader_->visible() != (fh >= 24)) fader_->setVisible(fh >= 24);
    if (fh >= 24) pass.place(*fader_, {r.x + s.px(6), r.y + s.px(fy0), s.px(34), s.px(fy0 + fh) - s.px(fy0)});
  }
  if (meter_) {
    if (meter_->visible() != (fh >= 24)) meter_->setVisible(fh >= 24);
    if (fh >= 24) pass.place(*meter_, {r.x + s.px(46), r.y + s.px(fy0), s.px(12), s.px(fy0 + fh) - s.px(fy0)});
  }
}

void MixerStrip::setSelected(bool on) {
  if (std::exchange(selected_, on) != on) markDirty();
}

void MixerStrip::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (!th) return;
  const auto& m = th->mixer;
  const IRect r = rect();
  if (r.empty()) return;
  DrawList& dl = ctx.dl;
  if (layout_ == StripLayout::Header) {
    // The separator before the side column (Live's dark rule), full height.
    const int32_t x0 = r.x + std::max(0, r.w - ctx.scale.px(mm::kHeaderSideWidth)), x1 = x0 + ctx.scale.px(2.0f);
    dl.addRectFilled(IRect{x0, r.y, std::max(1, x1 - x0), r.h}.toRect(), m.separator);
    if (meter_ && meter_->visible()) dl.addRectFilled(meter_->rect().toRect(), m.meterWell);
    return;
  }
  dl.addRectFilled(r.toRect(), selected_ ? selected_track::body(*th, m.background) : m.background);
  const int32_t div = std::max(1, ctx.scale.px(1.0f));
  dl.addRectFilled(IRect{r.right() - div, r.y, div, r.h}.toRect(), m.separator);
  if (layout_ == StripLayout::Bar) {  // (its name: the bar's)
    if (meter_ && meter_->visible()) dl.addRectFilled(meter_->rect().toRect(), m.meterWell);
    return;
  }
  const IRect title{r.x, r.y, r.w - div, ctx.scale.px(20.0f)};
  const Rgba col = hex(colour_);
  dl.addRectFilled(title.toRect(), col);
  if (const ThemeFonts* f = ctx.res.uiFonts)
    paint::text(ctx, f->bodyStrong, title, title_, textOn(*th, col), TextAlign::Left, ctx.scale.px(5.0f),
                mark_ && static_cast<const RenderMark*>(mark_)->taken() ? title.right() - mark_->rect().x + ctx.scale.px(2.0f) : ctx.scale.px(3.0f));
  if (meter_ && meter_->visible()) dl.addRectFilled(meter_->rect().toRect(), m.meterWell);
}

void MixerStrip::paintOver(PaintContext& ctx) {
  if (!ctx.res.theme) return;
  const Theme& th = *ctx.res.theme;
  paintMidiMap(ctx);  // MM.1
  if (!automated_) return;
  const float size = static_cast<float>(std::max(2, ctx.scale.px(4.0f)));
  auto mark = [&](const Widget* w, uint32_t bit) {
    if (!w || !w->visible() || !(automated_ & (1u << bit))) return;
    const IRect r = intersect(w->rect(), rect());
    if (r.w < 2 * static_cast<int32_t>(size) || r.h < 2 * static_cast<int32_t>(size)) return;
    const float x = static_cast<float>(r.x + 1), y = static_cast<float>(r.y + 1);
    ctx.dl.addRectFilled({x, y, x + size, y + size}, (overridden_ & (1u << bit)) ? th.automation.ledOverridden : th.automation.led);
  };
  mark(volume_, 0);
  mark(fader_, 0);
  mark(pan_, 1);
  mark(activator_, 2);
  for (size_t i = 0; i < sends_.size() && i < 29; ++i) mark(sends_[i].box, static_cast<uint32_t>(3 + i));
}

// MM.1: in MIDI Map mode every mappable control tinted (a mapped one stronger, its source on a pill; the picked one
// outlined); outside it a mapped control carries a small accent mark at its top right.
void MixerStrip::paintMidiMap(PaintContext& ctx) {
  const Theme& th = *ctx.res.theme;
  ViewContext& vc = ctl_->ctx;
  const doc::Snapshot& d = vc.doc();
  if (!d) return;
  const bool mode = vc.midiMapMode();
  if (!mode && doc::controlMappingsOf(*d).empty()) return;
  const std::optional<ViewContext::MidiMapTarget>& picked = vc.midiMapTarget();
  auto one = [&](const Widget* w, const doc::ParamRef& r) {
    if (w == nullptr || !w->visible()) return;
    const IRect rc = intersect(w->rect(), rect());
    if (rc.w < 4 || rc.h < 4) return;
    const doc::ControlMapping* m = doc::findControlMapping(*d, r);
    if (!mode) {
      if (m == nullptr) return;
      const float s = static_cast<float>(std::max(2, ctx.scale.px(4.0f)));
      const float x = static_cast<float>(rc.right() - 1) - s, y = static_cast<float>(rc.y + 1);
      ctx.dl.addRectFilled({x, y, x + s, y + s}, th.accent.primary);
      return;
    }
    const bool isPicked = picked && picked->ref == r;
    paint::box(ctx.dl, rc, 0.0f, withAlpha(th.accent.primary, m != nullptr ? 110 : 40),
               isPicked ? th.accent.focus : withAlpha(th.accent.primary, 200));
    if (m != nullptr && ctx.res.uiFonts != nullptr && ctx.res.text != nullptr)
      paint::text(ctx, ctx.res.uiFonts->small, rc, doc::controlSourceLabel(*m), th.surface.background, TextAlign::Center);
  };
  one(fader_ != nullptr && fader_->visible() ? static_cast<const Widget*>(fader_) : volume_,
      doc::ParamRef::track(doc::ParamKind::TrackVolume, id_));
  one(pan_, doc::ParamRef::track(doc::ParamKind::TrackPan, id_));
  one(activator_, doc::ParamRef::track(doc::ParamKind::TrackMute, id_));
  for (const SendBox& s : sends_) one(s.box, doc::ParamRef::track(doc::ParamKind::TrackSend, id_, s.target));
}

// MM.1: the param of the control at `pos` (volume / fader, pan, activator, a send), or nothing.
std::optional<doc::ParamRef> MixerStrip::paramAt(Vec2 pos) const {
  auto in = [&](const Widget* w) { return w != nullptr && w->visible() && w->rect().contains(pos); };
  if (in(volume_) || in(fader_)) return doc::ParamRef::track(doc::ParamKind::TrackVolume, id_);
  if (in(pan_)) return doc::ParamRef::track(doc::ParamKind::TrackPan, id_);
  if (in(activator_)) return doc::ParamRef::track(doc::ParamKind::TrackMute, id_);
  for (const SendBox& s : sends_)
    if (in(s.box)) return doc::ParamRef::track(doc::ParamKind::TrackSend, id_, s.target);
  return std::nullopt;
}

bool MixerStrip::onPointer(const PointerEvent& e) {
  // MM.1: a right-click on a mixer control: MIDI Learn (in MIDI Map mode: picks it) and its mapping's removal.
  if (e.type == PointerType::Down && e.button == PointerButton::Right)
    if (const std::optional<doc::ParamRef> r = paramAt(e.pos)) {
      std::vector<MenuItem> items;
      appendMidiLearnItems(items, ctl_->ctx, *r);
      if (!items.empty()) (void)openContextMenu(*this, e.pos, std::move(items));
      return true;
    }
  // Vertical strips: a click on the title selects the track (Shift / Ctrl as in the arrangement).
  if (layout_ == StripLayout::Vertical && e.type == PointerType::Down && e.button == PointerButton::Left) {
    if (ctl_->selectTrack) ctl_->selectTrack(id_, e.mods);
    return true;
  }
  return false;
}

}  // namespace pq::views
