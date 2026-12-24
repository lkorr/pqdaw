#include "pq/speech/dictation.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <string_view>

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

void Dictation::queue(uint64_t run, Segmenter::Phrase phrase) {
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

// `next` belongs to the sentence whose sound has `samples` so far.
bool Dictation::goesOn(size_t samples, const Segmenter::Phrase& next) noexcept {
  constexpr float kPause = 4.0f;  // seconds
  constexpr size_t kLongest = size_t{15} * kSampleRate;
  return samples > 0 && next.pause < kPause && samples + next.samples.size() <= kLongest;
}

std::vector<Dictation::Job> Dictation::take(const Sentence& s) {
  std::vector<Job> out;
  std::unique_lock lk(m_);
  cv_.wait(lk, [this] { return quit_ || !jobs_.empty(); });
  if (quit_) return out;
  const auto next = [&] {
    out.push_back(std::move(jobs_.front()));
    jobs_.pop_front();
  };
  next();
  const Job& first = out.front();
  if (first.phrase.samples.empty()) return out;
  size_t samples = first.phrase.samples.size();
  if (first.run == s.run && goesOn(s.sound.size(), first.phrase)) samples += s.sound.size();
  while (!jobs_.empty() && jobs_.front().run == out.front().run && !jobs_.front().phrase.samples.empty() && goesOn(samples, jobs_.front().phrase)) {
    samples += jobs_.front().phrase.samples.size();
    next();
  }
  return out;
}

namespace {

// Whether `whole` is about the words of `part` (at most half of its letters differ) and more. Recognised with what follows, a
// sentence could come out without one of its halves.
bool goesBeyond(std::string_view whole, std::string_view part) {
  const auto letters = [](std::string_view s) {
    std::string out;
    for (const char c : s)
      if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out += c;
      else if (c >= 'A' && c <= 'Z') out += static_cast<char>(c - 'A' + 'a');
    return out;
  };
  const std::string a = letters(part), b = letters(whole);
  if (b.size() <= a.size()) return false;
  std::vector<size_t> row(b.size() + 1);  // the edits from a's start to each start of b
  for (size_t j = 0; j <= b.size(); ++j) row[j] = j;
  for (size_t i = 1; i <= a.size(); ++i) {
    size_t diagonal = row[0];
    row[0] = i;
    for (size_t j = 1; j <= b.size(); ++j) {
      const size_t same = diagonal + (a[i - 1] == b[j - 1] ? 0 : 1);
      diagonal = row[j];
      row[j] = std::min({same, row[j] + 1, row[j - 1] + 1});
    }
  }
  return *std::min_element(row.begin(), row.end()) * 2 <= a.size();
}

bool endsSentence(std::string_view s) { return !s.empty() && std::string_view(".!?").find(s.back()) != std::string_view::npos; }

}  // namespace

std::string Dictation::write(Sentence& s, std::span<const Job> phrases, bool& replacesLast) {
  Recogniser& r = *hooks_.recogniser;
  replacesLast = false;
  // `s` is over: a new one, with the end of what it said for the recogniser.
  const auto next = [&s] {
    constexpr size_t kBefore = 160;
    if (!s.text.empty()) s.before += (s.before.empty() ? "" : " ") + s.text;
    if (s.before.size() > kBefore) {  // from a word's start on
      const size_t space = s.before.find(' ', s.before.size() - kBefore);
      s.before.erase(0, space == std::string::npos ? s.before.size() : space + 1);
    }
    s.sound.clear();
    s.text.clear();
  };
  const auto add = [&] {
    for (const Job& j : phrases) s.sound.insert(s.sound.end(), j.phrase.samples.begin(), j.phrase.samples.end());
  };
  if (s.run != phrases.front().run) s = {.run = phrases.front().run};
  if (!goesOn(s.sound.size(), phrases.front().phrase)) next();
  const size_t had = s.sound.size();
  add();
  std::string text = withoutEllipses(r.transcribe(s.sound, s.before));
  if (had > 0) {
    if (goesBeyond(text, s.text)) {
      if (endsSentence(s.text) && text.size() > s.text.size() && text.starts_with(s.text) && text[s.text.size()] == ' ') {
        text.erase(0, s.text.size() + 1);
        next();
        add();
      } else {
        replacesLast = true;
      }
      return s.text = std::move(text);
    }
    s.sound.resize(had);  // what was said since, alone
    Sentence was = s;
    next();
    add();
    text = withoutEllipses(r.transcribe(s.sound, s.before));
    if (text.empty()) {  // a noise: the sentence is still under way
      s = std::move(was);
      return {};
    }
  }
  if (text.empty()) s.sound.clear();
  return s.text = std::move(text);
}

void Dictation::work() {
  Sentence s;
  for (;;) {
    const std::vector<Job> jobs = take(s);
    if (jobs.empty()) return;
    const uint64_t run = jobs.front().run;
    const auto n = static_cast<uint32_t>(jobs.size());
    const bool load = jobs.front().phrase.samples.empty();
    std::string text;
    bool replacesLast = false;
    try {
      if (const auto loaded = hooks_.recogniser->load(); !loaded) fail(run, loaded.error().message);
      else if (!load) text = write(s, jobs, replacesLast);
    } catch (const std::exception& e) {
      fail(run, std::string("Writing it down failed: ") + e.what());
    }
    jobsOut_ -= n;
    toUi([run, load, n, replacesLast, text = std::move(text)](Dictation& d) {
      if (load || run != d.run_) {  // (cancelled meanwhile)
        if (d.idle()) d.tell();
        return;
      }
      d.status_.pending -= std::min(d.status_.pending, n);
      if (!text.empty() && d.hooks_.onText) d.hooks_.onText(text, replacesLast);
      d.settle();
    });
  }
}

}  // namespace pq::speech
