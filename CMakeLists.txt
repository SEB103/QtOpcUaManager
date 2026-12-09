cmake_minimum_required(VERSION 3.21)

# Load the single product-metadata source (packaging/product.json) before
# project() so the product version and identity come from one place.
include(cmake/ProductMetadata.cmake)

project(OpcUaManager
    VERSION ${PRODUCT_VERSION}
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Generate compile-time product metadata (productinfo.h) from the single source
# in packaging/product.json. The header is included by the app layer to drive
# the display name, organization, copyright and version.
set(OPCUA_GENERATED_DIR "${CMAKE_BINARY_DIR}/generated")
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/productinfo.h.in"
    "${OPCUA_GENERATED_DIR}/productinfo.h"
    @ONLY
)

find_package(Qt6 6.11 REQUIRED COMPONENTS
    Core
    Gui
    LinguistTools
    Network
    OpcUa
    Qml
    Quick
    QuickControls2
    QuickDialogs2
    Sql
    Svg
    WebView
)

# Fix the Qt6::OpcUa target so that Windows Debug builds use
# Qt6OpcUad.lib and Qt6OpcUad.dll from the selected Qt kit.
include(cmake/ConfigureQtOpcUaDebug.cmake)
opcuamanager_configure_qt_opcua_debug_target()

qt_standard_project_setup(
    REQUIRES 6.11
    I18N_SOURCE_LANGUAGE en
    I18N_TRANSLATED_LANGUAGES
        de_DE
        en_GB
        fr_FR
        it_IT
        ru_RU
        uk_UA
)

include(CTest)
include(GNUInstallDirs)
include(cmake/OpcUaManagerDocs.cmake)
include(cmake/WindowsVersionInfo.cmake)

# Keep all generated QML module metadata under one predictable build-tree root.
set(QT_QML_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/qml")

option(
    OPCUAMANAGER_COPY_WINDOWS_RUNTIME
    "Copy the open62541 backend and optional OpenSSL DLLs next to the Windows executable"
    ON
)

# Build the reusable C++ layers and both QML modules.
add_subdirectory(src)
add_subdirectory(qml)

# Build the headless OPC UA server runtime (separate executable). It embeds
# open62541 and is controlled by the GUI application over a real opc.tcp
# connection; see runtime/CMakeLists.txt.
add_subdirectory(runtime)

# Build the headless server host (supervises the runtime, serves the control pipe);
# see host/CMakeLists.txt.
add_subdirectory(host)

# Build the headless command-line client (separate console executable) on the
# shared OPC UA core; see cli/CMakeLists.txt.
add_subdirectory(cli)

qt_add_executable(appOpcUaManager
    app/main.cpp
    app/appcore.cpp
    app/appcore.h
    app/appengine.cpp
    app/appengine.h
    app/appinfo.cpp
    app/appinfo.h
    app/helpserver.cpp
    app/helpserver.h
    app/licensemodel.cpp
    app/licensemodel.h
    app/localecontroller.cpp
    app/localecontroller.h
    app/themecontroller.cpp
    app/themecontroller.h
    app/uilayoutcontroller.cpp
    app/uilayoutcontroller.h
    app/uizoomcontroller.cpp
    app/uizoomcontroller.h
    app/updatecontroller.cpp
    app/updatecontroller.h
)

# Application-level style configuration and bundled SVG resources.
add_subdirectory(resources)

target_include_directories(appOpcUaManager
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/app"
        "${OPCUA_GENERATED_DIR}"
)

target_link_libraries(appOpcUaManager
    PRIVATE
        OpcUaQmlApi
        MainQmlplugin
        Baseplugin
        Qt6::Core
        Qt6::Gui
        Qt6::Network
        Qt6::OpcUa
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickDialogs2
        Qt6::Sql
        Qt6::Svg
        Qt6::WebView
)

# Ensure statically linked QML plugins are retained and imported correctly.
qt_import_qml_plugins(appOpcUaManager)

# The GUI launches the server runtime, so make sure it is built alongside the
# application and placed next to it in the build tree.
add_dependencies(appOpcUaManager OpcUaServerRuntime OpcUaServerHost)

target_compile_definitions(appOpcUaManager
    PRIVATE OPCUAMANAGER_VERSION="${PROJECT_VERSION}"
)

set_target_properties(appOpcUaManager PROPERTIES
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}"
    MACOSX_BUNDLE TRUE
    WIN32_EXECUTABLE TRUE
)

# Embed the application icon and version metadata into the Windows .exe (used by
# Explorer, the taskbar/Alt+Tab and Desktop/Start Menu shortcuts). The generated
# .rc takes its VERSIONINFO block from packaging/product.json; MSVC compiles it
# automatically.
opcua_add_windows_version_info(appOpcUaManager
    DESCRIPTION "${PRODUCT_DISPLAY_NAME}"
    ICON "${PRODUCT_ICON_PATH}"
)

qt_add_translations(appOpcUaManager
    TS_FILES
        translations/OpcUaManager_de_DE.ts
        translations/OpcUaManager_en_GB.ts
        translations/OpcUaManager_fr_FR.ts
        translations/OpcUaManager_it_IT.ts
        translations/OpcUaManager_ru_RU.ts
        translations/OpcUaManager_uk_UA.ts
    RESOURCE_PREFIX "/translations"
)

# Optional integration point for externally generated or imported UI content.
#
# The imported content may contain QML components, assets, or complete screens
# exported by design tools. It must provide its own CMakeLists.txt file at:
#
#     importedcontent/CMakeLists.txt
#
# If the file does not exist, this block has no effect. The manually maintained
# application QML modules remain under qml/ and are independent of this hook.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/importedcontent/CMakeLists.txt")
    add_subdirectory(importedcontent)
endif()

add_custom_command(TARGET appOpcUaManager POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/pki"
        "$<TARGET_FILE_DIR:appOpcUaManager>/pki"
    COMMENT "Copying the OPC UA PKI directory"
)

# Seed the runtime SQLite database next to the executable from the source-tree
# default in db/, but never overwrite an existing runtime database so that user
# data survives rebuilds.
add_custom_command(TARGET appOpcUaManager POST_BUILD
    COMMAND "${CMAKE_COMMAND}"
        -D "SEED_FILE=${CMAKE_CURRENT_SOURCE_DIR}/db/opcua_nodes.db"
        -D "DEST_DIR=$<TARGET_FILE_DIR:appOpcUaManager>/db"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CopyDatabaseSeed.cmake"
    COMMENT "Seeding the runtime OPC UA node database"
)

if(WIN32 AND OPCUAMANAGER_COPY_WINDOWS_RUNTIME)
    # Configure copying of the Qt OPC UA backend and OpenSSL runtime
    # libraries to the application output directory on Windows.
    include(cmake/ConfigureWindowsRuntimeCopy.cmake)
    opcuamanager_configure_windows_runtime_copy(appOpcUaManager)
endif()

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()

install(TARGETS appOpcUaManager
    BUNDLE DESTINATION .
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
)

install(
    DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/pki/"
    DESTINATION "${CMAKE_INSTALL_BINDIR}/pki"
)

install(
    DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/db/"
    DESTINATION "${CMAKE_INSTALL_BINDIR}/db"
)

qt_generate_deploy_qml_app_script(
    TARGET appOpcUaManager
    OUTPUT_SCRIPT deploy_script
    NO_UNSUPPORTED_PLATFORM_ERROR
)
install(SCRIPT "${deploy_script}")

# Copy the runtime files windeployqt does not handle (Qt OPC UA open62541
# backend plugin and the OpenSSL 3 DLLs) into the install prefix, so the
# canonical deployment is self-contained.
include(cmake/InstallWindowsRuntime.cmake)
opcuamanager_install_windows_runtime()

# Ship the licensing materials required to distribute the binaries (own GPL
# license plus third-party notices and license texts).
install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
    "${CMAKE_CURRENT_SOURCE_DIR}/NOTICE"
    "${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md"
    DESTINATION "${CMAKE_INSTALL_BINDIR}"
)
install(
    DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/LICENSES/"
    DESTINATION "${CMAKE_INSTALL_BINDIR}/licenses"
)

# Ship the offline documentation site next to the executable so Help / Справка can
# open it locally (AppInfo::helpIndexUrl resolves <exe>/doc/site/<lang>/index.html).
# The site is produced by the `docs` target; the release pipeline builds it before
# installing. OPTIONAL so an ordinary build that has not generated docs still
# installs cleanly.
install(
    DIRECTORY "${CMAKE_BINARY_DIR}/doc/site/"
    DESTINATION "${CMAKE_INSTALL_BINDIR}/doc/site"
    OPTIONAL
)
