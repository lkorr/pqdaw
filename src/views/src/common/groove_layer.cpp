// GL.4: the groove editors' shared layer rules (groove_layer.h).

#include "groove_layer.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "pq/views/view_context.h"
#include "pq/document/edit_core.h"

namespace pq::views::groove {

Ticks periodTicks(Period p, TimeSignature sig) noexcept {
  const Ticks beat = ticksPerBeat(sig);
  const Ticks bar = beat * std::max<int32_t>(1, sig.numerator);
  switch (p) {
    case Period::Beat: return beat;
    case Period::Bar: return bar;
    case Period::TwoBars: return 2 * bar;
    case Period::FourBars: return 4 * bar;
  }
  return beat;
}

std::optional<Period> periodChoice(doc::GrooveLayer l, Ticks period, TimeSignature sig) noexcept {
  if (l == doc::GrooveLayer::Beat) return Period::Beat;  // (the beat layer's span is always a beat)
  for (const Period c : {Period::Bar, Period::TwoBars, Period::FourBars})
    if (periodTicks(c, sig) == period) return c;
  return std::nullopt;
}

int64_t gridDivisions(Ticks period, Ticks cell) noexcept {
  if (cell <= 0) return 4;
  return std::clamp<int64_t>(static_cast<int64_t>(std::llround(static_cast<double>(period) / static_cast<double>(cell))), 2,
                             doc::kMaxGrooveDivisions);
}

Ticks gridCell(const Grid& g, Ticks at) noexcept { return g.enabled() ? g.lineAfter(at) - g.lineAtOrBefore(at) : 0; }

Grid referenceGrid(const GridSpec& spec, const TimeSigMap& sigs) noexcept {
  return Grid(spec, sigs, kRefBeatPx / static_cast<double>(kPpq));
}

doc::Groove layerDefault(doc::GrooveLayer l, TimeSignature sig, Ticks cell, const doc::GrooveLayers* section) {
  if (l == doc::GrooveLayer::Bar) return doc::grooveDivide(periodTicks(Period::Bar, sig), std::max<int32_t>(2, sig.numerator));
  const Ticks beat = periodTicks(Period::Beat, sig);
  const Ticks period = section != nullptr ? doc::grooveBeatPeriod(*section, beat) : beat;
  return doc::grooveDivide(period, gridDivisions(period, cell));
}

bool storeEdit(ViewContext& ctx, const doc::ops::EditResult& e, std::string_view what) {
  if (!e) {
    ctx.setStatus(std::string(what) + ": " + e.error().message);
    return false;
  }
  if (e->empty()) return false;
  if (Status s = ctx.store().dispatch(e->command); !s) {
    ctx.setStatus(std::string(what) + ": " + s.error().message);
    return false;
  }
  return true;
}

bool LayerGesture::dispatch(ViewContext& ctx, const doc::ops::EditResult& e) {
  if (!e) {
    ctx.setStatus("Groove: " + e.error().message);
    return false;
  }
  doc::DocumentStore& st = ctx.store();
  if (!open) {
    if (e->empty()) return false;
    if (st.inGesture() || !st.beginGesture(label)) return false;  // another gesture holds the store: the end stores it
    base_doc = st.current();
    open = true;  // (before the dispatch: its notification's refresh sees the gesture)
  }
  if (Status s = st.dispatchReplacing(e->command); !s) {
    ctx.setStatus("Groove: " + s.error().message);
    return false;
  }
  return true;
}

void LayerGesture::finish(ViewContext& ctx, bool commit) {
  if (!open) return;
  open = false;
  doc::DocumentStore& st = ctx.store();
  if (st.inGesture()) (void)(commit ? st.commitGesture() : st.cancelGesture());  // ONE undo step (or none)
}

}  // namespace pq::views::groove
