# speech (DC.1): dictation — the microphone (WASAPI shared mode, apart from the DAW's audio), speech cut into phrases, and
# whisper.cpp (pq_whisper, private). Used by pq_app alone (the F12 bug report); knows neither engine nor document.
pq_add_module(pq_speech
  SOURCES
    src/dictation.cpp
    src/microphone.cpp
    src/recogniser.cpp
    src/segmenter.cpp
  DEPS pq_core
  PRIVATE_DEPS pq_whisper ole32)
