cmake_minimum_required(VERSION 3.20)

project(NekoMusic
        VERSION 2026.1228.79
        LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ── 请求标头守卫 ────────────────────────────────────────────────
# 所有 HTTP 请求都必须经 NekoNetworkAccessManager 统一注入 User-Agent。
# 这里在配置阶段扫描源码，一旦发现直接使用
# QNetworkAccessManager 就让配置失败，避免以后新增请求漏掉标头。
file(GLOB_RECURSE NEKO_NET_SOURCES
        "${CMAKE_SOURCE_DIR}/src/*.h"
        "${CMAKE_SOURCE_DIR}/src/*.cpp")
foreach(neko_net_src ${NEKO_NET_SOURCES})
    if(NOT neko_net_src MATCHES "nekonetworkaccessmanager\\.(h|cpp)$")
        file(READ "${neko_net_src}" neko_net_content)
        string(FIND "${neko_net_content}" "QNetworkAccessManager" neko_net_hit)
        if(NOT neko_net_hit EQUAL -1)
            message(FATAL_ERROR
                    "禁止直接使用 QNetworkAccessManager（会漏掉 User-Agent）：\n"
                    "  ${neko_net_src}\n"
                    "请改用 src/core/nekonetworkaccessmanager.h 里的 NekoNetworkAccessManager。")
        endif()
    endif()
endforeach()

# 交叉编译时勿用 UNIX/WIN32 混判；以目标系统名为准（Linux→Windows 时 UNIX 仍可能为真）
if(CMAKE_SYSTEM_NAME STREQUAL "Windows"
   OR (CMAKE_CROSSCOMPILING AND CMAKE_CXX_COMPILER MATCHES "mingw"))
    set(NEKO_TARGET_WINDOWS TRUE)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    set(NEKO_TARGET_APPLE TRUE)
else()
    set(NEKO_TARGET_UNIX TRUE)
endif()
message(STATUS "NEKO target: WINDOWS=${NEKO_TARGET_WINDOWS} APPLE=${NEKO_TARGET_APPLE} UNIX=${NEKO_TARGET_UNIX} SYSTEM=${CMAKE_SYSTEM_NAME}")

# Qt6
find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets OpenGLWidgets Multimedia Network WebSockets SvgWidgets Sql Concurrent)
option(NEKO_REQUIRE_VULKAN_GLASS "Require the Vulkan Liquid Glass build tools" "$ENV{NEKO_REQUIRE_VULKAN_GLASS}")
find_path(NEKO_VULKAN_HEADERS vulkan/vulkan.h HINTS "$ENV{VULKAN_SDK}/Include")
find_program(NEKO_GLSLC glslc HINTS "$ENV{VULKAN_SDK}/Bin")
if(NEKO_VULKAN_HEADERS AND NEKO_GLSLC)
    set(NEKO_HAS_VULKAN_GLASS ON)
    set(NEKO_GLASS_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated/glass")
    foreach(shader liquidglass_blur liquidglass_field liquidglass
            liquidglass_control_field liquidglass_control)
        set(shader_source "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/shaders/${shader}.comp")
        set(shader_binary "${NEKO_GLASS_GENERATED_DIR}/${shader}.spv")
        set(shader_header "${NEKO_GLASS_GENERATED_DIR}/${shader}_spirv.inc")
        add_custom_command(OUTPUT "${shader_header}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${NEKO_GLASS_GENERATED_DIR}"
            COMMAND "${NEKO_GLSLC}" -O --target-env=vulkan1.0 "${shader_source}" -o "${shader_binary}"
            COMMAND "${CMAKE_COMMAND}" "-DINPUT=${shader_binary}" "-DOUTPUT=${shader_header}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedSpirv.cmake"
            DEPENDS "${shader_source}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedSpirv.cmake"
            VERBATIM)
        list(APPEND NEKO_GLASS_SHADERS "${shader_header}")
    endforeach()
    add_custom_target(neko-glass-shaders DEPENDS ${NEKO_GLASS_SHADERS})
    message(STATUS "Liquid Glass Vulkan compute shaders enabled")
elseif(NEKO_REQUIRE_VULKAN_GLASS)
    message(FATAL_ERROR "Liquid Glass requires Vulkan headers and the host glslc shader compiler")
else()
    message(STATUS "Vulkan headers or glslc unavailable — Liquid Glass uses the raster fallback")
endif()
if(NEKO_TARGET_UNIX)
    find_package(Qt6 REQUIRED COMPONENTS DBus)
endif()
if(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 17)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
endif()

# Qt .qrc must be defined before the cross-compile block: that block runs RCC in a
# foreach(${RESOURCES}) and needs this list at configure time. If RESOURCES is still
# empty there, Windows cross-builds link without embedded QSS/icons (styles "gone").
set(RESOURCES
        src/resources/resources.qrc
)

# For cross-compilation, disable AUTOMOC/AUTOUIC/AUTORCC and handle manually
# because Qt6 CMake hardcodes Windows .exe paths for moc/uic/rcc
if(CMAKE_CROSSCOMPILING)
    set(CMAKE_AUTOMOC OFF)
    set(CMAKE_AUTORCC OFF)
    set(CMAKE_AUTOUIC OFF)

    # Use Linux Qt tools for code generation
    if(DEFINED ENV{QT_HOST_ROOT})
        set(QT_HOST_MOC "$ENV{QT_HOST_ROOT}/libexec/moc")
        set(QT_HOST_RCC "$ENV{QT_HOST_ROOT}/libexec/rcc")
        set(QT_HOST_UIC "$ENV{QT_HOST_ROOT}/libexec/uic")
    else()
        set(QT_HOST_MOC "/usr/lib/qt6/libexec/moc")
        set(QT_HOST_RCC "/usr/lib/qt6/libexec/rcc")
        set(QT_HOST_UIC "/usr/lib/qt6/libexec/uic")
    endif()

    # Manually run moc on headers that contain Q_OBJECT
    set(MOC_OUTPUT_DIR "${CMAKE_BINARY_DIR}/moc")
    file(MAKE_DIRECTORY ${MOC_OUTPUT_DIR})

    # Find all headers with Q_OBJECT macro
    file(GLOB_RECURSE ALL_HEADERS "${CMAKE_SOURCE_DIR}/src/*.h")
    foreach(header ${ALL_HEADERS})
        # Linux-only Qt headers (DBus/portal) must not be moc'd for Windows targets
        if(NEKO_TARGET_WINDOWS AND header MATCHES "globalshortcutportal_linux|globalshortcutcontroller_linux")
            continue()
        endif()
        file(READ "${header}" header_content)
        if(header_content MATCHES "Q_OBJECT")
            file(RELATIVE_PATH rel_header "${CMAKE_SOURCE_DIR}" "${header}")
            get_filename_component(name "${header}" NAME_WE)
            get_filename_component(subdir "${header}" DIRECTORY)
            file(RELATIVE_PATH rel_subdir "${CMAKE_SOURCE_DIR}/src" "${subdir}")
            set(moc_out "${MOC_OUTPUT_DIR}/${rel_subdir}/moc_${name}.cpp")
            get_filename_component(moc_dir "${moc_out}" DIRECTORY)
            file(MAKE_DIRECTORY "${moc_dir}")
            add_custom_command(
                    OUTPUT "${moc_out}"
                    COMMAND "${QT_HOST_MOC}" "${header}" -o "${moc_out}"
                    DEPENDS "${header}"
                    COMMENT "MOC ${rel_header}"
            )
            list(APPEND MOC_SOURCES "${moc_out}")
        endif()
    endforeach()

    # Manually compile resources (host rcc on Linux; link against Windows Qt).
    # Official Windows MinGW Qt builds often omit zstd (QT_FEATURE_zstd=OFF); host rcc 6.8+
    # defaults to zstd and emits qResourceFeatureZstd() → link error. Match qt_add_resources
    # behaviour: pass --no-zstd when the target stack cannot decompress zstd.
    foreach(qrc ${RESOURCES})
        get_filename_component(name "${qrc}" NAME_WE)
        set(rcc_out "${CMAKE_BINARY_DIR}/qrc_${name}.cpp")
        add_custom_command(
                OUTPUT "${rcc_out}"
                COMMAND "${QT_HOST_RCC}" --no-zstd -o "${rcc_out}" "${CMAKE_SOURCE_DIR}/${qrc}"
                DEPENDS "${CMAKE_SOURCE_DIR}/${qrc}"
                COMMENT "RCC ${qrc}"
        )
        list(APPEND RCC_SOURCES "${rcc_out}")
    endforeach()

    # Add generated sources to the target
    set(GENERATED_SOURCES ${MOC_SOURCES} ${RCC_SOURCES})
else()
    set(CMAKE_AUTOMOC ON)
    set(CMAKE_AUTORCC ON)
    set(CMAKE_AUTOUIC ON)
    set(GENERATED_SOURCES "")
endif()

# Platform-specific settings
if(WIN32)
    set(APP_ICON_RESOURCE_WINDOWS "${CMAKE_SOURCE_DIR}/src/resources/windows/app.rc")
endif()

if(APPLE)
    set(MACOSX_BUNDLE_GUI_IDENTIFIER com.nekomusic.app)
    set(MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION})
    set(MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR})
    set(APP_ICON_RESOURCE_MACOS "${CMAKE_SOURCE_DIR}/src/resources/macos/AppIcon.icns")
endif()

# Sources
set(SOURCES
        src/main.cpp
        src/ui/mainwindow.cpp
        src/ui/glasswidget.cpp
        src/ui/glasspaint.cpp
        src/ui/liquidglass.cpp
        src/ui/liquidglassvulkan.cpp
        src/ui/titlebar.cpp
        src/ui/sidebar.cpp
        src/ui/carousel.cpp
        src/ui/homepage.cpp
        src/ui/playlistcard.cpp
        src/ui/playerbar.cpp
        src/ui/playerprogressslider.cpp
        src/ui/amllbackgroundwidget.cpp
        src/ui/amlllyricsview.cpp
        src/ui/svgicon.cpp
        src/ui/settingspage.cpp
        src/ui/shortcutcapturebutton.cpp
        src/ui/toggleswitch.cpp
        src/ui/toast.cpp
        src/ui/recentpage.cpp
        src/ui/downloadpage.cpp
        src/ui/logindialog.cpp
        src/ui/legaldialog.cpp
        src/ui/slidercaptchadialog.cpp
        src/ui/captchasliderrail.cpp
        src/ui/forgotpassworddialog.cpp
        src/ui/musiclistpage.cpp
        src/ui/playerpage.cpp
        src/ui/videorenderdialog.cpp
        src/ui/stemmixerdialog.cpp
        src/ui/vippage.cpp
        src/ui/vippillbutton.cpp
        src/ui/desktoplrc.cpp
        src/ui/desktoplrcplatform.cpp
        src/ui/favoritespage.cpp
        src/ui/songcardwidget.cpp
        src/ui/localmusicbadgelabel.cpp
        src/ui/songlistwidget.cpp
        src/ui/songcontextmenu.cpp
        src/ui/songmenubuilder.cpp
        src/ui/batchactionbar.cpp
        src/ui/headeractionmenu.cpp
        src/ui/coverlistcard.cpp
        src/ui/artistdetailpage.cpp
        src/ui/roundcoverlabel.cpp
        src/core/playerengine.cpp
        src/core/stemaudiomixer.cpp
        src/core/mcpserver.cpp
        src/core/mcpbridge.cpp
        src/core/applog.cpp
        src/core/crashhandler.cpp
        src/core/apiclient.cpp
        src/core/togetherroomclient.cpp
        src/core/nekonetworkaccessmanager.cpp
        src/core/notificationcenter.cpp
        src/core/musicurlresolver.cpp
        src/core/i18n.cpp
        src/core/legaltext.cpp
        src/core/appshortcuts.cpp
        src/core/micsynccontroller.cpp
        src/core/shellbackdropsettings.cpp
        src/core/appearancesettings.cpp
        src/core/discordpresence.cpp
        src/core/globalshortcutcontroller.cpp
        src/core/listmetaformat.cpp
        src/core/covercache.cpp
        src/core/linuxtmpfscache.cpp
        src/core/usermanager.cpp
        src/core/qrcodegen.cpp
        src/core/vipqrcode.cpp
        src/core/musicdownloader.cpp
        src/core/httpmediadevice.cpp
        src/core/musicdownloadmanager.cpp
        src/core/playlistdb.cpp
        src/core/localmusicmeta.cpp
        src/core/audioquality.cpp
        src/core/embeddedlyrics.cpp
        src/core/lyrics.cpp
        src/core/lyricsprocessor.cpp
        src/core/lyriceffectsettings.cpp
        src/core/playlistmanager.cpp
        src/core/shufflebag.cpp
        src/core/landevicemanager.cpp
        src/core/updatechecker.cpp
        src/core/linuxinstallbackend.cpp
        src/ui/playlistlistitem.cpp
        src/ui/playlistdetailpage.cpp
        src/ui/addtoplaylistdialog.cpp
        src/ui/lineinputdialog.cpp
        src/ui/playlistpanel.cpp
        src/ui/commentpanel.cpp
        src/ui/notificationpanel.cpp
        src/ui/updatedialog.cpp
        src/ui/defaultmusicplayerdialog.cpp
        src/ui/searchpage.cpp
        src/ui/neteaseimportdialog.cpp
        src/ui/qqimportdialog.cpp
        src/ui/kugouimportdialog.cpp
        src/ui/qishuiimportdialog.cpp
        src/ui/externalimportdialog.cpp
        src/theme/thememanager.cpp
)

set(HEADERS
        src/ui/mainwindow.h
        src/ui/glasswidget.h
        src/ui/glasspaint.h
        src/ui/liquidglass.h
        src/ui/liquidglassvulkan.h
        src/ui/scrollareafix.h
        src/ui/titlebar.h
        src/ui/sidebar.h
        src/ui/carousel.h
        src/ui/homepage.h
        src/ui/playlistcard.h
        src/ui/playerbar.h
        src/ui/playerprogressslider.h
        src/ui/amllbackgroundwidget.h
        src/ui/amlllyricsview.h
        src/ui/svgicon.h
        src/ui/settingspage.h
        src/ui/shortcutcapturebutton.h
        src/ui/toggleswitch.h
        src/ui/recentpage.h
        src/ui/downloadpage.h
        src/ui/logindialog.h
        src/ui/legaldialog.h
        src/ui/slidercaptchadialog.h
        src/ui/captchasliderrail.h
        src/ui/forgotpassworddialog.h
        src/ui/musiclistpage.h
        src/ui/playerpage.h
        src/ui/videorenderdialog.h
        src/ui/stemmixerdialog.h
        src/ui/vippage.h
        src/ui/vippillbutton.h
        src/ui/desktoplrc.h
        src/ui/desktoplrcplatform.h
        src/ui/favoritespage.h
        src/ui/songcardwidget.h
        src/ui/localmusicbadgelabel.h
        src/ui/songlistwidget.h
        src/ui/songcontextmenu.h
        src/ui/songmenubuilder.h
        src/ui/batchactionbar.h
        src/ui/headeractionmenu.h
        src/ui/coverlistcard.h
        src/ui/roundcoverlabel.h
        src/core/playerengine.h
        src/core/stemaudiomixer.h
        src/core/mcpserver.h
        src/core/mcpbridge.h
        src/core/applog.h
        src/core/crashhandler.h
        src/core/apiclient.h
        src/core/nekonetworkaccessmanager.h
        src/core/notificationcenter.h
        src/core/systemnotifier.h
        src/core/musicurlresolver.h
        src/core/httpprotocollabel.h
        src/core/i18n.h
        src/core/legaltext.h
        src/core/appshortcuts.h
        src/core/micsynccontroller.h
        src/core/shellbackdropsettings.h
        src/core/appearancesettings.h
        src/core/discordpresence.h
        src/core/globalshortcutcontroller.h
        src/core/covercache.h
        src/core/linuxtmpfscache.h
        src/core/usermanager.h
        src/core/vipqrcode.h
        src/theme/theme.h
        src/theme/thememanager.h
        src/core/musicinfo.h
        src/core/listmetaformat.h
        src/core/localmusicmeta.h
        src/core/audioquality.h
        src/core/embeddedlyrics.h
        src/core/lyrics.h
        src/core/lyricsprocessor.h
        src/core/lyriceffectsettings.h
        src/core/playlistdb.h
        src/core/musicdownloadmanager.h
        src/core/playlistmanager.h
        src/core/landevicemanager.h
        src/core/updatechecker.h
        src/ui/playlistlistitem.h
        src/ui/playlistdetailpage.h
        src/ui/addtoplaylistdialog.h
        src/ui/lineinputdialog.h
        src/ui/playlistpanel.h
        src/ui/commentpanel.h
        src/ui/notificationpanel.h
        src/ui/updatedialog.h
        src/ui/defaultmusicplayerdialog.h
        src/ui/searchpage.h
        src/ui/artistdetailpage.h
        src/ui/neteaseimportdialog.h
        src/ui/qqimportdialog.h
        src/ui/kugouimportdialog.h
        src/ui/qishuiimportdialog.h
        src/ui/externalimportdialog.h
        src/core/systemmediacontroller.h
        src/core/defaultmusicappchecker.h
)

if(NEKO_TARGET_WINDOWS)
    list(APPEND SOURCES src/ui/windowsframe.cpp)
    list(APPEND SOURCES src/core/systemmediacontroller_win.cpp)
    list(APPEND SOURCES src/core/defaultmusicappchecker_win.cpp)
    list(APPEND SOURCES src/core/globalshortcutcontroller_win.cpp)
    list(APPEND SOURCES src/core/micsynccontroller_win.cpp)
    list(APPEND SOURCES src/core/systemnotifier_stub.cpp)
    set_source_files_properties(
        src/core/globalshortcutportal_linux.h
        src/core/globalshortcutportal_linux.cpp
        src/core/globalshortcutcontroller_linux.h
        src/core/globalshortcutcontroller_linux.cpp
        PROPERTIES SKIP_AUTOMOC ON)
elseif(NEKO_TARGET_APPLE)
    list(APPEND SOURCES src/core/systemmediacontroller_mac.mm)
    list(APPEND SOURCES src/core/defaultmusicappchecker_mac.mm)
    list(APPEND SOURCES src/core/micsynccontroller_stub.cpp)
    list(APPEND SOURCES src/core/systemnotifier_stub.cpp)
elseif(NEKO_TARGET_UNIX)
    list(APPEND SOURCES src/core/systemmediacontroller_linux.cpp)
    list(APPEND SOURCES src/core/defaultmusicappchecker_linux.cpp)
    list(APPEND SOURCES src/core/globalshortcutportal_linux.cpp)
    list(APPEND SOURCES src/core/globalshortcutcontroller_linux.cpp)
    list(APPEND SOURCES src/core/micsynccontroller_linux.cpp)
    list(APPEND SOURCES src/core/systemnotifier_linux.cpp)
else()
    list(APPEND SOURCES src/core/systemmediacontroller_stub.cpp)
    list(APPEND SOURCES src/core/defaultmusicappchecker_stub.cpp)
    list(APPEND SOURCES src/core/micsynccontroller_stub.cpp)
    list(APPEND SOURCES src/core/systemnotifier_stub.cpp)
endif()

if(WIN32)
    add_executable(${PROJECT_NAME} WIN32 ${SOURCES} ${HEADERS} ${RESOURCES} ${APP_ICON_RESOURCE_WINDOWS} ${GENERATED_SOURCES})
elseif(APPLE)
    # Defensive: only include macOS icon if it exists; otherwise warn and build without it.
    if(EXISTS "${APP_ICON_RESOURCE_MACOS}")
        message(STATUS "Using macOS icon: ${APP_ICON_RESOURCE_MACOS}")
        add_executable(${PROJECT_NAME} MACOSX_BUNDLE ${SOURCES} ${HEADERS} ${RESOURCES} ${APP_ICON_RESOURCE_MACOS} ${GENERATED_SOURCES})
        set_source_files_properties(${APP_ICON_RESOURCE_MACOS} PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    else()
        message(WARNING "AppIcon.icns not found at ${APP_ICON_RESOURCE_MACOS}; building without macOS icon")
        add_executable(${PROJECT_NAME} MACOSX_BUNDLE ${SOURCES} ${HEADERS} ${RESOURCES} ${GENERATED_SOURCES})
    endif()
    set_target_properties(${PROJECT_NAME} PROPERTIES
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_SOURCE_DIR}/packaging/Info.plist.in")
else()
    add_executable(${PROJECT_NAME} ${SOURCES} ${HEADERS} ${RESOURCES} ${GENERATED_SOURCES})
endif()

# 交叉编译 Windows 时 moc 在 Linux 主机上运行，须用目标平台宏而非主机 Q_OS_LINUX
if(CMAKE_CROSSCOMPILING)
    set_target_properties(${PROJECT_NAME} PROPERTIES AUTOMOC_COMPILER_PREDEFINES OFF)
    if(NEKO_TARGET_WINDOWS)
        set_target_properties(${PROJECT_NAME} PROPERTIES
            AUTOMOC_MOC_OPTIONS "-DWIN32;-DWIN64;-D_WIN32")
    endif()
endif()

target_link_libraries(${PROJECT_NAME} PRIVATE
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::OpenGLWidgets
        Qt6::Multimedia
        Qt6::Network
        Qt6::WebSockets
        Qt6::SvgWidgets
        Qt6::Sql
        Qt6::Concurrent
)
if(NEKO_HAS_VULKAN_GLASS)
    add_dependencies(${PROJECT_NAME} neko-glass-shaders)
    target_include_directories(${PROJECT_NAME} PRIVATE "${NEKO_VULKAN_HEADERS}" "${NEKO_GLASS_GENERATED_DIR}")
    target_compile_definitions(${PROJECT_NAME} PRIVATE NEKO_HAS_VULKAN_GLASS=1)
endif()
if(NEKO_TARGET_UNIX)
    target_link_libraries(${PROJECT_NAME} PRIVATE Qt6::DBus)
    find_package(X11)
    if(X11_FOUND)
        target_link_libraries(${PROJECT_NAME} PRIVATE X11::X11)
    endif()
    # KDE Plasma：Wayland 下通过 KWin 请求 KeepAbove（构建需 libkf6windowsystem-dev）
    find_package(KF6WindowSystem CONFIG QUIET)
    if(NOT TARGET KF6::WindowSystem)
        find_package(KF6WindowSystem CONFIG QUIET
            PATHS "/usr/lib/${CMAKE_LIBRARY_ARCHITECTURE}/cmake/KF6WindowSystem")
    endif()
    if(TARGET KF6::WindowSystem)
        message(STATUS "KF6::WindowSystem found — KDE Plasma desktop lyrics keep-above enabled")
        target_link_libraries(${PROJECT_NAME} PRIVATE KF6::WindowSystem)
        target_compile_definitions(${PROJECT_NAME} PRIVATE NEKO_HAS_KDE_WINDOWSYSTEM=1)
    else()
        message(STATUS "KF6::WindowSystem not found — build without KDE Plasma keep-above")
    endif()
    # KDE Plasma Wayland：layer-shell 置顶（需 liblayershellqtinterface-dev）
    find_package(LayerShellQt CONFIG QUIET)
    if(NOT TARGET LayerShellQt::Interface)
        find_package(LayerShellQt CONFIG QUIET
            PATHS "/usr/lib/${CMAKE_LIBRARY_ARCHITECTURE}/cmake/LayerShellQt")
    endif()
    if(TARGET LayerShellQt::Interface)
        message(STATUS "LayerShellQt found — KDE Wayland desktop lyrics overlay enabled")
        target_link_libraries(${PROJECT_NAME} PRIVATE LayerShellQt::Interface)
        target_compile_definitions(${PROJECT_NAME} PRIVATE NEKO_HAS_LAYERSHELL_QT=1)
        find_package(PkgConfig QUIET)
        if(PkgConfig_FOUND)
            pkg_check_modules(WAYLAND_CLIENT QUIET wayland-client)
        endif()
        if(WAYLAND_CLIENT_FOUND)
            message(STATUS "wayland-client found — desktop lyrics click-through input region enabled")
            target_link_libraries(${PROJECT_NAME} PRIVATE ${WAYLAND_CLIENT_LIBRARIES})
            target_include_directories(${PROJECT_NAME} PRIVATE ${WAYLAND_CLIENT_INCLUDE_DIRS})
            target_compile_definitions(${PROJECT_NAME} PRIVATE NEKO_DESKTOP_LRC_WAYLAND_INPUT=1)
        else()
            message(STATUS "wayland-client not found — desktop lyrics without Wayland input region")
        endif()
        find_package(Qt6 COMPONENTS GuiPrivate QUIET)
        if(TARGET Qt6::GuiPrivate)
            target_link_libraries(${PROJECT_NAME} PRIVATE Qt6::GuiPrivate)
            target_compile_definitions(${PROJECT_NAME} PRIVATE NEKO_HAS_QT_GUI_PRIVATE=1)
        endif()
    else()
        message(STATUS "LayerShellQt not found — build without KDE Wayland layer-shell")
    endif()
endif()
if(APPLE)
    target_link_libraries(${PROJECT_NAME} PRIVATE
            "-framework Foundation"
            "-framework MediaPlayer"
            "-framework CoreServices"
            "-framework Security"
            "-framework CoreFoundation"
    )
endif()
if(WIN32)
    target_link_libraries(${PROJECT_NAME} PRIVATE dwmapi shell32)
    # MSVC 用 Shlwapi.lib；MinGW 交叉编译用 libshlwapi.a（小写 -lshlwapi）
    # user32 提供全局快捷键所需的 RegisterHotKey/UnregisterHotKey
    if(MINGW)
        # dbghelp 提供崩溃抓栈（SymInitialize / StackWalk64）
        target_link_libraries(${PROJECT_NAME} PRIVATE shlwapi advapi32 user32 bcrypt ncrypt dbghelp)
    else()
        target_link_libraries(${PROJECT_NAME} PRIVATE Shlwapi Advapi32 User32 bcrypt ncrypt Dbghelp)
    endif()
endif()

target_include_directories(${PROJECT_NAME} PRIVATE
        ${CMAKE_SOURCE_DIR}/src
)

# Generate version header from CMake project version
configure_file(
        ${CMAKE_SOURCE_DIR}/src/core/version.h.in
        ${CMAKE_BINARY_DIR}/generated/version.h
)
target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_BINARY_DIR}/generated)

# Install - platform-specific rules
if(LINUX)
    # Linux: install to /opt/Neko歌姬计划 (matches auto-update code)
    install(TARGETS ${PROJECT_NAME}
            RUNTIME DESTINATION /opt/Neko歌姬计划
    )

    # Desktop entry file
    install(FILES "${CMAKE_SOURCE_DIR}/packaging/nekomusic.desktop"
            DESTINATION share/applications
    )

    # Symlink in /usr/local/bin for terminal access
    install(CODE "
        file(MAKE_DIRECTORY \"\$ENV{DESTDIR}/usr/local/bin\")
        execute_process(
            COMMAND \${CMAKE_COMMAND} -E create_symlink
            \"/opt/Neko歌姬计划/NekoMusic\"
            \"\$ENV{DESTDIR}/usr/local/bin/nekomusic\"
        )
    ")

    # Icon theme (hicolor)
    install(DIRECTORY "${CMAKE_SOURCE_DIR}/packaging/icons/hicolor/"
            DESTINATION share/icons/hicolor
            PATTERN ".*" EXCLUDE
    )
elseif(WIN32)
    # Windows: install to root (NSIS handles packaging)
    install(TARGETS ${PROJECT_NAME}
            RUNTIME DESTINATION .
    )
else()
    install(TARGETS ${PROJECT_NAME}
            RUNTIME DESTINATION bin
            BUNDLE DESTINATION .
    )
endif()

# CPack configuration
set(CPACK_PACKAGE_NAME "Neko歌姬计划")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION}${PROJECT_VERSION_SUFFIX})
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "梦幻网络CN免费云音乐平台的官方客户端")
set(CPACK_PACKAGE_VENDOR "FantasyNetwork")
set(CPACK_PACKAGE_CONTACT "support@nekocore.cn")
set(CPACK_PACKAGE_FILE_NAME "Neko歌姬计划-${CPACK_PACKAGE_VERSION}-${CMAKE_SYSTEM_PROCESSOR}")

if(LINUX)
    # Debian package settings
    set(CPACK_GENERATOR "DEB")
    set(CPACK_DEBIAN_PACKAGE_NAME "nekomusic")
    set(CPACK_DEBIAN_PACKAGE_MAINTAINER "FantasyNetwork <support@nekocore.cn>")
    set(CPACK_DEBIAN_PACKAGE_SECTION "multimedia")
    set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
    set(_neko_debian_depends
            libqt6core6
            libqt6gui6
            libqt6widgets6
            libqt6openglwidgets6
            libqt6multimedia6
            libqt6network6
            libqt6websockets6
            libqt6sql6
            libqt6dbus6
            libssl3
    )
    if(TARGET KF6::WindowSystem)
        list(APPEND _neko_debian_depends libkf6windowsystem6)
    endif()
    if(TARGET LayerShellQt::Interface)
        list(APPEND _neko_debian_depends liblayershellqtinterface6)
    endif()
    list(JOIN _neko_debian_depends ", " CPACK_DEBIAN_PACKAGE_DEPENDS)
    set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "amd64")
    set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA
            "${CMAKE_SOURCE_DIR}/packaging/debian/postinst;${CMAKE_SOURCE_DIR}/packaging/debian/postrm")

    # Output filename format matching the /version URL pattern
    set(CPACK_PACKAGE_FILE_NAME "Neko歌姬计划-${CPACK_PACKAGE_VERSION}-linux-amd64")

elseif(WIN32)
    # Windows uses NSIS (external script, not CPack)
    # CPack not used for Windows - build_windows.ps1 handles NSIS directly

elseif(APPLE)
    set(CPACK_GENERATOR "productbuild")
    set(CPACK_PACKAGE_FILE_NAME "Neko歌姬计划-${CPACK_PACKAGE_VERSION}-macos-${CMAKE_SYSTEM_PROCESSOR}")
endif()

include(CPack)

# Tests
if(BUILD_TESTING)
    enable_testing()
    add_subdirectory(tests)
endif()
