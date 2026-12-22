# The desktop video core (gpu/) linked into libsos_android.so: -DSOS_ANDROID_GPU=ON.
set(SOS_ANDROID_GPU_HEADERS "" CACHE PATH "Header-only dependencies staged by tools/build-android.ps1 -Gpu")
set(SOS_GLSLANG "" CACHE FILEPATH "Host glslang that compiles the video core's shaders")
set(SOS_ANDROID_FFMPEG_PREFIX "" CACHE PATH "Static FFmpeg for Android (gpu/ffmpeg.txt); empty builds without AvPlayer")
if (NOT root)
    message(FATAL_ERROR "android/native/gpu.cmake is included by android/native/CMakeLists.txt, which sets root")
endif()
if (NOT EXISTS "${SOS_ANDROID_GPU_HEADERS}/boost/version.hpp" OR NOT EXISTS "${SOS_GLSLANG}")
    message(FATAL_ERROR "SOS_ANDROID_GPU needs staged headers and glslang; use tools/build-android.ps1 -Gpu")
endif()
set(gpu ${root}/gpu)
foreach (dep imgui magic_enum miniz)
    if (NOT EXISTS "${gpu}/third_party/${dep}/.sos_commit")
        message(FATAL_ERROR "gpu/third_party/${dep} is missing; use tools/build-android.ps1 -Gpu")
    endif()
endforeach()

# Same shaders and defines as gpu/CMakeLists.txt.
set(SHADER_SRC ${gpu}/shadps4/video_core/host_shaders)
set(SHADER_INCLUDE ${CMAKE_CURRENT_BINARY_DIR}/include)
set(SHADER_DIR ${SHADER_INCLUDE}/video_core/host_shaders)
set(SHADER_HEADERS "")
file(GLOB SHADER_INCLUDES CONFIGURE_DEPENDS ${SHADER_SRC}/*.glsl ${SHADER_SRC}/fsr/*.h ${SHADER_SRC}/smaa/*.hlsl)
function(sos_host_shader FILENAME SHADER_NAME)
    set(OUT ${SHADER_DIR}/${SHADER_NAME}.h)
    set(OUT_COMPAT ${SHADER_DIR}/${SHADER_NAME}_compat.h)
    string(TOUPPER ${SHADER_NAME} SYMBOL)
    set(DEFINES ${ARGN})
    list(TRANSFORM DEFINES PREPEND "-D")
    # <SYMBOL>_COMPAT is the Vulkan 1.1 (SPIR-V 1.3) build the 1.2 and 1.1 profiles load (Mali-G57 reports 1.1).
    add_custom_command(OUTPUT ${OUT} ${OUT_COMPAT}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${SHADER_DIR}
        COMMAND ${SOS_GLSLANG} --target-env vulkan1.1 -o ${OUT_COMPAT} --vn ${SYMBOL}_COMPAT ${DEFINES}
            ${SHADER_SRC}/${FILENAME}
        COMMAND ${CMAKE_COMMAND} "-DHEADER_FILE=${OUT_COMPAT}" -P ${SHADER_SRC}/AddShaderHeaderInclude.cmake
        COMMAND ${SOS_GLSLANG} --target-env vulkan1.3 -o ${OUT} --vn ${SYMBOL} ${DEFINES} ${SHADER_SRC}/${FILENAME}
        COMMAND ${CMAKE_COMMAND} "-DHEADER_FILE=${OUT}" "-DCOMPAT_HEADER=${SHADER_NAME}_compat.h"
            -P ${SHADER_SRC}/AddShaderHeaderInclude.cmake
        DEPENDS ${SHADER_SRC}/${FILENAME} ${SHADER_INCLUDES} ${SOS_GLSLANG}
            ${SHADER_SRC}/AddShaderHeaderInclude.cmake VERBATIM)
    set(SHADER_HEADERS ${SHADER_HEADERS} ${OUT} ${OUT_COMPAT} PARENT_SCOPE)
endfunction()
sos_host_shader(color_to_ms_depth.frag color_to_ms_depth_frag)
sos_host_shader(ms_image_blit.frag ms_image_blit_frag)
sos_host_shader(ms_image_blit.frag ms_image_blit_msaa_frag SRC_MSAA=1)
sos_host_shader(fault_buffer_process.comp fault_buffer_process_comp)
sos_host_shader(fs_tri.vert fs_tri_vert)
sos_host_shader(fsr.comp fsr_easu_comp SAMPLE_EASU=1)
sos_host_shader(fsr.comp fsr_rcas_comp SAMPLE_RCAS=1)
sos_host_shader(post_process.frag post_process_frag)
sos_host_shader(smaa.vert smaa_edges_vert SMAA_PASS=0)
sos_host_shader(smaa.frag smaa_edges_frag SMAA_PASS=0)
sos_host_shader(smaa.vert smaa_weights_vert SMAA_PASS=1)
sos_host_shader(smaa.frag smaa_weights_frag SMAA_PASS=1)
sos_host_shader(smaa.vert smaa_blend_vert SMAA_PASS=2)
sos_host_shader(smaa.frag smaa_blend_frag SMAA_PASS=2)
sos_host_shader(buffer_multi_copy.comp buffer_multi_copy_comp)
sos_host_shader(depth_resample.frag depth_resample_frag)
sos_host_shader(depth_resample.frag depth_stencil_resample_frag HAS_STENCIL=1)
sos_host_shader(depth_resample.frag depth_stencil_bits_frag STENCIL_BITS=1)
foreach (BPP IN ITEMS 8 16 32 64 96 128)
    sos_host_shader(tiling.comp tiling_micro_${BPP}_comp BITS_PER_PIXEL=${BPP} IS_MACRO_TILED=0)
    sos_host_shader(tiling.comp tiling_macro_${BPP}_comp BITS_PER_PIXEL=${BPP} IS_MACRO_TILED=1)
endforeach()
foreach (BPP IN ITEMS 8 16)
    sos_host_shader(tiling.comp tiling_micro_${BPP}_words_comp BITS_PER_PIXEL=${BPP} IS_MACRO_TILED=0 WORD_ACCESS=1)
    sos_host_shader(tiling.comp tiling_macro_${BPP}_words_comp BITS_PER_PIXEL=${BPP} IS_MACRO_TILED=1 WORD_ACCESS=1)
endforeach()
add_custom_target(sos_host_shaders DEPENDS ${SHADER_HEADERS})

set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_FUZZERS OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
add_subdirectory(${gpu}/third_party/miniz ${CMAKE_CURRENT_BINARY_DIR}/miniz EXCLUDE_FROM_ALL)
unset(CMAKE_POLICY_DEFAULT_CMP0077)
unset(CMAKE_POLICY_VERSION_MINIMUM)
# miniz picks its 64-bit file calls by a glibc macro that Bionic does not define.
target_compile_definitions(miniz PRIVATE __USE_LARGEFILE64 _LARGEFILE64_SOURCE)
set(SIRIT_USE_SYSTEM_SPIRV_HEADERS OFF CACHE BOOL "" FORCE)
add_subdirectory(${gpu}/third_party/sirit ${CMAKE_CURRENT_BINARY_DIR}/sirit EXCLUDE_FROM_ALL)

file(GLOB_RECURSE video_core CONFIGURE_DEPENDS ${gpu}/shadps4/video_core/*.cpp)
list(FILTER video_core EXCLUDE REGEX "renderdoc\\.cpp$|/renderer_opengl/")
file(GLOB_RECURSE recompiler CONFIGURE_DEPENDS ${gpu}/shadps4/shader_recompiler/*.cpp)
set(common "")
# decoder.cpp (Zydis) serves only the x86 SRT walker.
foreach (name error io_file native_clock number_utils path_util rdtsc spin_lock recursive_lock string_util thread
         signal_context)
    list(APPEND common ${gpu}/shadps4/common/${name}.cpp)
endforeach()
list(APPEND common ${gpu}/shim/common/logging/log.cpp)
# gpu/CMakeLists.txt SHIM_SOURCES without window.cpp, dcp_png.cpp (the platform files replace them) and the GLES backend.
set(shim common/assert.cpp common/device_lost.cpp common/gpu_trace.cpp dcp_copy_pool_forensics.cpp dcp_copy_pool.cpp
    dcp_gpu_list.cpp dcp_overlay_generic.cpp dcp_trophy_overlay.cpp dcp_settings.cpp dcp_startup_watch.cpp
    dcp_performance.cpp
    dcp_stream.cpp dcp_stream_vulkan.cpp dcp_write_log.cpp dcpgpu.cpp)
set(media "")
if (SOS_ANDROID_FFMPEG_PREFIX)
    foreach (lib avformat avcodec swscale swresample avutil x264)
        if (NOT EXISTS "${SOS_ANDROID_FFMPEG_PREFIX}/lib/lib${lib}.a")
            message(FATAL_ERROR "${SOS_ANDROID_FFMPEG_PREFIX} holds no static lib${lib}.a for Android")
        endif()
    endforeach()
    list(APPEND shim dcp_stream_codec.cpp)
    foreach (name avplayer avplayer_common avplayer_file_streamer avplayer_impl avplayer_source avplayer_state)
        list(APPEND media ${gpu}/shadps4/core/libraries/avplayer/${name}.cpp)
    endforeach()
    list(APPEND media ${gpu}/shadps4/core/libraries/videodec/video_utils.cpp)
else()
    list(APPEND shim dcp_stream_codec_unavailable.cpp)
    message(WARNING "SOS_ANDROID_FFMPEG_PREFIX is empty: no game videos (AvPlayer), no Remote Play video and no hosting")
endif()
list(TRANSFORM shim PREPEND ${gpu}/shim/)
set(platform gpu_png_android.cpp gpu_sdl_android.cpp gpu_window_android.cpp)

add_library(sos_gpu_android STATIC ${video_core} ${recompiler} ${common} ${shim} ${media} ${platform}
    ${gpu}/shadps4/core/libraries/gnmdriver/gnmdriver.cpp
    ${gpu}/shadps4/core/libraries/videoout/driver.cpp ${gpu}/shadps4/core/libraries/videoout/video_out.cpp
    ${gpu}/shadps4/core/libraries/kernel/equeue.cpp
    ${gpu}/third_party/imgui/imgui.cpp ${gpu}/third_party/imgui/imgui_draw.cpp
    ${gpu}/third_party/imgui/imgui_tables.cpp ${gpu}/third_party/imgui/imgui_widgets.cpp
    ${gpu}/third_party/imgui/backends/imgui_impl_vulkan.cpp)
set_target_properties(sos_gpu_android PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON POSITION_INDEPENDENT_CODE ON)
add_dependencies(sos_gpu_android sos_host_shaders)
target_include_directories(sos_gpu_android PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${gpu}/shim ${gpu}/shadps4 ${root}/src
    ${root}/launcher ${SHADER_INCLUDE} ${gpu}/third_party/gcn/include ${gpu}/third_party/half/include
    ${gpu}/third_party/imgui ${gpu}/third_party/imgui/backends
    ${gpu}/third_party/magic_enum/include ${gpu}/third_party/magic_enum/include/magic_enum)
target_include_directories(sos_gpu_android SYSTEM PRIVATE ${SOS_ANDROID_GPU_HEADERS} ${SOS_ANDROID_GPU_HEADERS}/vma)
target_compile_definitions(sos_gpu_android PRIVATE BOOST_ASIO_STANDALONE NDEBUG IMGUI_IMPL_VULKAN_NO_PROTOTYPES
    FMT_HEADER_ONLY XXH_INLINE_ALL SOS_ANDROID_GPU=1)
if (SOS_ANDROID_FFMPEG_PREFIX)
    target_include_directories(sos_gpu_android SYSTEM PRIVATE ${SOS_ANDROID_FFMPEG_PREFIX}/include)
    # libavcodec.a calls into the static x264 (software host encoder); MediaCodec comes from the device (libmediandk).
    foreach (lib avformat avcodec swscale swresample avutil x264)
        target_link_libraries(sos_gpu_android PRIVATE ${SOS_ANDROID_FFMPEG_PREFIX}/lib/lib${lib}.a)
    endforeach()
    target_link_libraries(sos_gpu_android PRIVATE mediandk android m)
else()
    target_compile_definitions(sos_gpu_android PRIVATE SOS_ANDROID_NO_AVPLAYER=1)
endif()
# The Gradle Debug build compiles at -O0, far too slow for a renderer and shader translator.
target_compile_options(sos_gpu_android PRIVATE -O2 -fno-omit-frame-pointer -Wno-deprecated-declarations
    -Wno-missing-field-initializers "$<$<COMPILE_LANGUAGE:C,CXX>:-ffile-prefix-map=${root}/=>")
target_link_libraries(sos_gpu_android PRIVATE sirit miniz)

if (NOT TARGET sos_android)
    message(FATAL_ERROR "android/native/gpu.cmake needs the sos_android target defined first")
endif()
target_compile_definitions(sos_android PRIVATE SOS_ANDROID_GPU=1)
# jnigraphics: AImageDecoder, the PNG decoder of gpu_png_android.cpp.
target_link_libraries(sos_android PRIVATE sos_gpu_android jnigraphics)
message(STATUS "Android video core: sos_gpu_android linked into libsos_android.so")
