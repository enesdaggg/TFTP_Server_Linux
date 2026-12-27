cmake_minimum_required(VERSION 3.22)
project(tftp-server LANGUAGES C)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "tftp-server builds only on Linux")
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

option(SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

add_executable(tftp-server
  src/log.c
  src/main.c
  src/netascii.c
  src/packet.c
  src/server.c
  src/signals.c
  src/storage.c
  src/transfer.c
)
add_executable(test-signals tests/test_signals.c src/signals.c)
target_include_directories(test-signals PRIVATE src)

foreach(target IN ITEMS tftp-server test-signals)
  set_target_properties(${target} PROPERTIES
    C_STANDARD 17
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
  )
  target_compile_definitions(${target} PRIVATE _GNU_SOURCE)
  target_compile_options(${target} PRIVATE
    -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wformat=2
    -Wstrict-prototypes -Wmissing-prototypes
  )
  if(SANITIZE)
    target_compile_options(${target} PRIVATE
      -fsanitize=address,undefined -fno-sanitize-recover=all)
    target_link_options(${target} PRIVATE -fsanitize=address,undefined)
  endif()
endforeach()

include(GNUInstallDirs)
install(TARGETS tftp-server RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

enable_testing()
add_test(NAME signals COMMAND test-signals)
find_package(Python3 3.8 COMPONENTS Interpreter)
if(Python3_FOUND)
  add_test(NAME end-to-end
    COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_server.py)
  set_tests_properties(end-to-end PROPERTIES
    ENVIRONMENT "TFTP_SERVER=$<TARGET_FILE:tftp-server>"
    TIMEOUT 120)
endif()
