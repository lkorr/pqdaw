// AL.1: Ableton Live Sets into pqdaw — see pq/views/als_import.h.

#include "pq/views/als_import.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "pq/core/file_io.h"
#include "pq/document/als_import.h"
#include "pq/views/file_probes.h"
#include "pq/views/view_context.h"

namespace pq::views {

namespace fs = std::filesystem;

namespace {

constexpr uintmax_t kMaxAlsBytes = 256ull << 20;  // a gzip'd set this large is no Live Set

Result<std::vector<uint8_t>> readAll(const fs::path& p) {
  std::error_code ec;
  if (const uintmax_t size = fs::file_size(p, ec); !ec && size > kMaxAlsBytes)
    return Error{ErrorCode::InvalidArgument, "larger than 256 MB", {}};
  std::ifstream in(p, std::ios::binary);
  if (!in) return Error{ErrorCode::NotFound, "cannot open the file", {}};
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (in.bad()) return Error{ErrorCode::Io, "read error", {}};
  return bytes;
}

}  // namespace

Result<AlsImported> importAbletonSet(ViewContext& ctx, const std::string& path, bool asNewProject, doc::TrackId after) {
  const fs::path fp = pathFromUtf8(path);
  auto bytes = readAll(fp);
  if (!bytes) return std::move(bytes).error();
  auto set = doc::parseAls(*bytes);
  if (!set) return std::move(set).error();
  if (asNewProject) ctx.newProject();
  doc::ops::AlsImportOptions opt;
  opt.replaceProject = asNewProject;
  opt.after = after;
  opt.alsDir = utf8Of(fp.parent_path());
  opt.projectDir = ctx.projectDir();
  // Samples: the context's probes (the browser's and the drops'), one file at a time.
  opt.probe = [&ctx](std::string_view p) -> Result<doc::SampleProbe> {
    FileProbes& probes = ctx.fileProbes();
    const std::string paths[1] = {std::string(p)};
    (void)probes.request(paths);
    if (!probes.wait(paths, std::chrono::seconds(10))) return Error{ErrorCode::Io, "not read in time", {}};
    const ProbedFile f = probes.snapshot(paths)[0];
    if (f.state != ProbedFile::State::Ready) return Error{ErrorCode::Io, f.error.empty() ? std::string("unreadable") : f.error, {}};
    return doc::SampleProbe{f.frames, f.rate, f.channels};
  };
  // AL.3: plug-ins by class id among the scanned ones.
  const std::vector<doc::PluginRef> catalog = ctx.pluginCatalog();
  opt.findPlugin = [&catalog](std::string_view format, std::string_view uid) -> std::optional<doc::PluginRef> {
    for (const doc::PluginRef& r : catalog)
      if (r.format == format && r.uid == uid) return r;
    return std::nullopt;
  };
  doc::ops::AlsImportReport rep;
  auto e = doc::ops::importAls(*ctx.doc(), ctx.store().ids(), *set, opt, &rep);
  if (!e) return std::move(e).error();
  // The plug-ins' stored states, handed to their instances before the edit creates them (as a device preset's).
  for (auto& [device, blob] : rep.pluginStates) ctx.seedPluginState(device, std::move(blob));
  if (Status s = ctx.store().dispatch(e->command); !s) return std::move(s).error();
  AlsImported out;
  out.tracks = e->tracks;
  out.report = rep.lines();
  const std::string name = utf8Of(fp.stem());
  std::fprintf(stderr, "[als import] %s\n", name.c_str());
  for (const std::string& l : out.report) std::fprintf(stderr, "[als import]   %s\n", l.c_str());
  const uint32_t clips = rep.midiClips + rep.audioClips;
  out.status = "Imported " + name + ": " + std::to_string(rep.tracks) + (rep.tracks == 1 ? " track, " : " tracks, ") +
               std::to_string(clips) + (clips == 1 ? " clip" : " clips");
  size_t skipped = rep.missingSamples.size() + rep.skippedDevices.size() + rep.missingPlugins.size() + rep.notes_.size() +
                   (rep.sessionClips ? 1 : 0) + (rep.skippedAutomation ? 1 : 0) + (rep.skippedMacroMappings ? 1 : 0);
  if (skipped) out.status += " (some parts were not imported: see the report)";
  return out;
}

}  // namespace pq::views
