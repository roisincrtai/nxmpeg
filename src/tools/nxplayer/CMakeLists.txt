if(NOT APPLE)
    return()
endif()

set(NXPLAYER_VERSION ${PROJECT_VERSION})
set(nxplayer_icon_svg "${CMAKE_CURRENT_SOURCE_DIR}/share/icon/nxplayer_15_neon_play.svg")
set(nxplayer_iconset "${CMAKE_CURRENT_BINARY_DIR}/nxplayer.iconset")
set(nxplayer_icns "${CMAKE_CURRENT_BINARY_DIR}/nxplayer.icns")
set(nxplayer_icon_commands)
foreach(size 16 32 128 256 512)
    math(EXPR double "${size} * 2")
    list(APPEND nxplayer_icon_commands
        COMMAND sips -s format png -z ${size} ${size} "${nxplayer_icon_svg}" --out "${nxplayer_iconset}/icon_${size}x${size}.png"
        COMMAND sips -s format png -z ${double} ${double} "${nxplayer_icon_svg}" --out "${nxplayer_iconset}/icon_${size}x${size}@2x.png"
    )
endforeach()
add_custom_command(OUTPUT "${nxplayer_icns}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${nxplayer_iconset}"
    ${nxplayer_icon_commands}
    COMMAND iconutil -c icns "${nxplayer_iconset}" -o "${nxplayer_icns}"
    DEPENDS "${nxplayer_icon_svg}"
    VERBATIM
)
set_source_files_properties("${nxplayer_icns}" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)

configure_file(app/Info.plist.in "${CMAKE_CURRENT_BINARY_DIR}/Info.plist" @ONLY)
add_executable(nxplayer MACOSX_BUNDLE
    app/main.swift app/AppDelegate.swift app/PlayerView.swift app/AudioOutput.swift app/MetalRenderer.swift
    core/player.cpp core/NXPlayerHost.cpp core/config.cpp
    common/utf8/utf8.cpp common/json/json.cpp
    common/yaml/yaml.cpp common/yaml/yaml_parser.cpp common/yaml/yaml_scanner.cpp
    "${nxplayer_icns}"
)
target_link_libraries(nxplayer PRIVATE nxformat nxscale nxresample
    "-framework AppKit" "-framework Foundation" "-framework AVFoundation" "-framework CoreGraphics"
    "-framework QuartzCore" "-framework UniformTypeIdentifiers" "-framework CoreVideo"
    "-framework Metal" "-framework MetalPerformanceShaders"
)
target_include_directories(nxplayer PRIVATE core common)
target_link_options(nxplayer PRIVATE "SHELL:-Xlinker -no_warn_duplicate_libraries")
target_compile_options(nxplayer PRIVATE
    "$<$<COMPILE_LANGUAGE:Swift>:-cxx-interoperability-mode=default>"
    "$<$<COMPILE_LANGUAGE:Swift>:SHELL:-Xcc -std=c++20>"
)
set(nxplayer_output "${CMAKE_BINARY_DIR}/nxplayer")
if(DEFINED NXPLAYER_OUTPUT_DIRECTORY)
    set(nxplayer_output "${NXPLAYER_OUTPUT_DIRECTORY}")
endif()
set_target_properties(nxplayer PROPERTIES
    Swift_MODULE_NAME NXPlayer
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_BINARY_DIR}/Info.plist"
    XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "org.nxmpeg.nxplayer"
    XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED "NO"
    XCODE_ATTRIBUTE_SWIFT_VERSION "5.0"
    XCODE_ATTRIBUTE_SWIFT_OBJC_INTEROP_MODE "objcxx"
    XCODE_ATTRIBUTE_SWIFT_INCLUDE_PATHS "$(inherited) \"${CMAKE_CURRENT_SOURCE_DIR}/core\""
    RUNTIME_OUTPUT_DIRECTORY "$<1:${nxplayer_output}>"
)
if(CMAKE_GENERATOR MATCHES "Ninja")
    if(CMAKE_OSX_ARCHITECTURES)
        set(nxplayer_arch "${CMAKE_OSX_ARCHITECTURES}")
    else()
        set(nxplayer_arch "${CMAKE_SYSTEM_PROCESSOR}")
    endif()
    set(nxplayer_target "${nxplayer_arch}-apple-macosx${CMAKE_OSX_DEPLOYMENT_TARGET}")
    target_compile_options(nxplayer PRIVATE "$<$<COMPILE_LANGUAGE:Swift>:SHELL:-target ${nxplayer_target}>")
    target_link_options(nxplayer PRIVATE "SHELL:-target ${nxplayer_target}")
endif()
nxmpeg_embed_runtime(nxplayer)
add_custom_command(TARGET nxplayer POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/share"
            "$<TARGET_BUNDLE_CONTENT_DIR:nxplayer>/Resources/share"
)
