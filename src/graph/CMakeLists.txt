pq_add_module(pq_graph
  SOURCES
    src/types.cpp
    src/atoms.cpp
    src/kernel_map.cpp
    src/patch.cpp
    src/validate.cpp
    src/patch_equal.cpp
    src/id_match.cpp
    src/patch_file.cpp
    src/lexer.cpp
    src/text_common.cpp
    src/parse.cpp
    src/print.cpp
    src/layout.cpp
    src/edit.cpp
    src/infer.cpp
    src/fold.cpp
    src/optimise.cpp
    src/structure.cpp
    src/schedule.cpp
    src/schedule_dump.cpp
    src/value_range.cpp
    src/sleep_plan.cpp
    src/voice_cones.cpp
    src/inspect.cpp
    src/project.cpp
    src/param_curve.cpp
    src/linear_rule.cpp  # VS.46
    src/response_rules.cpp
    src/control_eval.cpp
    src/response.cpp
    src/response_fit.cpp  # VS.45: a response that is one second-order section, from a few of its values
    src/transfer.cpp
    src/latency.cpp
    src/song_position.cpp  # AF.1
  DEPS pq_core pq_dsp
)
