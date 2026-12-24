#pragma once

// Speech to text on this machine (DC.1): whisper.cpp with the English "small" model, CPU only. Nothing is sent anywhere.
// The model (190 MB) is no part of the build: scripts/get-voice-model.ps1 puts it, checked against its SHA-256, into
// %LOCALAPPDATA%\pqdaw\models.

#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "pq/core/result.h"

namespace pq::speech {

class Recogniser {
public:
  virtual ~Recogniser() = default;
  virtual Status load() = 0;  // the first call reads the model; later ones return at once
  // The words of one phrase (16 kHz mono), without spaces around them; "" when nothing was said or it was cancelled.
  // `before`: what was said just before, for the spelling and the sentence's flow.
  virtual std::string transcribe(std::span<const float> phrase, std::string_view before) = 0;
  // From any thread: a transcribe under way returns soon, and so does every later one until resume().
  virtual void cancel() noexcept = 0;
  virtual void resume() noexcept = 0;
};

inline constexpr const char* kVoiceModelFile = "ggml-small.en-q5_1.bin";

// `hints`: words of the subject, spelled as they should come out ("Ctrl+Z", "piano roll").
std::unique_ptr<Recogniser> makeWhisperRecogniser(std::filesystem::path model, std::string hints);

// What the model writes for noises and silence ("[BLANK_AUDIO]", "(music)", "*click*") taken out, spaces trimmed.
std::string withoutNoises(std::string_view text);

// The dots the model writes where a voice trails off ("click on... A spot") taken out (DC.2): someone who dictates stopped to
// think there, and the sentence goes on. So the next word loses its capital, except I, names in capitals and "Ctrl+E".
std::string withoutEllipses(std::string_view text);

}  // namespace pq::speech
