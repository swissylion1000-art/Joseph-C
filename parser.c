/*
 * Joseph C compiler ("Johnathan")
 * ===============================
 *
 * Joseph C is a small programming language named after Joseph Joestar.
 * This single-file compiler can do two things with a .jc source file:
 *
 *   run     Execute it directly with the built-in interpreter. Handy across
 *           Windows, Linux, and macOS when you just want fast feedback.
 *   build   Compile it to 32-bit x86 assembly (GNU as, Intel syntax) for a
 *           bare-metal multiboot2 kernel. No libc, no OS: output goes straight
 *           to VGA text memory.
 *
 * Both modes share the same lexer, parser, and semantic checks, so a program
 * that one side accepts is accepted by the other.
 *
 * Pipeline:
 *
 *   source --> lexer --> parser --> AST --+--> interpreter                 (run)
 *                                          |
 *                                          +--> code generator --> output.s (build)
 *
 * Build the compiler:
 *
 *   gcc -O2 -o jonathan parser.c     (use "cc" on macOS, MinGW gcc on Windows)
 *
 * Usage:
 *
 *   jonathan run program.jc                  run with the interpreter
 *   jonathan build program.jc                write bare-metal assembly to output.s
 *   jonathan build -o out.s program.jc       choose the output file
 *   jonathan program.jc                      same as build (for older scripts)
 *
 * Assembling and linking the bare-metal build:
 *
 *   as --32 output.s -o output.o
 *   ld -m elf_i386 -T linker.ld -o kernel.bin output.o
 *
 * and booting with GRUB (multiboot2), for example inside QEMU.
 *
 * The language
 * ------------
 * Every value is a signed 32-bit integer. Comparisons produce 0 or 1.
 *
 *   x = 5;                          assignment (creates the variable)
 *   your next line is(x * 2);       print a number, then a newline
 *   your next line is("hello");     print a string, then a newline
 *   predict (x > 3) { ... }         if
 *   otherwise predict (...) { ... } else if
 *   otherwise { ... }               else
 *   hamon (x < 10) { ... }          while loop
 *   stand add(a, b) { ... }         function definition
 *   reveal a + b;                   return a value from a function
 *   add(1, 2);                      function call (also usable in expressions)
 *   // comment                      comment to end of line
 *
 * The words predict, otherwise, hamon, stand and reveal are keywords. They are
 * defined as macros (KW_*) below, so renaming them is a one-line change.
 *
 * Grammar (informal):
 *
 *   program    := { statement }
 *   statement  := function | return | if | while | print | assignment | call
 *   function   := KW_FUNC NAME "(" [ NAME { "," NAME } ] ")" block
 *   return     := KW_RETURN [ expr ] ";"
 *   if         := KW_IF "(" expr ")" block [ KW_ELSE ( if | block ) ]
 *   while      := KW_WHILE "(" expr ")" block
 *   print      := "your" "next" "line" "is" "(" ( STRING | expr ) ")" ";"
 *   assignment := NAME "=" expr ";"
 *   call       := NAME "(" [ expr { "," expr } ] ")" ";"
 *   block      := "{" { statement } "}"
 *
 *   expr       := arith [ compare-op arith ]      compare-op: == != < > <= >=
 *   arith      := term { ("+" | "-") term }
 *   term       := factor { ("*" | "/" | "%") factor }
 *   factor     := NUMBER | NAME | NAME "(" args ")" | "(" expr ")" | "-" factor
 *
 * Scoping
 * -------
 * Assignments outside any function create globals. Inside a function, any name
 * that is a parameter or is assigned to becomes a local of that function
 * (shadowing a global if the name collides).
 *
 * Differences between run and build
 * ---------------------------------
 *   - run prints to stdout; build writes directly to VGA text cells.
 *   - Both evaluate call arguments right-to-left and wrap 32-bit ints.
 *   - run catches div-by-zero with runtime_panic(); bare-metal has no IDT yet,
 *     so dividing by zero there will fault/reset the CPU.
 *   - run caps recursion at MAX_CALL_DEPTH; bare-metal is bounded by the 16 KB
 *     stack in .bss.
 *
 * Wryyyyy
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <time.h>

#ifdef _WIN32
#define NULL_DEVICE "NUL"
#else
#define NULL_DEVICE "/dev/null"
#endif

/* ====================================================================
 * Keywords and limits
 * ==================================================================== */

// Swap these if we ever want to change the Stand/Hamon vocabulary.
// ("your next line is" is parsed specially in parse_statement.)
#define KW_FUNC   "stand"
#define KW_RETURN "reveal"
#define KW_IF     "predict"
#define KW_ELSE   "otherwise"
#define KW_WHILE  "hamon"

// Interpreter recursion guard. Windows only gives ~1 MB of C stack by default,
// so capping depth keeps runaway recursion from turning into a raw segfault.
#define MAX_CALL_DEPTH 1000

/* ====================================================================
 * Error reporting
 * ==================================================================== */

// Every panic prefix is rolled at random so broken builds stay on-brand.
static const char *PANIC_LINES[] = {
    "OHHHHH NOOO",
    "OHHH SHIT",
    "son ova bitch!",
    "OHH MYY GODDDD"
};

// Nonzero after parsing or checking means we refuse to run or emit assembly.
static int error_count = 0;

// Shared formatter for compile-time and runtime panics.
// FIXME: track line/column numbers in Lexer so errors actually show where it broke.
static void vpanic(const char *fmt, va_list ap) {
    int n = (int)(sizeof(PANIC_LINES) / sizeof(PANIC_LINES[0]));
    fprintf(stderr, "%s ", PANIC_LINES[rand() % n]);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
}

// Compile-time error: bumps error_count and keeps parsing so we can report
// more than one mistake per run.
static void joseph_panic(const char *fmt, ...) {
    va_list ap;
    error_count++;
    va_start(ap, fmt);
    vpanic(fmt, ap);
    va_end(ap);
}

// Fatal interpreter error: flush stdout first so any prints before the crash
// are still visible.
static void runtime_panic(const char *fmt, ...) {
    va_list ap;
    fflush(stdout);
    va_start(ap, fmt);
    vpanic(fmt, ap);
    va_end(ap);
    exit(1);
}

// Standard refusal message for both build and run modes.
static int refuse(const char *verb) {
    fprintf(stderr, "Johnathan found %d error(s) and refuses to %s this.\n", error_count, verb);
    return 1;
}

/* ====================================================================
 * Lexer: turns source text into a stream of tokens
 * ==================================================================== */

typedef enum {
    TOK_NUM,     // 123
    TOK_IDENT,   // names and keywords: x, stand, predict
    TOK_STRING,  // "text" (quotes stripped)
    TOK_SYMBOL,  // punctuation and operators: ( ) { } ; , = + == <=
    TOK_END      // EOF sentinel
} TokenType;

typedef struct {
    TokenType type;
    char text[64];  // fixed buffer for now; longer tokens clamp at 63 chars
} Token;

// Single-token lookahead cursor over the source string.
typedef struct {
    const char *cursor;
    Token current;
} Lexer;

void init_lexer(Lexer *l, const char *src) {
    l->cursor = src;
}

// Advances to the next token, skipping whitespace and // line comments.
Token next_token(Lexer *l) {
    const char *p = l->cursor;
    Token t = { TOK_END, "" };
    int n = 0;

    // Loop so comments followed by whitespace (or stacked comments) all drain.
    for (;;) {
        while (isspace((unsigned char)*p)) p++;
        if (p[0] == '/' && p[1] == '/') {
            while (*p && *p != '\n') p++;
        } else {
            break;
        }
    }

    if (*p == '\0') {
        l->cursor = p;
        l->current = t;
        return t;
    }

    if (isdigit((unsigned char)*p)) {
        t.type = TOK_NUM;
        while (isdigit((unsigned char)*p) && n < 63) t.text[n++] = *p++;
    } else if (isalpha((unsigned char)*p) || *p == '_') {
        t.type = TOK_IDENT;
        while ((isalnum((unsigned char)*p) || *p == '_') && n < 63) t.text[n++] = *p++;
    } else if (*p == '"') {
        // FIXME: no escape sequences yet (\n, \", \\) and truncates silently at 63 chars.
        t.type = TOK_STRING;
        p++;
        while (*p && *p != '"' && n < 63) t.text[n++] = *p++;
        if (*p == '"') p++;
    } else {
        // Two-char comparison/equality ops take priority over single-char symbols.
        t.type = TOK_SYMBOL;
        t.text[n++] = *p++;
        if ((t.text[0] == '=' || t.text[0] == '<' || t.text[0] == '>' || t.text[0] == '!') && *p == '=')
            t.text[n++] = *p++;
    }

    t.text[n] = '\0';
    l->cursor = p;
    l->current = t;
    return t;
}

/* ====================================================================
 * AST: the tree the parser builds and both backends walk
 * ==================================================================== */

typedef enum {
    NODE_PRINT,
    NODE_ASSIGN,
    NODE_NUM,
    NODE_STRING,
    NODE_VAR,
    NODE_BINOP,
    NODE_IF,
    NODE_WHILE,
    NODE_FUNC,
    NODE_RETURN,
    NODE_CALL,
    NODE_PROGRAM
} NodeType;

/*
 * Tagged-ish AST node with fields reused by node kind:
 *
 *   NUM:    int_val = literal value
 *   STRING: name = text; int_val = string table index (assigned during collect_strings)
 *   VAR:    name = variable identifier
 *   BINOP:  name = operator ("+", "<=", ...), left/right = operands
 *   ASSIGN: name = target variable, left = rhs expression
 *   PRINT:  left = STRING node or expression
 *   IF:     left = cond, right = then-block, extra = else-block or nested IF
 *   WHILE:  left = cond, right = body
 *   FUNC:   name, int_val = param count, extra = param VAR list, right = body
 *   CALL:   name, int_val = arg count, left = arg list
 *   RETURN: left = return expr (or NULL)
 *
 * "next" chains sibling statements, parameters, or call arguments.
 */
typedef struct ASTNode {
    NodeType type;
    char name[64];
    int int_val;
    struct ASTNode *left;
    struct ASTNode *right;
    struct ASTNode *extra;
    struct ASTNode *next;
} ASTNode;

ASTNode *create_node(NodeType type, const char *name, int val) {
    ASTNode *node = (ASTNode *)calloc(1, sizeof(ASTNode));
    node->type = type;
    if (name) strcpy(node->name, name);
    node->int_val = val;
    return node;
}

/* ====================================================================
 * Parser: recursive descent
 * ==================================================================== */

// Tracks whether we are inside a function body so nested defs and top-level
// reveals get flagged.
static int func_depth = 0;

static int is_sym(Lexer *l, const char *s) {
    return l->current.type == TOK_SYMBOL && strcmp(l->current.text, s) == 0;
}

static int is_kw(Lexer *l, const char *s) {
    return l->current.type == TOK_IDENT && strcmp(l->current.text, s) == 0;
}

static void list_append(ASTNode **head, ASTNode **tail, ASTNode *n) {
    if (!n) return;
    if (!*head) {
        *head = n;
        *tail = n;
    } else {
        (*tail)->next = n;
        *tail = n;
    }
}

ASTNode *parse_expr(Lexer *l);
ASTNode *parse_statement(Lexer *l);
ASTNode *parse_block(Lexer *l);

// Parses "( expr, expr, ... )" after the caller has already eaten the name.
static ASTNode *parse_call(Lexer *l, const char *name) {
    next_token(l);
    ASTNode *call = create_node(NODE_CALL, name, 0);
    ASTNode *head = NULL;
    ASTNode *tail = NULL;

    if (!is_sym(l, ")")) {
        for (;;) {
            ASTNode *arg = parse_expr(l);
            if (arg) {
                list_append(&head, &tail, arg);
                call->int_val++;
            }
            if (is_sym(l, ",")) next_token(l);
            else break;
        }
    }

    if (is_sym(l, ")")) next_token(l);
    else joseph_panic("expected ')' after arguments to '%s'", name);

    call->left = head;
    return call;
}

// factor := NUMBER | NAME | NAME "(" args ")" | "(" expr ")" | "-" factor
ASTNode *parse_factor(Lexer *l) {
    ASTNode *n = NULL;

    if (is_sym(l, "-")) {
        // Rewrite unary minus as (0 - x) so both codegen and eval stay simple.
        next_token(l);
        n = create_node(NODE_BINOP, "-", 0);
        n->left = create_node(NODE_NUM, "", 0);
        n->right = parse_factor(l);
    } else if (is_sym(l, "(")) {
        next_token(l);
        n = parse_expr(l);
        if (is_sym(l, ")")) next_token(l);
        else joseph_panic("expected ')'");
    } else if (l->current.type == TOK_NUM) {
        n = create_node(NODE_NUM, "", atoi(l->current.text));
        next_token(l);
    } else if (l->current.type == TOK_IDENT) {
        char name[64];
        strcpy(name, l->current.text);
        next_token(l);
        if (is_sym(l, "(")) n = parse_call(l, name);
        else n = create_node(NODE_VAR, name, 0);
    } else {
        joseph_panic("unexpected '%s' in expression", l->current.text);
    }
    return n;
}

// term := factor { ("*" | "/" | "%") factor }
ASTNode *parse_term(Lexer *l) {
    ASTNode *left = parse_factor(l);
    while (is_sym(l, "*") || is_sym(l, "/") || is_sym(l, "%")) {
        ASTNode *op = create_node(NODE_BINOP, l->current.text, 0);
        next_token(l);
        op->left = left;
        op->right = parse_factor(l);
        left = op;
    }
    return left;
}

// arith := term { ("+" | "-") term }
ASTNode *parse_arith(Lexer *l) {
    ASTNode *left = parse_term(l);
    while (is_sym(l, "+") || is_sym(l, "-")) {
        ASTNode *op = create_node(NODE_BINOP, l->current.text, 0);
        next_token(l);
        op->left = left;
        op->right = parse_term(l);
        left = op;
    }
    return left;
}

// expr := arith { compare-op arith }
ASTNode *parse_expr(Lexer *l) {
    ASTNode *left = parse_arith(l);
    while (is_sym(l, "==") || is_sym(l, "!=") || is_sym(l, "<") ||
           is_sym(l, ">") || is_sym(l, "<=") || is_sym(l, ">=")) {
        ASTNode *op = create_node(NODE_BINOP, l->current.text, 0);
        next_token(l);
        op->left = left;
        op->right = parse_arith(l);
        left = op;
    }
    return left;
}

static ASTNode *parse_paren_expr(Lexer *l) {
    ASTNode *e = NULL;
    if (is_sym(l, "(")) {
        next_token(l);
        e = parse_expr(l);
        if (is_sym(l, ")")) next_token(l);
        else joseph_panic("expected ')' after condition");
    } else {
        joseph_panic("expected '(' before condition");
    }
    return e;
}

ASTNode *parse_block(Lexer *l) {
    if (!is_sym(l, "{")) {
        joseph_panic("expected '{'");
        return NULL;
    }
    next_token(l);

    ASTNode *head = NULL;
    ASTNode *tail = NULL;
    while (l->current.type != TOK_END && !is_sym(l, "}")) {
        list_append(&head, &tail, parse_statement(l));
    }

    if (is_sym(l, "}")) next_token(l);
    else joseph_panic("expected '}'");
    return head;
}

static ASTNode *parse_function(Lexer *l) {
    next_token(l);

    if (func_depth > 0) joseph_panic("functions can't be nested");

    if (l->current.type != TOK_IDENT) {
        joseph_panic("expected a function name");
        return NULL;
    }

    ASTNode *f = create_node(NODE_FUNC, l->current.text, 0);
    next_token(l);

    ASTNode *phead = NULL;
    ASTNode *ptail = NULL;

    if (is_sym(l, "(")) {
        next_token(l);
        while (l->current.type == TOK_IDENT) {
            list_append(&phead, &ptail, create_node(NODE_VAR, l->current.text, 0));
            f->int_val++;
            next_token(l);
            if (is_sym(l, ",")) next_token(l);
            else break;
        }
        if (is_sym(l, ")")) next_token(l);
        else joseph_panic("expected ')' after parameters of '%s'", f->name);
    } else {
        joseph_panic("expected '(' after function name '%s'", f->name);
    }

    f->extra = phead;
    func_depth++;
    f->right = parse_block(l);
    func_depth--;
    return f;
}

ASTNode *parse_statement(Lexer *l) {
    if (l->current.type == TOK_END) return NULL;

    if (is_kw(l, KW_FUNC)) {
        return parse_function(l);
    }

    if (is_kw(l, KW_RETURN)) {
        next_token(l);
        ASTNode *n = create_node(NODE_RETURN, "", 0);
        if (func_depth == 0) joseph_panic("return outside of a function");
        if (!is_sym(l, ";")) n->left = parse_expr(l);
        if (is_sym(l, ";")) next_token(l);
        return n;
    }

    if (is_kw(l, KW_IF)) {
        next_token(l);
        ASTNode *n = create_node(NODE_IF, "", 0);
        n->left = parse_paren_expr(l);
        n->right = parse_block(l);
        if (is_kw(l, KW_ELSE)) {
            next_token(l);
            // Nesting an IF into extra represents "otherwise predict (...)".
            if (is_kw(l, KW_IF)) n->extra = parse_statement(l);
            else n->extra = parse_block(l);
        }
        return n;
    }

    if (is_kw(l, KW_WHILE)) {
        next_token(l);
        ASTNode *n = create_node(NODE_WHILE, "", 0);
        n->left = parse_paren_expr(l);
        n->right = parse_block(l);
        return n;
    }

    if (is_kw(l, "your")) {
        // FIXME: barely enforces the "your next line is" phrasing right now.
        next_token(l);
        if (strcmp(l->current.text, "next") == 0) next_token(l);
        if (strcmp(l->current.text, "line") == 0) next_token(l);
        if (strcmp(l->current.text, "is") == 0) next_token(l);

        ASTNode *print_node = create_node(NODE_PRINT, "", 0);

        if (is_sym(l, "(")) {
            next_token(l);
            if (l->current.type == TOK_STRING) {
                print_node->left = create_node(NODE_STRING, l->current.text, 0);
                next_token(l);
            } else {
                print_node->left = parse_expr(l);
            }
            if (is_sym(l, ")")) next_token(l);
        }
        if (is_sym(l, ";")) next_token(l);
        return print_node;
    }

    if (l->current.type == TOK_IDENT) {
        char name[64];
        strcpy(name, l->current.text);
        next_token(l);

        if (is_sym(l, "=")) {
            next_token(l);
            ASTNode *assign_node = create_node(NODE_ASSIGN, name, 0);
            assign_node->left = parse_expr(l);
            if (is_sym(l, ";")) next_token(l);
            return assign_node;
        }

        if (is_sym(l, "(")) {
            ASTNode *call = parse_call(l, name);
            if (is_sym(l, ";")) next_token(l);
            return call;
        }
        return NULL;
    }

    // Eat unexpected tokens so error recovery always makes forward progress.
    next_token(l);
    return NULL;
}

ASTNode *parse_program(const char *src) {
    Lexer l;
    init_lexer(&l, src);
    next_token(&l);

    ASTNode *head = NULL;
    ASTNode *tail = NULL;

    while (l.current.type != TOK_END) {
        list_append(&head, &tail, parse_statement(&l));
    }
    return head;
}

/* ====================================================================
 * Symbol tables (shared by codegen and interpreter layout)
 * ==================================================================== */

static char var_names[256][64];
static int var_count = 0;

static char str_table[256][64];
static int str_count = 0;

static int label_count = 0;

static char func_names[64][64];
static int func_params[64];
static int func_count = 0;

// Scratch layout state used both when emitting a function frame and when
// building FuncInfo for the interpreter.
static int in_func = 0;
static const char *cur_func = "";
static char local_names[64][64];
static int local_count = 0;
static int local_params = 0;

static int find_var(const char *name) {
    for (int i = 0; i < var_count; i++)
        if (strcmp(var_names[i], name) == 0) return i;
    return -1;
}

static int find_local(const char *name) {
    for (int i = 0; i < local_count; i++)
        if (strcmp(local_names[i], name) == 0) return i;
    return -1;
}

static int find_func(const char *name) {
    for (int i = 0; i < func_count; i++)
        if (strcmp(func_names[i], name) == 0) return i;
    return -1;
}

static void add_global(const char *name) {
    if (find_var(name) < 0 && var_count < 256)
        strcpy(var_names[var_count++], name);
}

static int add_local(const char *name) {
    int i = find_local(name);
    if (i >= 0) return i;
    if (local_count >= 64) {
        joseph_panic("too many local variables in '%s'", cur_func);
        return 0;
    }
    strcpy(local_names[local_count], name);
    return local_count++;
}

static void collect_strings(ASTNode *n) {
    for (; n; n = n->next) {
        if (n->type == NODE_STRING && str_count < 256) {
            strcpy(str_table[str_count], n->name);
            n->int_val = str_count++;
        }
        collect_strings(n->left);
        collect_strings(n->right);
        collect_strings(n->extra);
    }
}

static void collect_globals(ASTNode *n) {
    for (; n; n = n->next) {
        if (n->type == NODE_FUNC) continue;
        if (n->type == NODE_ASSIGN) add_global(n->name);
        collect_globals(n->left);
        collect_globals(n->right);
        collect_globals(n->extra);
    }
}

static void collect_locals(ASTNode *n) {
    for (; n; n = n->next) {
        if (n->type == NODE_FUNC) continue;
        if (n->type == NODE_ASSIGN) add_local(n->name);
        collect_locals(n->left);
        collect_locals(n->right);
        collect_locals(n->extra);
    }
}

static void collect_funcs(ASTNode *root) {
    for (ASTNode *n = root; n; n = n->next) {
        if (n->type != NODE_FUNC) continue;
        if (find_func(n->name) >= 0) {
            joseph_panic("function '%s' is defined twice", n->name);
            continue;
        }
        if (func_count < 64) {
            strcpy(func_names[func_count], n->name);
            func_params[func_count++] = n->int_val;
        }
    }
}

// Locals/params win over globals inside a function; returns 0 if unknown.
static int var_operand(const char *name, char *buf, size_t size) {
    if (in_func) {
        int i = find_local(name);
        if (i >= 0) {
            if (i < local_params) snprintf(buf, size, "[ebp + %d]", 8 + 4 * i);
            else snprintf(buf, size, "[ebp - %d]", 4 * (i - local_params + 1));
            return 1;
        }
    }
    if (find_var(name) >= 0) {
        snprintf(buf, size, "[var_%s]", name);
        return 1;
    }
    return 0;
}

/* ====================================================================
 * Code generation (build): AST to bare-metal x86 assembly
 * ==================================================================== */

// Stack-machine expression lowering: every expression leaves its result in eax.
static void gen_expr(FILE *out, ASTNode *n) {
    if (!n) {
        fprintf(out, "    xor eax, eax\n");
        return;
    }
    switch (n->type) {
    case NODE_NUM:
        fprintf(out, "    mov eax, %d\n", n->int_val);
        break;
    case NODE_VAR: {
        char operand[64];
        if (!var_operand(n->name, operand, sizeof(operand))) {
            joseph_panic("undefined variable '%s'", n->name);
            fprintf(out, "    xor eax, eax\n");
        } else {
            fprintf(out, "    mov eax, %s\n", operand);
        }
        break;
    }
    case NODE_CALL: {
        ASTNode *args[16];
        int na = 0;
        int fi = find_func(n->name);
        for (ASTNode *a = n->left; a && na < 16; a = a->next) args[na++] = a;

        if (fi < 0) {
            joseph_panic("undefined function '%s'", n->name);
            fprintf(out, "    xor eax, eax\n");
            break;
        }
        if (na != func_params[fi]) {
            joseph_panic("function '%s' takes %d argument(s) but got %d", n->name, func_params[fi], na);
            fprintf(out, "    xor eax, eax\n");
            break;
        }

        // 32-bit cdecl: right-to-left push, caller pops after return.
        for (int i = na - 1; i >= 0; i--) {
            gen_expr(out, args[i]);
            fprintf(out, "    push eax\n");
        }
        fprintf(out, "    call fn_%s\n", n->name);
        if (na > 0) fprintf(out, "    add esp, %d\n", 4 * na);
        break;
    }
    case NODE_BINOP: {
        const char *op = n->name;
        gen_expr(out, n->left);
        fprintf(out, "    push eax\n");
        gen_expr(out, n->right);
        fprintf(out, "    mov ecx, eax\n");
        fprintf(out, "    pop eax\n");

        if (strcmp(op, "+") == 0) fprintf(out, "    add eax, ecx\n");
        else if (strcmp(op, "-") == 0) fprintf(out, "    sub eax, ecx\n");
        else if (strcmp(op, "*") == 0) fprintf(out, "    imul eax, ecx\n");
        // cdq sign-extends eax into edx:eax before idiv.
        else if (strcmp(op, "/") == 0) fprintf(out, "    cdq\n    idiv ecx\n");
        else if (strcmp(op, "%") == 0) fprintf(out, "    cdq\n    idiv ecx\n    mov eax, edx\n");
        else {
            const char *set = NULL;
            if (strcmp(op, "==") == 0) set = "sete";
            else if (strcmp(op, "!=") == 0) set = "setne";
            else if (strcmp(op, "<") == 0) set = "setl";
            else if (strcmp(op, ">") == 0) set = "setg";
            else if (strcmp(op, "<=") == 0) set = "setle";
            else if (strcmp(op, ">=") == 0) set = "setge";
            if (set) {
                fprintf(out, "    cmp eax, ecx\n");
                fprintf(out, "    %s al\n", set);
                fprintf(out, "    movzx eax, al\n");
            }
        }
        break;
    }
    default:
        fprintf(out, "    xor eax, eax\n");
    }
}

static void gen_stmts(FILE *out, ASTNode *n) {
    for (; n; n = n->next) {
        if (n->type == NODE_FUNC) {
            continue;
        } else if (n->type == NODE_ASSIGN) {
            char operand[64];
            gen_expr(out, n->left);
            // FIXME: silent no-op if var_operand fails here.
            if (var_operand(n->name, operand, sizeof(operand)))
                fprintf(out, "    mov %s, eax\n", operand);
        } else if (n->type == NODE_CALL) {
            gen_expr(out, n);
        } else if (n->type == NODE_RETURN) {
            gen_expr(out, n->left);
            if (in_func) fprintf(out, "    jmp .Lret_%s\n", cur_func);
        } else if (n->type == NODE_PRINT) {
            if (n->left && n->left->type == NODE_STRING) {
                fprintf(out, "    mov esi, offset str_%d\n", n->left->int_val);
                fprintf(out, "    call print_str\n");
            } else {
                gen_expr(out, n->left);
                fprintf(out, "    call print_int\n");
            }
            fprintf(out, "    call print_newline\n");
        } else if (n->type == NODE_IF) {
            int id = label_count++;
            gen_expr(out, n->left);
            fprintf(out, "    test eax, eax\n");
            if (n->extra) {
                fprintf(out, "    jz .Lelse_%d\n", id);
                gen_stmts(out, n->right);
                fprintf(out, "    jmp .Lend_%d\n", id);
                fprintf(out, ".Lelse_%d:\n", id);
                gen_stmts(out, n->extra);
                fprintf(out, ".Lend_%d:\n", id);
            } else {
                fprintf(out, "    jz .Lend_%d\n", id);
                gen_stmts(out, n->right);
                fprintf(out, ".Lend_%d:\n", id);
            }
        } else if (n->type == NODE_WHILE) {
            int id = label_count++;
            fprintf(out, ".Lwhile_%d:\n", id);
            gen_expr(out, n->left);
            fprintf(out, "    test eax, eax\n");
            fprintf(out, "    jz .Lwend_%d\n", id);
            gen_stmts(out, n->right);
            fprintf(out, "    jmp .Lwhile_%d\n", id);
            fprintf(out, ".Lwend_%d:\n", id);
        }
    }
}

/*
 * Frame layout:
 *
 *   [ebp + 8 + 4*i]  param i
 *   [ebp + 4]        return addr
 *   [ebp]            saved ebp
 *   [ebp - 4*(k+1)]  local k (zeroed on entry)
 */
static void gen_func(FILE *out, ASTNode *f) {
    in_func = 1;
    cur_func = f->name;
    local_count = 0;
    local_params = 0;

    for (ASTNode *p = f->extra; p; p = p->next) {
        if (find_local(p->name) >= 0) {
            joseph_panic("duplicate parameter '%s' in '%s'", p->name, f->name);
        } else {
            add_local(p->name);
            local_params++;
        }
    }
    collect_locals(f->right);

    int nlocals = local_count - local_params;

    fprintf(out, "fn_%s:\n", f->name);
    fprintf(out, "    push ebp\n");
    fprintf(out, "    mov ebp, esp\n");
    if (nlocals > 0) {
        fprintf(out, "    sub esp, %d\n", 4 * nlocals);
        for (int k = 0; k < nlocals; k++)
            fprintf(out, "    mov dword ptr [ebp - %d], 0\n", 4 * (k + 1));
    }

    gen_stmts(out, f->right);

    fprintf(out, "    xor eax, eax\n");          // implicit 0 return if no reveal hits
    fprintf(out, ".Lret_%s:\n", f->name);
    fprintf(out, "    mov esp, ebp\n");
    fprintf(out, "    pop ebp\n");
    fprintf(out, "    ret\n\n");

    in_func = 0;
    cur_func = "";
}

// Bare-metal VGA helpers pasted into every generated .s file.
// FIXME: no VGA scrolling yet; cursor wraps to cell 0 after 2000 cells.
static const char *RUNTIME =
"# putc: write AL at cursor and advance.\n"
"putc:\n"
"    push edx\n"
"    mov edx, [cursor]\n"
"    cmp edx, 2000\n"
"    jb putc_ok\n"
"    xor edx, edx\n"
"putc_ok:\n"
"    mov ah, 0x0F\n"
"    mov [0xB8000 + edx*2], ax\n"
"    inc edx\n"
"    mov [cursor], edx\n"
"    pop edx\n"
"    ret\n\n"
"# print_str: print NUL-terminated string at ESI.\n"
"print_str:\n"
"    lodsb\n"
"    test al, al\n"
"    jz print_str_done\n"
"    call putc\n"
"    jmp print_str\n"
"print_str_done:\n"
"    ret\n\n"
"# print_newline: jump to column 0 of the next 80-cell row.\n"
"print_newline:\n"
"    push eax\n"
"    push ecx\n"
"    push edx\n"
"    mov eax, [cursor]\n"
"    xor edx, edx\n"
"    mov ecx, 80\n"
"    div ecx\n"
"    inc eax\n"
"    imul eax, eax, 80\n"
"    mov [cursor], eax\n"
"    pop edx\n"
"    pop ecx\n"
"    pop eax\n"
"    ret\n\n"
"# print_int: print signed EAX in decimal.\n"
"print_int:\n"
"    push ebx\n"
"    push ecx\n"
"    push edx\n"
"    mov ebx, 10\n"
"    xor ecx, ecx\n"
"    test eax, eax\n"
"    jns print_int_loop\n"
"    push eax\n"
"    mov al, 0x2D\n"
"    call putc\n"
"    pop eax\n"
"    neg eax\n"
"print_int_loop:\n"
"    xor edx, edx\n"
"    div ebx\n"
"    add dl, 0x30\n"
"    push edx\n"
"    inc ecx\n"
"    test eax, eax\n"
"    jnz print_int_loop\n"
"print_int_out:\n"
"    pop eax\n"
"    call putc\n"
"    loop print_int_out\n"
"    pop edx\n"
"    pop ecx\n"
"    pop ebx\n"
"    ret\n";

// Emits multiboot2 header, data/bss, _start, functions, and VGA runtime.
// run_program() calls this into NULL_DEVICE first so both modes share checks.
static void emit_program(FILE *out, ASTNode *root) {
    collect_strings(root);
    collect_globals(root);
    collect_funcs(root);

    fprintf(out, ".intel_syntax noprefix\n");
    fprintf(out, ".code32\n");
    fprintf(out, ".global _start\n\n");

    fprintf(out, ".section .multiboot\n");
    fprintf(out, ".align 8\n");
    fprintf(out, "mb_header_start:\n");
    fprintf(out, "    .long 0xE85250D6\n");
    fprintf(out, "    .long 0\n");
    fprintf(out, "    .long mb_header_end - mb_header_start\n");
    fprintf(out, "    .long -(0xE85250D6 + 0 + (mb_header_end - mb_header_start))\n");
    fprintf(out, "    .word 0\n");
    fprintf(out, "    .word 0\n");
    fprintf(out, "    .long 8\n");
    fprintf(out, "mb_header_end:\n\n");

    fprintf(out, ".section .data\n");
    fprintf(out, "cursor: .long 0\n");
    for (int i = 0; i < str_count; i++)
        fprintf(out, "str_%d: .asciz \"%s\"\n", i, str_table[i]);
    for (int i = 0; i < var_count; i++)
        fprintf(out, "var_%s: .long 0\n", var_names[i]);

    fprintf(out, "\n.section .bss\n");
    fprintf(out, ".align 16\n");
    fprintf(out, "stack_bottom: .skip 16384\n");
    fprintf(out, "stack_top:\n\n");

    fprintf(out, ".section .text\n");
    fprintf(out, "_start:\n");
    fprintf(out, "    cli\n");
    fprintf(out, "    mov esp, offset stack_top\n");
    fprintf(out, "    cld\n");
    fprintf(out, "    mov edi, 0xB8000\n");
    fprintf(out, "    mov ecx, 2000\n");
    fprintf(out, "    mov ax, 0x0F20\n");
    fprintf(out, "    rep stosw\n\n");

    gen_stmts(out, root);

    fprintf(out, "halt_loop:\n");
    fprintf(out, "    cli\n");
    fprintf(out, "    hlt\n");
    fprintf(out, "    jmp halt_loop\n\n");

    for (ASTNode *n = root; n; n = n->next)
        if (n->type == NODE_FUNC) gen_func(out, n);

    fputs(RUNTIME, out);
}

void generate_assembly(ASTNode *root, const char *output_filename) {
    FILE *out = fopen(output_filename, "w");
    if (!out) {
        joseph_panic("could not open output file %s", output_filename);
        return;
    }
    emit_program(out, root);
    fclose(out);
}

/* ====================================================================
 * Interpreter (run): walks the AST directly
 * ==================================================================== */

// Slot layout per function (params first, then locals).
typedef struct {
    ASTNode *node;
    int nparams;
    int nlocals;
    char names[64][64];
} FuncInfo;

static FuncInfo func_info[64];
static int32_t *global_values = NULL;

// Active call frame pointers; NULL when running top-level statements.
static FuncInfo *cur_fn = NULL;
static int32_t *cur_slots = NULL;
static int call_depth = 0;

// Side-channel return value used when exec_stmts unwinds with EXEC_RETURN.
static int32_t return_value = 0;

typedef enum { EXEC_OK, EXEC_RETURN } ExecStatus;

static int32_t eval(ASTNode *n);
static ExecStatus exec_stmts(ASTNode *n);
static int32_t call_function(int fi, const int32_t *args);

static void build_func_info(ASTNode *root) {
    for (ASTNode *n = root; n; n = n->next) {
        if (n->type != NODE_FUNC) continue;
        int fi = find_func(n->name);
        if (fi < 0) continue;

        in_func = 1;
        cur_func = n->name;
        local_count = 0;
        local_params = 0;
        for (ASTNode *p = n->extra; p; p = p->next) {
            add_local(p->name);
            local_params++;
        }
        collect_locals(n->right);

        FuncInfo *info = &func_info[fi];
        info->node = n;
        info->nparams = local_params;
        info->nlocals = local_count;
        for (int i = 0; i < local_count; i++)
            strcpy(info->names[i], local_names[i]);

        in_func = 0;
        cur_func = "";
    }
}

static int32_t *lookup(const char *name) {
    if (cur_fn) {
        for (int i = 0; i < cur_fn->nlocals; i++)
            if (strcmp(cur_fn->names[i], name) == 0) return &cur_slots[i];
    }
    int g = find_var(name);
    return g >= 0 ? &global_values[g] : NULL;
}

static int32_t eval(ASTNode *n) {
    if (!n) return 0;

    switch (n->type) {
    case NODE_NUM:
        return n->int_val;

    case NODE_VAR: {
        int32_t *slot = lookup(n->name);
        return slot ? *slot : 0;
    }

    case NODE_CALL: {
        int fi = find_func(n->name);
        ASTNode *arg_nodes[16];
        int32_t args[16];
        int na = 0;
        if (fi < 0) return 0;
        for (ASTNode *a = n->left; a && na < 16; a = a->next) arg_nodes[na++] = a;
        // Evaluate right-to-left to match cdecl/codegen argument order.
        for (int i = na - 1; i >= 0; i--) args[i] = eval(arg_nodes[i]);
        return call_function(fi, args);
    }

    case NODE_BINOP: {
        int32_t a = eval(n->left);
        int32_t b = eval(n->right);
        const char *op = n->name;

        // Unsigned arithmetic avoids signed-overflow UB and matches x86 wrap.
        uint32_t ua = (uint32_t)a;
        uint32_t ub = (uint32_t)b;

        if (strcmp(op, "+") == 0) return (int32_t)(ua + ub);
        if (strcmp(op, "-") == 0) return (int32_t)(ua - ub);
        if (strcmp(op, "*") == 0) return (int32_t)(ua * ub);
        if (strcmp(op, "/") == 0) {
            if (b == 0) runtime_panic("division by zero");
            if (b == -1) return (int32_t)(0u - ua);  // dodge INT_MIN / -1 UB
            return a / b;
        }
        if (strcmp(op, "%") == 0) {
            if (b == 0) runtime_panic("division by zero");
            if (b == -1) return 0;
            return a % b;
        }
        if (strcmp(op, "==") == 0) return a == b;
        if (strcmp(op, "!=") == 0) return a != b;
        if (strcmp(op, "<") == 0)  return a < b;
        if (strcmp(op, ">") == 0)  return a > b;
        if (strcmp(op, "<=") == 0) return a <= b;
        if (strcmp(op, ">=") == 0) return a >= b;
        return a;
    }

    default:
        return 0;
    }
}

static ExecStatus exec_stmts(ASTNode *n) {
    for (; n; n = n->next) {
        switch (n->type) {
        case NODE_ASSIGN: {
            int32_t value = eval(n->left);
            int32_t *slot = lookup(n->name);
            if (slot) *slot = value;
            break;
        }
        case NODE_CALL:
            eval(n);
            break;
        case NODE_RETURN:
            return_value = n->left ? eval(n->left) : 0;
            return EXEC_RETURN;
        case NODE_PRINT:
            if (n->left && n->left->type == NODE_STRING) printf("%s\n", n->left->name);
            else printf("%d\n", (int)eval(n->left));
            break;
        case NODE_IF: {
            ExecStatus status = EXEC_OK;
            if (eval(n->left)) status = exec_stmts(n->right);
            else if (n->extra) status = exec_stmts(n->extra);
            if (status == EXEC_RETURN) return EXEC_RETURN;
            break;
        }
        case NODE_WHILE:
            while (eval(n->left)) {
                if (exec_stmts(n->right) == EXEC_RETURN) return EXEC_RETURN;
            }
            break;
        default:
            break;
        }
    }
    return EXEC_OK;
}

static int32_t call_function(int fi, const int32_t *args) {
    FuncInfo *fn = &func_info[fi];

    if (call_depth >= MAX_CALL_DEPTH)
        runtime_panic("stack overflow: '%s' is more than %d calls deep", fn->node->name, MAX_CALL_DEPTH);

    // Heap-allocate slots so deep recursion does not eat the host stack.
    int32_t *slots = (int32_t *)calloc(fn->nlocals > 0 ? fn->nlocals : 1, sizeof(int32_t));
    if (!slots) runtime_panic("out of memory");
    for (int i = 0; i < fn->nparams; i++) slots[i] = args[i];

    FuncInfo *saved_fn = cur_fn;
    int32_t *saved_slots = cur_slots;
    cur_fn = fn;
    cur_slots = slots;
    call_depth++;

    return_value = 0;
    ExecStatus status = exec_stmts(fn->node->right);
    int32_t result = (status == EXEC_RETURN) ? return_value : 0;

    call_depth--;
    cur_fn = saved_fn;
    cur_slots = saved_slots;
    free(slots);
    return result;
}

static int run_program(ASTNode *root) {
    // Dry-run codegen into NULL_DEVICE to catch bad names/arities before running.
    FILE *sink = fopen(NULL_DEVICE, "w");
    if (!sink) {
        joseph_panic("could not open %s", NULL_DEVICE);
        return 1;
    }
    emit_program(sink, root);
    fclose(sink);
    if (error_count > 0) return refuse("run");

    build_func_info(root);
    global_values = (int32_t *)calloc(var_count > 0 ? var_count : 1, sizeof(int32_t));
    if (!global_values) runtime_panic("out of memory");

    exec_stmts(root);

    free(global_values);
    return 0;
}

/* ====================================================================
 * Driver
 * ==================================================================== */

static void usage(const char *prog) {
    printf("Joseph C compiler (Johnathan)\n\n");
    printf("Usage:\n");
    printf("  %s run <file.jc>                  run a program with the interpreter\n", prog);
    printf("  %s build [-o out.s] <file.jc>     compile to bare-metal x86 assembly\n", prog);
    printf("  %s <file.jc>                      same as build\n", prog);
    printf("  %s --help                         show this message\n\n", prog);
    printf("Options for build:\n");
    printf("  -o <file>             output file (default: output.s)\n");
    printf("  --target baremetal    the only target for now\n");
    printf("  -v                    list the top-level statements that were parsed\n");
}

// Binary read keeps CRLF handling in the lexer, strips UTF-8 BOM, and rejects UTF-16.
static char *read_source(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        joseph_panic("could not open file %s", path);
        return NULL;
    }

    fseek(f, 0, SEEK_END);
    long length = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (length < 0) {
        fclose(f);
        joseph_panic("could not read file %s", path);
        return NULL;
    }

    char *buf = (char *)malloc((size_t)length + 1);
    if (!buf) {
        fclose(f);
        joseph_panic("out of memory");
        return NULL;
    }
    size_t got = fread(buf, 1, (size_t)length, f);
    buf[got] = '\0';
    fclose(f);

    unsigned char b0 = (unsigned char)buf[0];
    unsigned char b1 = got > 1 ? (unsigned char)buf[1] : 0;
    unsigned char b2 = got > 2 ? (unsigned char)buf[2] : 0;

    if (got >= 2 && ((b0 == 0xFF && b1 == 0xFE) || (b0 == 0xFE && b1 == 0xFF))) {
        free(buf);
        joseph_panic("%s looks like a UTF-16 file; save it as UTF-8 or plain ASCII", path);
        return NULL;
    }
    if (got >= 3 && b0 == 0xEF && b1 == 0xBB && b2 == 0xBF)
        memmove(buf, buf + 3, got - 2);

    return buf;
}

int main(int argc, char **argv) {
    srand((unsigned)time(NULL));

    if (argc < 2) {
        usage(argv[0]);
        return 1;
    }
    if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        usage(argv[0]);
        return 0;
    }

    // Keep legacy "jonathan file.jc" invocations working by defaulting to build.
    int run_mode = 0;
    int first = 1;
    if (strcmp(argv[1], "run") == 0) {
        run_mode = 1;
        first = 2;
    } else if (strcmp(argv[1], "build") == 0) {
        first = 2;
    }

    const char *input = NULL;
    const char *output = "output.s";
    int verbose = 0;

    for (int i = first; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            output = argv[++i];
        } else if (strcmp(argv[i], "--target") == 0 && i + 1 < argc) {
            const char *target = argv[++i];
            if (strcmp(target, "baremetal") != 0) {
                joseph_panic("unknown target '%s' (supported: baremetal)", target);
                return 1;
            }
        } else if (strcmp(argv[i], "-v") == 0) {
            verbose = 1;
        } else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            joseph_panic("unknown option '%s'", argv[i]);
            return 1;
        } else if (!input) {
            input = argv[i];
        } else {
            joseph_panic("only one source file is supported");
            return 1;
        }
    }

    if (!input) {
        usage(argv[0]);
        return 1;
    }

    char *source = read_source(input);
    if (!source) return 1;

    if (!run_mode) printf("Parsing file %s...\n", input);
    ASTNode *program = parse_program(source);
    free(source);  // AST nodes keep their own copies of names and strings

    if (error_count > 0) return refuse(run_mode ? "run" : "compile");

    if (run_mode) return run_program(program);

    if (verbose) {
        int count = 1;
        for (ASTNode *n = program; n; n = n->next)
            printf("Statement %d: node type %d\n", count++, n->type);
    }

    generate_assembly(program, output);

    // Delete partial output if codegen caught an undefined var or bad arity.
    if (error_count > 0) {
        remove(output);
        return refuse("compile");
    }

    printf("Successfully generated assembly in %s\n", output);
    return 0;
}
