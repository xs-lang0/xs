#ifndef PARSER_H
#define PARSER_H

#include "core/lexer.h"
#include "core/ast.h"
#include "diagnostic/diagnostic.h"

typedef struct {
    char  msg[256];
    Span  span;
} ParseError;

typedef struct {
    Token      *tokens;
    int         ntokens;
    int         pos;
    const char *filename;
    const char *source;          /* raw source text for inline C extraction */
    ParseError  error;
    int         had_error;
    int         error_count;     /* total parse errors reported */
    int         max_errors;      /* stop after this many (default 10) */
    int         panic_mode;      /* in panic mode, suppress new errors until sync */
    int         no_arrow_lambda; /* when set, (expr) => is NOT a lambda */
    int         in_head;         /* in what an if, while or for has before its block */
    DiagContext *diag;     /* unified diagnostic engine (may be NULL) */
    int         depth;           /* nesting of the construct being parsed */
    /* `type X = ...` in this file: where each body starts. A use of X is
       parsed from there, so nothing after the parser sees aliases. */
    struct TypeAlias { const char *name; int body; int busy; } *aliases;
    int         n_aliases;
    const char *labels[32];      /* of the loops around this point */
    int         n_labels;
} Parser;

void  parser_init(Parser *p, TokenArray *ta, const char *filename);
Node *parser_parse(Parser *p);   /* returns Program node, or NULL on fatal error */

/* phase 2: exported parser accessors for plugin system */
Node  *parser_parse_expr(Parser *p, int min_prec);
Node  *parser_parse_block(Parser *p);
Token *parser_peek(Parser *p, int offset);
Token *parser_advance(Parser *p);
int    parser_check(Parser *p, TokenKind kind);
Token *parser_expect(Parser *p, TokenKind kind, const char *msg);

/* phase 2: plugin syntax handler function pointers (set by interp.c) */
extern Node *(*g_plugin_try_syntax_handler)(Parser *p, Token *tok);
extern Node *(*g_plugin_try_syntax_expr_handler)(Parser *p, Token *tok);
extern int (*g_plugin_is_keyword)(const char *word);

/* phase 3: parser override hook (set by interp.c) */
extern Node *(*g_plugin_try_parser_override)(Parser *p, const char *keyword);

/* eager-load: when a `load "path"` statement is parsed, pre-execute
   the plugin file on the current interpreter so any keywords / syntax
   handlers it registers are visible to the rest of the parse pass.
   Set by interp.c. Returns 0 on success, -1 on error. */
extern int (*g_parser_eager_load)(const char *path, const char *containing_file);

/* disambiguation: forced plugin id for <plugin-id> syntax (set by parser, read by interp.c) */
extern const char *g_plugin_forced_id;

/* parse individual constructs (exposed for override chaining) */
Node *parser_parse_if(Parser *p);
Node *parser_parse_for(Parser *p);
Node *parser_parse_while(Parser *p);
Node *parser_parse_match(Parser *p);
Node *parser_parse_fn_decl(Parser *p, int is_pub, int is_async, int is_pure);

/* True if a decorator name is a wrapping decorator (memoize, retry,
   trace, timed) -- the runtime replaces the fn's binding with a
   wrapper that runs around the original. */
int parser_decorator_is_wrapping(const char *name);

#endif /* PARSER_H */
