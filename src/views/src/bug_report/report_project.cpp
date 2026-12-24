// BR26: pq/views/bug_report/report_project.h.
#include "pq/views/bug_report/report_project.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <system_error>
#include <unordered_map>
#include <utility>

#include "pq/document/change_set.h"
#include "pq/document/commands.h"
#include "pq/document/samples.h"
#include "pq/views/clipboards.h"

namespace pq::views::bugreport {

namespace fs = std::filesystem;

namespace {

fs::path pathOf(std::string_view utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }
std::string utf8Of(const fs::path& p) {
  const std::u8string s = p.generic_u8string();
  return std::string(s.begin(), s.end());
}

bool has(std::span<const doc::TrackId> list, doc::TrackId t) { return std::find(list.begin(), list.end(), t) != list.end(); }

// Whether `t` stays: chosen, in a chosen group, or a group with a chosen track in it. Those that go, topmost only, are
// appended to `gone`.
bool stays(const doc::Track& t, std::span<const doc::TrackId> chosen, std::vector<doc::TrackId>& gone) {
  if (has(chosen, t.id)) return true;
  std::vector<doc::TrackId> inside;
  bool any = false;
  for (const doc::TrackPtr& c : t.children) any = stays(*c, chosen, inside) || any;
  if (any) gone.insert(gone.end(), inside.begin(), inside.end());
  else gone.push_back(t.id);
  return any;
}

void curvesOn(const doc::Track& t, std::vector<doc::LanePtr>& out) {
  for (const doc::LanePtr& l : t.lanes)
    if (doc::isGrooveParamKind(l->param.kind) || doc::isTuningParamKind(l->param.kind)) out.push_back(l);
  for (const doc::TrackPtr& c : t.children) curvesOn(*c, out);
}

std::vector<std::string> cutFrom(const doc::Project& whole, const doc::Project& part) {
  std::vector<std::string> out;
  const auto add = [&](doc::TrackId kept, doc::TrackId other) {
    if (doc::findTrackPtr(part, kept) == nullptr || doc::findTrackPtr(part, other) != nullptr) return;
    const doc::Track* t = doc::findTrackPtr(whole, other);
    if (t != nullptr && std::find(out.begin(), out.end(), t->name) == out.end()) out.push_back(t->name);
  };
  std::unordered_map<uint32_t, doc::TrackId> of;  // a device's track
  doc::forEachDevice(whole, [&](const doc::Device& d, const doc::Track& t) { of.emplace(d.id.value, t.id); });
  const auto at = [&](doc::DeviceId d) {
    const auto it = of.find(d.value);
    return it == of.end() ? doc::TrackId{} : it->second;
  };
  if (whole.wires)
    for (const doc::Wire& w : *whole.wires) {
      const doc::TrackId from = w.fromNoteSource() ? w.noteSource : w.fromMixerOut() ? w.mixerOut : at(w.from);
      const doc::TrackId to = w.toMixer() ? w.mixer : w.toRecordInput() ? w.recordInput : at(w.to);
      add(from, to);
      add(to, from);
    }
  doc::forEachTrack(whole, [&](const doc::Track& t, const doc::Track*) {
    if (t.mixer.output.kind == doc::OutputKind::Track) add(t.id, t.mixer.output.track);
  });
  return out;
}

}  // namespace

Result<ProjectCopy> copyProject(doc::Project p, const doc::ViewState& view, std::string_view projectDir,
                                std::string_view unsavedRoot) {
  ProjectCopy out;
  if (p.samples && !p.samples->empty()) {
    auto list = std::make_shared<doc::SampleList>(*p.samples);
    const fs::path root = pathOf(unsavedRoot).lexically_normal();
    for (doc::SampleRef& r : *list) {
      if (!doc::isAbsoluteSamplePath(r.path)) r.path = doc::absoluteSamplePath(r.path, projectDir);
      if (!insideFolder(r.path, unsavedRoot)) continue;
      const fs::path from = pathOf(r.path).lexically_normal();
      std::error_code ec;
      const uint64_t bytes = fs::file_size(from, ec);
      if (ec) continue;  // gone already: the copy says where it was
      fs::path in = from.lexically_relative(root);
      if (in.empty() || *in.begin() == "..") in = from.filename();  // (the root in another case)
      Recording rec{utf8Of(from), utf8Of(fs::path(kRecordingsFolder) / in), bytes};
      r.path = rec.to;
      const auto same = [&](const Recording& x) { return x.to == rec.to; };
      if (std::none_of(out.recordings.begin(), out.recordings.end(), same)) out.recordings.push_back(std::move(rec));
    }
    p.samples = std::move(list);
  }
  auto text = doc::serializeProject(p, view);
  if (!text) return std::move(text).error();
  out.text = std::move(*text);
  return out;
}

uint64_t packFile(const fs::path& file) {
  // FSCTL_SET_EXTERNAL_BACKING with the file provider (winioctl.h has these only for some _WIN32_WINNT).
  struct {
    DWORD version = 1, provider = 2;                 // WOF_EXTERNAL_INFO: WOF_CURRENT_VERSION, WOF_PROVIDER_FILE
    DWORD fileVersion = 1, algorithm = 1, flags = 0;  // FILE_PROVIDER_EXTERNAL_INFO_V1: ..._COMPRESSION_LZX
  } how;
  constexpr DWORD kSetExternalBacking = CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 195, METHOD_BUFFERED, FILE_SPECIAL_ACCESS);
  const HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h != INVALID_HANDLE_VALUE) {
    DWORD n = 0;
    (void)DeviceIoControl(h, kSetExternalBacking, &how, sizeof how, nullptr, 0, &n, nullptr);  // refused: it stays as it is
    CloseHandle(h);
  }
  DWORD high = 0;
  const DWORD low = GetCompressedFileSizeW(file.c_str(), &high);
  if (low == INVALID_FILE_SIZE && GetLastError() != NO_ERROR) return 0;
  return (static_cast<uint64_t>(high) << 32) | low;
}

Result<OnlyTracks> onlyTracks(const doc::Snapshot& whole, std::span<const doc::TrackId> tracks) {
  std::vector<doc::TrackId> gone;
  doc::TrackId first;
  size_t chosen = 0;
  for (const doc::TrackPtr& t : whole->tracks) (void)stays(*t, tracks, gone);
  doc::forEachTrack(*whole, [&](const doc::Track& t, const doc::Track*) {
    const auto path = has(tracks, t.id) ? doc::findTrack(*whole, t.id) : std::nullopt;
    if (!path || path->list != doc::TrackList::Main) return;
    if (chosen++ == 0) first = t.id;
  });
  OnlyTracks out;
  if (chosen == 0 || gone.empty()) return out;
  std::vector<doc::LanePtr> curves;
  doc::Snapshot p = whole;
  doc::ChangeSet cs;
  for (const doc::TrackId t : gone) {
    curvesOn(*doc::findTrackPtr(*whole, t), curves);
    auto r = doc::apply(p, doc::RemoveTrack{t}, cs);
    if (!r) return std::move(r).error();
    p = std::move(*r);
  }
  for (const doc::LanePtr& l : curves) {
    auto r = doc::apply(p, doc::AddAutomationLane{first, l}, cs);
    if (!r) return std::move(r).error();
    p = std::move(*r);
  }
  if (!doc::samplesOf(*p).empty()) {
    std::vector<doc::SampleResolution> none;  // what would be missed if no file were there: what plays
    for (const doc::SampleRef& r : doc::samplesOf(*p)) none.push_back({r.id, {}, {}});
    const std::vector<doc::SampleId> used = doc::missingSamples(*p, none);
    auto list = std::make_shared<doc::SampleList>(doc::samplesOf(*p));
    std::erase_if(*list, [&](const doc::SampleRef& r) { return std::find(used.begin(), used.end(), r.id) == used.end(); });
    auto n = std::make_shared<doc::Project>(*p);
    n->samples = std::move(list);
    p = std::move(n);
  }
  out.label = chosen == 1 ? "\xE2\x80\x9C" + doc::findTrackPtr(*p, first)->name + "\xE2\x80\x9D" : std::to_string(chosen) + " tracks";
  out.cut = cutFrom(*whole, *p);
  out.project = std::move(p);
  return out;
}

}  // namespace pq::views::bugreport
