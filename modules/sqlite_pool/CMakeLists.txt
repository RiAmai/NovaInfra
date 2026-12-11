novainfra_enable_warnings()

option(NOVAINFRA_SQLITE_POOL_BUILD_EXAMPLES "Build sqlite_pool examples" ${NOVAINFRA_BUILD_EXAMPLES})
option(NOVAINFRA_SQLITE_POOL_BUILD_BENCHMARKS "Build sqlite_pool microbenchmarks" ${NOVAINFRA_BUILD_BENCHMARKS})

set(NOVAINFRA_SQLITE_BACKEND "plain" CACHE STRING "SQLite backend: plain | sqlcipher | auto")
set_property(CACHE NOVAINFRA_SQLITE_BACKEND PROPERTY STRINGS plain sqlcipher auto)

set(NOVAINFRA_SQLCIPHER_CRYPTO "openssl" CACHE STRING
    "Crypto backend for the bundled SQLCipher amalgamation: openssl | libtomcrypt")
set_property(CACHE NOVAINFRA_SQLCIPHER_CRYPTO PROPERTY STRINGS openssl libtomcrypt)

option(NOVAINFRA_SQLITE_REQUIRE_ENCRYPTION
    "Fail the configure step unless the resolved SQLite backend is SQLCipher" OFF)

if(NOT NOVAINFRA_SQLITE_BACKEND MATCHES "^(plain|sqlcipher|auto)$")
    message(FATAL_ERROR "Unknown NOVAINFRA_SQLITE_BACKEND: ${NOVAINFRA_SQLITE_BACKEND}")
endif()

# Bundled headers are installed under novainfra/third_party/sqlite so they can
# never shadow a system <sqlite3.h>.
set(NOVAINFRA_SQLITE_BUNDLED_INCLUDEDIR "${CMAKE_INSTALL_INCLUDEDIR}/novainfra/third_party/sqlite")

# Compile the bundled amalgamation (plain sqlite3.c or SQLCipher's sqlite3.c).
function(add_sqlite_amalgamation target_name extra_defs extra_libs)
    set(_src "${CMAKE_CURRENT_SOURCE_DIR}/sqlite3.c")
    set(_hdr "${CMAKE_CURRENT_SOURCE_DIR}/sqlite3.h")

    if(NOT EXISTS "${_src}" OR NOT EXISTS "${_hdr}")
        message(FATAL_ERROR
            "Bundled amalgamation not found (modules/sqlite_pool/sqlite3.h / sqlite3.c).\n"
            "For plain SQLite: https://www.sqlite.org/download.html\n"
            "For SQLCipher: https://github.com/sqlcipher/sqlcipher")
    endif()

    enable_language(C)
    add_library(${target_name} STATIC "${_src}")
    set_target_properties(${target_name} PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
    target_include_directories(${target_name} PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<INSTALL_INTERFACE:${NOVAINFRA_SQLITE_BUNDLED_INCLUDEDIR}>)
    target_compile_definitions(${target_name} PUBLIC
        SQLITE_THREADSAFE=2
        SQLITE_DEFAULT_WAL_SYNCHRONOUS=1
        SQLITE_ENABLE_JSON1
        SQLITE_ENABLE_FTS5
        SQLITE_ENABLE_RTREE
        SQLITE_USE_URI=1
        ${extra_defs})
    target_compile_options(${target_name} PRIVATE -w)

    if(extra_libs)
        target_link_libraries(${target_name} PUBLIC ${extra_libs})
    endif()

    if(NOVAINFRA_INSTALL)
        install(TARGETS ${target_name} EXPORT NovaInfraTargets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
        install(FILES "${_hdr}" DESTINATION "${NOVAINFRA_SQLITE_BUNDLED_INCLUDEDIR}")
    endif()
endfunction()

function(resolve_sqlcipher_crypto out_def out_lib)
    if(NOVAINFRA_SQLCIPHER_CRYPTO STREQUAL "openssl")
        find_package(OpenSSL REQUIRED COMPONENTS Crypto)
        set(${out_def} "SQLCIPHER_CRYPTO_OPENSSL" PARENT_SCOPE)
        set(${out_lib} "OpenSSL::Crypto" PARENT_SCOPE)
    elseif(NOVAINFRA_SQLCIPHER_CRYPTO STREQUAL "libtomcrypt")
        find_library(LIBTOMCRYPT_LIB tomcrypt REQUIRED)
        set(${out_def} "SQLCIPHER_CRYPTO_LIBTOMCRYPT" PARENT_SCOPE)
        set(${out_lib} "${LIBTOMCRYPT_LIB}" PARENT_SCOPE)
    else()
        message(FATAL_ERROR "Unknown NOVAINFRA_SQLCIPHER_CRYPTO: ${NOVAINFRA_SQLCIPHER_CRYPTO}")
    endif()
endfunction()

# Resolve the SQLite backend. NOVAINFRA_SQLITE_DEPENDENCY tells the package
# config file how to find the same backend for consumers.
set(NOVAINFRA_SQLITE_DEPENDENCY "")
set(NOVAINFRA_SQLITE_CRYPTO_DEPENDENCY "")
set(_use_cipher FALSE)
set(_sqlite_target "")

if(NOVAINFRA_SQLITE_BACKEND STREQUAL "sqlcipher" OR NOVAINFRA_SQLITE_BACKEND STREQUAL "auto")
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(NovaInfraSQLCipher QUIET IMPORTED_TARGET sqlcipher)
    endif()

    if(TARGET PkgConfig::NovaInfraSQLCipher)
        message(STATUS "Using system SQLCipher ${NovaInfraSQLCipher_VERSION} (pkg-config)")
        set(_sqlite_target PkgConfig::NovaInfraSQLCipher)
        set(NOVAINFRA_SQLITE_DEPENDENCY "sqlcipher")
        set(_use_cipher TRUE)
    else()
        find_library(_sqlcipher_lib NAMES sqlcipher)
        find_path(_sqlcipher_inc NAMES sqlite3.h PATH_SUFFIXES sqlcipher)

        if(_sqlcipher_lib AND _sqlcipher_inc)
            message(STATUS "Using system SQLCipher at ${_sqlcipher_lib}")
            add_library(NovaInfraSQLCipher INTERFACE IMPORTED GLOBAL)
            set_target_properties(NovaInfraSQLCipher PROPERTIES
                INTERFACE_INCLUDE_DIRECTORIES "${_sqlcipher_inc}"
                INTERFACE_LINK_LIBRARIES "${_sqlcipher_lib}")
            set(_sqlite_target NovaInfraSQLCipher)
            set(NOVAINFRA_SQLITE_DEPENDENCY "sqlcipher")
            set(_use_cipher TRUE)
        elseif(NOVAINFRA_SQLITE_BACKEND STREQUAL "sqlcipher")
            message(STATUS "No system SQLCipher found - compiling bundled amalgamation "
                           "(crypto=${NOVAINFRA_SQLCIPHER_CRYPTO})")
            resolve_sqlcipher_crypto(_cipher_def _cipher_lib)
            add_sqlite_amalgamation(novainfra_sqlcipher_amalgamation "SQLITE_HAS_CODEC;${_cipher_def}" "${_cipher_lib}")
            set(_sqlite_target novainfra_sqlcipher_amalgamation)
            if(NOVAINFRA_SQLCIPHER_CRYPTO STREQUAL "openssl")
                set(NOVAINFRA_SQLITE_CRYPTO_DEPENDENCY "OpenSSL")
            endif()
            set(_use_cipher TRUE)
        elseif(NOVAINFRA_SQLITE_REQUIRE_ENCRYPTION)
            message(FATAL_ERROR
                "NovaInfra: NOVAINFRA_SQLITE_REQUIRE_ENCRYPTION=ON but NOVAINFRA_SQLITE_BACKEND=auto found no "
                "SQLCipher. Install SQLCipher (pkg-config 'sqlcipher') or set NOVAINFRA_SQLITE_BACKEND=sqlcipher "
                "to compile the bundled SQLCipher amalgamation.")
        else()
            message(WARNING
                "NovaInfra: NOVAINFRA_SQLITE_BACKEND=auto found no SQLCipher; building with plain SQLite. "
                "Databases will NOT be encrypted; a pool opened with PoolOptions::encryptionKey throws. "
                "Set NOVAINFRA_SQLITE_BACKEND=sqlcipher or NOVAINFRA_SQLITE_REQUIRE_ENCRYPTION=ON to require "
                "encryption.")
        endif()
    endif()
endif()

if(NOT _use_cipher)
    find_package(SQLite3 QUIET)

    if(SQLite3_FOUND)
        message(STATUS "Using system SQLite ${SQLite3_VERSION}")
        set(_sqlite_target SQLite::SQLite3)
        set(NOVAINFRA_SQLITE_DEPENDENCY "SQLite3")
    else()
        find_package(PkgConfig QUIET)
        if(PkgConfig_FOUND)
            pkg_check_modules(NovaInfraSQLite3 QUIET IMPORTED_TARGET sqlite3)
        endif()

        if(TARGET PkgConfig::NovaInfraSQLite3)
            message(STATUS "Using system SQLite ${NovaInfraSQLite3_VERSION} (pkg-config)")
            set(_sqlite_target PkgConfig::NovaInfraSQLite3)
            set(NOVAINFRA_SQLITE_DEPENDENCY "sqlite-pkg")
        else()
            message(STATUS "No system SQLite found - compiling bundled amalgamation")
            add_sqlite_amalgamation(novainfra_sqlite3_amalgamation "" "")
            set(_sqlite_target novainfra_sqlite3_amalgamation)
        endif()
    endif()
endif()

set(NOVAINFRA_SQLITE_DEPENDENCY "${NOVAINFRA_SQLITE_DEPENDENCY}" PARENT_SCOPE)
set(NOVAINFRA_SQLITE_CRYPTO_DEPENDENCY "${NOVAINFRA_SQLITE_CRYPTO_DEPENDENCY}" PARENT_SCOPE)

if(NOVAINFRA_SQLITE_REQUIRE_ENCRYPTION AND NOT _use_cipher)
    message(FATAL_ERROR
        "NovaInfra: NOVAINFRA_SQLITE_REQUIRE_ENCRYPTION=ON requires NOVAINFRA_SQLITE_BACKEND=sqlcipher or auto "
        "(currently '${NOVAINFRA_SQLITE_BACKEND}').")
endif()

if(_use_cipher)
    message(STATUS "sqlite_pool: encryption ENABLED (SQLCipher)")
else()
    message(STATUS "sqlite_pool: encryption DISABLED (plain SQLite)")
endif()

file(GLOB SQLITE_POOL_PUBLIC_HEADERS "include/novainfra/sqlite_pool/*.h")
file(GLOB SQLITE_POOL_SRCS "src/*.cpp")

add_library(novainfra_sqlite_pool ${SQLITE_POOL_SRCS} ${SQLITE_POOL_PUBLIC_HEADERS})
add_library(NovaInfra::SqlitePool ALIAS novainfra_sqlite_pool)
target_compile_features(novainfra_sqlite_pool PUBLIC cxx_std_17)
target_include_directories(novainfra_sqlite_pool PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_link_libraries(novainfra_sqlite_pool PUBLIC NovaInfra::Core ${_sqlite_target} Threads::Threads)

if(_use_cipher)
    target_compile_definitions(novainfra_sqlite_pool PUBLIC NOVAINFRA_SQLITE_POOL_USE_SQLCIPHER)
    # Declares sqlite3_key() in SQLCipher's sqlite3.h; only our sources need it.
    target_compile_definitions(novainfra_sqlite_pool PRIVATE SQLITE_HAS_CODEC)
endif()

novainfra_configure_library(novainfra_sqlite_pool SqlitePool)
novainfra_install_headers()

if(NOVAINFRA_SQLITE_POOL_BUILD_EXAMPLES)
    add_executable(example_sqlite_pool examples/sqlite_pool_example.cpp)
    target_link_libraries(example_sqlite_pool PRIVATE NovaInfra::SqlitePool)
endif()

if(NOVAINFRA_SQLITE_POOL_BUILD_BENCHMARKS)
    add_executable(novainfra_sqlite_pool_benchmarks benchmarks/sqlite_pool_benchmarks.cpp)
    target_link_libraries(novainfra_sqlite_pool_benchmarks PRIVATE NovaInfra::SqlitePool Threads::Threads)
endif()

if(NOVAINFRA_BUILD_TESTS)
    add_subdirectory(tests)
endif()
