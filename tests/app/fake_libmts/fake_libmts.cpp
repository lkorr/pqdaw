// VP.11: a fake LibMTS for the MTS-ESP master's tests (fake_libmts.h). Exports by the names and signatures of the MTS-ESP
// SDK's Master/libMTSMaster.cpp; every call recorded under one lock (the master calls from its push thread, the test
// reads from its own).
#include "fake_libmts.h"

#include <cstring>
#include <mutex>

#define PQ_FAKE_EXPORT extern "C" __declspec(dllexport)

namespace {

std::mutex& lock() {
  static std::mutex m;
  return m;
}
FakeMtsState& state() {
  static FakeMtsState s;
  return s;
}
bool& otherMaster() {
  static bool b = false;
  return b;
}
bool& ipc() {
  static bool b = false;
  return b;
}
int32_t& clients() {
  static int32_t n = 2;
  return n;
}

}  // namespace

PQ_FAKE_EXPORT void MTS_RegisterMaster(void*) {
  std::lock_guard g(lock());
  state().registered = 1;
  ++state().registrations;
}
PQ_FAKE_EXPORT void MTS_DeregisterMaster() {
  std::lock_guard g(lock());
  state().registered = 0;
  ++state().deregistrations;
}
PQ_FAKE_EXPORT void MTS_Reinitialize() {
  std::lock_guard g(lock());
  const int32_t reinits = state().reinits + 1, regs = state().registrations, deregs = state().deregistrations;
  state() = FakeMtsState{};
  state().reinits = reinits;
  state().registrations = regs;
  state().deregistrations = deregs;
  otherMaster() = false;
}
PQ_FAKE_EXPORT bool MTS_HasMaster() {
  std::lock_guard g(lock());
  return otherMaster() || state().registered != 0;
}
PQ_FAKE_EXPORT bool MTS_HasIPC() {
  std::lock_guard g(lock());
  return ipc();
}
PQ_FAKE_EXPORT int MTS_GetVersionNumber() { return 0x00010003; }
PQ_FAKE_EXPORT int MTS_GetNumClients() {
  std::lock_guard g(lock());
  ++state().clientAsks;
  return clients();
}
PQ_FAKE_EXPORT void MTS_SetNoteTunings(const double* freqs) {
  std::lock_guard g(lock());
  std::memcpy(state().table, freqs, sizeof state().table);
  ++state().tablePushes;
}
PQ_FAKE_EXPORT void MTS_SetNoteTuning(double freq, char note) {
  std::lock_guard g(lock());
  state().table[static_cast<unsigned char>(note) & 127] = freq;
}
PQ_FAKE_EXPORT void MTS_SetScaleName(const char* name) {
  std::lock_guard g(lock());
  std::strncpy(state().scaleName, name, sizeof state().scaleName - 1);
}
PQ_FAKE_EXPORT void MTS_SetPeriodRatio(double) {}
PQ_FAKE_EXPORT void MTS_SetMapSize(signed char) {}
PQ_FAKE_EXPORT void MTS_SetMapStartKey(signed char) {}
PQ_FAKE_EXPORT void MTS_SetRefKey(signed char) {}
PQ_FAKE_EXPORT void MTS_FilterNote(bool doFilter, char note, signed char channel) {
  std::lock_guard g(lock());
  if (channel == -1) state().filtered[static_cast<unsigned char>(note) & 127] = doFilter ? 1 : 0;
}
PQ_FAKE_EXPORT void MTS_ClearNoteFilter() {
  std::lock_guard g(lock());
  std::memset(state().filtered, 0, sizeof state().filtered);
}
PQ_FAKE_EXPORT void MTS_SetMultiChannel(bool set, signed char channel) {
  std::lock_guard g(lock());
  if (channel >= 0 && channel < 16) state().multi[channel] = set ? 1 : 0;
}
PQ_FAKE_EXPORT void MTS_SetMultiChannelNoteTunings(const double* freqs, signed char channel) {
  std::lock_guard g(lock());
  if (channel < 0 || channel >= 16) return;
  std::memcpy(state().multiTable[channel], freqs, sizeof state().multiTable[channel]);
  ++state().multiPushes[channel];
}
PQ_FAKE_EXPORT void MTS_SetMultiChannelNoteTuning(double freq, char note, signed char channel) {
  std::lock_guard g(lock());
  if (channel >= 0 && channel < 16) state().multiTable[channel][static_cast<unsigned char>(note) & 127] = freq;
}
PQ_FAKE_EXPORT void MTS_FilterNoteMultiChannel(bool doFilter, char note, signed char channel) {
  std::lock_guard g(lock());
  if (channel >= 0 && channel < 16) state().multiFiltered[channel][static_cast<unsigned char>(note) & 127] = doFilter ? 1 : 0;
}
PQ_FAKE_EXPORT void MTS_ClearNoteFilterMultiChannel(signed char channel) {
  std::lock_guard g(lock());
  if (channel >= 0 && channel < 16) std::memset(state().multiFiltered[channel], 0, sizeof state().multiFiltered[channel]);
}

// ---- test controls ----
PQ_FAKE_EXPORT void fake_mts_reset() {
  std::lock_guard g(lock());
  state() = FakeMtsState{};
  otherMaster() = false;
  ipc() = false;
  clients() = 2;
}
PQ_FAKE_EXPORT void fake_mts_set_other_master(int32_t on) {
  std::lock_guard g(lock());
  otherMaster() = on != 0;
}
PQ_FAKE_EXPORT void fake_mts_set_ipc(int32_t on) {
  std::lock_guard g(lock());
  ipc() = on != 0;
}
PQ_FAKE_EXPORT void fake_mts_set_clients(int32_t n) {
  std::lock_guard g(lock());
  clients() = n;
}
PQ_FAKE_EXPORT void fake_mts_state(FakeMtsState* out) {
  std::lock_guard g(lock());
  *out = state();
}
