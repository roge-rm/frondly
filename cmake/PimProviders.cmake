target_sources(frondly-pim PRIVATE src/pim/google/GoogleHttp.cpp src/pim/google/GoogleOAuth.cpp
    src/pim/native/NativeProvider.cpp src/pim/native/Graph.cpp)
target_link_libraries(frondly-pim PRIVATE Qt6::Network)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    return()
endif()

find_package(PkgConfig QUIET)
option(FRONDLY_PIM_DAV "Build the Linux CardDAV and CalDAV provider" ON)
option(FRONDLY_PIM_EVOLUTION "Build the Linux Evolution Data Server provider" ON)
option(FRONDLY_PIM_GOOGLE "Build the Linux Google Contacts and Calendar provider" ON)
if(PkgConfig_FOUND)
    pkg_check_modules(FRONDLY_ICAL QUIET IMPORTED_TARGET libical)
    pkg_check_modules(FRONDLY_EDS QUIET IMPORTED_TARGET libebook-1.2 libecal-2.0 libedataserver-1.2)
endif()

if(TARGET PkgConfig::FRONDLY_ICAL AND (FRONDLY_PIM_DAV OR FRONDLY_PIM_EVOLUTION OR FRONDLY_PIM_GOOGLE))
    target_sources(frondly-pim PRIVATE src/pim/PimICalendar.cpp)
    target_link_libraries(frondly-pim PRIVATE PkgConfig::FRONDLY_ICAL)
endif()

if(TARGET PkgConfig::FRONDLY_ICAL AND (FRONDLY_PIM_DAV OR FRONDLY_PIM_EVOLUTION))
    target_sources(frondly-pim PRIVATE src/pim/PimVCard.cpp)
endif()

if(FRONDLY_PIM_GOOGLE AND TARGET PkgConfig::FRONDLY_ICAL)
    target_sources(frondly-pim PRIVATE
        src/pim/google/GoogleContacts.cpp
        src/pim/google/GoogleEvents.cpp
        src/pim/google/GoogleProvider.cpp
    )
    target_compile_definitions(frondly-pim PUBLIC FRONDLY_PIM_GOOGLE)
    target_link_libraries(frondly-pim PRIVATE Qt6::Network)
elseif(FRONDLY_PIM_GOOGLE)
    message(STATUS "libical is unavailable. Building without desktop Google sync.")
endif()

if(FRONDLY_PIM_DAV AND TARGET PkgConfig::FRONDLY_ICAL)
    target_sources(frondly-pim PRIVATE src/pim/dav/DavProvider.cpp)
    target_compile_definitions(frondly-pim PUBLIC FRONDLY_PIM_DAV)
    target_link_libraries(frondly-pim PRIVATE Qt6::Network Qt6::Xml)
elseif(FRONDLY_PIM_DAV)
    message(STATUS "libical is unavailable. Building without desktop DAV sync.")
endif()

if(FRONDLY_PIM_EVOLUTION AND TARGET PkgConfig::FRONDLY_ICAL AND TARGET PkgConfig::FRONDLY_EDS)
    target_sources(frondly-pim PRIVATE src/pim/evolution/EvolutionProvider.cpp)
    target_compile_definitions(frondly-pim PUBLIC FRONDLY_PIM_EVOLUTION)
    target_link_libraries(frondly-pim PRIVATE PkgConfig::FRONDLY_EDS)
elseif(FRONDLY_PIM_EVOLUTION)
    message(STATUS "Evolution Data Server development libraries are unavailable. Building without Evolution sync.")
endif()
