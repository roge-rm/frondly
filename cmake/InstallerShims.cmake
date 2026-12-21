option(FRONDLY_INSTALLER_SHIMS "Build Frond's Windows installer and Palm conduit helpers" ON)
if(NOT FRONDLY_INSTALLER_SHIMS)
    return()
endif()

find_program(frond_make NAMES gmake make)
find_program(frond_shim_cxx_x86 NAMES i686-w64-mingw32-g++)
find_program(frond_shim_windres_x86 NAMES i686-w64-mingw32-windres)
find_program(frond_shim_cxx_x64 NAMES x86_64-w64-mingw32-g++)
find_program(frond_shim_windres_x64 NAMES x86_64-w64-mingw32-windres)

set(shim_root "${CMAKE_CURRENT_BINARY_DIR}/installer-shims")
set(shim_install_root "${frondly_helper_install_dir}/installer-shims")
if(APPLE)
    set(shim_root "${CMAKE_CURRENT_BINARY_DIR}/frondly.app/Contents/MacOS/installer-shims")
    set(shim_install_root "frondly.app/Contents/MacOS/installer-shims")
endif()

function(add_frond_shims architecture folder)
    set(output "${shim_root}")
    set(install_output "${shim_install_root}")
    if(folder)
        string(APPEND output "/${folder}")
        string(APPEND install_output "/${folder}")
    endif()
    set(files InstAide.dll CondMgr.dll HSAPI.dll HotSync.exe Instapp.exe CEAppMgr.exe RunInstaller.exe)
    if(architecture STREQUAL "x86")
        list(APPEND files Sync20.dll HsLog20.dll PalmConduitHost.exe)
    endif()
    set(outputs ${files})
    list(TRANSFORM outputs PREPEND "${output}/")
    # Changes in Frond's helper sources should rebuild the corresponding binaries.
    file(GLOB sources CONFIGURE_DEPENDS "${FROND_SOURCE_DIR}/installer-shims/*")
    add_custom_command(
        OUTPUT ${outputs}
        COMMAND "${frond_make}" --no-print-directory installer-shims
                "OBJ_ROOT=${CMAKE_CURRENT_BINARY_DIR}/frond-shim-objects"
                "WINDOWS_SHIM_CXX=${frond_shim_cxx_${architecture}}"
                "WINDOWS_SHIM_WINDRES=${frond_shim_windres_${architecture}}"
                "WINDOWS_SHIM_OUT=${output}"
        DEPENDS ${sources} "${FROND_SOURCE_DIR}/Makefile"
        WORKING_DIRECTORY "${FROND_SOURCE_DIR}"
        VERBATIM
    )
    add_custom_target(frondly-shims-${architecture} DEPENDS ${outputs})
    add_dependencies(frondly frondly-shims-${architecture})
    install(FILES ${outputs} DESTINATION "${install_output}")
endfunction()

if(frond_make AND frond_shim_cxx_x64 AND frond_shim_windres_x64)
    add_frond_shims(x64 "")
    if(frond_shim_cxx_x86 AND frond_shim_windres_x86)
        add_frond_shims(x86 "x86")
    endif()
elseif(frond_make AND frond_shim_cxx_x86 AND frond_shim_windres_x86)
    add_frond_shims(x86 "")
else()
    message(STATUS "GNU make or MinGW-w64 tools are unavailable. Installers can be queued as files.")
endif()
