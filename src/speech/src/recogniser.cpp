#include "pq/speech/recogniser.h"

#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>

#include "pq/speech/segmenter.h"
#include "whisper.h"

namespace pq::speech {
namespace {

class WhisperRecogniser final : public Recogniser {
public:
  WhisperRecogniser(std::filesystem::path model, std::string hints) : model_(std::move(model)), hints_(std::move(hints)) {}
  ~WhisperRecogniser() override {
    if (ctx_ != nullptr) whisper_free(ctx_);
  }

  Status load() override {
    if (ctx_ != nullptr) return Ok{};
    std::error_code ec;
    if (!std::filesystem::exists(model_, ec))
      return Error{ErrorCode::NotFound, "The voice model is missing: run scripts/get-voice-model.ps1 once (190 MB).", {}};
    whisper_log_set([](ggml_log_level, const char*, void*) {}, nullptr);  // else every load prints a page to stderr
    whisper_context_params p = whisper_context_default_params();
    p.use_gpu = false;
    const std::u8string path = model_.u8string();
    ctx_ = whisper_init_from_file_with_params(reinterpret_cast<const char*>(path.c_str()), p);
    if (ctx_ == nullptr) return Error{ErrorCode::Io, "The voice model cannot be read: run scripts/get-voice-model.ps1 again.", {}};
    return Ok{};
  }

  std::string transcribe(std::span<const float> phrase, std::string_view before) override {
    if (ctx_ == nullptr || cancelled_.load(std::memory_order_relaxed)) return {};
    // Under a second the model has too little to go by; silence after the words costs nothing.
    std::vector<float> x(phrase.begin(), phrase.end());
    x.resize(std::max<size_t>(x.size() + kSampleRate / 4, kSampleRate * 5 / 4), 0.0f);

    whisper_full_params p = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    p.n_threads = static_cast<int>(std::clamp(std::thread::hardware_concurrency() / 4, 1u, 4u));
    p.language = "en";
    p.no_context = true;
    p.no_timestamps = false;  // they are not in the text; without them the model skips sentences
    p.suppress_nst = true;
    p.print_progress = p.print_realtime = p.print_timestamps = p.print_special = false;
    // The encoder's window follows the phrase instead of the fixed 30 s (one position is 20 ms), about three times
    // faster. Not under 512 positions, and with 4 s to spare: in a tighter window the model writes short phrases twice.
    p.audio_ctx = static_cast<int>(std::clamp<size_t>((x.size() / 320 + 200 + 63) / 64 * 64, 512, 1500));
    const std::string prompt = before.empty() ? hints_ : hints_ + " " + std::string(before);
    p.initial_prompt = prompt.c_str();
    p.abort_callback = [](void* self) { return static_cast<WhisperRecogniser*>(self)->cancelled_.load(std::memory_order_relaxed); };
    p.abort_callback_user_data = this;
    if (whisper_full(ctx_, p, x.data(), static_cast<int>(x.size())) != 0 || cancelled_.load(std::memory_order_relaxed)) return {};
    std::string text;
    for (int i = 0; i < whisper_full_n_segments(ctx_); ++i)
      if (whisper_full_get_segment_no_speech_prob(ctx_, i) < 0.6f) text += whisper_full_get_segment_text(ctx_, i);
    return withoutNoises(text);
  }

  void cancel() noexcept override { cancelled_.store(true, std::memory_order_relaxed); }
  void resume() noexcept override { cancelled_.store(false, std::memory_order_relaxed); }

private:
  std::filesystem::path model_;
  std::string hints_;
  whisper_context* ctx_ = nullptr;
  std::atomic<bool> cancelled_{false};
};

}  // namespace

std::string withoutNoises(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    const char close = c == '[' ? ']' : c == '(' ? ')' : c == '*' ? '*' : '\0';
    if (close != '\0') {
      if (const size_t end = text.find(close, i + 1); end != std::string_view::npos) {
        i = end;
        continue;
      }
    }
    const bool space = c == ' ' || c == '\n' || c == '\r' || c == '\t';
    if (!space) out += c;
    else if (!out.empty() && out.back() != ' ') out += ' ';
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  // Only punctuation left: nothing was said.
  return std::any_of(out.begin(), out.end(), [](unsigned char c) { return c >= 0x80 || (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); })
             ? out
             : std::string{};
}

std::string withoutEllipses(std::string_view text) {
  const auto dotsAt = [&](size_t i) -> size_t {  // how many bytes of them
    if (text.substr(i, 3) == "\xE2\x80\xA6") return 3;
    size_t n = 0;
    while (i + n < text.size() && text[i + n] == '.') ++n;
    return n >= 3 ? n : 0;
  };
  std::string out;
  out.reserve(text.size());
  for (size_t i = 0; i < text.size();) {
    size_t n = dotsAt(i);
    if (n == 0) {
      out += text[i++];
      continue;
    }
    for (; i < text.size() && (n > 0 || text[i] == ' '); n = dotsAt(i)) i += n > 0 ? n : 1;
    while (!out.empty() && out.back() == ' ') out.pop_back();
    if (i == text.size()) break;
    const std::string_view word = text.substr(i, std::min(text.find(' ', i), text.size()) - i);
    if (std::string_view(",.;:!?)").find(word[0]) == std::string_view::npos && !out.empty()) out += ' ';
    std::string_view letters = word;
    while (letters.size() > 1 && std::string_view(",.;:!?").find(letters.back()) != std::string_view::npos) letters.remove_suffix(1);
    const bool plain = letters[0] >= 'A' && letters[0] <= 'Z' && (letters[0] != 'I' || (letters.size() > 1 && letters[1] != '\'')) &&
                       std::all_of(letters.begin() + 1, letters.end(), [](char c) { return (c >= 'a' && c <= 'z') || c == '\''; });
    if (plain) {
      out += static_cast<char>(word[0] - 'A' + 'a');
      ++i;
    }
  }
  return out;
}

std::unique_ptr<Recogniser> makeWhisperRecogniser(std::filesystem::path model, std::string hints) {
  return std::make_unique<WhisperRecogniser>(std::move(model), std::move(hints));
}

}  // namespace pq::speech
