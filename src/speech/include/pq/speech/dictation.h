#pragma once

// Dictation (DC.1): the microphone on one thread, the recogniser on another, the text on the UI thread phrase by phrase.
//
//   capture thread   Microphone → Segmenter → phrases into the queue; a level about 15 times a second
//   worker thread    loads the model at the first start, then writes the phrases down in order
//   UI thread        every call and every callback of this class (through Hooks::post)
//
// Whoever dictates pauses in mid-sentence, and the recogniser ends a sentence where its sound ends. So the worker keeps the
// sound of the sentence under way (DC.2): a phrase that follows after less than 4 s is recognised together with it, up to
// 15 s in all, and the text of both REPLACES the one handed out before. A sentence that comes out the same again, full stop
// and all, is done: only what follows it is recognised from then on. Phrases that wait are taken together, so a slow
// computer writes less often instead of falling behind.
//
// stop() ends the listening; what was said until then still arrives and the state is Finishing until it has. cancel()
// drops it. Both threads run only between a start and its Off, and neither knows the audio engine: ordinary priority, far
// below the audio workers'.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "pq/speech/microphone.h"
#include "pq/speech/recogniser.h"
#include "pq/speech/segmenter.h"

namespace pq::speech {

class Dictation {
public:
  enum class State : uint8_t { Off, Starting, Listening, Finishing };
  struct Status {
    State state = State::Off;
    std::string device;     // while it listens
    float levelDb = -120.0f;
    bool speaking = false;  // a phrase is under way
    bool heard = false;     // any sound above -65 dBFS since the start (none for seconds: the wrong input)
    double seconds = 0.0;   // since the microphone opened
    uint32_t pending = 0;   // phrases not written down yet
    std::string error;      // why it stopped by itself; cleared by the next start
  };
  struct Hooks {
    std::function<void(std::function<void()>)> post;  // runs a call on the UI thread, in order
    // `replacesLast`: `text` is the text of the call before this one, recognised anew with what was said since.
    std::function<void(const std::string& text, bool replacesLast)> onText;
    std::function<void(const Status&)> onStatus;
    std::function<std::unique_ptr<Microphone>()> microphone;
    std::unique_ptr<Recogniser> recogniser;
  };

  explicit Dictation(Hooks hooks);
  ~Dictation();  // cancels and waits for both threads
  Dictation(const Dictation&) = delete;
  Dictation& operator=(const Dictation&) = delete;

  void start();
  void stop();
  void cancel();
  const Status& status() const noexcept { return status_; }
  bool active() const noexcept { return status_.state != State::Off; }
  // Off, and the worker rests: destroying it does not wait for a model being read or a phrase being dropped (both take up
  // to a second or more). A last onStatus comes when it is.
  bool idle() const noexcept { return !active() && jobsOut_.load() == 0; }

private:
  struct Job {
    uint64_t run = 0;
    Segmenter::Phrase phrase;  // without samples: load the model
  };
  struct Sentence {  // the one under way (the worker's)
    std::vector<float> sound;
    std::string text;    // as handed out
    std::string before;  // the end of what was said before it, for the recogniser
    uint64_t run = 0;
  };
  static bool goesOn(size_t samples, const Segmenter::Phrase& next) noexcept;
  std::vector<Job> take(const Sentence& s);           // waits; none: the end
  std::string write(Sentence& s, std::span<const Job> phrases, bool& replacesLast);  // the text to hand out ("": nothing new)
  void capture(uint64_t session, uint64_t run);
  void work();
  void toUi(std::function<void(Dictation&)> f);  // from the threads: dropped once this is gone
  void fail(uint64_t run, std::string message);  // from the threads
  void queue(uint64_t run, Segmenter::Phrase phrase);
  void settle();  // UI thread: Off once the microphone is closed and nothing is pending
  void tell();

  Hooks hooks_;
  Status status_;            // UI thread
  uint64_t run_ = 1;         // UI thread: cancel() starts a new one; what an older one still sends is ignored
  uint64_t session_ = 0;     // UI thread: one per start()
  bool capturing_ = false;   // UI thread: the capture thread has not said it is done
  std::atomic<uint32_t> jobsOut_{0};  // queued or being worked on
  std::atomic<bool> stopCapture_{false};
  std::mutex m_;
  std::condition_variable cv_;
  std::deque<Job> jobs_;     // m_
  bool quit_ = false;        // m_
  std::thread capture_, worker_;
  std::shared_ptr<Dictation*> alive_;
};

}  // namespace pq::speech
