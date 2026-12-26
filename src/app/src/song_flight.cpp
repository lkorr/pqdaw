// SS.3: song_flight.h.

#include "song_flight.h"

#include <algorithm>
#include <filesystem>

#include "pq/core/file_io.h"
#include "pq/views/view_context.h"

namespace pq::app {

SongFlight::SongFlight(Host host) : host_(std::move(host)) {}

SongFlight::~SongFlight() {
  drop();
  {
    const std::lock_guard lock(mutex_);
    stop_ = true;
  }
  wake_.notify_one();
  if (worker_.joinable()) worker_.join();
}

SongFlight::Stamp SongFlight::stampOf(const std::string& dir) {
  const std::filesystem::path file = pathFromUtf8(dir) / doc::kProjectFileName;
  std::error_code ec;
  const uintmax_t size = std::filesystem::file_size(file, ec);
  if (ec) return {};
  const auto time = std::filesystem::last_write_time(file, ec);
  return {size, ec ? 0 : time.time_since_epoch().count()};
}

views::ProjectTabs::FlightState SongFlight::state() const {
  if (!now_) return {};
  views::ProjectTabs::FlightState s{true, now_->reading == nullptr, 1.0f};
  if (now_->reading != nullptr) {
    const uint64_t of = now_->reading->of;
    s.read = of == 0 ? 0.0f : static_cast<float>(static_cast<double>(now_->reading->read) / static_cast<double>(of));
  }
  return s;
}

void SongFlight::start(Flight f) {
  drop();
  now_.emplace().flight = std::move(f);
  ++serial_;
  host_.endTake();
  if (!now_->flight.liveSet && !host_.isOpen(now_->flight.path)) read();
  if (const std::function<void()> begin = now_->flight.begin) begin();  // (a copy: it may cancel)
}

void SongFlight::land() {
  if (!now_) return;
  now_->landed = true;
  finish();
}

void SongFlight::cancel() { drop(); }

void SongFlight::end() {
  if (!now_) return;
  const Flight f = std::move(now_->flight);
  drop();
  if (f.stopped) f.stopped({});
}

void SongFlight::drop() {
  if (now_ && now_->reading != nullptr) now_->reading->stop = true;
  now_.reset();
}

void SongFlight::finish() {
  if (!now_->landed || now_->reading != nullptr) return;
  const Flight& f = now_->flight;
  if (!f.liveSet) {
    const bool open = host_.isOpen(f.path);
    if (open) now_->read.reset();
    // Not read because it was open in a tab, which was closed since; or saved by somebody since it was read. (Once: what was read is whole.)
    if (!open && (!now_->read || (!now_->again && stampOf(f.path) != now_->stamp))) {
      now_->again = now_->read.has_value();
      now_->read.reset();
      return read();
    }
  }
  Now n = std::move(*now_);  // (over: what opens it ends any flight there is)
  now_.reset();
  if (n.flight.arriving && !n.flight.arriving()) return;
  if (const std::string why = host_.open(n.flight, n.read ? &*n.read : nullptr); !why.empty() && n.flight.stopped) n.flight.stopped(why);
}

void SongFlight::read() {
  now_->reading = std::make_shared<doc::LoadProgress>();
  Job j{now_->flight.path, now_->reading, [this, serial = serial_](Result<ReadProject> r, Stamp stamp) {
          if (!now_ || serial_ != serial) return;
          now_->reading.reset();
          if (!r) {
            const Flight f = std::move(now_->flight);
            drop();
            if (f.stopped) f.stopped(views::openFailureText(f.path, r.error()));
            return;
          }
          now_->read = std::move(*r);
          now_->stamp = stamp;
          finish();
        }};
  {
    const std::lock_guard lock(mutex_);
    job_ = std::move(j);
  }
  if (!worker_.joinable()) worker_ = std::thread([this] { work(); });
  wake_.notify_one();
}

void SongFlight::work() {
  std::unique_lock lock(mutex_);
  for (;;) {
    wake_.wait(lock, [this] { return stop_ || job_; });
    if (stop_) return;
    const Job j = std::move(*std::exchange(job_, std::nullopt));
    lock.unlock();
    if (!j.progress->stop) {
      const Stamp stamp = stampOf(j.dir);  // (before: what is written while it is read counts as changed)
      ReadProject p;
      Result<doc::LoadedProject> r = doc::loadProject(j.dir, {.fileName = {}, .repairs = &p.repairs}, *j.progress);
      auto out = std::make_shared<Result<ReadProject>>(Error{});
      if (r) {
        p.project = std::move(*r);
        if (host_.devices != nullptr && !j.progress->stop) {
          const doc::Project& of = *p.project.project;
          p.devices = host_.devices;
          p.plan = std::make_shared<const doc::CablePlan>(of, *p.devices);
          if (!j.progress->stop)
            if (Result<doc::LoweredProject> low = doc::lower(of, doc::viewLowerOptions(p.devices.get()), nullptr, p.plan.get()); low)
              p.lowered = std::make_shared<const doc::LoweredProject>(std::move(low).value());
        }
        *out = std::move(p);
      } else {
        *out = std::move(r).error();
      }
      if (!j.progress->stop)
        host_.post([alive = std::weak_ptr<bool>(alive_), done = j.done, out, stamp] {
          if (!alive.expired()) done(std::move(*out), stamp);
        });
    }
    lock.lock();
  }
}

}  // namespace pq::app
