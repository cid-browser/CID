cmake_minimum_required(VERSION 3.21)
project(CID VERSION 0.1.5 DESCRIPTION "Minimal Chromium-based web browser" LANGUAGES C CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_STANDARD 20) # CEF's headers need it
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Qt6 6.8 REQUIRED COMPONENTS Widgets Network)
qt_standard_project_setup()

# ---- Chromium Embedded Framework ----
# The binary distribution of CEF_VERSION is downloaded once into the build folder,
# unless CEF_ROOT points to one already extracted.
set(CEF_VERSION "156.0.34+g69a489b+chromium-156.0.8078.129" CACHE STRING "CEF binary distribution version")
if(WIN32)
    set(CEF_PLATFORM windows64)
else()
    set(CEF_PLATFORM linux64)
endif()
set(CEF_ROOT "" CACHE PATH "Extracted CEF binary distribution (downloaded if empty)")
# The official builds lack H.264/AAC: CEF_ARCHIVE names a minimal distribution built with
# proprietary_codecs=true ffmpeg_branding=Chrome (tools/cef-codecs), extracted instead.
set(CEF_ARCHIVE "" CACHE FILEPATH "CEF binary distribution archive to use instead of downloading")
if(NOT CEF_ROOT AND CEF_ARCHIVE)
    file(SHA256 "${CEF_ARCHIVE}" cef_archive_sum)
    string(SUBSTRING "${cef_archive_sum}" 0 12 cef_archive_sum)
    set(cef_dir "${CMAKE_BINARY_DIR}/_cef/archive-${cef_archive_sum}")
    if(NOT EXISTS "${cef_dir}")
        message(STATUS "Extracting CEF from ${CEF_ARCHIVE}")
        file(ARCHIVE_EXTRACT INPUT "${CEF_ARCHIVE}" DESTINATION "${cef_dir}")
    endif()
    file(GLOB cef_found LIST_DIRECTORIES true "${cef_dir}/cef_binary_*")
    if(NOT cef_found)
        message(FATAL_ERROR "${CEF_ARCHIVE} is not a CEF binary distribution")
    endif()
    list(GET cef_found 0 cef_found)
    set(CEF_ROOT "${cef_found}")
elseif(NOT CEF_ROOT)
    set(cef_name "cef_binary_${CEF_VERSION}_${CEF_PLATFORM}_minimal")
    set(CEF_ROOT "${CMAKE_BINARY_DIR}/_cef/${cef_name}" CACHE PATH "" FORCE)
    if(NOT EXISTS "${CEF_ROOT}/cmake/FindCEF.cmake")
        string(REPLACE "+" "%2B" cef_url_name "${cef_name}")
        set(cef_archive "${CMAKE_BINARY_DIR}/_cef/${cef_name}.tar.xz")
        message(STATUS "Downloading CEF ${CEF_VERSION} (${CEF_PLATFORM})")
        file(DOWNLOAD "https://cef-builds.spotifycdn.com/${cef_url_name}.tar.xz" "${cef_archive}"
             SHOW_PROGRESS STATUS cef_status)
        list(GET cef_status 0 cef_code)
        if(NOT cef_code EQUAL 0)
            message(FATAL_ERROR "CEF download failed: ${cef_status}")
        endif()
        file(ARCHIVE_EXTRACT INPUT "${cef_archive}" DESTINATION "${CMAKE_BINARY_DIR}/_cef")
        file(REMOVE "${cef_archive}")
    endif()
endif()
list(APPEND CMAKE_MODULE_PATH "${CEF_ROOT}/cmake")
set(CEF_RUNTIME_LIBRARY_FLAG "/MD" CACHE STRING "" FORCE) # same C runtime as Qt
find_package(CEF REQUIRED)
if(NOT WIN32)
    # CEF builds with -Werror; build environments that define _FORTIFY_SOURCE themselves
    # (Flatpak's SDK, distribution packaging) then fail on its redefinition.
    list(REMOVE_ITEM CEF_COMPILER_FLAGS -Werror)
endif()
add_subdirectory(${CEF_LIBCEF_DLL_WRAPPER_PATH} libcef_dll_wrapper)
if(WIN32)
    set(CEF_LIB "${CEF_ROOT}/Release/libcef.lib")
else()
    set(CEF_LIB "${CEF_ROOT}/Release/libcef.so")
endif()

# Windows: Chromium's sandbox needs CEF's bootstrap (see src/entry_win.cpp).
if(WIN32)
    option(CID_SANDBOX "Run pages in Chromium's sandbox (bootstrap.exe + DLLs)" ON)
else()
    set(CID_SANDBOX OFF)
endif()

set(CID_SOURCES
    src/main.cpp
    src/engine.cpp src/engine.h src/cidscheme.h src/qtcef.h src/renderer.cpp src/renderer.h
    src/scriptlets.cpp src/scriptlets.h
    src/webview.cpp src/webview.h
    src/webprofile.cpp src/webprofile.h
    src/schemejob.cpp src/schemejob.h
    src/browserwindow.cpp src/browserwindow.h
    src/loadbar.cpp src/loadbar.h
    src/vpn.cpp src/vpn.h src/settings.h
    src/relay.cpp src/relay.h
    src/bubble.cpp src/bubble.h
    src/downloads.cpp src/downloads.h src/downloadsbubble.cpp src/downloadsbubble.h
    src/lineicons.cpp src/lineicons.h
    src/flags.cpp src/flags.h
    src/extensionpopup.cpp src/extensionpopup.h
    src/popupwindow.cpp src/popupwindow.h
    src/extensions.cpp src/extensions.h
    src/devtoolspipe.cpp src/devtoolspipe.h
    src/vpnpopup.cpp src/vpnpopup.h
    src/bookmarksbar.cpp src/bookmarksbar.h
    src/startpage.cpp src/startpage.h
    src/library.cpp src/library.h
    src/passwords.cpp src/passwords.h
    src/profile.cpp src/profile.h
    src/style.cpp src/style.h
    src/titlebar.cpp src/titlebar.h
    src/interceptor.cpp src/interceptor.h
    src/adblock.cpp src/adblock.h
    src/translator.cpp src/translator.h
    src/searchengine.cpp src/searchengine.h
    src/language.cpp src/language.h
    src/uilanguage.cpp src/uilanguage.h
    src/translatepopup.cpp src/translatepopup.h
    src/defaultbrowser.cpp src/defaultbrowser.h
)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND CID_SOURCES src/x11window.cpp src/x11window.h)
endif()

# Everything is built next to each other, as it runs: CID, CEF and its resources.
set(CID_BIN_DIR "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CID_BIN_DIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CID_BIN_DIR}")

# Element hiding's page script, for renderers (src/renderer.cpp): built into the code.
file(READ src/cosmetic.js CID_COSMETIC_JS)
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/cosmetic_js.h" @ONLY CONTENT
"// Generated from src/cosmetic.js by CMakeLists.txt.
#pragma once
inline constexpr char kCosmeticJs[] = R\"cidjs(@CID_COSMETIC_JS@)cidjs\";
")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS src/cosmetic.js)

if(WIN32) # for assets/cid.rc
    file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/cid_version.h" CONTENT
"#define CID_VERSION_MAJOR ${PROJECT_VERSION_MAJOR}
#define CID_VERSION_MINOR ${PROJECT_VERSION_MINOR}
#define CID_VERSION_PATCH ${PROJECT_VERSION_PATCH}
#define CID_VERSION_STRING \"${PROJECT_VERSION}\"
")
endif()

if(CID_SANDBOX)
    # cid.exe (CEF's bootstrap) → cid.dll (entry, no Qt) → cid_ui.dll (the application).
    qt_add_library(cid_ui SHARED ${CID_SOURCES})
    target_compile_definitions(cid_ui PRIVATE CID_SANDBOX)
    set(CID_APP cid_ui)

    # cid.dll carries CID's icon and version information (assets/cid.rc)...
    add_library(cid_entry SHARED src/entry_win.cpp src/renderer.cpp src/scriptlets.cpp assets/cid.rc)
    set_target_properties(cid_entry PROPERTIES OUTPUT_NAME cid)
    target_include_directories(cid_entry PRIVATE "${CEF_ROOT}" "${CMAKE_BINARY_DIR}")
    target_compile_definitions(cid_entry PRIVATE ${CEF_COMPILER_DEFINES} NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(cid_entry PRIVATE libcef_dll_wrapper "${CEF_LIB}")
    add_dependencies(cid_entry cid_ui)
    # ...and cid_stamp copies them into cid.exe, CEF's bootstrap: otherwise Windows would
    # show CEF's icon and name (taskbar, shortcuts, Task Manager).
    add_executable(cid_stamp src/stampexe.cpp)
    set_target_properties(cid_stamp PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools")
    target_compile_definitions(cid_stamp PRIVATE UNICODE _UNICODE)
    add_custom_command(TARGET cid_entry POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy "${CEF_ROOT}/Release/bootstrap.exe" "${CID_BIN_DIR}/cid.exe"
        COMMAND cid_stamp "$<TARGET_FILE:cid_entry>" "${CID_BIN_DIR}/cid.exe")
    add_dependencies(cid_entry cid_stamp)
    set(CID_RUNTIME_TARGET cid_entry)
else()
    qt_add_executable(cid WIN32 ${CID_SOURCES})
    if(WIN32)
        # Without the Windows 10 compatibility manifest Chromium's GPU process fails.
        target_sources(cid PRIVATE assets/compatibility.manifest assets/cid.rc)
        target_include_directories(cid PRIVATE "${CMAKE_BINARY_DIR}")
    endif()
    set(CID_APP cid)
    set(CID_RUNTIME_TARGET cid)
endif()

target_include_directories(${CID_APP} PRIVATE "${CEF_ROOT}" "${CMAKE_BINARY_DIR}")
target_link_libraries(${CID_APP} PRIVATE Qt6::Widgets Qt6::Network libcef_dll_wrapper "${CEF_LIB}")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # GLib: engine.cpp drops a source of Chromium from its default context.
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(GLIB REQUIRED IMPORTED_TARGET glib-2.0 gio-2.0) # GIO: webview.cpp's document portal call
    # X11: Chromium's page windows inside CID's (src/x11window.cpp).
    pkg_check_modules(X11 REQUIRED IMPORTED_TARGET x11)
    target_link_libraries(${CID_APP} PRIVATE PkgConfig::GLIB PkgConfig::X11)
endif()
target_compile_definitions(${CID_APP} PRIVATE
    ${CEF_COMPILER_DEFINES}
    CID_VERSION="${PROJECT_VERSION}"
    QT_NO_CAST_FROM_ASCII QT_NO_URL_CAST_FROM_STRING
)
if(WIN32)
    target_compile_definitions(${CID_APP} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(${CID_APP} PRIVATE shell32) # SHChangeNotify (default browser), SHOpenFolderAndSelectItems (downloads)
endif()

# Icon embedded in the program (window / taskbar).
set(CID_ICON_SIZES 16 24 32 48 64 128 256)
set(CID_ICON_FILES)
foreach(size IN LISTS CID_ICON_SIZES)
    list(APPEND CID_ICON_FILES assets/icons/cid-${size}.png)
endforeach()
qt_add_resources(${CID_APP} "icons" PREFIX "/" FILES ${CID_ICON_FILES})
qt_add_resources(${CID_APP} "scripts" PREFIX "/" FILES src/youtube.js src/translate.js src/extcompat.js src/start.html src/library.html)
# UI translations (see src/uilanguage.h).
file(GLOB CID_I18N_FILES RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} i18n/*.json)
qt_add_resources(${CID_APP} "i18n" PREFIX "/" FILES ${CID_I18N_FILES})

# Small, fast binary: LTO + strip symbols in Release.
include(CheckIPOSupported)
check_ipo_supported(RESULT cid_ipo OUTPUT cid_ipo_msg)
if(cid_ipo)
    set_property(TARGET ${CID_APP} PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
endif()
if(NOT MSVC)
    target_link_options(${CID_APP} PRIVATE $<$<CONFIG:Release>:-s>)
    # libcef.so and the Qt libraries next to the program (see the Linux packages).
    set_target_properties(${CID_APP} PROPERTIES INSTALL_RPATH "$ORIGIN" BUILD_RPATH "$ORIGIN")
endif()

# CEF's runtime next to the program: libcef, its resources and locales.
add_custom_command(TARGET ${CID_RUNTIME_TARGET} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CEF_ROOT}/Release" "${CID_BIN_DIR}"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CEF_ROOT}/Resources" "${CID_BIN_DIR}")

# ---- Installation ----
if(WIN32)
    # bin/: CID, CEF's runtime and the Qt DLLs (windeployqt). Not CEF's import libraries,
    # its debug symbols, or the bootstrap copies.
    install(DIRECTORY "${CID_BIN_DIR}/" DESTINATION bin
            PATTERN "*.lib" EXCLUDE PATTERN "*.pdb" EXCLUDE PATTERN "*.exp" EXCLUDE
            PATTERN "bootstrap*.exe" EXCLUDE)
    qt_generate_deploy_script(TARGET ${CID_APP} OUTPUT_SCRIPT cid_deploy CONTENT "
        qt_deploy_runtime_dependencies(EXECUTABLE \"${CID_BIN_DIR}/$<TARGET_FILE_NAME:${CID_APP}>\"
            BIN_DIR bin LIBEXEC_DIR bin PLUGINS_DIR bin NO_TRANSLATIONS NO_COMPILER_RUNTIME)
    ")
    install(SCRIPT ${cid_deploy})
else()
    install(DIRECTORY "${CID_BIN_DIR}/" DESTINATION lib/cid USE_SOURCE_PERMISSIONS)
    install(CODE "file(MAKE_DIRECTORY \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/bin\")
                  file(CREATE_LINK ../lib/cid/cid \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/bin/cid\" SYMBOLIC)")
    install(FILES assets/cid.desktop DESTINATION share/applications)
    foreach(size IN LISTS CID_ICON_SIZES)
        install(FILES assets/icons/cid-${size}.png
                DESTINATION share/icons/hicolor/${size}x${size}/apps RENAME cid.png)
    endforeach()
endif()
