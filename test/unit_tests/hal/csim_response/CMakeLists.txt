set(target_name hal_csim_response)

# Runs the real AT parser against a scripted modem stream, so that modem quirks seen in the field
# (e.g. a command echo split across lines) can be reproduced without hardware
add_executable( ${target_name}
  csim_response.cpp
  ${DEVICE_OS_DIR}/hal/network/ncp_client/quectel/csim_response.cpp
  ${DEVICE_OS_DIR}/hal/network/ncp/at_parser/at_command.cpp
  ${DEVICE_OS_DIR}/hal/network/ncp/at_parser/at_parser.cpp
  ${DEVICE_OS_DIR}/hal/network/ncp/at_parser/at_parser_impl.cpp
  ${DEVICE_OS_DIR}/hal/network/ncp/at_parser/at_response.cpp
  ${DEVICE_OS_DIR}/services/src/stream.cpp
)

target_compile_definitions( ${target_name}
  PRIVATE PLATFORM_ID=3
)

target_include_directories( ${target_name}
  PRIVATE ${TEST_DIR}
  PRIVATE ${DEVICE_OS_DIR}/hal/inc
  PRIVATE ${DEVICE_OS_DIR}/hal/shared
  PRIVATE ${DEVICE_OS_DIR}/hal/src/gcc
  PRIVATE ${DEVICE_OS_DIR}/hal/network/ncp/at_parser
  PRIVATE ${DEVICE_OS_DIR}/hal/network/ncp_client/quectel
  PRIVATE ${DEVICE_OS_DIR}/services/inc
  PRIVATE ${DEVICE_OS_DIR}/wiring/inc
)

catch_discover_tests( ${target_name}
  TEST_PREFIX ${target_name}_
)
