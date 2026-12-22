#pragma once

// The module enums that headers above modules.h name (edit_ops.h, the views). They are here so that those headers do not
// include modules.h: it changes with every new module, and through edit_ops.h it recompiled ~570 files instead of ~260
// (BS.2). A file that uses anything else of modules.h includes it itself.

#include <cstdint>

namespace pq::doc {

enum class EqMode : uint8_t { Stereo = 0, LeftRight, MidSide };
enum class SpreadShape : uint8_t { Even = 0, Random, Scatter };
enum class ReverbPreset : uint8_t { Room = 1, Hall, Plate };
enum class ImagerPreset : uint8_t { Init = 0, BassCentre, Alternating, Tilt, PseudoStereo };

}  // namespace pq::doc
