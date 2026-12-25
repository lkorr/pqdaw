# T4.1 Device view: the device chain, one T4.6 device panel per device.
set(PQ_VIEWS_DEVICE_CHAIN_SOURCES
  src/device_chain/device_chain.cpp
  src/device_chain/shelved.cpp  # SV.1: what goes on without the Device view (pq/views/shelved.h)
  src/device_chain/wiring.cpp  # T4.7: the cable layer, jacks → knobs
  src/device_chain/rack_frame.cpp  # T4.8: racks (macro panel, chain list + mixer, zones, map mode)
  src/device_chain/group_frame.cpp  # TX.groups: a group's panel = the circuit of its contents (embedded)
  src/device_chain/free_rack.cpp  # TX.free-rack: the free-device rack over the chain (embedded circuit)
  src/device_chain/midi_map.cpp  # VP.9: MIDI Map mode over the chain
  src/device_chain/plugin_param_picker.cpp)  # VP.7: a plugin device's "+" picker (exposed params)
