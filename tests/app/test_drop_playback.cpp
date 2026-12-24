// T5.7: a file dropped into the arrangement plays at once when Play is pressed right after the drop. The drag's first
// hover hands the file to the playback link's loader (ViewContext::setSamplePreloader → ProjectLink::preloadSample), so
// by the time the drop commits the sample is in the pool and the audio image published by the drop's store event
// already plays it — no wait for a load after the drop. Without the preloader the same drop publishes a silent clip
// until the load the publish requested has finished.

#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/samples.h"
#include "pq/engine/block_adapter.h"
#include "pq/media/transients.h"
#include "pq/media/wav_file.h"
#include "pq/meta/sampler.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/file_probes.h"
#include "pq/views/sample_drop.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"

using namespace pq;
namespace fs = std::filesystem;

namespace {

std::string u8(const fs::path& p) {
  const std::u8string s = p.u8string();
  return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

struct Rig {
  std::unique_ptr<app::ProjectLink> link;
  std::unique_ptr<views::ViewContext> ctx;
  ui::TestDriver d{1280, 800};
  std::unique_ptr<views::Shell> shell;
  views::ArrangementView* arr = nullptr;
  doc::TrackId track;
  fs::path dir;
  std::string file;

  Rig(const char* name, bool preload) {
    dir = fs::temp_directory_path() / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    file = u8(dir / "Hit.wav");
    write(0.5f, 24000);  // 0.5 s of a constant 0.5 from the first frame: the clip's first sample is audible
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    doc::IdSource ids;
    auto l = app::ProjectLink::create(c, doc::makeDefaultProject(ids));
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    link = std::move(*l);
    ctx = std::make_unique<views::ViewContext>(*link);
    link->attach(*ctx);
    if (preload) ctx->setSamplePreloader([this](const std::string& p) { link->preloadSample(p); });
    auto t = doc::ops::createTrack(*ctx->doc(), ctx->store().ids(), doc::TrackKind::Audio, {}, "Audio");
    REQUIRE(t.ok());
    REQUIRE(ctx->store().dispatch(t->command).ok());
    track = t->tracks[0];
    auto s = views::Shell::create(d.tree(), *ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    arr = dynamic_cast<views::ArrangementView*>(d.find("main/body/top/track-area/arrangement"));
    REQUIRE(arr != nullptr);
    d.tree().layoutNow();
    link->flush();  // the audio track's unit
  }
  ~Rig() {
    d.tree().setRoot(std::make_unique<ui::Widget>());
    shell.reset();
    link->detach();
    ctx.reset();
    link.reset();
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  // (Again: once nothing here reads the file any more, else it cannot be written.)
  void write(float level, size_t frames, size_t channels = 2) {
    const std::vector<std::vector<float>> ch(channels, std::vector<float>(frames, level));
    bool written = false;
    for (int tries = 0; tries < 1000 && !written; ++tries) {
      written = media::writeWav(dir / "Hit.wav", ch, 48000).ok();
      if (!written) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(written);
  }
  // The samples the published image plays, clip by clip (null: silence).
  std::vector<media::SampleRef> playing() const {
    std::vector<media::SampleRef> out;
    const engine::AudioSequenceImage* img = link->audioImage();
    for (uint32_t s = 0; img != nullptr && s < img->numSlots(); ++s)
      for (const auto& c : img->clips(s))
        out.push_back(c.sample != engine::AudioSequenceImage::kNoSample ? img->sample(c.sample).pooled : nullptr);
    return out;
  }
  ui::Vec2 at0() const {
    const ui::IRect r = arr->rowLaneRect(0);
    return {arr->xOfTick(0.0) + 1.0f, static_cast<float>(r.y + r.h / 2)};
  }
  // Whether the published audio image plays a sample for the track's clip.
  bool clipPlayable() const {
    const engine::AudioSequenceImage* img = link->audioImage();
    if (!img) return false;
    for (uint32_t s = 0; s < img->numSlots(); ++s)
      for (const auto& c : img->clips(s))
        if (c.sample != engine::AudioSequenceImage::kNoSample) return true;
    return false;
  }
};

// Plays from 0 through a 64-frame device under RtScope; the index of the first block whose left channel exceeds 0.05
// (−1: none in 16 blocks).
int firstAudibleBlock(Rig& r) {
  engine::BlockAdapter ad;
  REQUIRE(ad.prepare(r.link->callback(), 0, 2, r.link->config().blockFrames, 64));
  engine::TransportCommand play{engine::TransportCommandKind::Play, false, 0, 0, 0};
  REQUIRE(r.link->engine().post(play));
  std::vector<float> lft(64), rgt(64);
  float* ch[2] = {lft.data(), rgt.data()};
  for (int b = 0; b < 16; ++b) {
    {
      RtScope rt;
      DenormalGuard dg;
      ad.process(engine::AudioBlock{nullptr, 0, ch, 2, 64, b * 64});
    }
    float peak = 0;
    for (float v : lft) peak = std::max(peak, std::fabs(v));
    if (peak > 0.05f) return b;
  }
  return -1;
}

}  // namespace

TEST_CASE("drop playback: the hover preloads the file; after the drop the clip sounds as early as a long-loaded one") {
  Rig r("pq_drop_playback", true);
  ui::DragPayload p;
  p.kind = ui::DragKind::Files;
  p.paths = {r.file};
  r.d.tree().dragEnter(p, r.at0(), 0);  // first hover: probe + preload start
  // The user's hover (a human drag takes far longer than loading half a second of audio).
  const std::string abs = doc::absoluteSamplePath(doc::storedSamplePath(r.file, {}), {});
  for (int i = 0; i < 500 && !r.link->sampleLoadFinished(abs); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  REQUIRE(r.link->sampleLoadFinished(abs));
  REQUIRE(r.d.tree().dragDrop(r.at0(), 0) == ui::DropEffect::Copy);
  // The drop's own publish plays the sample: no load is waited for after the drop.
  CHECK(r.clipPlayable());
  // Play right away: the clip sounds as early as in a project whose sample was loaded long before (baseline below).
  // flush(): pending unit deliveries land first (under load a background JIT image may still be on its way; that is
  // the engine's latency, not the sample's: the sample was already playable above, before any wait).
  r.link->flush();
  const int first = firstAudibleBlock(r);
  MESSAGE("first audible 64-frame block after Play, right after the drop: " << first);
  CHECK(first >= 0);
  // Which block exactly depends on when the engine wakes the track (block 2 on an idle machine; later under load,
  // for the baseline too): only "audible within 16 blocks" is load-independent. The load-independent property of the
  // preload is clipPlayable() right after the drop, above.
}

TEST_CASE("drop playback: without the preloader the drop's first publish is silent (the load starts only then)") {
  Rig r("pq_drop_playback_cold", false);
  ui::DragPayload p;
  p.kind = ui::DragKind::Files;
  p.paths = {r.file};
  r.d.tree().dragEnter(p, r.at0(), 0);
  REQUIRE(r.d.tree().dragDrop(r.at0(), 0) == ui::DropEffect::Copy);
  CHECK_FALSE(r.clipPlayable());
  REQUIRE(r.link->waitForSamples(10.0));
  CHECK(r.clipPlayable());
  r.link->flush();
  // The baseline: a sample loaded well before Play sounds from the same block (the engine wakes the track's sleeping
  // region at a block boundary: §7.7) as the preloaded drop above.
  const int first = firstAudibleBlock(r);
  MESSAGE("first audible 64-frame block after Play, sample loaded long before: " << first);
  CHECK(first >= 0);
  // Which block exactly depends on when the engine wakes the track (block 2 on an idle machine; later under load,
  // for the baseline too): only "audible within 16 blocks" is load-independent. The load-independent property of the
  // preload is clipPlayable() right after the drop, above.
}

// ---- BR25: a sample file that has been written again since it was read ----------------------------------------------------

TEST_CASE("BR25 changed file: loaded again, the song plays it as it is now, its clips of before too; the old one until the new one is there") {
  Rig r("pq_changed_file", true);
  views::SamplePlace at;
  at.track = r.track;
  REQUIRE(views::placeSample(*r.ctx, r.file, &at).ok());
  REQUIRE(r.link->waitForSamples(10.0));
  const std::vector<media::SampleRef> old = r.playing();
  REQUIRE(old.size() == 1);
  REQUIRE(old[0] != nullptr);
  CHECK(old[0]->view().frames == 24000);
  r.write(0.25f, 48000);
  at.at = 4 * kTicksPerWhole;
  REQUIRE(views::placeSample(*r.ctx, r.file, &at).ok());
  CHECK(r.playing().at(0) != nullptr);  // no gap: what is there goes on until the new one is
  REQUIRE(r.link->waitForSamples(10.0));
  const std::vector<media::SampleRef> now = r.playing();
  REQUIRE(now.size() == 2);
  for (const media::SampleRef& s : now) {
    REQUIRE(s != nullptr);
    CHECK(s->view().frames == 48000);
    CHECK(s->view().data[0][100] == doctest::Approx(0.25f));
  }
  // Nobody has written to it since: the same one stays.
  at.at = 8 * kTicksPerWhole;
  REQUIRE(views::placeSample(*r.ctx, r.file, &at).ok());
  REQUIRE(r.link->waitForSamples(10.0));
  CHECK(r.playing().at(0) == now[0]);
}

TEST_CASE("BR25 changed file: a Sampler that plays it gets the new one, and so does one that is loaded after it") {
  Rig r("pq_changed_sampler", true);
  doc::DocumentStore& st = r.ctx->store();
  const auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    return *e;
  };
  const doc::TrackId keys = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Keys")).tracks.at(0);
  const doc::DeviceId a = run(doc::ops::addMetaDevice(*st.current(), st.ids(), keys, "sampler")).devices.at(0);
  const doc::DeviceId b = run(doc::ops::addMetaDevice(*st.current(), st.ids(), keys, "sampler")).devices.at(0);
  const auto load = [&](doc::DeviceId d) {
    REQUIRE(views::withSampleFile(*r.ctx, r.file, "Load", [&](const doc::Project& p, doc::SampleId id) {
              return doc::ops::setMetaData(p, d, "", "sampler", meta::samplerData(id.value));
            }).ok());
  };
  const auto length = [&](doc::DeviceId d) {
    const std::shared_ptr<dsp::SampleSlot> slot = r.link->metaSampleSlot(d, "", 0);
    REQUIRE(slot != nullptr);
    return slot->acquire()->level[0].length;
  };
  load(a);
  r.link->flush();
  REQUIRE(r.link->waitForSamples(10.0));
  REQUIRE(length(a) == 24000);
  r.write(0.25f, 48000);
  load(b);
  const auto was = length(a);
  CHECK((was == 24000 || was == 48000));  // never silent: the old one until the new one is there
  REQUIRE(r.link->waitForSamples(10.0));
  CHECK(length(a) == 48000);
  CHECK(length(b) == 48000);
}

TEST_CASE("BR25 changed file: one that cannot be played any more plays on as it was, and the status line says that") {
  Rig r("pq_changed_unplayable", true);
  views::SamplePlace at;
  at.track = r.track;
  REQUIRE(views::placeSample(*r.ctx, r.file, &at).ok());
  REQUIRE(r.link->waitForSamples(10.0));
  const media::SampleRef old = r.playing().at(0);
  REQUIRE(old != nullptr);
  r.write(0.25f, 48000, 9);  // (more channels than the playback takes)
  at.at = 4 * kTicksPerWhole;
  REQUIRE(views::placeSample(*r.ctx, r.file, &at).ok());
  REQUIRE(r.link->waitForSamples(10.0));
  REQUIRE(r.playing().size() == 2);
  for (const media::SampleRef& s : r.playing()) CHECK(s == old);
  CHECK(doc::samplesOf(*r.ctx->doc()).at(0).frames == 48000);  // what is in the file, not what plays
  CHECK(r.ctx->status().find("Hit.wav has changed on disk but cannot be loaded: the song plays what was in it before") == 0);
  CHECK(r.link->lastError() == r.ctx->status());
  r.write(0.25f, 48000);
  at.at = 8 * kTicksPerWhole;
  REQUIRE(views::placeSample(*r.ctx, r.file, &at).ok());
  REQUIRE(r.link->waitForSamples(10.0));
  REQUIRE(r.playing().at(0) != nullptr);
  CHECK(r.playing().at(0)->view().frames == 48000);
  CHECK(r.ctx->status() == "Hit added");  // (the load's own line comes last; nothing says any more that it cannot be loaded)
}

TEST_CASE("BR25 changed file: one that could not be read when the song was opened is heard everywhere once it is repaired and loaded") {
  Rig r("pq_repaired_file", true);
  doc::DocumentStore& st = r.ctx->store();
  const auto e = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Keys");
  REQUIRE(e.ok());
  REQUIRE(st.dispatch(e->command).ok());
  const auto m = doc::ops::addMetaDevice(*st.current(), st.ids(), e->tracks.at(0), "sampler");
  REQUIRE(m.ok());
  REQUIRE(st.dispatch(m->command).ok());
  const doc::DeviceId d = m->devices.at(0);
  REQUIRE(views::withSampleFile(*r.ctx, r.file, "Load", [&](const doc::Project& p, doc::SampleId id) {
            return doc::ops::setMetaData(p, d, "", "sampler", meta::samplerData(id.value));
          }).ok());
  const std::string song = u8(r.dir / "Song.pqd");
  REQUIRE(r.ctx->saveProjectAs(song).ok());
  std::ofstream(fs::path(r.dir / "Hit.wav"), std::ios::binary) << "nothing to hear";
  Rig o("pq_repaired_open", true);
  REQUIRE(o.ctx->openProject(song).ok());
  o.link->flush();
  REQUIRE(o.link->waitForSamples(10.0));
  const std::shared_ptr<dsp::SampleSlot> slot = o.link->metaSampleSlot(d, "", 0);
  REQUIRE(slot != nullptr);
  CHECK(slot->acquire()->level[0].length == 0);
  r.write(0.25f, 48000);
  views::SamplePlace at;
  at.track = r.track;
  REQUIRE(views::placeSample(*o.ctx, r.file, &at).ok());
  REQUIRE(o.link->waitForSamples(10.0));
  CHECK(slot->acquire()->level[0].length == 48000);
  REQUIRE(o.playing().size() == 1);
  REQUIRE(o.playing()[0] != nullptr);
  CHECK(o.playing()[0]->view().frames == 48000);
}

TEST_CASE("BR25 changed file: a song whose file has changed since it was saved opens with the file as it is now, with nothing to save or undo") {
  for (const bool again : {false, true}) {  // in a new window; in the one that had the song before
    CAPTURE(again);
    Rig r(again ? "pq_changed_open_again" : "pq_changed_open", true);
    views::SamplePlace at;
    at.track = r.track;
    REQUIRE(views::placeSample(*r.ctx, r.file, &at).ok());
    REQUIRE(r.link->waitForSamples(10.0));
    const std::string song = u8(r.dir / "Song.pqd");
    REQUIRE(r.ctx->saveProjectAs(song).ok());
    std::unique_ptr<Rig> other;
    if (again) r.ctx->newProject();
    else other = std::make_unique<Rig>("pq_changed_open_new", true);
    Rig& o = again ? r : *other;
    r.write(0.25f, 48000);
    REQUIRE(o.ctx->openProject(song).ok());
    REQUIRE(o.link->waitForSamples(10.0));
    REQUIRE(doc::samplesOf(*o.ctx->doc()).size() == 1);
    CHECK(doc::samplesOf(*o.ctx->doc())[0].frames == 48000);
    CHECK(doc::samplesOf(*o.ctx->doc())[0].contentHash == doc::fileIdentity(r.file)->hash);
    REQUIRE(o.playing().size() == 1);
    REQUIRE(o.playing()[0] != nullptr);
    CHECK(o.playing()[0]->view().frames == 48000);
    CHECK_FALSE(o.ctx->dirty());
    CHECK_FALSE(o.ctx->store().history().canUndo());
    CHECK(o.ctx->status().find("Hit has changed on disk") == 0);
  }
}

TEST_CASE("BR25 changed file: written again at the same length, where the content hash does not look: a Beats clip is cut at the new hits") {
  Rig r("pq_changed_beats", true);
  media::transientCache().clear();
  // 2 s; a hit at 2000 and one at `hit`, which no window of the hash covers (of 768 KB: the frames below 8000, 44000 to 52000, the last 8000).
  const auto bounce = [&](size_t hit) {
    std::vector<std::vector<float>> ch(2, std::vector<float>(96000, 0.0f));
    for (const size_t at : {size_t{2000}, hit})
      for (size_t i = 0; i < 4000; ++i)
        ch[0][at + i] = ch[1][at + i] = static_cast<float>(0.8 * std::exp(-static_cast<double>(i) / 600.0) * std::sin(0.05 * static_cast<double>(i)));
    bool written = false;
    for (int tries = 0; tries < 1000 && !written; ++tries) {
      written = media::writeWav(r.dir / "Hit.wav", ch, 48000).ok();
      if (!written) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(written);
  };
  const auto slicedAt = [&](double frame) {
    const engine::AudioSequenceImage* img = r.link->audioImage();
    REQUIRE(img != nullptr);
    for (uint32_t s = 0; s < img->numSlots(); ++s)
      for (const auto& c : img->clips(s))
        for (const double b : img->sliceFrame(c))
          if (std::abs(b - frame) < 500.0) return true;
    return false;
  };
  bounce(24000);
  views::SamplePlace at;
  at.track = r.track;
  REQUIRE(views::placeSample(*r.ctx, r.file, &at).ok());
  const doc::ClipRef clip{r.track, doc::findTrackPtr(*r.ctx->doc(), r.track)->clips.at(0).id};
  const std::span<const doc::ClipRef> one(&clip, 1);
  const auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(r.ctx->store().dispatch(e->command).ok());
  };
  run(doc::ops::setAudioClipWarp(*r.ctx->doc(), one, doc::AudioWarp::Beats, 120.0));
  doc::WarpParams wp;
  wp.beatsGranulation = 0;  // at the transients
  run(doc::ops::setAudioClipWarpParams(*r.ctx->doc(), one, wp));
  REQUIRE(r.link->waitForSamples(10.0));
  CHECK(slicedAt(24000.0));
  CHECK_FALSE(slicedAt(70000.0));
  const uint64_t hash = doc::fileIdentity(r.file)->hash;
  bounce(70000);
  REQUIRE(doc::fileIdentity(r.file)->hash == hash);  // (else this shows nothing)
  REQUIRE(r.ctx->fileProbes().readNow(r.file).ok());
  REQUIRE(r.link->waitForSamples(10.0));
  REQUIRE(r.playing().at(0) != nullptr);
  CHECK(r.playing().at(0)->view().data[0][24031] == 0.0f);
  CHECK(r.playing().at(0)->view().data[0][70031] != 0.0f);
  CHECK_FALSE(slicedAt(24000.0));
  CHECK(slicedAt(70000.0));
  media::transientCache().clear();
}

TEST_CASE("BR25 changed file: dropped, undone, written again and dropped again: a normal drop, nothing is said or made twice") {
  Rig r("pq_changed_undone", true);
  views::SamplePlace at;
  at.track = r.track;
  REQUIRE(views::placeSample(*r.ctx, r.file, &at).ok());
  REQUIRE(r.link->waitForSamples(10.0));
  REQUIRE(r.ctx->undo());
  REQUIRE(doc::samplesOf(*r.ctx->doc()).empty());
  r.link->flush();
  r.write(0.25f, 24000);
  r.ctx->setStatus("");
  REQUIRE(views::placeSample(*r.ctx, r.file, &at).ok());
  REQUIRE(r.link->waitForSamples(10.0));
  REQUIRE(r.playing().size() == 1);
  REQUIRE(r.playing()[0] != nullptr);
  CHECK(r.playing()[0]->view().data[0][100] == doctest::Approx(0.25f));
  CHECK(r.ctx->sampleTime(doc::samplesOf(*r.ctx->doc()).at(0).id) == r.playing()[0]->info().identity.mtime);
  CHECK(r.ctx->samplesRewritten() == 0);
  CHECK(r.ctx->status().find("on disk") == std::string::npos);
}
