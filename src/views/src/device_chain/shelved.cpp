// SV.1 (pq/views/shelved.h): what is left of the bottom panel and the Create menu while the Device view is shelved. No
// DeviceChainView exists then; installDeviceChain did three things for the rest of the window that go on here:
//   the bottom panel's height   the splitter dragged: kept in the view prefs; double-clicked: the default again
//   Create > Insert …           a rack or an arpeggiator at the end of the selected track's chain
//   the panel's empty state     while the clip in it is edited in a window of its own
// The handlers hold the context alone, so they outlive the shell's widgets.

#include <string>

#include "../shell/shell_widgets.h"
#include "pq/document/edit_devices.h"
#include "pq/document/model.h"
#include "pq/document/note_devices.h"
#include "pq/ui/widget.h"
#include "pq/views/browser/library_load.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/shell/shell.h"

namespace pq::views {

namespace {

// The track a new device goes to: the selected one, else the shown clip's (as in the Device view).
const doc::Track* deviceTrack(const ViewContext& ctx) {
  const doc::Project& p = *ctx.doc();
  if (const doc::Track* t = ctx.selectedTrack().valid() ? doc::findTrackPtr(p, ctx.selectedTrack()) : nullptr) return t;
  return ctx.detailClip().track.valid() ? doc::findTrackPtr(p, ctx.detailClip().track) : nullptr;
}

void addRack(ViewContext& ctx, bool instrument) {
  const doc::Track* t = deviceTrack(ctx);
  if (t == nullptr) return;
  const auto e = doc::ops::addDevice(*ctx.doc(), ctx.store().ids(), t->id,
                                     std::string(instrument ? doc::kInstrumentRack : doc::kAudioEffectRack),
                                     instrument ? doc::DeviceKind::Instrument : doc::DeviceKind::AudioEffect, doc::kAppend);
  if (!e) return ctx.setStatus(e.error().message);
  if (e->empty()) return;
  if (Status s = ctx.store().dispatch(e->command); !s) ctx.setStatus(s.error().message);
}

void addArpeggiator(ViewContext& ctx) {
  const doc::Track* t = deviceTrack(ctx);
  if (t == nullptr) return;
  auto r = addCatalogDevice(ctx, doc::noteDevicePatch("arpeggiator"), doc::DeviceKind::AudioEffect, DeviceSlot{t->id, doc::kAppend, {}});
  if (!r) ctx.setStatus("Add Note Effect: " + r.error().message);
}

}  // namespace

void installWithoutDeviceView(Shell& shell) {
  ViewContext& ctx = shell.context();
  ViewContext* c = &ctx;
  auto hasTrack = [c] { return deviceTrack(*c) != nullptr; };
  ctx.setViewAction("device.addInstrumentRack", [c] { addRack(*c, true); }, hasTrack);
  ctx.setViewAction("device.addAudioEffectRack", [c] { addRack(*c, false); }, hasTrack);
  ctx.setViewAction("device.addArpeggiator", [c] { addArpeggiator(*c); }, [c] {
    const doc::Track* t = deviceTrack(*c);
    return t != nullptr && t->kind == doc::TrackKind::Midi;
  });
  static_cast<shell::SlotHost&>(shell.slot(ShellSlot::DeviceDetail)).setHint("This clip is edited in its own window");
  auto* body = dynamic_cast<ui::Splitter*>(shell.tree().find("main/body"));
  if (body == nullptr) return;
  auto keep = [c](float height) {
    ViewPrefs prefs = c->viewPrefs();
    prefs.deviceViewHeight = height;
    c->setViewPrefs(prefs);
  };
  body->onUserMoved = [body, keep] { keep(body->position()); };
  body->onDoubleClick = [body, keep] {
    keep(0.0f);
    body->setPosition(kDetailHeight);
  };
  if (const float user = ctx.viewPrefs().deviceViewHeight; user > 0.0f) body->setPosition(user);
}

}  // namespace pq::views
