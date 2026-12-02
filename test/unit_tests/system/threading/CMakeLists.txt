set(target_name system_threading)

find_package(Threads REQUIRED)

add_executable( ${target_name}
  ${DEVICE_OS_DIR}/system/src/active_object.cpp
  ${DEVICE_OS_DIR}/hal/src/gcc/interrupts_hal.cpp
  ${DEVICE_OS_DIR}/hal/src/gcc/timer_hal.cpp
  concurrent_hal_fake.cpp
  system_threading.cpp
  main.cpp
)

target_compile_definitions( ${target_name}
  PRIVATE PLATFORM_ID=3
  PRIVATE PLATFORM_THREADING=1
  PRIVATE PARTICLE_GTHREAD_INCLUDED=1
)

target_compile_options( ${target_name}
  PRIVATE ${COVERAGE_CFLAGS}
)

target_include_directories( ${target_name}
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
  PRIVATE ${TEST_DIR}
  PRIVATE ${DEVICE_OS_DIR}/hal/inc
  PRIVATE ${DEVICE_OS_DIR}/hal/shared
  PRIVATE ${DEVICE_OS_DIR}/hal/src/gcc
  PRIVATE ${DEVICE_OS_DIR}/services/inc
  PRIVATE ${DEVICE_OS_DIR}/system/inc
  PRIVATE ${DEVICE_OS_DIR}/wiring/inc
  PRIVATE ${DEVICE_OS_DIR}/dynalib/inc
)

target_link_libraries( ${target_name}
  Threads::Threads
)

catch_discover_tests( ${target_name}
  TEST_PREFIX ${target_name}_
)
