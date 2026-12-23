// pq_test_synth as a CLAP: note / note-expression / param / MIDI events → SynthCore; params, state, latency,
// audio + note ports, an embedded win32 gui. A note-on also calls host->request_callback (on_main_thread is logged).

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <clap/clap.h>

#include "synth_core.h"

namespace {

struct Synth {
  clap_plugin_t plugin{};
  const clap_host_t* host = nullptr;
  const clap_host_latency_t* hostLatency = nullptr;
  pqtest::SynthCore core;
  std::vector<pqtest::SynthEvent> events;
  double sampleRate = 48000;
  bool active = false;
  void* editor = nullptr;
  uint32_t editorW = pqtest::kEditorW, editorH = pqtest::kEditorH;
  uint32_t reportedLatency = 0;
};

Synth* self(const clap_plugin_t* p) { return static_cast<Synth*>(p->plugin_data); }

const char* const kFeatures[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_SYNTHESIZER, nullptr};
const clap_plugin_descriptor_t kDesc = {CLAP_VERSION_INIT, "dev.pqdaw.tests.synth", "pq_test_synth", "pqdaw tests",
                                        "", "", "", "1.0.0", "pqdaw test synth", kFeatures};

// Converts one block's (or a flush's) input events.
void readEvents(Synth& s, const clap_input_events_t* in) {
  s.events.clear();
  const uint32_t n = in ? in->size(in) : 0;
  for (uint32_t i = 0; i < n; ++i) {
    const clap_event_header_t* h = in->get(in, i);
    if (!h || h->space_id != CLAP_CORE_EVENT_SPACE_ID) continue;
    pqtest::SynthEvent e;
    e.offset = h->time;
    switch (h->type) {
      case CLAP_EVENT_NOTE_ON:
      case CLAP_EVENT_NOTE_OFF: {
        const auto* ne = reinterpret_cast<const clap_event_note_t*>(h);
        e.kind = h->type == CLAP_EVENT_NOTE_ON ? pqtest::SynthEvent::NoteOn : pqtest::SynthEvent::NoteOff;
        e.key = ne->key;
        e.channel = ne->channel;
        e.noteId = ne->note_id;
        e.value = ne->velocity;
        if (h->type == CLAP_EVENT_NOTE_ON) s.host->request_callback(s.host);
        break;
      }
      case CLAP_EVENT_NOTE_EXPRESSION: {
        const auto* x = reinterpret_cast<const clap_event_note_expression_t*>(h);
        e.noteId = x->note_id;
        e.key = x->key;
        e.channel = x->channel;
        e.value = x->value;
        if (x->expression_id == CLAP_NOTE_EXPRESSION_TUNING && (pqtest::mode() & kPqModeIgnoreTuning) != 0) continue;
        if (x->expression_id == CLAP_NOTE_EXPRESSION_TUNING) e.kind = pqtest::SynthEvent::Tuning;
        else if (x->expression_id == CLAP_NOTE_EXPRESSION_PRESSURE) e.kind = pqtest::SynthEvent::Pressure;
        else {
          e.kind = pqtest::SynthEvent::Expression;
          e.expr = int32_t(x->expression_id);
        }
        break;
      }
      case CLAP_EVENT_PARAM_VALUE: {
        const auto* p = reinterpret_cast<const clap_event_param_value_t*>(h);
        e.kind = pqtest::SynthEvent::Param;
        e.paramId = p->param_id;
        e.value = p->value;  // ranges are 0 … 1 already
        break;
      }
      case CLAP_EVENT_MIDI: {
        const auto* m = reinterpret_cast<const clap_event_midi_t*>(h);
        const uint8_t st = m->data[0] & 0xF0;
        e.channel = m->data[0] & 0x0F;
        if (st == 0xE0) {
          e.kind = pqtest::SynthEvent::Bend;
          e.value = (double(m->data[1] | (m->data[2] << 7)) - 8192.0) / 8192.0;
        } else if (st == 0xD0) {
          e.kind = pqtest::SynthEvent::Pressure;
          e.value = m->data[1] / 127.0;
        } else if (st == 0xB0) {
          e.kind = pqtest::SynthEvent::Cc;
          e.key = m->data[1];
          e.value = m->data[2] / 127.0;
        } else {
          continue;
        }
        break;
      }
      default: continue;
    }
    s.events.push_back(e);
  }
}

void latencyMaybeChanged(Synth& s) {
  if (s.core.latencyFrames() == s.reportedLatency) return;
  if (s.active) s.host->request_restart(s.host);  // CLAP: latency changes apply through a restart
  else if (s.hostLatency) {
    s.reportedLatency = s.core.latencyFrames();
    s.hostLatency->changed(s.host);
  }
}

// ---- extensions -------------------------------------------------------------------------------------------------------

const clap_plugin_audio_ports_t kAudioPorts{
    [](const clap_plugin_t*, bool isInput) -> uint32_t { return isInput ? 0 : 1; },
    [](const clap_plugin_t*, uint32_t index, bool isInput, clap_audio_port_info_t* info) -> bool {
      if (isInput || index != 0) return false;
      info->id = 0;
      std::snprintf(info->name, sizeof info->name, "Out");
      info->flags = CLAP_AUDIO_PORT_IS_MAIN;
      info->channel_count = 2;
      info->port_type = CLAP_PORT_STEREO;
      info->in_place_pair = CLAP_INVALID_ID;
      return true;
    }};

const clap_plugin_note_ports_t kNotePorts{
    [](const clap_plugin_t*, bool isInput) -> uint32_t { return isInput ? 1 : 0; },
    [](const clap_plugin_t*, uint32_t index, bool isInput, clap_note_port_info_t* info) -> bool {
      if (!isInput || index != 0) return false;
      info->id = 0;
      info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
      info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
      std::snprintf(info->name, sizeof info->name, "Notes");
      return true;
    }};

bool paramInfo(uint32_t index, clap_param_info_t* info) {
  *info = clap_param_info_t{};
  info->min_value = 0;
  info->max_value = 1;
  switch (index) {
    case 0:
      info->id = pqtest::kGain;
      info->flags = CLAP_PARAM_IS_AUTOMATABLE;
      info->default_value = 0.5;
      std::snprintf(info->name, sizeof info->name, "Gain");
      return true;
    case 1:
      info->id = pqtest::kLatency;
      info->flags = CLAP_PARAM_IS_AUTOMATABLE;
      std::snprintf(info->name, sizeof info->name, "Latency");
      return true;
    case 2:
      info->id = pqtest::kState;
      info->flags = CLAP_PARAM_IS_READONLY;
      std::snprintf(info->name, sizeof info->name, "State");
      return true;
  }
  return false;
}

const clap_plugin_params_t kParams{
    [](const clap_plugin_t*) -> uint32_t { return 3; },
    [](const clap_plugin_t*, uint32_t index, clap_param_info_t* info) -> bool { return paramInfo(index, info); },
    [](const clap_plugin_t* p, clap_id id, double* out) -> bool {
      if (id != pqtest::kGain && id != pqtest::kLatency && id != pqtest::kState) return false;
      *out = self(p)->core.param(id);
      return true;
    },
    [](const clap_plugin_t*, clap_id, double v, char* out, uint32_t n) -> bool {
      std::snprintf(out, n, "%.3f", v);
      return true;
    },
    [](const clap_plugin_t*, clap_id, const char* text, double* out) -> bool {
      *out = std::atof(text);
      return true;
    },
    [](const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t*) {
      Synth& s = *self(p);
      readEvents(s, in);
      for (const auto& e : s.events) {
        if (e.kind != pqtest::SynthEvent::Param) continue;
        PqTestLogEntry l;
        l.kind = kPqLogParam;
        l.paramId = e.paramId;
        l.value = e.value;
        pqtest::logEvent(l);
        s.core.setParam(e.paramId, e.value);
      }
      s.events.clear();
      latencyMaybeChanged(s);
    }};

const clap_plugin_latency_t kLatency{[](const clap_plugin_t* p) -> uint32_t {
  Synth& s = *self(p);
  s.reportedLatency = s.core.latencyFrames();
  return s.reportedLatency;
}};
const clap_plugin_tail_t kTail{[](const clap_plugin_t*) -> uint32_t { return 0; }};

const clap_plugin_state_t kState{
    [](const clap_plugin_t* p, const clap_ostream_t* os) -> bool {
      Synth& s = *self(p);
      const double v[2] = {s.core.param(pqtest::kGain), s.core.param(pqtest::kLatency)};
      const uint64_t c = s.core.counter();
      return os->write(os, v, sizeof v) == int64_t(sizeof v) && os->write(os, &c, sizeof c) == int64_t(sizeof c);
    },
    [](const clap_plugin_t* p, const clap_istream_t* is) -> bool {
      Synth& s = *self(p);
      double v[2];
      uint64_t c = 0;
      if (is->read(is, v, sizeof v) != int64_t(sizeof v) || is->read(is, &c, sizeof c) != int64_t(sizeof c)) return false;
      s.core.setParam(pqtest::kGain, v[0]);
      s.core.setParam(pqtest::kLatency, v[1]);
      s.core.setCounter(c);
      return true;
    }};

const clap_plugin_gui_t kGui{
    [](const clap_plugin_t*, const char* api, bool floating) -> bool {
      return !floating && std::strcmp(api, CLAP_WINDOW_API_WIN32) == 0;
    },
    [](const clap_plugin_t*, const char** api, bool* floating) -> bool {
      *api = CLAP_WINDOW_API_WIN32;
      *floating = false;
      return true;
    },
    [](const clap_plugin_t*, const char* api, bool floating) -> bool {  // create
      pqtest::useEditorStack();  // VP.6b
      return !floating && std::strcmp(api, CLAP_WINDOW_API_WIN32) == 0;
    },
    [](const clap_plugin_t* p) {
      Synth& s = *self(p);
      pqtest::destroyEditor(s.editor);
      s.editor = nullptr;
    },
    [](const clap_plugin_t*, double scale) -> bool { return scale > 0.0; },  // VP.6: the host's set_scale (it then sets the size)
    [](const clap_plugin_t* p, uint32_t* w, uint32_t* h) -> bool {
      *w = self(p)->editorW;
      *h = self(p)->editorH;
      return true;
    },
    [](const clap_plugin_t*) -> bool { return (pqtest::mode() & kPqModeFixedSize) == 0; },  // can_resize (PB.5)
    [](const clap_plugin_t*, clap_gui_resize_hints_t* hints) -> bool {
      hints->can_resize_horizontally = (pqtest::mode() & kPqModeFixedSize) == 0;
      hints->can_resize_vertically = (pqtest::mode() & kPqModeFixedSize) == 0;
      hints->preserve_aspect_ratio = false;
      return true;
    },
    [](const clap_plugin_t*, uint32_t* w, uint32_t* h) -> bool {
      *w = std::max<uint32_t>(*w, pqtest::kEditorMinW);
      *h = std::max<uint32_t>(*h, pqtest::kEditorMinH);
      return true;
    },
    [](const clap_plugin_t* p, uint32_t w, uint32_t h) -> bool {
      Synth& s = *self(p);
      pqtest::misbehaveOnSize();  // PB.6
      s.editorW = std::max<uint32_t>(w, pqtest::kEditorMinW);
      s.editorH = std::max<uint32_t>(h, pqtest::kEditorMinH);
      pqtest::resizeEditor(s.editor, int(s.editorW), int(s.editorH));
      if ((pqtest::mode() & kPqModeResizeEcho) != 0)  // PB.6: asks for one px more, from inside set_size
        if (auto* g = static_cast<const clap_host_gui_t*>(s.host->get_extension(s.host, CLAP_EXT_GUI)))
          g->request_resize(s.host, s.editorW + 1, s.editorH);
      return true;
    },
    [](const clap_plugin_t* p, const clap_window_t* w) -> bool {
      Synth& s = *self(p);
      pqtest::destroyEditor(s.editor);
      s.editor = pqtest::createEditor(w->win32, int(s.editorW), int(s.editorH));
      return s.editor != nullptr;
    },
    [](const clap_plugin_t*, const clap_window_t*) -> bool { return false; },
    [](const clap_plugin_t*, const char*) {},
    [](const clap_plugin_t* p) -> bool {
      ShowWindow(static_cast<HWND>(self(p)->editor), SW_SHOW);
      return true;
    },
    [](const clap_plugin_t* p) -> bool {
      ShowWindow(static_cast<HWND>(self(p)->editor), SW_HIDE);
      return true;
    }};

// ---- the plugin -------------------------------------------------------------------------------------------------------

const clap_plugin_t* create(const clap_host_t* host) {
  auto* s = new Synth();
  s->host = host;
  s->events.reserve(2048);
  s->plugin.desc = &kDesc;
  s->plugin.plugin_data = s;
  s->plugin.init = [](const clap_plugin_t* p) -> bool {
    if (!pqtest::onOleSta()) return false;  // VP.6b
    Synth& x = *self(p);
    x.hostLatency = static_cast<const clap_host_latency_t*>(x.host->get_extension(x.host, CLAP_EXT_LATENCY));
    return true;
  };
  s->plugin.destroy = [](const clap_plugin_t* p) {
    Synth* x = self(p);
    pqtest::destroyEditor(x->editor);
    delete x;
  };
  s->plugin.activate = [](const clap_plugin_t* p, double sr, uint32_t, uint32_t maxFrames) -> bool {
    Synth& x = *self(p);
    x.sampleRate = sr;
    x.core.activate(sr, maxFrames);
    x.reportedLatency = x.core.latencyFrames();
    PqTestLogEntry l;
    l.kind = kPqLogActivate;
    pqtest::logEvent(l);
    // VP.13a: CLAP allows latency.changed during activate; this mode does it every time (the host must not restart).
    if ((pqtest::mode() & kPqModeLatencyEveryActivate) != 0 && x.hostLatency != nullptr) x.hostLatency->changed(x.host);
    x.active = true;
    return true;
  };
  s->plugin.deactivate = [](const clap_plugin_t* p) { self(p)->active = false; };
  s->plugin.start_processing = [](const clap_plugin_t*) -> bool { return true; };
  s->plugin.stop_processing = [](const clap_plugin_t*) {};
  s->plugin.reset = [](const clap_plugin_t*) {};
  s->plugin.process = [](const clap_plugin_t* p, const clap_process_t* proc) -> clap_process_status {
    Synth& x = *self(p);
    readEvents(x, proc->in_events);
    if (const clap_event_transport_t* tr = proc->transport) {  // SW.1: what the host says the transport is
      auto q = [](clap_beattime b) { return double(b) / double(CLAP_BEATTIME_FACTOR); };
      auto smp = [&](clap_sectime s) { return int64_t(std::llround(double(s) / double(CLAP_SECTIME_FACTOR) * x.sampleRate)); };
      PqTestTransport t;
      t.flags = ((tr->flags & CLAP_TRANSPORT_IS_PLAYING) ? kPqTrPlaying : 0u) |
                ((tr->flags & CLAP_TRANSPORT_IS_LOOP_ACTIVE) ? kPqTrLoop : 0u) |
                ((tr->flags & CLAP_TRANSPORT_HAS_SECONDS_TIMELINE) ? kPqTrSamplePos : 0u) |
                ((tr->flags & CLAP_TRANSPORT_HAS_BEATS_TIMELINE) ? kPqTrBar : 0u);
      t.samplePos = smp(tr->song_pos_seconds);
      t.steadyPos = proc->steady_time;
      t.ppq = q(tr->song_pos_beats);
      t.barStartPpq = q(tr->bar_start);
      t.loopStartPpq = q(tr->loop_start_beats);
      t.loopEndPpq = q(tr->loop_end_beats);
      t.loopStartSample = smp(tr->loop_start_seconds);
      t.loopEndSample = smp(tr->loop_end_seconds);
      t.sigNumerator = tr->tsig_num;
      t.sigDenominator = tr->tsig_denom;
      pqtest::logTransport(t);
    }
    const uint32_t before = x.core.latencyFrames();
    if (proc->audio_outputs_count > 0)
      x.core.process(x.events.data(), uint32_t(x.events.size()), proc->audio_outputs[0].data32,
                     proc->audio_outputs[0].channel_count, proc->frames_count);
    if (x.core.latencyFrames() != before) latencyMaybeChanged(x);
    return CLAP_PROCESS_CONTINUE;
  };
  s->plugin.get_extension = [](const clap_plugin_t*, const char* id) -> const void* {
    if (!std::strcmp(id, CLAP_EXT_AUDIO_PORTS)) return &kAudioPorts;
    if (!std::strcmp(id, CLAP_EXT_NOTE_PORTS)) return &kNotePorts;
    if (!std::strcmp(id, CLAP_EXT_PARAMS)) return &kParams;
    if (!std::strcmp(id, CLAP_EXT_LATENCY)) return &kLatency;
    if (!std::strcmp(id, CLAP_EXT_TAIL)) return &kTail;
    if (!std::strcmp(id, CLAP_EXT_STATE)) return &kState;
    if (!std::strcmp(id, CLAP_EXT_GUI)) return &kGui;
    return nullptr;
  };
  s->plugin.on_main_thread = [](const clap_plugin_t*) {
    PqTestLogEntry l;
    l.kind = kPqLogMainThread;
    pqtest::logEvent(l);
  };
  return &s->plugin;
}

const clap_plugin_factory_t kFactory{
    [](const clap_plugin_factory_t*) -> uint32_t { return 1; },
    [](const clap_plugin_factory_t*, uint32_t i) -> const clap_plugin_descriptor_t* { return i == 0 ? &kDesc : nullptr; },
    [](const clap_plugin_factory_t*, const clap_host_t* host, const char* id) -> const clap_plugin_t* {
      return std::strcmp(id, kDesc.id) == 0 ? create(host) : nullptr;
    }};

}  // namespace

extern "C" __declspec(dllexport) const clap_plugin_entry_t clap_entry = {
    CLAP_VERSION_INIT,
    [](const char*) -> bool { return true; },
    [] {},
    [](const char* id) -> const void* { return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &kFactory : nullptr; }};
