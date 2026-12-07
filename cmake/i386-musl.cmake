# Toolchain: static i386 musl runtime, statically linked libc++, host SDL via
# the static-dlopen bootstrap.
#
# Requires:
#   MUSL_SYSROOT      tools/build_musl_i386.sh install prefix
#   LIBCXX_INCLUDE    directory containing __config_site (build/libcxx-musl/include)
#   MUSL_LIBCC        build/libcxx-musl/../toolchain libc++.a directory
#
# Example:
#   cmake -S . -B build-musl -G Ninja \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/i386-musl.cmake \
#         -DMUSL_SYSROOT=$PWD/toolchain/i386-musl \
#         -DLIBCXX_INCLUDE=$PWD/build/libcxx-musl/include

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR i386)
set(CMAKE_C_COMPILER gcc)
set(CMAKE_CXX_COMPILER g++)

set(CMAKE_TRY_COMPILE_PLATFORM_VARIABLES MUSL_SYSROOT LIBCXX_INCLUDE MEW4G_ENABLE_LTO)
get_filename_component(_mew4g_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(MUSL_SYSROOT "${_mew4g_root}/toolchain/i386-musl" CACHE PATH "i386 musl sysroot")
set(LIBCXX_INCLUDE "${_mew4g_root}/build/libcxx-musl/include" CACHE PATH "generated libc++ include dir")

# Keep the archiver on the same toolchain as the compiler. CMake derives the
# gcc-ar/gcc-ranlib name from the compiler name, so a build tree carried over
# from an older GCC pins gcc-ar-<old major>: static archives and CMake's
# IPO/LTO probe then fail on a toolchain that no longer has that binary.
set(CMAKE_C_COMPILER_AR gcc-ar)
set(CMAKE_CXX_COMPILER_AR gcc-ar)
set(CMAKE_C_COMPILER_RANLIB gcc-ranlib)
set(CMAKE_CXX_COMPILER_RANLIB gcc-ranlib)

# The compiler checks need the sysroot and libc++ before project() can run.
# Bootstrap them here, once per toolchain configuration, without recursing
# from CMake's try_compile projects. The normal target build then consumes
# them.
if(CMAKE_SOURCE_DIR STREQUAL _mew4g_root)
  # Record the toolchain identity in the stamp so switching compilers rebuilds
  # musl/libc++/libunwind instead of leaving a sysroot from the old one behind.
  # The sysroot itself is never LTO-built (see tools/build_musl_i386.sh), so
  # MEW4G_ENABLE_LTO does not take part in the stamp.
  function(_mew4g_tool_version tool out)
    execute_process(COMMAND "${tool}" -dumpfullversion
        OUTPUT_VARIABLE _ver OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET
        RESULT_VARIABLE _rc)
    if(NOT _rc EQUAL 0 OR NOT _ver)
      execute_process(COMMAND "${tool}" --version
          OUTPUT_VARIABLE _ver OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
      string(REGEX REPLACE "\n.*" "" _ver "${_ver}")
    endif()
    set(${out} "${_ver}" PARENT_SCOPE)
  endfunction()

  # Use the compiler this build tree is pinned to, so the sysroot is built by
  # the same GCC that links the runtime (PATH may resolve the name elsewhere).
  set(_mew4g_bootstrap_cc "$CACHE{CMAKE_C_COMPILER}")
  if(NOT _mew4g_bootstrap_cc)
    set(_mew4g_bootstrap_cc "${CMAKE_C_COMPILER}")
  endif()
  set(_mew4g_bootstrap_cxx "$CACHE{CMAKE_CXX_COMPILER}")
  if(NOT _mew4g_bootstrap_cxx)
    set(_mew4g_bootstrap_cxx "${CMAKE_CXX_COMPILER}")
  endif()
  set(_mew4g_bootstrap_ar "$CACHE{CMAKE_C_COMPILER_AR}")
  if(NOT _mew4g_bootstrap_ar)
    set(_mew4g_bootstrap_ar "${CMAKE_C_COMPILER_AR}")
  endif()
  set(_mew4g_bootstrap_ranlib "$CACHE{CMAKE_C_COMPILER_RANLIB}")
  if(NOT _mew4g_bootstrap_ranlib)
    set(_mew4g_bootstrap_ranlib "${CMAKE_C_COMPILER_RANLIB}")
  endif()
  _mew4g_tool_version("${_mew4g_bootstrap_cc}" _mew4g_cc_version)
  _mew4g_tool_version("${_mew4g_bootstrap_cxx}" _mew4g_cxx_version)
  _mew4g_tool_version("${_mew4g_bootstrap_ar}" _mew4g_ar_version)

  set(_mew4g_stamp "${MUSL_SYSROOT}/.mew4g-toolchain-flags")
  set(_mew4g_flags "optimization=Os-v2"
      "cc=${_mew4g_bootstrap_cc} ${_mew4g_cc_version}"
      "cxx=${_mew4g_bootstrap_cxx} ${_mew4g_cxx_version}"
      "ar=${_mew4g_bootstrap_ar} ${_mew4g_ar_version}")
  list(JOIN _mew4g_flags ";" _mew4g_flags)
  set(_mew4g_old_flags "")
  if(EXISTS "${_mew4g_stamp}")
    file(READ "${_mew4g_stamp}" _mew4g_old_flags)
  endif()
  if(NOT _mew4g_old_flags STREQUAL _mew4g_flags OR
     NOT EXISTS "${MUSL_SYSROOT}/lib/libc.a" OR
     NOT EXISTS "${MUSL_SYSROOT}/lib/libc++.a" OR
     NOT EXISTS "${MUSL_SYSROOT}/lib/libc++abi.a" OR
     NOT EXISTS "${MUSL_SYSROOT}/lib/libunwind.a" OR
     NOT EXISTS "${LIBCXX_INCLUDE}/__config_site")
    message(STATUS "Bootstrapping i386 musl, libc++ and libunwind (${_mew4g_flags})")
    foreach(_script build_musl_i386.sh build_libcxx_musl.sh build_libunwind_musl.sh)
      execute_process(COMMAND "${CMAKE_COMMAND}" -E env
        "MUSL_PREFIX=${MUSL_SYSROOT}" "MUSL_SYSROOT=${MUSL_SYSROOT}"
        "LIBCXX_INCLUDE=${LIBCXX_INCLUDE}"
        "CC=${_mew4g_bootstrap_cc}" "CXX=${_mew4g_bootstrap_cxx}"
        "AR=${_mew4g_bootstrap_ar}" "RANLIB=${_mew4g_bootstrap_ranlib}"
        sh "${_mew4g_root}/tools/${_script}"
        WORKING_DIRECTORY "${_mew4g_root}"
        RESULT_VARIABLE _mew4g_bootstrap_result)
      if(NOT _mew4g_bootstrap_result EQUAL 0)
        message(FATAL_ERROR "Failed to bootstrap ${_script}: ${_mew4g_bootstrap_result}")
      endif()
    endforeach()
    file(WRITE "${_mew4g_stamp}" "${_mew4g_flags}")
  endif()
endif()
if(NOT MUSL_SYSROOT)
  message(FATAL_ERROR "MUSL_SYSROOT is required (run tools/build_musl_i386.sh)")
endif()
if(NOT EXISTS "${MUSL_SYSROOT}/lib/libc.a")
  message(FATAL_ERROR
      "MUSL_SYSROOT does not contain an installed musl: ${MUSL_SYSROOT}\n"
      "Run tools/build_musl_i386.sh first.")
endif()
if(NOT LIBCXX_INCLUDE)
  message(FATAL_ERROR "LIBCXX_INCLUDE is required (run tools/build_libcxx_musl.sh)")
endif()
if(NOT EXISTS "${LIBCXX_INCLUDE}/__config_site")
  message(FATAL_ERROR
      "LIBCXX_INCLUDE has no generated __config_site: ${LIBCXX_INCLUDE}\n"
      "Run tools/build_libcxx_musl.sh first.")
endif()
if(NOT EXISTS "${MUSL_SYSROOT}/lib/libc++.a" OR
   NOT EXISTS "${MUSL_SYSROOT}/lib/libc++abi.a" OR
   NOT EXISTS "${MUSL_SYSROOT}/lib/libunwind.a")
  message(FATAL_ERROR
      "The sysroot is missing libc++/libc++abi/libunwind: ${MUSL_SYSROOT}/lib\n"
      "Run tools/build_libcxx_musl.sh and tools/build_libunwind_musl.sh first.")
endif()

set(_mew4g_musl_common
    "-m32 -fno-pie -fno-stack-protector --sysroot=${MUSL_SYSROOT} -B${MUSL_SYSROOT}/lib -idirafter /usr/include -idirafter /usr/include/x86_64-linux-gnu")

set(CMAKE_C_FLAGS_INIT "${_mew4g_musl_common}")
set(CMAKE_CXX_FLAGS_INIT "${_mew4g_musl_common} -nostdinc++ -I${LIBCXX_INCLUDE} -I${CMAKE_SOURCE_DIR}/third_party/libcxx/include")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-static -no-pie -L${MUSL_SYSROOT}/lib")

# No default C++ runtime: libc++ is provided explicitly. The empty libstdc++
# archive in the sysroot only satisfies CMake's compiler probes.
set(CMAKE_CXX_STANDARD_LIBRARIES "" CACHE STRING "" FORCE)

set(CMAKE_POSITION_INDEPENDENT_CODE OFF CACHE BOOL "" FORCE)
set(MEW4G_STATIC_MUSL ON CACHE BOOL "" FORCE)
set(MEW4G_DXVK OFF CACHE BOOL "" FORCE)
