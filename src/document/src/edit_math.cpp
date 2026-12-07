// MX.6: the Math module's equation edit (pq/document/edit_ops.h "MX.6"; pq/document/modules.h "the Math module").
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
  const std::optional<MathExpr> e = parseMathExpr(text, &err);
  if (!e) return invalid(err.message + " (at " + std::to_string(err.offset + 1) + ")");
  const Track* track = findDevice(p, math).track;
  Edit out = makeEdit("Math Equation");
  Steps k(p);
  // The old equation's blocks go (their wires with them: into the group's Out, from the sides and Tolerance), and the
  // sides of the letters no longer used (the cables into their jacks and values with them).
  std::vector<DeviceId> gone = info->roles.op;
  MathRoles roles = info->roles;
  roles.op.clear();
  for (uint32_t l = 0; l < kMathLetters; ++l) {
    MathSide& s = roles.sides[l];
    if (!s.valid() || e->uses(l)) continue;
    gone.push_back(s.value);
    gone.push_back(s.in);
    s = {};
  }
  PQ_DOC_TRY(k.removeAll(gone));
  auto place = [&](const BlockSet& set) -> Status {
    PQ_DOC_TRY(k.addBlocks(track->id, set));
    for (const DevicePtr& d : set.devices) out.devices.push_back(d->id);
    return ok();
  };
  for (uint32_t l = 0; l < kMathLetters; ++l)
    if (e->uses(l) && !roles.sides[l].valid()) {
      PQ_DOC_TRY(place(mathSideBlocks(ids, math, l, 0.0, roles.sides[l])));
    }
  PQ_DOC_TRY(place(mathEquationBlocks(ids, *e, roles)));
  PQ_DOC_TRY(k.add(SetGroupPanel{math, std::make_shared<const Panel>(mathPanel(*e, roles))}));
  batchOf(out).commands = std::move(k.commands);
  return out;
}

}  // namespace pq::doc::ops
