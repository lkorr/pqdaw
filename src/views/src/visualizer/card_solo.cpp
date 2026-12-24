#include "card_solo.h"

#include <algorithm>
#include <utility>

#include "pq/document/model.h"

namespace pq::views::visualizer {

namespace {

using Tracks = CardSolo::Tracks;

bool has(const Tracks& in, doc::TrackId t) noexcept { return std::find(in.begin(), in.end(), t) != in.end(); }

}  // namespace

CardSolo::CardSolo(ViewContext& ctx) : ctx_(ctx) { (void)heard(); }

bool CardSolo::soloed(doc::TrackId t) const noexcept { return has(now_, t); }
bool CardSolo::made(doc::TrackId t) const noexcept { return has(now_, t) && !has(before_, t); }

bool CardSolo::heard() {
  Tracks now, before;
  doc_ = ctx_.doc();
  doc::forEachTrack(*doc_, [&](const doc::Track& t, const doc::Track*) {
    if (ctx_.soloHeard(t)) now.push_back(t.id);
    if (t.mixer.solo) before.push_back(t.id);
  });
  if (now == now_ && before == before_) return false;
  now_ = std::move(now), before_ = std::move(before);
  return true;
}

void CardSolo::press(doc::TrackId track, bool additive) {
  Tracks to = soloed(track) || additive ? now_ : Tracks{};
  if (std::erase(to, track) == 0) to.push_back(track);
  // (The last one of the card's, or by hand to what it was.)
  const bool last = made(track) && std::none_of(to.begin(), to.end(), [&](doc::TrackId t) { return made(t); });
  if (last || std::is_permutation(to.begin(), to.end(), before_.begin(), before_.end())) return end();
  ctx_.listen(std::move(to));
}

}  // namespace pq::views::visualizer
