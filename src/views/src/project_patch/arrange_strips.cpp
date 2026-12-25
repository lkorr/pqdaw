// IS.1: Strips, the circuit's first layout (LayoutOptions::layout none): the bands under each other in lane order, a group's
// members in it, each band's chain from its left edge to its mixer and its lane under that; the buses run round the bands.
// All that only this layout knows is in this file and in ground_strips.cpp: the two go together when it goes.

#include "builder.h"

namespace pq::views::project_patch {

namespace {

struct StripsBuilder final : Builder {
  using Builder::Builder;

  void arrange() override {
    layout();
    taps();   // TL.1: where the lanes' cables leave them
    markFolded();  // TL.1
  }

  // TX.mixer-look: after the nudges, a band's mixer stays its rightmost block — where the user placed it (PatchNudge::
  // mixerPlaced: from the band's top-left corner, so it travels with the band and nothing else moves it), else pushed
  // right of any block placed past it (and TL.7: alignMixers() then takes it to the lanes' right end). The master's Out
  // follows its mixer (level with the mixer's output).
  void placeMixer(Band& b) {
    if (b.mixer == kNone) return;
    Node& mx = out.nodes[b.mixer];
    const float x0 = mx.x, y0 = mx.y;
    const doc::PatchNudge* placed = nullptr;
    if (opt.nudges != nullptr)
      if (const auto it = opt.nudges->find(b.track.value); it != opt.nudges->end() && it->second.mixerPlaced && !column()) placed = &it->second;
    b.mixerX0 = x0, b.mixerFollows = placed == nullptr;  // TX.drag-grow
    if (placed != nullptr) {
      mx.x = b.mixerPlacedX = b.x0 + placed->mixerX;
      mx.y = b.y + std::max(m::kTitle, placed->mixerY);  // never over the band's title strip (a wall, as for blocks)
      // BR22.B: … with the room for a module left of it: right of what has grown or been placed up to it at its height.
      for (const uint32_t d : b.devices) {
        const Node& n = out.nodes[d];
        if (n.capsule == kNone && mixerGivesWay(mx.x, mx.y, mx.h, n.x, n.y, n.h)) mx.x = std::max(mx.x, n.x + n.w + m::kMixerRoom);
      }
    } else {
      float right = -1e30f;
      auto reach = [&](uint32_t n) {
        if (n != kNone && out.nodes[n].capsule == kNone) right = std::max(right, out.nodes[n].x + out.nodes[n].w);
      };
      if (b.source != kNone && out.nodes[b.source].kind != NodeKind::Lane) reach(b.source);
      for (const uint32_t d : b.devices) reach(d);
      mx.x = std::max(mx.x, right + m::kMixerRoom);
    }
    if (column()) mx.y = std::max(mx.y, b.y + m::kTitle + m::kColumnTop);  // CI.2: under the header's name
    if (b.output != kNone) {
      Node& o = out.nodes[b.output];
      o.x += mx.x - x0;
      o.y += mx.y - y0;
    }
  }

  // BR22.B (ticket 2026-12-21_23-32-36 "instrument group shouldnt be able to extend out of bounds to the left"): a band's
  // left edge is a wall. Whatever puts a top-level block past it (an opened group grown to the left by a block inside it,
  // a resize, a paste, a new group's frame), the band's blocks move right together by what is missing: their places to
  // each other stay. The view stores the shift with the next move or document change (ModelCache::Placed::wall).
  void holdWall() {
    if (!lanes()) return;
    std::vector<float> by;  // per band
    for (uint32_t bi = 0; bi < out.bands.size(); ++bi) {
      const Band& b = out.bands[bi];
      if (b.folded) continue;
      float left = 1e30f;
      for (const uint32_t d : b.devices)
        if (out.nodes[d].capsule == kNone) left = std::min(left, out.nodes[d].x);
      const float off = std::ceil(bandWall(b) - left - 0.01f);
      if (left > 1e29f || off <= 0.0f) continue;
      by.resize(out.bands.size(), 0.0f);
      by[bi] = off;
      if (opt.layoutCache != nullptr)
        for (const uint32_t d : b.devices)
          if (out.nodes[d].capsule == kNone) opt.layoutCache->placed.push_back({out.nodes[d].device.value, 0, off, 0.0f, false, 0.0f, 0.0f, true});
    }
    if (by.empty()) return;
    for (Node& n : out.nodes)
      if (n.band < by.size() && by[n.band] > 0.0f && (n.kind == NodeKind::Device || n.kind == NodeKind::Terminal)) {
        n.x += by[n.band];
        n.frameX0 += by[n.band], n.frameX1 += by[n.band];
      }
  }

  // Places a main-tree track (and its members) from the left; returns the right end of its chain.
  float placeMain(uint32_t bi) {
    Band& b = out.bands[bi];
    b.x0 = m::kLeft + m::kIndent * static_cast<float>(b.depth);
    // BR.patch-io: a recording input's socket at the band's left edge, its cable into the first block: room for both.
    float start = bandWall(b);
    const float wall = start;
    if (b.kind == doc::TrackKind::Group && b.lastMember != kNone) {
      float membersEnd = start;
      for (uint32_t c = bi + 1; c <= b.lastMember; ++c)
        if (out.bands[c].parent == static_cast<int32_t>(bi)) membersEnd = std::max(membersEnd, placeMain(c));
      start = std::max(start, membersEnd + m::kBusGap);
    } else if (b.kind == doc::TrackKind::Group) {
      start += m::kBusGap - 8.0f;
    }
    // Ticket 2026-12-23_18-52-39 ("the sum node for groups happens way too late … it should be occurring in the very
    // beginning"): a group's Σ as a return's (BR17.H): just right of its input socket, where its members' buses end. The
    // band still reaches as far right as when its chain started past its members.
    const float past = lanes() && b.kind == doc::TrackKind::Group && b.input != kNone ? start - wall : 0.0f;
    const float end = placeChain(bi, start - past) + past;
    out.bands[bi].x1 = end + 12.0f;
    return end;
  }

  void layout() {
    // x
    float mainEnd = m::kLeft;
    for (uint32_t i = 0; i < out.bands.size(); ++i)
      if (out.bands[i].depth == 0 && (out.bands[i].kind == doc::TrackKind::Midi || out.bands[i].kind == doc::TrackKind::Audio ||
                                      out.bands[i].kind == doc::TrackKind::Group))
        mainEnd = std::max(mainEnd, placeMain(i));
    // BR17.H (ticket 2026-12-17_18-36-53): with lanes, a return's / the master's Σ sits at the band's start, just right of
    // its input socket (where its buses end: inputEdges), as an audio track's first block does — the whole cable after it
    // takes inserts. The band still reaches as far right as when its chain started past what feeds it (`fed`): the lanes'
    // common width (placeLanes) and the mixers' place at its end (alignMixers) stay as they were. Without lanes (no
    // socket) the buses run into the Σ itself: it stays right of what feeds it.
    const float busRoom = 8.0f * static_cast<float>(p.returns.size());
    auto placeSumming = [&](uint32_t bi, float fed) {
      Band& b = out.bands[bi];
      b.x0 = m::kLeft;
      const float start = lanes() && b.input != kNone ? std::min(fed, bandWall(b)) : fed;
      const float end = placeChain(bi, start);
      b.x1 = end + (fed - start) + 12.0f;
      return end + (fed - start);
    };
    float retEnd = mainEnd;
    for (uint32_t i = 0; i < out.bands.size(); ++i)
      if (out.bands[i].kind == doc::TrackKind::Return) retEnd = std::max(retEnd, placeSumming(i, mainEnd + m::kBusGap + busRoom));
    if (out.master != kNone) placeSumming(out.master, retEnd + m::kBusGap + 8.0f);
    // y: lane order; every node's main pin on the band's spine (TX.resize: low enough for the lowest main pin of a
    // scaled block, whose top then meets the title strip).
    float y = 0.0f;
    for (Band& b : out.bands) {
      b.y = y;
      float pinTop = m::kPinTop;
      for (const uint32_t d : b.devices)
        if (!out.nodes[d].offPath) pinTop = std::max(pinTop, spineOf(out.nodes[d]));
      if (b.mixer != kNone) pinTop = std::max(pinTop, spineOf(out.nodes[b.mixer]));  // TL.7: the mixer on the spine too
      const float spine = y + m::kTitle + pinTop;
      float bottom = y + m::kTitle + m::kSumH;
      auto place = [&](uint32_t n) {
        Node& nd = out.nodes[n];
        nd.y = spine - spineOf(nd);
        bottom = std::max(bottom, nd.y + nd.h);
      };
      if (b.source != kNone && out.nodes[b.source].kind != NodeKind::Lane) place(b.source);  // TL.1: a Σ (the lane: below)
      if (b.input != kNone) {  // BR.patch-io: its input socket on its left edge, on the spine
        Node& in = out.nodes[b.input];
        in.x = b.x0 + m::kInputInset;
        in.y = spine;
      }
      // BR.tuning-block: its tuning block, level with the spine; BR.tuning-outside: hitched outside the band, its right
      // edge in the gutter left of the bands (opened, it grows leftward), the band growing down to hold it.
      if (b.tuning != kNone) {
        out.nodes[b.tuning].x = m::kLeft - m::kTuningGap - out.nodes[b.tuning].w;
        place(b.tuning);
      }
      // GL.2: its groove block left of the tuning block (or where the tuning block's right edge would be), level with it.
      if (b.groove != kNone) {
        const float right = b.tuning != kNone ? out.nodes[b.tuning].x - m::kGrooveGap : m::kLeft - m::kTuningGap;
        out.nodes[b.groove].x = right - out.nodes[b.groove].w;
        place(b.groove);
      }
      for (const uint32_t d : b.devices)
        if (!out.nodes[d].offPath && stackUnder.count(d) == 0) place(d);
      // GU.9: a rack's other chains, each under the one before it (the band grows to hold them).
      for (const uint32_t d : stackOrder) {
        if (out.nodes[d].band != out.nodes[stackUnder.at(d)].band || &out.bands[out.nodes[d].band] != &b) continue;
        const Node& above = out.nodes[stackUnder.at(d)];
        out.nodes[d].y = roundUp4(above.y + above.h + m::kFreeRowGap);
        bottom = std::max(bottom, out.nodes[d].y + out.nodes[d].h);
      }
      // TL.7: the mixer level with the band's main path (its input on the spine: the main cable runs straight into
      // it), the master's Out level with its output.
      if (b.mixer != kNone) {
        Node& mx = out.nodes[b.mixer];
        mx.y = spine - spineOf(mx);
        bottom = std::max(bottom, mx.y + mx.h);
        if (b.output != kNone) {
          Node& o = out.nodes[b.output];
          o.y = mx.y + spineOf(mx) - spineOf(o);
          bottom = std::max(bottom, o.y + o.h);
        }
      }
      // TX.all-free: the row of the blocks off the main path, under it (the band grows to hold it).
      const float row = roundUp4(bottom + m::kFreeRowGap);
      for (const uint32_t d : b.devices)
        if (out.nodes[d].offPath) {
          out.nodes[d].y = row;
          bottom = std::max(bottom, row + out.nodes[d].h);
        }
      // TL.1: the lane under the circuit (a folded band: its title strip and its lane only).
      // CI.1: … folded: its lane alone (its header is right of it).
      float circuitH = b.folded ? (b.laneH > 0.0f ? 0.0f : m::kFoldedBare) : roundUp4(bottom + m::kBandPad - y);
      if (!b.folded && opt.bandHeights != nullptr)  // BR.Z: held across a document change
        if (const auto it = opt.bandHeights->find(b.track.value); it != opt.bandHeights->end()) circuitH = it->second;
      b.h = circuitH + laneBlock(b);
      // bug-spawn-resize: the blocks at their stored scales now, each in place — a block on the spine keeps its main pin
      // there (never over the title strip), any other its top-left; the mixer like a spine block, the master's Out on its
      // output. Every place and the band above were laid out at their own sizes: a resize moves nothing else (the band
      // grows below only where a block now reaches past it; the push separates what it comes to overlap).
      auto applyAt = [&](uint32_t n, bool spineHeld) {
        Node& nd = out.nodes[n];
        if (nd.pendingScale == 1.0f) return;
        const float s0 = spineOf(nd);
        applyScale(nd);
        if (spineHeld) nd.y = std::max(b.y + m::kTitle, nd.y + s0 - spineOf(nd));
      };
      for (const uint32_t d : b.devices) applyAt(d, !out.nodes[d].offPath && stackUnder.count(d) == 0);
      if (b.mixer != kNone && out.nodes[b.mixer].pendingScale != 1.0f) {
        const float right0 = out.nodes[b.mixer].x + out.nodes[b.mixer].w;
        applyAt(b.mixer, true);
        if (b.output != kNone) {
          const Node& mx = out.nodes[b.mixer];
          Node& o = out.nodes[b.output];
          o.x += mx.x + mx.w - right0;
          o.y = mx.y + spineOf(mx) - spineOf(o);
        }
      }
      const size_t next = static_cast<size_t>(&b - out.bands.data()) + 1;
      const bool tight = b.folded && next < out.bands.size() && out.bands[next].folded && out.bands[next].depth == b.depth &&
                         b.kind != doc::TrackKind::Group && out.bands[next].kind != doc::TrackKind::Group;
      y += b.h + (tight ? m::kFoldedGap : m::kBandGap);
    }
    for (Node& n : out.nodes) applyScale(n);  // (any other node noted: in place)
    placeContents();
    // Nudges (view state): a band moves with its nodes, a device block alone.
    if (opt.nudges != nullptr && !opt.nudges->empty()) {
      for (Band& b : out.bands) {
        const auto it = opt.nudges->find(b.track.value);
        if (it == opt.nudges->end()) continue;
        const float dx = it->second.dx, dy = it->second.dy;
        b.y += dy;
        b.x0 += dx;
        b.x1 += dx;
        auto move = [&](uint32_t n) {
          if (n == kNone) return;
          out.nodes[n].x += dx;
          out.nodes[n].y += dy;
          moveKids(n, dx, dy);  // TX.groups
        };
        move(b.source);
        move(b.input);
        move(b.tuning);  // BR.tuning-block
        move(b.groove);  // AQ.21: it stayed behind
        for (const uint32_t d : b.devices) move(d);
        move(b.mixer);
        move(b.output);
      }
      for (uint32_t i = 0; i < out.nodes.size(); ++i) {
        Node& n = out.nodes[i];
        // BR.H: a block inside an opened group is at its place there (groupNode); a nudge is a top-level block's.
        if (n.kind != NodeKind::Device || n.capsule != kNone) continue;
        if (const auto it = opt.nudges->find(n.device.value); it != opt.nudges->end()) {
          if (it->second.placeIn != 0) {  // a place in a group it is no longer in (moved out, an undo): none
            if (it->second.dx != 0.0f || it->second.dy != 0.0f) reportPlace(n.device, {}, {0.0f, 0.0f});
            continue;
          }
          n.x += it->second.dx;
          n.y += it->second.dy;
          moveKids(i, it->second.dx, it->second.dy);  // TX.groups: its contents with it
        }
      }
    }
    fitCapsules();
    holdWall();
    // TX.node-menu (SPEC §15 2026-11-02: "the band grows to fit blocks placed at its edge"): a band grows down to hold
    // its blocks wherever their nudges put them (a block placed at or past its bottom edge, an opened capsule grown by
    // its members); the bands below it move down by as much, with their blocks.
    for (Band& b : out.bands) placeMixer(b);  // TX.mixer-look
    for (uint32_t i = 0; i < out.bands.size(); ++i) {
      Band& b = out.bands[i];
      b.baseH = b.h;  // TX.drag-grow (only its own growth below changes h)
      if (b.folded) continue;  // TL.1: its blocks are hidden
      const float oldBottom = b.y + b.h;
      const float circuitBottom = oldBottom - laneBlock(b);  // TL.1: the lane stays under the circuit
      float bottom = circuitBottom - m::kBandPad;
      for (const uint32_t d : b.devices) bottom = std::max(bottom, out.nodes[d].y + out.nodes[d].h);
      for (const uint32_t n : {b.mixer, b.output})  // TX.mixer-look: a mixer placed low grows its band too
        if (n != kNone) bottom = std::max(bottom, out.nodes[n].y + out.nodes[n].h);
      const float grow = roundUp4(bottom + m::kBandPad - circuitBottom);
      if (grow <= 0.0f) continue;
      b.h += grow;
      for (uint32_t j = 0; j < out.bands.size(); ++j)
        if (j != i && out.bands[j].y >= oldBottom) out.bands[j].y += grow;
      for (Node& n : out.nodes)
        if (n.band != i && n.band < out.bands.size() && out.bands[n.band].y >= oldBottom + grow) {
          n.y += grow;
          n.frameY0 += grow, n.frameY1 += grow;  // (a capsule's frame before it grew: with it)
        }
    }
    // Bands reach their nodes (a nudged block stays inside its band's strip horizontally). BR22.B: where no mixer ends
    // the lane (the header column), the room for a module is the lane's.
    const float room = column() ? m::kMixerRoom : 12.0f;
    for (Band& b : out.bands) {
      b.baseX1 = b.x1;  // TX.drag-grow
      if (b.folded) continue;  // TL.1: its blocks are hidden
      auto reach = [&](uint32_t n) {
        if (n == kNone || out.nodes[n].kind == NodeKind::Lane) return;
        b.x1 = std::max(b.x1, out.nodes[n].x + out.nodes[n].w + room);
      };
      reach(b.source);
      for (const uint32_t d : b.devices) reach(d);
      if (column()) continue;  // CI.2: those two are right of the lanes
      reach(b.mixer);
      reach(b.output);
    }
    placeLanes();
    alignMixers();  // TL.7
    placeAreas();   // MX.11: the circuit areas' insides where their groups are now
    placeStrips();  // BR22.B: the groups' strips
    // Group containers: the group's band and its members' (inner groups first: they nest).
    for (uint32_t i = static_cast<uint32_t>(out.bands.size()); i-- > 0;) {
      Band& b = out.bands[i];
      if (b.kind != doc::TrackKind::Group) continue;
      b.cx0 = b.x0 - 4.0f;
      b.cy0 = b.y - 4.0f;
      b.cx1 = b.x1 + 4.0f;
      b.cy1 = b.y + b.h + 4.0f;
      if (b.lastMember != kNone)
        for (uint32_t c = i + 1; c <= b.lastMember; ++c) {
          const Band& mb = out.bands[c];
          const float x0 = mb.kind == doc::TrackKind::Group ? mb.cx0 : mb.x0;
          const float x1 = mb.kind == doc::TrackKind::Group ? mb.cx1 : mb.x1;
          const float y1 = mb.kind == doc::TrackKind::Group ? mb.cy1 : mb.y + mb.h;
          b.cx0 = std::min(b.cx0, x0 - 4.0f);
          b.cx1 = std::max(b.cx1, x1 + 4.0f);
          b.cy1 = std::max(b.cy1, y1 + 4.0f);
        }
    }
    findBounds();
  }

  // TL.1: the lanes — every band's over one x range (from right of the deepest band's indent to the right end of the
  // widest band; every band reaches it), at the bottom of its band; a lane node's rect is its lane.
  void placeLanes() {
    if (!lanes() || out.bands.empty()) return;
    float left = m::kLeft, right = 0.0f;  // right of every band's indent (and nudge): every lane inside its band
    for (const Band& b : out.bands) {
      left = std::max(left, b.x0);
      right = std::max(right, b.x1);
    }
    const float x0 = left + m::kLaneInset;
    const float x1 = std::max(right - m::kLaneInset, x0 + (column() ? m::kColumnLaneW : 160.0f));
    out.mixerColumn = column();
    float headW = column() ? m::kColumnHeadW : m::kFoldedHeadW;
    if (column())  // CI.2: as wide as the widest band's mixer (and Out)
      for (const Band& b : out.bands) {
        if (b.folded || b.mixer == kNone) continue;
        headW = std::max(headW, 2.0f * m::kColumnPad + out.nodes[b.mixer].w + (b.output != kNone ? m::kNodeGap + out.nodes[b.output].w : 0.0f));
      }
    out.laneX0 = x0;
    out.laneX1 = x1;
    for (Band& b : out.bands) {
      b.x1 = std::max(b.x1, x1 + m::kLaneInset);
      b.baseX1 = std::max(b.baseX1, x1 + m::kLaneInset);
      b.laneY = b.y + b.h - (b.folded ? 0.0f : m::kLaneGapBelow) - b.subH - b.laneH;  // TL.2: its sub-lanes under it
      if (b.folded || column()) {  // CI.1, CI.2
        b.headX0 = x1 + m::kFoldedHeadGap;
        b.headX1 = b.headX0 + headW;
        b.x1 = b.baseX1 = b.headX1;
      }
      if (b.source != kNone && out.nodes[b.source].kind == NodeKind::Lane) {
        Node& n = out.nodes[b.source];
        n.x = x0, n.y = b.laneY, n.w = x1 - x0, n.h = b.laneH;
      }
      if (b.audioIn != kNone) {  // RT.3: over the lane's top-left
        Node& n = out.nodes[b.audioIn];
        const LaneRect c = audioInChip(out, b, n.inputs[0].label);
        n.x = c.x0, n.y = c.y0, n.w = c.x1 - c.x0, n.h = c.y1 - c.y0;
      }
    }
  }

  // TL.7 (user 2026-11-09: "the mixer module to by default always be at the rightmost part of the audio effect lane"):
  // a mixer the user has not placed ends at the right end of the lanes' common width (with the master's Out after it),
  // so every band's main path runs from its lane's left end across to its mixer. Never left of where placeMixer put it
  // (a block placed past it widened the lanes: it is at their end already). Its drag-grow rest x (Band::mixerX0) is
  // this place, so a block dragged past it pushes it as the layout would.
  void alignMixers() {
    if (!lanes()) return;
    for (Band& b : out.bands) {
      if (b.mixer == kNone || !b.mixerFollows) continue;
      Node& mx = out.nodes[b.mixer];
      if (column()) {  // CI.2: in the header column, whatever a drag puts beside it (mixerFollows off: the growth leaves it)
        const float to = b.headX0 + m::kColumnPad;
        if (b.output != kNone) out.nodes[b.output].x += to - mx.x;
        mx.x = b.mixerX0 = to;
        b.mixerFollows = false;
        continue;
      }
      const float right = b.output != kNone ? out.nodes[b.output].x + out.nodes[b.output].w : mx.x + mx.w;
      // The band's right edge stays the lanes' (placeLanes: laneX1 + kLaneInset; reach: a block's right + 12).
      const float dx = std::max(0.0f, out.laneX1 + m::kLaneInset - 12.0f - right);
      b.mixerX0 = mx.x + dx;
      if (dx == 0.0f) continue;
      mx.x += dx;
      if (b.output != kNone) out.nodes[b.output].x += dx;
    }
  }

  // TL.1: where each cable from a lane leaves its top edge (world x): its wire's tap (band-local), else (TL.7, user
  // 2026-11-09: "the cable that comes out of the audio lane, to connect to the leftmost part, which then stretches
  // across") at the lane's LEFT end — an audio lane's kTapLeft in, a MIDI lane's just right of its port chips (a press
  // on a chip still starts a new cable of that output, not a slide); several unpinned cables side by side kTapSpread
  // apart in output order (notes, then Hz, gate, vel: the per-note outputs' cables never share a spot); within the lane.
  void taps() {
    constexpr float kTapSpread = 12.0f, kTapLeft = 12.0f;
    std::vector<uint32_t> order;  // the unpinned cables from lanes, by (lane, output, edge)
    for (uint32_t i = 0; i < out.edges.size(); ++i) {
      Edge& e = out.edges[i];
      const Node& a = out.nodes[e.from];
      if (a.kind != NodeKind::Lane || a.band >= out.bands.size()) continue;
      // BR.input-port: a link drawn into the band's input socket leaves from the lane's left end (route()).
      if (e.drawnTo != kNone) {
        e.tapX = a.x;
        continue;
      }
      if (!e.tapPinned) {
        order.push_back(i);
        continue;
      }
      const float x = out.bands[a.band].x0 + e.tapX;
      e.tapX = std::clamp(x, out.laneX0 + 4.0f, std::max(out.laneX0 + 4.0f, out.laneX1 - 4.0f));
    }
    std::stable_sort(order.begin(), order.end(), [&](uint32_t x, uint32_t y) {
      const Edge &ex = out.edges[x], &ey = out.edges[y];
      return ex.from != ey.from ? ex.from < ey.from : ex.fromPort < ey.fromPort;
    });
    uint32_t lane = kNone, k = 0;
    float x0 = 0.0f;
    for (const uint32_t i : order) {
      Edge& e = out.edges[i];
      if (e.from != lane) {
        lane = e.from, k = 0;
        x0 = out.laneX0 + kTapLeft;
        const Band& b = out.bands[out.nodes[lane].band];
        for (size_t port = 0; port < std::size(kLanePortLabels); ++port)
          if (const LaneRect c = lanePortChip(out, b, port); c.x1 > c.x0) x0 = std::max(x0, c.x1 + kTapLeft);
        // RT.3: a cable up from an audio lane's top edge starts right of its Audio In chip (one drawn into the band's
        // input socket leaves the lane's left end: route()).
        if (b.audioIn != kNone) x0 = std::max(x0, out.nodes[b.audioIn].x + out.nodes[b.audioIn].w + kTapLeft);
      }
      const float x = x0 + kTapSpread * static_cast<float>(k++);
      e.tapX = std::clamp(x, out.laneX0 + 4.0f, std::max(out.laneX0 + 4.0f, out.laneX1 - 4.0f));
    }
  }

  // TL.1: a folded band's blocks (and what is inside them) are hidden (before the ports settle: a hidden block's sit still).
  void markFolded() {
    if (!lanes()) return;
    for (Node& n : out.nodes)
      if (n.kind != NodeKind::Lane && n.band < out.bands.size() && out.bands[n.band].folded) n.folded = true;
  }

  // … such a cable is drawn when its other end shows (a sidechain, notes or a modulation out of a folded track); the ones
  // with both ends hidden, and the buses of a folded band, are not.
  bool drawnFolded(const Edge& e) const {
    const Node &a = out.nodes[e.from], &b = out.nodes[e.to];
    return a.folded != b.folded && a.band != b.band && isCable(e.kind, a.kind) && e.drawnTo == kNone;
  }
  void fold() override {
    if (!lanes()) return;
    for (Edge& e : out.edges)
      if ((out.nodes[e.from].folded || out.nodes[e.to].folded) && !drawnFolded(e)) e.points.clear();
  }

  void route() override {
    // Each summing input's bus: its x, left of the Σ (returns' buses staggered so they do not overlap).
    std::unordered_map<uint32_t, float> busX;
    for (uint32_t i = 0; i < out.bands.size(); ++i) {
      const Band& b = out.bands[i];
      if (b.kind == doc::TrackKind::Midi || b.kind == doc::TrackKind::Audio) continue;  // no summing input
      float x = out.nodes[b.source].x - 16.0f;
      if (b.kind == doc::TrackKind::Return) {
        const auto ri = returnIndex.find(b.track.value);
        x -= 8.0f * static_cast<float>(ri == returnIndex.end() ? 0 : ri->second);
      }
      busX[b.source] = x;
    }
    // BR.patch-io (user 2026-11-13: "the current cable that goes into the master should instead go into the very left of
    // the master before turning into a normal fluid looking cable"): a bus into a band's input socket — down a trunk right
    // of every source, along the gap above that band, down its left side, into the socket on its left edge. The feeds
    // of one destination share all of it (one net: junctions where they join).
    // BR.wires (the user: wires "bunched up" there): each destination its own trunk, kBusColumn apart, the lower bands'
    // further out (a run turning left at its band's gap crosses no trunk that goes on down); none shared, none wrapped.
    float trunk0 = -1e30f;
    std::vector<uint32_t> trunks;  // destination sockets, by their band's y
    for (const Edge& e : out.edges)
      if (e.drawnTo != kNone && (e.kind == EdgeKind::Route || e.kind == EdgeKind::Send)) {
        trunk0 = std::max(trunk0, outPin(out.nodes[e.from], e.fromPort).x);
        trunks.push_back(e.drawnTo);
      }
    trunk0 += 12.0f;
    auto bandY = [&](uint32_t node) { return out.bands[out.nodes[node].band].y; };
    std::sort(trunks.begin(), trunks.end(), [&](uint32_t x, uint32_t y) { return bandY(x) < bandY(y) || (bandY(x) == bandY(y) && x < y); });
    trunks.erase(std::unique(trunks.begin(), trunks.end()), trunks.end());
    auto columnOf = [](const std::vector<uint32_t>& order, uint32_t v) {
      return static_cast<float>(std::find(order.begin(), order.end(), v) - order.begin());
    };
    // The summing buses left of their source (below) detour the same way: a column per target, the lower ones out.
    std::vector<uint32_t> detours;
    for (const Edge& e : out.edges) {
      if (e.drawnTo != kNone || isCable(e.kind, out.nodes[e.from].kind)) continue;
      const Node& a = out.nodes[e.from];
      const float sx = a.kind == NodeKind::Lane ? e.tapX : outPin(a, e.fromPort).x;
      const auto bi = busX.find(e.to);
      if (!((bi != busX.end() ? bi->second : inPin(out.nodes[e.to], e.toPort).x - 16.0f) > sx + 4.0f)) detours.push_back(e.to);
    }
    std::sort(detours.begin(), detours.end(), [&](uint32_t x, uint32_t y) { return bandY(x) < bandY(y) || (bandY(x) == bandY(y) && x < y); });
    detours.erase(std::unique(detours.begin(), detours.end()), detours.end());
    for (size_t k = 0; k < out.edges.size(); ++k) {
      Edge& e = out.edges[k];
      const Node& a = out.nodes[e.from];
      const Node& b = out.nodes[e.to];
      const graph::Point2 s = a.kind == NodeKind::Lane ? graph::Point2{e.tapX, a.y} : a.folded ? foldPoint(a) : outPin(a, e.fromPort),
                          t = b.folded ? foldPoint(b) : inPin(b, e.toPort);
      std::vector<graph::Point2>& pts = e.points;
      pts.clear();
      pts.reserve(8);  // SW.P3: one allocation (a bus's route is at most a handful of points)
      // BR.input-port: a lane's signal (an audio track's clips, BR22.B: a MIDI track's notes) into its band's input socket — out of the lane's left end at its clip row's
      // middle, round the band's left edge (where the buses into a summing band run), up and in to the socket.
      if (a.kind == NodeKind::Lane && e.drawnTo != kNone) {
        const graph::Point2 d = outPin(out.nodes[e.drawnTo], 0);
        const float ly = std::round(a.y + m::kLaneRulerH + (a.h - m::kLaneRulerH) * 0.5f), lx = out.bands[a.band].x0 - 6.0f;
        pts.insert(pts.end(), {{a.x, ly}, {lx, ly}, {lx, d.y}, d});
        e.cable = false;
        e.net = 1u << 30 | static_cast<uint32_t>(k);
        continue;
      }
      pts.push_back(s);
      // TX.cables: a connection between blocks hangs straight from port to port (an anchored param's: onto its
      // control); the scene gives it its rest shape and the canvas its motion.
      // TX.cable-look (the user): inside an opened group too — only the bus structure (routes, sends, a mixer's output)
      // stays an orthogonal trace.
      e.cable = isCable(e.kind, a.kind);
      if (e.cable) {
        cable(k, t);
        continue;
      }
      if (e.drawnTo != kNone) {
        const graph::Point2 d = outPin(out.nodes[e.drawnTo], 0);
        const float tx = trunk0 + m::kBusColumn * columnOf(trunks, e.drawnTo);
        const Band& tb = out.bands[b.band];
        const float gy = tb.y - m::kBandGap * 0.5f, lx = tb.x0 - 6.0f;
        pts.push_back({tx, s.y});
        pts.push_back({tx, gy});
        pts.push_back({lx, gy});
        pts.push_back({lx, d.y});
        pts.push_back(d);
        e.net = e.to;
        simplify(pts);
        for (const graph::Point2& q : pts)  // (the bounds hold the bus: its trunk, its run left of the band)
          out.x0 = std::min(out.x0, q.x), out.y0 = std::min(out.y0, q.y), out.x1 = std::max(out.x1, q.x), out.y1 = std::max(out.y1, q.y);
        continue;
      }
      // A bus (route / send) into a summing input: every wire into one input shares its vertical channel.
      const float bx = busX.count(e.to) ? busX[e.to] : t.x - 16.0f;
      if (bx > s.x + 4.0f) {
        pts.push_back({bx, s.y});
        pts.push_back({bx, t.y});
      } else {  // the bus is left of the source (a return routed into a group): out right, over the band, back
        const Band& tb = out.bands[b.band];
        const float gy = tb.y - m::kBandGap * 0.5f;
        const float cx = s.x + 12.0f + m::kBusColumn * columnOf(detours, e.to);
        pts.push_back({cx, s.y});
        pts.push_back({cx, gy});
        pts.push_back({bx, gy});
        pts.push_back({bx, t.y});
      }
      e.net = e.to;  // one net per summing input: the bus shows junctions where its feeds join
      pts.push_back(t);
      simplify(pts);
    }
  }
};

}  // namespace

std::unique_ptr<Builder> stripsBuilder(const doc::Project& project, const doc::LoweredProject& lowered, const doc::DeviceLibrary* lib,
                                       const LayoutOptions& options) {
  return std::make_unique<StripsBuilder>(project, lowered, lib, options);
}

}  // namespace pq::views::project_patch
