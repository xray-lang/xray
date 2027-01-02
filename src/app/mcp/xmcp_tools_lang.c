/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xmcp_tools_lang.c - Frontend-driven MCP tools (analyze, format)
 *
 * KEY CONCEPT:
 *   Both tools share the parser-error capture pipeline.  analyze adds the
 *   owned Source semantic check on top; format uses one owned trivia-aware
 *   parse, formats its AST, and surfaces parser diagnostics in the
 *   structured result.
 */

#include "xmcp_json.h"
#include "xmcp_tools_internal.h"
#include "xmcp_protocol.h"
#include "xmcp_server.h"
#include "xmcp_source.h"
#include "../../base/xjson.h"
#include "../../base/xmalloc.h"
#include "../../base/xchecks.h"
#include "../../frontend/parser/xparse.h"
#include "../../frontend/parser/xast.h"
#include "../../frontend/format/xfmt.h"
#include "../../toolchain/xcompiler_session.h"
#include <stdio.h>
#include <string.h>

/* ---- Parser error capture ---------------------------------------------- */

typedef struct {
    int lines[XMCP_TOOLS_MAX_CHECK_ERRORS];
    int columns[XMCP_TOOLS_MAX_CHECK_ERRORS];
    int end_lines[XMCP_TOOLS_MAX_CHECK_ERRORS];
    int end_columns[XMCP_TOOLS_MAX_CHECK_ERRORS];
    char messages[XMCP_TOOLS_MAX_CHECK_ERRORS][512];
    XrParseFix fixes[XMCP_TOOLS_MAX_CHECK_ERRORS]; /* without a title where there is none */
    int count;
} ErrorCapture;

static bool request_shutdown(const void *context) {
    const XmcpServer *server = context;
    return server && server->shutdown;
}
XR_FUNC XrCompileResourceStatus xmcp_request_control_init(const XmcpServer *server,
    uint64_t timeout_ns, XrCompileRequestControl *control) {
    XrCompileRequestOptions options = {request_shutdown, server,
        timeout_ns ? XR_COMPILE_DEADLINE_AFTER : XR_COMPILE_DEADLINE_NONE, timeout_ns};
    return xr_compile_request_control_init(&options, control);
}
static XrParseStatus parse_resource_status(XrCompileResourceStatus status) {
    switch (status) {
    case XR_COMPILE_RESOURCE_OK: return XR_PARSE_OK;
    case XR_COMPILE_RESOURCE_MEMORY_LIMIT: return XR_PARSE_MEMORY_LIMIT;
    case XR_COMPILE_RESOURCE_OUT_OF_MEMORY: return XR_PARSE_OUT_OF_MEMORY;
    case XR_COMPILE_RESOURCE_OVERFLOW: return XR_PARSE_OVERFLOW;
    case XR_COMPILE_RESOURCE_CANCELLED: return XR_PARSE_CANCELLED;
    case XR_COMPILE_RESOURCE_DEADLINE: return XR_PARSE_DEADLINE;
    case XR_COMPILE_RESOURCE_CLOCK_FAILURE: return XR_PARSE_CLOCK_FAILURE;
    default: return XR_PARSE_BAD_ARGUMENT;
    }
}
static XrJsonValue *make_diagnostic(int line, int column, int end_line, int end_column,
                                    const char *severity, int code, const char *message,
                                    const char *source) {
    XR_DCHECK(severity != NULL, "make_diagnostic: NULL severity");
    XR_DCHECK(message != NULL, "make_diagnostic: NULL message");
    XR_DCHECK(source != NULL, "make_diagnostic: NULL source");

    XrJsonValue *diag = xjson_new_object();
    XMCP_JSON_INT(diag, "line", line);
    XMCP_JSON_INT(diag, "column", column);
    XMCP_JSON_INT(diag, "endLine", end_line);
    XMCP_JSON_INT(diag, "endColumn", end_column);
    XMCP_JSON_STRING(diag, "severity", severity);
    XMCP_JSON_INT(diag, "code", code);
    XMCP_JSON_STRING(diag, "message", message);
    XMCP_JSON_STRING(diag, "source", source);
    return diag;
}

/* Writing the text in place of the range takes the mistake back. */
static void diagnostic_fix(XrJsonValue *diagnostic, const char *title, const char *text, int line, int column,
    int end_line, int end_column) {
    XrJsonValue *fix = xjson_new_object();
    XMCP_JSON_STRING(fix, "title", title);
    XMCP_JSON_STRING(fix, "newText", text);
    XMCP_JSON_INT(fix, "line", line);
    XMCP_JSON_INT(fix, "column", column);
    XMCP_JSON_INT(fix, "endLine", end_line);
    XMCP_JSON_INT(fix, "endColumn", end_column);
    xmcp_json_set(diagnostic, "fix", fix);
}
static XrJsonValue *make_parser_diagnostics(const ErrorCapture *cap, int *out_count,
                                            bool *out_truncated) {
    XR_DCHECK(cap != NULL, "make_parser_diagnostics: NULL capture");
    XR_DCHECK(out_count != NULL, "make_parser_diagnostics: NULL count");
    XR_DCHECK(out_truncated != NULL, "make_parser_diagnostics: NULL truncated");

    XrJsonValue *diagnostics = xjson_new_array();
    int emitted = 0;
    for (int i = 0; i < cap->count && emitted < XMCP_TOOLS_MAX_CHECK_ERRORS; i++, emitted++) {
        XrJsonValue *item = make_diagnostic(cap->lines[i], cap->columns[i], cap->end_lines[i], cap->end_columns[i],
                                            "error", 0, cap->messages[i], "parser");
        const XrParseFix *fix = &cap->fixes[i];
        if (fix->title[0]) diagnostic_fix(item, fix->title, fix->text, fix->line, fix->column,
                                          fix->line, fix->column + (int) strlen(fix->former));
        xmcp_json_push(diagnostics, item);
    }
    *out_count = emitted;
    *out_truncated = cap->count >= XMCP_TOOLS_MAX_CHECK_ERRORS;
    return diagnostics;
}

static XrJsonValue *make_format_result_content(const char *formatted, bool changed, int indent_size,
                                               bool use_tabs, bool ok, bool truncated,
                                               XrJsonValue *diagnostics) {
    XR_DCHECK(formatted != NULL, "make_format_result_content: NULL formatted");
    if (!diagnostics) xmcp_json_fail();
    XrJsonValue *structured = xjson_new_object();
    XMCP_JSON_BOOL(structured, "ok", ok);
    XMCP_JSON_STRING(structured, "formattedCode", formatted);
    XMCP_JSON_BOOL(structured, "changed", changed);
    XMCP_JSON_INT(structured, "indentSize", indent_size);
    XMCP_JSON_BOOL(structured, "useTabs", use_tabs);
    XMCP_JSON_INT(structured, "diagnosticCount", xjson_array_len(diagnostics));
    XMCP_JSON_BOOL(structured, "truncated", truncated);
    xmcp_json_set(structured, "diagnostics", diagnostics);
    return structured;
}

/* ---- Tool: xray_analyze ------------------------------------------------ */

static void analysis_error_callback(void *data, int line, int column, int end_line,
    int end_column, const char *message, const XrParseFix *fix) {
    ErrorCapture *capture = data;
    if (capture->count >= XMCP_TOOLS_MAX_CHECK_ERRORS) return;
    int i = capture->count++;
    capture->lines[i] = line; capture->columns[i] = column;
    capture->end_lines[i] = end_line; capture->end_columns[i] = end_column;
    snprintf(capture->messages[i], sizeof(capture->messages[i]), "%s", message);
    if (fix) capture->fixes[i] = *fix;
}

typedef struct AnalysisText {
    char text[8192];
    size_t used;
} AnalysisText;
/* One line for each mistake, note and fix, for who reads only the text. */
static bool analysis_line(AnalysisText *output, XrJsonValue *at, const char *kind, const char *message) {
    if (!at || !message) return false;
    const size_t room = sizeof(output->text) - output->used;
    const int written = snprintf(output->text + output->used, room, "\n%d:%d: %s: %s", (int)xjson_get_int(at, "line"),
        (int)xjson_get_int(at, "column"), kind, message);
    if (written < 0 || (size_t)written >= room) {
        output->text[output->used] = '\0';
        return false;
    }
    output->used += (size_t)written;
    return true;
}
static bool analysis_item(AnalysisText *output, XrJsonValue *item) {
    XrJsonValue *related = item ? xjson_get_array(item, "related") : NULL, *fix = item ? xjson_get(item, "fix") : NULL;
    if (!item || !analysis_line(output, item, "error", xjson_get_string(item, "message"))) return false;
    for (int i = 0; related && i < xjson_array_len(related); ++i) {
        XrJsonValue *note = xjson_array_get(related, i);
        if (!note || !analysis_line(output, note, "note", xjson_get_string(note, "message"))) return false;
    }
    return !fix || analysis_line(output, fix, "fix", xjson_get_string(fix, "title"));
}

static XrJsonValue *analysis_result(const char *mode,bool ok,bool truncated,XrJsonValue *diagnostics,bool checked,XrXirStatus source_status) {
    int count = xjson_array_len(diagnostics);
    XrJsonValue *structured = xjson_new_object();
    XMCP_JSON_BOOL(structured, "ok", ok);
    XMCP_JSON_STRING(structured, "mode", mode);
    if(checked)XMCP_JSON_INT(structured,"sourceStatus",source_status);
    XMCP_JSON_INT(structured, "diagnosticCount", count);
    XMCP_JSON_BOOL(structured, "truncated", truncated);
    xmcp_json_set(structured, "diagnostics", diagnostics);
    AnalysisText output = {"OK: no diagnostics found.", 0};
    if (!ok) output.used = (size_t)snprintf(output.text, sizeof(output.text), "Found %d diagnostic(s).", count);
    for (int i = 0; !ok && i < count; ++i)
        if (!analysis_item(&output, xjson_array_get(diagnostics, i))) break;
    return xmcp_make_text_structured_result(output.text, structured, !ok);
}

static void analysis_failure(XrJsonValue *items, int line, int column, int status,
    const char *message, const char *source) {
    xmcp_json_push(items, make_diagnostic(line, column, line, column, "error", status,
        message && message[0] ? message : "Source checking failed", source));
}

XR_FUNC XrJsonValue *xmcp_tool_xray_analyze(XmcpServer *server, const XmcpCallContext *ctx,
    XrJsonValue *arguments) {
    if (!server || !ctx || !arguments) return NULL;
    XrJsonValue *input = xjson_get(arguments, "code");
    if (!xjson_is_string(input) || !input->string_len)
        return xmcp_make_error_result("Error: 'code' must not be empty");
    const char *mode = xjson_get_string(arguments, "mode");
    if (!mode || !mode[0]) mode = "full";
    if (strcmp(mode, "syntax") && strcmp(mode, "semantic") && strcmp(mode, "full"))
        return xmcp_make_error_result("Error: invalid analysis mode");
    const char *filename = xjson_get_string(arguments, "filename");
    if (!filename || !filename[0]) filename = "<mcp-analyze>";
    if (ctx->progress_token) xmcp_send_progress_notification(server, ctx->progress_token, 0, 2);
    XrJsonValue *items = xjson_new_array();
    if (!items) return NULL;
    bool ok = false, truncated = false, source_checked=false;
    XrXirStatus source_status=XR_XIR_OK;
    XrCompileRequestControl control = {0};
    XrCompileResourceStatus controlled = xmcp_request_control_init(server, 0, &control);
    if (controlled == XR_COMPILE_RESOURCE_OK) controlled = xr_compile_request_control_poll(&control);
    if (!strcmp(mode, "syntax")) {
        XrCompileResources *resources = NULL;
        XrCompilerSession *session = NULL;
        AstNode *ast = NULL;
        XrCompileResourceLimits limits = xmcp_source_default_limits();
        XrCompileResourceStatus created = controlled == XR_COMPILE_RESOURCE_OK ?
            xr_compile_resources_new(&limits, &resources) : controlled;
        XrCompileResourceStatus opened = created == XR_COMPILE_RESOURCE_OK ?
            xr_compile_session_new(resources, &session) : created;
        if (opened == XR_COMPILE_RESOURCE_OK) opened = xr_compile_session_bind_request(session, &control);
        ErrorCapture capture = {0};
        XrParseStatus status = parse_resource_status(opened);
        if (status == XR_PARSE_OK && memchr(input->as.string, 0, input->string_len)) {
            analysis_failure(items, 0, 0, XR_PARSE_SYNTAX, "Source contains a NUL byte", "parser");
            status = XR_PARSE_SYNTAX;
        } else if (status == XR_PARSE_OK) {
            XrParseDiagnostics diagnostics = {analysis_error_callback, &capture, XMCP_TOOLS_MAX_CHECK_ERRORS};
            status = xr_compile_parse_with_trivia(session, input->as.string, filename, &diagnostics, &ast);
            int count = 0;
            xjson_free(items);
            items = make_parser_diagnostics(&capture, &count, &truncated);
        }
        if (status != XR_PARSE_OK && xjson_array_len(items) == 0) {
            analysis_failure(items, 0, 0, status, "Parser resource or input failure", "parser");
        }
        xr_program_destroy(ast);
        xr_compile_session_free(session);
        xr_compile_resources_release(resources);
        ok = status == XR_PARSE_OK;
    } else {
        XmcpSourceOwner owner = {0};
        XrCompileResourceLimits limits = xmcp_source_default_limits();
        XrXirCompileContext context = {NULL, xr_xir_compile_default_limits()};
        XrCompileResourceStatus created = controlled == XR_COMPILE_RESOURCE_OK ?
            xr_compile_resources_new(&limits, &context.resources) : controlled;
        XmcpSourceRequest request = {input->as.string, input->string_len, "mcp-analyze", &context, &control};
        XrXirStatus status = created == XR_COMPILE_RESOURCE_OK ? xmcp_source_check(&request, &owner) :
            xmcp_source_resource_status(created);
        source_checked=true;source_status=status;
        ok = status == XR_XIR_OK;
        if(!ok) {
            XrFrontendReportInfo report={0};
            if(xr_frontend_report_info(owner.failure.report,&report)&&report.roots) {
                for(uint32_t i=0;i<report.roots;++i) {
                    XrFrontendRoot root={0};if(!xr_frontend_report_root(owner.failure.report,i,&root))break;
                    // A generic frontend report can carry the message without a diagnostic code.
                    int code = !root.code && status == XR_XIR_OUT_OF_MEMORY ? (int)status : (int)root.code;
                    XrJsonValue *item=make_diagnostic(root.primary.line,root.primary.column,
                        root.primary.end_line,root.primary.end_column,"error",code,root.message,"source");
                    XrJsonValue *related=xjson_new_array();
                    for(uint32_t j=0;j<root.labels;++j) {
                        XrFrontendLabel label={0};if(!xr_frontend_report_label(owner.failure.report,i,j,&label))break;
                        xmcp_json_push(related,make_diagnostic(label.location.line,label.location.column,
                            label.location.end_line,label.location.end_column,"note",0,label.message,"source"));
                    }
                    xmcp_json_set(item,"related",related);
                    if(root.fix)diagnostic_fix(item,root.fix->title,root.fix->text,root.fix->location.line,
                        root.fix->location.column,root.fix->location.end_line,root.fix->location.end_column);
                    xmcp_json_push(items,item);
                }
                truncated=!report.complete;
            } else analysis_failure(items,0,0,(int)status,"Source checking failed","source");
        }
        xmcp_source_free(&owner);
        xr_compile_resources_release(context.resources);
    }
    if (ok) {
        controlled = xr_compile_request_control_poll(&control);
        if (controlled != XR_COMPILE_RESOURCE_OK) {
            ok = false;
            int code = !strcmp(mode,"syntax") ? (int)parse_resource_status(controlled) :
                (int)xmcp_source_resource_status(controlled);
            if(source_checked)source_status=xmcp_source_resource_status(controlled);
            analysis_failure(items,0,0,source_checked?0:code,"Request stopped before publication","request");
        }
    }
    XrJsonValue *result=analysis_result(mode,ok,truncated,items,source_checked,source_status);
    if (ctx->progress_token) xmcp_send_progress_notification(server, ctx->progress_token, 2, 2);
    return result;
}

typedef struct FormatCapture {
    ErrorCapture *capture;
    XrCompileState *state;
} FormatCapture;
static void format_error_callback(void *data, int line, int column, int end_line,
                                   int end_column, const char *message, const XrParseFix *fix) {
    FormatCapture *format = data;
    ErrorCapture *capture = format->capture;
    if (capture->count >= XMCP_TOOLS_MAX_CHECK_ERRORS) return;
    size_t length = 0;
    if (xr_compile_state_string_length(format->state, message, &length) != XR_COMPILE_RESOURCE_OK) return;
    size_t copied = length < sizeof(capture->messages[0])-1 ? length : sizeof(capture->messages[0])-1;
    int i=capture->count;
    if (xr_compile_state_copy(format->state,capture->messages[i],message,copied) != XR_COMPILE_RESOURCE_OK) return;
    capture->messages[i][copied]=0;
    capture->lines[i]=line; capture->columns[i]=column;
    capture->end_lines[i]=end_line; capture->end_columns[i]=end_column;
    if(fix)capture->fixes[i]=*fix;
    ++capture->count;
}

/* ---- Tool: xray_format ------------------------------------------------- */

XR_FUNC XrJsonValue *xmcp_tool_xray_format(XmcpServer *server, const XmcpCallContext *ctx,
                                           XrJsonValue *arguments) {
    XR_DCHECK(server != NULL, "xmcp_tool_xray_format: NULL server");
    XR_DCHECK(ctx != NULL, "xmcp_tool_xray_format: NULL ctx");
    XR_DCHECK(arguments != NULL, "xmcp_tool_xray_format: NULL arguments");
    (void) ctx;

    XrJsonValue *input = xjson_get(arguments, "code");
    if (!xjson_is_string(input) || !input->string_len)
        return xmcp_make_error_result("Error: 'code' must not be empty");
    if (memchr(input->as.string, 0, input->string_len))
        return xmcp_make_error_result("Error: Source contains a NUL byte");
    const char *code = input->as.string;

    XrFmtConfig config = xfmt_default_config;
    int64_t indent = xjson_get_int_or(arguments, "indentSize", 0);
    if (indent > 0 && indent <= 16)
        config.indent_size = (int) indent;
    if (xjson_get_bool(arguments, "useTabs"))
        config.use_tabs = 1;

    XrCompileResourceLimits limits=xmcp_source_default_limits();
    XrCompileResources *resources=NULL;
    XrCompilerSession *session=NULL;
    AstNode *ast=NULL;
    XrFmtOutput output={0};
    XrJsonValue *result=NULL;
    unsigned stage=0, failure=0;
    int refused_line=0;
    const char *failure_domain="resources";
    XrCompileRequestControl control={0};
    XrCompileResourceStatus controlled=xmcp_request_control_init(server,0,&control);
    if(controlled==XR_COMPILE_RESOURCE_OK) controlled=xr_compile_request_control_poll(&control);
    XrCompileResourceStatus created=controlled==XR_COMPILE_RESOURCE_OK ?
        xr_compile_resources_new(&limits,&resources) : controlled;
    if(created!=XR_COMPILE_RESOURCE_OK) {
        stage=1; failure=(unsigned)created;
        if(controlled!=XR_COMPILE_RESOURCE_OK) failure_domain="request";
        goto cleanup;
    }
    XrCompileResourceStatus opened=xr_compile_session_new(resources,&session);
    if(opened==XR_COMPILE_RESOURCE_OK) opened=xr_compile_session_bind_request(session,&control);
    if(opened!=XR_COMPILE_RESOURCE_OK) { stage=2; failure=(unsigned)opened; goto cleanup; }
    XrCompileState *state=xr_compile_session_compile_state(session);
    ErrorCapture capture;
    if(xr_compile_state_zero(state,&capture,sizeof(capture))!=XR_COMPILE_RESOURCE_OK) {
        stage=3; failure=(unsigned)xr_compile_state_status(state); goto cleanup;
    }
    FormatCapture format={&capture,state};
    XrParseDiagnostics diagnostics={format_error_callback,&format,XMCP_TOOLS_MAX_CHECK_ERRORS};
    XrParseStatus parsed=xr_compile_parse_with_trivia(session,code,"<mcp-format>",&diagnostics,&ast);
    if(parsed==XR_PARSE_SYNTAX) {
        int count=0; bool truncated=false;
        XrJsonValue *items=make_parser_diagnostics(&capture,&count,&truncated);
        XrJsonValue *structured=make_format_result_content("",false,config.indent_size,config.use_tabs!=0,false,truncated,items);
        char message[128];
        snprintf(message,sizeof(message),"Cannot format code with %d syntax diagnostic(s).",count);
        result=xmcp_make_text_structured_result(message,structured,true);
        goto cleanup;
    }
    if(parsed!=XR_PARSE_OK) { stage=3; failure_domain="parser"; failure=(unsigned)parsed; goto cleanup; }
    controlled=xr_compile_request_control_poll(&control);
    if(controlled!=XR_COMPILE_RESOURCE_OK) { stage=4; failure_domain="request"; failure=(unsigned)controlled; goto cleanup; }
    XrFmtStatus formatted=xr_compile_format_ast(state,ast,&config,&output);
    if(formatted!=XR_FMT_OK) {
        stage=4; failure_domain="formatter"; failure=(unsigned)formatted; refused_line=output.refused_line;
        goto cleanup;
    }
    size_t length=0;
    if(xr_compile_state_string_length(state,code,&length)!=XR_COMPILE_RESOURCE_OK) {
        stage=5; failure=(unsigned)xr_compile_state_status(state); goto cleanup;
    }
    controlled=xr_compile_request_control_poll(&control);
    if(controlled!=XR_COMPILE_RESOURCE_OK) { stage=5; failure_domain="request"; failure=(unsigned)controlled; goto cleanup; }
    bool changed=length!=output.length || memcmp(code,output.text,length)!=0;
    XrJsonValue *structured=make_format_result_content(output.text,changed,config.indent_size,
        config.use_tabs!=0,true,false,xjson_new_array());
    result=xmcp_make_text_result(output.text,false);
    xmcp_json_set(result,"structuredContent",structured);
cleanup:
    xr_program_destroy(ast); xr_compile_session_free(session);
    xr_compile_resources_release(resources); xr_compile_format_output_free(&output);
    if(stage) {
        char message[128];
        if(refused_line) snprintf(message,sizeof(message),"Error: formatting would %s line %d",
            failure==XR_FMT_CODE_DIFFERS ? "change the code on" : "lose or change the comment on",refused_line);
        else snprintf(message,sizeof(message),"Error: formatting failed (domain=%s stage=%u status=%u)",failure_domain,stage,failure);
        return xmcp_make_error_result(message);
    }
    return result;
}
