# Pure CPU/OpenCV/FreeType image overlays and direct drawing primitives.
# No RKNN, RGA, video pipeline or application runtime dependencies.
add_library(vision_rendering STATIC
    src/media/display/result_renderer.cpp
    src/media/display/mask_blend.cpp
    src/media/display/text_overlay.cpp
)
add_library(Vision::Rendering ALIAS vision_rendering)
target_compile_features(vision_rendering PUBLIC cxx_std_14)
target_include_directories(vision_rendering PUBLIC ${PROJECT_SOURCE_DIR}/include ${OpenCV_INCLUDE_DIRS}
    PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(vision_rendering PUBLIC Vision::SDK ${OpenCV_LIBS} Threads::Threads)
