cmake_minimum_required(VERSION 3.20)
project(Frondly VERSION 0.1.0 LANGUAGES C CXX)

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
find_package(Qt6 6.4 REQUIRED COMPONENTS Widgets Network OPTIONAL_COMPONENTS SerialPort)

# Apply the desktop changes to build copies so the fetched Frond tree stays usable as-is.
set(adapted "${CMAKE_CURRENT_BINARY_DIR}/frond-adapted")
set(adaptation_patch "${CMAKE_CURRENT_SOURCE_DIR}/cmake/frondly.patch")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${adaptation_patch}")
foreach(source IN ITEMS
        "${frond_desktop}/SyncWindow.cpp"
        "${frond_desktop}/SyncWindow.h"
        "${frond_desktop}/InstallerRunner.cpp"
        "${frond_sync}/ActiveSync.cpp"
        "${frond_sync}/Link.cpp")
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
    "${adapted}/Link.cpp"
    "${frond_common}/zip/miniz.c"
    "${adapted}/ActiveSync.cpp"
    "${frond_sync}/ActiveSyncFiles.cpp"
    "${frond_sync}/ActiveSyncPartnership.cpp"
    "${frond_sync}/AirSync.cpp"
    "${frond_sync}/Dlp.cpp"
    "${frond_sync}/HotSync.cpp"
    "${frond_sync}/InstallerFiles.cpp"
    "${frond_sync}/PalmConduit.cpp"
    "${frond_sync}/PalmDb.cpp"
    "${frond_sync}/PimRecord.cpp"
    "${frond_sync}/PimSync.cpp"
    "${frond_sync}/PwiNote.cpp"
    "${frond_sync}/SqliteBuild.c"
    "${frond_sync}/SyncManager.cpp"
    "${frond_sync}/SyncStore.cpp"
    "${frond_sync}/SynceRapi.c"
    "${frond_sync}/Wbxml.cpp"
)
target_include_directories(frond-sync PUBLIC "${frond_common}" PRIVATE "${frond_sync}" src)
target_link_libraries(frond-sync PRIVATE Threads::Threads)

qt_add_executable(frondly WIN32 MACOSX_BUNDLE
    src/main.cpp
    src/AppWindow.cpp
    src/DeviceSetup.cpp
    src/DeviceConnection.cpp
    src/DeviceConnection.h
    "${adapted}/InstallerRunner.cpp"
    "${adapted}/SyncWindow.cpp"
    "${adapted}/SyncWindow.h"
    "${frond_desktop}/SyncFiles.cpp"
)
set_target_properties(frondly PROPERTIES
    AUTOMOC ON
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.rm.frondly"
    MACOSX_BUNDLE_BUNDLE_NAME "Frondly"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/$<0:unused>"
)
target_compile_definitions(frondly PRIVATE FRONDLY_STANDALONE)
target_include_directories(frondly PRIVATE "${adapted}" "${frond_desktop}")
target_link_libraries(frondly PRIVATE frond-sync Qt6::Widgets Qt6::Network)
if(TARGET Qt6::SerialPort)
    target_compile_definitions(frondly PRIVATE FRONDLY_SERIAL)
    target_link_libraries(frondly PRIVATE Qt6::SerialPort)
else()
    message(STATUS "Qt Serial Port is unavailable. Building with network connections.")
endif()
if(MINGW)
    target_include_directories(frond-sync BEFORE PRIVATE "${frond_common}/winshim")
    target_compile_definitions(frond-sync PRIVATE _FILE_OFFSET_BITS=64)
    target_link_options(frondly PRIVATE -Wl,--wrap=rename)
    target_link_libraries(frondly PRIVATE msi)
endif()

include(GNUInstallDirs)
install(TARGETS frondly BUNDLE DESTINATION . RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
include(cmake/InstallerShims.cmake)

set(licence_dir "${CMAKE_INSTALL_DOCDIR}")
if(APPLE)
    set(licence_dir "frondly.app/Contents/Resources/Licences")
endif()
install(FILES
    LICENSE
    "${FROND_SOURCE_DIR}/licences/sqlite-PUBLIC-DOMAIN"
    "${FROND_SOURCE_DIR}/licences/synce-LICENSE"
    "${FROND_SOURCE_DIR}/licences/zip-UNLICENSE"
    DESTINATION "${licence_dir}"
)

option(FRONDLY_TEST_CONNECTION "Build the focused connection regression test" OFF)
if(FRONDLY_TEST_CONNECTION)
    enable_testing()
    add_executable(test-connection tests/DeviceConnectionTest.cpp src/DeviceConnection.cpp src/DeviceConnection.h)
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
endif()
