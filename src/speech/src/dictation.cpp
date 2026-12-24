#include "pq/speech/dictation.h"

#include <algorithm>
#include <chrono>
#include <exception>

#include "pq/speech/segmenter.h"

namespace pq::speech {

Dictation::Dictation(Hooks hooks) : hooks_(std::move(hooks)), alive_(std::make_shared<Dictation*>(this)) {}

Dictation::~Dictation() {
  *alive_ = nullptr;  // on the UI thread, as every posted call: none runs from here on
  stopCapture_.store(true);
  hooks_.recogniser->cancel();
  {
    const std::lock_guard lk(m_);
    jobs_.clear();
    quit_ = true;
  }
  cv_.notify_all();
  if (capture_.joinable()) capture_.join();
  if (worker_.joinable()) worker_.join();
}

void Dictation::toUi(std::function<void(Dictation&)> f) {
  hooks_.post([alive = std::weak_ptr<Dictation*>(alive_), f = std::move(f)] {
    if (const auto a = alive.lock(); a && *a != nullptr) f(**a);
  });
}

void Dictation::tell() {
  if (hooks_.onStatus) hooks_.onStatus(status_);
}

void Dictation::start() {
  if (status_.state == State::Starting || status_.state == State::Listening) return;
  stopCapture_.store(true);
  if (capture_.joinable()) capture_.join();  // the last one: at most one read (100 ms) from its end
  stopCapture_.store(false);
  hooks_.recogniser->resume();
  const uint32_t pending = status_.pending;  // started again while the last words are written down: they still come
  status_ = {};
  status_.state = State::Starting;
  status_.pending = pending;
  capturing_ = true;
  const uint64_t session = ++session_;
  if (!worker_.joinable()) worker_ = std::thread([this] { work(); });
  queue(run_, {});  // the model loads while the first words are spoken
  capture_ = std::thread([this, session, run = run_] { capture(session, run); });
  tell();
}

void Dictation::stop() {
  if (status_.state != State::Starting && status_.state != State::Listening) return;
  stopCapture_.store(true);
  status_.state = State::Finishing;
  status_.speaking = false;
  tell();
}

void Dictation::cancel() {
  if (!active()) return;
  stopCapture_.store(true);
  hooks_.recogniser->cancel();
  {
    const std::lock_guard lk(m_);
    jobsOut_ -= static_cast<uint32_t>(jobs_.size());
    jobs_.clear();
  }
  ++run_;
  capturing_ = false;
  status_ = {};
  tell();
}

void Dictation::settle() {
  if (status_.state == State::Finishing && !capturing_ && status_.pending == 0) {
    status_.state = State::Off;
    status_.device.clear();
  }
  tell();
}

void Dictation::queue(uint64_t run, std::vector<float> phrase) {
  {
    const std::lock_guard lk(m_);
    ++jobsOut_;
    jobs_.push_back({run, std::move(phrase)});
  }
  cv_.notify_one();
}

void Dictation::fail(uint64_t run, std::string message) {
  stopCapture_.store(true);
  toUi([run, message = std::move(message)](Dictation& d) {
    if (run != d.run_ || !d.active()) return;
    d.status_.error = message;
    d.status_.state = State::Finishing;
    d.status_.speaking = false;
    d.settle();
  });
}

void Dictation::capture(uint64_t session, uint64_t run) {
  try {
    const std::unique_ptr<Microphone> mic = hooks_.microphone();
    if (auto name = mic->open(); !name) {
      fail(run, name.error().message);
    } else {
      toUi([session, device = *name](Dictation& d) {
        if (session != d.session_ || d.status_.state != State::Starting) return;
        d.status_.state = State::Listening;
        d.status_.device = device;
        d.tell();
      });
      Segmenter cut;
      std::vector<float> heard;
      std::vector<Segmenter::Phrase> phrases;
      const auto send = [&] {
        for (Segmenter::Phrase& p : phrases) {
          toUi([run](Dictation& d) {
            if (run != d.run_) return;
            ++d.status_.pending;
            d.tell();
          });
          queue(run, std::move(p));
        }
        phrases.clear();
      };
      size_t total = 0, told = 0;
      bool anySound = false;
      float peak = -120.0f;
      while (!stopCapture_.load()) {
        heard.clear();
        const auto ok = mic->read(heard);
        for (size_t at = 0; at < heard.size(); at += Segmenter::kFrame) {
          cut.push(std::span<const float>(heard).subspan(at, std::min(Segmenter::kFrame, heard.size() - at)), phrases);
          peak = std::max(peak, cut.levelDb());
        }
        send();
        total += heard.size();
        if (total - told >= kSampleRate / 15) {
          told = total;
          anySound = anySound || peak > -65.0f;
          toUi([session, peak, speaking = cut.speaking(), anySound, seconds = static_cast<double>(total) / kSampleRate](Dictation& d) {
            if (session != d.session_ || d.status_.state != State::Listening) return;
            d.status_.levelDb = peak;
            d.status_.speaking = speaking;
            d.status_.heard = anySound;
            d.status_.seconds = seconds;
            d.tell();
          });
          peak = -120.0f;
        }
        if (!ok) {
          fail(run, ok.error().message);
          break;
        }
      }
      cut.finish(phrases);  // the words being spoken when it was stopped
      send();
    }
  } catch (const std::exception& e) {
    fail(run, std::string("The microphone failed: ") + e.what());
  }
  toUi([session](Dictation& d) {
    if (session != d.session_ || !d.capturing_) return;
    d.capturing_ = false;
    if (d.status_.state != State::Off) d.status_.state = State::Finishing;  // whatever ended it, nobody listens any more
    d.settle();
  });
}

void Dictation::work() {
  std::string before;  // the end of what was said, for the next phrase
  uint64_t beforeRun = 0;
  for (;;) {
    Job job;
    {
      std::unique_lock lk(m_);
      cv_.wait(lk, [this] { return quit_ || !jobs_.empty(); });
      if (quit_) return;
      job = std::move(jobs_.front());
      jobs_.pop_front();
    }
    std::string text;
    try {
      if (const auto loaded = hooks_.recogniser->load(); !loaded) fail(job.run, loaded.error().message);
      else if (!job.phrase.empty()) text = hooks_.recogniser->transcribe(job.phrase, job.run == beforeRun ? before : std::string_view{});
    } catch (const std::exception& e) {
      fail(job.run, std::string("Writing it down failed: ") + e.what());
    }
    if (job.phrase.empty()) {
      --jobsOut_;
      toUi([](Dictation& d) {
        if (d.idle()) d.tell();
      });
      continue;
    }
    if (!text.empty()) {
      constexpr size_t kBefore = 160;
      if (beforeRun != job.run) before.clear();
      beforeRun = job.run;
      before += (before.empty() ? "" : " ") + text;
      if (before.size() > kBefore) {  // from a word's start on
        const size_t space = before.find(' ', before.size() - kBefore);
        before.erase(0, space == std::string::npos ? before.size() : space + 1);
      }
    }
    --jobsOut_;
    toUi([run = job.run, text = std::move(text)](Dictation& d) {
      if (run != d.run_) {  // cancelled meanwhile
        if (d.idle()) d.tell();
        return;
      }
      if (d.status_.pending > 0) --d.status_.pending;
      if (!text.empty() && d.hooks_.onText) d.hooks_.onText(text);
      d.settle();
    });
  }
}

}  // namespace pq::speech
