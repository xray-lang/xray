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
#include "xray_native_entries.h"
#include "xray_native_overflow.h"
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
    every = linked(xrt_native_array_inline_with_capacity) && every;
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
    every = linked(xrt_native_array_equal) && every;
    every = linked(xrt_native_array_get) && every;
    every = linked(xrt_native_array_string_read_copy) && every;
    every = linked(xrt_native_array_display) && every;
    every = linked(xrt_native_array_update_place) && every;
    every = linked(xrt_native_array_vacate) && every;
    every = linked(xrt_native_array_cut) && every;
    every = linked(xrt_native_array_held_update_owner) && every;

    // xray_native_overflow.h
    every = linked(xrt_overflow_report) && every;

    // xray_native_entries.h
    every = linked(xrt_net_resolve) && every;
    every = linked(xrt_net_connect) && every;
    every = linked(xrt_net_listen) && every;
    every = linked(xrt_net_udp_bind) && every;
    every = linked(xrt_net_accept) && every;
    every = linked(xrt_net_read) && every;
    every = linked(xrt_net_write) && every;
    every = linked(xrt_net_udp_send) && every;
    every = linked(xrt_net_udp_receive) && every;
    every = linked(xrt_net_has_tls) && every;
    every = linked(xrt_net_tls_protocol) && every;
    every = linked(xrt_net_tls_client_context) && every;
    every = linked(xrt_net_tls_server_context) && every;
    every = linked(xrt_net_tls_connect) && every;
    every = linked(xrt_net_tls_connect_with) && every;
    every = linked(xrt_net_tls_accept) && every;

    if (!every) std::puts("a public function has no address");
    return every ? 0 : 1;
}
