#pragma once

// VP.11: a fake LibMTS (tests/app/fake_libmts/fake_libmts.cpp), built into <build>/test_plugins/mts/LIBMTS.dll: the
// MTS-ESP library's master exports by the SDK's names and signatures (Master/libMTSMaster.cpp), recording what the
// master sends, plus test controls (fake_mts_*). Loaded by app::MtsEspMaster from that path, and by the tests (the same
// module: one state).

#include <cstdint>

struct FakeMtsState {
  int32_t registered = 0;
  int32_t registrations = 0, deregistrations = 0, reinits = 0;
  int32_t tablePushes = 0;  // MTS_SetNoteTunings calls
  double table[128] = {};
  int32_t filtered[128] = {};  // MTS_FilterNote(true, key, -1) since the last ClearNoteFilter
  int32_t multi[16] = {};      // MTS_SetMultiChannel state per channel
  int32_t multiPushes[16] = {};
  double multiTable[16][128] = {};
  int32_t multiFiltered[16][128] = {};
  char scaleName[128] = {};
  int32_t clientAsks = 0;  // MTS_GetNumClients calls
};

// The test controls (GetProcAddress by these names).
using FakeMtsResetFn = void (*)();
using FakeMtsSetFn = void (*)(int32_t on);  // fake_mts_set_other_master, fake_mts_set_ipc, fake_mts_set_clients (how many)
using FakeMtsStateFn = void (*)(FakeMtsState* out);
