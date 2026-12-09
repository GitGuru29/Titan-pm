cmake_minimum_required(VERSION 3.20)
project(titanpkg VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBARCHIVE REQUIRED IMPORTED_TARGET libarchive)
pkg_check_modules(LIBCURL REQUIRED IMPORTED_TARGET libcurl)
pkg_check_modules(OPENSSL REQUIRED IMPORTED_TARGET openssl)
pkg_check_modules(NCURSES REQUIRED IMPORTED_TARGET ncursesw)

add_executable(titanpkg
    src/util.cpp
    src/vercmp.cpp
    src/models.cpp
    src/config.cpp
    src/db.cpp
    src/repo.cpp
    src/resolver.cpp
    src/transaction.cpp
    src/tui.cpp
    src/main.cpp
)

target_include_directories(titanpkg PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(titanpkg PRIVATE
    PkgConfig::LIBARCHIVE
    PkgConfig::LIBCURL
    PkgConfig::OPENSSL
    PkgConfig::NCURSES
)

target_compile_options(titanpkg PRIVATE
    -Wall -Wextra -Wpedantic
    $<$<CONFIG:Release>:-O2>
)

install(TARGETS titanpkg RUNTIME DESTINATION bin)

