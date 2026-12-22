#pragma once

// The module enums that headers above the modules_*.h name (the edit_*.h, the views). They are here so that those headers
// do not include the modules (BS.2, BS.4). A file that uses anything else of a module includes its header itself.

#include <cstdint>

namespace pq::doc {

enum class EqMode : uint8_t { Stereo = 0, LeftRight, MidSide };
enum class SpreadShape : uint8_t { Even = 0, Random, Scatter };
enum class ReverbPreset : uint8_t { Room = 1, Hall, Plate };
enum class ImagerPreset : uint8_t { Init = 0, BassCentre, Alternating, Tilt, PseudoStereo };

}  // namespace pq::doc
