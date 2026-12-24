option(FRONDLY_ONENOTE "Build the Wine and Windows Mobile OneNote helpers on Linux" ON)
if(NOT FRONDLY_ONENOTE OR NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    return()
endif()

find_package(Python3 QUIET COMPONENTS Interpreter)
find_program(onenote_mingw NAMES i686-w64-mingw32-g++)
find_program(onenote_clang NAMES clang-19)
find_program(onenote_dlltool NAMES llvm-dlltool-19)
find_program(onenote_lld NAMES lld-link-19)
if(NOT Python3_Interpreter_FOUND OR NOT onenote_mingw OR NOT onenote_clang OR
   NOT onenote_dlltool OR NOT onenote_lld)
    message(STATUS "OneNote helpers require Python 3, x86 MinGW-w64 and LLVM 19.")
    return()
endif()

set(onenote_source "${CMAKE_CURRENT_SOURCE_DIR}/tools/onenote")
set(onenote_output "${CMAKE_CURRENT_BINARY_DIR}/onenote-helpers")
set(onenote_firmware_tool "${FROND_SOURCE_DIR}/tools/build-wince-autorun.py")
add_custom_command(
    OUTPUT "${onenote_output}/desktop.exe"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${onenote_output}"
    COMMAND "${onenote_mingw}" -std=c++17 -Os -Wall -Wextra -Werror -static
            "${onenote_source}/DesktopAutomation.cpp" -o "${onenote_output}/desktop.exe"
            -lole32 -loleaut32 -luuid
    DEPENDS "${onenote_source}/DesktopAutomation.cpp" "${onenote_source}/Arguments.h"
    VERBATIM
)
add_custom_command(
    OUTPUT "${onenote_output}/mobile.exe"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${onenote_output}"
    COMMAND "${Python3_EXECUTABLE}" -B "${onenote_source}/build-mobile.py"
            "${onenote_source}/MobileProvider.c" "${onenote_firmware_tool}"
            "${onenote_output}/mobile.exe"
    DEPENDS "${onenote_source}/build-mobile.py" "${onenote_source}/MobileProvider.c"
            "${onenote_source}/Leftovers.h" "${onenote_firmware_tool}"
    VERBATIM
)
add_custom_target(frondly-onenote-helpers DEPENDS "${onenote_output}/desktop.exe" "${onenote_output}/mobile.exe")
add_dependencies(frondly frondly-onenote-helpers)
target_compile_definitions(frondly PRIVATE FRONDLY_ONENOTE)
install(FILES "${onenote_output}/desktop.exe" "${onenote_output}/mobile.exe"
        DESTINATION "${frondly_helper_install_dir}/onenote-helpers")
