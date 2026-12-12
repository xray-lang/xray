/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
static bool source_net_callable(SourceContext *ctx, uint32_t id,
    const XrXirType *types, size_t count, XrXirType result) {
    const XrNativeCallableDeclaration *native = xr_native_callable_by_id(id);
    if (!native || !native->member ||
        !xir_native_callable_types(id, &ctx->types, types, (uint32_t)count, result, XR_XIR_NEVER))
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "net native declaration differs from its contract");
    uint32_t m = ctx->module;
    if (find_name(ctx, ctx->names[m], native->member->name)) return true;
    if (ctx->function_count >= ctx->function_capacity)
        return source_fail(ctx, NULL, XR_XIR_BUDGET, "net native callable inventory exhausted");
    const char *name = source_owned_text(ctx, native->member->name);
    const char *signature = source_owned_text(ctx, native->member->signature);
    XrXirType *parameters = count ? source_alloc(ctx, count, sizeof(*parameters)) : NULL;
    if (!name || !signature || (count && !parameters)) return false;
    if (count) memcpy(parameters, types, count * sizeof(*parameters));
    SourceName *symbol = add_module_name(ctx, m, name, NULL);
    if (!symbol) return false;
    uint32_t index = ctx->function_count++;
    symbol->kind = SOURCE_FUNCTION;
    symbol->index = index;
    symbol->module = m;
    ctx->functions[index] = (XrXirFunction){.name=name,.name_length=(uint32_t)strlen(name),
        .parameters=parameters,.parameter_count=(uint32_t)count,.result=result,.error_type=XR_XIR_NEVER};
    ctx->identities[index] = (XrXirFunctionIdentity){.module=m,.native_callable=id,
        .promises=xir_net_native_suspends(id) ? 0 : XR_XIR_FUNCTION_NO_SUSPEND};
    ctx->bodies[index].module = m;
    ctx->bodies[index].parameters = parameters;
    if (!source_query_declare(ctx, symbol, XR_XIR_SOURCE_FUNCTION, 0, (XrXirSourceRange){m,0,0,0,0}))
        return false;
    ((XrXirSourceDeclaration *)ctx->query.declarations)[symbol->declaration-1].signature = signature;
    ctx->bodies[index].declaration = symbol->declaration;
    ctx->function = index;
    return source_query_parameters(ctx, symbol->declaration);
}

static bool source_net_listener_declare(SourceContext *ctx, uint32_t module, XrXirType connection) {
    SourceName *storage = find_name(ctx, ctx->names[module], "__NetListenerStorage");
    SourceName *wrapper = find_name(ctx, ctx->names[module], "NetListener");
    if (!wrapper) return true;
    if (wrapper->kind != SOURCE_NOMINAL || !storage || storage->kind != SOURCE_NOMINAL ||
        !xir_native_nominal_identity(&ctx->types, storage->type, XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE))
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "net listener storage identity is missing");
    XrXirType optional, accepted;
    const XrXirType parameters[] = {XR_XIR_I64, XR_XIR_I64, XR_XIR_BOOL};
    const XrXirType deadline[] = {wrapper->type, XR_XIR_I64};
    return source_intern_type(ctx, (XrXirTypeNode){.kind=XR_XIR_TYPE_NULLABLE,.element=storage->type}, &optional) &&
        source_intern_type(ctx, (XrXirTypeNode){.kind=XR_XIR_TYPE_NULLABLE,.element=connection}, &accepted) &&
        source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_LISTEN_FD, parameters, 3, optional) &&
        source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_LISTENER_FD, &wrapper->type, 1, XR_XIR_I64) &&
        source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_LISTENER_PORT, &wrapper->type, 1, XR_XIR_I64) &&
        source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_LISTENER_LAST_CODE, &wrapper->type, 1, XR_XIR_I64) &&
        source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_LISTENER_ERRNO, &wrapper->type, 1, XR_XIR_I64) &&
        source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_LISTENER_CLOSE, &wrapper->type, 1, XR_XIR_UNIT) &&
        source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_ACCEPT, &wrapper->type, 1, accepted) &&
        source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_ACCEPT_DEADLINE, deadline, 2, XR_XIR_BOOL);
}

static bool source_net_tls_context_declare(SourceContext *ctx, uint32_t module, XrXirType connection, XrXirType wire) {
    SourceName *context = find_name(ctx, ctx->names[module], "__TlsContextStorage");
    if (!context || context->kind != SOURCE_NOMINAL ||
        !xir_native_nominal_identity(&ctx->types, context->type, XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE))
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "net TLS context storage identity is missing");
    XrXirType optional;
    const XrXirType factory[] = {XR_XIR_STRING, XR_XIR_STRING, XR_XIR_STRING, XR_XIR_BOOL, wire};
    const XrXirType client[] = {context->type, connection, XR_XIR_STRING, XR_XIR_I64};
    const XrXirType server[] = {context->type, connection, XR_XIR_I64};
    return source_intern_type(ctx, (XrXirTypeNode){.kind=XR_XIR_TYPE_NULLABLE,.element=context->type}, &optional) &&
        source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_TLS_CLIENT_CONTEXT, factory, 5, optional) &&
        source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_TLS_SERVER_CONTEXT, factory, 5, optional) &&
        source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_TLS_CLIENT_HANDSHAKE_CONTEXT, client, 4, XR_XIR_I64) &&
        source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_TLS_SERVER_HANDSHAKE_CONTEXT, server, 3, XR_XIR_I64);
}

static bool source_net_module(SourceContext *ctx, uint32_t module) {
    const XrModuleSpec *spec = ctx->graph->specs + module;
    return spec->authority.kind == XR_MODULE_IDENTITY_STDLIB && spec->authority.namespace_id &&
        source_text_same(ctx, NULL, spec->authority.namespace_id, "net") && spec->logical_path &&
        source_text_same(ctx, NULL, spec->logical_path, "net/net.xr") && !source_owned_checked(spec);
}

static bool source_net_declare(SourceContext *ctx) {
    uint32_t saved_module = ctx->module, saved_function = ctx->function;
    for (uint32_t m = 0; m < ctx->module_count; ++m) {
        if (!source_request_poll(ctx, NULL)) return false;
        if (!source_net_module(ctx, m)) continue;
        ctx->module = m;
        if (!source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_HAS_TLS, NULL, 0, XR_XIR_BOOL)) return false;
        XrXirType result = XR_XIR_UNIT;
        const XrXirType host[] = {XR_XIR_STRING};
        if (!source_intern_type(ctx, (XrXirTypeNode){.kind=XR_XIR_TYPE_ARRAY,.element=XR_XIR_STRING}, &result) ||
            !source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_RESOLVE_ALL, host, 1, result)) return false;
        SourceName *storage = find_name(ctx, ctx->names[m], "__NetConnStorage");
        if (!storage || storage->kind != SOURCE_NOMINAL ||
            !xir_native_nominal_identity(&ctx->types, storage->type, XR_NATIVE_DECLARATION_NET_CONN_STORAGE))
            return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "net connection storage identity is missing");
        const XrXirType connect[] = {XR_XIR_STRING, XR_XIR_I64, XR_XIR_I64}, connected[] = {storage->type};
        const XrXirType bind[] = {XR_XIR_I64, XR_XIR_STRING};
        const XrXirType multicast[] = {XR_XIR_STRING, XR_XIR_I64, XR_XIR_I64, XR_XIR_BOOL};
        XrXirType datagram;
        if (!source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_CONNECT_FD, connect, 3, storage->type) ||
            !source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_CONN_LAST_CODE, connected, 1, XR_XIR_I64) ||
            !source_intern_type(ctx, (XrXirTypeNode){.kind=XR_XIR_TYPE_NULLABLE,.element=storage->type}, &datagram) ||
            !source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_UDP_BIND, bind, 2, datagram) ||
            !source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_UDP_MULTICAST_BIND, multicast, 4, datagram)) return false;
        SourceName *wrapper = find_name(ctx, ctx->names[m], "NetConn");
        if (wrapper) {
            XrXirType wire, received, buffer, protocol;
            if (wrapper->kind != SOURCE_NOMINAL ||
                !source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_CONN_CLOSE, &wrapper->type, 1, XR_XIR_UNIT) ||
                !source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_CONN_IO_CODE, &wrapper->type, 1, XR_XIR_I64) ||
                !source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_CONN_FD, &wrapper->type, 1, XR_XIR_I64) ||
                !source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_CONN_ERRNO, &wrapper->type, 1, XR_XIR_I64) ||
                !source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_CONN_IS_TLS, &wrapper->type, 1, XR_XIR_BOOL) ||
                !source_intern_type(ctx, (XrXirTypeNode){.kind=XR_XIR_TYPE_NULLABLE,.element=XR_XIR_STRING}, &protocol) ||
                !source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_TLS_PROTOCOL, &wrapper->type, 1, protocol) ||
                !source_intern_type(ctx, (XrXirTypeNode){.kind=XR_XIR_TYPE_ARRAY,.element=XR_XIR_U8}, &wire) ||
                !source_intern_type(ctx, (XrXirTypeNode){.kind=XR_XIR_TYPE_NULLABLE,.element=wire}, &received) ||
                !source_cell_type(ctx, wire, &buffer) ||
                !source_net_tls_context_declare(ctx, m, wrapper->type, wire))
                return false;
            const XrXirType deadlines[] = {wrapper->type, XR_XIR_I64, XR_XIR_I64};
            const XrXirType shutdown[] = {wrapper->type, XR_XIR_I64};
            if (!source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_CONN_SET_DEADLINE, deadlines, 3, XR_XIR_BOOL) ||
                !source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_CONN_SHUTDOWN, shutdown, 2, XR_XIR_BOOL))
                return false;
            const XrXirType handshake[] = {wrapper->type, XR_XIR_STRING, XR_XIR_I64, wire};
            const XrXirType read[] = {wrapper->type, XR_XIR_I64, XR_XIR_I64};
            const XrXirType write[] = {wrapper->type, wire};
            const XrXirType udp_send[] = {wrapper->type, wire, XR_XIR_STRING, XR_XIR_I64, XR_XIR_I64};
            const XrXirType read_into[] = {wrapper->type, buffer, XR_XIR_I64};
            if (!source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_TLS_HANDSHAKE, handshake, 4, XR_XIR_I64) ||
                !source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_TLS_READ_OWNED, read, 3, received) ||
                !source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_TCP_READ_OWNED, read, 3, received) ||
                !source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_STREAM_READ_OWNED, read, 3, received) ||
                !source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_READ_INTO, read_into, 3, XR_XIR_I64) ||
                !source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_UDP_RECEIVE, read_into, 3, XR_XIR_I64) ||
                !source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_UDP_PEER_PORT, &wrapper->type, 1, XR_XIR_I64) ||
                !source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_UDP_PEER_HOST, &wrapper->type, 1, XR_XIR_STRING) ||
                !source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_TCP_WRITE, write, 2, XR_XIR_I64) ||
                !source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_STREAM_WRITE, write, 2, XR_XIR_I64) ||
                !source_net_callable(ctx, XR_NATIVE_CALLABLE_NET_UDP_SEND, udp_send, 5, XR_XIR_I64))
                return false;
        }
        if (!source_net_listener_declare(ctx, m, storage->type)) return false;
    }
    ctx->module = saved_module;
    ctx->function = saved_function;
    return true;
}
