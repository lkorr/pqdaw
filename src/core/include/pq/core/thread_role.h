#pragma once

// BR22.F (ticket 22-52-29): the priorities of the app's threads that audio does not run on, in one order. A frame is
// about 1 ms of work every 16.7 ms. The UI thread ran at the default priority, level with every compiler, plugin and
// browser thread of the machine, so with the cores busy it could wait out their time slices. (That this is what the
// ticket saw was not measured.)
//
//   audio callback, audio workers   MMCSS / time-critical (pq/engine/audio_workers.h)   never touched here
//   Stream     highest       reads or writes audio with a deadline: sample streaming, recording. Above Display, so a
//                            frame never delays the audio threads' data
//   Display    above normal  what a displayed frame waits for: the UI thread, the pacer's helper, the displays' analysis
//   (default)  normal        everything else
//   (builds)   below normal  background compiles, renders, indexing (set where they start)
//
// Every role stays below the audio threads: Windows runs those first whatever a role does.

namespace pq {

enum class ThreadRole { Stream, Display };

// The Win32 priority of a role (THREAD_PRIORITY_*).
int threadRolePriority(ThreadRole role) noexcept;
// Gives the calling thread `role`. Not RT (a syscall): at a thread's start.
void setThreadRole(ThreadRole role) noexcept;

}  // namespace pq
