// SS.2: starts the helper that draws the songs' pictures, and asks it: pq/app/song_picture_maker.h.

#include "pq/app/song_picture_maker.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <utility>

#include "pq/core/file_io.h"
#include "pq/document/serialize.h"
#include "pq/views/als_import.h"

namespace pq::app {

namespace {

using Clock = std::chrono::steady_clock;

std::wstring widen(const std::string& s) {
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<size_t>(std::max(n, 0)), L'\0');
  if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

std::string utf8Of(const std::filesystem::path& p) {
  const std::u8string s = p.u8string();
  return {reinterpret_cast<const char*>(s.data()), s.size()};
}

// (A look has no quotes of its own: a theme's id and numbers. One that had some would be another theme, not another argument.)
std::wstring quoted(std::string s) {
  std::erase(s, '"');
  while (!s.empty() && s.back() == '\\') s.pop_back();
  return L'"' + widen(s) + L'"';
}

// Reading it would fetch it from somewhere else.
bool elsewhere(const std::string& song) {
  const std::filesystem::path file = views::isAlsPath(song) ? pathFromUtf8(song) : pathFromUtf8(song) / doc::kProjectFileName;
  const DWORD is = GetFileAttributesW(file.c_str());
  return is != INVALID_FILE_ATTRIBUTES && (is & (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS)) != 0;
}

// Of a song that broke the helper (kAgainDays).
std::filesystem::path noteOf(const views::SongPictures::Wanted& w) { return std::filesystem::path(w.file).replace_extension(L".no"); }
std::string noted(const views::SongPictures::Wanted& w) { return std::to_string(w.of.bytes) + ' ' + std::to_string(w.of.changed); }
bool brokeIt(const views::SongPictures::Wanted& w) {
  std::error_code ec;
  const std::filesystem::path note = noteOf(w);
  const auto at = std::filesystem::last_write_time(note, ec);
  if (ec || at < std::filesystem::file_time_type::clock::now() - std::chrono::hours(24 * SongPictureMaker::kAgainDays)) return false;
  std::string is;
  std::getline(std::ifstream(note, std::ios::binary), is);
  return is == noted(w);
}

}  // namespace

struct SongPictureMaker::Child {
  HANDLE process = nullptr, job = nullptr, in = nullptr, out = nullptr;  // in, out: this end of its stdin and stdout
  std::string rest;                                                      // of its answers, not a whole line yet

  Child() = default;
  Child(const Child&) = delete;
  Child& operator=(const Child&) = delete;
  ~Child() {
    if (in != nullptr) CloseHandle(in);  // (its loop ends with that, if it is in it)
    if (process != nullptr) {
      if (WaitForSingleObject(process, 300) != WAIT_OBJECT_0) TerminateProcess(process, 0xDEAD);
      CloseHandle(process);
    }
    if (out != nullptr) CloseHandle(out);
    if (job != nullptr) CloseHandle(job);
  }

  static std::unique_ptr<Child> start(const std::string& exe, const std::string& look, float scale) {
    auto c = std::make_unique<Child>();
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE its[3] = {};  // stdin, stdout, stderr
    const auto closeIts = [&] {
      for (HANDLE& h : its)
        if (h != nullptr && h != INVALID_HANDLE_VALUE) CloseHandle(std::exchange(h, nullptr));
    };
    if (!CreatePipe(&its[0], &c->in, &sa, 0) || !CreatePipe(&c->out, &its[1], &sa, 0)) return closeIts(), nullptr;
    SetHandleInformation(c->in, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(c->out, HANDLE_FLAG_INHERIT, 0);
    its[2] = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    char factor[32];
    std::snprintf(factor, sizeof factor, "%.4f", static_cast<double>(scale));
    std::wstring cmd = quoted(exe) + L" --song-pictures " + quoted(look) + L" " + widen(factor);

    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<uint8_t> room(size);
    auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(room.data());
    InitializeProcThreadAttributeList(attrs, 1, 0, &size);
    UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, its, sizeof its, nullptr, nullptr);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = its[0], si.StartupInfo.hStdOutput = its[1], si.StartupInfo.hStdError = its[2];
    si.lpAttributeList = attrs;
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT | BELOW_NORMAL_PRIORITY_CLASS, nullptr,
                                   nullptr, &si.StartupInfo, &pi);
    DeleteProcThreadAttributeList(attrs);
    closeIts();
    if (!ok) return nullptr;
    c->process = pi.hProcess;
    c->job = CreateJobObjectW(nullptr, nullptr);  // it ends with this process
    if (c->job != nullptr) {
      JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim{};
      lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
      SetInformationJobObject(c->job, JobObjectExtendedLimitInformation, &lim, sizeof lim);
      AssignProcessToJobObject(c->job, pi.hProcess);
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    return c;
  }

  bool say(const std::string& line) {
    DWORD n = 0;
    return WriteFile(in, line.data(), static_cast<DWORD>(line.size()), &n, nullptr) != 0 && n == line.size();
  }

  enum class Heard : uint8_t { Line, Nothing, Gone };
  Heard hear(std::string& line) {
    for (;;) {
      if (const size_t at = rest.find('\n'); at != std::string::npos) {
        line = rest.substr(0, at);
        rest.erase(0, at + 1);
        return Heard::Line;
      }
      DWORD there = 0;
      if (!PeekNamedPipe(out, nullptr, 0, nullptr, &there, nullptr)) return Heard::Gone;
      if (there == 0) return Heard::Nothing;
      char b[1024];
      DWORD n = 0;
      if (!ReadFile(out, b, std::min<DWORD>(there, sizeof b), &n, nullptr)) return Heard::Gone;
      rest.append(b, n);
    }
  }
};

SongPictureMaker::SongPictureMaker(std::string exe, Made made, double patience, double idle) : exe_(std::move(exe)), made_(std::move(made)), patience_(patience), idle_(idle) {}

SongPictureMaker::~SongPictureMaker() {
  {
    const std::lock_guard lock(mutex_);
    stop_ = true;
    queue_.clear();
  }
  wake_.notify_one();
  if (thread_.joinable()) thread_.join();
}

std::string SongPictureMaker::thisExe() {
  std::wstring w(32768, L'\0');
  w.resize(GetModuleFileNameW(nullptr, w.data(), static_cast<DWORD>(w.size())));
  return utf8Of(w);
}

uint32_t SongPictureMaker::started() const noexcept {
  const std::lock_guard lock(mutex_);
  return started_;
}

bool SongPictureMaker::ended() const {
  const std::lock_guard lock(mutex_);
  return stop_;
}

void SongPictureMaker::make(std::vector<views::SongPictures::Wanted> songs, const views::SongLook& look, const views::SongPictures::Canvas& canvas) {
  {
    const std::lock_guard lock(mutex_);
    if (inHand_ && handLook_ == look.text() && handCanvas_ == canvas) std::erase(songs, *inHand_);  // (it comes anyway)
    queue_.assign(std::make_move_iterator(songs.begin()), std::make_move_iterator(songs.end()));
    if (queue_.empty()) return;  // (it goes to sleep when it is done with the one in hand)
    look_ = look.text(), canvas_ = canvas;
  }
  if (!thread_.joinable()) thread_ = std::thread([this] { work(); });
  wake_.notify_one();
}

void SongPictureMaker::work() {
  std::unique_ptr<Child> child;
  std::string of;  // the look and the scale it was started with
  int failed = 0;  // helpers in a row that ended over a song
  for (;;) {
    views::SongPictures::Wanted w;
    std::string look;
    views::SongPictures::Canvas canvas;
    {
      std::unique_lock lock(mutex_);
      const auto some = [this] { return stop_ || !queue_.empty(); };
      if (child != nullptr && !wake_.wait_for(lock, std::chrono::duration<double>(idle_), some)) {
        lock.unlock();
        child.reset();
        lock.lock();
      }
      wake_.wait(lock, some);
      if (stop_) break;
      w = std::move(queue_.front());
      queue_.pop_front();
      look = look_, canvas = canvas_;
      inHand_ = w, handLook_ = look, handCanvas_ = canvas;
    }
    const auto answer = [&](bool ok, const std::string& why) {
      {
        const std::lock_guard lock(mutex_);
        inHand_.reset();
      }
      made_(w, ok, why);
    };
    if (failed >= kGiveUp) {
      answer(false, "the helper that draws them has failed several times");
      continue;
    }
    if (elsewhere(w.song)) {
      answer(false, w.song + ": its file is not on this computer");
      continue;
    }
    if (brokeIt(w)) {
      answer(false, w.song + ": it ended the helper that draws it, or took too long, not long ago");
      continue;
    }
    if (const std::string is = look + '\n' + std::to_string(canvas.scale); child == nullptr || is != of) {
      child = nullptr;  // (the old one goes before the new one comes: its memory)
      child = Child::start(exe_, look, canvas.scale);
      of = is;
      const std::lock_guard lock(mutex_);
      ++started_;
    }
    bool ok = false;
    std::string why = "the helper that draws them could not be started";
    if (child != nullptr) {
      const std::string file = utf8Of(w.file);
      Child::Heard heard = child->say(std::to_string(canvas.w) + '\t' + std::to_string(canvas.h) + '\t' + file + '\t' + w.song + '\n') ? Child::Heard::Nothing : Child::Heard::Gone;
      const Clock::time_point until = Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(patience_));
      std::string line;
      while (heard == Child::Heard::Nothing && Clock::now() < until && !ended()) {
        heard = child->hear(line);
        if (heard == Child::Heard::Nothing) std::this_thread::sleep_for(std::chrono::milliseconds(15));
      }
      if (ended()) break;
      if (heard == Child::Heard::Line) {
        failed = 0;
        ok = line.starts_with("ok\t");
        const size_t a = line.find('\t'), b = line.rfind('\t');
        why = w.song + ": " + (a != std::string::npos && b > a ? line.substr(a + 1, b - a - 1) : line);
      } else {
        why = w.song + (heard == Child::Heard::Gone ? ": it ended the helper that draws it" : ": it took too long");
        if (heard != Child::Heard::Gone) TerminateProcess(child->process, 0xDEAD);
        child.reset();
        ++failed;
        const std::string note = noted(w);
        (void)writeFileAtomic(noteOf(w), note.data(), note.size());
      }
    } else {
      ++failed;
    }
    answer(ok, ok ? std::string() : why);
  }
}

}  // namespace pq::app
