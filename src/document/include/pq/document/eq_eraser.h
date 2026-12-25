#pragma once

// VS.41: the eraser: what it takes away from the strokes of an EQ (edit_eq_brush.h), whatever bands they are spread over.
//
//   how much    It is painted as the brush is, with the same mask (eq_brush.h BrushMask), which counts how often it went over a place. Each pass
//               takes `strength` of what is there: all of it in one, or a share each time. Its middle takes the most; Softness says from
//               where on it takes less, half-way out at the most, as a stroke has to be gone when it is gone over with a brush of its size.
//   of what     A bell has skirts far beyond where it was painted. What the eraser does to its middle (where at least kErasedCore of its
//               dB are) they do too, so they are gone with it; and what the eraser goes over is gone, a skirt of something else as well
//               (eraseBell). So erasing at 1 kHz leaves alone what stands at 500 Hz, and what that does at 1 kHz goes.
//               A bell of which less than a third is left goes as a whole, by degrees, its untouched flank too (VS.49: no jump at the end).
//   how it is   less    Each bell's gain, moment by moment, by the part of its middle that is left. Its frequency, its Q and the points outside
//               written        stay as they are. This is exact where the eraser is as wide as the bell, or wider: most often.
//               again   Where only a part of a bell's width was gone over (its upper half, a hole in a wide one) one can hear the
//                       difference. There the strokes are found anew, as painting over strokes does it (BrushFitOptions::erase): they get
//                       narrower, move aside, or are two then. Only those that need it, with one band more at the most, only if the EQ has
//                       it, and only if what is gained is worth its points. Bells have no steep sides: of a hole in a wide one a third of
//                       its dB can be left in the middle after one pass, a tenth after three.
//               What is hardly left is gone altogether (less than a tenth of a bell; crumbs()): no trace that would keep a band at work.
//   of whom     All strokes of that EQ, static and dynamic (of these it is Gain, the most they do), also what somebody set by hand on one
//               or in its lanes: that is erased by its gain alone, and stays by hand. Not the EQ's lines, nor the user's own bands.
//
// Cost: about 1 ms for an ordinary stroke of the eraser with some ten bells under it, what is found anew as eq_brush.h says; a little at
// a time (EraseJob). Not RT code; any one thread at a time.

#include <cstddef>
#include <memory>
#include <optional>
#include <span>

#include "pq/document/edit_eq_brush.h"
#include "pq/document/eq_brush.h"
#include "pq/document/model.h"
#include "pq/document/paint_eq.h"

namespace pq::doc {

inline constexpr double kErasedCore = 0.3;

// What an eraser's mask is painted with. (Its "dB" are passes.) `softness`: 0 … 1, as the brush's.
EqBrush eraserBrush(double radiusTicks, double radiusOct, double softness, double back = EqBrush{}.back) noexcept;
// What is left (1: all) where it went over so often: BrushMask::db.
double eraserLeaves(double passes, double strength) noexcept;

// What is wanted of a bell (or anything else that a band does) at a moment, in place: `db` its dB over rows that are evenly spaced in octaves,
// `leaves` what the eraser leaves in each of them (as many, a multiple of 8). Returns what is left of the bell as a whole.
double eraseBell(std::span<float> db, std::span<const float> leaves) noexcept;

class EraseJob {
public:
  // `eq`: of `p`; `mask` was painted with eraserBrush() and outlives this. `quick`: BrushFitOptions::quick.
  EraseJob(Snapshot p, std::optional<PaintEq> eq, const BrushMask& mask, double strength, int quick = 0);
  ~EraseJob();
  EraseJob(EraseJob&&) noexcept;
  EraseJob& operator=(EraseJob&&) noexcept;
  // Goes on for about `ms`. True: done.
  bool step(double ms);
  // When it is done: for ops::eraseStrokes, once. Empty: there is nothing under it.
  StrokesErased take();

private:
  class Work;
  std::unique_ptr<Work> work_;
};

}  // namespace pq::doc
