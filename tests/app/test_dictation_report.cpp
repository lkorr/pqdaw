// DC.1: dictation in the F12 report through the app's BugReporter, with a scripted microphone and recogniser: the words
// go into the open panel, on the end of the draft once it is closed, and Submit waits for the last of them.
#include <doctest/doctest.h>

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

// A second of "voice", then silence for as long as it is asked; `phrases` more of them, a second apart, when told to.
class Voice final : public speech::Microphone {
public:
  explicit Voice(std::string error) : error_(std::move(error)) {}
  Result<std::string> open() override {
    if (!error_.empty()) return Error{ErrorCode::Device, error_, {}};
    return std::string("Test mic");
  }
  Status read(std::vector<float>& out) override {
    for (int i = 0; i < 160; ++i, ++at_)
      out.push_back(at_ < speech::kSampleRate ? 0.1f * std::sin(0.07f * static_cast<float>(at_)) : 0.0f);
    std::this_thread::sleep_for(std::chrono::microseconds(500));
    return Ok{};
  }

private:
  std::string error_;
  uint32_t at_ = 0;
};

struct Words {
  std::atomic<bool> hold{false};
  std::string text = "The knob sticks.";
};
class Writer final : public speech::Recogniser {
public:
  explicit Writer(Words& w) : w_(w) {}
  Status load() override { return Ok{}; }
  std::string transcribe(std::span<const float>, std::string_view) override {
    while (w_.hold.load() && !cancelled_.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return cancelled_.load() ? std::string{} : w_.text;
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
    bug->setDictationParts({[this] { return std::make_unique<Voice>(micError); }, [this] { return std::make_unique<Writer>(words); }});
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
  SUBCASE("the reporter goes while it writes") { r.bug.reset(); }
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
