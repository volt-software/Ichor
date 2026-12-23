include(CTest)
include(Catch)

option(ICHOR_SKIP_EXTERNAL_TESTS "When running tests in containers, etcd and redis aren't running. This option skips those." OFF)

file(GLOB_RECURSE PROJECT_TEST_SOURCES ${ICHOR_TOP_DIR}/test/*.cpp)
# Not tests themselves
list(FILTER PROJECT_TEST_SOURCES EXCLUDE REGEX "/test/Support/")
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wno-maybe-uninitialized ") # Catch2 has something that triggers gcc.
endif()

# Linked into every test: Support/TestEnvironment.cpp gives each test process its own working directory, so that ctest can run them in parallel.
# Compiled once, and the tests take only its object: a library linking ichor would put libichor.a on the link line twice, which gcc's LTO with mold
# doesn't survive (undefined symbols).
add_library(ichor_test_support OBJECT ${ICHOR_TOP_DIR}/test/Support/TestEnvironment.cpp)
target_link_libraries(ichor_test_support PRIVATE ichor Catch2::Catch2)
target_compile_definitions(ichor_test_support PRIVATE CATCH_CONFIG_FAST_COMPILE)

# Every test starts with including Common.h, which is most of the work of compiling the smaller ones (Catch2, DependencyManager.h): precompiled
# once and shared. Not with clang-tidy, which would then not check what Common.h includes. The variants of a test (TEST_URING, ...) define a
# macro that Common.h doesn't use, which compilers allow when using a precompiled header.
# The precompiled header has its own target, so that it doesn't depend on which tests are built.
# Not with gcc without optimizations: fmt then does #pragma GCC optimize("Og") between a push_options and a pop_options, which defines __OPTIMIZE__
# and takes it away again, but gcc's precompiled header keeps it defined. The tests (and glibc's headers) would think they are optimized.
set(ICHOR_TEST_PCH OFF)
if(NOT ICHOR_RUN_CLANG_TIDY AND NOT CMAKE_DISABLE_PRECOMPILE_HEADERS AND
        NOT (CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND NOT CMAKE_BUILD_TYPE MATCHES "^(Release|RelWithDebInfo|MinSizeRel)$"))
    set(ICHOR_TEST_PCH ON)
    add_library(ichor_test_pch OBJECT ${ICHOR_TOP_DIR}/test/Support/PrecompiledHeader.cpp)
    target_link_libraries(ichor_test_pch PRIVATE ${CMAKE_THREAD_LIBS_INIT} ichor Catch2::Catch2WithMain)
    target_compile_definitions(ichor_test_pch PRIVATE CATCH_CONFIG_FAST_COMPILE)
    target_precompile_headers(ichor_test_pch PRIVATE ${ICHOR_TOP_DIR}/test/Common.h)
endif()

function(ichor_test_use_pch target)
    if(ICHOR_TEST_PCH)
        target_precompile_headers(${target} REUSE_FROM ichor_test_pch)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            # gcc silently compiles without a precompiled header it can't use
            target_compile_options(${target} PRIVATE -Winvalid-pch)
        endif()
    endif()
endfunction()

# Tests split over several files, which are compiled in parallel: <test>.cpp and the files in <test>/. What the files in <test>/Shared/
# compile is the same for every variant of the test (TEST_URING, ...), so they are compiled once.
foreach(splitTest ServicesTests)
    list(FILTER PROJECT_TEST_SOURCES EXCLUDE REGEX "/test/${splitTest}/")
    file(GLOB ICHOR_TEST_SOURCES_${splitTest} ${ICHOR_TOP_DIR}/test/${splitTest}/*.cpp)
    file(GLOB sharedSources ${ICHOR_TOP_DIR}/test/${splitTest}/Shared/*.cpp)
    if(sharedSources)
        add_library(${splitTest}_shared OBJECT ${sharedSources})
        target_link_libraries(${splitTest}_shared PRIVATE ${CMAKE_THREAD_LIBS_INIT} ichor Catch2::Catch2WithMain)
        # SPLIT_TEST_SHARED: what they compile mustn't depend on the variant, which they don't know (e.g. ServicesTests.h)
        target_compile_definitions(${splitTest}_shared PRIVATE CATCH_CONFIG_FAST_COMPILE SPLIT_TEST_SHARED)
        ichor_test_use_pch(${splitTest}_shared)
        list(APPEND ICHOR_TEST_SOURCES_${splitTest} $<TARGET_OBJECTS:${splitTest}_shared>)
    endif()
endforeach()

# Tests that include something before Common.h, which the precompiled header would put after it: StlRegressionTests checks that system
# headers defining macros that clash with names in Ichor's headers can come first.
set(ICHOR_TESTS_WITHOUT_PCH StlRegressionTests)

function(ichor_add_test target source)
    get_filename_component(sourceName ${source} NAME_WE)
    add_executable(${target} ${source} ${ICHOR_TEST_SOURCES_${sourceName}} $<TARGET_OBJECTS:ichor_test_support>)
    target_link_libraries(${target} ${CMAKE_THREAD_LIBS_INIT})
    target_link_libraries(${target} ichor)
    target_link_libraries(${target} Catch2::Catch2WithMain)
    target_compile_definitions(${target} PUBLIC CATCH_CONFIG_FAST_COMPILE ${ARGN})
    if(NOT sourceName IN_LIST ICHOR_TESTS_WITHOUT_PCH)
        ichor_test_use_pch(${target})
    endif()
endfunction()

foreach(filename ${PROJECT_TEST_SOURCES})
    get_filename_component(testname ${filename} NAME_WE)

    if((WIN32 OR APPLE) AND (${testname} STREQUAL "TcpTests" OR ${testname} STREQUAL "HttpHostSocketTests" OR ${testname} STREQUAL "HttpConnectionSocketTests"))
        continue()
    endif()


    if(${testname} MATCHES "^OpenSSL" AND NOT ICHOR_USE_OPENSSL)
        continue()
    endif()

    if(${testname} MATCHES "^Ws" AND (WIN32 OR APPLE OR NOT ICHOR_USE_BOOST_BEAST OR (ICHOR_SKIP_EXTERNAL_TESTS AND ICHOR_AARCH64)))
        continue()
    endif()


    if(NOT ${testname} STREQUAL "HttpEndToEndTests" AND NOT ${testname} STREQUAL "EtcdTests" AND NOT ${testname} STREQUAL "AsyncFileIOTests_uring")
        ichor_add_test(${testname} ${filename})
    endif()

    # We want to build them, but not run/discover them.
    if(ICHOR_SKIP_EXTERNAL_TESTS AND (${testname} STREQUAL "EtcdTests" OR ${testname} STREQUAL "RedisTests" OR ${testname} STREQUAL "HttpEndToEndTests"))
        continue()
    endif()
    if(ICHOR_SKIP_EXTERNAL_TESTS)
        target_compile_definitions(${testname} PUBLIC ICHOR_SKIP_EXTERNAL_TESTS)
    endif()
    if(${testname} STREQUAL "AsyncFileIOTests_uring")
        if(ICHOR_USE_LIBURING AND NOT (ICHOR_SKIP_EXTERNAL_TESTS AND ICHOR_AARCH64))
            ichor_add_test(${testname} ${filename})
            catch_discover_tests(${testname})
            continue()
        else()
            continue()
        endif()
    endif()
    if(ICHOR_USE_LIBURING AND NOT (ICHOR_SKIP_EXTERNAL_TESTS AND ICHOR_AARCH64))
        if(${testname} STREQUAL "TcpTests" OR ${testname} STREQUAL "HttpHostSocketTests" OR ${testname} STREQUAL "HttpConnectionSocketTests" OR ${testname} STREQUAL "ServicesTests" OR ${testname} STREQUAL "CoroutineTests" OR ${testname} STREQUAL "HttpEndToEndTests" OR ${testname} STREQUAL "EtcdTests")
            ichor_add_test(${testname}_uring ${filename} TEST_URING)
            if(${testname} STREQUAL "EtcdTests")
                # The tests share the etcd server: its keys, and authentication, which the v2 test turns on and off
                catch_discover_tests(${testname}_uring PROPERTIES RESOURCE_LOCK etcd)
            else()
                catch_discover_tests(${testname}_uring)
            endif()
        endif()
    endif()
    if(ICHOR_USE_SDEVENT AND NOT (ICHOR_SKIP_EXTERNAL_TESTS AND ICHOR_AARCH64))
        if(${testname} STREQUAL "ServicesTests" OR ${testname} STREQUAL "CoroutineTests")
            ichor_add_test(${testname}_sdevent ${filename} TEST_SDEVENT)
            catch_discover_tests(${testname}_sdevent)
        endif()
    endif()
    if(ICHOR_USE_BOOST_BEAST AND NOT (ICHOR_SKIP_EXTERNAL_TESTS AND ICHOR_AARCH64))
        if(${testname} STREQUAL "HttpEndToEndTests" OR ${testname} STREQUAL "EtcdTests")
            ichor_add_test(${testname}_boost ${filename} TEST_BOOST)
            if(${testname} STREQUAL "EtcdTests")
                catch_discover_tests(${testname}_boost PROPERTIES RESOURCE_LOCK etcd)
            else()
                catch_discover_tests(${testname}_boost)
            endif()
        endif()
    endif()

    if(NOT ${testname} STREQUAL "HttpEndToEndTests" AND NOT ${testname} STREQUAL "EtcdTests")
        if(${testname} STREQUAL "RedisTests")
            # The tests share the redis server and its keys
            catch_discover_tests(${testname} PROPERTIES RESOURCE_LOCK redis)
        else()
            catch_discover_tests(${testname})
        endif()
    endif()
endforeach()

# A failing assertion terminates the process, which Catch2 can't test: these check what AssertFailure prints instead.
add_executable(AssertFailure ${ICHOR_TOP_DIR}/test/Support/AssertFailure.cpp)
target_link_libraries(AssertFailure ichor)
set(ICHOR_ASSERT_FAILURE_MESSAGE "Assertion (`value == 1` )?failed: value is 2 instead of 1")
add_test(NAME "AssertTests: ICHOR_ASSERT_ALWAYS prints the condition and message"
        COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:AssertFailure> -DMODE=always "-DEXPECTED=${ICHOR_ASSERT_FAILURE_MESSAGE}" -P ${ICHOR_TOP_DIR}/test/Support/CheckAssertFailure.cmake)
add_test(NAME "AssertTests: ICHOR_ASSERT prints the condition and message when hardening"
        COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:AssertFailure> -DMODE=hardened "-DEXPECTED=${ICHOR_ASSERT_FAILURE_MESSAGE}|isn't checked without hardening" -P ${ICHOR_TOP_DIR}/test/Support/CheckAssertFailure.cmake)
add_test(NAME "AssertTests: removing a service that a waiting coroutine is about terminates when hardening"
        COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:AssertFailure> -DMODE=removed-service "-DEXPECTED=is removed while coroutine for evt|isn't checked without hardening" -P ${ICHOR_TOP_DIR}/test/Support/CheckAssertFailure.cmake)
add_test(NAME "AssertTests: getProperty() of a missing property names it"
        COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:AssertFailure> -DMODE=missing-property "-DEXPECTED=property .Port. is missing or isn't a" -P ${ICHOR_TOP_DIR}/test/Support/CheckAssertFailure.cmake)
add_test(NAME "AssertTests: a Filter in the properties of a service terminates when hardening"
        COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:AssertFailure> -DMODE=filter-property "-DEXPECTED=doesn't read a Filter from the properties|isn't checked without hardening" -P ${ICHOR_TOP_DIR}/test/Support/CheckAssertFailure.cmake)
add_test(NAME "AssertTests: registering a dependency after the service was inserted terminates when hardening"
        COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:AssertFailure> -DMODE=late-registration "-DEXPECTED=IProvided.* after the service was inserted: dependencies are registered in the constructor|isn't checked without hardening" -P ${ICHOR_TOP_DIR}/test/Support/CheckAssertFailure.cmake)
if(ICHOR_HAVE_STD_STACKTRACE AND NOT ICHOR_USE_LIBCPP)
    # " 0# " is the first frame of libstdc++'s formatting of a std::stacktrace
    add_test(NAME "AssertTests: failed assertions print a stack trace"
            COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:AssertFailure> -DMODE=always "-DEXPECTED= 0# " -P ${ICHOR_TOP_DIR}/test/Support/CheckAssertFailure.cmake)
endif()
