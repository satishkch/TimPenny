# Shared TimPenny code: naming, ESP-NOW protocol, serial log framing,
# hit detector.
idf_component_register(SRCS "tp_frame.c" "tp_proto.c" "tp_hitdet.c"
                       INCLUDE_DIRS "include"
                       LDFRAGMENTS "linker.lf")
# sqrtf as a single FPU instruction instead of a libm call (which lives in flash).
set_source_files_properties(tp_hitdet.c PROPERTIES COMPILE_OPTIONS "-fno-math-errno")
