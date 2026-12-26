// SM.2: the Sampler engine through the playback link — its Sample request gets a dsp::SampleSlot; the link resolves the
// data's SampleId, loads and pins the file (fully resident, with mips) and publishes it with the slice table; a data
// edit (another sample, new slices) publishes again without a compile; a sample that is missing, or none, is silence.
#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "pq/app/project_link.h"
#include "pq/core/grain_tap.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/store.h"
#include "pq/dsp/sampler_stretch.h"
#include "pq/engine/null_device.h"
#include "pq/engine/wav_file.h"
#include "pq/meta/sampler.h"

using namespace pq;
using namespace pq::doc;
using pq::app::LinkConfig;
using pq::app::ProjectLink;

namespace {

namespace fs = std::filesystem;

std::string utf8(const fs::path& p) {
  const std::u8string s = p.generic_u8string();
  return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

struct Song {
  DocumentStore store;
  fs::path dir;
  TrackId track;
  DeviceId sampler;
  explicit Song(const char* name) : dir(fs::temp_directory_path() / name) {
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    auto t = ops::createTrack(*store.current(), store.ids(), TrackKind::Midi);
    REQUIRE(t.ok());
    REQUIRE(store.dispatch(t->command).ok());
    track = t->tracks.at(0);
    auto d = ops::addMetaDevice(*store.current(), store.ids(), track, "sampler");
    REQUIRE_MESSAGE(d.ok(), (d.ok() ? std::string() : d.error().message));
    REQUIRE(store.dispatch(d->command).ok());
    sampler = d->devices.at(0);
  }
  ~Song() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  SampleId sample(const char* file, int64_t frames, uint32_t channels, double rate) {
    std::vector<std::vector<float>> ch(channels, std::vector<float>(static_cast<size_t>(frames)));
    for (uint32_t c = 0; c < channels; ++c)
      for (int64_t i = 0; i < frames; ++i) ch[c][static_cast<size_t>(i)] = static_cast<float>(0.5 * std::sin(0.01 * i + c));
    const fs::path p = dir / file;
    REQUIRE(engine::writeWav(p, ch, static_cast<uint32_t>(rate)).ok());
    SampleRef s;
    s.id = store.ids().sample();
    s.path = utf8(p);
    s.size = fs::file_size(p);
    s.frames = frames;
    s.rate = rate;
    s.channels = channels;
    s.displayName = file;
    REQUIRE(store.dispatch(Command{AddSample{s}}).ok());
    return s.id;
  }
  void edit(ProjectLink* link, const Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const Snapshot before = store.current();
    REQUIRE(store.dispatch(e->command).ok());
    if (link != nullptr) link->onDocumentChange(StoreEvent{StoreEventKind::Dispatch, before, store.current(), store.lastChanges()});
  }
};

std::unique_ptr<ProjectLink> makeLink(const Snapshot& s) {
  LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = false;
  auto l = ProjectLink::create(c, s);
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  return std::move(l.value());
}

}  // namespace

TEST_CASE("sampler link: the data's sample is pinned and published with its slices; a data edit republishes, no compile") {
  Song song("pq_sampler_link");
  const SampleId a = song.sample("a.wav", 24000, 2, 44100.0);
  const SampleId b = song.sample("b.wav", 9000, 1, 48000.0);
  song.edit(nullptr, ops::setMetaData(*song.store.current(), song.sampler, "", "sampler",
                                      meta::samplerData(a.value, {12000.0f, 0.0f, 6000.0f})));
  auto link = makeLink(song.store.current());
  link->flush();
  REQUIRE(link->waitForSamples(30.0));
  const std::shared_ptr<dsp::SampleSlot> slot = link->metaSampleSlot(song.sampler, "", 0);
  REQUIRE(slot != nullptr);
  const dsp::SampleSlot::Entry* e = slot->acquire();
  CHECK(e->level[0].length == 24000);
  CHECK(e->channels == 2);
  CHECK(e->levels == dsp::kMaxMipLevels);  // built at pin time
  CHECK(e->rateScale == doctest::Approx(44100.0 / 48000.0));
  REQUIRE(e->sliceCount == 3);
  CHECK(e->slices[0] == 0.0f);
  CHECK(e->slices[1] == 6000.0f);
  CHECK(e->slices[2] == 12000.0f);
  CHECK(e->level[0].ch[1][100] == doctest::Approx(0.5f * std::sin(1.0f + 1.0f)).epsilon(1e-3));  // the right channel
  const uint64_t gen = slot->generation();
  const uint64_t compiles = link->stats().compiles;
  // Another sample: published into the same slot, no compile.
  song.edit(link.get(), ops::setMetaData(*song.store.current(), song.sampler, "", "sampler", meta::samplerData(b.value)));
  REQUIRE(link->waitForSamples(30.0));
  link->flush();
  CHECK(link->stats().compiles == compiles);
  CHECK(link->metaSampleSlot(song.sampler, "", 0) == slot);
  CHECK(slot->generation() > gen);
  e = slot->acquire();
  CHECK(e->level[0].length == 9000);
  CHECK(e->channels == 1);
  CHECK(e->sliceCount == 0);
  CHECK(e->level[0].ch[1] == e->level[0].ch[0]);  // mono: the right channel is the left
  // The same data again: nothing published.
  const uint64_t gen2 = slot->generation();
  song.edit(link.get(), ops::setMetaData(*song.store.current(), song.sampler, "", "sampler", meta::samplerData(b.value)));
  CHECK(slot->generation() == gen2);
  // No sample: silence.
  song.edit(link.get(), ops::setMetaData(*song.store.current(), song.sampler, "", "sampler", meta::samplerData(0)));
  REQUIRE(link->waitForSamples(30.0));
  CHECK(slot->acquire()->level[0].length == 0);
}

TEST_CASE("OPT I10 sampler link: only an edit of the data or of the sample list looks at the Samplers") {
  Song song("pq_sampler_link_looks");
  const SampleId a = song.sample("a.wav", 24000, 2, 44100.0);
  const SampleId b = song.sample("b.wav", 9000, 1, 48000.0);
  song.edit(nullptr, ops::setMetaData(*song.store.current(), song.sampler, "", "sampler", meta::samplerData(a.value)));
  auto link = makeLink(song.store.current());
  link->flush();
  REQUIRE(link->waitForSamples(30.0));
  [[maybe_unused]] const ListenerId sub = song.store.subscribe([&](const StoreEvent& e) { link->onDocumentChange(e); });
  const std::shared_ptr<dsp::SampleSlot> slot = link->metaSampleSlot(song.sampler, "", 0);
  REQUIRE(slot != nullptr);
  CHECK(slot->acquire()->level[0].length == 24000);
  const uint64_t looks = link->stats().sampleRefreshes;
  for (int i = 1; i <= 5; ++i) REQUIRE(song.store.dispatch(SetTrackVolume{song.track, -static_cast<float>(i)}).ok());
  REQUIRE(song.store.dispatch(RenameTrack{song.track, "Sampler"}).ok());
  CHECK(link->stats().sampleRefreshes == looks);
  // Its data, there and back.
  song.edit(nullptr, ops::setMetaData(*song.store.current(), song.sampler, "", "sampler", meta::samplerData(b.value)));
  REQUIRE(link->waitForSamples(30.0));
  CHECK(link->stats().sampleRefreshes > looks);
  CHECK(slot->acquire()->level[0].length == 9000);
  REQUIRE(song.store.undo());
  REQUIRE(link->waitForSamples(30.0));
  CHECK(slot->acquire()->level[0].length == 24000);
  // The sample is found elsewhere: nothing but the list changes.
  const SampleId there = song.sample("c.wav", 12000, 1, 48000.0);
  REQUIRE(link->waitForSamples(30.0));
  std::optional<SampleRef> to;
  for (const SampleRef& s : *song.store.current()->samples)
    if (s.id == there) to = s;
  REQUIRE(to.has_value());
  to->id = a;
  const std::vector<SampleRef> moved{*to};
  song.store.relocateSamples(moved);
  REQUIRE(link->waitForSamples(30.0));
  CHECK(slot->acquire()->level[0].length == 12000);
}

TEST_CASE("sampler link: a missing file plays silence (no load error loop)") {
  Song song("pq_sampler_link_missing");
  const SampleId a = song.sample("gone.wav", 4800, 1, 48000.0);
  fs::remove(song.dir / "gone.wav");
  song.edit(nullptr, ops::setMetaData(*song.store.current(), song.sampler, "", "sampler", meta::samplerData(a.value)));
  auto link = makeLink(song.store.current());
  link->flush();
  REQUIRE(link->waitForSamples(30.0));
  const std::shared_ptr<dsp::SampleSlot> slot = link->metaSampleSlot(song.sampler, "", 0);
  REQUIRE(slot != nullptr);
  CHECK(slot->acquire()->level[0].length == 0);
  CHECK(slot->generation() == 2);  // the silent publish, once
  link->flush();
  REQUIRE(link->waitForSamples(30.0));
  CHECK(slot->generation() == 2);
}

// BR22.G (the engine fuzz's SIGSEGV in ConvEngine::process): the link drops its own reference to a deleted instance's
// SampleSlot (kFreedSlotSeconds after the compile without it), while the unit's old image (not replaced before the audio
// thread's next block, then crossfaded out) still reads it. The image must hold the slot, and let it go once it is freed.
TEST_CASE("sampler link: the image that plays a deleted sampler keeps its sample slot until it is freed") {
  Song song("pq_sampler_link_lifetime");
  const SampleId a = song.sample("a.wav", 24000, 2, 48000.0);
  song.edit(nullptr, ops::setMetaData(*song.store.current(), song.sampler, "", "sampler", meta::samplerData(a.value)));
  auto link = makeLink(song.store.current());
  link->flush();
  REQUIRE(link->waitForSamples(30.0));
  engine::NullDevice dev;
  engine::StreamConfig sc;
  sc.sampleRate = 48000;
  sc.bufferFrames = 256;
  sc.outputChannels = 2;
  REQUIRE(dev.open(sc, link->callback()).ok());
  link->play(0);
  for (int b = 0; b < 16; ++b) dev.processBlock();
  const std::weak_ptr<dsp::SampleSlot> old = link->metaSampleSlot(song.sampler, "", 0);
  REQUIRE_FALSE(old.expired());

  // No block runs between these edits: the old image stays the one installed. Freed ids are reused first in, first out:
  // three new samplers take every id the deleted one had.
  const DeviceId gone[] = {song.sampler};
  song.edit(link.get(), ops::deleteDevices(*song.store.current(), gone));
  link->flush();
  const uint32_t inUse = link->metaSlotsInUse();
  for (int k = 0; k < 3; ++k) {
    song.edit(link.get(), ops::addMetaDevice(*song.store.current(), song.store.ids(), song.track, "sampler"));
    link->flush();
  }
  CHECK(link->metaSlotsInUse() > inUse);
  // The link's own hold ends, still without a block.
  const auto t0 = std::chrono::steady_clock::now();
  while (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < ProjectLink::kFreedSlotSeconds + 0.1) {
    link->collect();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  link->collect();
  REQUIRE_FALSE(old.expired());  // (without the image's hold: freed here, and the next block reads it)

  for (int b = 0; b < 200; ++b) {  // the new images take over (a crossfade each)
    dev.processBlock();
    link->collect();
  }
  CHECK(old.expired());  // freed with the last image that read it: no leak
  dev.close();
}

// SM.5: the stretchers follow the warp setting (Complex / Complex Pro only: a Classic project allocates none), a
// stretcher per voice lane of the track (engine::voiceGroupsFor(polyphony) · 8), of the published sample's channel count.
TEST_CASE("sampler link: Complex builds a stretcher per voice lane before the image; other warp settings none") {
  Song song("pq_sampler_link_stretch");
  const SampleId a = song.sample("a.wav", 24000, 2, 48000.0);
  const SampleId b = song.sample("b.wav", 9000, 1, 48000.0);
  song.edit(nullptr, ops::setMetaData(*song.store.current(), song.sampler, "", "sampler", meta::samplerData(a.value)));
  auto link = makeLink(song.store.current());
  link->flush();
  REQUIRE(link->waitForSamples(30.0));
  const std::shared_ptr<dsp::SampleSlot> slot = link->metaSampleSlot(song.sampler, "", 0);
  REQUIRE(slot != nullptr);
  CHECK(slot->stretchView() == nullptr);  // warp Off (the default)
  for (const double warp : {1.0, 2.0, 3.0, 4.0}) {  // Re-Pitch, Beats, Tones, Texture: none either
    song.edit(link.get(), ops::setMetaSetting(*song.store.current(), song.sampler, "", "sampler", "warp", warp));
    link->flush();
    CHECK(slot->stretchView() == nullptr);
  }
  song.edit(link.get(), ops::setMetaSetting(*song.store.current(), song.sampler, "", "sampler", "warp", 5.0));  // Complex
  link->flush();
  const dsp::SamplerStretch* bank = slot->stretchView();
  REQUIRE(bank != nullptr);
  // The track's polyphony (its voice context's: lower.cpp contextPolyphony) in voice groups, the headroom one included.
  const uint32_t lanes = bank->lanes();
  CHECK(lanes % 8 == 0);
  CHECK(lanes >= 16);
  CHECK(bank->channels() == 2);
  CHECK(bank->memoryBytes() > size_t{lanes} * 512 * 1024);  // ≈ 0.75 MiB per stereo stretcher
  // Complex Pro keeps it; a mono sample rebuilds it mono (half the work and memory).
  song.edit(link.get(), ops::setMetaSetting(*song.store.current(), song.sampler, "", "sampler", "warp", 6.0));
  link->flush();
  CHECK(slot->stretchView() == bank);
  song.edit(link.get(), ops::setMetaData(*song.store.current(), song.sampler, "", "sampler", meta::samplerData(b.value)));
  REQUIRE(link->waitForSamples(30.0));
  link->flush();
  REQUIRE(slot->stretchView() != nullptr);
  CHECK(slot->stretchView()->channels() == 1);
  CHECK(slot->stretchView()->lanes() == lanes);
  // Slice mode plays unwarped: none; back to Classic + Tones: none.
  song.edit(link.get(), ops::setMetaSetting(*song.store.current(), song.sampler, "", "sampler", "mode", 2.0));
  link->flush();
  CHECK(slot->stretchView() == nullptr);
  song.edit(link.get(), ops::setMetaSetting(*song.store.current(), song.sampler, "", "sampler", "mode", 0.0));
  link->flush();
  CHECK(slot->stretchView() != nullptr);
  song.edit(link.get(), ops::setMetaSetting(*song.store.current(), song.sampler, "", "sampler", "warp", 3.0));
  link->flush();
  CHECK(slot->stretchView() == nullptr);
}

// SM.6: Granular asks for a GrainTap (request 2), which the link hangs on the instance's sample slot; other modes none.
TEST_CASE("sampler link: Granular gets a grain tap on its sample slot; other modes none") {
  Song song("pq_sampler_link_grains");
  const SampleId a = song.sample("a.wav", 24000, 2, 48000.0);
  song.edit(nullptr, ops::setMetaData(*song.store.current(), song.sampler, "", "sampler", meta::samplerData(a.value)));
  auto link = makeLink(song.store.current());
  link->flush();
  REQUIRE(link->waitForSamples(30.0));
  const std::shared_ptr<dsp::SampleSlot> slot = link->metaSampleSlot(song.sampler, "", 0);
  REQUIRE(slot != nullptr);
  CHECK(slot->grainTap() == nullptr);
  CHECK(link->metaGrainTap(song.sampler, "") == nullptr);
  song.edit(link.get(), ops::setMetaSetting(*song.store.current(), song.sampler, "", "sampler", "mode", 3.0));
  link->flush();
  const std::shared_ptr<GrainTap> tap = link->metaGrainTap(song.sampler, "");
  REQUIRE(tap != nullptr);
  CHECK(link->metaSampleSlot(song.sampler, "", 0) == slot);  // the same sample slot (no reload)
  CHECK(slot->grainTap() == tap.get());
  CHECK(slot->stretchView() == nullptr);
  song.edit(link.get(), ops::setMetaSetting(*song.store.current(), song.sampler, "", "sampler", "mode", 0.0));
  link->flush();
  CHECK(slot->grainTap() == nullptr);
}
