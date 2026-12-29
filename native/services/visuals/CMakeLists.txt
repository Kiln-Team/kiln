kiln_service(visuals visuals.cpp visuals_core.cpp seh.cpp model_ref.cpp creature_attachments.cpp body_scale.cpp body_physics.cpp body_attach.cpp body_masks.cpp creature_model.cpp own_pose.cpp line_wind.cpp bone_layer.cpp preview_shape.cpp preview_subject.cpp preview_parts.cpp body_places.cpp body_regions.cpp figure_lines.cpp strand_slots.cpp strand_figure.cpp)

# Strict IEEE-754 floating point without FMA contraction for kiln::strands::v1 (FOR-KILN.md).
if(MSVC)
    target_compile_options(kiln-visuals PRIVATE /fp:precise)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(kiln-visuals PRIVATE /clang:-ffp-contract=off)
    endif()
else()
    target_compile_options(kiln-visuals PRIVATE -fno-fast-math -ffp-contract=off)
endif()
