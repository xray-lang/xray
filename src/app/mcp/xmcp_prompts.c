/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xmcp_prompts.c - MCP prompt implementations
 *
 * KEY CONCEPT:
 *   Five predefined prompts for AI-assisted Xray development:
 *   - code-review: review Xray code for best practices
 *   - explain-error: explain compile/runtime errors
 *   - convert-to-xray: convert other language code to Xray
 *   - concurrency-pattern: recommend concurrency patterns
 *   - write-test: generate tests for Xray code
 */

#include "xmcp_json.h"
#include "xmcp_prompts.h"
#include "xmcp_protocol.h"
#include "xmcp_server.h"
#include "xmcp_knowledge.h"
#include "../../base/xjson.h"
#include "../../base/xmalloc.h"
#include "../../base/xchecks.h"
#include <string.h>
#include <stdio.h>

/* --------------------------------------------------------------------------
 * Prompt definitions
 * -------------------------------------------------------------------------- */

static const XmcpPromptDef PROMPTS[] = {
    {"code-review",
     "Review Xray code for best practices, correctness, and style. "
     "Provides actionable feedback with code examples.",
     1,
     {{"code", "Xray source code to review", true}}},
    {"explain-error",
     "Explain an Xray compile error or runtime error in plain language. "
     "Suggests fixes with corrected code examples.",
     1,
     {{"error", "The error message to explain", true}}},
    {"convert-to-xray",
     "Convert code from another programming language to idiomatic Xray. "
     "Preserves logic while using Xray-specific features.",
     2,
     {{"code", "Source code to convert", true},
      {"sourceLanguage", "Original language (e.g., Python, JavaScript, Go)", false}}},
    {"concurrency-pattern",
     "Recommend the best Xray concurrency pattern for a given task. "
     "Covers channels, go/await, scope, select, const capabilities, and explicit transfer.",
     1,
     {{"description", "Description of what the concurrent code should do", true}}},
    {"write-test",
     "Generate @test functions for the given Xray code. "
     "Uses expect, expectEqual, expectThrows, and isolated panic tests.",
     1,
     {{"code", "Xray source code to write tests for", true}}},
};

#define PROMPT_COUNT ((int) (sizeof(PROMPTS) / sizeof(PROMPTS[0])))

XR_FUNC size_t xmcp_prompts_count(void) {
    return (size_t) PROMPT_COUNT;
}

XR_FUNC const XmcpPromptDef *xmcp_prompts_table(void) {
    return PROMPTS;
}

/* --------------------------------------------------------------------------
 * System message content (embedded language knowledge for prompts)
 * -------------------------------------------------------------------------- */

static const char SYSTEM_PREAMBLE[] =
    "You are an expert Xray language assistant. "
    "Xray is a statically-typed scripting language with native concurrency. "
    "Key features:\n"
    "- Types: exact scalars (i8..i64, u8..u64, f32/f64, isize/usize), "
    "string, bool, Array<T>, Map<K,V>, Set<T>, "
    "Channel<T>, JSON.Value\n"
    "- Concurrency: go/await, const Channel, scope, select, explicit move/copy\n"
    "- Safety: if it compiles, it's concurrency-safe\n"
    "- OOP: class (extends), struct (value type), interface (implements), "
    "enum\n"
    "- Generics: class Box<T>, fn map<T,U>(...)\n"
    "- Testing uses @test with expect, expectEqual and expectThrows\n"
    "- Modules: import http/json/time/math/io/os/net/ws/crypto etc.\n\n";

static const char CODE_REVIEW_SYSTEM[] =
    "Review the following Xray code. Check for:\n"
    "1. Correctness: type errors, missing imports, logic bugs\n"
    "2. Concurrency safety: shared mutable state, channel usage\n"
    "3. Style: naming conventions, unnecessary complexity\n"
    "4. Performance: inefficient patterns, unnecessary copies\n"
    "Provide specific line-by-line feedback with corrected code.\n";

static const char EXPLAIN_ERROR_SYSTEM[] =
    "Explain the following Xray error message in plain language.\n"
    "1. What the error means\n"
    "2. Common causes\n"
    "3. How to fix it with a corrected code example\n"
    "Important Xray rules:\n"
    "- Channel handles use a stable const binding\n"
    "- go closures cannot capture ordinary local var/const reference values (pass as params)\n"
    "- Arrow function params MUST have type annotations\n"
    "- Quotes inside ${} interpolation are allowed; nested strings are scanned as expressions\n";

static const char CONVERT_SYSTEM[] =
    "Convert the following code to idiomatic Xray. Guidelines:\n"
    "1. Use exact Xray scalar types such as i64 or f64, and string (not str)\n"
    "2. Use match instead of switch\n"
    "3. Use for-in range (for i in 0..n) when possible\n"
    "4. Use Channel + go for concurrency instead of threads/async-await\n"
    "5. Use struct for value types, class for reference types\n"
    "6. All function params must have type annotations\n"
    "7. Use const for immutable bindings\n";

static const char CONCURRENCY_SYSTEM[] =
    "Recommend the best Xray concurrency pattern. Options:\n"
    "1. go + await: simple fire-and-wait\n"
    "2. Channel: producer-consumer, pipeline\n"
    "3. scope: structured concurrency (wait for all)\n"
    "4. select: multiplex channels with timeout\n"
    "5. const/synchronized capability: verified cross-execution sharing\n"
    "6. await all / await any: fan-out patterns\n"
    "Rules: named Channel handles use const. go arguments that transfer execution-local heap "
    "values "
    "must use "
    "copy(...) or move. Cannot capture ordinary local var reference values in go "
    "closures.\n";

static const char WRITE_TEST_SYSTEM[] =
    "Generate @test functions for the given Xray code.\n"
    "1. Use @test annotation before each test function\n"
    "2. Declare a test as fn test_xxx() { ... }\n"
    "3. Use expectEqual(actual, expected) for values of the same Equal type\n"
    "4. Use expect(cond) for booleans. A failed assert is fatal.\n"
    "5. Use expectThrows(action) for a declared error from a zero-argument function\n"
    "6. Isolate an expected panic with @test(panics: \"E0430\") using its actual diagnostic code\n"
    "7. Name tests descriptively and cover normal, edge and error cases\n";

/* --------------------------------------------------------------------------
 * prompts/list handler
 * -------------------------------------------------------------------------- */

XR_FUNC XrJsonValue *xmcp_handle_prompts_list(XmcpServer *server, XmcpRpcError *error) {
    XR_DCHECK(server != NULL, "xmcp_handle_prompts_list: NULL server");
    (void) error;
    XrJsonValue *result = xjson_new_object();
    XrJsonValue *prompts = xjson_new_array();

    for (size_t i = 0; i < server->registry.prompt_count; i++) {
        const XmcpPromptDef *p = xmcp_registry_prompt_at(&server->registry, i);
        XrJsonValue *prompt = xjson_new_object();
        XMCP_JSON_STRING(prompt, "name", p->name);
        XMCP_JSON_STRING(prompt, "description", p->description);

        if (p->arg_count > 0) {
            XrJsonValue *args = xjson_new_array();
            for (int j = 0; j < p->arg_count; j++) {
                XrJsonValue *arg = xjson_new_object();
                XMCP_JSON_STRING(arg, "name", p->args[j].name);
                XMCP_JSON_STRING(arg, "description", p->args[j].description);
                XMCP_JSON_BOOL(arg, "required", p->args[j].required);
                xmcp_json_push(args, arg);
            }
            xmcp_json_set(prompt, "arguments", args);
        }

        xmcp_json_push(prompts, prompt);
    }

    xmcp_json_set(result, "prompts", prompts);
    return xmcp_json_finish(result);
}

/* --------------------------------------------------------------------------
 * prompts/get handler
 * -------------------------------------------------------------------------- */

/* Build a single-message array: preamble + system instructions + user input
 * merged into one "user" message.  MCP PromptMessage.role only allows
 * "user" | "assistant", so there is no separate system role. */
static XrJsonValue *build_prompt_messages(const char *system_text, const char *user_text) {
    XR_DCHECK(system_text != NULL, "build_prompt_messages: NULL system");
    XR_DCHECK(user_text != NULL, "build_prompt_messages: NULL user");

    /* Concatenate: SYSTEM_PREAMBLE + system_text + "\n\n" + user_text */
    size_t preamble_len = strlen(SYSTEM_PREAMBLE);
    size_t system_len = strlen(system_text);
    size_t user_len = strlen(user_text);
    size_t total = preamble_len + system_len + 2 /* \n\n */ + user_len + 1;
    char *combined = xr_malloc(total);
    if (!combined) { xmcp_json_fail(); return NULL; }

    XrJsonValue *messages = xjson_new_array();
    if (combined) {
        memcpy(combined, SYSTEM_PREAMBLE, preamble_len);
        memcpy(combined + preamble_len, system_text, system_len);
        combined[preamble_len + system_len] = '\n';
        combined[preamble_len + system_len + 1] = '\n';
        memcpy(combined + preamble_len + system_len + 2, user_text, user_len);
        combined[total - 1] = '\0';

        XrJsonValue *msg = xjson_new_object();
        XMCP_JSON_STRING(msg, "role", "user");
        XrJsonValue *content = xjson_new_object();
        XMCP_JSON_STRING(content, "type", "text");
        xmcp_json_set(content, "text", xjson_new_string(combined));
        XrJsonValue *arr = xjson_new_array();
        xmcp_json_push(arr, content);
        xmcp_json_set(msg, "content", arr);
        xmcp_json_push(messages, msg);
        xr_free(combined);
    }

    return xmcp_json_finish(messages);
}

XR_FUNC XrJsonValue *xmcp_handle_prompts_get(XmcpServer *server, XrJsonValue *params, XmcpRpcError *error) {
    XR_DCHECK(server != NULL, "xmcp_handle_prompts_get: NULL server");
    XR_DCHECK(error != NULL, "xmcp_handle_prompts_get: NULL error");

    if (!params || !xjson_is_object(params)) {
        error->code = XMCP_ERR_INVALID_PARAMS;
        snprintf(error->message, sizeof(error->message), "prompts/get: params must be an object");
        return NULL;
    }

    const char *name = xjson_get_string(params, "name");
    if (!name || name[0] == '\0') {
        error->code = XMCP_ERR_INVALID_PARAMS;
        snprintf(error->message, sizeof(error->message), "prompts/get: 'name' is required");
        return NULL;
    }

    XrJsonValue *arguments = xjson_get_object(params, "arguments");

    /* Dispatch by prompt name */
    const char *system_text = NULL;
    const char *user_arg = NULL;
    const char *user_arg_key = NULL;
    char user_buf[4096];
    const XmcpPromptDef *prompt = xmcp_registry_find_prompt(&server->registry, name);

    if (prompt && strcmp(name, "code-review") == 0) {
        system_text = CODE_REVIEW_SYSTEM;
        user_arg_key = "code";
    } else if (prompt && strcmp(name, "explain-error") == 0) {
        system_text = EXPLAIN_ERROR_SYSTEM;
        user_arg_key = "error";
    } else if (prompt && strcmp(name, "convert-to-xray") == 0) {
        system_text = CONVERT_SYSTEM;
        user_arg_key = "code";
        /* Append source language if provided */
        if (arguments) {
            const char *lang = xjson_get_string(arguments, "sourceLanguage");
            const char *code = xjson_get_string(arguments, "code");
            if (lang && code) {
                snprintf(user_buf, sizeof(user_buf), "Source language: %s\n\n```\n%s\n```", lang,
                         code);
                user_arg = user_buf;
            }
        }
    } else if (prompt && strcmp(name, "concurrency-pattern") == 0) {
        system_text = CONCURRENCY_SYSTEM;
        user_arg_key = "description";
    } else if (prompt && strcmp(name, "write-test") == 0) {
        system_text = WRITE_TEST_SYSTEM;
        user_arg_key = "code";
    }

    if (!system_text) {
        error->code = XMCP_ERR_INVALID_PARAMS;
        snprintf(error->message, sizeof(error->message), "prompts/get: unknown prompt '%s'", name);
        return NULL;
    }

    /* Get user argument if not already set */
    if (!user_arg && arguments && user_arg_key) {
        user_arg = xjson_get_string(arguments, user_arg_key);
    }
    if (!user_arg)
        user_arg = "(no input provided)";

    /* Build result */
    XrJsonValue *result = xjson_new_object();

    XMCP_JSON_STRING(result, "description", prompt->description);

    xmcp_json_set(result, "messages", build_prompt_messages(system_text, user_arg));
    return xmcp_json_finish(result);
}
