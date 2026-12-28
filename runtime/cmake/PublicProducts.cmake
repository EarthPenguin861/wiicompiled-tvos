# Public WiiCompiled product graph.
#
# The translator owns the translated build graph. Mario Kart's profile-neutral
# functions are compiled once into mkw_base_shared; only callers whose direct
# ABI differs between profiles receive small base/RR variants.

# Per-game data the runtime reads but does not own. Kept out of the runtime
# library so that library stays game-independent (and can be precompiled).
set(MKW_GAME_DATA_SOURCES "")
set(DATA_INIT_FILE "${MKW_RUNTIME_SOURCE_DIR}/../generated/data_sections_init.cpp")
set(DATA_INIT_BLOB_ASM "${MKW_RUNTIME_SOURCE_DIR}/../generated/data_sections_init_blobs.S")
if(EXISTS "${DATA_INIT_FILE}")
    list(APPEND MKW_GAME_DATA_SOURCES "${DATA_INIT_FILE}")
endif()
# Crash-report symbolization table emitted by generate-data-init. The stub
# (deliberately outside the globbed src/ tree so it is never picked up twice)
# keeps link succeeding when the generated table has not been produced yet.
set(GUEST_SYMBOL_TABLE_FILE "${MKW_RUNTIME_SOURCE_DIR}/../generated/guest_symbol_table.cpp")
if(EXISTS "${GUEST_SYMBOL_TABLE_FILE}")
    list(APPEND MKW_GAME_DATA_SOURCES "${GUEST_SYMBOL_TABLE_FILE}")
else()
    list(APPEND MKW_GAME_DATA_SOURCES "${MKW_RUNTIME_SOURCE_DIR}/cmake/guest_symbol_table_stub.cpp")
endif()
if(EXISTS "${DATA_INIT_BLOB_ASM}")
    enable_language(ASM)
    set_source_files_properties("${DATA_INIT_BLOB_ASM}" PROPERTIES LANGUAGE ASM SKIP_UNITY_BUILD_INCLUSION ON)
    list(APPEND MKW_GAME_DATA_SOURCES "${DATA_INIT_BLOB_ASM}")
endif()
# Runtime glue that depends on generated/ headers (e.g. RuntimeConfig.h).
file(GLOB MKW_GAME_GLUE_SOURCES CONFIGURE_DEPENDS "${MKW_RUNTIME_SOURCE_DIR}/game/*.cpp")
list(APPEND MKW_GAME_DATA_SOURCES ${MKW_GAME_GLUE_SOURCES})

if(MKW_PLATFORM_MACOS)
    find_library(MKW_IOKIT_FRAMEWORK IOKit REQUIRED)
    find_library(MKW_COREFOUNDATION_FRAMEWORK CoreFoundation REQUIRED)
endif()

if(MKW_PLATFORM_TVOS)
    # The Objective-C++ runtime sources (AVAudioSession, Objective-C exceptions, the Siri Remote's
    # GameController state). They are kept out of
    # mkw_runtime_common so the runtime's C++ unity batches and precompiled
    # header never have to be generated for Objective-C++.
    add_library(mkw_tvos_objc STATIC
        "${MKW_RUNTIME_SOURCE_DIR}/src/platform/tvos/external_audio_tvos.mm"
        "${MKW_RUNTIME_SOURCE_DIR}/src/platform/tvos/objc_exception_tvos.mm"
        "${MKW_RUNTIME_SOURCE_DIR}/src/platform/tvos/siri_remote_tvos.mm")
    target_include_directories(mkw_tvos_objc PRIVATE "${MKW_RUNTIME_SOURCE_DIR}/include")
    target_compile_features(mkw_tvos_objc PRIVATE cxx_std_17)
    target_compile_options(mkw_tvos_objc PRIVATE -fobjc-arc -O2 -w)
    set_target_properties(mkw_tvos_objc PROPERTIES UNITY_BUILD OFF)

    # Values shared by every product's Info.plist.
    if(CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
        set(MKW_TVOS_PLIST_SUPPORTED_PLATFORM "AppleTVSimulator")
        set(MKW_TVOS_PLIST_DT_PLATFORM "appletvsimulator")
    else()
        set(MKW_TVOS_PLIST_SUPPORTED_PLATFORM "AppleTVOS")
        set(MKW_TVOS_PLIST_DT_PLATFORM "appletvos")
    endif()
    set(MKW_TVOS_PLIST_MINIMUM_OS "${CMAKE_OSX_DEPLOYMENT_TARGET}")
    # CFBundleShortVersionString must be one to three dot-separated integers.
    if(MKW_SETUP_VERSION MATCHES "^([0-9]+(\\.[0-9]+)?(\\.[0-9]+)?)")
        set(MKW_TVOS_PLIST_SHORT_VERSION "${CMAKE_MATCH_1}")
    else()
        set(MKW_TVOS_PLIST_SHORT_VERSION "1.0")
    endif()
endif()

# Turns a product into an Apple TV application bundle: Info.plist, the
# Objective-C++ runtime object and the frameworks the runtime calls directly
# (SDL3's static target already carries UIKit, GameController, Metal and the
# rest). The bundle is flat on tvOS, so the resources mkw_configure_product
# copies to $<TARGET_FILE_DIR> land in the bundle root beside the executable,
# exactly where RuntimeConfigFile::ExecutableDirectory() looks for them.
function(mkw_configure_tvos_bundle target display_name bundle_identifier)
    set(MKW_TVOS_PLIST_EXECUTABLE "${target}")
    set(MKW_TVOS_PLIST_DISPLAY_NAME "${display_name}")
    set(MKW_TVOS_PLIST_IDENTIFIER "${bundle_identifier}")
    set(_plist "${CMAKE_BINARY_DIR}/tvos/${target}-Info.plist")
    configure_file("${MKW_RUNTIME_SOURCE_DIR}/resources/tvos/Info.plist.in" "${_plist}" @ONLY)
    set_target_properties(${target} PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_INFO_PLIST "${_plist}"
        MACOSX_BUNDLE_GUI_IDENTIFIER "${bundle_identifier}"
        MACOSX_BUNDLE_BUNDLE_NAME "${display_name}"
        XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "${bundle_identifier}")
    target_link_libraries(${target} PRIVATE mkw_tvos_objc "-framework AVFoundation" "-framework Foundation")
endfunction()

# Keep SLP opt-in until Apple TV tests cover guest-visible FP results with the
# runtime's FPCR flush-to-zero mode and NaN-sensitive operations.
if(MKW_PLATFORM_TVOS)
    option(MKW_TVOS_TRANSLATED_SLP "Enable experimental SLP for translated tvOS code" OFF)
endif()
if(MKW_PLATFORM_TVOS AND MKW_TVOS_TRANSLATED_SLP)
    set(MKW_TRANSLATED_SLP_OPTION -fslp-vectorize)
else()
    set(MKW_TRANSLATED_SLP_OPTION -fno-slp-vectorize)
endif()

# Profile-guided optimization of the game code on tvOS (README.md): empty for off,
# "generate" for a build that counts which code runs (Launcher/tvos/build-tvos.command --pgo-generate),
# or the path of a merged .profdata to optimize with (--pgo-use). It covers the translated game code
# and the runtime; Aurora, Dawn and SDL are unchanged.
if(MKW_PLATFORM_TVOS)
    set(MKW_TVOS_PGO "" CACHE STRING
        "Profile-guided optimization of the tvOS game code: empty (off), generate, or a .profdata path")
endif()
set(MKW_PGO_COMPILE_OPTIONS "")
set(MKW_PGO_GENERATE OFF)
if(MKW_PLATFORM_TVOS AND MKW_TVOS_PGO STREQUAL "generate")
    set(MKW_PGO_GENERATE ON)
    set(MKW_PGO_COMPILE_OPTIONS -fprofile-instr-generate)
elseif(MKW_PLATFORM_TVOS AND NOT MKW_TVOS_PGO STREQUAL "")
    if(NOT EXISTS "${MKW_TVOS_PGO}")
        message(FATAL_ERROR "MKW_TVOS_PGO names no profile: ${MKW_TVOS_PGO}")
    endif()
    # A profile from slightly different code still helps; functions it does not match are
    # compiled as without one.
    # The profile's hash in the command line makes Ninja recompile when the file is replaced in place.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${MKW_TVOS_PGO}")
    file(SHA256 "${MKW_TVOS_PGO}" MKW_PGO_PROFILE_HASH)
    string(SUBSTRING "${MKW_PGO_PROFILE_HASH}" 0 16 MKW_PGO_PROFILE_HASH)
    set(MKW_PGO_COMPILE_OPTIONS "-fprofile-instr-use=${MKW_TVOS_PGO}" -DMKW_PGO_PROFILE=0x${MKW_PGO_PROFILE_HASH}
        -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date -Wno-profile-instr-missing)
    message(STATUS "Profile-guided optimization with ${MKW_TVOS_PGO}")
endif()

# ThinLTO on tvOS (README.md): the translated game code and mkw_runtime_common are
# compiled to bitcode and optimized again when the executable links, so a small function in one shard
# or runtime file can be inlined into its callers in another. Aurora, Dawn, SDL, the Objective-C++
# platform files and the generated game data stay ordinary objects.
if(MKW_PLATFORM_TVOS)
    option(MKW_TVOS_THIN_LTO "Optimize the tvOS game code and runtime across files with ThinLTO" OFF)
endif()
set(MKW_LTO_COMPILE_OPTIONS "")
set(MKW_LTO_LINK_OPTIONS "")
if(MKW_PLATFORM_TVOS AND MKW_TVOS_THIN_LTO)
    # The link-time optimizer runs SLP vectorization whatever the compile flags said, so ThinLTO is
    # only offered together with the translated-code SLP setting it would otherwise override.
    if(NOT MKW_TVOS_TRANSLATED_SLP)
        message(FATAL_ERROR "MKW_TVOS_THIN_LTO needs MKW_TVOS_TRANSLATED_SLP=ON (build-tvos.command --translated-slp)")
    endif()
    set(MKW_LTO_COMPILE_OPTIONS -flto=thin)
    # Code generation for the bitcode happens in the link: the linker's optimizer defaults to -O3
    # (slower on the Apple TV HD than the -O2 the code is compiled with), the translated code's
    # hot/cold splitting is a backend option, and two backend threads keep the link within a 7 GB
    # CI runner.
    set(MKW_LTO_LINK_OPTIONS -flto=thin "LINKER:-mllvm,-O2" "LINKER:-mllvm,-hot-cold-split=true"
        "LINKER:-mllvm,-threads=2")
endif()

function(mkw_apply_translated_compile_options target)
    target_compile_options(${target} PRIVATE
        -O2 ${MKW_TRANSLATED_PPC_FP_OPTIONS} ${MKW_TRANSLATED_SLP_OPTION} -mllvm -hot-cold-split=true -w -pipe
        ${MKW_PGO_COMPILE_OPTIONS} ${MKW_LTO_COMPILE_OPTIONS})
endfunction()

# Translated shard TUs are the memory-hungry compiles; everything else in the build is
# comparatively small. A dedicated Ninja job pool caps how many of them run at once so the
# global parallelism can use every core for the cheap TUs without the memory ceiling being a
# guess. The pool depth is per-machine (derived from installed RAM by LocalBuild.ps1) and is
# deliberately not part of the canonical flag set: it changes scheduling, never output bytes.
if(MKW_TRANSLATED_COMPILE_JOBS GREATER 0)
    set_property(GLOBAL APPEND PROPERTY JOB_POOLS "mkw_translated=${MKW_TRANSLATED_COMPILE_JOBS}")
endif()

function(mkw_bound_translated_compiles target)
    if(MKW_TRANSLATED_COMPILE_JOBS GREATER 0)
        set_property(TARGET ${target} PROPERTY JOB_POOL_COMPILE mkw_translated)
    endif()
endfunction()

# The region the translator built for; translated code and runtime/game bind addresses to it.
if(NOT DEFINED MKW_TRANSLATED_GUEST_REGION)
    message(FATAL_ERROR "The translator shard manifest names no guest region; re-run emit-build-shards.")
endif()

function(mkw_configure_translated_target target)
    mkw_configure_object_target(${target})
    target_compile_definitions(${target} PRIVATE MKW_TRANSLATED_GUEST_REGION=${MKW_TRANSLATED_GUEST_REGION})
    mkw_apply_translated_compile_options(${target})
    mkw_bound_translated_compiles(${target})
endfunction()

mkw_select_runtime_provider()
if(MKW_RUNTIME_USE_PREBUILT)
    mkw_import_prebuilt_runtime(mkw_runtime_prebuilt "${MKW_NP_RUNTIME_ARCHIVE_PATH}")
    # A replacement archive can carry an older mtime than the last link, so relink on fingerprint change.
    set(MKW_RUNTIME_PREBUILT_STAMP "${CMAKE_BINARY_DIR}/mkw_runtime_prebuilt.stamp")
    file(CONFIGURE OUTPUT "${MKW_RUNTIME_PREBUILT_STAMP}" CONTENT "${MKW_NP_RUNTIME_FINGERPRINT}\n")
else()
    mkw_add_runtime_library(mkw_runtime_common OBJECT ${SOURCES})
    if(MKW_PGO_COMPILE_OPTIONS OR MKW_LTO_COMPILE_OPTIONS)
        target_compile_options(mkw_runtime_common PRIVATE ${MKW_PGO_COMPILE_OPTIONS} ${MKW_LTO_COMPILE_OPTIONS})
    endif()
    if(MKW_PGO_GENERATE)
        # Lets runtime/src/platform/tvos/pgo_profile_tvos.cpp write the counters mid-race.
        target_compile_definitions(mkw_runtime_common PRIVATE MKW_PGO_GENERATE=1)
    endif()
endif()

add_library(mkw_game_data OBJECT ${MKW_GAME_DATA_SOURCES})
mkw_configure_object_target(mkw_game_data)
target_compile_features(mkw_game_data PRIVATE cxx_std_20)
target_compile_definitions(mkw_game_data PRIVATE
    MKW_TRANSLATED_GUEST_REGION=${MKW_TRANSLATED_GUEST_REGION}
    SDL_MAIN_HANDLED
    _DISABLE_STRING_ANNOTATION _DISABLE_VECTOR_ANNOTATION)
if(MKW_SETUP_VERSION)
    set_property(SOURCE "${MKW_RUNTIME_SOURCE_DIR}/game/setup_version.cpp" APPEND PROPERTY
        COMPILE_DEFINITIONS "MKW_SETUP_VERSION=\"${MKW_SETUP_VERSION}\"")
endif()
mkw_runtime_link_dependencies(mkw_game_data PRIVATE)
set_target_properties(mkw_game_data PROPERTIES UNITY_BUILD OFF)
mkw_apply_common_compile_options(mkw_game_data)

# Host ISA guard deliberately keeps the plain baseline ISA and checks the
# selected x86 profile before optional instructions can execute. AArch64 has
# no equivalent optional ISA floor to probe: NEON/FMA are architectural
# requirements.
if(MKW_HOST_IS_X86_64)
    add_library(mkw_cpu_baseline OBJECT "${MKW_CPU_BASELINE_SOURCE}")
    target_compile_features(mkw_cpu_baseline PRIVATE cxx_std_17)
    set_target_properties(mkw_cpu_baseline PROPERTIES UNITY_BUILD OFF)
    target_compile_options(mkw_cpu_baseline PRIVATE -w)
    if(MKW_X86_CPU_PROFILE STREQUAL "v2")
        target_compile_definitions(mkw_cpu_baseline PRIVATE MKW_X86_CPU_PROFILE_V2=1)
    endif()
endif()

if(NOT MKW_BASE_COMMON_SHARDS)
    message(FATAL_ERROR "Translator build graph contains no shared base shards")
endif()

# Translated code compiles against the guest ABI surface only, so runtime
# implementation edits do not invalidate its PCH.
set(MKW_TRANSLATED_PCH "${MKW_RUNTIME_SOURCE_DIR}/include/guest_abi/guest_abi_pch.h")
if(NOT EXISTS "${MKW_TRANSLATED_PCH}")
    set(MKW_TRANSLATED_PCH "${MKW_RUNTIME_SOURCE_DIR}/include/mkw_pch.h")
endif()

add_library(mkw_base_shared STATIC ${MKW_BASE_COMMON_SHARDS})
mkw_configure_translated_target(mkw_base_shared)
target_precompile_headers(mkw_base_shared PRIVATE "${MKW_TRANSLATED_PCH}")

# Registration and indirect-dispatch tables are translator output too; they
# compile with the translated configuration rather than inside the products.
add_library(mkw_base_registration OBJECT ${MKW_BASE_REGISTRATION_SOURCES})
mkw_configure_translated_target(mkw_base_registration)
target_precompile_headers(mkw_base_registration REUSE_FROM mkw_base_shared)

if(MKW_BASE_PORTABLE_SENSITIVE_SHARDS)
    add_library(mkw_base_sensitive OBJECT ${MKW_BASE_PORTABLE_SENSITIVE_SHARDS})
    mkw_configure_translated_target(mkw_base_sensitive)
    target_precompile_headers(mkw_base_sensitive REUSE_FROM mkw_base_shared)
endif()

if(MKW_HAVE_RETRO_REWIND)
    if(MKW_RETRO_PORTABLE_SENSITIVE_SHARDS)
        add_library(mkw_retro_sensitive OBJECT ${MKW_RETRO_PORTABLE_SENSITIVE_SHARDS})
        mkw_configure_translated_target(mkw_retro_sensitive)
        target_precompile_headers(mkw_retro_sensitive REUSE_FROM mkw_base_shared)
    endif()

    set(MKW_RETRO_TRANSLATED_SOURCES ${MKW_RETRO_MOD_SHARDS} ${MKW_RETRO_EXTRA_SOURCES})
    set(MKW_RETRO_BLOB_OBJECTS)
    foreach(source IN LISTS MKW_RETRO_EXTRA_SOURCES)
        if(source MATCHES "\\.S$")
            enable_language(ASM)
            set_source_files_properties("${source}" PROPERTIES LANGUAGE ASM SKIP_PRECOMPILE_HEADERS ON)
        endif()
    endforeach()
    # mod_data_patches (MKW_RETRO_EXTRA_SOURCES) calls runtime APIs directly; it
    # keeps the full runtime include path this target already has.
    add_library(mkw_retro_rewind_functions OBJECT ${MKW_RETRO_TRANSLATED_SOURCES})
    mkw_configure_translated_target(mkw_retro_rewind_functions)
    target_precompile_headers(mkw_retro_rewind_functions REUSE_FROM mkw_base_shared)

    add_library(mkw_retro_registration OBJECT ${MKW_RETRO_REGISTRATION_SOURCES})
    mkw_configure_translated_target(mkw_retro_registration)
    target_precompile_headers(mkw_retro_registration REUSE_FROM mkw_base_shared)
endif()

function(mkw_configure_product target)
    if(TARGET mkw_runtime_common)
        target_sources(${target} PRIVATE $<TARGET_OBJECTS:mkw_runtime_common>)
    else()
        # Natives self-register from static constructors, so every archive
        # member must be kept. Listed before mkw_base_shared so single-pass
        # linkers resolve the runtime's references to translated functions.
        target_link_libraries(${target} PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,mkw_runtime_prebuilt>")
        set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${MKW_RUNTIME_PREBUILT_STAMP}")
    endif()
    target_sources(${target} PRIVATE $<TARGET_OBJECTS:mkw_game_data>)
    # Startup CPU check. Must stay a separate object library so it keeps the
    # plain baseline ISA while everything around it is built for x86-64-v3.
    if(MKW_HOST_IS_X86_64)
        target_sources(${target} PRIVATE $<TARGET_OBJECTS:mkw_cpu_baseline>)
    endif()
    target_include_directories(${target} PRIVATE
        "${MKW_RUNTIME_SOURCE_DIR}/include"
        "${MKW_RUNTIME_SOURCE_DIR}/src"
        # Workspace root, so translator output is spelled "generated/<x>.h"
        # instead of a ../ chain whose depth depends on the includer.
        "${MKW_RUNTIME_SOURCE_DIR}/.."
        "${MKW_AURORA_DIR}/include")
    target_compile_definitions(${target} PRIVATE
        SDL_MAIN_HANDLED _DISABLE_STRING_ANNOTATION _DISABLE_VECTOR_ANNOTATION TARGET_PC)
    target_compile_features(${target} PRIVATE cxx_std_20)
    mkw_apply_common_compile_options(${target})
    target_link_libraries(${target} PRIVATE
        mkw_platform mkw_base_shared mkw::pugixml mkw::toml11 mkw::cryptopp mkw::mbedtls)

    target_link_libraries(${target} PRIVATE
        aurora::gx aurora::pad aurora::si aurora::vi aurora::mtx)
    if(MKW_PLATFORM_MACOS)
        target_link_libraries(${target} PRIVATE
            "${MKW_IOKIT_FRAMEWORK}" "${MKW_COREFOUNDATION_FRAMEWORK}" "${MKW_COREAUDIO_FRAMEWORK}")
        target_link_options(${target} PRIVATE
            "LINKER:-U,_OBJC_CLASS_$_MTLLogStateDescriptor")
    endif()
    if(EXISTS "${MKW_AURORA_DIR}/cmake/AuroraCopyRuntimeDLLs.cmake")
        include("${MKW_AURORA_DIR}/cmake/AuroraCopyRuntimeDLLs.cmake")
        aurora_copy_runtime_dlls(${target})
    endif()
    if(TARGET sqlite3)
        get_target_property(MKW_SQLITE_TARGET_TYPE sqlite3 TYPE)
    endif()
    if(TARGET sqlite3 AND
       (MKW_SQLITE_TARGET_TYPE STREQUAL "SHARED_LIBRARY" OR
        MKW_SQLITE_TARGET_TYPE STREQUAL "MODULE_LIBRARY"))
        add_custom_command(TARGET ${target} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:sqlite3> $<TARGET_FILE_DIR:${target}> VERBATIM)
    endif()

    if(MKW_PLATFORM_WINDOWS)
        target_link_libraries(${target} PRIVATE
            dbghelp user32 winmm ws2_32 iphlpapi secur32 crypt32 windowsapp bthprops)

        set_target_properties(${target} PROPERTIES WIN32_EXECUTABLE TRUE)
    elseif(MKW_PLATFORM_LINUX OR MKW_PLATFORM_MACOS_X86_64)
        # mkw_runtime_common is an OBJECT library: WiiCompiled/RetroRewind only pull in its .o
        # files via $<TARGET_OBJECTS:>, which does not propagate mkw_runtime_common's own
        # target_link_libraries (object libraries don't carry usage requirements to a consumer
        # that isn't itself linked against as a target). fiber_manager.cpp's co_* calls live in
        # those objects, so the actual executable link needs mkw::libco directly, same as it
        # needs it independently of that first `if(WIN32)` branch above. ${CMAKE_DL_LIBS} is
        # here for the same reason: music_attenuation.cpp's dlopen(libdbus-1) lives in those
        # objects (empty string on glibc >= 2.34, where dl* is in libc).
        target_link_libraries(${target} PRIVATE mkw::libco ${CMAKE_DL_LIBS})
    endif()
    if(MKW_PLATFORM_WINDOWS)
        foreach(runtime_dll libc++.dll libunwind.dll)
            execute_process(
                COMMAND "${CMAKE_CXX_COMPILER}" "--print-file-name=${runtime_dll}"
                OUTPUT_VARIABLE runtime_dll_path
                OUTPUT_STRIP_TRAILING_WHITESPACE)
            if(NOT EXISTS "${runtime_dll_path}")
                get_filename_component(mkw_compiler_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
                set(runtime_dll_path "${mkw_compiler_bin}/${runtime_dll}")
            endif()
            if(NOT EXISTS "${runtime_dll_path}")
                message(FATAL_ERROR "llvm-mingw runtime DLL not found: ${runtime_dll}")
            endif()
            add_custom_command(TARGET ${target} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${runtime_dll_path}" $<TARGET_FILE_DIR:${target}> VERBATIM)
        endforeach()
    endif()

    set(MKW_WII_BOOTSTRAP_SOURCE_DIR "${MKW_RUNTIME_SOURCE_DIR}/assets/wii")
    if(NOT EXISTS "${MKW_WII_BOOTSTRAP_SOURCE_DIR}/shared2/wc24")
        message(FATAL_ERROR "Missing Wii first-run bootstrap payload: ${MKW_WII_BOOTSTRAP_SOURCE_DIR}")
    endif()
    add_custom_command(TARGET ${target} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${MKW_WII_BOOTSTRAP_SOURCE_DIR}" "$<TARGET_FILE_DIR:${target}>/wii_bootstrap" VERBATIM)

    set(MKW_DSP_COEFFICIENT_ROM "${MKW_RUNTIME_SOURCE_DIR}/assets/dsp/dsp_coef.bin")
    if(NOT EXISTS "${MKW_DSP_COEFFICIENT_ROM}")
        message(FATAL_ERROR "Missing Wii DSP coefficient ROM: ${MKW_DSP_COEFFICIENT_ROM}")
    endif()
    file(SHA256 "${MKW_DSP_COEFFICIENT_ROM}" MKW_DSP_COEFFICIENT_ROM_SHA256)
    if(NOT MKW_DSP_COEFFICIENT_ROM_SHA256 STREQUAL
       "d7741279c2e8ec5c5fb318f8fbdd6de6bf583520d288e836a5383233a4238179")
        message(FATAL_ERROR "Wii DSP coefficient ROM hash mismatch: ${MKW_DSP_COEFFICIENT_ROM_SHA256}")
    endif()
    add_custom_command(TARGET ${target} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${MKW_DSP_COEFFICIENT_ROM}" "$<TARGET_FILE_DIR:${target}>/dsp_coef.bin" VERBATIM)

    # Aurora imports this portable recipe database into each user's writable
    # pipeline cache. Keep the upstream filename so its default resourcesPath
    # lookup works without application-specific configuration.
    set(MKW_INITIAL_PIPELINE_CACHE
        "${MKW_RUNTIME_SOURCE_DIR}/assets/pipeline/initial_pipeline_cache.db")
    if(NOT EXISTS "${MKW_INITIAL_PIPELINE_CACHE}")
        message(FATAL_ERROR "Missing transferable Aurora pipeline cache: ${MKW_INITIAL_PIPELINE_CACHE}")
    endif()
    add_custom_command(TARGET ${target} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${MKW_INITIAL_PIPELINE_CACHE}"
        "$<TARGET_FILE_DIR:${target}>/initial_pipeline_cache.db" VERBATIM)

    # The controller page the Apple TV serves to a phone paired from the settings bar
    # (src/platform/tvos/phone_server_tvos.cpp reads phone_remote/index.html beside the executable).
    if(MKW_PLATFORM_TVOS AND EXISTS "${MKW_RUNTIME_SOURCE_DIR}/resources/phone_remote/index.html")
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${target}>/phone_remote"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${MKW_RUNTIME_SOURCE_DIR}/resources/phone_remote/index.html"
                "$<TARGET_FILE_DIR:${target}>/phone_remote/index.html")
    endif()

    # Non-Windows TLS (runtime/src/hle/net/network_ssl.cpp's mbed TLS path) needs a trusted root
    # CA bundle to verify server certificates against - Windows gets this for free from the OS via
    # Schannel, mbed TLS does not ship one itself. Not SHA256-pinned like the DSP ROM above: unlike
    # a fixed hardware ROM, this bundle is expected to be refreshed periodically as CAs rotate.
    # Windows gets its trust store from Schannel, so only the platforms that actually build the
    # mbed TLS path need the bundle beside the executable.
    if(NOT MKW_PLATFORM_WINDOWS)
        set(MKW_CA_CERTIFICATE_BUNDLE "${MKW_RUNTIME_SOURCE_DIR}/assets/certs/cacert.pem")
        if(NOT EXISTS "${MKW_CA_CERTIFICATE_BUNDLE}")
            message(FATAL_ERROR "Missing TLS root CA bundle: ${MKW_CA_CERTIFICATE_BUNDLE}")
        endif()
        add_custom_command(TARGET ${target} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${MKW_CA_CERTIFICATE_BUNDLE}" "$<TARGET_FILE_DIR:${target}>/cacert.pem" VERBATIM)
    endif()
endfunction()

if(MKW_PLATFORM_WINDOWS)
    enable_language(RC)
endif()

# Own object library so the products' C++ options never reach the resource compiler.
function(mkw_add_product_icon target)
    if(MKW_PLATFORM_WINDOWS)
        add_library(${target}_icon OBJECT "${MKW_RUNTIME_SOURCE_DIR}/resources/${target}.rc")
        target_sources(${target} PRIVATE $<TARGET_OBJECTS:${target}_icon>)
    endif()
endfunction()

add_executable(WiiCompiled "${MKW_BASE_PRODUCT_SOURCE}")
mkw_configure_product(WiiCompiled)
mkw_add_product_icon(WiiCompiled)
if(MKW_PLATFORM_TVOS)
    mkw_configure_tvos_bundle(WiiCompiled "WiiCompiled" "${MKW_TVOS_BUNDLE_IDENTIFIER}")
    if(MKW_PGO_GENERATE)
        # Links the profile runtime (libclang_rt.profile_tvos.a) that keeps the counters.
        target_link_options(WiiCompiled PRIVATE -fprofile-instr-generate)
    endif()
    if(MKW_LTO_LINK_OPTIONS)
        target_link_options(WiiCompiled PRIVATE ${MKW_LTO_LINK_OPTIONS})
    endif()
    # Lays out the functions a 2P race keeps busy next to each other (game thread first). Link layout
    # only; off because it measured ~1 ms per frame slower on the Apple TV HD (README.md).
    # Regenerate with Launcher/tvos/make-order-file.py from a sampling profile.
    option(MKW_TVOS_LINK_ORDER "Order the tvOS executable's hot functions from WiiCompiled.order" OFF)
    if(MKW_TVOS_LINK_ORDER)
        set(MKW_TVOS_ORDER_FILE "${MKW_RUNTIME_SOURCE_DIR}/src/platform/tvos/WiiCompiled.order")
        target_link_options(WiiCompiled PRIVATE "LINKER:-order_file,${MKW_TVOS_ORDER_FILE}")
        set_property(TARGET WiiCompiled APPEND PROPERTY LINK_DEPENDS "${MKW_TVOS_ORDER_FILE}")
    endif()
endif()
target_sources(WiiCompiled PRIVATE $<TARGET_OBJECTS:mkw_base_registration>)
target_precompile_headers(WiiCompiled PRIVATE
    "${MKW_RUNTIME_SOURCE_DIR}/include/mkw_pch.h")
if(TARGET mkw_base_sensitive)
    target_sources(WiiCompiled PRIVATE $<TARGET_OBJECTS:mkw_base_sensitive>)
endif()

if(MKW_HAVE_RETRO_REWIND)
    add_executable(RetroRewind "${MKW_RETRO_REWIND_PRODUCT_SOURCE}")
    mkw_configure_product(RetroRewind)
    mkw_add_product_icon(RetroRewind)
    if(MKW_PLATFORM_TVOS)
        # Builds, but the tvOS port only supports and documents the base game:
        # see README.md.
        mkw_configure_tvos_bundle(RetroRewind "Retro Rewind" "${MKW_TVOS_BUNDLE_IDENTIFIER}.retrorewind")
        if(MKW_PGO_GENERATE)
            target_link_options(RetroRewind PRIVATE -fprofile-instr-generate)
        endif()
        if(MKW_LTO_LINK_OPTIONS)
            target_link_options(RetroRewind PRIVATE ${MKW_LTO_LINK_OPTIONS})
        endif()
    endif()
    target_precompile_headers(RetroRewind REUSE_FROM WiiCompiled)
    target_sources(RetroRewind PRIVATE $<TARGET_OBJECTS:mkw_retro_registration>)
    if(TARGET mkw_retro_sensitive)
        target_sources(RetroRewind PRIVATE $<TARGET_OBJECTS:mkw_retro_sensitive>)
    endif()
    target_sources(RetroRewind PRIVATE $<TARGET_OBJECTS:mkw_retro_rewind_functions>)
    if(MKW_RETRO_BLOB_OBJECTS)
        target_sources(RetroRewind PRIVATE ${MKW_RETRO_BLOB_OBJECTS})
    endif()
    add_custom_target(mkw_release DEPENDS WiiCompiled RetroRewind)
else()
    add_custom_target(mkw_release DEPENDS WiiCompiled)
    message(STATUS "RetroRewind target disabled (run translate-mod and emit-build-shards)")
endif()

# mkw_runtime_common gets the same flags from mkw_add_runtime_library.
set(MKW_ALL_BUILD_TARGETS
    mkw_game_data mkw_base_shared mkw_base_registration mkw_base_sensitive mkw_retro_sensitive
    mkw_retro_rewind_functions mkw_retro_registration WiiCompiled RetroRewind)
foreach(target IN LISTS MKW_ALL_BUILD_TARGETS)
    if(TARGET ${target})
        mkw_apply_baseline_arch(${target})
    endif()
endforeach()
