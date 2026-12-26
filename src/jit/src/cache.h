#pragma once

// Internals of the compile cache (pq/jit/cache.h): the key, the executable's identity, disk entries, eviction.
// Not RT code: the compiler thread.

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "jit_image.h"
#include "pq/graph/schedule.h"

namespace pq::jit::detail {

struct Key {
  uint64_t lo = 0, hi = 0;
  friend bool operator==(const Key&, const Key&) = default;
  std::string hex() const;  // 32 lowercase hex digits (hi then lo)
};
struct KeyHash {
  size_t operator()(const Key& k) const noexcept { return static_cast<size_t>(k.lo ^ (k.hi * 0x9E3779B97F4A7C15ull)); }
};

Key hashBytes(const void* data, size_t n) noexcept;

// Everything code generation reads from the schedule and the image layout (minus identities: state keys, seeds, node
// indices, diagnostics), and the pointer-table slots the host assigned (`hostSlots`).
Key codegenDigest(const graph::Schedule& s, const HostLayout& layout, uint32_t hostSlots);

struct KeyOptions {
  std::string_view cpu, features;  // the target the machine code is for
  uint32_t codeGenLevel = 3, optLevel = 1;
  bool contract = false;
  uint8_t voiceCode = 0;  // the resolved VoiceCode (T1b.2: groups, 256- or 512-bit pairs, scalar lanes)
  bool loopSlices = true;  // PQ_JIT_LOOP_SLICES (codegen.h loopSlicesOn): the image's key only, a stage code's IR shows it
};
// The cache key: codegenDigest + the options + the target + LLVM version + entry format + the executable's identity.
Key cacheKey(const Key& digest, const KeyOptions& o, const Key& binary);

// OPT G1: a stage code's key: its IR's key (ir_key.h) + the options + the target + what compiles IR to an object, and NOT the
// executable: a new build finds the stage codes of the last one. That holds because an object is a function of those alone. The
// executable that asks has just generated the IR itself, so whatever else changed in it changes nothing here. One by one, what
// a stage object depends on outside its IR, or seems to:
//   LLVM                its version, and the size and write time of the libraries linked (PQ_JIT_PIPELINE, CMakeLists.txt)
//   what we do with it  passes, target options, LLVM's process-wide options, unwind tables, the compile and the link: all of
//                       it is in compiler.cpp, what the IR's key reads in ir_key.cpp: both files' hash (PQ_JIT_PIPELINE)
//   the CRT             (LLVM may fold a call of a constant with it) the compiler's version, _MSC_FULL_VER
//   CPU, features, levels, contraction, voice code     KeyOptions
//   its callees         their keys and the functions' numbers in them are in the IR's key; the file names them again (deps)
//   struct layouts, constants, the ABI of kernels      offsets, sizes, immediates and call types: they are in the IR, no
//                       structure of ours is known to LLVM otherwise
//   which kernel, table or record a pointer-table slot holds      NOT in the object, and it must not be: the code loads slot n
//                       of its range from the image's table, and that table comes from this very code generation (or from a
//                       unit's entry, which is this executable's own: cacheKey). Two images of one process whose IR is equal
//                       and whose kernels differ share a code in the same way (PX.5; test_jit_cache.cpp "OPT G1")
//   the stack bound     not part of the object: checked against it whenever it is linked (compiler.cpp linkStage)
//   functions LLVM calls by itself (memset, __chkstk)  by name, found in the process when linked
Key stageKey(const Key& ir, const KeyOptions& o);

// The executable (or DLL) that holds this code: where it is mapped, and a hash of its file.
struct BinaryIdentity {
  bool ok = false;
  uintptr_t base = 0;
  size_t size = 0;  // SizeOfImage
  Key hash;
  double hashMs = 0;  // what computing it cost (once per process)
};
const BinaryIdentity& binaryIdentity();  // computed on the first call (thread-safe)

// One disk entry's payload. OPT G3: the machine code is not in it, only the keys of its stage codes (a file each, StageFile).
struct Entry {
  std::vector<std::string> stageFunctions;
  std::vector<std::string> pairFunctions;  // per stage: the two-group function's name, or empty (T1b.2)
  uint32_t hostSlots = 0;
  std::vector<uint64_t> fnOffsets;  // pointer-table slots hostSlots… as offsets from BinaryIdentity::base (or tagged:
                                    // kAuxSlotTag / kHostSlotTag, as they are)
  std::vector<uint32_t> records;    // SW.J6: the functions' relocation records (codegen.h GenResult::records) …
  std::vector<uint32_t> stageRecords, pairRecords;  // … and where each stage's (pair) function's starts
  Key irHash;                       // hash of the generated IR (zero: not recorded)
  uint64_t objectBytes = 0;
  uint32_t irInstructions = 0, inlinedOps = 0, calledOps = 0, chainedOps = 0;
  bool stackProbes = false;
  std::vector<Key> objectKeys;  // PX.5: its distinct stage codes, callees before their callers
};

// OPT G1: a stage code on disk, <stage key>.pqstage: the COFF object and what linking it takes.
struct StageFile {
  uint32_t irInstructions = 0;  // after optimisation (statistics)
  std::vector<Key> deps;        // the stage codes of the functions it calls
  std::vector<uint8_t> object;  // its functions are "pqs_<key>_<i>"
};

enum class ReadResult { Miss, Hit, Rejected };
std::filesystem::path entryPath(const std::filesystem::path& dir, const Key& key);
// Reads and validates `dir`/<key>.pqjit. Rejected entries are deleted when `writable`; a hit in a writable directory
// refreshes the file's write time (least recently used eviction).
ReadResult readEntry(const std::filesystem::path& dir, const Key& key, bool writable, Entry& out);
// Writes the entry atomically (temporary file + rename). Returns the bytes written, 0 on failure.
uint64_t writeEntry(const std::filesystem::path& dir, const Key& key, const Entry& e);
// The same for a stage code. A file that is not whole (its length, its hash, its key) is Rejected, never a code.
std::filesystem::path stagePath(const std::filesystem::path& dir, const Key& key);
ReadResult readStage(const std::filesystem::path& dir, const Key& key, bool writable, StageFile& out);
// Writes it, unless `dir` has it in its full length (then its write time is refreshed: a use).
struct StageWrite {
  bool ok = false;
  uint64_t bytes = 0;  // written
};
StageWrite writeStage(const std::filesystem::path& dir, const Key& key, uint32_t irInstructions, const std::vector<Key>& deps,
                      const std::vector<uint8_t>& object);
// Deletes least recently used files (entries and stage codes) until the directory holds at most maxBytes · 3/4; abandoned temporary files
// older than an hour too. Returns the directory's size afterwards.
struct EvictResult {
  uint64_t bytes = 0, evictedFiles = 0, evictedBytes = 0;
};
EvictResult evict(const std::filesystem::path& dir, uint64_t maxBytes);
uint64_t directoryBytes(const std::filesystem::path& dir);  // entries and stage codes

}  // namespace pq::jit::detail
