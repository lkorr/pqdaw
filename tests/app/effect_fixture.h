#pragma once

// A test SOURCE for effect modules played through the link (CV.1's, shared from SI.1 on): a group of atom blocks whose
// output is an impulse at kStart on both channels, stereo noise from kStart on (two seeds), or silence — placed at the
// head of an audio track's path, the module under test after it (tests/app/test_convolution.cpp,
// tests/app/test_stereo_imager.cpp).

#include <memory>
#include <string>
#include <string_view>

#include "pq/document/model.h"
#include "pq/document/modules.h"
#include "pq/document/store.h"
#include "pq/dsp/curve.h"

namespace effect_fixture {

using namespace pq;
using namespace pq::doc;

constexpr double kRate = 48000.0;
constexpr size_t kStart = 4096;  // where the impulse is / the noise starts

// A source group: an impulse at kStart on both channels, noise from kStart on (two seeds), or silence.
enum class Source { Impulse, Noise, Silence, NoiseLeft };  // NoiseLeft: the noise on the left channel only, right exactly 0
struct SourceKit {
  IdSource& ids;
  BlockSet set;
  DeviceId group;
  explicit SourceKit(IdSource& i) : ids(i) {
    group = ids.device();
    auto g = std::make_shared<Device>(*makeGroup(group));
    g->name = "source";
    set.devices.push_back(std::move(g));
  }
  DeviceId atom(const char* name) {
    const DeviceId id = ids.device();
    auto d = std::make_shared<Device>(*makeDevice(id, std::string(kAtomDevicePrefix) + name, DeviceKind::AudioEffect));
    d->name = name;
    d->group = group;
    set.devices.push_back(std::move(d));
    return id;
  }
  void setting(DeviceId id, const char* name, double v) {
    for (DevicePtr& d : set.devices)
      if (d->id == id) {
        auto c = std::make_shared<Device>(*d);
        c->settings.push_back(DeviceValue{name, v});
        d = std::move(c);
      }
  }
  DeviceId konst(double v) {
    const DeviceId id = ids.device();
    auto d = std::make_shared<Device>(*makeDevice(id, std::string(kValueDevice), DeviceKind::AudioEffect));
    d->name = "k";
    d->group = group;
    d->params = {DeviceValue{std::string(kValueParam), 1.0}};
    d->curves = {ControlCurve{std::string(kValueParam), dsp::curvePreset(dsp::CurvePreset::Linear, v, v)}};
    set.devices.push_back(std::move(d));
    return id;
  }
  void wire(DeviceId from, std::string_view port, DeviceId to, std::string_view param) {
    Wire w;
    w.id = ids.wire();
    w.from = from;
    w.port = std::string(port);
    w.to = to;
    w.param = std::string(param);
    w.law = WireLaw::Raw;
    w.amount = 1.0;
    set.wires.push_back(std::move(w));
  }
  DeviceId op2(const char* name, DeviceId a, DeviceId b, std::string_view portA = "out", std::string_view portB = "out") {
    const DeviceId o = atom(name);
    wire(a, portA, o, "a");
    wire(b, portB, o, "b");
    return o;
  }
  // A slow phase n / 2^24 (the phasor's output resolution: one step per sample; exact for 2^24 samples, 5.8 min).
  DeviceId clock() {
    const DeviceId ph = atom("phasor");
    wire(konst(256.0 * 48000.0 / 4294967296.0), kValueOutput, ph, "hz");
    return ph;
  }
  DeviceId impulse() {  // 1 on sample kStart, 0 elsewhere: 1 − min(|n − kStart|, 1)
    const DeviceId off = op2("sub", clock(), konst(static_cast<double>(kStart) / 16777216.0), "out", kValueOutput);
    const DeviceId mag = atom("abs");
    wire(off, "out", mag, "x");
    const DeviceId lim = op2("min", op2("mul", mag, konst(16777216.0), "out", kValueOutput), konst(1.0), "out", kValueOutput);
    return op2("sub", konst(1.0), lim, kValueOutput, "out");
  }
  DeviceId gate() {  // 1 from sample kStart on
    const DeviceId off = op2("sub", clock(), konst((static_cast<double>(kStart) - 1.0) / 16777216.0), "out", kValueOutput);
    const DeviceId up = op2("max", op2("mul", off, konst(16777216.0), "out", kValueOutput), konst(0.0), "out", kValueOutput);
    return op2("min", up, konst(1.0), "out", kValueOutput);
  }
  DeviceId noise(uint32_t seed) {
    const DeviceId n = atom("noise");
    setting(n, "seed", static_cast<double>(seed));
    return n;
  }
  BlockSet finish(Source s) {
    DeviceId out;
    if (s == Source::Impulse) {
      const DeviceId x = impulse();
      out = atom("pack");
      wire(x, "out", out, "in0");
      wire(x, "out", out, "in1");
    } else if (s == Source::Noise) {
      const DeviceId g = gate();
      out = atom("pack");
      wire(op2("mul", op2("mul", noise(3), g), konst(0.5), "out", kValueOutput), "out", out, "in0");
      wire(op2("mul", op2("mul", noise(7), g), konst(0.5), "out", kValueOutput), "out", out, "in1");
    } else if (s == Source::NoiseLeft) {
      const DeviceId g = gate();
      out = atom("pack");
      wire(op2("mul", op2("mul", noise(3), g), konst(0.5), "out", kValueOutput), "out", out, "in0");
      wire(op2("mul", noise(7), konst(0.0), "out", kValueOutput), "out", out, "in1");
    } else {
      out = op2("mul", noise(3), konst(0.0), "out", kValueOutput);
    }
    wire(out, "out", group, kGroupOutPort);
    return std::move(set);
  }
};

}  // namespace effect_fixture
