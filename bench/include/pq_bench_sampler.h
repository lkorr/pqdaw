// The in-process sampling profiler of pq_bench_scenarios (OP.0) and pq_bench_patch_cpu (CX.1): no admin rights, no
// external profiler. A second thread suspends the thread that constructed it ~4000 times a second (jittered) and records
// its instruction pointer; write() appends "# <name>	<samples>" and the counts per address: "E <rva>" in this
// executable (resolve with its linker map: tools/bench/symbolize_samples.py), "M <dll> <rva>" in another module,
// "J <address>" outside every module (JIT code), and "K <rva> <rva or ->" (the word at the top of the stack of a sample
// in this executable: a frameless leaf's return address, symbolize_samples.py --callers).
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace pq::bench {

class Sampler {
public:
  explicit Sampler(size_t capacity = 1u << 16) {
    ips_.reserve(capacity);
    rets_.reserve(capacity);
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &target_, 0, FALSE, DUPLICATE_SAME_ACCESS);
    thread_ = std::thread([this] { loop(); });
  }
  ~Sampler() { stop(); }
  void stop() {
    if (!thread_.joinable()) return;
    stop_.store(true);
    thread_.join();
    CloseHandle(target_);
  }
  // Appends "# name" and the counts per address to `path`.
  void write(const char* path, const std::string& name) {
    stop();
    std::map<std::string, uint64_t> counts;
    HMODULE exe = GetModuleHandleW(nullptr);
    for (const uint64_t ip : ips_) {
      MEMORY_BASIC_INFORMATION mbi{};
      char buf[600];
      char mod[MAX_PATH] = {};
      if (VirtualQuery(reinterpret_cast<void*>(ip), &mbi, sizeof mbi) != 0 && mbi.Type == MEM_IMAGE &&
          GetModuleFileNameA(static_cast<HMODULE>(mbi.AllocationBase), mod, MAX_PATH) != 0) {
        const uint64_t rva = ip - reinterpret_cast<uint64_t>(mbi.AllocationBase);
        if (mbi.AllocationBase == static_cast<void*>(exe)) {
          std::snprintf(buf, sizeof buf, "E %llx", static_cast<unsigned long long>(rva));
        } else {
          const char* base = std::strrchr(mod, '\\');
          std::snprintf(buf, sizeof buf, "M %s %llx", base != nullptr ? base + 1 : mod, static_cast<unsigned long long>(rva));
        }
      } else {
        std::snprintf(buf, sizeof buf, "J %llx", static_cast<unsigned long long>(ip));
      }
      ++counts[buf];
    }
    // CX.1: "K <rva> <rva or ->": a sample in this executable and the word at the top of its stack (its rva, or "-" outside
    // it): for a leaf (memcpy / memset and other frameless code) its return address: symbolize_samples.py --callers.
    {
      HMODULE exeMod = GetModuleHandleW(nullptr);
      MEMORY_BASIC_INFORMATION em{};
      VirtualQuery(exeMod, &em, sizeof em);
      const uint64_t lo = reinterpret_cast<uint64_t>(exeMod);
      uint64_t hi = lo;
      for (MEMORY_BASIC_INFORMATION q{}; VirtualQuery(reinterpret_cast<void*>(hi), &q, sizeof q) != 0 && q.AllocationBase == exeMod;)
        hi += q.RegionSize;
      for (size_t i = 0; i < ips_.size(); ++i) {
        const uint64_t ip = ips_[i], ret = rets_[i];
        if (ip < lo || ip >= hi) continue;
        char buf[80];
        if (ret >= lo && ret < hi)
          std::snprintf(buf, sizeof buf, "K %llx %llx", static_cast<unsigned long long>(ip - lo), static_cast<unsigned long long>(ret - lo));
        else  // outside the executable: JIT code, another module or not a return address at all
          std::snprintf(buf, sizeof buf, "K %llx -", static_cast<unsigned long long>(ip - lo));
        ++counts[buf];
      }
    }
    if (FILE* f = std::fopen(path, "a")) {
      std::fprintf(f, "# %s\t%zu\n", name.c_str(), ips_.size());
      for (const auto& [k, n] : counts) std::fprintf(f, "%s\t%llu\n", k.c_str(), static_cast<unsigned long long>(n));
      std::fclose(f);
    }
  }

private:
  void loop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f);
    const int64_t step = f.QuadPart / 4000;
    QueryPerformanceCounter(&t);
    int64_t next = t.QuadPart + step;
    uint32_t rng = 1;
    CONTEXT ctx;
    while (!stop_.load(std::memory_order_relaxed) && ips_.size() < ips_.capacity()) {
      do {
        YieldProcessor();
        QueryPerformanceCounter(&t);
      } while (t.QuadPart < next);
      rng = rng * 1664525u + 1013904223u;  // a jittered period: no beating with the block rate
      next = t.QuadPart + step / 2 + static_cast<int64_t>((rng >> 8) % static_cast<uint32_t>(step));
      if (SuspendThread(target_) == static_cast<DWORD>(-1)) continue;
      ctx.ContextFlags = CONTEXT_CONTROL;
      if (GetThreadContext(target_, &ctx) != 0) {
        ips_.push_back(ctx.Rip);
        rets_.push_back(*reinterpret_cast<const uint64_t*>(ctx.Rsp));  // the suspended thread's stack: mapped
      }
      ResumeThread(target_);
    }
  }
  HANDLE target_ = nullptr;
  std::thread thread_;
  std::atomic<bool> stop_{false};
  std::vector<uint64_t> rets_;  // CX.1: the word at each sample's stack top
  std::vector<uint64_t> ips_;  // reserved: the sampler never allocates while the target is suspended
};

}  // namespace pq::bench
