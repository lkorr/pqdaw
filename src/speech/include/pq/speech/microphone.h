#pragma once

// The microphone of the dictation (DC.1): Windows' default recording device in shared mode, converted to 16 kHz mono by
// the system. Its own stream, apart from the DAW's audio device: it works whatever that is (ASIO, none) and never
// touches the engine.

#include <memory>
#include <string>
#include <vector>

#include "pq/core/result.h"

namespace pq::speech {

// Every call comes from the one capture thread.
class Microphone {
public:
  virtual ~Microphone() = default;
  virtual Result<std::string> open() = 0;  // the device's name
  // Waits for sound (100 ms at the most) and appends it to `out`; an error when the device went away.
  virtual Status read(std::vector<float>& out) = 0;
};

std::unique_ptr<Microphone> makeWasapiMicrophone();

}  // namespace pq::speech
