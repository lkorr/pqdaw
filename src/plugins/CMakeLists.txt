# plugins (VP.3, docs/plans/VP.md D3): VST3 + CLAP hosting behind one PluginInstance facade, descriptors, the
# scanner (child process per file + cache), HostedPlugin (VP.4: an instance behind an engine::PluginSlot). The
# document never includes it; the app links it.
pq_add_module(pq_plugins
  SOURCES
    src/descriptor.cpp
    src/instance.cpp
    src/vst3_instance.cpp
    src/clap_instance.cpp
    src/scanner.cpp
    src/hosted_plugin.cpp  # VP.4: a plugin behind an engine PluginSlot
    src/pitch_out.cpp  # VP.5: notes → MPE / tuning expressions / raw keys
  DEPS pq_core pq_engine pq_tuning
  PRIVATE_DEPS pq_vst3sdk pq_clap nlohmann_json::nlohmann_json ole32 shell32)
# The SDK headers are third-party: no /W4 /WX for them.
target_compile_options(pq_plugins PRIVATE /external:W0)
