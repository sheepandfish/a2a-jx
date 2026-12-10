cmake_minimum_required(VERSION 3.24)
project(a2a-cpp VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(MSVC)
  add_compile_options(/W3 /EHsc /utf-8 /bigobj /DNOMINMAX)
else()
  add_compile_options(-Wall -Wextra -Wno-unused-parameter)
  add_compile_options(-fvisibility=hidden)
endif()

configure_file(
  ${CMAKE_CURRENT_SOURCE_DIR}/cmake/a2a_export.hpp.in
  ${CMAKE_CURRENT_BINARY_DIR}/include/a2a/export.hpp
  COPYONLY)

find_package(Protobuf CONFIG REQUIRED)
find_package(gRPC CONFIG REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(unofficial-sqlite3 CONFIG REQUIRED)

find_path(A2A_PROTOBUF_INCLUDE google/protobuf/timestamp.proto REQUIRED)
find_path(A2A_GOOGLEAPIS_INCLUDE google/api/annotations.proto
  PATHS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/googleapis"
  NO_DEFAULT_PATH)
if(NOT A2A_GOOGLEAPIS_INCLUDE)
  find_path(A2A_GOOGLEAPIS_INCLUDE google/api/annotations.proto REQUIRED)
endif()

set(A2A_GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
file(MAKE_DIRECTORY ${A2A_GENERATED_DIR})

set(A2A_PROTO_FILES a2a a2a_v0_3)
set(A2A_GENERATED_SOURCES)
foreach(proto_name ${A2A_PROTO_FILES})
  set(proto_file ${CMAKE_CURRENT_SOURCE_DIR}/proto/${proto_name}.proto)
  set(pb_cc ${A2A_GENERATED_DIR}/${proto_name}.pb.cc)
  set(pb_h ${A2A_GENERATED_DIR}/${proto_name}.pb.h)
  set(grpc_cc ${A2A_GENERATED_DIR}/${proto_name}.grpc.pb.cc)
  set(grpc_h ${A2A_GENERATED_DIR}/${proto_name}.grpc.pb.h)
  add_custom_command(
    OUTPUT ${pb_cc} ${pb_h} ${grpc_cc} ${grpc_h}
    COMMAND $<TARGET_FILE:protobuf::protoc>
      "--cpp_out=dllexport_decl=A2A_API:${A2A_GENERATED_DIR}"
      --grpc_out=${A2A_GENERATED_DIR}
      --plugin=protoc-gen-grpc=$<TARGET_FILE:gRPC::grpc_cpp_plugin>
      -I ${CMAKE_CURRENT_SOURCE_DIR}/proto
      -I ${A2A_PROTOBUF_INCLUDE}
      -I ${A2A_GOOGLEAPIS_INCLUDE}
      ${proto_file}
    DEPENDS ${proto_file} protobuf::protoc gRPC::grpc_cpp_plugin
    VERBATIM
    COMMENT "Generating C++ from ${proto_name}.proto")
  list(APPEND A2A_GENERATED_SOURCES ${pb_cc} ${grpc_cc})
endforeach()

set(A2A_GOOGLE_PROTOS
  google/api/http.proto
  google/api/annotations.proto
  google/api/client.proto
  google/api/field_behavior.proto)
foreach(rel ${A2A_GOOGLE_PROTOS})
  get_filename_component(proto_dir ${rel} DIRECTORY)
  get_filename_component(proto_we ${rel} NAME_WE)
  set(pb_cc ${A2A_GENERATED_DIR}/${proto_dir}/${proto_we}.pb.cc)
  set(pb_h ${A2A_GENERATED_DIR}/${proto_dir}/${proto_we}.pb.h)
  add_custom_command(
    OUTPUT ${pb_cc} ${pb_h}
    COMMAND $<TARGET_FILE:protobuf::protoc>
      "--cpp_out=dllexport_decl=A2A_API:${A2A_GENERATED_DIR}"
      -I ${A2A_GOOGLEAPIS_INCLUDE}
      -I ${A2A_PROTOBUF_INCLUDE}
      ${A2A_GOOGLEAPIS_INCLUDE}/${rel}
    DEPENDS ${A2A_GOOGLEAPIS_INCLUDE}/${rel} protobuf::protoc
    VERBATIM
    COMMENT "Generating C++ from ${rel}")
  list(APPEND A2A_GENERATED_SOURCES ${pb_cc})
endforeach()

set(A2A_SOURCES
  src/card.cpp
  src/client.cpp
  src/compat.cpp
  src/errors.cpp
  src/grpc_server.cpp
  src/http_call.cpp
  src/http_server.cpp
  src/jcs.cpp
  src/json.cpp
  src/plugin.cpp
  src/runtime.cpp
  src/server.cpp
  src/signing.cpp
  src/task_store.cpp
  src/util.cpp
)

add_library(a2a SHARED ${A2A_SOURCES} ${A2A_GENERATED_SOURCES})
target_compile_definitions(a2a PRIVATE A2A_EXPORTS CPPHTTPLIB_OPENSSL_SUPPORT)
if(MSVC)
  # Generated protobuf sources include a2a.pb.h before any project header.
  target_compile_options(a2a PRIVATE /FIwindows_cleanup.hpp /FIa2a/export.hpp)
else()
  target_compile_options(a2a PRIVATE "SHELL:-include a2a/export.hpp")
endif()
target_include_directories(a2a
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>
    $<BUILD_INTERFACE:${A2A_GENERATED_DIR}>
    $<INSTALL_INTERFACE:include>
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/cpp-httplib)
target_link_libraries(a2a
  PUBLIC
    protobuf::libprotobuf
    gRPC::grpc++
  PRIVATE
    OpenSSL::SSL
    OpenSSL::Crypto
    unofficial::sqlite3::sqlite3)
if(WIN32)
  target_link_libraries(a2a PRIVATE ws2_32 crypt32)
endif()

add_executable(hello_agent examples/hello_agent/main.cpp)
target_link_libraries(hello_agent PRIVATE a2a)

file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../a2a-python/tests/utils/jcs_vectors.json" A2A_JCS_VECTORS)
file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../a2a-python/tests/utils/signing_interop_vectors.json" A2A_SIGN_VECTORS)
# The test suites mirror a2a-python/tests by area. Internal sources are
# compiled into the test binary so suites can exercise non-exported helpers
# (json/util/compat) and the in-process Runtime, the same way the Python
# tests drive the request handler directly.
add_executable(a2a_tests
  tests/test_main.cpp
  tests/test_errors.cpp
  tests/test_util.cpp
  tests/test_json.cpp
  tests/test_card.cpp
  tests/test_compat.cpp
  tests/test_signing.cpp
  tests/test_task_store.cpp
  tests/test_runtime.cpp
  tests/test_client.cpp
  tests/test_wire.cpp
  src/json.cpp
  src/util.cpp
  src/compat.cpp
  src/runtime.cpp
  # The gRPC stub classes are not exported from the shared library (protoc's
  # grpc plugin has no dllexport support), so the wire tests link their own
  # copy of the generated stubs against the library's message classes.
  ${A2A_GENERATED_DIR}/a2a.grpc.pb.cc
  ${A2A_GENERATED_DIR}/a2a_v0_3.grpc.pb.cc)
target_include_directories(a2a_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/cpp-httplib)
target_link_libraries(a2a_tests PRIVATE a2a)
if(MSVC)
  # Same force-includes as the library: the generated sources need A2A_API,
  # and windows.h must be pre-included with the SendMessage macro removed.
  target_compile_options(a2a_tests PRIVATE /FIwindows_cleanup.hpp /FIa2a/export.hpp)
endif()
if(WIN32)
  # Plain-HTTP httplib clients/servers in the wire tests need Winsock.
  target_link_libraries(a2a_tests PRIVATE ws2_32)
endif()
target_compile_definitions(a2a_tests PRIVATE
  "A2A_JCS_VECTORS=\"${A2A_JCS_VECTORS}\""
  "A2A_SIGN_VECTORS=\"${A2A_SIGN_VECTORS}\"")

enable_testing()
add_test(NAME a2a_tests COMMAND a2a_tests)

install(TARGETS a2a hello_agent
  RUNTIME DESTINATION bin
  LIBRARY DESTINATION lib
  ARCHIVE DESTINATION lib)
install(DIRECTORY include/a2a DESTINATION include)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/include/a2a/export.hpp DESTINATION include/a2a)
install(DIRECTORY ${A2A_GENERATED_DIR}/ DESTINATION include
  FILES_MATCHING PATTERN "*.h")
