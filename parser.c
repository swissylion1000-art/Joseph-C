/*
 * Joseph C compiler ("Johnathan")
 * =============================== bot test
 *
 * Joseph C is a small programming language named after Joseph Joestar.
 * This program compiles a .jc source file into 32-bit x86 assembly
 * (GNU as, Intel syntax) for a bare-metal multiboot2 kernel. There is no
 * libc and no operating system: output goes straight to VGA text memory.
 *
 * Pipeline:
 *
 *   source text --> lexer --> parser --> AST --> code generator --> output.s
 *
 * Build and run:
 *
 *   gcc -o jonathan parser.c
 *   ./jonathan program.jc
 *   as --32 output.s -o output.o
 *   ld -m elf_i386 -T linker.ld -o kernel.bin output.o
 *
 * kernel.bin can then be booted with GRUB (multiboot2), for example inside QEMU.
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
 * defined as macros (KW_*) just below, so renaming them is a one-line change.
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
 * that is a parameter or is assigned to becomes a local of that function. Reading
 * a name that is not local falls back to the global of that name.
 * 
 * Wryyyyy😋
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdarg.h>
#include <time.h>

/* ====================================================================
 * Keywords
 * ==================================================================== */

// Rename these to give Joseph C its own vocabulary.
// (The print statement, "your next line is", is handled separately below.)
#define KW_FUNC   "stand"
#define KW_RETURN "reveal"
#define KW_IF     "predict"
#define KW_ELSE   "otherwise"
#define KW_WHILE  "hamon"

/* ====================================================================
 * Error reporting
 * ==================================================================== */

// Every compiler error starts with one of these, picked at random.
static const char *PANIC_LINES[] = {
    "oh no!",
    "oh shit!",
    "son ova bitch!",
    "OHH MYY GODDDD"
};

// Number of errors reported so far. If this is nonzero at the end of parsing or
// code generation, main() refuses to produce output.
static int error_count = 0;

// Reports an error to stderr. Takes a printf-style format string. The compiler
// keeps going after an error so that one run can report several problems.
static void joseph_panic(const char *fmt, ...) {
    int n = (int)(sizeof(PANIC_LINES) / sizeof(PANIC_LINES[0]));
    va_list ap;
    error_count++;
    fprintf(stderr, "%s ", PANIC_LINES[rand() % n]);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

/* ====================================================================
 * Lexer: turns source text into a stream of tokens
 * ==================================================================== */

typedef enum {
    TOK_NUM,     // 123
    TOK_IDENT,   // names and keywords: x, stand, predict
    TOK_STRING,  // "text" (quotes are not stored in the token)
    TOK_SYMBOL,  // punctuation and operators: ( ) { } ; , = + == <=
    TOK_END      // end of input
} TokenType;

typedef struct {
    TokenType type;
    char text[64];  // longer tokens are truncated to 63 characters
} Token;

// The lexer is a cursor into the source plus the token currently being looked at.
// The parser only ever needs to see one token ahead (l->current).
typedef struct {
    const char *cursor;
    Token current;
} Lexer;

void init_lexer(Lexer *l, const char *src) {
    l->cursor = src;
}

// Reads the next token, stores it in l->current, and also returns it.
// Whitespace and // comments are skipped.
Token next_token(Lexer *l) {
    const char *p = l->cursor;
    Token t = { TOK_END, "" };
    int n = 0;

    // Skip whitespace and line comments, repeating until neither is left.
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
        // No escape sequences yet: a string runs to the next double quote.
        t.type = TOK_STRING;
        p++;
        while (*p && *p != '"' && n < 63) t.text[n++] = *p++;
        if (*p == '"') p++;
    } else {
        // Anything else is a one-character symbol, except that =, <, > and !
        // followed by '=' form the two-character operators ==, <=, >=, !=.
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
 * AST: the tree the parser builds and the code generator walks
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
 * One node type is used for everything, with fields reused per kind:
 *
 *   NUM:    int_val = the number
 *   STRING: name = the text; int_val = its index in the string table (set later)
 *   VAR:    name = the variable
 *   BINOP:  name = the operator ("+", "<=", ...), left and right = operands
 *   ASSIGN: name = variable, left = value expression
 *   PRINT:  left = a STRING node or an expression
 *   IF:     left = condition, right = then-block,
 *           extra = else-block, or another IF for "otherwise predict" (or NULL)
 *   WHILE:  left = condition, right = body
 *   FUNC:   name, int_val = parameter count,
 *           extra = parameters (VAR nodes chained by next), right = body
 *   CALL:   name, int_val = argument count,
 *           left = first argument (further arguments chained by next)
 *   RETURN: left = the value, or NULL
 *
 * "next" chains statements together into lists (a block, a program, an
 * argument list). A block is simply a pointer to the first statement.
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
 * Parser: recursive descent, one function per grammar rule
 * ==================================================================== */

// How many function bodies we are currently inside. Used to reject nested
// functions and "reveal" outside of a function.
static int func_depth = 0;

// True if the current token is the symbol s. The type check matters: without it
// the string literal "(" would look like the symbol (.
static int is_sym(Lexer *l, const char *s) {
    return l->current.type == TOK_SYMBOL && strcmp(l->current.text, s) == 0;
}

// True if the current token is the identifier (keyword) s.
static int is_kw(Lexer *l, const char *s) {
    return l->current.type == TOK_IDENT && strcmp(l->current.text, s) == 0;
}

// Appends n to a singly linked list given by head and tail. NULL is ignored.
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

// Forward declarations: the expression, statement and block parsers call each other.
ASTNode *parse_expr(Lexer *l);
ASTNode *parse_statement(Lexer *l);
ASTNode *parse_block(Lexer *l);

/*
 * Error recovery policy: when a parse function finds something wrong it reports
 * the error with joseph_panic() and returns NULL (or a partial node) instead of
 * stopping. Each loop in the parser makes sure at least one token is consumed
 * per iteration, so a bad program can never cause an infinite loop.
 */

// Parses the argument list of a call. The function name has already been consumed
// and the current token must be the opening '('.
static ASTNode *parse_call(Lexer *l, const char *name) {
    next_token(l);
    ASTNode *call = create_node(NODE_CALL, name, 0);
    ASTNode *head = NULL;
    ASTNode *tail = NULL;

    if (!is_sym(l, ")")) {
        for (;;) {
            ASTNode *arg = parse_expr(l);
            // Only count arguments that parsed; a broken one was already reported.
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
        // Unary minus is rewritten as (0 - x) so it needs no special code generation.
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
        // A name followed by '(' is a function call, otherwise a variable.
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
// Binds tightest of the binary operators. Left associative.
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
// Comparisons bind looser than arithmetic: a + 1 < b * 2 works as expected.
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

// Parses "( expr )", the condition of an if or a while.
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

// block := "{" { statement } "}"
// Returns the first statement of the block (a linked list), or NULL if empty.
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

// function := KW_FUNC NAME "(" [ NAME { "," NAME } ] ")" block
// The KW_FUNC keyword is the current token when this is called.
static ASTNode *parse_function(Lexer *l) {
    next_token(l);

    if (func_depth > 0) joseph_panic("functions can't be nested");

    if (l->current.type != TOK_IDENT) {
        joseph_panic("expected a function name");
        return NULL;
    }

    ASTNode *f = create_node(NODE_FUNC, l->current.text, 0);
    next_token(l);

    // Parameters are stored as a chain of VAR nodes in f->extra.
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

// Parses one statement and returns it, or NULL if nothing useful was produced
// (end of input, or a syntax error that was already reported).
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
            // "otherwise predict (...)" nests another IF in the else slot,
            // which is how else-if chains are represented.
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

    // Print statement: your next line is( ... );
    // The four leading words are each optional here so that a typo in them
    // still produces a sensible parse.
    if (is_kw(l, "your")) {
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

    // A statement starting with a name is either "name = expr;" or "name(args);".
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

    // Unrecognized token: skip it so the caller's loop always makes progress.
    next_token(l);
    return NULL;
}

// Parses a whole source file into a linked list of top-level statements.
ASTNode *parse_program(const char *src) {
    Lexer l;
    init_lexer(&l, src);
    next_token(&l);  // load the first token

    ASTNode *head = NULL;
    ASTNode *tail = NULL;

    while (l.current.type != TOK_END) {
        list_append(&head, &tail, parse_statement(&l));
    }
    return head;
}

/* ====================================================================
 * Symbol tables
 * ==================================================================== */

// Global variables (assigned outside any function).
static char var_names[256][64];
static int var_count = 0;

// String literals, emitted into the data section as str_0, str_1, ...
static char str_table[256][64];
static int str_count = 0;

// Counter that makes every generated jump label unique.
static int label_count = 0;

// Functions: name and parameter count, used to check calls.
static char func_names[64][64];
static int func_params[64];
static int func_count = 0;

// State for the function currently being generated.
// local_names holds the parameters first (indices 0 .. local_params-1) and then
// the other local variables.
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

// Registers a local (or parameter) and returns its index. Safe to call twice
// with the same name.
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

// The collect_* functions walk the AST before any code is emitted, so that the
// data section and stack frames can be laid out up front.

// Gives every string literal a number and records its text.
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

// Globals come from assignments outside any function.
// Function bodies are skipped here; they get their own locals.
static void collect_globals(ASTNode *n) {
    for (; n; n = n->next) {
        if (n->type == NODE_FUNC) continue;
        if (n->type == NODE_ASSIGN) add_global(n->name);
        collect_globals(n->left);
        collect_globals(n->right);
        collect_globals(n->extra);
    }
}

// Every name assigned inside a function body becomes a local of that function.
static void collect_locals(ASTNode *n) {
    for (; n; n = n->next) {
        if (n->type == NODE_FUNC) continue;
        if (n->type == NODE_ASSIGN) add_local(n->name);
        collect_locals(n->left);
        collect_locals(n->right);
        collect_locals(n->extra);
    }
}

// Registers every top-level function so that calls can be checked, including
// calls that appear before the definition.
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

// Writes the assembly operand for a variable into buf, for example "[ebp + 8]"
// or "[var_x]". Returns 0 if the variable does not exist.
// Inside a function, locals and parameters take priority over globals.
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
 * Code generation
 * ==================================================================== */

/*
 * Expressions use a simple stack machine: the result of every expression ends up
 * in eax. For a binary operation we evaluate the left side, push it, evaluate
 * the right side, then pop the left side back and combine them. This is not fast
 * but it is easy to get right, and it never has to track which registers are in
 * use. (A register allocator is a natural future improvement.)
 *
 * Comparisons produce 0 or 1 using the setcc instructions.
 */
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
        // Calling convention: the same as 32-bit cdecl, which is what gcc -m32 uses.
        // Arguments are pushed right to left, the caller removes them afterwards,
        // and the result comes back in eax.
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
        fprintf(out, "    mov ecx, eax\n");  // right operand in ecx
        fprintf(out, "    pop eax\n");       // left operand in eax

        if (strcmp(op, "+") == 0) fprintf(out, "    add eax, ecx\n");
        else if (strcmp(op, "-") == 0) fprintf(out, "    sub eax, ecx\n");
        else if (strcmp(op, "*") == 0) fprintf(out, "    imul eax, ecx\n");
        // cdq sign-extends eax into edx:eax, as idiv requires.
        // idiv leaves the quotient in eax and the remainder in edx.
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

/*
 * Emits code for a list of statements. Used for the top level of the program
 * (which becomes the body of _start) and, recursively, for blocks and function
 * bodies. Function definitions are skipped here; gen_func() emits them separately.
 *
 * if and while are compiled to compare-and-jump sequences. Each one takes a fresh
 * number from label_count so that nested statements get distinct labels.
 */
static void gen_stmts(FILE *out, ASTNode *n) {
    for (; n; n = n->next) {
        if (n->type == NODE_FUNC) {
            continue;
        } else if (n->type == NODE_ASSIGN) {
            char operand[64];
            gen_expr(out, n->left);
            if (var_operand(n->name, operand, sizeof(operand)))
                fprintf(out, "    mov %s, eax\n", operand);
        } else if (n->type == NODE_CALL) {
            // A call used as a statement: run it and ignore the result.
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
 * Emits one function. Stack frame layout (the stack grows downward):
 *
 *     [ebp + 8 + 4*i]    parameter i
 *     [ebp + 4]          return address
 *     [ebp]              saved caller ebp
 *     [ebp - 4*(k+1)]    local variable k
 *
 * Locals are set to 0 on entry so that reading one before assigning it is
 * well defined. A function that reaches its end without "reveal" returns 0.
 */
static void gen_func(FILE *out, ASTNode *f) {
    in_func = 1;
    cur_func = f->name;
    local_count = 0;
    local_params = 0;

    // Parameters come first in the local table, then every assigned name.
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

    fprintf(out, "    xor eax, eax\n");          // falling off the end returns 0
    fprintf(out, ".Lret_%s:\n", f->name);        // "reveal" jumps here
    fprintf(out, "    mov esp, ebp\n");
    fprintf(out, "    pop ebp\n");
    fprintf(out, "    ret\n\n");

    in_func = 0;
    cur_func = "";
}

/*
 * The runtime library: small assembly routines that are copied into every
 * output file. They write text directly to VGA text memory at 0xB8000, which
 * is an 80x25 grid of 16-bit cells (low byte = character, high byte = color).
 * "cursor" is the index of the next cell to write.
 */
static const char *RUNTIME =
"# putc: write the character in AL at the cursor and advance it.\n"
"# Wraps back to the top-left after the last cell (there is no scrolling yet).\n"
"putc:\n"
"    push edx\n"
"    mov edx, [cursor]\n"
"    cmp edx, 2000\n"
"    jb putc_ok\n"
"    xor edx, edx\n"
"putc_ok:\n"
"    mov ah, 0x0F\n"                          /* white on black */
"    mov [0xB8000 + edx*2], ax\n"
"    inc edx\n"
"    mov [cursor], edx\n"
"    pop edx\n"
"    ret\n\n"
"# print_str: print the zero-terminated string at ESI.\n"
"print_str:\n"
"    lodsb\n"
"    test al, al\n"
"    jz print_str_done\n"
"    call putc\n"
"    jmp print_str\n"
"print_str_done:\n"
"    ret\n\n"
"# print_newline: move the cursor to the start of the next row (80 cells per row).\n"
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
"# print_int: print the signed integer in EAX in decimal.\n"
"# Digits come out of repeated division by 10 in reverse order, so each digit is\n"
"# pushed on the stack and then popped (and printed) in the right order.\n"
"print_int:\n"
"    push ebx\n"
"    push ecx\n"
"    push edx\n"
"    mov ebx, 10\n"
"    xor ecx, ecx\n"
"    test eax, eax\n"
"    jns print_int_loop\n"
"    push eax\n"
"    mov al, 0x2D\n"                          /* '-' */
"    call putc\n"
"    pop eax\n"
"    neg eax\n"
"print_int_loop:\n"
"    xor edx, edx\n"
"    div ebx\n"
"    add dl, 0x30\n"                          /* digit to ASCII */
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

/*
 * Writes the complete assembly file for the program:
 *
 *   .multiboot  header that lets GRUB recognize and boot the kernel
 *   .data       cursor, string literals, global variables (all start at 0)
 *   .bss        the 16 KB stack
 *   .text       _start (clears the screen, runs the top-level statements, halts),
 *               then every function, then the runtime routines
 */
void generate_assembly(ASTNode *root, const char *output_filename) {
    FILE *out = fopen(output_filename, "w");
    if (!out) {
        joseph_panic("could not open output file %s", output_filename);
        return;
    }

    collect_strings(root);
    collect_globals(root);
    collect_funcs(root);

    fprintf(out, ".intel_syntax noprefix\n");
    fprintf(out, ".code32\n");
    fprintf(out, ".global _start\n\n");

    // Multiboot2 header: magic number, architecture (0 = i386), header length,
    // checksum, then an end tag. GRUB scans the first 32 KB of the file for it.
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

    // GRUB leaves the stack undefined, so the first thing _start does is set one up.
    // It then clears the screen (2000 cells filled with a space, white on black).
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

    // When the program finishes, halt the CPU forever.
    fprintf(out, "halt_loop:\n");
    fprintf(out, "    cli\n");
    fprintf(out, "    hlt\n");
    fprintf(out, "    jmp halt_loop\n\n");

    for (ASTNode *n = root; n; n = n->next)
        if (n->type == NODE_FUNC) gen_func(out, n);

    fputs(RUNTIME, out);

    fclose(out);
}

/* ====================================================================
 * Driver
 * ==================================================================== */

// Usage: jonathan <source_file.jc>
// Reads the file, parses it, generates output.s, and exits with status 1 if any
// errors were reported along the way (in which case no output.s is left behind).
int main(int argc, char **argv) {
    srand((unsigned)time(NULL));  // so each run picks different panic lines

    if (argc < 2) {
        printf("Usage: %s <source_file.jc>\n", argv[0]);
        return 1;
    }

    FILE *f = fopen(argv[1], "r");
    if (!f) {
        joseph_panic("could not open file %s", argv[1]);
        return 1;
    }

    // Read the whole file into memory as one zero-terminated string.
    fseek(f, 0, SEEK_END);
    long length = ftell(f);
    fseek(f, 0, SEEK_SET);

    char *source = (char *)malloc(length + 1);
    fread(source, 1, length, f);
    source[length] = '\0';
    fclose(f);

    printf("Parsing file %s...\n", argv[1]);
    ASTNode *program = parse_program(source);

    if (error_count > 0) {
        fprintf(stderr, "Johnathan found %d error(s) and refuses to compile this.\n", error_count);
        free(source);
        return 1;
    }

    // Debug aid: list the top-level statements (numbers are NodeType values).
    int count = 1;
    ASTNode *current = program;
    while (current) {
        printf("Statement %d: node type %d\n", count++, current->type);
        current = current->next;
    }

    generate_assembly(program, "output.s");

    // Some errors (undefined names, wrong argument counts) are only found during
    // code generation, so check again and discard the half-made output.
    if (error_count > 0) {
        remove("output.s");
        fprintf(stderr, "Johnathan found %d error(s) and refuses to compile this.\n", error_count);
        free(source);
        return 1;
    }

    printf("Successfully generated bare-metal kernel assembly in output.s\n");
    free(source);
    return 0;
}