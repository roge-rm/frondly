cmake_minimum_required(VERSION 3.20)
project(Frondly VERSION 0.10.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(FROND_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/upstream/frond" CACHE PATH "Frond source tree")
set(frond_common "${FROND_SOURCE_DIR}/core/src/common")
set(frond_sync "${frond_common}/sync")
set(frond_desktop "${FROND_SOURCE_DIR}/desktop")
if(NOT EXISTS "${frond_sync}/SyncManager.cpp")
    message(FATAL_ERROR "Frond source is missing. Run tools/fetch-frond.sh before configuring.")
endif()
if(WIN32 AND NOT MINGW)
    message(FATAL_ERROR "Build Frondly on Windows with MinGW-w64, as required by Frond's Windows compatibility headers.")
endif()

find_package(Git REQUIRED)
find_package(Threads REQUIRED)
find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets Network Xml OPTIONAL_COMPONENTS SerialPort Multimedia)

# Apply the desktop changes to build copies so the fetched Frond tree stays usable as-is.
set(adapted "${CMAKE_CURRENT_BINARY_DIR}/frond-adapted")
set(adaptation_patch "${CMAKE_CURRENT_SOURCE_DIR}/cmake/frondly.patch")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${adaptation_patch}")
foreach(source IN ITEMS
        "${frond_sync}/PimRules.cpp"
        "${frond_common}/device/PalmPim.cpp"
        "${frond_desktop}/SyncFiles.cpp"
        "${frond_desktop}/SyncWindow.cpp"
        "${frond_desktop}/SyncWindow.h"
        "${frond_desktop}/InstallerRunner.cpp"
        "${frond_sync}/ActiveSync.cpp"
        "${frond_sync}/ActiveSyncFiles.cpp"
        "${frond_sync}/HotSync.cpp"
        "${frond_sync}/Dlp.cpp"
        "${frond_sync}/PalmDb.cpp"
        "${frond_common}/device/PocketOutlookPim.cpp"
        "${frond_sync}/AirSync.cpp"
        "${frond_sync}/SyncManager.cpp"
        "${frond_sync}/Link.cpp"
        "${frond_sync}/PalmConduit.cpp"
        "${frond_sync}/PalmConduitProcess.h")
    get_filename_component(name "${source}" NAME)
    configure_file("${source}" "${adapted}/${name}" COPYONLY)
endforeach()
execute_process(
    COMMAND "${GIT_EXECUTABLE}" --git-dir=${adapted}/.unused-git apply --unsafe-paths "${adaptation_patch}"
    WORKING_DIRECTORY "${adapted}"
    RESULT_VARIABLE patch_result
)
if(NOT patch_result EQUAL 0)
    message(FATAL_ERROR "Could not apply the Frondly changes to the Frond sources. Check frond-revision and cmake/frondly.patch.")
endif()

add_library(frond-sync STATIC
    src/SyncRules.cpp
    "${frond_common}/device/PsionDevice.cpp"
    "${frond_common}/plp/PlpLink.cpp"
    "${frond_common}/plp/PlpNcp.cpp"
    "${frond_common}/plp/PlpServices.cpp"
    "${frond_common}/plp/PlpSis.cpp"
    "${frond_common}/sync/EpocAgenda.cpp"
    "${frond_common}/sync/EpocPim.cpp"
    "${frond_common}/sync/EpocStore.cpp"
    "${frond_common}/sync/PsionBackup.cpp"
    "${frond_common}/sync/PsionSync.cpp"
    src/Rescue.cpp
    src/Storage.cpp src/PalmStorage.cpp
    src/Recovery.cpp
    src/PalmRestore.cpp
    src/PortableProfile.cpp
    "${adapted}/Link.cpp"
    "${frond_common}/zip/miniz.c"
    "${adapted}/ActiveSync.cpp"
    "${adapted}/ActiveSyncFiles.cpp"
    "${frond_sync}/ActiveSyncPartnership.cpp"
    "${adapted}/AirSync.cpp"
    "${adapted}/Dlp.cpp"
    "${adapted}/HotSync.cpp"
    "${frond_sync}/InstallerFiles.cpp"
    "${adapted}/PalmConduit.cpp"
    "${adapted}/PalmDb.cpp"
    "${frond_sync}/PimRecord.cpp"
    "${frond_sync}/PimSync.cpp"
    "${frond_sync}/PocketOutlookNote.cpp"
    "${frond_sync}/PocketOutlookRecord.cpp"
    "${frond_sync}/PocketOutlookSync.cpp"
    "${frond_sync}/PwiNote.cpp"
    "${frond_sync}/Rra.cpp"
    "${frond_sync}/SqliteBuild.c"
    "${adapted}/SyncManager.cpp"
    "${frond_sync}/SyncStore.cpp"
    "${frond_sync}/SynceRapi.c"
    "${frond_sync}/DlpVfs.cpp"
    "${adapted}/PocketOutlookPim.cpp"
    "${adapted}/PalmPim.cpp"
    "${frond_common}/device/PalmDevice.cpp"
    "${frond_common}/device/WindowsMobilePim.cpp"
    "${adapted}/PimRules.cpp"
    "${frond_sync}/PimMerge.cpp"
    "${frond_common}/device/WindowsMobileDevice.cpp"
    "${frond_common}/device/DeviceSession.cpp"
    "${frond_sync}/Wbxml.cpp"
)
target_include_directories(frond-sync PUBLIC "${frond_common}" PRIVATE "${frond_sync}" "${frond_common}/device" src)
target_link_libraries(frond-sync PRIVATE Threads::Threads Qt6::Core)

# Pocket PCs and Windows Mobile on a USB cable.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(FRONDLY_SLIRP QUIET IMPORTED_TARGET slirp>=4.7)
    endif()
    if(TARGET PkgConfig::FRONDLY_SLIRP)
        target_sources(frond-sync PRIVATE "${frond_common}/modem/PppServer.cpp" "${frond_common}/net/LegacySyncLink.cpp"
            "${frond_common}/net/SerialSyncLink.cpp")
        target_link_libraries(frond-sync PRIVATE PkgConfig::FRONDLY_SLIRP)
        target_compile_definitions(frond-sync PUBLIC FRONDLY_POCKET_PC)
    else()
        message(STATUS "libslirp is unavailable. Building without Pocket PCs on a USB cable.")
    endif()
endif()

add_library(frondly-pim STATIC src/pim/PimContactSlots.cpp src/pim/PimDesktopSync.cpp src/pim/PimMatch.cpp src/pim/PimRecordText.cpp)
target_include_directories(frondly-pim PUBLIC src)
target_link_libraries(frondly-pim PUBLIC frond-sync Qt6::Core)
include(cmake/PimProviders.cmake)
if(WIN32 OR APPLE)
    if(WIN32)
        target_sources(frondly-pim PRIVATE src/pim/native/Outlook.cpp)
        target_link_libraries(frondly-pim PRIVATE ole32 oleaut32 uuid)
    else()
        enable_language(OBJCXX)
        set_target_properties(frondly-pim PROPERTIES OBJCXX_STANDARD 17)
        target_sources(frondly-pim PRIVATE src/pim/native/Apple.mm)
        set_source_files_properties(src/pim/native/Apple.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
        target_link_libraries(frondly-pim PRIVATE "-framework Contacts" "-framework EventKit" "-framework Foundation")
    endif()
endif()

qt_add_executable(frondly WIN32 MACOSX_BUNDLE
    src/main.cpp
    src/BackupPolicy.cpp
    src/AppWindow.cpp src/PsionWindow.cpp src/LegacyImport.cpp src/LegacyWizard.cpp src/RulesWindow.cpp src/StorageWindow.cpp src/Organiser.cpp src/BackupPage.cpp src/BackupBrowser.cpp src/NotePreview.cpp src/NoteViewer.cpp src/PalmExtras.cpp
    src/Theme.cpp
    src/DeviceSetup.cpp
    src/DeviceConnection.cpp
    src/PalmUsb.cpp
    src/PocketPc.cpp
    src/DeviceConnection.h
    src/pim/PimSourcesPage.cpp
    src/onenote/ConnectedHandheld.cpp
    src/onenote/OneNoteCodec.cpp
    src/onenote/OneNotePage.cpp
    src/onenote/OneNoteSync.cpp
    "${adapted}/InstallerRunner.cpp"
    "${adapted}/SyncWindow.cpp"
    "${adapted}/SyncWindow.h"
    "${adapted}/SyncFiles.cpp"
)
set_target_properties(frondly PROPERTIES
    AUTOMOC ON
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.rm.frondly"
    MACOSX_BUNDLE_BUNDLE_NAME "Frondly"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/$<0:unused>"
)
target_compile_definitions(frondly PRIVATE FRONDLY_STANDALONE)
set_property(SOURCE src/main.cpp APPEND PROPERTY COMPILE_DEFINITIONS FRONDLY_VERSION="${PROJECT_VERSION}")
qt_add_resources(frondly frondly_icons
    PREFIX "/icons"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/assets"
    FILES assets/frondly.png
)
file(GLOB theme_images CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/theme/*.png")
qt_add_resources(frondly frondly_theme PREFIX "/" BASE "${CMAKE_CURRENT_SOURCE_DIR}/assets" FILES ${theme_images})
target_include_directories(frondly PRIVATE "${adapted}" "${frond_desktop}")
target_link_libraries(frondly PRIVATE frondly-pim Qt6::Widgets Qt6::Network Qt6::Xml)
if(TARGET Qt6::SerialPort)
    target_compile_definitions(frondly PRIVATE FRONDLY_SERIAL)
    target_link_libraries(frondly PRIVATE Qt6::SerialPort)
else()
    message(STATUS "Qt Serial Port is unavailable. Building with network connections.")
endif()
if(APPLE)
    set_target_properties(frondly PROPERTIES MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/packaging/macos/Info.plist.in")
endif()
function(frondly_windows_target target)
    target_sources(${target} PRIVATE packaging/windows/frondly.rc)
    target_include_directories(${target} PRIVATE packaging/windows)
    target_link_options(${target} PRIVATE -Wl,--wrap=rename)
endfunction()
if(MINGW)
    target_include_directories(frond-sync BEFORE PRIVATE "${frond_common}/winshim")
    target_compile_definitions(frond-sync PRIVATE _FILE_OFFSET_BITS=64)
    frondly_windows_target(frondly)
    target_link_libraries(frondly PRIVATE msi)
endif()

include(GNUInstallDirs)
install(TARGETS frondly BUNDLE DESTINATION . RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
set(frondly_helper_install_dir "${CMAKE_INSTALL_BINDIR}")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(frondly_helper_install_dir "${CMAKE_INSTALL_LIBEXECDIR}/frondly")
    file(RELATIVE_PATH frondly_helpers_from_bin
        "${CMAKE_INSTALL_FULL_BINDIR}" "${CMAKE_INSTALL_FULL_LIBEXECDIR}/frondly")
    target_compile_definitions(frondly PRIVATE FRONDLY_HELPER_DIR="${frondly_helpers_from_bin}")
    install(FILES assets/com.rm.frondly.desktop DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
    install(FILES assets/com.rm.frondly.metainfo.xml DESTINATION "${CMAKE_INSTALL_DATADIR}/metainfo")
    install(FILES assets/frondly-256.png DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps"
            RENAME com.rm.frondly.png)
    if(TARGET PkgConfig::FRONDLY_SLIRP)
        install(FILES packaging/70-frondly.rules DESTINATION lib/udev/rules.d)
    endif()
endif()
include(cmake/InstallerShims.cmake)
include(cmake/OneNoteHelpers.cmake)

# The folder's usual default is the project name, which has a capital.
if("$CACHE{CMAKE_INSTALL_DOCDIR}" STREQUAL "")
    set(CMAKE_INSTALL_DOCDIR "${CMAKE_INSTALL_DATAROOTDIR}/doc/frondly")
endif()
set(licence_dir "${CMAKE_INSTALL_DOCDIR}")
if(APPLE)
    set(licence_dir "frondly.app/Contents/Resources/Licences")
endif()
install(FILES
    LICENSE
    "${FROND_SOURCE_DIR}/licences/arduinojson-LICENSE"
    "${FROND_SOURCE_DIR}/licences/sqlite-PUBLIC-DOMAIN"
    "${FROND_SOURCE_DIR}/licences/synce-LICENSE"
    "${FROND_SOURCE_DIR}/licences/zip-UNLICENSE"
    DESTINATION "${licence_dir}"
)

option(FRONDLY_TEST_CONNECTION "Build the focused connection regression test" OFF)
if(FRONDLY_TEST_CONNECTION)
    enable_testing()
    add_executable(test-legacy tests/LegacyTest.cpp src/LegacyImport.cpp "${adapted}/SyncFiles.cpp")
    target_include_directories(test-legacy PRIVATE "${frond_desktop}")
    add_executable(test-portable tests/PortableProfileTest.cpp)
    add_executable(test-psion tests/PsionTest.cpp)
    target_include_directories(test-psion PRIVATE src)
    target_link_libraries(test-psion PRIVATE frond-sync Qt6::Core)
    add_test(NAME psion COMMAND test-psion)
    add_executable(test-storage tests/StorageTest.cpp src/StorageWindow.cpp)
    add_executable(test-notes tests/NotePreviewTest.cpp src/NotePreview.cpp src/PalmExtras.cpp)
    add_executable(test-policy tests/BackupPolicyTest.cpp src/BackupPolicy.cpp)
    foreach(test IN ITEMS test-legacy test-storage test-portable test-policy test-notes)
        target_include_directories(${test} PRIVATE src)
        target_link_libraries(${test} PRIVATE frond-sync Qt6::Widgets)
        if(MINGW)
            target_link_options(${test} PRIVATE -Wl,--wrap=rename)
        endif()
        add_test(NAME ${test} COMMAND ${test})
    endforeach()
    add_executable(test-connection tests/DeviceConnectionTest.cpp src/DeviceConnection.cpp src/PalmUsb.cpp src/PocketPc.cpp src/DeviceConnection.h)
    set_target_properties(test-connection PROPERTIES AUTOMOC ON)
    target_include_directories(test-connection PRIVATE src)
    target_link_libraries(test-connection PRIVATE frond-sync Qt6::Core Qt6::Network)
    if(TARGET Qt6::SerialPort)
        target_compile_definitions(test-connection PRIVATE FRONDLY_SERIAL)
        target_link_libraries(test-connection PRIVATE Qt6::SerialPort)
    endif()
    if(MINGW)
        target_link_options(test-connection PRIVATE -Wl,--wrap=rename)
    endif()
    add_test(NAME device-connection COMMAND test-connection)
    add_test(NAME device-storage COMMAND test-connection --storage)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_test(NAME device-ir COMMAND test-connection --ir)
        set_tests_properties(device-ir device-storage PROPERTIES RESOURCE_LOCK hotsync-port)
    endif()
    # Tests sharing the HotSync port must take turns.
    set_property(TEST device-connection APPEND PROPERTY RESOURCE_LOCK hotsync-port)
    add_executable(test-devices tests/DeviceSetupTest.cpp src/DeviceSetup.cpp src/DeviceConnection.cpp src/PalmUsb.cpp src/PocketPc.cpp src/DeviceConnection.h)
    set_target_properties(test-devices PROPERTIES AUTOMOC ON)
    target_include_directories(test-devices PRIVATE src)
    target_link_libraries(test-devices PRIVATE frond-sync Qt6::Widgets Qt6::Network)
    if(TARGET Qt6::SerialPort)
        target_compile_definitions(test-devices PRIVATE FRONDLY_SERIAL)
        target_link_libraries(test-devices PRIVATE Qt6::SerialPort)
    endif()
    if(MINGW)
        target_link_options(test-devices PRIVATE -Wl,--wrap=rename)
    endif()
    add_test(NAME device-setup COMMAND test-devices)
    set_tests_properties(device-setup PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen TIMEOUT 300)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # In a folder of its own, away from the built helpers.
        add_executable(test-conduits tests/PalmConduitTest.cpp src/DeviceConnection.cpp src/PalmUsb.cpp src/PocketPc.cpp src/DeviceConnection.h)
        set_target_properties(test-conduits PROPERTIES AUTOMOC ON
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/conduit-test")
        target_include_directories(test-conduits PRIVATE src "${adapted}")
        target_compile_definitions(test-conduits PRIVATE FRONDLY_HELPER_DIR="${frondly_helpers_from_bin}")
        target_link_libraries(test-conduits PRIVATE frond-sync Qt6::Core Qt6::Network)
        if(TARGET Qt6::SerialPort)
            target_compile_definitions(test-conduits PRIVATE FRONDLY_SERIAL)
            target_link_libraries(test-conduits PRIVATE Qt6::SerialPort)
        endif()
        add_test(NAME palm-conduits COMMAND test-conduits)
        set_property(TEST palm-conduits APPEND PROPERTY RESOURCE_LOCK hotsync-port)
    endif()
endif()

option(FRONDLY_TEST_ONENOTE "Build the focused OneNote sync regression test" OFF)
if(FRONDLY_TEST_ONENOTE)
    enable_testing()
    # The test has its own RAPI client, so it doesn't link Frond's.
    add_executable(test-onenote tests/OneNoteSyncTest.cpp src/onenote/ConnectedHandheld.cpp
        src/onenote/OneNoteCodec.cpp src/onenote/OneNoteSync.cpp)
    target_include_directories(test-onenote PRIVATE src tools/onenote "${frond_common}")
    target_link_libraries(test-onenote PRIVATE Qt6::Core Qt6::Network Qt6::Xml)
    add_test(NAME onenote-sync COMMAND test-onenote)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_executable(test-onenote-leftovers tests/OneNoteLeftoversTest.c)
        target_include_directories(test-onenote-leftovers PRIVATE tools/onenote)
        target_compile_options(test-onenote-leftovers PRIVATE -fshort-wchar)
        add_test(NAME onenote-leftovers COMMAND test-onenote-leftovers)
    endif()
endif()

option(FRONDLY_TEST_PIM "Build the focused desktop PIM sync regression test" OFF)
if(FRONDLY_TEST_PIM)
    enable_testing()
    add_executable(test-desktop-pim tests/PimDesktopSyncTest.cpp)
    target_link_libraries(test-desktop-pim PRIVATE frondly-pim)
    if(MINGW)
        target_link_options(test-desktop-pim PRIVATE -Wl,--wrap=rename)
    endif()
    add_test(NAME desktop-pim COMMAND test-desktop-pim)
    if(FRONDLY_PIM_EVOLUTION AND TARGET PkgConfig::FRONDLY_ICAL AND TARGET PkgConfig::FRONDLY_EDS)
        add_executable(test-evolution-pim tests/EvolutionPimTest.cpp)
        target_link_libraries(test-evolution-pim PRIVATE frondly-pim PkgConfig::FRONDLY_EDS)
        add_test(NAME evolution-pim COMMAND test-evolution-pim)
    endif()
    if(FRONDLY_PIM_DAV AND TARGET PkgConfig::FRONDLY_ICAL)
        add_executable(test-dav-pim tests/DavPimTest.cpp)
        target_link_libraries(test-dav-pim PRIVATE frondly-pim Qt6::Network)
        add_test(NAME dav-pim COMMAND test-dav-pim)
        add_executable(test-sources-page tests/PimSourcesPageTest.cpp src/pim/PimSourcesPage.cpp src/Theme.cpp)
        target_link_libraries(test-sources-page PRIVATE frondly-pim Qt6::Widgets Qt6::Network)
        add_test(NAME sources-page COMMAND test-sources-page)
        set_tests_properties(sources-page PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen TIMEOUT 300)
        add_executable(test-app-window tests/AppWindowTest.cpp src/BackupPolicy.cpp src/AppWindow.cpp src/PsionWindow.cpp src/LegacyImport.cpp src/LegacyWizard.cpp src/RulesWindow.cpp src/StorageWindow.cpp src/Organiser.cpp src/BackupPage.cpp src/BackupBrowser.cpp src/NotePreview.cpp src/NoteViewer.cpp src/PalmExtras.cpp src/Theme.cpp src/DeviceSetup.cpp
            src/DeviceConnection.cpp src/PalmUsb.cpp src/PocketPc.cpp src/DeviceConnection.h src/pim/PimSourcesPage.cpp
            src/onenote/ConnectedHandheld.cpp src/onenote/OneNoteCodec.cpp src/onenote/OneNotePage.cpp
            src/onenote/OneNoteSync.cpp "${adapted}/InstallerRunner.cpp"
            "${adapted}/SyncWindow.cpp" "${adapted}/SyncWindow.h" "${adapted}/SyncFiles.cpp")
        set_target_properties(test-app-window PROPERTIES AUTOMOC ON)
        qt_add_resources(test-app-window test_theme PREFIX "/" BASE "${CMAKE_CURRENT_SOURCE_DIR}/assets" FILES ${theme_images})
        target_compile_definitions(test-app-window PRIVATE FRONDLY_STANDALONE)
        target_include_directories(test-app-window PRIVATE src "${adapted}" "${frond_desktop}")
        target_link_libraries(test-app-window PRIVATE frondly-pim Qt6::Widgets Qt6::Network Qt6::Xml)
        if(TARGET Qt6::SerialPort)
            target_compile_definitions(test-app-window PRIVATE FRONDLY_SERIAL)
            target_link_libraries(test-app-window PRIVATE Qt6::SerialPort)
        endif()
        if(TARGET frondly-onenote-helpers)
            add_dependencies(test-app-window frondly-onenote-helpers)
            target_compile_definitions(test-app-window PRIVATE FRONDLY_ONENOTE)
        endif()
        if(MINGW)
            target_link_options(test-app-window PRIVATE -Wl,--wrap=rename)
            target_link_libraries(test-app-window PRIVATE msi)
        endif()
        add_test(NAME app-window COMMAND test-app-window)
        add_test(NAME app-recovery COMMAND test-app-window --legacy)
        add_test(NAME app-rules COMMAND test-app-window --rules)
        add_test(NAME app-interface COMMAND test-app-window --interface)
        add_test(NAME app-organiser COMMAND test-app-window --organiser)
        set_tests_properties(app-interface app-organiser PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen TIMEOUT 300)
        # Most of its time goes to flushing hundreds of small databases to the disk, minutes on a busy one.
        set_tests_properties(app-window app-recovery app-rules PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen TIMEOUT 600 RESOURCE_LOCK hotsync-port)
    endif()
    if(FRONDLY_PIM_GOOGLE AND TARGET PkgConfig::FRONDLY_ICAL)
        add_executable(test-google-pim tests/GooglePimTest.cpp)
        target_link_libraries(test-google-pim PRIVATE frondly-pim Qt6::Network)
        add_test(NAME google-pim COMMAND test-google-pim)
    endif()
endif()

if(TARGET Qt6::Multimedia)
    foreach(viewer IN ITEMS frondly test-app-window test-notes)
        if(TARGET ${viewer})
            target_link_libraries(${viewer} PRIVATE Qt6::Multimedia)
        endif()
    endforeach()
endif()

option(FRONDLY_TEST_HOST "Build the desktop host checks" OFF)
if(FRONDLY_TEST_HOST)
    enable_testing()
    add_executable(test-host tests/HostTest.cpp)
    target_link_libraries(test-host PRIVATE frondly-pim Qt6::Network)
    if(TARGET Qt6::SerialPort)
        target_link_libraries(test-host PRIVATE Qt6::SerialPort)
    endif()
    add_executable(test-migration tests/PortableProfileTest.cpp)
    target_link_libraries(test-migration PRIVATE frondly-pim)
    foreach(target IN ITEMS test-host test-migration)
        if(MINGW)
            frondly_windows_target(${target})
        endif()
        add_test(NAME ${target} COMMAND ${target})
    endforeach()
endif()

add_library(frondly-pollen STATIC src/PollenLink.cpp)
target_include_directories(frondly-pollen PRIVATE "${frond_common}" "${frond_sync}")
target_link_libraries(frondly-pollen PRIVATE Qt6::Network)
if(TARGET Qt6::SerialPort)
    target_compile_definitions(frondly-pollen PRIVATE FRONDLY_SERIAL)
    target_link_libraries(frondly-pollen PRIVATE Qt6::SerialPort)
endif()
foreach(client IN ITEMS frondly test-devices test-connection test-app-window test-conduits)
    if(TARGET ${client})
        target_link_libraries(${client} PRIVATE frondly-pollen)
    endif()
endforeach()
