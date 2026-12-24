// DC.1: dictation in the F12 report through the app's BugReporter, with a scripted microphone and recogniser: the words
// go into the open panel, on the end of the draft once it is closed, and Submit waits for the last of them.
#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "pq/app/bug_reporter.h"
#include "pq/app/sim_transport.h"
#include "pq/speech/dictation.h"
#include "pq/speech/segmenter.h"
#include "pq/ui/code_editor.h"
#include "pq/ui/test_driver.h"
#include "pq/views/bug_report/bug_panel.h"
#include "pq/views/shell/shell.h"

using namespace pq;
using namespace pq::app;
namespace fs = std::filesystem;
namespace br = pq::views::bugreport;

namespace {

struct Words {
  std::atomic<bool> hold{false};
  std::atomic<uint32_t> parts{1};  // how often the voice speaks so far
  std::atomic<size_t> written{0};
  std::vector<std::string> texts{"The knob sticks."};  // one per time it is asked, then the last again
};

// A second of "voice" and a second and a half of silence, as many times as Words::parts says; then nothing comes.
class Voice final : public speech::Microphone {
public:
  Voice(std::string error, Words& w) : error_(std::move(error)), w_(w) {}
  Result<std::string> open() override {
    if (!error_.empty()) return Error{ErrorCode::Device, error_, {}};
    return std::string("Test mic");
  }
  Status read(std::vector<float>& out) override {
    constexpr uint32_t kPart = speech::kSampleRate * 5 / 2;
    for (int i = 0; i < 160 && at_ < w_.parts.load() * kPart; ++i, ++at_)
      out.push_back(at_ % kPart < speech::kSampleRate ? 0.1f * std::sin(0.07f * static_cast<float>(at_)) : 0.0f);
    std::this_thread::sleep_for(std::chrono::microseconds(500));
    return Ok{};
  }

private:
  std::string error_;
  Words& w_;
  uint32_t at_ = 0;
};

class Writer final : public speech::Recogniser {
public:
  explicit Writer(Words& w) : w_(w) {}
  Status load() override { return Ok{}; }
  std::string transcribe(std::span<const float>, std::string_view) override {
    while (w_.hold.load() && !cancelled_.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return cancelled_.load() ? std::string{} : w_.texts[std::min(w_.written++, w_.texts.size() - 1)];
  }
  void cancel() noexcept override { cancelled_.store(true); }
  void resume() noexcept override { cancelled_.store(false); }

private:
  Words& w_;
  std::atomic<bool> cancelled_{false};
};

struct Rig {
  fs::path root;
  SimulatedTransport transport{[] { return 0.0; }};
  views::ViewContext ctx{transport};
  ui::TestDriver d{1280, 800};
  std::unique_ptr<views::Shell> shell;
  std::mutex m;
  std::vector<std::function<void()>> calls;  // posted to the UI thread
  Words words;
  std::string micError;
  std::unique_ptr<BugReporter> bug;

  Rig() {
    std::random_device rd;
    root = fs::temp_directory_path() / ("pq_dictate_" + std::to_string(rd()));
    fs::create_directories(root);
    auto s = views::Shell::create(d.tree(), ctx);
    REQUIRE(s.ok());
    shell = std::move(*s);
    d.tree().layoutNow();
    bug = std::make_unique<BugReporter>(*shell, nullptr, nullptr, root);
    bug->setPoster([this](std::function<void()> f) {
      const std::lock_guard lk(m);
      calls.push_back(std::move(f));
    });
    bug->setDictationParts({[this] { return std::make_unique<Voice>(micError, words); }, [this] { return std::make_unique<Writer>(words); }});
    ui::Image shot;
    shot.width = shot.height = 8;
    shot.rgba.assign(8 * 8 * 4, 128);
    bug->onKey(false, std::move(shot), {});
    REQUIRE(bug->panel() != nullptr);
    d.tree().layoutNow();
  }
  ~Rig() {
    bug.reset();
    shell.reset();
    std::error_code ec;
    fs::remove_all(root, ec);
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
  br::DictationView::State state() const { return bug->panel()->dictation().state; }
};
using State = br::DictationView::State;

}  // namespace

TEST_CASE("bug report dictation (DC.1, real dispatch): Dictate listens, the words come at the caret, a second click stops") {
  Rig r;
  r.d.type("First. ");
  r.d.click(r.d.center("overlay/bug-report/dictate"));
  REQUIRE(r.until([&] { return r.state() == State::Listening; }));
  CHECK(r.bug->panel()->dictation().note.find("Test mic") == 0);
  REQUIRE(r.until([&] { return r.bug->draft().text == "First. The knob sticks."; }));
  CHECK(r.bug->panel()->description().text() == r.bug->draft().text);
  r.d.click(r.d.center("overlay/bug-report/dictate"));
  REQUIRE(r.until([&] { return r.state() == State::Off; }));
  CHECK(r.bug->draft().text == "First. The knob sticks.");
}

TEST_CASE("bug report dictation (DC.1): Submit waits for the last words; the written report has them") {
  Rig r;
  r.words.hold = true;
  r.bug->dictate(true);
  REQUIRE(r.until([&] { return r.bug->dictation() != nullptr && r.bug->dictation()->status().pending == 1; }));
  r.bug->submit();
  REQUIRE(r.bug->panelOpen());  // still writing them down
  CHECK(r.bug->panel()->message().find("last words") != std::string::npos);
  r.words.hold = false;
  REQUIRE(r.until([&] { return !r.bug->lastWritten().empty(); }));
  CHECK_FALSE(r.bug->panelOpen());
  std::ifstream f(fs::path(r.bug->lastWritten()) / "report.md", std::ios::binary);
  const std::string report((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  CHECK(report.find("The knob sticks.") != std::string::npos);
  REQUIRE(r.until([&] { return r.bug->dictation() == nullptr; }));  // the model's memory goes with the panel
}

TEST_CASE("bug report dictation (DC.1): closing the panel keeps the words said, in the draft; Discard drops them") {
  Rig r;
  r.words.hold = true;
  r.bug->dictate(true);
  REQUIRE(r.until([&] { return r.bug->dictation() != nullptr && r.bug->dictation()->status().pending == 1; }));
  SUBCASE("closed") {
    r.bug->close();
    CHECK_FALSE(r.bug->panelOpen());
    r.words.hold = false;
    REQUIRE(r.until([&] { return r.bug->dictation() == nullptr; }));
    CHECK(r.bug->draft().text == "The knob sticks.");
    CHECK(r.bug->lastWritten().empty());
  }
  SUBCASE("discarded") {
    r.bug->discard();
    r.words.hold = false;
    REQUIRE(r.until([&] { return r.bug->dictation() == nullptr; }));
    CHECK(r.bug->draft().text.empty());
  }
  SUBCASE("submitted, then discarded before the last words are there") {  // audit 12-24 views-1
    r.bug->submit();
    REQUIRE(r.bug->panelOpen());
    r.d.tree().layoutNow();
    r.d.click(r.d.center("overlay/bug-report/discard"));
    CHECK_FALSE(r.bug->panelOpen());
    CHECK(r.bug->draft().text.empty());
    CHECK(r.bug->draft().shots.empty());
    CHECK(r.ctx.status() == "Bug report discarded");
    r.words.hold = false;
    REQUIRE(r.until([&] { return r.bug->dictation() == nullptr; }));
    r.bug->waitForWrite();
    r.run();
    CHECK(r.bug->lastWritten().empty());
    CHECK(fs::is_empty(r.root));  // no folder of a report
  }
  SUBCASE("the reporter goes while it writes") { r.bug.reset(); }
}

TEST_CASE("bug report dictation (BR25): without a panel the next input ends what is left of it") {
  Rig r;
  ui::InputEvent move;
  move.kind = ui::InputKind::Pointer;
  move.pointer.type = ui::PointerType::Move;
  SUBCASE("a release that did not come through is made up for") {
    r.bug->dictate(true);
    REQUIRE(r.until([&] { return !r.bug->draft().text.empty(); }));
    r.bug->dictate(false);
    REQUIRE(r.until([&] { return r.bug->dictation()->idle(); }));
    r.bug->recordInput(move);
    CHECK(r.bug->dictation() != nullptr);  // the panel is open: it may go on
    r.bug->close();
    {
      const std::lock_guard lk(r.m);
      r.calls.clear();
    }
    REQUIRE(r.bug->dictation() != nullptr);
    const std::string said = r.bug->draft().text;
    r.bug->recordInput(move);
    CHECK(r.bug->dictation() == nullptr);
    CHECK(r.bug->draft().text == said);
  }
  SUBCASE("nothing listens without a panel") {
    r.bug->close();
    r.bug->dictate(true);
    REQUIRE(r.bug->dictation() != nullptr);
    r.bug->recordInput(move);
    CHECK((r.bug->dictation() == nullptr || r.bug->dictation()->status().state == speech::Dictation::State::Finishing));
    REQUIRE(r.until([&] { return r.bug->dictation() == nullptr; }));
  }
  SUBCASE("the last words of a closed panel still come") {
    r.words.hold = true;
    r.bug->dictate(true);
    REQUIRE(r.until([&] { return r.bug->dictation()->status().pending == 1; }));
    r.bug->close();
    r.bug->recordInput(move);
    REQUIRE(r.bug->dictation() != nullptr);
    r.words.hold = false;
    REQUIRE(r.until([&] { return r.bug->dictation() == nullptr; }));
    CHECK(r.bug->draft().text == "The knob sticks.");
  }
}

TEST_CASE("bug report dictation (DC.1): a microphone that does not open says why, and nothing is submitted by itself") {
  Rig r;
  r.micError = "No microphone";
  r.bug->dictate(true);
  r.bug->submit();
  REQUIRE(r.until([&] { return r.state() == State::Off; }));
  CHECK(r.bug->panel()->dictation().note == "No microphone");
  CHECK(r.bug->panelOpen());
  CHECK(r.bug->lastWritten().empty());
  CHECK(r.bug->panel()->message().find("Not submitted") == 0);
}

TEST_CASE("bug report dictation (DC.2, real dispatch): a sentence that goes on after a pause takes the place of its first half; what the "
          "user changed in it stays") {
  Rig r;
  r.words.texts = {"If you click on...", "If you click on a spot."};
  r.d.type("First. ");
  r.bug->dictate(true);
  REQUIRE(r.until([&] { return r.bug->draft().text == "First. If you click on"; }));
  std::string whole = "First. If you click on a spot.";
  SUBCASE("left alone") {}
  SUBCASE("typed elsewhere") {
    (void)r.d.press("Ctrl+Home");
    r.d.type("Hm. ");
    whole = "Hm. First. If you click on a spot.";
  }
  SUBCASE("typed into it") {
    for (int i = 0; i < 3; ++i) (void)r.d.press("Backspace");
    whole = "First. If you click a spot.";
  }
  r.words.parts = 2;
  (void)r.until([&] { return r.bug->draft().text == whole; });
  CHECK(r.bug->draft().text == whole);
  CHECK(r.bug->panel()->description().text() == whole);
}

TEST_CASE("bug report dictation (DC.2): the rest of a sentence finds its first half in the draft of a closed panel, too") {
  Rig r;
  r.words.texts = {"If you click on...", "If you click on a spot."};
  r.bug->dictate(true);
  REQUIRE(r.until([&] { return r.bug->draft().text == "If you click on"; }));
  r.words.hold = true;
  r.words.parts = 2;
  REQUIRE(r.until([&] { return r.bug->dictation()->status().pending == 1; }));
  bool submitted = false;
  SUBCASE("closed") { r.bug->close(); }
  SUBCASE("submitted") {
    submitted = true;
    r.bug->submit();
  }
  r.words.hold = false;
  REQUIRE(r.until([&] { return r.bug->dictation() == nullptr; }));
  if (submitted) {
    REQUIRE(r.until([&] { return !r.bug->lastWritten().empty(); }));
    std::ifstream f(fs::path(r.bug->lastWritten()) / "report.md", std::ios::binary);
    const std::string report((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    CHECK(report.find("If you click on a spot.") != std::string::npos);
    CHECK(report.find("If you click on If") == std::string::npos);
  } else {
    CHECK(r.bug->draft().text == "If you click on a spot.");
  }
}
