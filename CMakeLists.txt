cmake_minimum_required(VERSION 3.25)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    if(APPLE)
        set(CMAKE_OSX_DEPLOYMENT_TARGET "14.0" CACHE STRING "Minimum macOS version")
    endif()
    project(nxmpeg VERSION 0.1.0 LANGUAGES CXX)
    include(CTest)
    option(NXMPEG_BUILD_NXPLAYER "Build the nxplayer macOS app" ${APPLE})
    if(NXMPEG_BUILD_NXPLAYER)
        enable_language(Swift)
    endif()
else()
    set(NXMPEG_BUILD_NXPLAYER_DEFAULT OFF)
    if(APPLE AND CMAKE_Swift_COMPILER)
        set(NXMPEG_BUILD_NXPLAYER_DEFAULT ON)
    endif()
    option(NXMPEG_BUILD_NXPLAYER "Build the nxplayer macOS app" ${NXMPEG_BUILD_NXPLAYER_DEFAULT})
endif()

set(NXMPEG_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/nxmpeg" CACHE PATH "Where nxmpeg libraries are written")
set(NXMPEG_PLUGIN_DIRECTORY "${NXMPEG_OUTPUT_DIRECTORY}/plugins" CACHE PATH "Where nxmpeg plugins are written")

if(APPLE)
    set(nxmpeg_library_rpath "@loader_path")
    set(nxmpeg_plugin_rpath "@loader_path/..;@loader_path/../../Frameworks")
else()
    set(nxmpeg_library_rpath "$ORIGIN")
    set(nxmpeg_plugin_rpath "$ORIGIN/..")
endif()

function(nxmpeg_library name)
    cmake_parse_arguments(arg "" "" "SOURCES;DEPENDS" ${ARGN})
    add_library(${name} SHARED ${arg_SOURCES})
    target_include_directories(${name} PUBLIC "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/src")
    target_compile_features(${name} PUBLIC cxx_std_20)
    if(arg_DEPENDS)
        target_link_libraries(${name} PUBLIC ${arg_DEPENDS})
    endif()
    set_target_properties(${name} PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY "$<1:${NXMPEG_OUTPUT_DIRECTORY}>"
        RUNTIME_OUTPUT_DIRECTORY "$<1:${NXMPEG_OUTPUT_DIRECTORY}>"
        INSTALL_NAME_DIR "@rpath"
        BUILD_WITH_INSTALL_NAME_DIR ON
        BUILD_RPATH "${nxmpeg_library_rpath}"
        VERSION ${PROJECT_VERSION}
        SOVERSION 0
        XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED "NO"
    )
endfunction()

function(nxmpeg_plugin library name)
    cmake_parse_arguments(arg "" "" "SOURCES" ${ARGN})
    set(target "lib${library}_${name}")
    add_library(${target} MODULE ${arg_SOURCES})
    target_link_libraries(${target} PRIVATE ${library})
    set_target_properties(${target} PROPERTIES
        PREFIX "lib"
        OUTPUT_NAME "${library}_${name}"
        SUFFIX ".so"
        LIBRARY_OUTPUT_DIRECTORY "$<1:${NXMPEG_PLUGIN_DIRECTORY}>"
        BUILD_RPATH "${nxmpeg_plugin_rpath}"
        XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED "NO"
    )
    set_property(GLOBAL APPEND PROPERTY NXMPEG_PLUGINS ${target})
endfunction()

nxmpeg_library(nxutil SOURCES
    src/libnxutil/error.cpp src/libnxutil/utils.cpp src/libnxutil/log.cpp src/libnxutil/frame.cpp src/libnxutil/plugin.cpp
    src/libnxutil/hwcontext.cpp src/libnxutil/hwcontext_videotoolbox.cpp)
target_link_libraries(nxutil PRIVATE ${CMAKE_DL_LIBS})
if(APPLE)
    target_link_libraries(nxutil PUBLIC "-framework CoreFoundation" "-framework CoreVideo")
endif()
nxmpeg_library(nxcodec SOURCES
    src/libnxcodec/codec_desc.cpp src/libnxcodec/allcodecs.cpp src/libnxcodec/packet.cpp src/libnxcodec/decode.cpp
    src/libnxcodec/videotoolbox.cpp
    DEPENDS nxutil)
if(APPLE)
    target_link_libraries(nxcodec PUBLIC "-framework CoreMedia" "-framework VideoToolbox")
endif()
nxmpeg_library(nxformat SOURCES
    src/libnxformat/nxio.cpp src/libnxformat/allformats.cpp src/libnxformat/demux.cpp src/libnxformat/riff.cpp
    DEPENDS nxcodec)
nxmpeg_library(nxscale SOURCES src/libnxscale/scale.cpp DEPENDS nxutil)
nxmpeg_library(nxresample SOURCES src/libnxresample/resample.cpp DEPENDS nxutil)
nxmpeg_library(nxfilter SOURCES src/libnxfilter/graph.cpp src/libnxfilter/allfilters.cpp
    DEPENDS nxutil nxscale nxresample)
nxmpeg_library(nxdevice SOURCES src/libnxdevice/alldevices.cpp src/libnxdevice/audiotoolbox.cpp DEPENDS nxutil)
if(APPLE)
    target_link_libraries(nxdevice PRIVATE "-framework AudioToolbox" "-framework CoreAudio")
endif()

nxmpeg_plugin(nxformat avi SOURCES src/formats/avi/avi.cpp)
nxmpeg_plugin(nxformat bink SOURCES src/formats/bink/bink.cpp)
nxmpeg_plugin(nxformat wav SOURCES src/formats/wav/wav.cpp)
nxmpeg_plugin(nxformat mid SOURCES src/formats/mid/mid.cpp)
nxmpeg_plugin(nxformat srt SOURCES src/formats/srt/srt.cpp)
nxmpeg_plugin(nxcodec binkvideo SOURCES src/decoders/binkvideo/binkvideo.cpp)
nxmpeg_plugin(nxcodec binkaudio SOURCES src/decoders/binkaudio/binkaudio.cpp)
nxmpeg_plugin(nxcodec msvideo1 SOURCES src/decoders/msvideo1/msvideo1.cpp)
nxmpeg_plugin(nxcodec pcm SOURCES src/decoders/pcm/pcm.cpp)
nxmpeg_plugin(nxcodec midi SOURCES src/decoders/midi/midi.cpp src/decoders/midi/dls.cpp)
nxmpeg_plugin(nxcodec subrip SOURCES src/decoders/subrip/subrip.cpp)

foreach(plugin IN ITEMS nxformat:mov nxcodec:h264 nxcodec:aac)
    string(REPLACE ":" ";" parts "${plugin}")
    list(GET parts 0 plugin_library)
    list(GET parts 1 plugin_name)
    if(plugin_library STREQUAL "nxformat")
        set(plugin_dir formats/${plugin_name})
    else()
        set(plugin_dir decoders/${plugin_name})
    endif()
    file(GLOB plugin_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/${plugin_dir}/*.cpp")
    if(plugin_sources)
        nxmpeg_plugin(${plugin_library} ${plugin_name} SOURCES ${plugin_sources})
    endif()
endforeach()

get_property(nxmpeg_plugins GLOBAL PROPERTY NXMPEG_PLUGINS)
add_custom_target(nxmpeg_plugins DEPENDS ${nxmpeg_plugins})

set(NXMPEG_LIBRARIES nxutil nxcodec nxformat nxscale nxresample nxfilter nxdevice
    CACHE INTERNAL "nxmpeg shared libraries")

function(nxmpeg_embed_runtime target)
    add_dependencies(${target} nxmpeg_plugins)
    set(contents "$<TARGET_BUNDLE_CONTENT_DIR:${target}>")
    set(embed "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/src/cmake/embed_runtime.cmake")
    set(commands)
    foreach(library IN LISTS NXMPEG_LIBRARIES)
        list(APPEND commands COMMAND "${CMAKE_COMMAND}" "-DCONTENTS=${contents}" -DSUBDIR=Frameworks
             "-DSOURCE=$<TARGET_SONAME_FILE:${library}>" -P "${embed}")
    endforeach()
    get_property(plugin_targets GLOBAL PROPERTY NXMPEG_PLUGINS)
    foreach(plugin IN LISTS plugin_targets)
        list(APPEND commands COMMAND "${CMAKE_COMMAND}" "-DCONTENTS=${contents}" -DSUBDIR=PlugIns/nxmpeg
             "-DSOURCE=$<TARGET_FILE:${plugin}>" -P "${embed}")
    endforeach()
    add_custom_command(TARGET ${target} POST_BUILD ${commands} VERBATIM)
    if(APPLE)
        set_property(TARGET ${target} APPEND PROPERTY BUILD_RPATH "@executable_path/../Frameworks")
        set_target_properties(${target} PROPERTIES
            XCODE_ATTRIBUTE_LD_RUNPATH_SEARCH_PATHS "$(inherited) @executable_path/../Frameworks")
    endif()
endfunction()

if(BUILD_TESTING)
    add_executable(nxmpeg_tests src/tests/nxmpeg_tests.cpp)
    target_link_libraries(nxmpeg_tests PRIVATE nxformat nxfilter nxdevice)
    target_compile_definitions(nxmpeg_tests PRIVATE NXMPEG_PLUGIN_DIR="${NXMPEG_PLUGIN_DIRECTORY}")
    set_target_properties(nxmpeg_tests PROPERTIES BUILD_RPATH "${NXMPEG_OUTPUT_DIRECTORY}"
        XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED "NO")
    add_dependencies(nxmpeg_tests nxmpeg_plugins)
    add_test(NAME nxmpeg.core COMMAND nxmpeg_tests)

    foreach(test IN ITEMS bink bink_files midi)
        add_executable(nxmpeg_${test}_tests src/tests/${test}_tests.cpp)
        target_link_libraries(nxmpeg_${test}_tests PRIVATE nxformat)
        target_compile_definitions(nxmpeg_${test}_tests PRIVATE NXMPEG_PLUGIN_DIR="${NXMPEG_PLUGIN_DIRECTORY}")
        set_target_properties(nxmpeg_${test}_tests PROPERTIES BUILD_RPATH "${NXMPEG_OUTPUT_DIRECTORY}"
            XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED "NO")
        add_dependencies(nxmpeg_${test}_tests nxmpeg_plugins)
        add_test(NAME nxmpeg.${test} COMMAND nxmpeg_${test}_tests)
    endforeach()
    set_tests_properties(nxmpeg.bink_files PROPERTIES SKIP_RETURN_CODE 77)
endif()

if(NXMPEG_BUILD_NXPLAYER)
    add_subdirectory(src/tools/nxplayer)
endif()
