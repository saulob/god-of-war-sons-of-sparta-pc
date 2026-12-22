# libsos_android.so: the native side of the Android package (android/app). Entered from the top-level CMakeLists.txt when
# Gradle configures it with the NDK toolchain; the desktop targets are not part of it.
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(SOS_ANDROID_GPU "Compile the video core (gpu/) for Android" OFF)
if (NOT SOS_ANDROID_GPU)
    message(FATAL_ERROR "The Android package needs the video core and the launcher: tools/build-android.ps1 -Gpu")
endif()

set(SOS_FEX_SOURCE_DIR "" CACHE PATH "FEX source tree at the pinned commit with android/fex/patches applied")
set(SOS_FEX_BUILD_DIR "" CACHE PATH "FEXCore build directory (tools/build-android.ps1 -Fex)")
set(SOS_FEX_COMMIT "" CACHE STRING "The FEX commit the build directory was made from")
set(SOS_FEX_FINGERPRINT "" CACHE STRING "Toolchain and patch fingerprint of the FEXCore build directory (tools/build-android.ps1 -Fex)")

set(root ${CMAKE_SOURCE_DIR})
add_library(sos_android SHARED
    aaudio_sink.c
    dcp_adpf_android.cpp
    dcp_device_state.c
    dcp_android_log.c
    dcp_pad_assign.c
    dcp_pad_owner.c
    dcp_touchscreen.c
    device_probe.c
    game_boot.c
    game_import.cpp
    game_storage.cpp
    game_surface.cpp
    install_benchmark.cpp
    install_session.cpp
    jni_bridge.cpp
    runtime_android.c
    runtime_pad_android.c
    vulkan_driver.cpp
    vulkan_loader.cpp
    vulkan_probe.cpp
    vulkan_smoke.cpp
    ${root}/src/loader.c
    ${root}/src/guest_entry.c
    ${root}/src/guest_selftest.c
    ${root}/src/runtime_memory_selftest.c
    ${root}/src/sos_keys.c
    ${root}/src/startup_phase.c
    ${root}/src/system_report.c)

# The desktop runtime (SOS_RUNTIME_SOURCES of the top-level CMakeLists.txt); libScePad is runtime_pad_android.c and the
# red-zone rewriting only applies to native x86-64 execution.
set(runtime_sources runtime runtime_kernel runtime_posix_socket runtime_memory runtime_thread runtime_mutex runtime_sema
    runtime_rwlock runtime_fiber runtime_time runtime_rtc runtime_eventflag runtime_file runtime_services
    runtime_savedata runtime_content runtime_move runtime_audio runtime_audio3d runtime_ajm runtime_users runtime_np
    runtime_np_toolkit2 runtime_font runtime_signal runtime_stop runtime_sos runtime_extra runtime_umtx startup_profile host_costs
    startup_overlay sos_skip_intro sos_skip_dialogue sos_hermes_unlock sos_pit_unlock sos_reveal_full_map
    sos_reveal_map_points sos_exit_game sos_cheat_patch runtime_module runtime_history runtime_stall runtime_performance dcp_keys dcp_mouse
    pit_telemetry runtime_integrity isa_emulate cpu_compat)
set(runtime_cpp_sources runtime_cheats runtime_online peer_channel sos_pit_online sos_pit_stats pit_telemetry_sender
    pit_telemetry_service pit_history runtime_json)
list(TRANSFORM runtime_sources PREPEND ${root}/src/)
list(TRANSFORM runtime_sources APPEND .c)
list(TRANSFORM runtime_cpp_sources PREPEND ${root}/src/)
list(TRANSFORM runtime_cpp_sources APPEND .cpp)
target_sources(sos_android PRIVATE ${runtime_sources} ${runtime_cpp_sources})
if (ANDROID_ABI STREQUAL "x86_64")
    target_sources(sos_android PRIVATE ${root}/src/runtime_redzone.c ${root}/src/redzone_analysis.c
        ${root}/src/redzone_cache.c)
else()
    target_sources(sos_android PRIVATE runtime_redzone_android.c)
endif()

# Online play and the launcher models the runtime reads (sos_online and sos_launcher_core of launcher/CMakeLists.txt).
file(GLOB online_sources CONFIGURE_DEPENDS ${root}/src/online/*.cpp)
list(FILTER online_sources EXCLUDE REGEX "websocket_win[.]cpp$")
set(launcher_core boot_image bug_report bug_report_link build_diagnostics controller_icons icon_bundle file_browser
    game_files game_install game_process game_profile header_art install_file_writer install_fs install_lock log_scrubber options page_icons paths
    recomplauncher pkg_extract report_history resolution save_integrity save_lineage settings trophy_content
    localization/ui_text leaderboard_model updater/json crypto_openssl)
list(TRANSFORM launcher_core PREPEND ${root}/launcher/)
list(TRANSFORM launcher_core APPEND .cpp)
target_sources(sos_android PRIVATE ${online_sources} ${launcher_core}
    ${root}/launcher/controller_prompts.c ${root}/launcher/prompt_dialog.c ${root}/launcher/image_glyphs.c
    ${root}/src/net/json.cpp ${root}/src/net/report_link.cpp ${root}/src/net/websocket.cpp
    ${root}/src/net/websocket_posix.cpp
    ${root}/src/trophies/trophy_data.cpp ${root}/src/trophies/trophy_key.cpp ${root}/src/trophies/trophy_pack.cpp
    ${root}/src/trophies/trophy_runtime.cpp ${root}/src/trophies/trophy_service.cpp ${root}/src/trophies/trophy_store.cpp
    ${root}/src/trophies/trophy_view.cpp ${root}/src/trophies/trp_archive.cpp)

# The desktop launcher, every page, drawn by Dear ImGui on GLES 3 (launcher_host_android.cpp instead of the SDL host.cpp).
# TRG's curl downloads are http_android.cpp; the updater's ZIP reader uses the video core's miniz (gpu.cmake).
set(launcher_pages android_driver_page android_storage_page mobile_dialog bug_report_page gpu_probe_process integrity_badge launcher leaderboard_page my_reports online_client
    online_page online_settings online_view package_browser problem_dialog shift_key trophy_page update_config
    updater/github_release updater/sha256 updater/update_controller updater/update_http updater/update_job
    updater/update_paths updater/update_platform updater/update_ui updater/update_zip updater/version)
list(TRANSFORM launcher_pages PREPEND ${root}/launcher/)
list(TRANSFORM launcher_pages APPEND .cpp)
set(trg ${root}/third_party/trg-launcher)
if (NOT EXISTS "${trg}/include/trg/launcher.h")
    message(FATAL_ERROR "third_party/trg-launcher is missing; tools/build-android.ps1 -Gpu fetches it (gpu/deps.txt)")
endif()
target_sources(sos_android PRIVATE ${launcher_pages}
    launcher_host_android.cpp http_android.cpp openssl_symbols_android.cpp
    ${trg}/src/settings.cpp ${trg}/src/platform.cpp ${trg}/src/launcher.cpp ${trg}/src/headers.cpp
    ${root}/gpu/third_party/imgui/backends/imgui_impl_opengl3.cpp)
set_property(SOURCE ${trg}/src/settings.cpp ${trg}/src/platform.cpp ${trg}/src/launcher.cpp ${trg}/src/headers.cpp
    APPEND PROPERTY COMPILE_OPTIONS -std=c++17)
# Android has no xdg-open: launcher_host_android.cpp defines trg::OpenUrl for the activity, so this file's copy is renamed.
set_property(SOURCE ${trg}/src/platform.cpp APPEND PROPERTY COMPILE_DEFINITIONS OpenUrl=OpenUrlWithXdgOpen)
set_property(SOURCE ${root}/gpu/third_party/imgui/backends/imgui_impl_opengl3.cpp APPEND PROPERTY
    COMPILE_DEFINITIONS IMGUI_IMPL_OPENGL_ES3)
include(${root}/launcher/page_icon_assets.cmake)
sos_embed_page_icons("${root}/assets/launcher/icons")
add_dependencies(sos_android sos_page_icons)
target_sources(sos_android PRIVATE ${SOS_PAGE_ICON_SOURCE})

target_include_directories(sos_android PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${root}/src ${root}/launcher
    ${root}/launcher/updater ${root}/gpu/shim ${root}/gpu ${trg}/include ${root}/gpu/third_party/imgui
    ${root}/gpu/third_party/imgui/backends ${CMAKE_BINARY_DIR}/generated)
# The launcher, the key settings and the overlay include <SDL3/SDL.h>; its symbols are the shim's (gpu_sdl_android.cpp).
target_include_directories(sos_android SYSTEM PRIVATE ${SOS_ANDROID_GPU_HEADERS})
target_compile_definitions(sos_android PRIVATE SOS_PORT_VERSION="${PROJECT_VERSION}" SOS_AUDIO_AAUDIO=1 SOS_ANDROID_GPU=1)
target_compile_options(sos_android PRIVATE -Wall -Wextra "$<$<COMPILE_LANGUAGE:C,CXX>:-ffile-prefix-map=${root}/=>")
# sos_build_fingerprint.h, rewritten by tools/build-android.ps1 before each build. A fixed path rather than a Gradle
# argument: a changing argument would give AGP a new native build folder and a full rebuild every time.
set_property(SOURCE jni_bridge.cpp APPEND PROPERTY INCLUDE_DIRECTORIES ${root}/build/android/generated/${ANDROID_ABI})

# The Gradle Debug build compiles at -O0, which made package extraction and the first-run controller icon preparation crawl
# (the AES-XTS, inflate, hashing, LZ4 and texel loops). Only these closures are optimized; the runtime keeps its debug codegen.
set(SOS_ANDROID_INSTALLER_OPT "-O2" CACHE STRING "Optimization flag of the installer sources (empty keeps the build type's)")
set(installer_sources
    android/native/game_import.cpp android/native/game_storage.cpp android/native/install_benchmark.cpp
    android/native/install_session.cpp
    launcher/boot_image.cpp launcher/crypto_openssl.cpp launcher/game_files.cpp launcher/game_install.cpp
    launcher/install_file_writer.cpp launcher/install_fs.cpp launcher/install_lock.cpp launcher/pkg_extract.cpp
    launcher/controller_icons.cpp launcher/icon_bundle.cpp)
if (SOS_ANDROID_INSTALLER_OPT)
    foreach (source IN LISTS installer_sources)
        set_property(SOURCE ${root}/${source} APPEND PROPERTY COMPILE_OPTIONS ${SOS_ANDROID_INSTALLER_OPT})
    endforeach()
endif()
message(STATUS "Android installer sources: '${SOS_ANDROID_INSTALLER_OPT}' (build type ${CMAKE_BUILD_TYPE})")

# libSceFont: the pinned FreeType of android/deps.txt and the same built-in fonts as the desktop loader.
if (NOT EXISTS "${root}/third_party/freetype/CMakeLists.txt")
    message(FATAL_ERROR "third_party/freetype is missing; tools/build-android.ps1 fetches it (android/deps.txt)")
endif()
foreach (option FT_DISABLE_ZLIB FT_DISABLE_BZIP2 FT_DISABLE_PNG FT_DISABLE_HARFBUZZ FT_DISABLE_BROTLI)
    set(${option} ON CACHE BOOL "" FORCE)
endforeach()
set(BUILD_SHARED_LIBS OFF)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
add_subdirectory(${root}/third_party/freetype ${CMAKE_CURRENT_BINARY_DIR}/freetype EXCLUDE_FROM_ALL)
unset(CMAKE_POLICY_VERSION_MINIMUM)
target_compile_options(freetype PRIVATE -O2)
set(noto ${root}/third_party/fonts)
set_source_files_properties(${root}/src/runtime_font.c PROPERTIES
    COMPILE_DEFINITIONS "SOS_NOTO_SANS_PATH=\"${noto}/NotoSans-Regular.ttf\";SOS_NOTO_SANS_TC_PATH=\"${noto}/NotoSansTC-Regular.otf\""
    OBJECT_DEPENDS "${noto}/NotoSans-Regular.ttf;${noto}/NotoSansTC-Regular.otf")

# ATRAC9 decoding for libSceAjm, as the desktop (third_party/LibAtrac9 of gpu/deps.txt).
set(atrac9 ${root}/third_party/LibAtrac9/C/src)
if (NOT EXISTS "${atrac9}/libatrac9.h")
    message(FATAL_ERROR "third_party/LibAtrac9 is missing; tools/build-android.ps1 -Gpu fetches it (gpu/deps.txt)")
endif()
file(GLOB atrac9_sources CONFIGURE_DEPENDS ${atrac9}/*.c)
add_library(sos_atrac9_android STATIC ${atrac9_sources})
target_include_directories(sos_atrac9_android PUBLIC ${atrac9})
target_compile_options(sos_atrac9_android PRIVATE -w -O2)
set_target_properties(sos_atrac9_android PROPERTIES POSITION_INDEPENDENT_CODE ON)

# launcher/crypto.h through crypto_openssl.cpp and the online TLS client, as on Linux: OpenSSL's static libcrypto and
# libssl for this ABI. Linked privately (--exclude-libs) so they never resolve against the platform's copies.
set(SOS_OPENSSL_DIR "" CACHE PATH "OpenSSL tree with libcrypto.a and libssl.a for this ABI (tools/build-android.ps1)")
foreach (required libcrypto.a libssl.a include/openssl/opensslv.h include/openssl/ssl.h)
    if (NOT EXISTS "${SOS_OPENSSL_DIR}/${required}")
        message(FATAL_ERROR "no OpenSSL ${required} for ${ANDROID_ABI} in '${SOS_OPENSSL_DIR}'; tools/build-android.ps1 builds it")
    endif()
endforeach()
add_library(sos_openssl_crypto STATIC IMPORTED)
set_target_properties(sos_openssl_crypto PROPERTIES IMPORTED_LOCATION "${SOS_OPENSSL_DIR}/libcrypto.a"
    INTERFACE_INCLUDE_DIRECTORIES "${SOS_OPENSSL_DIR}/include")
add_library(sos_openssl_ssl STATIC IMPORTED)
set_target_properties(sos_openssl_ssl PROPERTIES IMPORTED_LOCATION "${SOS_OPENSSL_DIR}/libssl.a"
    INTERFACE_INCLUDE_DIRECTORIES "${SOS_OPENSSL_DIR}/include" INTERFACE_LINK_LIBRARIES sos_openssl_crypto)
# 16 KiB ELF segment alignment: required for Android 15+ devices with 16 KiB pages.
target_link_options(sos_android PRIVATE -Wl,-z,max-page-size=16384 -Wl,--no-undefined -Wl,--exclude-libs,ALL
    -Wl,--error-limit=0)
target_link_libraries(sos_android PRIVATE sos_openssl_ssl sos_openssl_crypto sos_atrac9_android freetype aaudio android
    log dl m z EGL GLESv3)

if (ANDROID_ABI STREQUAL "arm64-v8a" AND SOS_FEX_BUILD_DIR)
    if (NOT EXISTS "${SOS_FEX_SOURCE_DIR}/FEXCore/include/FEXCore/Core/Context.h")
        message(FATAL_ERROR "SOS_FEX_SOURCE_DIR does not hold a FEX source tree: ${SOS_FEX_SOURCE_DIR}")
    endif()
    set(fex_libs
        FEXCore/Source/libFEXCore.a
        Source/Common/libCommon.a
        Source/Tools/CommonTools/libCommonTools.a
        FEXCore/Source/libJemallocLibs.a
        Source/Common/cpp-optparse/libcpp-optparse.a
        External/tiny-json/libtiny-json.a
        FEXCore/Source/libFEXCore_Base.a
        External/fmt/libfmt.a
        External/xxhash/cmake_unofficial/libxxhash.a
        External/cephes/libcephes_128bit.a
        External/SoftFloat-3e/libsoftfloat_3e.a
        External/rpmalloc/librpmalloc.a)
    if (SOS_FEX_FINGERPRINT)
        set(fex_fingerprint_file "${SOS_FEX_BUILD_DIR}/dcp-fex-build.txt")
        if (NOT EXISTS "${fex_fingerprint_file}")
            message(FATAL_ERROR "${SOS_FEX_BUILD_DIR} has no dcp-fex-build.txt; run tools/build-android.ps1 -Fex")
        endif()
        file(STRINGS "${fex_fingerprint_file}" fex_fingerprint_line REGEX "^fingerprint=")
        if (NOT fex_fingerprint_line STREQUAL "fingerprint=${SOS_FEX_FINGERPRINT}")
            message(FATAL_ERROR "FEXCore build directory was made with another toolchain, flags or patches (${fex_fingerprint_line}, expected fingerprint=${SOS_FEX_FINGERPRINT}); run tools/build-android.ps1 -Fex")
        endif()
    endif()
    set(fex_paths "")
    foreach (lib IN LISTS fex_libs)
        if (NOT EXISTS "${SOS_FEX_BUILD_DIR}/${lib}")
            message(FATAL_ERROR "FEXCore build incomplete, missing ${lib}; run tools/build-android.ps1 -Fex")
        endif()
        list(APPEND fex_paths "${SOS_FEX_BUILD_DIR}/${lib}")
    endforeach()
    target_sources(sos_android PRIVATE ${root}/src/guest_cpu_fex.cpp)
    set(fex_src ${SOS_FEX_SOURCE_DIR})
    set(fex_bin ${SOS_FEX_BUILD_DIR})
    # System headers: FEX's own warnings are not ours to fix, ours stay at -Wall -Wextra.
    include(${CMAKE_CURRENT_SOURCE_DIR}/fex_includes.cmake)
    dcp_fex_system_includes(sos_android "${fex_src}" "${fex_bin}")
    set_property(SOURCE ${root}/src/guest_cpu_fex.cpp APPEND PROPERTY COMPILE_OPTIONS
        "-ffile-prefix-map=${fex_src}/=fex/" "-ffile-prefix-map=${fex_bin}/=fex-build/")
    set_source_files_properties(${root}/src/guest_cpu_fex.cpp PROPERTIES
        COMPILE_DEFINITIONS "ARCHITECTURE_arm64=1;FEXCORE_HAS_PRESERVE_ALL_ATTR=1;FEXCORE_PRESERVE_ALL_ATTR=__attribute__((preserve_all));FEX_HAS_PRESERVE_ALL_ATTR=1;FEX_PRESERVE_ALL_ATTR=__attribute__((preserve_all));FEX_DISABLE_TELEMETRY=1")
    target_link_libraries(sos_android PRIVATE -Wl,--start-group ${fex_paths} -Wl,--end-group atomic)
    if (SOS_FEX_COMMIT)
        target_compile_definitions(sos_android PRIVATE SOS_FEX_COMMIT="${SOS_FEX_COMMIT}")
    endif()
    message(STATUS "Android guest CPU: FEXCore ${SOS_FEX_COMMIT} from ${SOS_FEX_BUILD_DIR}")
elseif (ANDROID_ABI STREQUAL "x86_64")
    # x86-64 development package: guest routines run natively on the host CPU; FEXCore is never linked.
    target_sources(sos_android PRIVATE ${root}/src/guest_cpu_native.c)
    message(STATUS "Android guest CPU: native (x86_64 development ABI)")
else()
    target_sources(sos_android PRIVATE ${root}/src/guest_cpu_none.c)
    message(STATUS "Android guest CPU: none (FEXCore not built; tools/build-android.ps1 -Fex)")
endif()

set(SOS_ADRENOTOOLS_SOURCE_DIR "" CACHE PATH "libadrenotools source tree at the pinned commit (tools/build-android.ps1 -Gpu)")
set(SOS_ADRENOTOOLS_BUILD_DIR "" CACHE PATH "libadrenotools build directory (tools/build-android.ps1 -Gpu)")
if (SOS_ADRENOTOOLS_BUILD_DIR AND ANDROID_ABI STREQUAL "arm64-v8a")
    set(adrenotools_libs ${SOS_ADRENOTOOLS_BUILD_DIR}/libadrenotools.a
        ${SOS_ADRENOTOOLS_BUILD_DIR}/lib/linkernsbypass/liblinkernsbypass.a)
    foreach (lib IN LISTS adrenotools_libs)
        if (NOT EXISTS "${lib}")
            message(FATAL_ERROR "libadrenotools build incomplete, missing ${lib}; run tools/build-android.ps1 -Gpu")
        endif()
    endforeach()
    target_include_directories(sos_android SYSTEM PRIVATE ${SOS_ADRENOTOOLS_SOURCE_DIR}/include
        ${SOS_ADRENOTOOLS_SOURCE_DIR}/src)
    target_compile_definitions(sos_android PRIVATE SOS_ADRENOTOOLS=1)
    target_link_libraries(sos_android PRIVATE ${adrenotools_libs})
    message(STATUS "Android Vulkan drivers: system and Turnip through libadrenotools (${SOS_ADRENOTOOLS_BUILD_DIR})")
else()
    message(STATUS "Android Vulkan drivers: system only (no libadrenotools)")
endif()

include(${CMAKE_CURRENT_SOURCE_DIR}/gpu.cmake)
