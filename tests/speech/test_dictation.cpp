// DC.1: dictation. The phrase cutter on synthetic speech, the threads and states with a scripted microphone and
// recogniser. The real recogniser and microphone are tried by hand (the model is no part of the build).
#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <numbers>
#include <thread>

#include "pq/speech/dictation.h"
#include "pq/speech/segmenter.h"

using namespace pq;
using namespace pq::speech;

namespace {

// Seconds of "voice" (syllables: a tone whose level dips 5 times a second) or of room noise.
void addVoice(std::vector<float>& x, double seconds, float gain = 0.1f) {
  const auto n = static_cast<size_t>(seconds * kSampleRate);
  for (size_t i = 0; i < n; ++i) {
    const double t = static_cast<double>(i) / kSampleRate;
    x.push_back(gain * static_cast<float>(std::sin(2.0 * std::numbers::pi * 180.0 * t) * (0.55 + 0.45 * std::cos(2.0 * std::numbers::pi * 5.0 * t))));
  }
}
void addRoom(std::vector<float>& x, double seconds, float gain = 0.0005f) {
  uint32_t r = static_cast<uint32_t>(x.size()) * 2654435761u + 1u;
  const auto n = static_cast<size_t>(seconds * kSampleRate);
  for (size_t i = 0; i < n; ++i) {
    r = r * 1664525u + 1013904223u;
    x.push_back(gain * (static_cast<float>(r >> 8) / 8388608.0f - 1.0f));
  }
}
double secondsOf(const Segmenter::Phrase& p) { return static_cast<double>(p.size()) / kSampleRate; }

// The UI thread of the tests: posted calls wait until run().
struct UiQueue {
  std::mutex m;
  std::vector<std::function<void()>> calls;
  void post(std::function<void()> f) {
    const std::lock_guard lk(m);
    calls.push_back(std::move(f));
  }
  void run() {
    std::vector<std::function<void()>> now;
    {
      const std::lock_guard lk(m);
      now.swap(calls);
    }
    for (auto& f : now) f();
  }
  template <class Done>
  bool until(Done done) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < end) {
      run();
      if (done()) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
  }
};

struct Script {
  std::vector<float> sound;    // handed out 10 ms at a time, then silence
  std::string openError, readError;  // readError: once the sound is through
  std::string loadError;
  std::vector<std::string> texts;    // one per phrase
  std::vector<std::string> befores;  // what transcribe was given
  std::atomic<bool> slowLoad{false};  // load waits
  std::atomic<bool> slowCancel{false};  // a cancelled transcribe goes on until this is over
  std::atomic<bool> hold{false};     // transcribe waits (or until it is cancelled)
  std::atomic<int> phrases{0}, loads{0};
  std::mutex m;
};

class ScriptMicrophone final : public Microphone {
public:
  explicit ScriptMicrophone(Script& s) : s_(s) {}
  Result<std::string> open() override {
    if (!s_.openError.empty()) return Error{ErrorCode::Device, s_.openError, {}};
    return std::string("Test mic");
  }
  pq::Status read(std::vector<float>& out) override {
    const size_t n = std::min<size_t>(160, s_.sound.size() - at_);
    out.insert(out.end(), s_.sound.begin() + static_cast<std::ptrdiff_t>(at_), s_.sound.begin() + static_cast<std::ptrdiff_t>(at_ + n));
    at_ += n;
    if (n == 0) {
      if (!s_.readError.empty()) return Error{ErrorCode::Device, s_.readError, {}};
      out.insert(out.end(), 160, 0.0f);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return Ok{};
  }

private:
  Script& s_;
  size_t at_ = 0;
};

class ScriptRecogniser final : public Recogniser {
public:
  explicit ScriptRecogniser(Script& s) : s_(s) {}
  pq::Status load() override {
    ++s_.loads;
    while (s_.slowLoad.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (!s_.loadError.empty()) return Error{ErrorCode::NotFound, s_.loadError, {}};
    return Ok{};
  }
  std::string transcribe(std::span<const float>, std::string_view before) override {
    const int i = s_.phrases++;
    while (s_.hold.load() && !cancelled_.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    while (s_.slowCancel.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (cancelled_.load()) return {};
    const std::lock_guard lk(s_.m);
    s_.befores.emplace_back(before);
    return static_cast<size_t>(i) < s_.texts.size() ? s_.texts[static_cast<size_t>(i)] : std::string{};
  }
  void cancel() noexcept override { cancelled_.store(true); }
  void resume() noexcept override { cancelled_.store(false); }

private:
  Script& s_;
  std::atomic<bool> cancelled_{false};
};

struct Rig {
  Script script;
  UiQueue ui;
  std::vector<std::string> said;
  std::vector<Dictation::State> states;  // every change
  size_t statuses = 0;
  std::unique_ptr<Dictation> d;
  void open() {
    Dictation::Hooks h;
    h.post = [this](std::function<void()> f) { ui.post(std::move(f)); };
    h.onText = [this](const std::string& t) { said.push_back(t); };
    h.onStatus = [this](const Dictation::Status& s) {
      ++statuses;
      if (states.empty() || states.back() != s.state) states.push_back(s.state);
    };
    h.microphone = [this] { return std::make_unique<ScriptMicrophone>(script); };
    h.recogniser = std::make_unique<ScriptRecogniser>(script);
    d = std::make_unique<Dictation>(std::move(h));
  }
};
using State = Dictation::State;

}  // namespace

TEST_CASE("dictation (DC.1): speech is cut into phrases at its pauses, whatever the size of the pieces it comes in") {
  std::vector<float> x;
  addRoom(x, 1.0);
  addVoice(x, 2.0);
  addRoom(x, 0.4);  // a breath: no cut
  addVoice(x, 1.0);
  addRoom(x, 1.0);  // a pause
  addVoice(x, 1.5);
  addRoom(x, 1.0);
  for (const size_t piece : {size_t{160}, size_t{320}, size_t{441}, size_t{5000}, x.size()}) {
    CAPTURE(piece);
    Segmenter s;
    std::vector<Segmenter::Phrase> out;
    for (size_t at = 0; at < x.size(); at += piece) s.push(std::span<const float>(x).subspan(at, std::min(piece, x.size() - at)), out);
    s.finish(out);
    REQUIRE(out.size() == 2);
    CHECK(secondsOf(out[0]) == doctest::Approx(0.3 + 3.4 + 0.24).epsilon(0.03));  // with its pre-roll and tail
    CHECK(secondsOf(out[1]) == doctest::Approx(0.3 + 1.5 + 0.24).epsilon(0.05));
  }
}

TEST_CASE("dictation (DC.1): a click and a noisy room are no phrase, a quiet voice is, and stopping keeps the words under way") {
  std::vector<Segmenter::Phrase> out;
  {
    Segmenter s;
    std::vector<float> x;
    addRoom(x, 1.0);
    addVoice(x, 0.08, 0.5f);
    addRoom(x, 2.0);
    s.push(x, out);
    s.finish(out);
    CHECK(out.empty());
  }
  {  // a fan at -45 dBFS: at the most the first moments, before the floor is known
    Segmenter s;
    std::vector<float> x;
    addRoom(x, 10.0, 0.01f);
    s.push(x, out);
    CHECK_FALSE(s.speaking());
    s.finish(out);
    CHECK(out.empty());
  }
  {
    Segmenter s;
    std::vector<float> x;
    addRoom(x, 1.0, 0.0002f);
    addVoice(x, 1.0, 0.004f);  // about -54 dBFS
    s.push(x, out);
    CHECK(s.speaking());
    s.finish(out);  // no pause after it
    REQUIRE(out.size() == 1);
    CHECK(secondsOf(out[0]) > 1.0);
  }
}

TEST_CASE("dictation (DC.1): someone who never pauses is cut after 20 s, nothing lost or doubled") {
  std::vector<float> x;
  addRoom(x, 0.5);
  const size_t from = x.size();
  addVoice(x, 50.0);
  for (size_t i = from; i < x.size(); ++i) x[i] += static_cast<float>(i) * 1e-9f;  // every sample tells its place
  Segmenter s;
  std::vector<Segmenter::Phrase> out;
  s.push(x, out);
  s.finish(out);
  REQUIRE(out.size() >= 3);
  std::vector<float> joined;
  for (const auto& p : out) {
    CHECK(secondsOf(p) <= 20.0);
    joined.insert(joined.end(), p.begin(), p.end());
  }
  REQUIRE(joined.size() <= x.size());
  REQUIRE(joined.size() >= x.size() - from);
  CHECK(std::equal(joined.begin(), joined.end(), x.end() - static_cast<std::ptrdiff_t>(joined.size())));
}

TEST_CASE("dictation (DC.1): the text comes phrase by phrase, the last words after the stop, each phrase given what came before") {
  Rig r;
  addRoom(r.script.sound, 0.5);
  addVoice(r.script.sound, 1.0);
  addRoom(r.script.sound, 1.0);
  addVoice(r.script.sound, 1.0);
  r.script.texts = {"The knob flickers.", "Only while it plays."};
  r.open();
  r.d->start();
  CHECK(r.d->status().state == State::Starting);
  REQUIRE(r.ui.until([&] { return r.said.size() == 1; }));
  CHECK(r.d->status().state == State::Listening);
  CHECK(r.d->status().device == "Test mic");
  REQUIRE(r.ui.until([&] { return r.d->status().seconds > 3.4; }));  // the second phrase is in, not ended by a pause
  CHECK(r.d->status().heard);
  r.d->stop();
  CHECK(r.d->status().state == State::Finishing);
  REQUIRE(r.ui.until([&] { return !r.d->active(); }));
  CHECK(r.said == std::vector<std::string>{"The knob flickers.", "Only while it plays."});
  CHECK(r.states == std::vector<State>{State::Starting, State::Listening, State::Finishing, State::Off});
  REQUIRE(r.script.befores.size() == 2);
  CHECK(r.script.befores[0].empty());
  CHECK(r.script.befores[1] == "The knob flickers.");
  CHECK(r.d->status().error.empty());
}

TEST_CASE("dictation (DC.1): started again while the last words are written down, both arrive in order") {
  Rig r;
  addVoice(r.script.sound, 1.0);
  r.script.texts = {"one", "two"};
  r.script.hold = true;
  r.open();
  r.d->start();
  REQUIRE(r.ui.until([&] { return r.d->status().seconds > 0.9; }));
  r.d->stop();
  REQUIRE(r.ui.until([&] { return r.d->status().pending == 1; }));
  r.d->start();
  CHECK(r.d->status().pending == 1);
  REQUIRE(r.ui.until([&] { return r.d->status().seconds > 0.9; }));
  r.d->stop();
  REQUIRE(r.ui.until([&] { return r.d->status().pending == 2; }));
  CHECK(r.d->active());
  r.script.hold = false;
  REQUIRE(r.ui.until([&] { return !r.d->active(); }));
  CHECK(r.said == std::vector<std::string>{"one", "two"});
}

TEST_CASE("dictation (DC.1): cancel drops what is not written down, and a new start works") {
  Rig r;
  addVoice(r.script.sound, 1.0);
  addRoom(r.script.sound, 1.0);
  r.script.texts = {"dropped", "kept"};
  r.script.hold = true;
  r.open();
  r.d->start();
  REQUIRE(r.ui.until([&] { return r.script.phrases.load() == 1; }));
  r.d->cancel();
  CHECK_FALSE(r.d->active());
  r.script.hold = false;
  r.d->start();
  REQUIRE(r.ui.until([&] { return r.said.size() == 1; }));
  CHECK(r.said[0] == "kept");
  r.d->stop();
  REQUIRE(r.ui.until([&] { return !r.d->active(); }));
  CHECK(r.said.size() == 1);
}

TEST_CASE("dictation (DC.1): no microphone, one that goes away and a missing model say so; words already said are kept") {
  SUBCASE("no microphone") {
    Rig r;
    r.script.openError = "No microphone";
    r.open();
    r.d->start();
    REQUIRE(r.ui.until([&] { return !r.d->active(); }));
    CHECK(r.d->status().error == "No microphone");
    r.script.openError.clear();  // plugged in
    r.d->start();
    CHECK(r.d->status().error.empty());
    REQUIRE(r.ui.until([&] { return r.d->status().state == State::Listening; }));
  }
  SUBCASE("unplugged") {
    Rig r;
    addVoice(r.script.sound, 1.0);
    r.script.readError = "unplugged";
    r.script.texts = {"said before"};
    r.open();
    r.d->start();
    REQUIRE(r.ui.until([&] { return !r.d->active(); }));
    CHECK(r.d->status().error == "unplugged");
    CHECK(r.said == std::vector<std::string>{"said before"});
  }
  SUBCASE("no model") {
    Rig r;
    r.script.loadError = "run the script";
    r.open();
    r.d->start();
    REQUIRE(r.ui.until([&] { return !r.d->active(); }));
    CHECK(r.d->status().error == "run the script");
    CHECK(r.said.empty());
  }
}

TEST_CASE("dictation (DC.1): it is idle, and says so, only once the model is read too, also after a cancel") {
  Rig r;
  r.script.slowLoad = true;
  bool cancelled = false;
  SUBCASE("no microphone") { r.script.openError = "No microphone"; }
  SUBCASE("cancelled") { cancelled = true; }
  r.open();
  CHECK(r.d->idle());
  r.d->start();
  REQUIRE(r.ui.until([&] { return r.script.loads.load() == 1; }));
  if (cancelled) r.d->cancel();
  REQUIRE(r.ui.until([&] { return !r.d->active(); }));
  CHECK_FALSE(r.d->idle());
  const size_t told = r.statuses;
  r.script.slowLoad = false;
  REQUIRE(r.ui.until([&] { return r.d->idle() && r.statuses > told; }));  // (the message follows the state)
}

TEST_CASE("dictation (DC.1): cancelled while a phrase is written down it is idle only when that has ended") {
  Rig r;
  addVoice(r.script.sound, 1.0);
  addRoom(r.script.sound, 1.0);
  r.script.slowCancel = true;
  r.script.hold = true;
  r.open();
  r.d->start();
  REQUIRE(r.ui.until([&] { return r.script.phrases.load() == 1; }));
  r.d->cancel();
  CHECK_FALSE(r.d->active());
  CHECK_FALSE(r.d->idle());
  const size_t told = r.statuses;
  r.script.slowCancel = false;
  REQUIRE(r.ui.until([&] { return r.d->idle() && r.statuses > told; }));
  CHECK(r.said.empty());
}

TEST_CASE("dictation (DC.1): closed while it listens and writes, it waits for neither; nothing arrives afterwards") {
  Rig r;
  addVoice(r.script.sound, 1.0);
  addRoom(r.script.sound, 1.0);
  r.script.texts = {"late"};
  r.script.hold = true;
  r.open();
  r.d->start();
  REQUIRE(r.ui.until([&] { return r.script.phrases.load() == 1; }));
  const auto t0 = std::chrono::steady_clock::now();
  r.d.reset();
  CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5));
  r.ui.run();
  CHECK(r.said.empty());
}

TEST_CASE("dictation (DC.1): the model's marks for noises are taken out of the text") {
  CHECK(withoutNoises(" [BLANK_AUDIO]") == "");
  CHECK(withoutNoises(" (music playing) The knob  sticks. *click*\n") == "The knob sticks.");
  CHECK(withoutNoises(" ...") == "");
  CHECK(withoutNoises(" f(x") == "f(x");
}
