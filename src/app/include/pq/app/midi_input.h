#pragma once

// MIDI input ports (T6.4; docs/plans/M6.md "### T6.4"): the app's side of live MIDI input.
//
// MidiSource is the system's MIDI input API (makeWinMmSource(): RtMidi with the WinMM backend; tests: a fake). Each
// open port calls a plain callback on the source's own thread with one complete message (no running status). The
// service's callback does exactly two things: stamp the message with the host clock (engine::qpcNow100ns) and push a
// 16-byte engine::RawMidi into that port's SPSC ring (engine::LivePorts, owned by the ProjectLink and consumed by the
// engine), then tells the link (ProjectLink::signalActivity, KB.3: two atomics; only the first message after the
// views' signal polls stopped calls the link's notify, which posts one event to the UI thread so the meters re-arm),
// and TU.2b: hands note messages to the link's UI note feed (ProjectLink::feedMidiNote: one more ring push while a view
// listens; its notify posts one event per burst).
// SysEx, MIDI clock and other system messages are ignored. No lock, no allocation on that path but that one post.
//
// MidiInputService (UI thread) keeps the user's port settings (Preferences → MIDI: a port's "Track" and "Remote" switches,
// its pitch-bend range; persisted in the user settings file, "midi" section), enumerates the source's ports, opens those
// with a switch on that are connected (each gets one of the kLivePorts ring indices while open), closes the rest, and
// tells the link (ProjectLink::setLivePorts: the routes name ports). refresh() runs at start, when the device list may
// have changed (a hardware change: AudioDeviceManager::poll) and whenever the preferences ask for the list. A port that
// goes away (unplugged, switched off, "Track" switched off) gets All Notes Off on every channel pushed after its close:
// none of its notes stays stuck.
//
// AQ.15: only what the user changed is saved, and a remembered port that is not connected is listed only then: every
// other port has defaultMidiPort's settings. That is both switches on (as Live does for a controller it sees first), but
// for a device's further ports, which Windows calls "MIDIIN2 (<device>)" and so on: their notes reach no track until the
// user says so. A keyboard talks to a DAW there, and what it says is no music: a Launchkey answers another program's
// greeting with a note-on for key 12 that no note-off follows (a 16 Hz tone, for good). Its controllers work. The first
// note such a port sends is told in the status line, so that an instrument that plays there is not just silent.
//
// While a port is open the audio output does not suspend in the background (AudioOutput::setKeepRunning): a MIDI note
// played into a backgrounded pqdaw must sound, and waking a suspended stream from the MIDI thread would need a lock.

#include <atomic>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "pq/core/result.h"
#include "pq/engine/live_input.h"
#include "pq/views/prefs/audio_prefs.h"

namespace pq::app {

class ProjectLink;

// One message as a port delivers it: status byte first. Called on the source's thread; must be wait-free.
using MidiCallback = void (*)(void* user, const uint8_t* bytes, size_t size) noexcept;

class MidiInPort {
public:
  virtual ~MidiInPort() = default;  // closes the port if close() was not called
  // Closes the port: no callback runs after it returns. A failure (an unplugged device) is a message, never a throw.
  virtual Status close() noexcept { return Ok{}; }
};

// Closes an RtMidiIn (`In`: a fake in the tests) and destroys it. RtMidi 6.0.0's WinMM closePort on an unplugged device
// throws after it has closed the handle and freed the sysex buffers, with the port still marked connected: its
// destructor would close again, a double free and a throw out of a noexcept destructor (std::terminate: the crash of
// 2026-12-20). The half-closed object is leaked instead: a few hundred bytes, nothing left open.
template <class In>
Status closeRtMidiIn(std::unique_ptr<In>& in) noexcept {
  if (!in) return Ok{};
  const char* what = "unknown error";
  try {
    try {
      in->cancelCallback();
      in->closePort();
      in.reset();
      return Ok{};
    } catch (const std::exception& e) {
      what = e.what();
      (void)in.release();
      return Error{ErrorCode::Device, std::string("closing the MIDI port: ") + what, {}};
    }
  } catch (...) {  // not a std::exception, or no memory for the message
    (void)in.release();
    return Error{ErrorCode::Device, {}, {}};
  }
}

class MidiSource {
public:
  virtual ~MidiSource() = default;
  // The input ports now (names as the system shows them; duplicates get " 2", " 3" appended by the source). May throw,
  // as open() may: the service keeps the ports it has and logs the failure (lastError()).
  virtual std::vector<std::string> portNames() = 0;
  virtual Result<std::unique_ptr<MidiInPort>> open(const std::string& name, MidiCallback cb, void* user) = 0;
};

// RtMidi 6.0.0, WinMM backend (the only one built).
std::unique_ptr<MidiSource> makeWinMmSource();

// The names of the system's list as portNames() gives them: the second of two equal ones gets " 2" (and so on).
std::vector<std::string> uniquePortNames(const std::vector<std::string>& names);

struct MidiPortSetting {
  std::string name;
  bool track = true;            // Live's "Track" switch: its notes reach the tracks that listen
  bool remote = true;           // Live's "Remote" (AQ.15): its controllers move what they are mapped to, and can be learned
  float bendSemitones = 2.0f;   // pitch-bend range
  views::MidiMpe mpe = views::MidiMpe::Auto;  // VP.10 (engine/live_input.h "MPE")
  friend bool operator==(const MidiPortSetting&, const MidiPortSetting&) = default;
};
// AQ.15: port `name`'s settings while the user has changed none (see above).
MidiPortSetting defaultMidiPort(std::string name);

class MidiInputService {
public:
  // `save` persists the settings after every change (null: not persisted): those that are not a port's defaults. `link`
  // must outlive the service, or its place in it (retarget).
  MidiInputService(ProjectLink& link, std::unique_ptr<MidiSource> source, std::vector<MidiPortSetting> settings,
                   std::function<void(const std::vector<MidiPortSetting>&)> save = nullptr);
  ~MidiInputService();  // closes every port (All Notes Off for each)
  MidiInputService(const MidiInputService&) = delete;
  MidiInputService& operator=(const MidiInputService&) = delete;

  // TB.5: another project gets the ports from now on (none is closed: opening one takes tens of ms); what they hold in
  // the last one is let go of there. On return no port's thread touches the last one any more. UI thread.
  void retarget(ProjectLink& next);
  // Re-enumerates, opens / closes ports to match the settings, updates the link. UI thread.
  void refresh();
  // Preferences → MIDI: the connected ports in the source's order, then the others whose settings the user changed.
  std::vector<views::MidiPortEntry> ports();
  void setPort(MidiPortSetting to);  // the settings of the port of that name
  // Called with true when the first port opens and false when the last closes (AudioOutput::setKeepRunning).
  void setOpenListener(std::function<void(bool)> fn) { onOpen_ = std::move(fn); }

  const std::vector<MidiPortSetting>& settings() const noexcept { return settings_; }
  std::vector<std::string> openPorts() const;  // by ring index ("" = free)
  const std::string& lastError() const noexcept { return lastError_; }

private:
  struct Open {
    std::string name;
    uint32_t index = 0;            // LivePorts ring
    bool track = false;            // opened with "Track" on: it may hold notes
    std::unique_ptr<MidiInPort> port;
    struct Ctx {
      Ctx(ProjectLink* l, uint8_t i) : link(l), index(i) {}
      std::atomic<ProjectLink*> link;    // TB.5: whose rings (livePorts) this port's thread fills
      std::atomic<bool> inside{false};   // ... and while it does
      const uint8_t index;
    };
    std::unique_ptr<Ctx> ctx;      // the callback's user pointer (stable address)
  };
  static void onMessage(void* user, const uint8_t* bytes, size_t size) noexcept;
  MidiPortSetting& settingFor(const std::string& name);
  void save();
  void close(Open& o);
  void letGo(const Open& o, ProjectLink& link);  // All Notes Off, the wheel centred, on every channel of its ring
  void publish();
  void fail(std::string message);  // lastError_ + the log

  ProjectLink* link_;
  std::unique_ptr<MidiSource> source_;
  std::vector<MidiPortSetting> settings_;
  std::function<void(const std::vector<MidiPortSetting>&)> save_;
  std::function<void(bool)> onOpen_;
  std::vector<std::string> present_;  // the source's ports at the last refresh
  std::vector<Open> open_;
  bool anyOpen_ = false;
  std::string lastError_;
};

}  // namespace pq::app
