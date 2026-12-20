cmake_minimum_required(VERSION 3.22.1)

if(JOIN_ENABLE_IO_URING)
    pkg_check_modules(LIBURING REQUIRED liburing>=2.3)
endif()

if(JOIN_ENABLE_XDP)
    pkg_check_modules(LIBXDP REQUIRED libxdp)
endif()

if(JOIN_ENABLE_NUMA)
    pkg_check_modules(NUMA REQUIRED numa)
endif()

set(PUBLIC_HEADERS
    include/join/version.hpp
    include/join/error.hpp
    include/join/utils.hpp
    include/join/filesystem.hpp
    include/join/file.hpp
    include/join/traits.hpp
    include/join/variant.hpp
    include/join/reactor.hpp
    include/join/io_descriptor.hpp
    include/join/io_operation.hpp
    include/join/io_fixed_buffer.hpp
    include/join/io_ring_buffer.hpp
    include/join/proactor.hpp
    include/join/memory.hpp
    include/join/bump_allocator.hpp
    include/join/slab_allocator.hpp
    include/join/queue.hpp
    include/join/backoff.hpp
    include/join/mutex.hpp
    include/join/condition.hpp
    include/join/semaphore.hpp
    include/join/futex.hpp
    include/join/function.hpp
    include/join/thread.hpp
    include/join/thread_pool.hpp
    include/join/mac_address.hpp
    include/join/ip_address.hpp
    include/join/endpoint.hpp
    include/join/protocol.hpp
    include/join/socket.hpp
    include/join/raw_socket.hpp
    include/join/datagram_socket.hpp
    include/join/stream_socket.hpp
    include/join/socket_stream.hpp
    include/join/acceptor.hpp
    include/join/async_operation.hpp
    include/join/async_socket.hpp
    include/join/async_raw_socket.hpp
    include/join/async_datagram_socket.hpp
    include/join/async_stream_socket.hpp
    include/join/async_acceptor.hpp
    include/join/async_file.hpp
    include/join/cpu.hpp
    include/join/clock.hpp
    include/join/timer.hpp
    include/join/wheel.hpp
    include/join/statistics.hpp
)

if(JOIN_ENABLE_IO_URING)
    list(APPEND PUBLIC_HEADERS include/join/io_policy.hpp include/join/io_ring_buffer_uring.hpp include/join/proactor_uring.hpp)
else()
    list(APPEND PUBLIC_HEADERS include/join/io_ring_buffer_epoll.hpp include/join/proactor_epoll.hpp)
endif()

set(SOURCES
    src/error.cpp
    src/reactor.cpp
    src/io_operation.cpp
    src/mutex.cpp
    src/condition.cpp
    src/semaphore.cpp
    src/thread.cpp
    src/thread_pool.cpp
    src/mac_address.cpp
    src/ip_address.cpp
    src/cpu.cpp
    src/file.cpp
)

if(NOT JOIN_ENABLE_IO_URING)
    list(APPEND SOURCES src/io_descriptor.cpp)
endif()

add_library(${JOIN_CORE} ${SOURCES})
add_library(join::core ALIAS ${JOIN_CORE})

set_target_properties(${JOIN_CORE} PROPERTIES
    VERSION ${JOIN_VERSION}
    SOVERSION ${JOIN_VERSION_MAJOR}
    PUBLIC_HEADER "${PUBLIC_HEADERS}"
)

target_include_directories(${JOIN_CORE}
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
        $<$<BOOL:${JOIN_ENABLE_IO_URING}>:${LIBURING_INCLUDE_DIRS}>
        $<$<BOOL:${JOIN_ENABLE_XDP}>:${LIBXDP_INCLUDE_DIRS}>
        $<$<BOOL:${JOIN_ENABLE_NUMA}>:${NUMA_INCLUDE_DIRS}>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_features(${JOIN_CORE} PUBLIC cxx_std_20)

target_link_libraries(${JOIN_CORE}
    PUBLIC
        Threads::Threads
        $<$<BOOL:${JOIN_ENABLE_IO_URING}>:${LIBURING_LIBRARIES}>
        $<$<BOOL:${JOIN_ENABLE_XDP}>:${LIBXDP_LIBRARIES}>
        $<$<BOOL:${JOIN_ENABLE_NUMA}>:${NUMA_LIBRARIES}>
)

set(JOIN_CORE_DEFINITIONS)
set(JOIN_CORE_REQUIRES)

if(JOIN_ENABLE_IO_URING)
    list(APPEND JOIN_CORE_DEFINITIONS JOIN_HAS_IO_URING)
    list(APPEND JOIN_CORE_REQUIRES liburing)
endif()

if(JOIN_ENABLE_XDP)
    list(APPEND JOIN_CORE_DEFINITIONS JOIN_HAS_XDP)
    list(APPEND JOIN_CORE_REQUIRES libxdp)
endif()

if(JOIN_ENABLE_NUMA)
    list(APPEND JOIN_CORE_DEFINITIONS JOIN_HAS_NUMA)
    list(APPEND JOIN_CORE_REQUIRES numa)
endif()

target_compile_definitions(${JOIN_CORE} PUBLIC ${JOIN_CORE_DEFINITIONS})
list(TRANSFORM JOIN_CORE_DEFINITIONS PREPEND "-D")
list(JOIN JOIN_CORE_DEFINITIONS " " JOIN_CORE_CFLAGS)
list(JOIN JOIN_CORE_REQUIRES " " JOIN_CORE_REQUIRES)

install(TARGETS ${JOIN_CORE}
    EXPORT joinTargets
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT runtime NAMELINK_COMPONENT dev
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT dev
    PUBLIC_HEADER DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/join COMPONENT dev
)

configure_file(${JOIN_CORE}.pc.in ${JOIN_CORE}.pc @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/${JOIN_CORE}.pc DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig COMPONENT dev)

if(JOIN_ENABLE_TESTS)
    add_subdirectory(tests)
endif()
