// T5.10: the browser's data in the views (pq/views/browser/library.h).

#include "pq/views/browser/library.h"

#include <algorithm>

#include "pq/library/indexer.h"
#include "pq/views/browser/preview_port.h"

namespace pq::views {

std::string placeKey(std::string_view root) { return library::foldedPathKey(root); }

namespace {

std::string lastComponent(std::string_view path) {
  while (!path.empty() && (path.back() == '/' || path.back() == '\\')) path.remove_suffix(1);
  const size_t s = path.find_last_of("/\\");
  return std::string(s == std::string_view::npos ? path : path.substr(s + 1));
}

std::string nativePath(std::string_view path) {
  std::string s(path);
  std::replace(s.begin(), s.end(), '/', '\\');
  while (s.size() > 3 && s.back() == '\\') s.pop_back();  // keep "C:\"
  return s;
}

}  // namespace

Library::Library(ViewContext& ctx)
    : ctx_(ctx), tags_(std::make_shared<library::TagStore>()), usage_(std::make_shared<library::UsageStore>()) {
  project_ = ctx_.projectDir();
  rebuildPlaces();
  projectSub_ = ctx_.observe([this](uint32_t bits) {
    if (!(bits & view_change::kProject) || ctx_.projectDir() == project_) return;
    project_ = ctx_.projectDir();
    rebuildPlaces();
  });
}

Library::~Library() = default;

void Library::rebuildPlaces() {
  std::vector<library::PlaceSpec> p;
  if (!userLibrary_.empty()) p.push_back({userLibrary_, library::PlaceKind::UserLibrary, "User Library"});
  if (openProjects_.empty()) {
    if (!project_.empty()) p.push_back({nativePath(project_), library::PlaceKind::Project, lastComponent(project_)});
  } else {  // TB.5
    for (const std::string& d : openProjects_) p.push_back({nativePath(d), library::PlaceKind::Project, lastComponent(d)});
  }
  for (const std::string& f : folders_) p.push_back({f, library::PlaceKind::Folder, lastComponent(f)});
  // T5.x-samples-folder: the Samples folder second, unless another place already holds it (the default lies in the
  // User Library).
  if (const std::string s = samplesFolder(); !s.empty()) {
    const std::string key = placeKey(s);
    const bool covered = std::any_of(p.begin(), p.end(), [&](const library::PlaceSpec& q) {
      const std::string k = placeKey(q.root);
      return key == k || (key.size() > k.size() && key.compare(0, k.size(), k) == 0 && key[k.size()] == '\\');
    });
    if (!covered) p.insert(p.begin() + (userLibrary_.empty() ? 0 : 1), {s, library::PlaceKind::Folder, "Samples"});
  }
  if (p == places_) return;
  places_ = std::move(p);
  if (indexer_) indexer_->setPlaces(places_);
  ctx_.libraryChanged();
}

void Library::setUserLibrary(std::string root) {
  userLibrary_ = root.empty() ? std::string() : nativePath(root);
  rebuildPlaces();
}

bool Library::changeUserLibrary(std::string_view root) {
  const std::string n = nativePath(root);
  if (n.empty() || placeKey(n) == placeKey(userLibrary_)) return false;
  setUserLibrary(n);
  if (userLibraryListener_) userLibraryListener_(userLibrary_);
  return true;
}

std::string Library::samplesFolder() const { return samplesFolder_.empty() ? userPath("Samples") : samplesFolder_; }

void Library::setSamplesFolder(std::string root) {
  samplesFolder_ = root.empty() ? std::string() : nativePath(root);
  rebuildPlaces();
}

bool Library::changeSamplesFolder(std::string_view root) {
  const std::string n = nativePath(root);
  if (n.empty() || placeKey(n) == placeKey(samplesFolder())) return false;
  setSamplesFolder(n);
  if (samplesFolderListener_) samplesFolderListener_(samplesFolder_);
  return true;
}

void Library::setFolders(std::vector<std::string> roots) {
  folders_.clear();
  for (std::string& r : roots) {
    std::string n = nativePath(r);
    if (std::none_of(folders_.begin(), folders_.end(), [&](const std::string& f) { return placeKey(f) == placeKey(n); }))
      folders_.push_back(std::move(n));
  }
  rebuildPlaces();
}

void Library::setOpenProjects(std::vector<std::string> dirs) {  // TB.5
  if (dirs == openProjects_) return;
  openProjects_ = std::move(dirs);
  rebuildPlaces();
}

void Library::follow(const Library& other) {  // TB.5
  previewSettings_ = other.previewSettings_;
  const bool tags = tags_ != other.tags_;
  if (tags) {
    tags_ = other.tags_;
    entryTags_.reset();
  }
  if (usage_ != other.usage_) {
    usageSaver_ = other.usageSaver_;  // (this one's writes what it owed)
    usage_ = other.usage_;
    usedFor_.reset();
    usedVersion_ = ~0ull;
  }
  userLibrary_ = other.userLibrary_;
  samplesFolder_ = other.samplesFolder_;
  folders_ = other.folders_;
  rebuildPlaces();
  if (tags) ctx_.libraryChanged();
}

bool Library::addPlace(std::string_view folder) {
  const std::string n = nativePath(folder);
  const std::string key = placeKey(n);
  for (const library::PlaceSpec& p : places_)
    if (placeKey(p.root) == key) return false;
  folders_.push_back(n);
  rebuildPlaces();
  if (foldersListener_) foldersListener_(folders_);
  return true;
}

bool Library::removePlace(std::string_view folder) {
  const std::string key = placeKey(folder);
  const auto it = std::find_if(folders_.begin(), folders_.end(), [&](const std::string& f) { return placeKey(f) == key; });
  if (it == folders_.end()) return false;
  folders_.erase(it);
  rebuildPlaces();
  if (foldersListener_) foldersListener_(folders_);
  return true;
}

void Library::setIndexer(library::Indexer* indexer) {
  indexer_ = indexer;
  if (indexer_) indexer_->setPlaces(places_);
  indexChanged();
}

void Library::setIndex(std::shared_ptr<const library::Index> index) {
  fixed_ = std::move(index);
  indexChanged();
}

std::shared_ptr<const library::Index> Library::index() const {
  if (indexer_) return indexer_->index();
  return fixed_;
}

void Library::indexChanged() {
  ++generation_;
  if (const auto idx = index(); idx && tags_->reconcile(*idx) && !tags_->file().empty()) (void)tags_->save();
  ctx_.libraryChanged();
}

Status Library::setTagFile(const std::filesystem::path& file) {
  tags_ = std::make_shared<library::TagStore>(file);
  entryTags_.reset();
  Status s = tags_->load();
  ctx_.libraryChanged();
  return s;
}

void Library::tagsChanged() {
  if (!tags_->file().empty())
    if (Status s = tags_->save(); !s) ctx_.setStatus("Could not save tags: " + s.error().message);
  entryTags_.reset();
  ctx_.libraryChanged();
}

std::shared_ptr<const library::EntryTags> Library::entryTags() { return entryTags(index()); }

std::shared_ptr<const library::EntryTags> Library::entryTags(const std::shared_ptr<const library::Index>& idx) {
  if (!idx) return nullptr;
  if (!entryTags_ || tagsFor_ != idx || tagsVersion_ != tags_->version()) {
    entryTags_ = library::buildEntryTags(*idx, *tags_);
    tagsFor_ = idx;
    tagsVersion_ = tags_->version();
  }
  return entryTags_;
}

// --- SP.1: the preview's settings, use counts --------------------------------------------------------------------------

void Library::setPreviewVolumeDb(float db) {
  previewSettings_.volumeDb = db;
  if (preview_) preview_->setVolumeDb(db);
}

bool Library::playPreview(const library::Index& idx, uint32_t entry, double fromSeconds) {
  if (!preview_ || entry >= idx.entryCount() || idx.kind(entry) != library::ItemKind::Sample) return false;
  PreviewRequest req;
  req.path = idx.path(entry);
  req.startSeconds = fromSeconds;
  req.sync = previewSettings_.sync;
  req.fileBpm = idx.entries.bpm[entry];
  req.projectBpm = ctx_.doc()->timeline->tempoMap.bpmAt(ctx_.startMarker());
  preview_->setVolumeDb(previewSettings_.volumeDb);
  preview_->play(req);
  return true;
}

Status Library::setUsageFile(const std::filesystem::path& file) {
  usageSaver_.reset();  // (writes what the previous file still owed)
  usage_ = std::make_shared<library::UsageStore>(file);
  usedFor_.reset();
  usedVersion_ = ~0ull;
  Status s = usage_->load();
  if (!usage_->saveBlocked()) usageSaver_ = std::make_shared<library::UsageSaver>(file);
  return s;
}

void Library::noteSampleUse(std::string_view absPath, uint64_t size) {
  if (absPath.empty()) return;
  library::TagKey key;
  const std::shared_ptr<const library::Index> idx = index();
  if (const uint32_t e = idx ? idx->findPath(absPath) : library::Index::kNone; e != library::Index::kNone) {
    key = library::tagKeyOf(*idx, e);
  } else {  // outside every place: by path + size (it takes its file ID when a place lists it: UsageStore::resolve)
    key.path = nativePath(absPath);
    key.size = size;
  }
  usage_->note(key);
  if (usageSaver_) usageSaver_->post(usage_->items());
}

const std::vector<library::UsageStore::Used>& Library::usedSamples(const std::shared_ptr<const library::Index>& idx) {
  if (usedFor_ != idx || usedVersion_ != usage_->version()) {
    bool changed = false;
    used_ = idx ? usage_->resolve(*idx, &changed) : std::vector<library::UsageStore::Used>{};
    usedFor_ = idx;
    usedVersion_ = usage_->version();
    if (changed && usageSaver_) usageSaver_->post(usage_->items());  // a rename followed: the stored paths moved
  }
  return used_;
}

void Library::flushUsage() {
  if (usageSaver_) usageSaver_->flush();
}

}  // namespace pq::views
