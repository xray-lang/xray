/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_output.c - Shared line output and standalone failure diagnostics
 *
 * KEY CONCEPT:
 *   Successful output needs no execution lookup. Failure is handed to the
 *   active root only after the I/O helper has restored its local OS state.
 */
#include "xnative_execution.h"
#include "xnative_status.h"
#include "base/xchecks.h"
#include "shared/xr_value_format_core.h"
#include "shared/xr_float_to_decimal.h"
#include "shared/xr_text_kernel.h"
#include "shared/xerror_codes.h"
#include "xray_native_values.h"
#include "os/os_thread.h"
#include <stdlib.h>
#include <string.h>

static XR_THREAD_LOCAL XrtStdoutBinding stdout_binding;

XR_FUNC void xrt_stdout_set_guard(XrtStdoutGuard guard, void *context) {
    stdout_binding = (XrtStdoutBinding){guard, context};
}

XR_FUNC XrtStdoutBinding xrt_stdout_get_guard(void) { return stdout_binding; }

static size_t unsigned_decimal(char *bytes, uint64_t value) {
    char reversed[20];
    size_t count = 0;
    do { reversed[count++] = (char)('0' + value % 10); value /= 10; } while (value);
    for (size_t i = 0; i < count; ++i) bytes[i] = reversed[count - i - 1];
    return count;
}

static int diagnostic_stderr(void *context, const void *bytes, size_t length) {
    (void)context;
    (void)xrt_io_write(2, bytes, length);
    return 1;
}

static const XrValueFormatSink stderr_sink = {NULL, diagnostic_stderr};

static bool diagnostic_number(XrValueFormatSink sink, uint32_t number) {
    char bytes[20];
    return xr_value_format_write(sink, bytes, unsigned_decimal(bytes, number));
}

static bool diagnostic_path(XrValueFormatSink sink, const char *path, size_t length) {
    // Escape control bytes so even unusual paths remain a single diagnostic.
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < length; ++i) {
        unsigned char c = (unsigned char)path[i];
        if (c < 32 || c == 127 || c == '\\') {
            char escaped[] = {'\\', 'x', hex[c >> 4], hex[c & 15]};
            if (!xr_value_format_write(sink, escaped, sizeof escaped)) return false;
        } else if (!xr_value_format_write(sink, path + i, 1)) return false;
    }
    return true;
}

XR_FUNC void xrt_diagnostic_write_escaped(const char *bytes, size_t length) {
    (void)diagnostic_path(stderr_sink, bytes, length);
}

static bool diagnostic_location(XrValueFormatSink sink, const XrtSourceMap *map, uint32_t id) {
    if ((map->count == 0) != (map->locations == NULL) || map->count > UINT32_MAX)
        return xr_value_format_text(sink, "invalid source map");
    if (!id) return xr_value_format_text(sink, "unknown source");
    if ((size_t)id > map->count)
        return xr_value_format_text(sink, "invalid source id ") && diagnostic_number(sink, id);
    const XrtSourceLocation *location = &map->locations[id - 1];
    bool has_end = location->end_line != 0 || location->end_column != 0;
    if (!location->path || !location->path_length || !location->line || !location->column ||
        (has_end && (!location->end_line || !location->end_column ||
         location->end_line < location->line ||
         (location->end_line == location->line && location->end_column < location->column))))
        return xr_value_format_text(sink, "invalid source location");
    return diagnostic_path(sink, location->path, location->path_length) &&
        xr_value_format_text(sink, ":") && diagnostic_number(sink, location->line) &&
        xr_value_format_text(sink, ":") && diagnostic_number(sink, location->column) &&
        (!has_end || (xr_value_format_text(sink, "-") && diagnostic_number(sink, location->end_line) &&
            xr_value_format_text(sink, ":") && diagnostic_number(sink, location->end_column)));
}

XR_FUNC bool xrt_temp_failure_format(const XrtSourceLocation *source, const XrValueFormatSink *sink) {
    XrtSourceMap map = {source, source ? 1u : 0u, NULL, 0};
    return sink && xr_value_format_text(*sink, "XR_RUN_6020: temporary path rollback is unresolved at ") &&
        diagnostic_location(*sink, &map, source ? 1u : 0u) && xr_value_format_text(*sink, "\n");
}

XR_FUNC void xrt_temp_failure_report(const XrtSourceLocation *source) {
    (void)xrt_temp_failure_format(source, &stderr_sink);
}
XR_FUNC bool xrt_value_failure_format(XrXirValueStatus status, const XrtSourceLocation *source,
    const XrtSourceLocation *close, const XrValueFormatSink *sink) {
    if (!sink) return false;
    XrtSourceMap map = {source, source ? 1u : 0u, NULL, 0};
    bool prefix = status == XR_XIR_VALUE_CANCELLED ? xr_value_format_text(*sink, "[Uncaught Cancellation] at ") :
        status == XR_XIR_VALUE_UNSUPPORTED ?
            xr_value_format_text(*sink, "XR_RUN_6021: this execution has no receiving binding at ") :
        xr_value_format_text(*sink, "XR_RUN_6002: value operation rejected (status ") &&
        diagnostic_number(*sink, (uint32_t)status) &&
        xr_value_format_text(*sink, status == XR_XIR_VALUE_NOT_SENDABLE ?
            ", task failure contains a non-Sendable error) at " : ") at ");
    XrtSourceMap close_map = {close, close ? 1u : 0u, NULL, 0};
    return prefix && diagnostic_location(*sink, &map, source ? 1u : 0u) && xr_value_format_text(*sink, "\n") &&
        (!close || (xr_value_format_text(*sink, "note: directory cleanup rejected its token at ") &&
            diagnostic_location(*sink, &close_map, 1) && xr_value_format_text(*sink, "\n")));
}

XR_FUNC void xrt_value_failure_report(XrXirValueStatus status, const XrtSourceLocation *source) {
    (void)xrt_value_failure_format(status, source, NULL, &stderr_sink);
}

XR_FUNC void xrt_value_failure_report_with_directory_close(XrXirValueStatus status, const XrtSourceLocation *primary,
    const XrtSourceLocation *close) {
    (void)xrt_value_failure_format(status, primary, close, &stderr_sink);
}

XR_FUNC bool xrt_null_unwrap_format(const XrtSourceLocation *source, const XrValueFormatSink *sink) {
    XrtSourceMap map = {source, source ? 1u : 0u, NULL, 0};
    return sink && xr_value_format_text(*sink, "[Uncaught Panic] E0413: null value unwrapped at ") &&
        diagnostic_location(*sink, &map, source ? 1u : 0u) && xr_value_format_text(*sink, "\n");
}

XR_FUNC void xrt_null_unwrap_report(const XrtSourceLocation *source) {
    (void)xrt_null_unwrap_format(source, &stderr_sink);
}

XR_FUNC bool xrt_output_failure_format(const XrtSourceMap *map, XrtOutputFailure output, const XrValueFormatSink *sink) {
    XrtIoResult failure = output.io;
    if (failure.broken_pipe) return true;
    if (!sink || !xr_value_format_text(*sink, "xray: output ") ||
        !xr_value_format_text(*sink, output.operation == XRT_OUTPUT_FLUSH ? "flush" : "write") ||
        !xr_value_format_text(*sink, " failed at ") || !diagnostic_location(*sink, map, output.source_id)) return false;
    if (failure.domain == XRT_IO_NONE) return xr_value_format_text(*sink, " [no system code]\n");
    return xr_value_format_text(*sink, failure.domain == XRT_IO_WINDOWS ? " [win32=" : " [errno=") &&
        diagnostic_number(*sink, failure.code) && xr_value_format_text(*sink, "]\n");
}

XR_FUNC XR_NORET void xrt_output_exit(const XrtSourceMap *map, XrtIoResult failure,
    XrtOutputOperation operation, uint32_t id) {
    (void)xrt_output_failure_format(map, (XrtOutputFailure){.io=failure,.operation=operation,.source_id=id}, &stderr_sink);
    _Exit(74);
}

/* Tasks on different threads print whole lines: no other line lands between
 * a line's pieces, separators and newline. */
static xr_mutex_t print_lock = XR_MUTEX_INITIALIZER;

/* A line shorter than PRINT_SHORT_LINE bytes is joined on the stack; a longer
 * one is gathered, PRINT_BATCH pieces per write. */
enum { PRINT_BATCH = 32, PRINT_SHORT_LINE = 256 };

/* Joins a short line into `line`; returns its length, or 0 if it is long. */
static size_t print_short_line(char *line, const XrtPrintPiece *pieces, uint32_t count) {
    size_t length = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (pieces[i].length >= PRINT_SHORT_LINE - length) return 0;
        if (pieces[i].length) memcpy(line + length, pieces[i].bytes, pieces[i].length);
        length += pieces[i].length;
        line[length++] = i + 1 == count ? '\n' : ' ';
    }
    if (!count) line[length++] = '\n';
    return length;
}

XRAY_API bool xrt_print_line(const XrtPrintPiece *pieces, uint32_t count, uint32_t source_location_id) {
    XR_CHECK(pieces || !count, "a printed line names its pieces");
    for (uint32_t i = 0; i < count; ++i)
        XR_CHECK(pieces[i].bytes || !pieces[i].length, "a nonempty print piece has bytes");
    XrtStdoutBinding binding = stdout_binding;
    if (binding.guard) {
        binding.guard(binding.context, true);
        if (xrt_exec_boundary()->status != XRT_STATUS_OK) return true;
    }
    xr_mutex_lock(&print_lock);
    /* Flush preceding CRT output before bypassing newline translation. */
    XrtIoResult result = xrt_io_flush_stdout();
    XrtOutputOperation operation = XRT_OUTPUT_FLUSH;
    char line[PRINT_SHORT_LINE];
    size_t short_length = result.failed ? 0 : print_short_line(line, pieces, count);
    if (short_length) {
        /* One plain write is cheaper in the kernel than a gathered one. */
        operation = XRT_OUTPUT_WRITE;
        result = xrt_io_write(1, line, short_length);
    } else if (!result.failed) {
        /* A long line has at least one piece. */
        operation = XRT_OUTPUT_WRITE;
        XrtIoSpan spans[2 * PRINT_BATCH];
        for (uint32_t at = 0; !result.failed && at < count;) {
            uint32_t batch = count - at < PRINT_BATCH ? count - at : PRINT_BATCH;
            for (uint32_t i = 0; i < batch; ++i) {
                spans[2 * i] = (XrtIoSpan){pieces[at + i].bytes, pieces[at + i].length};
                spans[2 * i + 1] = (XrtIoSpan){at + i + 1 == count ? "\n" : " ", 1};
            }
            at += batch;
            result = xrt_io_write_spans(1, spans, 2 * (size_t)batch);
        }
    }
    xr_mutex_unlock(&print_lock);
    if (binding.guard) {
        binding.guard(binding.context, false);
        if (xrt_exec_boundary()->status != XRT_STATUS_OK) return true;
    }
    /* An output failure is fatal; outside a process the program owns it
     * ends the execution. */
    if (result.failed) (void)xrt_fail_output(xrt_exec_current(), result, operation, source_location_id);
    return result.failed;
}

XRAY_API size_t xrt_print_text_i64(char *out, int64_t value) {
    _Static_assert(XR_TEXT_I64_DISPLAY_MAX <= XRT_PRINT_TEXT_MAX, "i64 text fits a print buffer");
    return xr_text_display_i64(value, (uint8_t *)out);
}

XRAY_API size_t xrt_print_text_f64(char *out, uint64_t bits) {
    size_t length = 0;
    XR_CHECK(xr_float_to_decimal(64, bits, out, XRT_PRINT_TEXT_MAX, &length), "every binary64 pattern has canonical text");
    return length;
}

XRAY_API size_t xrt_print_text_rune(char *out, uint64_t rune, uint32_t source_location_id) {
    _Static_assert(XR_TEXT_RUNE_UTF8_MAX <= XRT_PRINT_TEXT_MAX, "rune text fits a print buffer");
    (void)source_location_id;
    size_t length = rune <= UINT32_MAX ? xr_text_encode_rune((uint32_t)rune, (uint8_t *)out) : 0;
    XRT_PROVEN(length, "a Rune is a Unicode scalar value");
    return length;
}

XR_FUNC bool xrt_clock_failure_format(const XrtSourceMap *map, XrtHostClockFailure failure, const XrValueFormatSink *sink) {
    const char *clock = failure.kind == 1 ? "realtime" : failure.kind == 2 ? "process-cpu" :
        failure.kind == 4 ? "utc-offset" : "monotonic";
    const char *reason = failure.reason == XRT_CLOCK_OUT_OF_RANGE ? " out of range at " : " read failed at ";
    return sink && xr_value_format_text(*sink, "xray: host clock ") && xr_value_format_text(*sink, clock) &&
        xr_value_format_text(*sink, reason) && diagnostic_location(*sink, map, failure.source_id) &&
        xr_value_format_text(*sink, "\n");
}

XR_FUNC XR_NORET void xrt_clock_exit(const XrtSourceMap *map, XrtHostClockFailure failure) {
    (void)xrt_clock_failure_format(map, failure, &stderr_sink);
    _Exit(1);
}

static bool deadlock_location(XrValueFormatSink sink, const XrtSourceLocation *location) {
    XrtSourceMap map = {location, 1, NULL, 0};
    return diagnostic_location(sink, &map, 1);
}

/* "waits [at LOC] for task N", "... to receive from the channel made at LOC",
 * "running", "ready to run", "in a blocking call (OP) at LOC". */
static bool deadlock_wait_format(XrValueFormatSink sink, const XrtTaskRow *row) {
    if (row->wait == XRT_WAIT_RUNNING) return xr_value_format_text(sink, "running");
    if (row->wait == XRT_WAIT_READY) return xr_value_format_text(sink, "ready to run");
    if (row->wait == XRT_WAIT_CALLING) {
        bool ok = xr_value_format_text(sink, "in a blocking call");
        if (ok && row->operation)
            ok = xr_value_format_text(sink, " (") && xr_value_format_text(sink, row->operation) &&
                xr_value_format_text(sink, ")");
        return ok && (!row->at || (xr_value_format_text(sink, " at ") && deadlock_location(sink, row->at)));
    }
    bool ok = xr_value_format_text(sink, "waits");
    if (ok && row->at) ok = xr_value_format_text(sink, " at ") && deadlock_location(sink, row->at);
    const char *channel = NULL;
    switch (row->wait) {
    case XRT_WAIT_AWAIT: return ok && xr_value_format_text(sink, " for task ") && diagnostic_number(sink, row->awaiting);
    case XRT_WAIT_EVENT: return ok && xr_value_format_text(sink, " for an event that cannot happen");
    case XRT_WAIT_SEND: channel = " to send on "; break;
    case XRT_WAIT_RECEIVE: channel = " to receive from "; break;
    case XRT_WAIT_SELECT: return ok && xr_value_format_text(sink, " in a select");
    default: return ok;
    }
    ok = ok && xr_value_format_text(sink, channel);
    if (!row->object) return ok && xr_value_format_text(sink, "a channel");
    return ok && xr_value_format_text(sink, "the channel made at ") && deadlock_location(sink, row->object);
}

/* One line per listed task, then how many more there were. */
static bool task_rows_format(XrValueFormatSink sink, const XrtTaskRow *rows, uint32_t listed, uint32_t total) {
    bool ok = true;
    for (uint32_t i = 0; ok && i < listed; ++i) {
        const XrtTaskRow *row = &rows[i];
        if (row->top_level) ok = xr_value_format_text(sink, "  top-level code");
        else {
            ok = xr_value_format_text(sink, "  task ") && diagnostic_number(sink, row->id);
            if (ok && row->name_length && row->name_length <= XRT_TASK_ROW_NAME)
                ok = xr_value_format_text(sink, " (") && diagnostic_path(sink, row->name, row->name_length) &&
                    xr_value_format_text(sink, ")");
            if (ok && row->start) ok = xr_value_format_text(sink, " started at ") && deadlock_location(sink, row->start);
        }
        ok = ok && xr_value_format_text(sink, ": ") && deadlock_wait_format(sink, row) && xr_value_format_text(sink, "\n");
    }
    if (ok && total > listed)
        ok = xr_value_format_text(sink, "  and ") && diagnostic_number(sink, total - listed) &&
            xr_value_format_text(sink, " more\n");
    return ok;
}

XR_FUNC bool xrt_deadlock_format(const XrtDeadlockReport *report, const XrValueFormatSink *output) {
    if (!report || !output || report->listed > XRT_TASK_ROWS || report->listed > report->waiting) return false;
    XrValueFormatSink sink = *output;
    _Static_assert(XR_ERR_CORO_DEADLOCK == 701, "the deadlock report names its registered code");
    bool ok = xr_value_format_text(sink, "[Fatal] E0701: deadlock: ");
    if (report->ended) {
        ok = ok && diagnostic_number(sink, report->waiting) &&
            xr_value_format_text(sink, report->waiting == 1 ? " task is still waiting after the top-level code ended, "
                "and nothing can wake it" : " tasks are still waiting after the top-level code ended, "
                "and nothing can wake them");
    } else {
        ok = ok && xr_value_format_text(sink, "every task is waiting and nothing can wake any of them");
    }
    return ok && xr_value_format_text(sink, "\n") &&
        task_rows_format(sink, report->tasks, report->listed, report->waiting);
}

XR_FUNC bool xrt_deadlock_report(const XrtDeadlockReport *report) {
    return xrt_deadlock_format(report, &stderr_sink);
}

XR_FUNC bool xrt_alive_format(const XrtAliveReport *report, const XrValueFormatSink *output) {
    if (!report || !output || report->listed > XRT_TASK_ROWS || report->listed > report->alive) return false;
    XrValueFormatSink sink = *output;
    bool ok = xr_value_format_text(sink, report->interrupted ? "[Note] interrupted: " : "[Note] ") &&
        diagnostic_number(sink, report->alive);
    if (report->cancelled)
        ok = ok && xr_value_format_text(sink, report->alive == 1 ? " cancelled background task keeps" :
            " cancelled background tasks keep");
    else ok = ok && xr_value_format_text(sink, report->alive == 1 ? " task keeps" : " tasks keep");
    ok = ok && xr_value_format_text(sink, " the program running");
    if (!report->interrupted)
        ok = ok && xr_value_format_text(sink, " ") && diagnostic_number(sink, report->after_ms) &&
            xr_value_format_text(sink, " ms");
    ok = ok && xr_value_format_text(sink, !report->cancelled ? " after the top-level code ended\n" :
        report->alive == 1 ? " after the end of the program cancelled it\n" :
        " after the end of the program cancelled them\n");
    return ok && task_rows_format(sink, report->tasks, report->listed, report->alive);
}

XR_FUNC bool xrt_alive_report(const XrtAliveReport *report) {
    return xrt_alive_format(report, &stderr_sink);
}
