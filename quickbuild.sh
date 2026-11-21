#!/bin/bash

curr=`basename $(pwd)`

if [[ "$curr" != "build" ]]; then
  echo "Not in build directory"
  exit 1;
fi

. ../build_common.sh

trap cleanup SIGINT SIGTERM

POSITIONAL_ARGS=()
ASAN=1
TSAN=0
BUILDTYPE="Debug"
RUN_EXAMPLES=0
RUN_BENCHMARKS=0
RUN_TESTS=1
IODEBUG=0
DEBUG=0
COROUTINEDEBUG=0
STLDEBUG=0
CCOMP=clang-19
CXXCOMP=clang++-19
BOOST=0
SPDLOG=0
HIREDIS=0
URING=1
SDEVENT=0
MOLD=1
LD_PATH=
FORCE_32=0
FORCE_32_TOOLCHAIN=
NO_BUILD=0
CXX_STANDARD=23
C_STANDARD=17
OPTIMIZE_FMT_FOR_SIZE=0
MIMALLOC=1
OPENSSL=1
NO_EXCEPTIONS=0
VERIFY_HEADERS=0
CLANG_TIDY=0

while [[ $# -gt 0 ]]; do
  case $1 in
    --gcc)
      CCOMP=gcc
      CXXCOMP=g++
      LD_PATH="/opt/gcc/14/lib64/"
      shift # past value
      ;;
    --oldgcc)
      CCOMP=gcc-12
      CXXCOMP=g++-12
      shift # past value
      ;;
    --oldclang)
      CCOMP=clang-16
      CXXCOMP=clang++-16
      shift # past value
      ;;
    --newclang)
      CCOMP=clang-23
      CXXCOMP=clang++-23
      shift # past value
      ;;
    --tsan)
      ASAN=0
      TSAN=1
      shift # past value
      ;;
    --nosan)
      ASAN=0
      TSAN=0
      shift # past value
      ;;
    --release)
      ASAN=0
      TSAN=0
      BUILDTYPE="Release"
      shift # past value
      ;;
    --iodebug)
      IODEBUG=1
      shift # past value
      ;;
    --debug)
      DEBUG=1
      shift # past value
      ;;
    --coroutinedebug)
      COROUTINEDEBUG=1
      shift # past value
      ;;
    --stldebug)
      STLDEBUG=1
      shift # past value
      ;;
    --examples)
      RUN_EXAMPLES=1
      shift # past value
      ;;
    --benchmarks)
      RUN_BENCHMARKS=1
      shift # past value
      ;;
    --no-tests)
      RUN_TESTS=0
      shift # past value
      ;;
    --boost)
      BOOST=1
      shift # past value
      ;;
    --spdlog)
      SPDLOG=1
      shift # past value
      ;;
    --hiredis)
      HIREDIS=1
      shift # past value
      ;;
    --no-uring)
      URING=0
      shift # past value
      ;;
    --sdevent)
      SDEVENT=1
      shift # past value
      ;;
    --no-mold)
      MOLD=0
      shift # past value
      ;;
    --32)
      FORCE_32=1
      FORCE_32_TOOLCHAIN=-DCMAKE_TOOLCHAIN_FILE=../toolchain-i386.cmake
      shift # past value
      ;;
    --no-build)
      NO_BUILD=1
      shift # past value
      ;;
    --cpp20)
      CXX_STANDARD=20
      shift # past value
      ;;
    --cpp23)
      CXX_STANDARD=23
      shift # past value
      ;;
    --cpp26)
      CXX_STANDARD=26
      shift # past value
      ;;
    --c23)
      C_STANDARD=23
      shift # past value
      ;;
    --fmt-size)
      OPTIMIZE_FMT_FOR_SIZE=1
      shift # past value
      ;;
    --no-mimalloc)
      MIMALLOC=0
      shift # past value
      ;;
    --no-openssl)
      OPENSSL=0
      shift # past value
      ;;
    --no-exceptions)
      NO_EXCEPTIONS=1
      shift # past value
      ;;
    --verify-headers)
      VERIFY_HEADERS=1
      shift # past value
      ;;
    --clang-tidy)
      CLANG_TIDY=1
      shift # past value
      ;;
    -*|--*)
      echo "Unknown option $1"
      exit 1
      ;;
    *)
      POSITIONAL_ARGS+=("$1") # save positional arg
      shift # past argument
      ;;
  esac
done

set -- "${POSITIONAL_ARGS[@]}" # restore positional parameters

if [[ -n "$LD_PATH" ]]; then
  if [[ -n "$LD_LIBRARY_PATH" ]]; then
    export LD_LIBRARY_PATH=$LD_PATH:$LD_LIBRARY_PATH
  else
    export LD_LIBRARY_PATH=$LD_PATH
  fi
fi

if [[ "$NO_BUILD" -ne 1 ]]; then
  rm -rf ./*
  rm -rf ../bin/*

  CC=${CCOMP} CXX=${CXXCOMP} cmake -DCMAKE_BUILD_TYPE=${BUILDTYPE} -DICHOR_CXX_STANDARD=${CXX_STANDARD} -DICHOR_C_STANDARD=${C_STANDARD} -DICHOR_REMOVE_SOURCE_NAMES=0 -DICHOR_ENABLE_INTERNAL_DEBUGGING=${DEBUG} -DICHOR_ENABLE_INTERNAL_IO_DEBUGGING=${IODEBUG} -DICHOR_ENABLE_INTERNAL_COROUTINE_DEBUGGING=${COROUTINEDEBUG} -DICHOR_ENABLE_INTERNAL_STL_DEBUGGING=${STLDEBUG} -DICHOR_ARCH_OPTIMIZATION=X86_64_AVX2 -DICHOR_USE_BACKWARD=0 -DICHOR_USE_BOOST_BEAST=${BOOST} -DICHOR_USE_HIREDIS=${HIREDIS} -DICHOR_USE_LIBCPP=0 -DICHOR_USE_SANITIZERS=${ASAN} -DICHOR_USE_THREAD_SANITIZER=${TSAN} -DICHOR_BUILD_TESTING=${RUN_TESTS} -DICHOR_USE_MOLD=${MOLD} -DICHOR_USE_SDEVENT=${SDEVENT} -DICHOR_USE_SPDLOG=${SPDLOG} -DICHOR_USE_LIBURING=${URING} -DICHOR_FORCE_32_BIT=${FORCE_32} -DICHOR_OPTIMIZE_FMT_FOR_SIZE=${OPTIMIZE_FMT_FOR_SIZE} -DICHOR_USE_MIMALLOC=${MIMALLOC} -DICHOR_USE_OPENSSL=${OPENSSL} -DICHOR_DISABLE_EXCEPTIONS=${NO_EXCEPTIONS} -DICHOR_VERIFY_INTERFACE_HEADERS=${VERIFY_HEADERS} -DICHOR_RUN_CLANG_TIDY=${CLANG_TIDY} ${FORCE_32_TOOLCHAIN} -GNinja .. || exit 1

  if [[ $CLANG_TIDY -eq 1 ]]; then
    ninja_clang_tidy || exit 1
  else
    ninja || exit 1
  fi

  if [[ $VERIFY_HEADERS -eq 1 ]]; then
    ninja all_verify_interface_header_sets || exit 1
  fi
fi

if [[ $RUN_TESTS -eq 1 ]]; then
  run_tests || exit 1
fi

if [[ $RUN_EXAMPLES -eq 1 ]]; then
  run_examples $BOOST $URING $SDEVENT
fi

if [[ $RUN_BENCHMARKS -eq 1 ]]; then
  run_benchmarks
fi

if command -v checksec --help &> /dev/null
then
  checksec --file=../bin/ichor_tcp_example
fi
