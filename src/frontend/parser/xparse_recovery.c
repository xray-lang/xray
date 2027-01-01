/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xparse_recovery.c - Read a text that is still being written
 *
 * KEY CONCEPT:
 *   An editor asks about names while some statement is unfinished. The parser
 *   then leaves out the innermost statement, member or arm with the mistake and
 *   reads the top-level statement again, so the tree has only complete nodes.
 *   How far such a part reaches, and where a block ends that lacks its `}`,
 *   follows from the indentation: the brackets are what is wrong.
 *   An editor can also ask about one name, the one that is being written. What
 *   holds it is then first read in a shorter form that still has the name.
 *   An ordinary parse takes no part in this.
 */
#include "xparse_internal.h"

/* After so many mistakes in one top-level statement, all of it is left out. */
enum { RECOVERY_ROUNDS = 64, BLOCK_LIMIT = 64 };

/* A block with items around the name in question: where it begins, the item that
 * has the name, and the one before that, or where the block begins. */
typedef struct NameBlock {
    const XrParserItem *holder;
    const char *start, *before, *item;
} NameBlock;

struct XrParserRecovery {
    XrSourceGaps gaps;
    int capacity;
    const char *statement;  /* the first token of the top-level statement, */
    const XrTypeAlias *aliases; /* what was defined before it, */
    int rounds;             /* and how often it was read */
    const char *wanted, *wanted_end; /* the name in question, or NULL, */
    NameBlock blocks[BLOCK_LIMIT];
    int depth;
    const char *before, *around; /* the top-level statement that it is in, and the one before */
    XrParserItem shortened; /* the item that was shortened around it, */
    int form;               /* and the form that it has now */
};

/* ========== Lines ========== */

static const char *line_start(const Parser *parser, const char *at) {
    while (at > parser->scanner.source && at[-1] != '\n') --at;
    return at;
}
static const char *first_text(const Parser *parser, const char *at) {
    while (at < parser->scanner.end && (*at == ' ' || *at == '\t' || *at == '\r')) ++at;
    return at;
}
static XrParserItem item_at(const Parser *parser, const Token *token, bool listed) {
    const char *line = line_start(parser, token->start);
    return (XrParserItem){token->start, token->line, (int) (first_text(parser, line) - line) + 1, listed};
}
static bool begins_line(const Parser *parser, const Token *token) {
    return first_text(parser, line_start(parser, token->start)) == token->start;
}

/* ========== Items ========== */

/* Whether the item before this one went on into the line of this one, as the
 * type of `half:` does into `links: i64` below it. A mistake here is its fault. */
static bool took_the_line(const Parser *parser, const XrParserItem *before, const XrParserItem *item) {
    const char *first = first_text(parser, line_start(parser, item->start));
    return item->line > before->line && first < item->start && item->indent <= before->indent &&
        !strchr("{}()[]", *first);
}
static void note_block_item(Parser *parser, const XrParserItem *holder) {
    struct XrParserRecovery *recovery = parser->recovery;
    const char *at = parser->current.start;
    if (!recovery->wanted || at > recovery->wanted) return;
    NameBlock *last = recovery->depth ? &recovery->blocks[recovery->depth - 1] : NULL;
    if (last && last->holder == holder) {
        last->before = last->item;
        last->item = at;
    } else if (recovery->depth < BLOCK_LIMIT) {
        const char *start = parser->previous.start + parser->previous.length;
        recovery->blocks[recovery->depth++] = (NameBlock){holder, start, start, at};
    }
}
XR_FUNC void xr_parser_begin_item(Parser *parser, const XrParserItem *holder, bool listed) {
    if (!parser->recovery || parser->failed_line) return;
    note_block_item(parser, holder);
    const XrParserItem item = item_at(parser, &parser->current, listed);
    if (parser->item.start == holder->start || !took_the_line(parser, &parser->item, &item)) parser->item = item;
    /* What stands no deeper than the head of a block is not in the block. */
    if (!parser->unclosed && parser->item.indent <= holder->indent && parser->item.line > holder->line &&
        begins_line(parser, &parser->current)) parser->unclosed = parser->current.start;
}
XR_FUNC void xr_parser_end_items(Parser *parser, const XrParserItem *holder) {
    if (!parser->recovery || parser->failed_line) return;
    struct XrParserRecovery *recovery = parser->recovery;
    if (recovery->depth && recovery->blocks[recovery->depth - 1].holder == holder &&
        parser->current.start <= recovery->wanted) --recovery->depth;
    const Token *at = &parser->current;
    if (!parser->unclosed && at->length && begins_line(parser, at) && item_at(parser, at, false).indent < holder->indent)
        parser->unclosed = at->start;
    if (!parser->unclosed && at->type == TK_EOF) parser->unclosed = at->start;
    parser->item = *holder;
}

/* `p.` at the end of a line is a name that is still to come, and not the word
 * that the next statement begins with. */
XR_FUNC void xr_parser_note_open_dot(Parser *parser) {
    const Token *at = &parser->current;
    const bool dot = parser->previous.type == TK_DOT || parser->previous.type == TK_QUESTION_DOT;
    if (dot && !parser->failed_line && at->length && begins_line(parser, at) &&
        item_at(parser, at, false).indent <= parser->item.indent)
        xr_parser_error_at_previous(parser, "a name is missing");
}
/* A top-level statement ends where the next one begins, or its last line has
 * been the one of the next statement. */
XR_FUNC void xr_parser_note_taken_line(Parser *parser) {
    const XrParserItem next = item_at(parser, &parser->current, false);
    if (!parser->failed_line && parser->current.length && took_the_line(parser, &parser->item, &next))
        xr_parser_error_at_current(parser, "the statement before this one is not finished");
}

/* ========== How far an item reaches ========== */

/* The place on the line of the item that ends it, or NULL: a closing bracket
 * of something around it, or the separator, which goes with the item. */
static const char *item_end_on_line(const Parser *parser, const XrParserItem *item) {
    static const XrSourceGaps none = {0};
    Scanner scanner = parser->scanner;
    scanner.current = item->start;
    scanner.line = item->line;
    scanner.line_start = line_start(parser, item->start);
    scanner.pending_error = NULL;
    scanner.gaps = &none;
    uint64_t braces = 0; /* one bit for each open bracket, set for `{` */
    int depth = 0;
    for (bool first = true; xr_parser_healthy(parser); first = false) {
        const Token token = xr_scanner_scan(&scanner);
        if (token.type == TK_EOF) return token.start;
        if (token.line != item->line || token.type == TK_ERROR) return NULL;
        switch (token.type) {
        case TK_LPAREN: case TK_LBRACKET: case TK_LBRACE:
            if (depth == 64) return NULL;
            braces = (braces << 1) | (token.type == TK_LBRACE);
            ++depth;
            break;
        case TK_RBRACE: /* ends everything that is open within its braces */
            while (depth && !(braces & 1)) { braces >>= 1; --depth; }
            if (!depth && !first) return token.start;
            braces >>= 1;
            depth -= depth > 0;
            break;
        case TK_RPAREN: case TK_RBRACKET:
            if (!depth && !first) return token.start;
            if (braces & 1) break;
            braces >>= 1;
            depth -= depth > 0;
            break;
        case TK_SEMICOLON: if (!depth) return token.start + token.length; break;
        case TK_COMMA: if (!depth && item->listed) return token.start + token.length; break;
        default: break;
        }
    }
    return NULL;
}
/* Lines that stand deeper belong to the item, and so does a bracket below its
 * first text. Whole lines count, as an open string hides all tokens after it. */
static const char *item_end(const Parser *parser, const XrParserItem *item) {
    const char *end = parser->scanner.end, *at = item_end_on_line(parser, item);
    if (at) return at;
    at = item->start;
    for (;;) {
        while (at < end && *at != '\n') ++at;
        if (at == end) return end;
        const char *line = ++at;
        at = first_text(parser, line);
        if (at == end || *at == '\n' || (*at == '/' && at + 1 < end && at[1] == '/')) continue;
        const int indent = (int) (at - line) + 1;
        if (indent > item->indent) continue;
        if (indent < item->indent || !strchr("{}()[]", *at)) return at;
    }
}

/* ========== Gaps ========== */

static void add_gap(Parser *parser, XrSourceGap gap) {
    XrSourceGaps *gaps = &parser->recovery->gaps;
    XR_PARSE_PUSH(parser, gaps->rows, gaps->count, parser->recovery->capacity, gap);
}
/* The block that ends at this place lacks its `}`. */
static void supply_brace(Parser *parser, const char *at) {
    XrSourceGaps *gaps = &parser->recovery->gaps;
    for (int i = gaps->first; i < gaps->count; ++i) {
        XrSourceGap *gap = &gaps->rows[i];
        if (gap->start != at || gap->end != at) continue;
        ++gap->braces;
        return;
    }
    add_gap(parser, (XrSourceGap){at, at, 1, NULL});
}
/* A larger part holds smaller ones, and blocks that end with it. */
static void forget_gaps(Parser *parser, const char *start, const char *end) {
    XrSourceGaps *gaps = &parser->recovery->gaps;
    int kept = gaps->first;
    for (int i = gaps->first; i < gaps->count; ++i)
        if (gaps->rows[i].start < start || gaps->rows[i].end > end) gaps->rows[kept++] = gaps->rows[i];
    gaps->count = kept;
}
/* WANTED is a name that the text has once, or NULL. */
XR_FUNC bool xr_parser_recovery_open(Parser *parser, const char *wanted) {
    parser->recovery = ast_alloc(parser->compiler_session, sizeof(*parser->recovery));
    if (!parser->recovery) return false;
    *parser->recovery = (struct XrParserRecovery){0};
    parser->scanner.gaps = &parser->recovery->gaps;
    const char *at = wanted ? strstr(parser->scanner.source, wanted) : NULL;
    parser->recovery->wanted = at;
    parser->recovery->wanted_end = at ? at + strlen(wanted) : NULL;
    return true;
}

/* ========== The name that an editor asks about ========== */

/* What can follow the name where the text ends too early. The value of a field
 * and the arguments of a call belong to the name and stand in the brackets; a
 * body, an arrow with a body and the value of a variable follow behind them.
 * The gap of the scanner explains the letters. */
static const struct {
    const char *inside, *behind;
} endings[] = {{"", ""}, {"", "{}"}, {"", "A{}"}, {"", "=0"}, {":0", ""}, {":0", "{}"}, {":0", "A{}"},
    {"()", ""}, {"()", "{}"}, {"()", "A{}"}};
enum { ENDINGS = sizeof(endings) / sizeof(*endings), OPEN_LIMIT = 64, SUPPLIED_LIMIT = OPEN_LIMIT + 8 };

typedef struct OpenBracket {
    char closer;
    const char *operand; /* where the value begins that the brackets belong to */
} OpenBracket;
/* What is in front of the name within its item. */
typedef struct NameContext {
    OpenBracket open[OPEN_LIMIT];
    int depth;
    bool angles;         /* some `<` may open type arguments */
    const char *operand; /* where the value begins that the name is a member of, or the name */
} NameContext;

static bool is_operand(XrTokenType type) {
    return type == TK_NAME || type == TK_THIS || type == TK_SUPER || type == TK_TRUE || type == TK_FALSE ||
        type == TK_NULL || (type >= TK_LITERAL_INT && type <= TK_RAW_TEMPLATE_STRING) ||
        (type >= TK_STRING && type <= TK_LAST_KEYWORD);
}
/* Reads the tokens from START up to the name. False when it is not one of them. */
static bool read_context(const Parser *parser, const XrParserItem *item, const char *start, bool angles, NameContext *out) {
    static const XrSourceGaps none = {0};
    Scanner scanner = parser->scanner;
    scanner.current = start;
    scanner.line = item->line;
    scanner.line_start = line_start(parser, start);
    scanner.pending_error = NULL;
    scanner.gaps = &none;
    *out = (NameContext){0};
    const char *operand = NULL, *wanted = parser->recovery->wanted;
    XrTokenType before = TK_EOF;
    while (xr_parser_healthy(parser)) {
        const Token token = xr_scanner_scan(&scanner);
        const bool member = before == TK_DOT || before == TK_QUESTION_DOT;
        if (token.start == wanted) {
            out->operand = member ? operand : wanted;
            return true;
        }
        if (token.start > wanted || token.type == TK_EOF || token.type == TK_ERROR) return false;
        const bool opens = angles && token.type == TK_LT && is_operand(before);
        out->angles |= token.type == TK_LT;
        before = token.type;
        if (token.type == TK_LPAREN || token.type == TK_LBRACKET || token.type == TK_LBRACE || opens) {
            if (out->depth == OPEN_LIMIT) return false;
            const char closer = token.type == TK_LPAREN ? ')' : token.type == TK_LBRACKET ? ']' : opens ? '>' : '}';
            out->open[out->depth++] = (OpenBracket){closer, operand ? operand : token.start};
            operand = NULL;
        } else if (token.type == TK_RPAREN || token.type == TK_RBRACKET || token.type == TK_RBRACE ||
                   (angles && token.type == TK_GT && out->depth && out->open[out->depth - 1].closer == '>')) {
            if (!out->depth) return false;
            operand = out->open[--out->depth].operand;
        } else if (token.type != TK_DOT && token.type != TK_QUESTION_DOT && !(member && operand))
            operand = is_operand(token.type) ? token.start : NULL;
    }
    return false;
}
/* A name in `"${"` stands in a string as long as nothing ends the text. */
static const char *interpolation_start(const Parser *parser, const char *from) {
    for (const char *at = parser->recovery->wanted; at - 2 >= from && at[-1] != '\n'; --at)
        if (at[-1] == '{' && at[-2] == '$') return at;
    return NULL;
}
/* Shortens the item in the next of its forms that keep the name. They go on
 * from the name with an ending and what closes the brackets before it, without
 * and with brackets for type arguments; the last ones have only the name and
 * the value that it is a member of. The text before FROM is read already.
 * False when there is no other form. */
static bool shorten_item(Parser *parser, const XrParserItem *item, const char *from, const char *end) {
    struct XrParserRecovery *recovery = parser->recovery;
    const bool same = recovery->shortened.start && recovery->shortened.start == item->start;
    int form = same ? recovery->form + 1 : 0;
    recovery->shortened = *item;
    for (; form < 2 * ENDINGS + 2; ++form) {
        NameContext context;
        const bool alone = form >= 2 * ENDINGS, angles = alone != form % 2; /* the longer value first */
        const char *start = item->start;
        bool known = read_context(parser, item, start, angles, &context);
        if (!known && alone && (start = interpolation_start(parser, item->start)) != NULL)
            known = read_context(parser, item, start, angles, &context);
        if (!known || (angles && !context.angles) || (alone && !context.operand)) continue;
        char *supplied = NULL;
        if (!alone) {
            supplied = ast_alloc(parser->compiler_session, SUPPLIED_LIMIT);
            if (!supplied) return false;
            int length = (int) strlen(endings[form / 2].inside);
            memcpy(supplied, endings[form / 2].inside, (size_t) length);
            while (context.depth) supplied[length++] = context.open[--context.depth].closer;
            const int behind = (int) strlen(endings[form / 2].behind);
            memcpy(supplied + length, endings[form / 2].behind, (size_t) behind);
            length += behind;
            if (item->listed) supplied[length++] = ','; /* in front of an item that may follow */
            supplied[length] = '\0';
        }
        forget_gaps(parser, item->start, end);
        if (alone && context.operand > from) add_gap(parser, (XrSourceGap){from, context.operand, 0, NULL});
        add_gap(parser, (XrSourceGap){recovery->wanted_end, end, 0, supplied});
        recovery->form = form;
        return true;
    }
    recovery->form = form;
    return false;
}
/* Whether no name can stand where the name in question does. At the start of a
 * line that is no answer, because the line before it may lack its end. */
static bool is_out_of_place(const Parser *parser) {
    const char *wanted = parser->recovery->wanted, *before = wanted;
    if (!wanted || parser->failed_at != wanted) return false;
    while (before > parser->scanner.source && (before[-1] == ' ' || before[-1] == '\t')) --before;
    return before > parser->scanner.source && before[-1] != '\n' && before[-1] != '\r';
}
/* Takes the mistake of an item out of the text from FROM on. */
static void leave_out(Parser *parser, const XrParserItem *item, const char *from, bool refused) {
    const struct XrParserRecovery *recovery = parser->recovery;
    const XrParserItem *whole = item;
    /* An item within the shortened one fails because of the form. */
    if (recovery->wanted && recovery->shortened.start && item->start >= recovery->shortened.start &&
        recovery->wanted >= item->start && recovery->wanted < item_end(parser, item)) whole = &recovery->shortened;
    const XrParserItem left = *whole;
    const char *end = item_end(parser, &left);
    if (from < left.start) from = left.start;
    if (!refused && recovery->wanted && recovery->wanted >= from && recovery->wanted < end &&
        shorten_item(parser, &left, from, end)) return;
    forget_gaps(parser, left.start, end);
    add_gap(parser, (XrSourceGap){from, end, 0, NULL});
}
XR_FUNC void xr_parser_begin_statement(Parser *parser) {
    struct XrParserRecovery *recovery = parser->recovery;
    if (!recovery) return;
    parser->unclosed = NULL;
    parser->item = item_at(parser, &parser->current, false);
    if (recovery->wanted && parser->current.start <= recovery->wanted) recovery->depth = 0;
    if (recovery->statement == parser->current.start) return;
    /* Only the end of the statement is left, with the name in question. */
    if (recovery->shortened.start && recovery->shortened.start == recovery->statement &&
        parser->current.start <= recovery->wanted) return;
    if (recovery->wanted && recovery->wanted >= parser->current.start) {
        recovery->before = recovery->around ? recovery->around : parser->current.start;
        recovery->around = parser->current.start;
    }
    recovery->statement = parser->current.start;
    recovery->aliases = xr_type_scope_last(parser->type_scope);
    recovery->gaps.first = recovery->gaps.count;
    recovery->rounds = 0;
}
XR_FUNC void xr_parser_read_again(Parser *parser, const Parser *begin) {
    struct XrParserRecovery *recovery = parser->recovery;
    const XrParserItem item = ++recovery->rounds < RECOVERY_ROUNDS ? parser->item : begin->item;
    const char *unclosed = recovery->rounds < RECOVERY_ROUNDS ? parser->unclosed : NULL;
    const bool out_of_place = is_out_of_place(parser);
    *parser = *begin;
    xr_type_scope_forget(parser->type_scope, recovery->aliases);
    if (parser->current.type != TK_RBRACE || parser->current.length) {
        if (unclosed) supply_brace(parser, unclosed);
        else leave_out(parser, &item, parser->current.start, out_of_place);
        Scanner *scanner = &parser->scanner; /* Back in front of the first token. */
        scanner->current = scanner->start;
        scanner->line = scanner->start_line;
        scanner->line_start = scanner->start_line_start;
        scanner->pending_error = NULL;
    } /* Otherwise a supplied `}` was one too many; go on behind it. */
    if (xr_parser_healthy(parser)) parser->current = xr_scanner_scan(&parser->scanner);
}

/* ========== What was left out ========== */

static int compare_gaps(const void *left, const void *right) {
    const XrSourceGap *a = left, *b = right;
    return (a->start > b->start) - (a->start < b->start);
}
/* Counts the lines up to AT. */
static XrNameSpan place_of(const char **seen, const char **line, int *number, const char *at) {
    for (; *seen < at; ++*seen) {
        if (**seen != '\n') continue;
        ++*number;
        *line = *seen + 1;
    }
    return (XrNameSpan){*number, (int) (at - *line) + 1};
}
XR_FUNC void xr_parser_list_unread(Parser *parser, ProgramNode *program) {
    const XrSourceGaps *gaps = parser->recovery ? &parser->recovery->gaps : NULL;
    if (!gaps || !gaps->count) return;
    XrUnreadText *rows = ast_alloc_array(parser->compiler_session, sizeof(*rows), (size_t) gaps->count);
    if (!rows) return;
    qsort(gaps->rows, (size_t) gaps->count, sizeof(*gaps->rows), compare_gaps);
    const char *seen = parser->scanner.source, *line = seen;
    int number = 1, count = 0;
    for (int i = 0; i < gaps->count; ++i) {
        const XrSourceGap *gap = &gaps->rows[i];
        if (gap->end == gap->start) continue;
        const XrNameSpan start = place_of(&seen, &line, &number, gap->start);
        const XrNameSpan end = place_of(&seen, &line, &number, gap->end);
        rows[count++] = (XrUnreadText){start.line, start.column, end.line, end.column};
    }
    program->unread = rows;
    program->unread_count = count;
}

XR_FUNC size_t xr_parser_wanted_front(const Parser *parser, bool before, char *output) {
    const struct XrParserRecovery *recovery = parser->recovery;
    if (!recovery || !recovery->around) return SIZE_MAX;
    const char *at = before && !recovery->depth ? recovery->before : recovery->around;
    size_t length = 0;
    for (int i = 0; i <= recovery->depth; ++i) {
        const NameBlock *block = i < recovery->depth ? &recovery->blocks[i] : NULL;
        const size_t part = (size_t) ((block ? block->start : recovery->wanted) - at);
        if (output) memcpy(output + length, at, part);
        length += part;
        if (block) at = before && i + 1 == recovery->depth ? block->before : block->item;
    }
    return length;
}
XR_FUNC bool xr_parser_is_unfinished(const Parser *parser, const char *start) {
    const char *wanted = parser->recovery ? parser->recovery->wanted : NULL;
    return wanted && wanted >= start && wanted < parser->current.start;
}
