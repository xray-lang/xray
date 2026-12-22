/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * cxx_linkage.cpp - A C++ embedder links every declaration of these headers
 *
 * A declaration outside extern "C" compiles in C++ and only fails to link,
 * so this program takes the address of each function.
 */
#include "xray_native_array.h"
#include "xray_native_connect.h"
#include "xray_native_overflow.h"
#include "xray_native_net_tls.h"
#include "xray_native_pipe.h"
#include "xray_native_resolve.h"
#include <cstdio>

template <typename Function> static bool linked(Function *function) {
    Function *volatile address = function;
    return address != nullptr;
}

int main() {
    bool every = true;

    // xray_native_array.h
    every = linked(xrt_native_parallel_map_scalar) && every;
    every = linked(xrt_native_parallel_map_string) && every;
    every = linked(xrt_native_parallel_map_into_scalar) && every;
    every = linked(xrt_native_array_create) && every;
    every = linked(xrt_native_array_inline_create) && every;
    every = linked(xrt_native_array_inline_class_append) && every;
    every = linked(xrt_native_array_inline_aggregate_append) && every;
    every = linked(xrt_native_array_json_append) && every;
    every = linked(xrt_native_array_inline_aggregate_set) && every;
    every = linked(xrt_native_array_inline_nested_set) && every;
    every = linked(xrt_native_array_json_set) && every;
    every = linked(xrt_native_array_inline_at) && every;
    every = linked(xrt_native_array_repeat) && every;
    every = linked(xrt_native_array_with_capacity) && every;
    every = linked(xrt_native_string_copy_bytes) && every;
    every = linked(xrt_native_array_capacity) && every;
    every = linked(xrt_native_array_reserve) && every;
    every = linked(xrt_native_array_repeat_bytes) && every;
    every = linked(xrt_native_array_equal) && every;
    every = linked(xrt_native_array_timing_equal) && every;
    every = linked(xrt_native_array_get) && every;
    every = linked(xrt_native_array_string_read_copy) && every;
    every = linked(xrt_native_array_display) && every;
    every = linked(xrt_native_array_update_place) && every;
    every = linked(xrt_native_array_held_update_owner) && every;

    // xray_native_overflow.h
    every = linked(xrt_overflow_report) && every;

    // xray_native_connect.h
    every = linked(xrt_native_net_connect_begin) && every;
    every = linked(xrt_native_net_connect_finish) && every;
    every = linked(xrt_native_connect_drop) && every;
    every = linked(xrt_native_net_conn_close) && every;
    every = linked(xrt_native_net_conn_shutdown) && every;
    every = linked(xrt_native_net_conn_fd) && every;
    every = linked(xrt_native_net_conn_last_code) && every;
    every = linked(xrt_native_net_udp_peer_port) && every;
    every = linked(xrt_native_net_udp_peer_host) && every;
    every = linked(xrt_native_net_conn_last_errno) && every;
    every = linked(xrt_native_net_conn_is_tls) && every;
    every = linked(xrt_native_net_conn_set_deadline) && every;
    every = linked(xrt_net_read_into_prepare) && every;
    every = linked(xrt_net_read_into_drop) && every;
    every = linked(xrt_native_net_tcp_read_into_begin) && every;
    every = linked(xrt_native_net_tcp_read_into_finish) && every;
    every = linked(xrt_native_net_tcp_read_begin) && every;
    every = linked(xrt_native_net_tcp_read_resume) && every;
    every = linked(xrt_native_net_tcp_read_finish) && every;
    every = linked(xrt_native_net_tcp_read_drop) && every;
    every = linked(xrt_native_net_tcp_write_begin) && every;
    every = linked(xrt_native_net_tcp_write_resume) && every;
    every = linked(xrt_native_net_tcp_write_finish) && every;
    every = linked(xrt_native_net_tcp_write_drop) && every;
    every = linked(xrt_native_net_udp_receive_into_begin) && every;
    every = linked(xrt_native_net_udp_receive_resume) && every;
    every = linked(xrt_native_net_udp_receive_into_finish) && every;
    every = linked(xrt_native_net_udp_receive_drop) && every;
    every = linked(xrt_native_net_udp_send_begin) && every;
    every = linked(xrt_native_net_udp_send_resume) && every;
    every = linked(xrt_native_net_udp_send_finish) && every;
    every = linked(xrt_native_net_udp_send_drop) && every;
    every = linked(xrt_native_net_udp_bind) && every;
    every = linked(xrt_native_net_udp_multicast_bind) && every;
    every = linked(xrt_native_net_listen) && every;
    every = linked(xrt_native_net_listener_fd) && every;
    every = linked(xrt_native_net_listener_port) && every;
    every = linked(xrt_native_net_listener_last_code) && every;
    every = linked(xrt_native_net_listener_last_errno) && every;
    every = linked(xrt_native_net_listener_close) && every;
    every = linked(xrt_native_net_accept_deadline) && every;
    every = linked(xrt_native_net_accept_begin) && every;
    every = linked(xrt_native_net_accept_park) && every;
    every = linked(xrt_native_net_accept_finish) && every;
    every = linked(xrt_native_accept_drop) && every;
#ifdef XRAY_TEST_NATIVE_TLS
    // xray_native_net_tls.h
    every = linked(xrt_native_tls_server_context) && every;
    every = linked(xrt_native_net_tls_handshake_begin) && every;
    every = linked(xrt_native_net_tls_handshake_server_begin) && every;
    every = linked(xrt_native_net_tls_handshake_resume) && every;
    every = linked(xrt_native_net_tls_handshake_finish) && every;
    every = linked(xrt_native_net_tls_handshake_drop) && every;
    every = linked(xrt_native_net_tls_negotiated_protocol) && every;
    every = linked(xrt_native_net_tls_read_begin) && every;
    every = linked(xrt_native_net_tls_read_resume) && every;
    every = linked(xrt_native_net_tls_read_finish) && every;
    every = linked(xrt_native_net_tls_read_drop) && every;
    every = linked(xrt_native_net_stream_read_begin) && every;
    every = linked(xrt_native_net_stream_read_resume) && every;
    every = linked(xrt_native_net_stream_read_finish) && every;
    every = linked(xrt_native_net_stream_read_drop) && every;
    every = linked(xrt_native_net_stream_read_into_begin) && every;
    every = linked(xrt_native_net_stream_read_into_finish) && every;
    every = linked(xrt_native_net_stream_write_begin) && every;
    every = linked(xrt_native_net_stream_write_resume) && every;
    every = linked(xrt_native_net_stream_write_finish) && every;
    every = linked(xrt_native_net_stream_write_drop) && every;
#endif

    // xray_native_pipe.h
    every = linked(xrt_native_pipe_read_begin) && every;
    every = linked(xrt_native_pipe_write_begin) && every;
    every = linked(xrt_native_pipe_resume) && every;
    every = linked(xrt_native_pipe_read_finish) && every;
    every = linked(xrt_native_pipe_write_finish) && every;
    every = linked(xrt_native_pipe_drop) && every;

    // xray_native_resolve.h
    every = linked(xrt_native_resolve_begin) && every;
    every = linked(xrt_native_resolve_finish) && every;
    every = linked(xrt_native_resolve_drop) && every;

    if (!every) std::puts("a public function has no address");
    return every ? 0 : 1;
}
