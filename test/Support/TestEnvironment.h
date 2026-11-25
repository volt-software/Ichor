#pragma once

// Defined in TestEnvironment.cpp, which is compiled without the tests' precompiled header (test/CMakeLists.txt)

/// Whether TestEnvironment.cpp is compiled with optimizations (__OPTIMIZE__)
[[nodiscard]] bool testEnvironmentCompiledOptimized() noexcept;
