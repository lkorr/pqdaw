// MX.6 / MX.9: the Math module's equation edit (pq/document/edit_ops.h "MX.6"; pq/document/modules.h "the Math module").
#include <memory>
#include <string>
#include <vector>

#include "edit_common.h"
#include "edit_paths.h"
#include "pq/document/math_expr.h"
#include "pq/document/modules.h"

namespace pq::doc::ops {

using namespace detail;

EditResult setMathEquation(const Project& p, IdSource& ids, DeviceId math, std::string_view text) {
  const std::optional<MathInfo> info = mathInfo(p, math);
  if (!info) return invalid("not a Math module");
  MathExprError err;
  const std::optional<MathScript> e = parseMathScript(text, &err);  // MX.16: one line or several
  if (!e) return invalid(err.message + " (at " + std::to_string(err.offset + 1) + ")");
  const DeviceLoc loc = findDevice(p, math);
  const Track* track = loc.track;
  Edit out = makeEdit("Math Equation");
  Steps k(p);
  // The old equation's blocks go — a leaf's atoms and constants, else the child modules with all inside them (their
  // wires with them: into the group's Out, from the sides and the Tolerance jack) —, the sides of the letters no longer
  // used (the cables into their jacks and values with them) and the Tolerance jack of an equation without == / !=.
  std::vector<DeviceId> gone = info->roles.op;
  MathRoles roles = info->roles;
  roles.op.clear();
  roles.children = false;
  for (uint32_t l = 0; l < kMathLetters; ++l) {
    MathSide& s = roles.sides[l];
    if (!s.valid() || e->uses(l)) continue;
    gone.push_back(s.value);
    gone.push_back(s.in);
    s = {};
  }
  if (roles.toleranceIn.valid() && !e->tolerance) {
    gone.push_back(roles.toleranceIn);
    roles.toleranceIn = {};
  }
  // (The cables into Out go by themselves: one from a side that stays — the equation was a letter — would add to the
  // new result.)
  for (const Wire& w : wiresOf(p))
    if (w.to == math && w.param == kGroupOutPort) {
      PQ_DOC_TRY(k.add(RemoveWire{w.id}));
    }
  PQ_DOC_TRY(k.removeAll(gone));
  auto place = [&](const BlockSet& set) -> Status {
    PQ_DOC_TRY(k.addBlocks(track->id, set));
    for (const DevicePtr& d : set.devices)
      if (d->group == math) out.devices.push_back(d->id);
    return ok();
  };
  for (uint32_t l = 0; l < kMathLetters; ++l)
    if (e->uses(l) && !roles.sides[l].valid()) {
      PQ_DOC_TRY(place(mathSideBlocks(ids, math, l, 0.0, roles.sides[l])));
    }
  if (e->tolerance && !roles.toleranceIn.valid()) {
    PQ_DOC_TRY(place(mathToleranceBlocks(ids, math, roles.tolerance, roles.toleranceIn)));
    // MX.9: inside a Math module the Tolerance is the enclosing one's — a cable from its jack, made on the way up where
    // an enclosing module has none yet (its equation is about to read == through this one). (Read from `p`: the
    // scratch document's modules are mid-edit — no expression until the new blocks are in.)
    DeviceId inner = roles.toleranceIn;
    for (DeviceId at = loc.device->group; at.valid();) {
      const std::optional<MathInfo> outer = mathInfo(p, at);
      if (!outer) break;
      DeviceId jack = outer->roles.toleranceIn;
      const bool had = jack.valid();
      if (!had) {
        PQ_DOC_TRY(k.addBlocks(track->id, mathToleranceBlocks(ids, at, outer->roles.tolerance, jack)));
      }
      Wire w;
      w.id = ids.wire();
      w.from = jack;
      w.port = std::string(kMainPort);
      w.to = inner;
      w.param = std::string(kMainPort);
      PQ_DOC_TRY(k.add(AddWire{std::move(w)}));
      if (had) break;  // (it is cabled to those around it already)
      inner = jack;
      at = findDevice(p, at).device->group;
    }
  }
  {
    const BlockSet blocks = mathEquationBlocks(ids, *e, roles, mathFaceOf(*loc.device).open);  // MX.24
    for (const DevicePtr& d : blocks.devices) roles.children = roles.children || (d->group == math && isGroupDevice(*d));
    PQ_DOC_TRY(place(blocks));
  }
  // The face follows context (modules.h mathPanel, MX.10): compact directly inside a Math module, full elsewhere.
  const bool compact = loc.device->group.valid() && mathInfo(p, loc.device->group).has_value();
  PQ_DOC_TRY(k.add(SetGroupPanel{math, std::make_shared<const Panel>(mathPanel(*e, roles, compact, mathFaceOf(*loc.device)))}));
  batchOf(out).commands = std::move(k.commands);
  return out;
}

EditResult setMathOpen(const Project& p, IdSource& ids, DeviceId math, bool open) {
  const std::optional<MathInfo> info = mathInfo(p, math);
  if (!info) return invalid("not a Math module");
  Edit out = makeEdit(open ? "Open Math Face" : "Close Math Face");
  Steps k(p);
  PQ_DOC_TRY(k.add(SetDeviceSetting{math, std::string(kMathOpenSetting), open ? std::optional<double>(1.0) : std::nullopt}));
  // The inside again while the text is one operation (wrapped in one child module, or its atoms).
  const std::optional<MathScript> s = info->equation.empty() ? std::nullopt : parseMathScript(info->equation);
  if (s && s->single() && mathSingleOp(s->output())) {
    const EditResult e = setMathEquation(k.doc(), ids, math, info->equation);
    if (!e) return e;
    PQ_DOC_TRY(k.add(e));
  }
  batchOf(out).commands = std::move(k.commands);
  return out;
}

std::optional<uint32_t> mathFreeLetter(const Project& p, DeviceId math) {
  const std::optional<MathInfo> info = mathInfo(p, math);
  if (!info) return std::nullopt;
  uint32_t taken = 1u << 4;  // E is the constant
  for (uint32_t l = 0; l < kMathLetters; ++l)
    if (info->roles.sides[l].in.valid() || info->roles.sides[l].value.valid()) taken |= 1u << l;
  const DeviceLoc loc = findDevice(p, math);
  for (const DevicePtr& d : loc.track->devices) {  // a module inside named by one letter is a line's variable
    if (d->group != math || d->name.size() != 1 || !isGroupDevice(*d) || mathRole(*d) != 0) continue;
    const char c = d->name[0];
    if (c >= 'A' && c <= 'Z') taken |= 1u << (c - 'A');
    if (c >= 'a' && c <= 'z' && c != 'y' && c != 'z') taken |= 1u << (c - 'a');
  }
  for (uint32_t l = 0; l < kMathLetters; ++l)
    if ((taken >> l & 1u) == 0) return l;
  return std::nullopt;
}

EditResult addMathInput(const Project& p, IdSource& ids, DeviceId math, DeviceId to, std::string_view param, uint32_t* letter) {
  const std::optional<MathInfo> info = mathInfo(p, math);
  if (!info) return invalid("not a Math module");
  const DeviceLoc target = findDevice(p, to);
  if (target.device == nullptr) return invalid("no such input");
  bool inside = false;
  for (DeviceId at = target.device->group; at.valid() && !inside;) {
    inside = at == math;
    const Device* g = findDevice(p, at).device;
    at = g != nullptr ? g->group : DeviceId{};
  }
  if (!inside) return invalid("not an input of a module inside this Math module");
  const std::optional<uint32_t> free = mathFreeLetter(p, math);
  if (!free) return invalid("every letter is an input already");
  const DeviceLoc loc = findDevice(p, math);
  Edit out = makeEdit("Math Input");
  Steps k(p);
  MathSide side;
  const BlockSet set = mathSideBlocks(ids, math, *free, 0.0, side);
  PQ_DOC_TRY(k.addBlocks(loc.track->id, set));
  for (const DevicePtr& d : set.devices)
    if (d->group == math) out.devices.push_back(d->id);
  Wire w;
  w.id = ids.wire();
  w.from = side.in;
  w.port = std::string(kMainPort);
  w.to = to;
  w.param = std::string(param);
  out.wires.push_back(w.id);
  PQ_DOC_TRY(k.add(AddWire{std::move(w)}));
  if (letter != nullptr) *letter = *free;
  batchOf(out).commands = std::move(k.commands);
  return out;
}

}  // namespace pq::doc::ops
