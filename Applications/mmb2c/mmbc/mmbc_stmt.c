/* mmbc_stmt.c - the statement region: statement_inner and every do_*
 * handler, plus the SUB/FUNCTION open/close machinery.
 *
 * Mirrors mmb2c.py statement_inner (1911) through close_routine (3205),
 * function for function in the Python's order.  Error and warning text
 * is part of byte identity (skip reasons land in the generated C's
 * header comment) - keep every string exact. */

#include "mmbc.h"
#include "mmbc_expr.h"

/* ---- forward declarations, Python order ---- */

/* Which program serves this LOAD, or NULL if it is not one of them.
   A function rather than a local because cc1 compiles this file on the
   board and C89 has no mid-block declarations - and is_kw() is pure
   lookahead, so asking twice costs nothing and consumes nothing. */
static const char *load_prog(const char *up);

static void do_print(void);
static char *prcall(const char *chan, const char *what, const char *arg);
static char *str_repl(const char *s, const char *from, const char *to);
static const char *int_handler(void);
static int cmm2_stmt(const char *up);
static const char *setpin_pull(void);
static void do_settick(void);
static void do_i2c2(void);
static void do_i2c0(void);
static void do_onewire(void);
static void do_web(void);
static void do_web_page(void);
static void do_spi(void);
static void do_on_key(void);
static const char *int_target(void);
static void do_longstring(void);
static void thread_solo(void);
static void thread_limit(const char **has, const char **ms);
static void do_thread(void);
static void thread_start(void);
static const char *gosub_key(void);
static void do_gosub(void);
static void emit_gosub(const char *canon, const char *disp);
static void do_return(void);
static void do_read(void);
static void do_restore(void);
static void do_sort(void);
static void do_pixels(void);
static const char *shortest(const char **counts, int n);
static void do_inc(void);
static void do_cat(void);
static void do_erase(void);
static void do_on_goto(void);
static void do_on_error(void);
static void do_array_cmd(int is_math);
static void do_open(void);
static void do_close(void);
static void do_fileword(const char *up);
struct val input_target(int *cap);   /* shared: MATH(BASE64) uses it */
static void do_input(void);
static void do_line_input(void);
static int looks_like_assignment(void);
static void do_assign_or_call(void);
static void do_callstmt(void);
static void do_mid_assign(void);
static const char *lvalue_from_here(int strings);
static void comms_tx(const char *what, const char *n,
                     const char *callfmt, const char *bytesfmt);
static void comms_rx(const char *what, const char *n,
                     const char *callfmt, const char *bytesfmt);
static void do_assign(void);
static void store(const char *target, const char *val, int ty);
static char *cond(void);
static void do_if(void);
static void inline_statements(void);
static void do_elseif(void);
static void do_else(void);
static void close_block(const char *kind);
static void do_for(void);
static void do_next(void);
static void do_do(void);
static void do_loop(void);
static void do_while(void);
static void do_select(void);
static void do_case(void);
static const char *case_test(const char *name, int ty);
static void do_exit(void);
static void note_goto(const char *canon);
static void do_goto(void);
static void do_end(void);
static void open_routine(int is_func);
static void emit_local_decl(struct sym *s);

/*
 * What has to run on every path OUT of a routine.
 *
 * Not the same thing as the release emitted after a statement or round
 * a loop condition: those wind the scratch pools back to __mark and
 * know nothing about the local block, which is not in them.  Only
 * leaving the routine gives the block back, so every path out has to
 * say so - and mm_error exits the process rather than unwinding, so
 * those are all of them.
 *
 * A FUNCTION's way out is also its END/EXIT FUNCTION statement, counted
 * one deeper than its caller, and the end of that depth.  Not on the
 * way back from the prologue's check (entry): that leaves with an
 * argument's error still pending, before the depth was taken.
 */
static const char *routine_exit_at(int entry)
{
    const char *pre = "";

    if (!entry && cv.uses_onerror && cv.cur != NULL && cv.cur->is_func)
        pre = "if (__mm_e[1]) { mm_err_stmt(); } __mm_e[2]--; ";
    if (cv.cur != NULL && cv.cur->heap_locals) {
        /* a LOCAL array with a run-time bound has its elements on the
           heap, outside the block: given back first, or a SUB called
           often ran out of memory (the PicoMite session's review);
           ERASE leaves the pointer 0 */
        struct routine *r = cv.cur;
        int j, q;

        for (j = 0; j < r->nlocal_order; j++)
            for (q = 0; q < r->nlocals; q++) {
                struct sym *s = r->locals[q];

                if (strcmp(s->name, r->local_order[j]) != 0)
                    continue;
                if (s->is_array && s->dynamic && !s->is_param
                    && !s->is_static)
                    pre = sfmt("%sif (__L->%s) mm_lfree(__L->%s); ", pre,
                               cvar(s->name), cvar(s->name));
                break;
            }
        return sfmt("%smm_lfree(__L); mm_release(__mark);", pre);
    }
    return sfmt("%smm_release(__mark);", pre);
}
static const char *routine_exit(void)
{
    return routine_exit_at(0);
}
static void close_routine(int is_func);

/* ---- local helpers ---- */

/* MEMORY|COMPRESSED addr, x, y [, t] - shared by BLIT and SPRITE: on
 * an LCD PicoMite the two are one command. */
static void do_blit_memform(void)
{
    const char *a, *x, *y;
    const char *blank = "-1LL";
    int is_mem = is_kw("MEMORY", 1);

    cv.i += 2;
    a = as_int(expr());
    expect_op(",");
    x = as_int(expr());
    expect_op(",");
    y = as_int(expr());
    if (accept_op(","))
        blank = as_int(expr());
    emit(sfmt("mmb_blit_%s(%s, %s, %s, %s);",
              is_mem ? "mem" : "comp", a, x, y, blank));
}

/* pfx + name.replace('.', '__') */
static char *dunder(const char *pfx, const char *name)
{
    size_t n = strlen(name);
    char *out = salloc(strlen(pfx) + n * 2 + 1);
    size_t j = strlen(pfx);
    size_t i;

    memcpy(out, pfx, j);
    for (i = 0; i < n; i++) {
        if (name[i] == '.') {
            out[j++] = '_';
            out[j++] = '_';
        } else {
            out[j++] = name[i];
        }
    }
    out[j] = 0;
    return out;
}

static struct sym *locals_get(struct routine *r, const char *nm)
{
    int k;
    for (k = 0; k < r->nlocals; k++)
        if (strcmp(r->locals[k]->name, nm) == 0)
            return r->locals[k];
    return NULL;
}

/* gosub_sites: find only (dict .get) */
static struct gsub *gsub_find(const char *routine)
{
    int k;
    for (k = 0; k < cv.ngsubs; k++)
        if (strcmp(cv.gsubs[k].routine, routine) == 0)
            return &cv.gsubs[k];
    return NULL;
}

/* gosub_sites: find-or-create (dict .setdefault) */
static struct gsub *gsub_rec(const char *routine)
{
    struct gsub *g = gsub_find(routine);

    if (g != NULL)
        return g;
    GROW(cv.gsubs, cv.ngsubs, cv.cgsubs);
    g = &cv.gsubs[cv.ngsubs++];
    g->routine = pstr(routine);
    g->sites = NULL;
    g->n = 0;
    g->cap = 0;
    return g;
}

/* Push a block tuple; a must be pstr()'d by the caller when it is not
 * a string literal (blocks outlive the line). */
static void push_block(const char *kind, const char *a, int ty)
{
    struct block *b;

    GROW(cv.blocks, cv.nblocks, cv.cblocks);
    b = &cv.blocks[cv.nblocks++];
    b->kind = kind;
    b->a = a;
    b->b = NULL;
    b->c = NULL;
    b->d = NULL;
    b->ty = ty;
    b->line = cv.lineno;
}

/* ---- the dispatcher ---- */

/* A command's name as a variable's (PicoMite #149, 07baeff): at the start
 * of a statement NAME = x is an assignment, so a program that used the
 * name before the command existed still runs - flash = 1, line = 3.  (A
 * suffixed NAME$, NAME% or NAME! was never a command here.)  Not where the
 * name is also a keyword, operator or function, whose variable could not
 * be read back, nor where NAME = is the command's own syntax; and not an
 * array element - IF (x) = y is the command.  CMD_NAME_NOT_VAR in the
 * Python. */
static int cmd_name_var(const char *up)
{
    static const char *const not_var[] = {
        "TIMER", "DATE$", "TIME$", "FOR", "ELSE", "GOTO", "GOSUB", "WHILE",
        "FLAGS", "CASE", "REM", "RUN", "DATA"
    };
    size_t k;

    for (k = 0; k < sizeof(not_var) / sizeof(not_var[0]); k++)
        if (strcmp(up, not_var[k]) == 0)
            return 0;
    return 1;
}

/* An integer array for FRAMEBUFFER WARPH, WARPV, AFFINE and SPAN, as
 * "first element, count" - or "NULL, -1" for an array that is not
 * integer and "NULL, -2" for one of more dimensions, which the runtime
 * refuses in parseintegerarray's words when the line runs.  warp_array
 * in the Python. */
static const char *warp_array(void)
{
    struct sym *s;
    struct flat f;

    if (!is_array_arg())
        cv_late("Invalid syntax");
    s = arrayref(1);
    if (s->ty != TY_I)
        return "NULL, -1";
    if (!(s->is_param || s->dynamic) && s->ndims != 1)
        return "NULL, -2";
    f = array_flat(s);
    return sfmt("%s, %s", f.ptr, f.cnt);
}

/* The optional arguments after the arrays, any of which may be left
 * empty (getcsargs' *argv[i] test): up to max of them, the one at arr
 * (-1 for none) an array.  v[] gets each as a C integer, "0" for one
 * left out, *av the array as warp_array gives it ("NULL, 0" without);
 * the result has bit k set for each that was given.  warp_opts in the
 * Python. */
static int warp_opts(int max, int arr, const char **v, const char **av)
{
    int k, has = 0;

    for (k = 0; k < max; k++)
        v[k] = "0";
    *av = "NULL, 0";
    for (k = 0; k < max && accept_op(","); k++) {
        if (is_op(",", 0) || stmt_end())
            continue;
        has |= 1 << k;
        if (k == arr)
            *av = warp_array();
        else
            v[k] = as_int(expr());
    }
    if (!stmt_end())
        cv_late("Invalid syntax");
    return has;
}

void statement_inner(void)
{
    struct tok *t = peek(0);
    const char *up;

    /* a PRINT #n abandoned part way by a translate error must not leave
       its channel to the next statement's TAB() */
    cv.pr_chan = NULL;
    if (t == NULL)
        return;
    up = (t->kind == T_ID) ? t->up : t->text;

    /* Slash-star is a command, cmd_comment: the block after it is blanked
       by pass_fonts, and the command itself does nothing.  It stays a
       statement so that IF 1 THEN slash-star is a one-line IF, as there,
       and a block comment counts before OPTION SYMBOLS OFF (FUZIX #24). */
    /* Only a slash-star that ends its statement, as pass_fonts leaves a
       real one: one with a name after it is no command there. */
    if (is_op("/", 0) && is_op("*", 1)
        && (peek(2) == NULL || is_op(":", 2) || is_kw("ELSE", 2))) {
        cv.i += 2;
        return;
    }

    /* flash = 1: a variable with a command's name (cmd_name_var) */
    if (t->kind == T_ID && fwcommand_in(up) && cmd_name_var(up)
        && is_op("=", 1)) {
        do_assign();
        return;
    }

    if (skip_type_block(up))
        return;
    /* A SUB the program defines WINS over a statement of the same name -
       the rule the expression parser already applies to functions, and
       for the same reason: a program written before a command existed
       has to keep working.  tests/t2.bas has a SUB Fill, which was a
       plain sub call until FILL became a drawing command, and this is
       what keeps it one.

       Structural words are excluded: END, PRINT, FOR and the rest are
       syntax, not commands, and a SUB called END could not be called
       anyway.  Everything else is fair game. */
    if (t->kind == T_ID && !kw_in(up)) {
        int sfx;

        if (routine_name_known(split_suffix(t->text, &sfx))) {
            do_assign_or_call();
            return;
        }
    }
    if (cv.cmm2 && cmm2_stmt(up))
        return;
    if (strcmp(up, "STRUCT") == 0) {
        cv.i++;
        do_struct();
        return;
    }
    if (strcmp(up, "OPTION") == 0) {
        cv.i++;
        do_option();
        skip_statement();
        return;
    }
    if (strcmp(up, "DIM") == 0 || strcmp(up, "LOCAL") == 0
        || strcmp(up, "STATIC") == 0 || strcmp(up, "CONST") == 0) {
        cv.i++;
        do_declare(up);
        return;
    }
    if (strcmp(up, "PRINT") == 0 || strcmp(up, "?") == 0) {
        cv.i++;
        do_print();
        return;
    }
    if (strcmp(up, "LET") == 0) {
        cv.i++;
        do_assign();
        return;
    }
    if (strcmp(up, "IF") == 0) {
        cv.i++;
        do_if();
        return;
    }
    if (strcmp(up, "ELSEIF") == 0) {
        cv.i++;
        do_elseif();
        return;
    }
    /* MMBasic spells it two ways and AllCommands.h binds BOTH to
     * cmd_else: "Else If" is one command name there, not an ELSE with
     * an IF after it.  Taken as two words this opened a nested block
     * that wanted its own ENDIF, so a program written the spelling the
     * manual uses died with "unterminated if block". */
    if (strcmp(up, "ELSE") == 0 && is_kw("IF", 1)) {
        cv.i += 2;
        do_elseif();
        return;
    }
    if (strcmp(up, "ELSE") == 0) {
        cv.i++;
        do_else();
        return;
    }
    if (strcmp(up, "ENDIF") == 0) {
        cv.i++;
        close_block("if");
        return;
    }
    if (strcmp(up, "FOR") == 0) {
        cv.i++;
        do_for();
        return;
    }
    if (strcmp(up, "NEXT") == 0) {
        cv.i++;
        do_next();
        return;
    }
    if (strcmp(up, "DO") == 0) {
        cv.i++;
        do_do();
        return;
    }
    if (strcmp(up, "LOOP") == 0) {
        cv.i++;
        do_loop();
        return;
    }
    if (strcmp(up, "WHILE") == 0) {
        cv.i++;
        do_while();
        return;
    }
    if (strcmp(up, "WEND") == 0) {
        cv.i++;
        close_block("while");
        return;
    }
    if (strcmp(up, "SELECT") == 0) {
        cv.i++;
        do_select();
        return;
    }
    if (strcmp(up, "CASE") == 0) {
        cv.i++;
        do_case();
        return;
    }
    if (strcmp(up, "EXIT") == 0) {
        cv.i++;
        do_exit();
        return;
    }
    if (strcmp(up, "GOTO") == 0) {
        cv.i++;
        do_goto();
        return;
    }
    if (strcmp(up, "SUB") == 0 || strcmp(up, "FUNCTION") == 0) {
        cv.i++;
        open_routine(strcmp(up, "FUNCTION") == 0);
        return;
    }
    if (strcmp(up, "END") == 0) {
        cv.i++;
        do_end();
        return;
    }
    if (strcmp(up, "CALL") == 0) {
        cv.i++;
        do_callstmt();
        return;
    }
    if (strcmp(up, "OPEN") == 0) {
        cv.i++;
        do_open();
        return;
    }
    if (strcmp(up, "CLOSE") == 0) {
        cv.i++;
        do_close();
        return;
    }
    if (strcmp(up, "FLUSH") == 0) {
        /* FLUSH #n - get what has been written onto the card.  One
           channel, as MMBasic takes one; CLOSE above accepts a list and
           this deliberately does not, because cmd_flush does not. */
        cv.i++;
        emit(sfmt("mm_flush(%s);", channel()));
        return;
    }
    if (strcmp(up, "INPUT") == 0) {
        cv.i++;
        do_input();
        return;
    }
    if (strcmp(up, "LINE") == 0 && is_kw("INPUT", 1)) {
        cv.i += 2;
        do_line_input();
        return;
    }
    if (strcmp(up, "SEEK") == 0) {
        const char *fn;
        struct val pos;
        cv.i++;
        fn = channel();
        expect_op(",");
        pos = expr();
        emit(sfmt("mm_seek(%s, %s);", fn, as_int(pos)));
        return;
    }
    if (strcmp(up, "KILL") == 0 || strcmp(up, "MKDIR") == 0
        || strcmp(up, "RMDIR") == 0 || strcmp(up, "CHDIR") == 0
        || strcmp(up, "FILES") == 0) {
        cv.i++;
        do_fileword(up);
        return;
    }
    if (strcmp(up, "LIST") == 0 && is_kw("SERIAL", 1) && is_kw("PORTS", 2)) {
        /* LIST SERIAL PORTS (ours, Peter 26 Nov 2026): the ports this
           machine has, by the names OPEN takes - the other LISTs are the
           interpreter's and not translated */
        cv.i += 3;
        emit("mm_list_serial();");
        return;
    }
    if (strcmp(up, "RENAME") == 0 || strcmp(up, "COPY") == 0) {
        struct val a, b;
        cv.i++;
        a = expr();
        if (a.ty != TY_S)
            cv_err("%s needs a file name string", up);
        if (strcmp(up, "RENAME") == 0) {
            if (!accept_kw("AS"))
                cv_err("RENAME old$ AS new$");
        } else {
            if (!accept_kw("TO"))
                cv_err("COPY from$ TO to$");
        }
        b = expr();
        if (b.ty != TY_S)
            cv_err("%s needs a file name string", up);
        emit(sfmt("mm_%s(%s, %s);",
                  strcmp(up, "RENAME") == 0 ? "rename" : "copy",
                  a.code, b.code));
        return;
    }
    if (strcmp(up, "DATA") == 0) {
        cv.i++;
        skip_statement();          /* gathered in the decl pass */
        return;
    }
    if (strcmp(up, "READ") == 0) {
        cv.i++;
        do_read();
        return;
    }
    if (strcmp(up, "RESTORE") == 0) {
        cv.i++;
        do_restore();
        return;
    }
    if (strcmp(up, "SORT") == 0) {
        cv.i++;
        do_sort();
        return;
    }
    if (strcmp(up, "CONTINUE") == 0) {
        cv.i++;
        if (accept_kw("FOR") || accept_kw("DO")) {
            emit("continue;");
            return;
        }
        cv_err("only CONTINUE FOR and CONTINUE DO can be translated");
    }
    if (strcmp(up, "INC") == 0) {
        cv.i++;
        do_inc();
        return;
    }
    if (strcmp(up, "CAT") == 0) {
        cv.i++;
        do_cat();
        return;
    }
    if (strcmp(up, "ERASE") == 0) {
        cv.i++;
        thread_solo();
        do_erase();
        return;
    }
    if (strcmp(up, "REDIM") == 0) {
        cv.i++;
        thread_solo();
        do_redim();
        return;
    }
    if (strcmp(up, "MEMORY") == 0) {
        /* MEMORY COPY [INTEGER | FLOAT] src, dst, n [, stepin
           [, stepout]] and MEMORY SET [BYTE | SHORT | WORD | INTEGER |
           FLOAT] addr, value, n [, step] - Memory.c cmd_memory, in
           mmb_peek.h beside POKE.  The rest of MEMORY reports on or
           reshapes the interpreter's own memory. */
        static const struct { const char *nm; int size; } sizes[] = {
            { "BYTE", 1 }, { "SHORT", 2 }, { "WORD", 4 }, { "INTEGER", 8 },
            { "FLOAT", 0 }, { NULL, 0 }
        };
        const char *a[3], *steps[2], *addr, *n, *step;
        struct val v;
        struct tok *t;
        int size, k;

        cv.i++;
        cv.uses_peek = 1;
        if (accept_kw("COPY")) {
            size = 1;
            if (accept_kw("INTEGER") || accept_kw("FLOAT"))
                size = 8;
            int_args(a, 3);
            steps[0] = steps[1] = "1LL";
            k = 0;
            while (k < 2 && accept_op(",")) {
                if (!(is_op(",", 0) || stmt_end()))
                    steps[k] = as_int(expr());
                k++;
            }
            emit(sfmt("mmpk_memcopy(%s, %s, %s, %d, %s, %s);", a[0], a[1],
                      a[2], size, steps[0], steps[1]));
            return;
        }
        if (accept_kw("SET")) {
            size = 1;
            t = peek(0);
            for (k = 0; sizes[k].nm != NULL; k++)
                if (t != NULL && t->kind == T_ID
                    && strcmp(t->up, sizes[k].nm) == 0) {
                    size = sizes[k].size;
                    cv.i++;
                    break;
                }
            addr = as_int(expr());
            expect_op(",");
            v = expr();
            expect_op(",");
            n = as_int(expr());
            step = "1LL";
            if ((size == 0 || size == 8) && accept_op(","))
                step = as_int(expr());
            if (size == 0)
                emit(sfmt("mmpk_memsetf(%s, %s, %s, %s);", addr, as_flt(v),
                          n, step));
            else
                emit(sfmt("mmpk_memset(%s, %s, %s, %d, %s);", addr,
                          as_int(v), n, size, step));
            return;
        }
        t = peek(0);
        cv_err("MEMORY %s is not translated; translated are MEMORY COPY "
               "and MEMORY SET", t != NULL ? t->text : "on its own");
    }
    if (strcmp(up, "POKE") == 0) {
        /* POKE BYTE addr, value   and its wider relatives.

           The width is a bare keyword, exactly as PEEK's is, so it is
           read here rather than as an argument.  MMBasic's other POKE
           forms - VAR, DISPLAY, PROGMEM - address the interpreter's own
           structures and have no equivalent, but for POKE DISPLAY VRES. */
        struct tok *t;
        const char *fn = NULL, *addr;
        struct val v;
        int isfloat = 0;

        cv.i++;
        t = nxt();
        if (cv.cmm2 && t->kind == T_ID && strcmp(t->up, "VAR") == 0) {
            /* POKE VAR v, n, byte - PEEK(VAR v, n)'s other half */
            const char *a = varaddr();
            const char *n, *b;

            expect_op(",");
            n = as_int(expr());
            expect_op(",");
            b = as_int(expr());
            cv.uses_peek = 1;
            emit(sfmt("mmpk_poke_byte((%s) + (%s), %s);", a, n, b));
            return;
        }
        if (t->kind == T_ID && strcmp(t->up, "DISPLAY") == 0) {
            /* POKE DISPLAY VRES n - MM_Misc.c: VRes = n, the height
               drawing clips to and MM.VRES reports; the scan-out is
               unchanged.  Here the height is the kernel's mode's, so
               the one value that can be honoured is the one it has - a
               no-op, as there - and any other stops the program saying
               so.  Elite asks for the height MODE 2 has. */
            struct tok *k = nxt();

            if (k->kind != T_ID || strcmp(k->up, "VRES") != 0)
                cv_err("POKE DISPLAY %s is not supported; "
                       "translated is POKE DISPLAY VRES", k->text);
            emit(sfmt("if ((%s) != mm_vres()) mm_error(\"POKE DISPLAY "
                      "VRES can only keep the height the mode has\");",
                      as_int(expr())));
            return;
        }
        if (t->kind == T_ID) {
            if (strcmp(t->up, "BYTE") == 0)         fn = "mmpk_poke_byte";
            else if (strcmp(t->up, "SHORT") == 0)   fn = "mmpk_poke_short";
            else if (strcmp(t->up, "WORD") == 0)    fn = "mmpk_poke_word";
            else if (strcmp(t->up, "INTEGER") == 0) fn = "mmpk_poke_integer";
            else if (strcmp(t->up, "FLOAT") == 0) {
                fn = "mmpk_poke_float";
                isfloat = 1;
            }
        }
        if (fn == NULL)
            cv_err("POKE %s is not supported; translated are BYTE, "
                   "SHORT, WORD, INTEGER, FLOAT and DISPLAY VRES", t->text);
        addr = as_int(expr());
        expect_op(",");
        v = expr();
        cv.uses_peek = 1;
        emit(sfmt("%s(%s, %s);", fn, addr,
                  isfloat ? as_flt(v) : as_int(v)));
        return;
    }
    if (strcmp(up, "CLEAR") == 0) {
        cv.i++;
        thread_solo();
        cv_warn("CLEAR zeroes every global; static storage cannot be "
                "handed back the way the interpreter does");
        emit("__mmb_clear();");
        cv.uses_clear = 1;
        return;
    }
    if (strcmp(up, "CLS") == 0) {
        /* CLS [colour] - MMBasic floods the write buffer with it, so
           this clears the off-screen framebuffer when one is selected,
           not the screen.  No colour means the background COLOUR set,
           which MM_CUR asks for. */
        const char *col = "MM_CUR";

        cv.i++;
        if (!stmt_end())
            col = as_int(expr());
        emit(sfmt("mm_cls(%s);", col));
        return;
    }
    if (strcmp(up, "RESOLUTION") == 0) {
        /* RESOLUTION 640[x480] [, speed] - Draw.c cmd_resolution: the
           HDMI build rebuilds its scan-out for the resolution, then
           setmode(1).  640x480 is the one resolution here, so that is
           MODE 1; the speed (252000, 315000 or 378000) picks a refresh
           rate, which a program cannot see.  Any other resolution is
           refused. */
        struct tok *t;

        cv.i++;
        t = nxt();
        if (t == NULL || t->kind != T_NUM || strcmp(t->text, "640") != 0)
            cv_err("RESOLUTION %s: the one resolution here is 640x480",
                   t != NULL ? t->text : "");
        if (peek(0) != NULL && peek(0)->kind == T_ID
            && strcmp(peek(0)->up, "X480") == 0)
            cv.i++;
        if (accept_op(","))
            as_int(expr());
        emit("mm_mode(1);");
        return;
    }
    if (strcmp(up, "MODE") == 0) {
        /* MODE 1  640x480, one bit    MODE 2  320x240, 16 colours
           MODE 3  640x480, 16 colours, a PC's only
           The PicoMite VGA and HDMI numbering; the runtime maps it
           onto the kernel's own. */
        struct val n;
        cv.i++;
        n = expr();
        emit(sfmt("mm_mode(%s);", as_int(n)));
        return;
    }
    if (strcmp(up, "FRAMEBUFFER") == 0) {
        /* FRAMEBUFFER CREATE [2] | LAYER [TOP] [c] | CLOSE [F|L|2|T] |
                       WRITE N|F|L|2|T | COPY s, d [, B] |
                       MERGE [c] [, B] | WAIT | WARPH | WARPV | AFFINE | SPAN

           MMBasic's cmd_framebuffer, the VGA and HDMI PicoMite's.  Its
           off-screen buffers: F and 2, and the layers L and T, which
           that firmware's scanout shows over the screen, T over L, each
           skipping its own transparent colour.  On the board L is an
           off-screen buffer and the screen shows nothing but N (its SRAM
           has no room for a scanout layer, PC3-LAYER-MERGE.md), and 2
           and T are refused; pc3host has all four and shows L and T as
           the firmware does (display.h).

           MERGE puts 2 over F, as the firmware does - or, with no 2,
           the layer over F: MMBasic's TFT model, a PicoMite driving an
           ILI9341, which every PC3 program before 2 used.

           A mode change discards the buffers, both here and in the
           kernel, so CREATE belongs after MODE - which is also where
           MMBasic wants it, setmode() closing every buffer. */
        cv.i++;
        if (accept_kw("CREATE")) {
            /* CREATE 2: the 2 is a number to the lexer */
            struct tok *t = peek(0);

            if (t != NULL && t->kind == T_NUM && strcmp(t->text, "2") == 0
                && strcmp(t->up, "I") == 0) {
                cv.i++;
                emit("mm_fb_create(3);");
            } else
                emit("mm_fb_create(1);");
            return;
        }
        if (accept_kw("LAYER")) {
            /* FRAMEBUFFER LAYER [TOP] [transparent] - the optional
               colour (0-15, default 0) is the layer's transparent
               index, which the runtime keeps: the live layer is drawn
               through it, and a MERGE of the layer that names none uses
               it (transparentlow/high in the firmware). */
            int which = accept_kw("TOP") ? 4 : 2;
            const char *c = "0";

            if (!stmt_end())
                c = as_int(expr());
            emit(sfmt("mm_fb_layer(%d, %s);", which, c));
            return;
        }
        if (accept_kw("CLOSE")) {
            /* CLOSE F, L, 2 or T closes that one; a bare CLOSE (or one
               naming N) closes them all, as closeframebuffer('A') does */
            const char *which = "0";

            if (!stmt_end())
                which = fb_buf();
            emit(sfmt("mm_fb_close(%s);", which));
            return;
        }
        if (accept_kw("MERGE")) {
            /* FRAMEBUFFER MERGE [colour] [, B] - the transparent index,
               0 to 15: with a 2, 0 when left out, and B waits for the
               frame as the firmware's does; with only the layer, the
               layer's own index, and always at the top of the frame
               (mm_fb_merge2).  R and A ask for the merge to run on the
               other core, which the VGA and HDMI firmware does not do
               either, and are refused rather than quietly taken as B. */
            const char *c = "0";
            int flags = 0;

            if (!stmt_end()) {
                if (!is_op(",", 0)) {
                    c = as_int(expr());
                    flags |= 1;
                }
                if (accept_op(",")) {
                    if (!accept_kw("B"))
                        cv_err("FRAMEBUFFER MERGE takes only B here");
                    flags |= 2;
                }
            }
            emit(sfmt("mm_fb_merge2(%s, %d);", c, flags));
            return;
        }
        if (accept_kw("WRITE")) {
            emit(sfmt("mm_fb_write(%s);", fb_buf()));
            return;
        }
        if (accept_kw("COPY")) {
            const char *s, *d;
            int b = 0;
            s = fb_buf();
            expect_op(",");
            d = fb_buf();
            if (accept_op(",")) {
                if (!accept_kw("B"))
                    cv_err("FRAMEBUFFER COPY takes only B here");
                b = 1;
            }
            emit(sfmt("mm_fb_copy(%s, %s, %d);", s, d, b));
            return;
        }
        if (accept_kw("WAIT")) {
            emit("mm_fb_wait();");
            return;
        }
        if (is_kw("WARPH", 0) || is_kw("WARPV", 0)) {
            /* FRAMEBUFFER WARPH from, to, xoff%() [, step] [, first]
                         [, phase] [, edge] [, transparent] [, rows%()]
               FRAMEBUFFER WARPV from, to, yoff%() [, step] [, first]
                         [, phase] [, edge] [, transparent]

               MMBasic V8's raster commands (the PicoMite's Warp.c):
               each row (WARPH) or column (WARPV) of one buffer copied
               to another, moved by its band's offset.  The arguments
               are checked when the line runs, in MMBasic's order, so a
               short or long list is a late "Invalid syntax" as
               getcsargs' count is there. */
            int vert = is_kw("WARPV", 0), has;
            const char *s, *d, *a, *ra, *o[6];

            cv.i++;
            s = fb_buf();
            if (!accept_op(","))
                cv_late("Invalid syntax");
            d = fb_buf();
            if (!accept_op(","))
                cv_late("Invalid syntax");
            a = warp_array();
            has = warp_opts(vert ? 5 : 6, vert ? -1 : 5, o, &ra);
            emit(sfmt("mm_fb_warp(%d, %s, %s, %s, %s, %s, %s, %s, %s, %s, "
                      "%d, %d);", vert, s, d, a, ra, o[0], o[1], o[2], o[3],
                      o[4], has, cv.opt_base));
            return;
        }
        if (accept_kw("AFFINE")) {
            /* FRAMEBUFFER AFFINE from, to, u%(), v%(), du%(), dv%()
                         [, step] [, first] [, left] [, width] [, edge]
                         [, transparent]
               each row read from the source along a straight line */
            const char *s, *d, *a[4], *ra, *o[6];
            int k, has;

            s = fb_buf();
            if (!accept_op(","))
                cv_late("Invalid syntax");
            d = fb_buf();
            for (k = 0; k < 4; k++) {
                if (!accept_op(","))
                    cv_late("Invalid syntax");
                a[k] = warp_array();
            }
            has = warp_opts(6, -1, o, &ra);
            emit(sfmt("mm_fb_affine(%s, %s, %s, %s, %s, %s, %s, %s, %s, %s, "
                      "%s, %s, %d);", s, d, a[0], a[1], a[2], a[3], o[0],
                      o[1], o[2], o[3], o[4], o[5], has));
            return;
        }
        if (accept_kw("SPAN")) {
            /* FRAMEBUFFER SPAN from, to, left%(), right%() [, step]
                       [, first] [, fill] [, transparent] [, outside]
               each row copied only between its band's two columns */
            const char *s, *d, *a[2], *ra, *o[6];
            int k, has;

            s = fb_buf();
            if (!accept_op(","))
                cv_late("Invalid syntax");
            d = fb_buf();
            for (k = 0; k < 2; k++) {
                if (!accept_op(","))
                    cv_late("Invalid syntax");
                a[k] = warp_array();
            }
            has = warp_opts(5, -1, o, &ra);
            emit(sfmt("mm_fb_span(%s, %s, %s, %s, %s, %s, %s, %s, %s, %d);",
                      s, d, a[0], a[1], o[0], o[1], o[2], o[3], o[4], has));
            return;
        }
        cv_err("only FRAMEBUFFER CREATE, LAYER, CLOSE, WRITE, COPY, "
               "MERGE, WAIT, WARPH, WARPV, AFFINE and SPAN are translated");
    }
    if ((strcmp(up, "LOAD") == 0 || strcmp(up, "SAVE") == 0)
        && is_kw("DATA", 1)) {
        /* LOAD DATA f$, addr      every byte of the file into memory
           SAVE DATA f$, addr, n   n bytes of memory out to the file

           FileIO.c's cmd_load and cmd_save.  The address is a machine
           address, as POKE's is: PEEK(VARADDR a()) names an array's
           storage, so a table of weights goes in in one statement. */
        struct val f;
        const char *a, *n = NULL;
        cv.i += 2;
        f = expr();
        if (f.ty != TY_S)
            cv_err("%s DATA needs a file name string", up);
        /* getcsargs' count is checked when the line runs: two arguments
           for LOAD DATA, three for SAVE DATA, and anything else "Invalid
           syntax" there - not a tail dropped (FUZIX #39) */
        if (!accept_op(","))
            cv_late("Invalid syntax");
        a = as_int(expr());
        if (strcmp(up, "SAVE") == 0) {
            if (!accept_op(","))
                cv_late("Invalid syntax");
            n = as_int(expr());
        }
        if (!stmt_end())
            cv_late("Invalid syntax");
        if (strcmp(up, "LOAD") == 0)
            emit(sfmt("mm_load_data(%s, %s);", f.code, a));
        else
            emit(sfmt("mm_save_data(%s, %s, %s);", f.code, a, n));
        return;
    }
    /* SAVE COMPRESSED IMAGE is SAVE IMAGE (PicoMite 2abbb53: one command
       there since SAVE IMAGE compresses when it can) */
    int save_cimg = strcmp(up, "SAVE") == 0 && is_kw("COMPRESSED", 1)
                    && is_kw("IMAGE", 2);
    /* SAVE PNG is saveimage -p (PicoMite ec6fd02: SAVE IMAGE's
       arguments, written as an 8-bit RGB PNG) */
    int save_png = strcmp(up, "SAVE") == 0 && is_kw("PNG", 1);
    if (strcmp(up, "SYSTEM") == 0 || load_prog(up) != NULL || save_cimg
        || save_png || (strcmp(up, "SAVE") == 0 && is_kw("IMAGE", 1))) {
        /* SYSTEM prog$ [, arg ...]        run a program and wait
           SAVE IMAGE f$ [, x, y, w, h]    both are programs
           SAVE PNG   f$ [, x, y, w, h]
           LOAD IMAGE f$ [, x, y]
           LOAD BMP   f$ [, x, y]          the reference's own synonym
           LOAD JPG   f$ [, x, y [, mode [, xi, yi [, scale]]]]
           LOAD PNG   f$ [, x, y [, transparent [, cutoff]]]

           An argv, not a command line: nothing to quote and no shell
           in the middle.  MMBasic has no SYSTEM - it is firmware with
           nothing to run - so that spelling is ours, but SAVE IMAGE
           and the LOAD family are the interpreter's own and are simply
           handed to /usr/bin/saveimage, /usr/bin/loadimage and
           /usr/bin/loadjpg and /usr/bin/loadpng.

           LOAD JPG's arguments are passed straight through in the
           reference's order - x, y, dither mode, image offsets, scale -
           so a program written for a PicoMite needs no edit.  The mode
           is parsed and ignored there, as it is in loadimage: see the
           note in loadjpg.c about dithering. */
        const char *prog = NULL;
        int first = 1;

        if (strcmp(up, "SYSTEM") == 0) {
            cv.i++;
        } else {
            /* BEFORE the tokens are consumed: load_prog looks ahead
               one token, and cv.i += 2 eats the very keyword it reads. */
            prog = (strcmp(up, "SAVE") == 0) ? "saveimage" : load_prog(up);
            cv.i += save_cimg ? 3 : 2;
        }
        emit("mm_run_begin();");
        if (prog != NULL)
            emit(sfmt("mm_run_arg(%s);", c_string_literal(prog)));
        if (save_png)
            emit(sfmt("mm_run_arg(%s);", c_string_literal("-p")));
        for (;;) {
            struct val v;
            if (!first && !accept_op(","))
                break;
            if (!first && (is_op(",", 0) || stmt_end())) {
                /* a blank argument, as MMBasic lets any optional one
                   be: the program gets an empty string, which the
                   loaders read as "the default" */
                emit(sfmt("mm_run_arg(%s);", c_string_literal("")));
                continue;
            }
            v = expr();
            if (v.ty == TY_S)
                emit(sfmt("mm_run_arg(%s);", v.code));
            else if (v.ty == TY_I)
                emit(sfmt("mm_run_arg_i(%s);", v.code));
            else
                emit(sfmt("mm_run_arg_f(%s);", v.code));
            first = 0;
        }
        emit("mm_run_exec();");
        return;
    }
    if (strcmp(up, "SPRITE") == 0) {
        /* The SPRITE family (graphics/Sprite.c), engine in
           mmb_sprite.h on the BLIT row workhorses.  LOADPNG and
           LOADBMP both translate: the decoding is another program's,
           and the sprite comes back down a pipe. */

        cv.uses_sprite = 1;
        cv.uses_blit = 1;
        if (is_kw("MEMORY", 1) || is_kw("COMPRESSED", 1)) {
            /* On an LCD PicoMite SPRITE and BLIT are one command
               (V5.08.00's blitother serves both spellings), so the
               memory forms are BLIT MEMORY under another name. */
            do_blit_memform();
            return;
        }
        if (is_kw("LOADPNG", 1)) {
            /* SPRITE LOADPNG [#]n, f$ [, transparent [, cutoff
                   [, x [, y [, w [, h]]]]]]

               The decoding is /usr/bin/loadpng's, in another process,
               and the sprite comes back down a pipe - see mms_loadpng.
               transparent carries MMBasic's sign trick (-n = substitute
               n for opaque black) and is passed through untouched;
               cutoff defaults to 30 here, not LOAD PNG's 20, as in the
               reference.  x, y, w and h are the part of the image to
               load (PicoMite 4d91e6c), as SPRITE LOADBMP's; any may be
               left blank. */
            const char *n, *f;
            const char *opt[6] = { "0LL", "30LL", "0LL", "0LL", "-1LL",
                                   "-1LL" };
            int k = 0;

            cv.i += 2;
            accept_op("#");
            n = as_int(expr());
            expect_op(",");
            f = as_str(expr());
            while (k < 6 && accept_op(",")) {
                if (!is_op(",", 0) && !stmt_end())
                    opt[k] = as_int(expr());
                k++;
            }
            emit(sfmt("mms_loadpng(%s, %s, %s, %s, %s, %s, %s, %s);", n, f,
                      opt[0], opt[1], opt[2], opt[3], opt[4], opt[5]));
            return;
        }
        if (is_kw("LOADBMP", 1)) {
            /* SPRITE LOADBMP [#]n, f$ [, x [, y [, w [, h]]]]

               The decoding is /usr/bin/loadimage's, in another process,
               and the sprite comes back down a pipe - see mms_loadbmp.
               The four optional arguments are the reference's window
               into the image: where to start, and how much.  Each may
               be left blank, as the reference's *argv[4] test allows,
               and -1 is how the loader is told "all of it from there". */
            const char *n, *f;
            const char *opt[4] = { "0LL", "0LL", "-1LL", "-1LL" };
            int k;

            cv.i += 2;
            accept_op("#");
            n = as_int(expr());
            expect_op(",");
            f = as_str(expr());
            for (k = 0; k < 4 && accept_op(","); k++)
                if (!is_op(",", 0) && !stmt_end())
                    opt[k] = as_int(expr());
            emit(sfmt("mms_loadbmp(%s, %s, %s, %s, %s, %s);",
                      n, f, opt[0], opt[1], opt[2], opt[3]));
            return;
        }
        if (is_kw("SHOW", 1)) {
            const char *n, *x, *y, *layer;
            const char *flags = "0LL", *ontop = "0LL";
            const char *safe = is_kw("SAFE", 2) ? "1LL" : "0LL";

            cv.i += (safe[0] == '1') ? 3 : 2;
            accept_op("#");
            n = as_int(expr());
            expect_op(",");
            x = as_int(expr());
            expect_op(",");
            y = as_int(expr());
            expect_op(",");
            layer = as_int(expr());
            if (accept_op(",")) {
                if (!is_op(",", 0))
                    flags = as_int(expr());
                if (safe[0] == '1' && accept_op(","))
                    ontop = as_int(expr());
            }
            emit(sfmt("mms_show(%s, %s, %s, %s, %s, %s, %s);",
                      n, x, y, layer, flags, safe, ontop));
            return;
        }
        if (is_kw("HIDE", 1)) {
            const char *n, *safe;

            if (is_kw("ALL", 2)) {
                cv.i += 3;
                emit("mms_hide_all();");
                return;
            }
            safe = is_kw("SAFE", 2) ? "1LL" : "0LL";
            cv.i += (safe[0] == '1') ? 3 : 2;
            accept_op("#");
            n = as_int(expr());
            emit(sfmt("mms_hide(%s, %s);", n, safe));
            return;
        }
        if (is_kw("RESTORE", 1)) {
            cv.i += 2;
            emit("mms_restore();");
            return;
        }
        if (is_kw("MOVE", 1)) {
            cv.i += 2;
            emit("mms_move();");
            return;
        }
        if (is_kw("WRITE", 1)) {
            const char *n, *x, *y;
            const char *flags = "4LL";

            cv.i += 2;
            accept_op("#");
            n = as_int(expr());
            expect_op(",");
            x = as_int(expr());
            expect_op(",");
            y = as_int(expr());
            if (accept_op(","))
                flags = as_int(expr());
            emit(sfmt("mms_write(%s, %s, %s, %s);", n, x, y, flags));
            return;
        }
        if (is_kw("READ", 1)) {
            const char *n, *x, *y, *w, *h;

            cv.i += 2;
            accept_op("#");
            n = as_int(expr());
            expect_op(",");
            x = as_int(expr());
            expect_op(",");
            y = as_int(expr());
            expect_op(",");
            w = as_int(expr());
            expect_op(",");
            h = as_int(expr());
            emit(sfmt("mms_read(%s, %s, %s, %s, %s);", n, x, y, w, h));
            return;
        }
        if (is_kw("NEXT", 1)) {
            const char *n, *x, *y;

            cv.i += 2;
            accept_op("#");
            n = as_int(expr());
            expect_op(",");
            x = as_int(expr());
            expect_op(",");
            y = as_int(expr());
            emit(sfmt("mms_next(%s, %s, %s);", n, x, y));
            return;
        }
        if (is_kw("COPY", 1)) {
            const char *n, *first, *cnt;

            cv.i += 2;
            accept_op("#");
            n = as_int(expr());
            expect_op(",");
            accept_op("#");
            first = as_int(expr());
            expect_op(",");
            cnt = as_int(expr());
            emit(sfmt("mms_copy(%s, %s, %s);", n, first, cnt));
            return;
        }
        if (is_kw("SWAP", 1)) {
            const char *n, *rn;
            const char *flags = "0LL";

            cv.i += 2;
            accept_op("#");
            n = as_int(expr());
            expect_op(",");
            accept_op("#");
            rn = as_int(expr());
            if (accept_op(","))
                flags = as_int(expr());
            emit(sfmt("mms_swap(%s, %s, %s);", n, rn, flags));
            return;
        }
        if (is_kw("CLOSE", 1)) {
            const char *n;

            if (is_kw("ALL", 2)) {
                cv.i += 3;
                emit("mms_close_all();");
                return;
            }
            cv.i += 2;
            accept_op("#");
            n = as_int(expr());
            emit(sfmt("mms_close(%s);", n));
            return;
        }
        if (is_kw("LOADARRAY", 1)) {
            /* LOADARRAY [#]n, w, h, array() - RGB888 colours,
               reduced by RGB121 bit extraction as the reference
               does.  An integer array; the reference also takes
               float, which nothing has needed yet. */
            const char *n, *w, *h;
            struct sym *sym;
            struct flat fl;

            cv.i += 2;
            accept_op("#");
            n = as_int(expr());
            expect_op(",");
            w = as_int(expr());
            expect_op(",");
            h = as_int(expr());
            expect_op(",");
            sym = arrayref(1);
            if (sym->ty != TY_I)
                cv_err("SPRITE LOADARRAY wants an integer array");
            /* ONE OR TWO dimensions.  MMBasic takes only one -
               parsenumberarray with a dimension count of 1, and
               "Argument 4 must be a 1D numerical array" otherwise - and
               reads it as w*h pixels in sequence, which is what the 1-D
               form does here too.

               The 2-D form is ours, and it costs no code: the first
               BASIC subscript is the adjacent one, so DIM s(w-1,h-1)
               walked flat IS the raster, row by row, with s(x, y) the
               pixel a program would expect at x, y. */
            if (!(sym->is_param || sym->dynamic) && sym->ndims > 2)
                cv_err("SPRITE LOADARRAY wants a one- or "
                       "two-dimensional array");
            fl = array_flat(sym);
            emit(sfmt("mms_loadarray(%s, %s, %s, %s, %s);",
                      n, w, h, fl.ptr, fl.cnt));
            return;
        }
        if (is_kw("LOAD", 1)) {
            /* LOAD file$ [,startsprite [,mode]] - bare commas
               allowed, as the reference's *argv[2] test allows. */
            const char *start = "1LL", *mode = "0LL";
            struct val v;

            cv.i += 2;
            v = expr();
            if (v.ty != TY_S)
                cv_err("SPRITE LOAD wants a file name");
            if (accept_op(",")) {
                if (!is_op(",", 0))
                    start = as_int(expr());
                if (accept_op(","))
                    mode = as_int(expr());
            }
            emit(sfmt("mms_load(%s, %s, %s);", v.code, start, mode));
            return;
        }
        if (is_kw("STATIC", 1)) {
            const char *n, *x, *y, *w, *h;

            if (is_kw("CLEAR", 2)) {
                cv.i += 3;
                emit("mms_static_clear();");
                return;
            }
            cv.i += 2;
            accept_op("#");
            n = as_int(expr());
            expect_op(",");
            if (is_kw("OFF", 0)) {
                cv.i += 1;
                emit(sfmt("mms_static(%s, 0, 0, 0, 0, 1);", n));
                return;
            }
            x = as_int(expr());
            expect_op(",");
            y = as_int(expr());
            expect_op(",");
            w = as_int(expr());
            expect_op(",");
            h = as_int(expr());
            emit(sfmt("mms_static(%s, %s, %s, %s, %s, 0);",
                      n, x, y, w, h));
            return;
        }
        if (is_kw("SCROLL", 1)) {
            /* SCROLL x, y [,colour] - the default is the reference's
               -2: wrap the departing band round. */
            const char *x, *y;
            const char *blank = "-2LL";

            cv.i += 2;
            x = as_int(expr());
            expect_op(",");
            y = as_int(expr());
            if (accept_op(","))
                blank = as_int(expr());
            emit(sfmt("mms_scroll(%s, %s, %s);", x, y, blank));
            return;
        }
        if (is_kw("SET", 1) && is_kw("TRANSPARENT", 2)) {
            const char *c;

            cv.i += 3;
            c = as_int(expr());
            emit(sfmt("mms_set_transparent(%s);", c));
            return;
        }
        if (is_kw("INTERRUPT", 1)) {
            cv.i += 2;
            cv.uses_interrupts = 1;
            emit(sfmt("mmi_sprite_int(%s);", int_handler()));
            return;
        }
        if (is_kw("NOINTERRUPT", 1)) {
            cv.i += 2;
            cv.uses_interrupts = 1;
            emit("mmi_sprite_noint();");
            return;
        }
        if (is_kw("STINTERRUPT", 1)) {
            cv.i += 2;
            cv.uses_interrupts = 1;
            emit(sfmt("mmi_st_int(%s);", int_handler()));
            return;
        }
        if (is_kw("NOSTINTERRUPT", 1)) {
            cv.i += 2;
            cv.uses_interrupts = 1;
            emit("mmi_st_noint();");
            return;
        }
        cv_err("unknown SPRITE form");
    }
    if (strcmp(up, "TILEMAP") == 0) {
        /* The TILEMAP family (graphics/TileMap.c), engine in
           mmb_tilemap.h: a tileset in a flash slot, a map out of
           DATA, and its own sprites.  See do_tilemap. */
        do_tilemap();
        return;
    }
    if (strcmp(up, "DRAW3D") == 0) {
        /* The 3D engine (graphics/Draw3D.c), whole, in mmb_draw3d.h.
           See do_draw3d. */
        cv.i++;
        do_draw3d();
        return;
    }
    if (strcmp(up, "BLIT") == 0) {
        /* BLIT READ [#]n, x, y, w, h        screen -> buffer 1-64
           BLIT WRITE [#]n, x, y [, mode]    buffer -> screen, mode 0-7
           BLIT CLOSE [#]n                   free the buffer
           BLIT x1, y1, x2, y2, w, h         screen -> screen copy
           BLIT COMPRESSED addr, x, y [, t]  RLE 4bpp image from memory
           BLIT MEMORY addr, x, y [, t]      packed 4bpp, RLE if the
                                             size words carry the top bit

           BLIT FRAMEBUFFER s, d, x1, y1, x2, y2, w, h [, t]
                                             rectangle between N/F/L
           BLIT FLASH n, d, x1, y1, x2, y2, w, h [, t]
                                             image out of a slot

           cmd_blit (graphics/Blit.c), engine in mmb_blit.h.  WRITE's
           mode argument is optional WITHOUT the bare-comma licence the
           drawing commands have: the reference takes 5 or 7 arguments
           and nothing between (argc==6 is a syntax error).  The
           transparent colour is -1 (none) to 15, checked at run time
           as the reference's getint does.

           BLIT LOAD / LOADBMP [#]n, f$ [, x [, y [, w [, h]]]]
                                               a BMP into a buffer

           BLIT RESIZE s, d, sx, sy, sw, sh, dx, dy, dw, dh [, t]
                                               a rectangle of N/F/L/2/T
                                               stretched onto another

           Not translated: the LCD-only MERGE and RGB332-only MEMORY332,
           which do not apply to these screen modes at all. */
        static const char *const noblit[] = {
            "MERGE", "MEMORY332", NULL
        };
        int bi;

        cv.uses_blit = 1;
        if (is_kw("READ", 1)) {
            const char *n, *x, *y, *w, *h;
            cv.i += 2;
            accept_op("#");
            n = as_int(expr());
            expect_op(",");
            x = as_int(expr());
            expect_op(",");
            y = as_int(expr());
            expect_op(",");
            w = as_int(expr());
            expect_op(",");
            h = as_int(expr());
            emit(sfmt("mmb_blit_read(%s, %s, %s, %s, %s);",
                      n, x, y, w, h));
            return;
        }
        if (is_kw("LOADBMP", 1) || is_kw("LOAD", 1)) {
            /* BLIT LOAD [#]n, f$ [, x [, y [, w [, h]]]]

               The reference takes both spellings for the one command
               (cmd_blit tries LOADBMP, then LOAD).  It is SPRITE
               LOADBMP filling a blit buffer instead of a sprite - the
               same loadimage -s down a pipe, see mmb_blit_loadbmp -
               and the four optional arguments are the same window into
               the image, each of which may be left blank. */
            const char *n, *f;
            const char *opt[4] = { "0LL", "0LL", "-1LL", "-1LL" };
            int k;

            cv.i += 2;
            accept_op("#");
            n = as_int(expr());
            expect_op(",");
            f = as_str(expr());
            for (k = 0; k < 4 && accept_op(","); k++)
                if (!is_op(",", 0) && !stmt_end())
                    opt[k] = as_int(expr());
            emit(sfmt("mmb_blit_loadbmp(%s, %s, %s, %s, %s, %s);",
                      n, f, opt[0], opt[1], opt[2], opt[3]));
            return;
        }
        if (is_kw("WRITE", 1)) {
            const char *n, *x, *y;
            const char *mode = "0LL";
            cv.i += 2;
            accept_op("#");
            n = as_int(expr());
            expect_op(",");
            x = as_int(expr());
            expect_op(",");
            y = as_int(expr());
            if (accept_op(","))
                mode = as_int(expr());
            emit(sfmt("mmb_blit_write(%s, %s, %s, %s);", n, x, y, mode));
            return;
        }
        if (is_kw("CLOSE", 1)) {
            const char *n;
            cv.i += 2;
            accept_op("#");
            n = as_int(expr());
            emit(sfmt("mmb_blit_close(%s);", n));
            return;
        }
        if (is_kw("COMPRESSED", 1) || is_kw("MEMORY", 1)) {
            do_blit_memform();
            return;
        }
        if (is_kw("FRAMEBUFFER", 1) || is_kw("FLASH", 1)) {
            const char *src, *dst;
            const char *args[6];
            const char *blank = "-1LL";
            int is_flash = is_kw("FLASH", 1);
            int ai;

            cv.i += 2;
            if (is_flash) {
                cv.uses_flash = 1;
                src = as_int(expr());
                expect_op(",");
            } else {
                src = fb_buf();
                expect_op(",");
            }
            dst = fb_buf();
            for (ai = 0; ai < 6; ai++) {
                expect_op(",");
                args[ai] = as_int(expr());
            }
            if (accept_op(","))
                blank = as_int(expr());
            emit(sfmt("mmb_blit_%s(%s, %s, %s, %s, %s, %s, %s, %s, %s);",
                      is_flash ? "flash" : "fb", src, dst,
                      args[0], args[1], args[2], args[3], args[4],
                      args[5], blank));
            return;
        }
        if (is_kw("RESIZE", 1)) {
            /* the reference's cmd_blit RESIZE (Blit.c, V8.00.00b3): 19
               or 21 arguments, the transparent colour -1 when left
               out; the kernel does the pixels (mm_blit_resize) */
            const char *src, *dst, *args[8];
            const char *blank = "-1LL";
            int ai;

            cv.i += 2;
            src = fb_buf();
            expect_op(",");
            dst = fb_buf();
            for (ai = 0; ai < 8; ai++) {
                expect_op(",");
                args[ai] = as_int(expr());
            }
            if (accept_op(","))
                blank = as_int(expr());
            emit(sfmt("mm_blit_resize(%s, %s, %s, %s, %s, %s, %s, %s, %s, "
                      "%s, %s);", src, dst, args[0], args[1], args[2],
                      args[3], args[4], args[5], args[6], args[7], blank));
            return;
        }
        for (bi = 0; noblit[bi]; bi++)
            if (is_kw(noblit[bi], 1))
                cv_err(sfmt("BLIT %s is not translated", noblit[bi]));
        {
            const char *x1, *y1, *x2, *y2, *w, *h;
            cv.i++;
            x1 = as_int(expr());
            expect_op(",");
            y1 = as_int(expr());
            expect_op(",");
            x2 = as_int(expr());
            expect_op(",");
            y2 = as_int(expr());
            expect_op(",");
            w = as_int(expr());
            expect_op(",");
            h = as_int(expr());
            emit(sfmt("mmb_blit_copy(%s, %s, %s, %s, %s, %s);",
                      x1, y1, x2, y2, w, h));
            return;
        }
    }
    if (strcmp(up, "FLASH") == 0) {
        /* FLASH DISK LOAD n, file$ [, O[VERWRITE]]
           FLASH ERASE n

           The image-slot half of MMBasic's FLASH command
           (FileIO.c:1232, :1039), against the pseudo slots of
           mmb_flash.h.  The program-management half - SAVE, LOAD,
           RUN, CHAIN, LIST - manages BASIC programs in flash, a
           thing this machine does with a filesystem, so it is
           refused by name rather than absorbed. */
        cv.uses_flash = 1;
        if (is_kw("DISK", 1) && is_kw("LOAD", 2)) {
            const char *n;
            const char *ovr = "0LL";
            struct val v;

            cv.i += 3;
            n = as_int(expr());
            expect_op(",");
            v = expr();
            if (v.ty != TY_S)
                cv_err("FLASH DISK LOAD wants a file name");
            if (accept_op(",")) {
                if (accept_kw("O") || accept_kw("OVERWRITE"))
                    ovr = "1LL";
                else
                    cv_err("FLASH DISK LOAD takes only O here");
            }
            emit(sfmt("mmf_disk_load(%s, %s, %s);", v.code, n, ovr));
            return;
        }
        if (is_kw("ERASE", 1)) {
            const char *n;

            cv.i += 2;
            n = as_int(expr());
            emit(sfmt("mmf_erase(%s);", n));
            return;
        }
        if (is_kw("LOAD", 1) && is_kw("IMAGE", 2)) {
            /* FLASH LOAD IMAGE n, file$ [, O[VERWRITE]]

               A BMP decoded into the slot in the PicoMite's own
               layout (FileIO.c:1030), which is what TILEMAP CREATE
               and BLIT FLASH read.  The decoding is loadimage's, in
               another process, and the pixels come back down a
               pipe - see mmf_load_image. */
            const char *n;
            const char *ovr = "0LL";
            struct val v;

            cv.i += 3;
            n = as_int(expr());
            expect_op(",");
            v = expr();
            if (v.ty != TY_S)
                cv_err("FLASH LOAD IMAGE wants a file name");
            if (accept_op(",")) {
                if (accept_kw("O") || accept_kw("OVERWRITE"))
                    ovr = "1LL";
                else
                    cv_err("FLASH LOAD IMAGE takes only O here");
            }
            emit(sfmt("mmf_load_image(%s, %s, %s);", v.code, n, ovr));
            return;
        }
        cv_err("only FLASH DISK LOAD, FLASH LOAD IMAGE and FLASH "
               "ERASE are translated");
    }
    if (strcmp(up, "PLAY") == 0) {
        /* PLAY MP3 f$          play a file, in the BACKGROUND
           PLAY VOLUME l [, r]  0-100, remembered for later PLAYs
           PLAY STOP            stop whatever is playing

           PLAY VOLUME keeps left and right apart, as Audio.c does.  The
           synthesiser plays the two as given; playmp3 and playmod have
           one gain, and are given the larger.

           MP3 does NOT wait.  playmp3 is a separate process feeding the
           kernel's ring, so the BASIC program carries on while the
           music plays - the thing MMBasic needs checkWAVinput() in its
           interpreter loop to manage, and which costs us nothing.  That
           also means mm_run_exec cannot be used: it waits. */
        /* STOP is first because MMBasic's cmd_play tests it first,
           before it even checks that audio is configured: stopping what
           is not playing is never an error.  It carries no volume, so
           it does not set uses_play - a program whose only PLAY is a
           STOP would then declare a variable it never reads. */
        if (is_kw("STOP", 1)) {
            cv.i += 2;
            emit("mm_play_stop();");
            return;
        }
        cv.uses_play = 1;
        if (is_kw("VOLUME", 1)) {
            /* PLAY VOLUME [left] [, right] - cmd_play's VOLUME arm: a
               level not given stays as it was, so PLAY VOLUME 50 is the
               LEFT channel alone, as on a PicoMite, and
               PLAY VOLUME , 50 the right. */
            struct val lv, rv;
            int which = 0;
            cv.i += 2;
            cv.uses_playvol = 1;
            memset(&lv, 0, sizeof lv);
            memset(&rv, 0, sizeof rv);
            if (!is_op(",", 0)) {
                lv = expr();
                if (lv.ty == TY_S)
                    cv_err("PLAY VOLUME wants a number");
                which |= 1;
            }
            if (accept_op(",")) {
                rv = expr();
                if (rv.ty == TY_S)
                    cv_err("PLAY VOLUME wants a number");
                which |= 2;
            }
            if (!which)
                cv_err("PLAY VOLUME wants a number");
            if (cv.uses_playd) {
                /* a running daemon hears the change at once */
                emit(sfmt("mmp_volume(%s, %s, %d);",
                          (which & 1) ? as_int(lv) : "0",
                          (which & 2) ? as_int(rv) : "0", which));
            } else {
                if (which & 1)
                    emit(sfmt("mm_play_left = (int)(%s);", lv.code));
                if (which & 2)
                    emit(sfmt("mm_play_right = (int)(%s);", rv.code));
                emit("mm_play_volume = mm_play_left > mm_play_right ? "
                     "mm_play_left : mm_play_right;");
                emit("if (mm_play_volume < 0) mm_play_volume = 0;");
                emit("if (mm_play_volume > 100) "
                     "mm_play_volume = 100;");
            }
            return;
        }
        if (is_kw("SOUND", 1)) {
            /* PLAY SOUND voice, channel, type [, freq [, vol]]
               channel: L R B M (M means both, as the reference
               takes it); type: O S Q T W P N - U (a user table) is
               not translated.  cmd_play at Audio.c:1946. */
            static const struct kwval chans[] = {
                { "L", 1 }, { "R", 2 }, { "B", 3 }, { "M", 3 },
                { NULL, 0 }
            };
            static const struct kwval types[] = {
                { "O", 0 }, { "S", 1 }, { "Q", 2 }, { "T", 3 },
                { "W", 4 }, { "P", 5 }, { "N", 6 }, { NULL, 0 }
            };
            const char *n, *sides, *ty;
            const char *freq = "10.0", *vol = "25LL";

            cv.uses_playd = 1;
            cv.i += 2;
            n = as_int(expr());
            expect_op(",");
            /* Both of these are a bare letter, a quoted one or a
               string the program works out - MMBasic's cmd_play takes
               all three, and picofrog writes them quoted and in lower
               case. */
            sides = kw_or_str(chans, "mmp_side",
                              "PLAY SOUND wants a channel: L, R, B or M");
            expect_op(",");
            if (is_kw("U", 0))
                cv_err("PLAY SOUND type U is not translated");
            ty = kw_or_str(types, "mmp_type",
                           "PLAY SOUND wants a type: O S Q T W P or N");
            if (accept_op(",")) {
                if (!is_op(",", 0))
                    freq = as_flt(expr());
                if (accept_op(","))
                    vol = as_int(expr());
            }
            emit(sfmt("mmp_sound(%s, %s, %s, %s, %s);",
                      n, sides, ty, freq, vol));
            return;
        }
        if (is_kw("TONE", 1)) {
            /* PLAY TONE left, right [, dur_ms [, interrupt]] - no
               duration means until PLAY STOP; the completion
               interrupt is a deadline here, not an IPC. */
            const char *fl, *fr;
            const char *dur = "0.0", *fn = NULL;

            cv.uses_playd = 1;
            cv.i += 2;
            fl = as_flt(expr());
            expect_op(",");
            fr = as_flt(expr());
            if (accept_op(",")) {
                if (!is_op(",", 0))
                    dur = as_flt(expr());
                if (accept_op(",")) {
                    cv.uses_interrupts = 1;
                    fn = int_handler();
                }
            }
            if (fn != NULL) {
                emit(sfmt("mmi_tone_int(%s);", fn));
                emit(sfmt("mmp_tone(%s, %s, %s, 1);", fl, fr, dur));
            } else {
                emit(sfmt("mmp_tone(%s, %s, %s, 0);", fl, fr, dur));
            }
            return;
        }
        if (is_kw("MODFILE", 1)) {
            /* PLAY MODFILE f$ [, interrupt] - with an interrupt the
               song plays once and the player's exit fires it; without
               one it loops until PLAY STOP. */
            const char *fn = NULL;
            struct val v;

            cv.uses_playd = 1;
            cv.i += 2;
            v = expr();
            if (v.ty != TY_S)
                cv_err("PLAY MODFILE wants a file name");
            if (accept_op(",")) {
                cv.uses_interrupts = 1;
                fn = int_handler();
            }
            if (fn != NULL) {
                emit(sfmt("mmi_mod_int(%s);", fn));
                emit(sfmt("mmp_modfile(%s, 1);", v.code));
            } else {
                emit(sfmt("mmp_modfile(%s, 0);", v.code));
            }
            return;
        }
        if (is_kw("MODSAMPLE", 1)) {
            /* PLAY MODSAMPLE sample, channel [, volume] [, rate]
               [, pan] [, LOOP] - a request to the RUNNING player to
               mix a sample the file already holds over the music;
               CHANGE channel [, volume] [, rate] [, pan] and STOP
               [channel], as V8.00.00b2's ModSampleCommand.  Any
               argument after the channel may be left empty, and LOOP
               may end the list after any of them. */
            const char *sm = NULL, *ch;
            const char *v[3] = { "64LL", "16000LL", "0LL" };
            int change, has = 0, loop = 0, k = 0;

            cv.uses_playd = 1;
            cv.i += 2;
            if (is_kw("STOP", 0)) {
                cv.i++;
                ch = "0LL";
                if (!stmt_end())
                    ch = as_int(expr());
                emit(sfmt("mmp_modstop(%s);", ch));
                return;
            }
            change = is_kw("CHANGE", 0);
            if (change) {
                cv.i++;
            } else {
                sm = as_int(expr());
                expect_op(",");
            }
            ch = as_int(expr());
            while (accept_op(",")) {
                if (!change && is_kw("LOOP", 0)) {
                    cv.i++;
                    loop = 1;
                    break;
                }
                if (k == 3)
                    cv_err("PLAY MODSAMPLE has too many arguments");
                if (!(is_op(",", 0) || stmt_end())) {
                    v[k] = as_int(expr());
                    has |= 1 << k;
                }
                k++;
            }
            if (change)
                emit(sfmt("mmp_modchange(%s, %s, %s, %s, %d);",
                          ch, v[0], v[1], v[2], has));
            else
                emit(sfmt("mmp_modsample(%s, %s, %s, %s, %s, %d);",
                          sm, ch, v[0], v[1], v[2], loop));
            return;
        }
        /* MP3, WAV and FLAC are the same statement with a different
           program behind it: each spawns a one-shot player that holds
           the PCM stream for its own lifetime, so unlike SOUND and
           MODFILE there is no daemon to command and NO KIND to record -
           mmp_adopt says as much ("an MP3 player writes no kind file"),
           and PLAY STOP reaches all three the same way, by signalling
           whoever owns the stream. */
        {
            static const char *const files[3][2] = {
                { "MP3", "playmp3" },
                { "WAV", "playwav" },
                { "FLAC", "playflac" }
            };
            int k;

            for (k = 0; k < 3; k++) {
                if (is_kw(files[k][0], 1)) {
                    struct val v;
                    const char *fn = NULL;

                    cv.i += 2;
                    v = expr();
                    if (v.ty != TY_S)
                        cv_err(sfmt("PLAY %s wants a file name",
                                    files[k][0]));
                    /* ... and each takes a completion interrupt, as
                       MODFILE does.  It used to be DROPPED: the handler
                       was left for the statement parser to trip over and
                       the program played on with nothing armed. */
                    if (accept_op(",")) {
                        cv.uses_interrupts = 1;
                        fn = int_handler();
                    }
                    emit("mm_run_begin();");
                    emit(sfmt("mm_run_arg(%s);",
                              c_string_literal(files[k][1])));
                    emit(sfmt("mm_run_arg(%s);", v.code));
                    emit("mm_run_arg_i(mm_play_volume);");
                    emit("mm_play_start();");
                    if (fn != NULL)
                        /* after the spawn, so the watch starts with a
                           player to wait for */
                        emit(sfmt("mmi_play_int(%s);", fn));
                    return;
                }
            }
        }
        if (is_kw("BBC", 1)) {
            /* PLAY BBC SOUND channel, amplitude, pitch, duration and
               PLAY BBC ENVELOPE n, T, PI1, PI2, PI3, PN1, PN2, PN3, AA,
               AD, AS, AR, ALA, ALD - the BBC Micro's two, on the
               kernel's BBC synthesiser (Audio.c:1958-2038).  Every
               argument is required, as getcsargs' count makes it. */
            static const struct { const char *kw; int n; const char *fn; }
                bbc[2] = {
                    { "SOUND", 4, "mmp_bbc_sound" },
                    { "ENVELOPE", 14, "mmp_bbc_env" }
                };
            int k, j;

            for (k = 0; k < 2; k++) {
                if (is_kw(bbc[k].kw, 2)) {
                    char *args;

                    cv.uses_playd = 1;
                    cv.i += 3;
                    args = sstr(as_int(expr()));
                    for (j = 1; j < bbc[k].n; j++) {
                        expect_op(",");
                        args = sfmt("%s, %s", args, as_int(expr()));
                    }
                    emit(sfmt("%s(%s);", bbc[k].fn, args));
                    return;
                }
            }
            cv_err("PLAY BBC takes SOUND or ENVELOPE");
        }
        cv_err("only PLAY MP3, WAV, FLAC, MODFILE, MODSAMPLE, SOUND, TONE, "
               "BBC SOUND, BBC ENVELOPE, VOLUME and STOP are translated");
    }
    if (strcmp(up, "CIRCLE") == 0) {
        /* CIRCLE x, y, r [, lw [, aspect [, colour [, fill]]]]
           The geometry is mmb_gfx_circle.h's, not the runtime's.  MMBasic
           treats an omitted argument as the default, so a bare comma
           is legal in every position. */
        const char *x, *y, *r;
        const char *lw = "1LL", *asp = "1.0";
        const char *col = "MM_CUR", *fill = "MM_CUR";

        cv.i++;
        x = as_int(expr());
        expect_op(",");
        y = as_int(expr());
        expect_op(",");
        r = as_int(expr());
        if (accept_op(",")) {
            if (!is_op(",", 0))
                lw = as_int(expr());
            if (accept_op(",")) {
                if (!is_op(",", 0))
                    asp = as_flt(expr());
                if (accept_op(",")) {
                    if (!is_op(",", 0))
                        col = as_int(expr());
                    if (accept_op(","))
                        fill = as_int(expr());
                }
            }
        }
        cv.uses_circle = 1;
        emit(sfmt("mmg_circle(%s, %s, %s, %s, %s, %s, %s);",
                  x, y, r, lw, col, fill, asp));
        return;
    }
    if (strcmp(up, "BOX") == 0 || strcmp(up, "RBOX") == 0) {
        /* BOX  x, y, w, h [, lw     [, colour [, fill]]]
           RBOX x, y, w, h [, radius [, colour [, fill]]]

           cmd_box / cmd_rbox: width and height may be negative and the
           box is drawn the other way; the line width (or the corner
           radius) defaults to 1 (or 10); the colours default to the
           current foreground and to no fill.  A bare comma is legal in
           every optional position, as everywhere. */
        int is_rbox = (strcmp(up, "RBOX") == 0);
        const char *x, *y, *w, *h;
        const char *lw, *col = "MM_CUR", *fill = "MM_CUR";

        lw = is_rbox ? "10LL" : "1LL";
        cv.i++;
        x = as_int(expr());
        expect_op(",");
        y = as_int(expr());
        expect_op(",");
        w = as_int(expr());
        expect_op(",");
        h = as_int(expr());
        if (accept_op(",")) {
            if (!is_op(",", 0))
                lw = as_int(expr());
            if (accept_op(",")) {
                if (!is_op(",", 0))
                    col = as_int(expr());
                if (accept_op(","))
                    fill = as_int(expr());
            }
        }
        if (is_rbox) {
            cv.uses_rbox = 1;
            emit(sfmt("mmg_rbox(%s, %s, %s, %s, %s, %s, %s);",
                      x, y, w, h, lw, col, fill));
        } else {
            cv.uses_box = 1;
            emit(sfmt("mmg_box(%s, %s, %s, %s, %s, %s, %s);",
                      x, y, w, h, lw, col, fill));
        }
        return;
    }
    if (strcmp(up, "LIBRARY") == 0) {
        /* LIBRARY LOAD as the program's first statement is taken before
           any pass - library_splice, which leaves its line blank - so
           one that reaches here is somewhere else.  The rest of LIBRARY
           manages the firmware's flash copy of a library, which is not
           here. */
        if (is_kw("LOAD", 1))
            cv_err("LIBRARY LOAD must be the program's first statement");
        cv_err("only LIBRARY LOAD is translated, as the program's first "
               "statement");
    }
    if (strcmp(up, "GUI") == 0 && is_kw("BITMAP", 1)) {
        /* GUI BITMAP x, y, bits [,w] [,h] [,scale] [,c] [,bc]
         *
         * The one form of GUI that means anything here: the rest of
         * cmd_gui is touch-screen widgets, and this machine has no
         * touch hardware.  MMBasic's own defaults (Draw.c:449) are 8x8
         * at scale 1 in the current colours - note the SCALE default is
         * 1 and not the FONT scale, whatever the manual says; the code
         * never reads the font.
         *
         * `bits` may be a string or an integer, and the two are
         * different byte sources rather than the same one converted -
         * see mmb_gui.h. */
        const char *x, *y;
        const char *w = "8LL", *h = "8LL", *scale = "1LL";
        const char *fc = "mm_fg()", *bc = "mm_bg()";
        struct val v;
        int k;

        cv.i += 2;
        cv.uses_gui = 1;
        x = as_int(expr());
        expect_op(",");
        y = as_int(expr());
        expect_op(",");
        v = expr();
        for (k = 0; k < 5; k++) {
            const char *e;
            if (!accept_op(","))
                break;
            if (is_op(",", 0))
                continue;               /* a bare comma keeps the default */
            e = as_int(expr());
            if (k == 0) w = e;
            else if (k == 1) h = e;
            else if (k == 2) scale = e;
            else if (k == 3) fc = e;
            else bc = e;
        }
        if (v.ty == TY_S)
            emit(sfmt("mmg_gui_bitmap(%s, %s, (const unsigned char *)"
                      "mm_cstr(%s), mm_slen(%s), %s, %s, %s, %s, %s);",
                      x, y, v.code, v.code, w, h, scale, fc, bc));
        else if (v.ty == TY_I)
            emit(sfmt("mmg_gui_bitmap_i(%s, %s, %s, %s, %s, %s, %s, %s);",
                      x, y, v.code, w, h, scale, fc, bc));
        else
            cv_err("GUI BITMAP wants a string or an integer");
        return;
    }
    if (strcmp(up, "TRIANGLE") == 0) {
        /* TRIANGLE x1, y1, x2, y2, x3, y3 [, colour [, fill]]

           SAVE and RESTORE need the interpreter's blit buffers, so
           only the drawing form is translated.  The colour may be a
           bare comma, as everywhere. */
        const char *x1, *y1, *x2, *y2, *x3, *y3;
        const char *col = "MM_CUR", *fill = "MM_CUR";

        cv.i++;
        if (accept_kw("SAVE") || accept_kw("RESTORE")) {
            cv_err("only the drawing form of TRIANGLE is translated");
            return;
        }
        x1 = as_int(expr());
        expect_op(",");
        y1 = as_int(expr());
        expect_op(",");
        x2 = as_int(expr());
        expect_op(",");
        y2 = as_int(expr());
        expect_op(",");
        x3 = as_int(expr());
        expect_op(",");
        y3 = as_int(expr());
        if (accept_op(",")) {
            if (!is_op(",", 0))
                col = as_int(expr());
            if (accept_op(","))
                fill = as_int(expr());
        }
        cv.uses_triangle = 1;
        emit(sfmt("mmg_triangle(%s, %s, %s, %s, %s, %s, %s, %s);",
                  x1, y1, x2, y2, x3, y3, col, fill));
        return;
    }
    if (strcmp(up, "POLYGON") == 0) {
        /* POLYGON n, xarray(), yarray() [, bordercolour [, fillcolour]]

           Always closed - cmd_polygon passes close=1 to polygon(); the
           open form belongs to an internal GUI caller.  n == 0 means
           "as many as the array holds", which is MMBasic's xcount == 0.

           The multi-polygon form, where the first argument is an ARRAY
           of vertex counts and the coordinate arrays hold several
           shapes end to end, is refused by name rather than
           half-drawn. */
        struct sym *xsym, *ysym;
        struct flat xfl, yfl;
        const char *nverts, *col = "MM_CUR", *fill = "MM_CUR";
        const char *xfp, *xip, *yfp, *yip;
        const char *counts[2];

        cv.i++;
        if (is_array_arg()) {
            cv_err("the multi-polygon form of POLYGON (a vertex count "
                   "array) is not translated; pass a count and one "
                   "polygon's points");
            return;
        }
        nverts = as_int(expr());
        expect_op(",");
        xsym = arrayref(1);
        xfl = array_flat(xsym);
        expect_op(",");
        ysym = arrayref(1);
        yfl = array_flat(ysym);
        if (xsym->ty == TY_S)
            cv_err("POLYGON needs numeric coordinate arrays, and '%s' "
                   "is a string array", xsym->name);
        if (ysym->ty == TY_S)
            cv_err("POLYGON needs numeric coordinate arrays, and '%s' "
                   "is a string array", ysym->name);
        if (accept_op(",")) {
            if (!is_op(",", 0))
                col = as_int(expr());
            if (accept_op(","))
                fill = as_int(expr());
        }
        if (xsym->ty == TY_F) { xfp = xfl.ptr; xip = "NULL"; }
        else                  { xfp = "NULL"; xip = xfl.ptr; }
        if (ysym->ty == TY_F) { yfp = yfl.ptr; yip = "NULL"; }
        else                  { yfp = "NULL"; yip = yfl.ptr; }
        counts[0] = xfl.cnt;
        counts[1] = yfl.cnt;
        cv.uses_polygon = 1;
        emit(sfmt("mmg_polygon(%s, %s, %s, %s, %s, %s, %s, %s);",
                  xfp, xip, yfp, yip, nverts, shortest(counts, 2),
                  col, fill));
        return;
    }
    if (strcmp(up, "FILL") == 0) {
        /* FILL x, y, colour [, boundary]

           With a boundary the fill stops at that colour; without one
           it replaces the colour at the starting point.  MM_CUR
           carries "no boundary given" to the header, as everywhere. */
        const char *x, *y, *col, *bound = "MM_CUR";

        cv.i++;
        x = as_int(expr());
        expect_op(",");
        y = as_int(expr());
        expect_op(",");
        col = as_int(expr());
        if (accept_op(","))
            bound = as_int(expr());
        cv.uses_fill = 1;
        emit(sfmt("mmg_fill(%s, %s, %s, %s);", x, y, col, bound));
        return;
    }
    if (strcmp(up, "BEZIER") == 0) {
        /* BEZIER xarray(), yarray() [, n] [, colour]

           INTEGER arrays, which is MMBasic's own restriction -
           cmd_bezier reads them with parseintegerarray.  A float array
           is refused rather than converted, because it is a program
           that would only work here. */
        struct sym *xsym, *ysym;
        struct flat xfl, yfl;
        const char *npts = "0LL", *col = "MM_CUR";
        const char *counts[2];

        cv.i++;
        xsym = arrayref(1);
        xfl = array_flat(xsym);
        expect_op(",");
        ysym = arrayref(1);
        yfl = array_flat(ysym);
        if (xsym->ty != TY_I)
            cv_err("BEZIER needs INTEGER control point arrays, and '%s' "
                   "is not one", xsym->name);
        if (ysym->ty != TY_I)
            cv_err("BEZIER needs INTEGER control point arrays, and '%s' "
                   "is not one", ysym->name);
        if (accept_op(",")) {
            if (!is_op(",", 0))
                npts = as_int(expr());
            if (accept_op(","))
                col = as_int(expr());
        }
        counts[0] = xfl.cnt;
        counts[1] = yfl.cnt;
        cv.uses_bezier = 1;
        emit(sfmt("mmg_bezier(%s, %s, %s, %s, %s);",
                  xfl.ptr, yfl.ptr, npts, shortest(counts, 2), col));
        return;
    }
    if (strcmp(up, "ARC") == 0) {
        /* ARC x, y, r1 [, r2], rad1, rad2 [, colour]

           An omitted r2 - a bare comma - is a one pixel wide arc at
           r1, which cmd_arc expresses as r2 = r1, r1 - 1; MM_CUR
           carries the omission to the header.  The angles are
           MMBasic's compass degrees: 0 up, clockwise. */
        const char *x, *y, *r1, *a1, *a2;
        const char *r2 = "MM_CUR", *col = "MM_CUR";

        cv.i++;
        x = as_int(expr());
        expect_op(",");
        y = as_int(expr());
        expect_op(",");
        r1 = as_int(expr());
        expect_op(",");
        if (!is_op(",", 0))
            r2 = as_int(expr());
        expect_op(",");
        a1 = as_int(expr());
        expect_op(",");
        a2 = as_int(expr());
        if (accept_op(","))
            col = as_int(expr());
        cv.uses_arc = 1;
        emit(sfmt("mmg_arc(%s, %s, %s, %s, %s, %s, %s);",
                  x, y, r1, r2, a1, a2, col));
        return;
    }
    if (strcmp(up, "TEXT") == 0) {
        /* TEXT x, y, string$ [, alignment$] [, font] [, scale]
                              [, colour] [, background]

           Every argument after the string is optional and a bare comma
           is legal in any of them, as everywhere in MMBasic.  The two
           colours default to COLOUR's - resolved HERE, by emitting
           mm_fg()/mm_bg(), because -1 is a colour TEXT accepts
           (transparent paper) and so cannot double as the "none given"
           sentinel the other statements use. */
        const char *x, *y, *s;
        /* 0 for an omitted font or scale, NOT 1: the default is the
           CURRENT font and scale, which is what FONT set, and only the
           runtime knows them.  Draw.c:2133 cmd_text takes both from
           gui_font.  Emitting 1 here meant a program that said FONT 10
           and then drew with the plain four-argument TEXT - which is
           what MMBasic programs do - got font 1 every time, so an 8x8
           panel came out in 8x12 and overlapped, and DefineFont looked
           broken when it was not. */
        const char *just = "0", *font = "0LL", *scale = "0LL";
        const char *fc = "mm_fg()", *bc = "mm_bg()";

        cv.i++;
        x = as_int(expr());
        expect_op(",");
        y = as_int(expr());
        expect_op(",");
        s = as_str(expr());
        if (accept_op(",")) {
            if (!is_op(",", 0))
                just = just_arg();
            if (accept_op(",")) {
                if (!is_op(",", 0))
                    font = as_int(expr());
                if (accept_op(",")) {
                    if (!is_op(",", 0))
                        scale = as_int(expr());
                    if (accept_op(",")) {
                        if (!is_op(",", 0))
                            fc = as_int(expr());
                        if (accept_op(","))
                            bc = as_int(expr());
                    }
                }
            }
        }
        cv.uses_text = 1;
        emit(sfmt("mmg_text(%s, %s, %s, %s, %s, %s, %s, %s);",
                  x, y, s, just, font, scale, fc, bc));
        return;
    }
    if (strcmp(up, "RTC") == 0
        && (is_kw("GETREG", 1) || is_kw("SETREG", 1))) {
        /* RTC GETREG reg, var
           RTC SETREG reg, value

           MMBasic's own pair (I2C.c cmd_rtc), and the way an alarm is
           armed there - it has no alarm command.  Write the match time
           into 0x07-0x0A, then INTCN|A1IE into 0x0E, and the chip pulls
           GP32 low when the time comes. */
        int get;
        const char *reg;

        cv.i++;
        get = accept_kw("GETREG");
        if (!get)
            accept_kw("SETREG");
        reg = as_int(expr());
        expect_op(",");
        if (get) {
            const char *tgt = lvalue_from_here(0);
            emit(sfmt("%s = mm_rtcreg(%s, 0, 0);", tgt, reg));
        } else {
            emit(sfmt("mm_rtcreg(%s, %s, 1);", reg, as_int(expr())));
        }
        return;
    }
    if (strcmp(up, "WEB") == 0) {
        cv.i++;
        do_web();
        return;
    }
    if (strcmp(up, "WATCHDOG") == 0) {
        /* Accepted and DELIBERATELY a no-op (PLAN-web.md 12.2): the
         * RP2350 watchdog belongs to the kernel on a multi-process
         * machine, and restart-on-death is an rc loop here.  The
         * warning is the honesty. */
        cv.i++;
        cv_warn("WATCHDOG is accepted but does nothing here: "
                "the hardware watchdog belongs to the kernel; "
                "use an rc restart loop for wedge recovery");
        if (is_kw("OFF", 0))
            cv.i++;
        else if (!stmt_end())
            as_int(expr());
        return;
    }
    if (strcmp(up, "CPU") == 0) {
        /* CPU RESTART - the WebMite reboots; a process re-executes
         * itself (mm_restart execs argv[0]).  uses_cmdline so the
         * generated main binds argv and the name is known. */
        cv.i++;
        if (!is_kw("RESTART", 0))
            cv_err("only CPU RESTART is supported");
        cv.i++;
        cv.uses_cmdline = 1;
        emit("mm_restart();");
        return;
    }
    if (strcmp(up, "ONEWIRE") == 0) {
        cv.i++;
        do_onewire();
        return;
    }
    if (strcmp(up, "TEMPR") == 0 && is_kw("START", 1)) {
        /* TEMPR START pin [, precision [, timeout]] - begin a
           conversion and come back for it later.  The reading form is a
           function. */
        const char *pin, *prec = "1", *tmo = "-1";

        cv.i += 2;
        pin = as_int(expr());
        if (accept_op(",")) {
            if (!is_op(",", 0) && !stmt_end())
                prec = as_int(expr());
            if (accept_op(","))
                tmo = as_int(expr());
        }
        cv.uses_gpio = 1;
        cv.uses_onewire = 1;
        emit(sfmt("mmow_tempr_start(%s, %s, %s);", pin, prec, tmo));
        return;
    }
    if (strcmp(up, "SPI") == 0 && !is_op("(", 1)) {
        /* SPI( is the function - write a unit and read one back - and
           it is handled in the expression parser.  A statement starting
           with SPI is the command. */
        do_spi();
        return;
    }
    if (strcmp(up, "I2C2") == 0) {
        do_i2c2();
        return;
    }
    if (strcmp(up, "I2C") == 0) {
        do_i2c0();
        return;
    }
    if (strcmp(up, "SETTICK") == 0) {
        do_settick();
        return;
    }
    if (strcmp(up, "PWM") == 0) {
        /* PWM slice, frequency, duty1 [, duty2]
           PWM slice, OFF

           A SLICE, not a pin: one slice drives two pins, and SETPIN
           pin, PWM is what attaches a pin to it.  MMBasic is the same
           and for the same reason. */
        const char *sl, *freq, *d1, *d2, *have2;

        cv.i++;
        cv.uses_pwm = 1;
        sl = as_int(expr());
        expect_op(",");
        if (accept_kw("OFF")) {
            emit(sfmt("mmp_pwm_off(%s);", sl));
            return;
        }
        freq = as_flt(expr());
        expect_op(",");
        d1 = as_flt(expr());
        /* Channel B is optional and OMITTING IT LEAVES IT ALONE - two
           outputs share a slice, so setting one must not stop the
           other.  The flag says whether it was given; there is no spare
           value to use as a sentinel, because a negative duty already
           means inverted. */
        if (accept_op(",")) {
            d2 = as_flt(expr());
            have2 = "1";
        } else {
            d2 = "0.0";
            have2 = "0";
        }
        emit(sfmt("mmp_pwm2(%s, %s, %s, %s, %s);", sl, freq, d1, d2,
                  have2));
        return;
    }
    if (strcmp(up, "SERVO") == 0) {
        /* SERVO slice, position1 [, position2]
           SERVO slice, OFF

           PWM at a 50Hz frame with the position as a pulse width;
           MMBasic's mapping is duty = 5 + position * 0.05, so 0 is 1ms,
           50 is 1.5ms and 100 is 2ms. */
        const char *sl, *p1, *p2, *have2;

        cv.i++;
        cv.uses_pwm = 1;
        sl = as_int(expr());
        expect_op(",");
        if (accept_kw("OFF")) {
            emit(sfmt("mmp_pwm_off(%s);", sl));
            return;
        }
        p1 = as_flt(expr());
        if (accept_op(",")) {
            p2 = as_flt(expr());
            have2 = "1";
        } else {
            p2 = "0.0";
            have2 = "0";
        }
        emit(sfmt("mms_servo(%s, %s, %s, %s);", sl, p1, p2, have2));
        return;
    }
    if (strcmp(up, "SETPIN") == 0) {
        /* SETPIN pin, DIN|DOUT

           The pin is the GPIO number, not MMBasic's connector-pin
           numbering: the GPIO number is what the PC3 schematic, the
           kernel and every other tool on this machine use, and a
           second numbering for one statement would confuse more than
           the incompatibility does. */
        const char *pin;
        const char *mode;

        cv.i++;
        pin = as_int(expr());
        expect_op(",");
        if (accept_kw("DOUT"))
            mode = "MMG_PIN_DOUT";
        else if (accept_kw("DIN"))
            mode = "MMG_PIN_DIN";
        else if (accept_kw("AIN"))
            mode = "MMG_PIN_AIN";
        else if (accept_kw("ARAW"))
            mode = "MMG_PIN_ARAW";
        else if (accept_kw("OFF"))
            mode = "MMG_PIN_OFF";
        else if (accept_kw("INTH"))
            mode = "MMG_PIN_INTH";
        else if (accept_kw("INTL"))
            mode = "MMG_PIN_INTL";
        else if (accept_kw("INTB"))
            mode = "MMG_PIN_INTB";
        else if (accept_kw("PWM")) {
            mode = "MMG_PIN_PWM";
            cv.uses_pwm = 1;
        }
        else if (accept_kw("FIN")) {
            /* SETPIN pin, FIN [, gate] - the counting inputs, and CIN
               and PIN below.  GP4-GP7 only (MMBasic's INT1-INT4, fixed
               on this machine - no OPTION COUNT), the one pin family
               whose work lives in the kernel; mmb_gpio.h and
               PLAN-count.md have the story.  The optional third
               argument is validated at RUN time as MMBasic's getint is
               - it can be an expression, like the pin. */
            const char *arg;
            cv.uses_gpio = 1;
            if (accept_op(","))
                arg = as_int(expr());
            else
                arg = "1000";
            emit(sfmt("mmg_setpin_fin(%s, %s);", pin, arg));
            return;
        }
        else if (accept_kw("CIN")) {
            const char *arg;
            cv.uses_gpio = 1;
            if (accept_op(","))
                arg = as_int(expr());
            else
                arg = "1";
            emit(sfmt("mmg_setpin_cin(%s, %s);", pin, arg));
            return;
        }
        else if (accept_kw("PIN")) {
            /* Period: the mode WORD is PIN, matched here before the
               pin-pair fallthrough can read it as an expression -
               MMBasic checkstrings it the same way (External.c:1604
               area). */
            const char *arg;
            cv.uses_gpio = 1;
            if (accept_op(","))
                arg = as_int(expr());
            else
                arg = "1";
            emit(sfmt("mmg_setpin_per(%s, %s);", pin, arg));
            return;
        }
        else {
            /* SETPIN sda, scl, I2C2   - the pin-PAIR form
               SETPIN p1, p2, p3, SPI  - the pin-TRIPLE form
               Reached here because what followed the comma was not a
               mode word but another pin. */
            const char *p2 = as_int(expr());
            const char *p3;

            expect_op(",");
            if (accept_kw("I2C2")) {
                cv.uses_i2c = 1;
                emit(sfmt("__mmi2c_sda = %s; __mmi2c_scl = %s;", pin, p2));
                return;
            }
            p3 = as_int(expr());
            expect_op(",");
            if (!accept_kw("SPI")) {
                cv_err("SETPIN takes DIN, DOUT, AIN, ARAW, "
                       "INTH, INTL, INTB, PWM, FIN, CIN, PIN or OFF, "
                       "or a pin pair followed by I2C2, or a pin "
                       "triple followed by SPI");
                return;
            }
            cv.uses_spi = 1;
            /* Any order: which signal each pin carries is decided by
               the pin number, not by its position here, exactly as
               MMBasic works it out from PinDef[pin].mode rather than
               from the order written.  mmb_spi.h sorts them. */
            emit(sfmt("__mmspi_a = %s; __mmspi_b = %s; __mmspi_c = %s;",
                      pin, p2, p3));
            return;
        }
        cv.uses_gpio = 1;
        if (strncmp(mode, "MMG_PIN_INT", 11) == 0) {
            /* SETPIN pin, INTH|INTL|INTB, handler [, PULLUP|PULLDOWN] */
            const char *fn;
            expect_op(",");
            cv.uses_interrupts = 1;
            fn = int_handler();
            if (!fn)
                return;
            emit(sfmt("mmi_setpin_int(%s, %s, %s, %s);", pin, mode, fn,
                      setpin_pull()));
            return;
        }
        if (strcmp(mode, "MMG_PIN_OFF") == 0 && cv.uses_interrupts) {
            /* OFF has to disarm an interrupt as well as reset the pin.
               Only a program that arms one carries this. */
            emit(sfmt("mmi_setpin_off(%s);", pin));
            return;
        }
        /* SETPIN pin, DIN [, PULLUP|PULLDOWN].  MMBasic allows the
           option on the input modes only; the others take no third
           argument and one is refused rather than ignored. */
        emit(sfmt("mmg_setpin(%s, %s, %s);", pin, mode,
                  strcmp(mode, "MMG_PIN_DIN") == 0 ? setpin_pull() : "0"));
        return;
    }
    if (strcmp(up, "WS2812") == 0) {
        /* WS2812 type, pin, nbr, colours%()  - type is an unquoted
           O|B|S|W, MMBasic's own spelling (External.c:4448); W is the
           S timing with four colour bytes.  nbr = 1 may take a scalar
           colour instead of an array (4482-4486), decided here by the
           text as PIXEL's two forms are.  Emitted onto the fixed PIO
           programs - PLAN-pioout.md, mmb_pioout.h. */
        const char *ty, *pin, *nbr;

        cv.i++;
        if (accept_kw("O"))
            ty = "MMG_WS_O";
        else if (accept_kw("B"))
            ty = "MMG_WS_B";
        else if (accept_kw("S"))
            ty = "MMG_WS_S";
        else if (accept_kw("W"))
            ty = "MMG_WS_W";
        else {
            cv_err("WS2812 takes a type of O, B, S or W");
            return;
        }
        expect_op(",");
        pin = as_int(expr());
        expect_op(",");
        nbr = as_int(expr());
        expect_op(",");
        cv.uses_gpio = 1;
        cv.uses_pioout = 1;
        if (is_array_arg()) {
            struct sym *s = arrayref(1);
            struct flat fl;
            if (s->ty != TY_I) {
                cv_err("WS2812 wants an integer array");
                return;
            }
            fl = array_flat(s);
            emit(sfmt("mmg_ws2812(%s, %s, %s, %s, %s);",
                      ty, pin, nbr, fl.ptr, fl.cnt));
        } else {
            const char *col = as_int(expr());
            emit(sfmt("mmg_ws2812_one(%s, %s, %s, %s);",
                      ty, pin, nbr, col));
        }
        return;
    }
    if (strcmp(up, "BITSTREAM") == 0) {
        /* BITSTREAM pin, n, array() [, mode] - n timed transitions,
           the array elements microseconds (float or integer arrays
           both, as parsenumberarray takes); mode 1 is the
           open-collector form.  Same engine as WS2812. */
        const char *pin, *n, *mode = "0";
        struct sym *s;
        struct flat fl;

        cv.i++;
        pin = as_int(expr());
        expect_op(",");
        n = as_int(expr());
        expect_op(",");
        s = arrayref(1);
        if (s->ty == TY_S) {
            cv_err("BITSTREAM wants a number array");
            return;
        }
        fl = array_flat(s);
        if (accept_op(","))
            mode = as_int(expr());
        cv.uses_gpio = 1;
        cv.uses_pioout = 1;
        emit(sfmt("%s(%s, %s, %s, %s, %s);",
                  s->ty == TY_I ? "mmg_bitstream_i" : "mmg_bitstream_f",
                  pin, n, fl.ptr, fl.cnt, mode));
        return;
    }
    if (strcmp(up, "PIN") == 0 && is_op("(", 1)) {
        /* PIN(n) = value.  The reading form is a function, handled in
           the expression parser; a statement starting with PIN can
           only be the assignment. */
        const char *pin, *val;

        cv.i++;
        expect_op("(");
        pin = as_int(expr());
        expect_op(")");
        expect_op("=");
        val = as_int(expr());
        cv.uses_gpio = 1;
        emit(sfmt("mmg_pin_put(%s, %s);", pin, val));
        return;
    }
    if ((strcmp(up, "BIT") == 0 || strcmp(up, "BYTE") == 0)
        && is_op("(", 1)) {
        /* BIT(intvar, n) = 0|1        set or clear one bit
           BYTE(strvar$, n) = 0..255   overwrite one character

           Both reach INTO a variable rather than replacing it, so the
           target is an lvalue and not an expression - MMBasic calls
           findvar and refuses a constant.  The TYPE check is done here
           rather than at run time: the translator knows what an lvalue
           is when it generates the call, so a BIT on a string is a
           translation error naming the line, which is better than
           MMBasic managing "Not an integer" at run time. */
        struct tok *t2;
        struct sym *s;
        const char *tgt, *n, *v;
        int isbit = strcmp(up, "BIT") == 0;

        cv.i++;
        expect_op("(");
        /* lvalue_from_here, opened up: it returns the accessor and
           drops the symbol, and the symbol is what carries the type.
           Asking reference() a second time would register an implied
           global twice. */
        t2 = nxt();
        if (t2->kind != T_ID)
            cv_err("%s() assignment needs a variable", up);
        s = reference(t2->text, is_op("(", 0));
        wrote(s);
        tgt = s->is_array ? index_of(s) : s->acc;
        if (isbit && s->ty != TY_I)
            cv_err("BIT() assignment needs an integer variable");
        if (!isbit && s->ty != TY_S)
            cv_err("BYTE() assignment needs a string variable");
        expect_op(",");
        n = as_int(expr());
        expect_op(")");
        expect_op("=");
        v = as_int(expr());
        cv.uses_misc = 1;
        if (isbit)
            emit(sfmt("mm_bit_assign(&(%s), %s, %s);", tgt, n, v));
        else
            emit(sfmt("mm_byte_assign(%s, %s, %s);", tgt, n, v));
        return;
    }
    if (strcmp(up, "FLAG") == 0 && is_op("(", 1)) {
        /* FLAG(n) = 0|1 - one of the sixty-four scratch bits.  The
           reading form is a function; a statement can only assign. */
        const char *n, *v;

        cv.i++;
        expect_op("(");
        n = as_int(expr());
        expect_op(")");
        expect_op("=");
        v = as_int(expr());
        cv.uses_misc = 1;
        emit(sfmt("mm_flag_assign(%s, %s);", n, v));
        return;
    }
    if (strcmp(up, "FLAGS") == 0 && is_op("=", 1)) {
        /* FLAGS = value - all sixty-four at once.  Reading them is
           MM.INFO(FLAGS), which is where MMBasic put it. */
        cv.i += 2;
        cv.uses_misc = 1;
        emit(sfmt("mm_flags_set(%s);", as_int(expr())));
        return;
    }
    if (strcmp(up, "LMID") == 0 && is_op("(", 1)) {
        /* LMID(a(), start [, num]) = s$

           A SPLICE, not an overwrite: num bytes come out and the string
           goes in, so the long string changes length unless the two
           match.  Leaving num out means "as many as the replacement
           has" - see mm_ls_lmid. */
        struct flat f;
        struct val start, num, v;
        int has_num = 0;

        cv.i++;
        expect_op("(");
        f = lsref();
        expect_op(",");
        start = expr();
        if (accept_op(",")) {
            num = expr();
            has_num = 1;
        }
        expect_op(")");
        expect_op("=");
        v = expr();
        if (v.ty != TY_S)
            cv_err("LMID() assignment needs a string");
        cv.uses_lstring = 1;
        emit(sfmt("mm_ls_lmid(%s, %s, %s, %s, %s);", f.ptr, f.cnt,
                  as_int(start), has_num ? as_int(num) : "-1LL", v.code));
        return;
    }
    if (strcmp(up, "PORT") == 0 && is_op("(", 1)) {
        /* PORT(pin, nbits [, pin, nbits]...) = value

           Several output pins written as one number, every pin moving
           on the same edge - see mmb_port.h for the bit order and for
           why a loop over PIN() is not the same thing.  The pairs are
           written into the runtime's table one call each, because FCC
           has no compound literals and a pin number can be an
           expression, so the static-table trick used for array bounds
           does not apply either. */
        const char *pins[8], *bits[8], *val;
        int n = 0, k;

        cv.i++;
        expect_op("(");
        for (;;) {
            if (n >= 8)
                cv_err("PORT takes at most 8 pin groups");
            pins[n] = as_int(expr());
            expect_op(",");
            bits[n] = as_int(expr());
            n++;
            if (!accept_op(","))
                break;
        }
        expect_op(")");
        expect_op("=");
        val = as_int(expr());
        cv.uses_gpio = 1;
        cv.uses_port = 1;
        for (k = 0; k < n; k++)
            emit(sfmt("mmg_port_group(%d, %s, %s);", k, pins[k], bits[k]));
        emit(sfmt("mmg_port_put(%d, %s);", n, val));
        return;
    }
    if (strcmp(up, "MAP") == 0) {
        /* MAP(n) = colour     collect one entry
           MAP SET             apply the collected palette
           MAP RESET           back to the mode's own
           MAP MAXIMITE        the Colour Maximite's sixteen
           MAP GRAYSCALE       sixteen greys (GREYSCALE too)

           The function form MAP(n) is handled in the expression
           parser; only the statement form can be followed by '='. */
        const char *n, *c;

        cv.i++;
        if (accept_kw("SET")) {
            emit("mm_map_set();");
            return;
        }
        if (accept_kw("RESET")) {
            emit("mm_map_reset();");
            return;
        }
        if (accept_kw("MAXIMITE")) {
            cv.uses_mappal = 1;
            emit("mmg_map_maximite();");
            return;
        }
        if (accept_kw("GRAYSCALE") || accept_kw("GREYSCALE")) {
            cv.uses_mappal = 1;
            emit("mmg_map_greyscale();");
            return;
        }
        expect_op("(");
        n = as_int(expr());
        expect_op(")");
        expect_op("=");
        c = as_int(expr());
        emit(sfmt("mm_map(%s, %s);", n, c));
        return;
    }
    if (strcmp(up, "FONT") == 0) {
        /* FONT [#]n [, scale] - the font PRINT draws in.  MMBasic
           allows the # and ignores it, as it does on file numbers. */
        const char *n;
        const char *scale = "1LL";

        cv.i++;
        accept_op("#");
        n = as_int(expr());
        if (accept_op(","))
            scale = as_int(expr());
        emit(sfmt("mm_font(%s, %s);", n, scale));
        return;
    }
    if (strcmp(up, "COLOUR") == 0 || strcmp(up, "COLOR") == 0) {
        /* COLOUR fg [, bg].  Everything that draws without being given
           a colour uses fg.  bg is remembered but nothing reads it yet
           - TEXT and the filled shapes will. */
        struct val fg;
        const char *bg;
        const char *f;

        cv.i++;
        if (is_kw("MAP", 0)) {
            /* COLOUR MAP in%(), out%() [, map%()] - a whole array of
               colour codes 0-15 turned into RGB888.  The array form of
               MAP(), and it shares mm_map_get with it, so the default
               palette can only be described in one place.

               Integer arrays only.  MMBasic's parsenumberarray takes
               float ones too, but every spelling in its manual is % and
               a float palette would double the runtime for no program
               that exists. */
            struct sym *src, *dst;
            struct flat sf, df;
            const char *cmap = "NULL", *cmapn = "0";

            cv.i++;
            src = arrayref(1);
            expect_op(",");
            dst = arrayref(1);
            if (accept_op(",")) {
                struct sym *m = arrayref(1);
                struct flat mf;

                if (m->ty != TY_I)
                    cv_err("COLOUR MAP's palette must be an integer "
                           "array");
                mf = array_line(m);
                cmap = mf.ptr;
                cmapn = mf.cnt;
            }
            if (src->ty != TY_I || dst->ty != TY_I)
                cv_err("COLOUR MAP works on integer arrays");
            sf = array_flat(src);
            df = array_flat(dst);
            cv.uses_misc = 1;
            emit(sfmt("mm_colour_map(%s, %s, %s, %s, %s, %s);",
                      sf.ptr, sf.cnt, df.ptr, df.cnt, cmap, cmapn));
            return;
        }
        fg = expr();
        if (accept_op(","))
            bg = as_int(expr());
        else
            bg = "MM_CUR";
        f = as_int(fg);
        emit(sfmt("mm_colour(%s, %s);", f, bg));
        return;
    }
    if (strcmp(up, "PIXEL") == 0) {
        /* PIXEL x, y        - in the current foreground colour
           PIXEL x, y, c     - c is RGB888, as everywhere in MMBasic;
                               the kernel primitive converts it to
                               whatever the current mode uses.
           PIXEL xa(), ya() [, c | ca()]   - a whole run of points

           The function form PIXEL(x,y) is handled in the expression
           parser; a statement never starts with the open bracket. */
        struct val x, y;
        const char *col;
        const char *xs, *ys;

        cv.i++;
        if (is_array_arg()) {
            do_pixels();
            return;
        }
        x = expr();
        expect_op(",");
        y = expr();
        if (is_op(",", 0)) {
            struct val c;
            cv.i++;
            c = expr();
            col = as_int(c);
        } else {
            col = "MM_CUR";
        }
        xs = as_int(x);
        ys = as_int(y);
        emit(sfmt("mm_pixel(%s, %s, %s);", xs, ys, col));
        return;
    }
    if (strcmp(up, "LINE") == 0) {
        /* LINE x1, y1, x2, y2 [, width [, colour]]
         *
         * The geometry is in the runtime, not the kernel: an
         * axis-aligned line becomes one span and the rest is Bresenham
         * into a batch, so the whole line crosses into the kernel once.
         * Measured 433us point-by-point against 71us batched for a 312
         * point diagonal. */
        struct val x1, y1, x2, y2;
        const char *col = "MM_CUR", *wid = NULL;
        const char *a, *b, *c2, *d;

        cv.i++;
        x1 = expr();
        expect_op(",");
        y1 = expr();
        expect_op(",");
        x2 = expr();
        expect_op(",");
        y2 = expr();
        if (accept_op(",")) {
            /* x1..y2 are required; the optional ones after them may
               each be left blank, so LINE x1,y1,x2,y2,,c is how a
               colour is given without a width. */
            if (!is_op(",", 0)) {
                struct val w = expr();
                if (strcmp(w.code, "1LL") != 0 && strcmp(w.code, "1") != 0)
                    wid = as_int(w);
            }
            if (accept_op(","))
                col = as_int(expr());
        }
        a = as_int(x1);
        b = as_int(y1);
        c2 = as_int(x2);
        d = as_int(y2);
        if (wid == NULL) {
            emit(sfmt("mm_line(%s, %s, %s, %s, %s);", a, b, c2, d, col));
        } else {
            /* A width is four different algorithms in the firmware,
               picked by shape - see mmb_gfx_line.h.  Only a program
               that asks for one carries them. */
            cv.uses_linew = 1;
            emit(sfmt("mmg_linew(%s, %s, %s, %s, %s, %s);",
                      a, b, c2, d, wid, col));
        }
        return;
    }
    if (strcmp(up, "THREAD") == 0) {
        cv.i++;
        do_thread();
        return;
    }
    if (strcmp(up, "PAUSE") == 0) {
        struct val v;
        cv.i++;
        v = expr();
        /* mm_wait, not mm_pause, for a program with an interrupt or a
           PULSE to service: it is the same wait cut into slices with the
           poll between them, which is what makes a SETTICK handler fire
           during a PAUSE the way MMBasic's does.  A program with nothing
           armed emits the plain one and pays nothing.  Decided in the
           scan pass, so a PAUSE textually ahead of the SETTICK still
           gets the serviced form. */
        if (cv.uses_interrupts || cv.uses_pulse) {
            cv.uses_wait = 1;
            emit(sfmt("mm_wait(%s);", as_flt(v)));
        } else {
            emit(sfmt("mm_pause(%s);", as_flt(v)));
        }
        return;
    }
    if (strcmp(up, "PULSE") == 0) {
        /* PULSE pin, width_ms - invert the pin for that long.  Under
           3 ms it blocks and is exact; longer and it returns at once and
           the pin flips back later.  See mmb_pulse.h. */
        const char *pin, *width;

        cv.i++;
        pin = as_int(expr());
        expect_op(",");
        width = as_flt(expr());
        cv.uses_gpio = 1;
        cv.uses_pulse = 1;
        emit(sfmt("mmg_pulse(%s, %s);", pin, width));
        return;
    }
    if (strcmp(up, "ERROR") == 0) {
        cv.i++;
        if (stmt_end()) {
            emit("mm_error(\"Program halted by ERROR\");");
        } else {
            struct val v = expr();
            if (v.ty != TY_S)
                cv_err("ERROR needs a message string");
            emit(sfmt("mm_error_s(%s);", v.code));
        }
        return;
    }
    if (strcmp(up, "ON") == 0 && is_kw("ERROR", 1)) {
        cv.i += 2;
        do_on_error();
        return;
    }
    if (strcmp(up, "ON") == 0 && is_kw("KEY", 1)) {
        cv.i += 2;
        do_on_key();
        return;
    }
    if (strcmp(up, "ON") == 0 && peek(1) != NULL
        && !is_kw("ERROR", 1) && !is_kw("KEY", 1) && !is_kw("PS2", 1)) {
        cv.i++;
        do_on_goto();
        return;
    }
    if (strcmp(up, "ARRAY") == 0) {
        cv.i++;
        do_array_cmd(0);
        return;
    }
    if (strcmp(up, "MATH") == 0 && !is_op("(", 1)) {
        cv.i++;
        do_array_cmd(1);
        return;
    }
    if ((strcmp(up, "TIMER") == 0 || strcmp(up, "DATE$") == 0
         || strcmp(up, "TIME$") == 0) && is_op("=", 1)) {
        struct val v;
        cv.i += 2;
        v = expr();
        if (strcmp(up, "TIMER") == 0)
            emit(sfmt("mm_timer_set(%s);", as_flt(v)));
        else if (strcmp(up, "TIME$") == 0 && v.ty != TY_S) {
            /* TIME$ = n moves the time of day by n seconds and keeps the
               date: cmd_time's numeric form, in PicoMite's manual since
               4a506b0.  TIME$ = 0 syncs to an external pulse. */
            cv.uses_datetime = 1;
            emit(sfmt("mm_move_time(%s);", as_int(v)));
        } else if (v.ty != TY_S)
            cv_err("%s = needs a string", up);
        else {
            /* the setters are in mmb_datetime.h too: a program that set
               the clock and never read it did not compile */
            cv.uses_datetime = 1;
            emit(sfmt("mm_set_%s(%s);",
                      strcmp(up, "DATE$") == 0 ? "date" : "time",
                      v.code));
        }
        return;
    }
    if (strcmp(up, "LONGSTRING") == 0) {
        cv.i++;
        do_longstring();
        return;
    }
    if (strcmp(up, "GOSUB") == 0) {
        cv.i++;
        do_gosub();
        return;
    }
    if (strcmp(up, "RETURN") == 0) {
        cv.i++;
        do_return();
        return;
    }
    if (strcmp(up, "RANDOMIZE") == 0) {
        /* A NO-OP on this machine, as it is on an RP2350: RND is
           already hardware-random there and RANDOMIZE is an RP2040
           statement.  The argument is optional and, when present,
           still EVALUATED - it may call a FUNCTION - and discarded.

           This is not MATH RANDOMIZE, which seeds the Mersenne
           Twister that only MATH(RAND) draws from. */
        cv.i++;
        if (!stmt_end())
            emit(sfmt("(void)(%s);", as_int(expr())));
        return;
    }
    if (t->kind == T_ID) {
        do_assign_or_call();
        return;
    }
    cv_err("cannot parse statement starting with '%s'", t->text);
}

/* -- PRINT ----------------------------------------------------------- */

static const char *load_prog(const char *up)
{
    if (strcmp(up, "LOAD") != 0)
        return NULL;
    if (is_kw("IMAGE", 1) || is_kw("BMP", 1))
        return "loadimage";
    if (is_kw("JPG", 1))
        return "loadjpg";
    if (is_kw("PNG", 1))
        return "loadpng";
    return NULL;
}

static void do_print(void)
{
    const char *chan = NULL;
    int suppress_nl = 0;
    int last = -1;               /* where the last item was emitted */

    if (is_op("#", 0)) {
        chan = channel();
        accept_op(",");          /* the comma after #n is not a tab */
    }
    cv.pr_chan = chan;
    while (!stmt_end()) {
        struct val v;
        const char *pw, *vl;
        int vneg = 0;
        const struct mixed *mc;
        if (accept_op(";")) {
            suppress_nl = 1;
            continue;
        }
        if (accept_op(",")) {
            emit(prcall(chan, "tab", NULL));
            last = last_line();
            suppress_nl = 1;
            continue;
        }
        if (is_op("@", 0)) {
            /* PRINT @(x, y [, mode]) - MMBasic's fun_at.  It is a
               FUNCTION returning "", not a statement, so it sits in the
               item list like anything else and needs no line of its
               own; MMBasic parses it the same way, which is why nothing
               separates it from the text that follows. */
            const char *x, *y, *mode = "0";
            cv.i++;
            expect_op("(");
            x = as_int(expr());
            expect_op(",");
            y = as_int(expr());
            if (accept_op(","))
                mode = as_int(expr());
            expect_op(")");
            if (chan != NULL)
                cv_err("PRINT @ positions text on the screen, so it "
                       "cannot be used with a file channel");
            /* mm_at returns a string temporary, so the statement has to
               release the previous one.  Without this a PRINT @ inside
               a loop runs out of temporaries after MM_TMPN turns and
               dies with "String expression too complex" - which is
               exactly the shape a counter redrawn every frame has. */
            cv.tmp_used = 1;
            emit(prcall(chan, "s", sfmt("mm_at(%s, %s, %s)", x, y, mode)));
            last = last_line();
            suppress_nl = 0;
            continue;
        }
        v = expr();
        suppress_nl = 0;
        pw = v.ty == TY_I ? whole_call(v.code, "mm_ipow") : NULL;
        vl = v.ty == TY_F ? val_of(v.code, &vneg) : NULL;
        mc = v.ty == TY_F ? mixed_choice_get(v.code) : NULL;
        if (v.ty == TY_S) {
            emit(prcall(chan, "s", v.code));
        } else if (pw != NULL) {
            /* integer ^ integer: PRINT shows op_exp's float when the
               exponent turns out negative, so the text is chosen then */
            cv.tmp_used = 1;
            emit(prcall(chan, "s", sfmt("mm_ipows(%s)", pw)));
        } else if (vl != NULL) {
            /* VAL is an integer for an integer string, and PRINT shows it
               as one: 2000000, not 2e+06 - bracketed or negated too,
               which keep its type */
            cv.tmp_used = 1;
            if (vneg)
                emit(prcall(chan, "s",
                            sfmt("mm_valfmt(%s, 3, 0, MM_AUTO_PRECISION, "
                                 "\"\\001\" \" \")", vl)));
            else
                emit(prcall(chan, "s", sfmt("mm_vals(%s)", vl)));
        } else if (mc != NULL) {
            /* a CHOICE of an integer and a float: the chosen one, in its
               own type - one statement, both calls flushable */
            struct val va = mixed_a(mc), vb = mixed_b(mc);

            emit(sfmt("if ((%s) != 0) %s else %s", mixed_cond(mc),
                      prcall(chan, va.ty == TY_I ? "i" : "f", va.code),
                      prcall(chan, vb.ty == TY_I ? "i" : "f", vb.code)));
        } else if (v.ty == TY_I) {
            emit(prcall(chan, "i", v.code));
        } else {
            emit(prcall(chan, "f", v.code));
        }
        last = last_line();
    }
    cv.pr_chan = NULL;
    if (!suppress_nl)
        emit(prcall(chan, "nl", NULL));
    else if (chan == NULL && last >= 0) {
        /* PRINT "x"; - no newline, but the text still belongs on screen
           now.  stdio is line buffered on a terminal, so without a
           flush it waits for the NEXT newline: a program that prints
           "Calculating... " and then works for half a minute shows
           nothing until it has finished.  A file channel needs no such
           thing and would only be slowed.

           The flush rides on the LAST item's call - mm_pr_s becomes
           mm_pr_se - rather than being a statement after it.  One extra
           statement in main cost the KnivD benchmark 32,400 grains
           against 12,150, because on the board's compiler it tips the
           function out of native code; the host build does not do it,
           so no gate would have caught it. */
        const char *ln = cv.out->lines[last];
        const char *p = strchr(ln, '(');
        const char *b = ln;

        while (*b == ' ')
            b++;
        if (strncmp(b, "if (", 4) == 0) {
            /* a mixed CHOICE's item is two calls, and both get it */
            cv.out->lines[last] = pstr(str_repl(str_repl(ln, " mm_pr_i(",
                                                         " mm_pr_ie("),
                                                " mm_pr_f(", " mm_pr_fe("));
        } else if (p != NULL) {
            char *nu = palloc(strlen(ln) + 2);
            size_t pre = (size_t)(p - ln);
            memcpy(nu, ln, pre);
            nu[pre] = 'e';
            strcpy(nu + pre + 1, p);
            cv.out->lines[last] = nu;
        }
    }
}

/* s with every from replaced by to, as Python's str.replace */
static char *str_repl(const char *s, const char *from, const char *to)
{
    size_t lf = strlen(from), lt = strlen(to), n = 0;
    const char *p;
    char *out, *o;

    for (p = s; (p = strstr(p, from)) != NULL; p += lf)
        n++;
    out = o = salloc(strlen(s) + n * (lt > lf ? lt - lf : 0) + 1);
    while ((p = strstr(s, from)) != NULL) {
        memcpy(o, s, (size_t)(p - s));
        o += p - s;
        memcpy(o, to, lt);
        o += lt;
        s = p + lf;
    }
    strcpy(o, s);
    return out;
}

static char *prcall(const char *chan, const char *what, const char *arg)
{
    if (chan == NULL)
        return sfmt("mm_pr_%s(%s);", what, arg != NULL ? arg : "");
    if (arg == NULL)
        return sfmt("mm_fpr_%s(%s);", what, chan);
    return sfmt("mm_fpr_%s(%s, %s);", what, chan, arg);
}

/* -- LONGSTRING ------------------------------------------------------ */

/* mmb2c.py's int_target.  An interrupt target that may be a literal 0
   meaning "off". */
static const char *int_target(void)
{
    struct tok *t = peek(0);

    if (t && t->kind == T_NUM && strcmp(t->text, "0") == 0) {
        nxt();
        return "0";
    }
    return int_handler();
}

/* mmb2c.py's do_on_key.

     ON KEY handler          fires while a key is waiting
     ON KEY 0                off
     ON KEY code, handler    fires on that key, which is consumed
     ON KEY code, 0          off

   The two forms differ in what happens to the key, and that is the
   point of having both: the any-key form leaves it for INKEY$ in the
   handler, the specific form eats it (PicoMite.c:932-935).  MMBasic
   tells them apart by the argument count; here the first item does it -
   a name is a handler, a number is a key code. */
static void do_on_key(void)
{
    struct tok *t;
    const char *code, *fn;

    cv.uses_interrupts = 1;
    t = peek(0);
    if (t && t->kind == T_ID) {
        fn = int_handler();
        if (!fn)
            return;
        emit(sfmt("mmi_onkey_any(%s);", fn));
        return;
    }
    code = as_int(expr());
    if (!accept_op(",")) {
        /* "ON KEY 0" with nothing after it is the any-key form off. */
        emit("mmi_onkey_any(0);");
        return;
    }
    fn = int_target();
    if (!fn)
        return;
    emit(sfmt("mmi_onkey_sel(%s, %s);", code, fn));
}

/* mmb2c.py's do_spi.

     SPI OPEN speed, mode [, bits]
     SPI WRITE n, d1 [, d2 ...] | n, array() | n, string$
     SPI READ  n, var
     SPI CLOSE

   The FIRST controller: SPI2 is the second one, which on this board is
   the SD card's, so it is not offered.  Chip select is the program's,
   as it is on a PicoMite. */

static void do_spi(void)
{
    const char *n;
    int wr;

    cv.i++;
    cv.uses_spi = 1;
    if (accept_kw("CLOSE")) {
        emit("mmspi_close();");
        return;
    }
    if (accept_kw("OPEN")) {
        const char *speed = as_int(expr());
        const char *mode;
        const char *bits = "8";

        expect_op(",");
        mode = as_int(expr());
        if (accept_op(","))
            bits = as_int(expr());
        emit(sfmt("mmspi_open(__mmspi_a, __mmspi_b, __mmspi_c, "
                  "%s, %s, %s);", speed, mode, bits));
        return;
    }
    wr = accept_kw("WRITE");
    if (!wr && !accept_kw("READ")) {
        cv_err("SPI takes OPEN, WRITE, READ or CLOSE");
        return;
    }
    n = as_int(expr());
    expect_op(",");
    cv.tmp_used = 1;
    if (wr)
        comms_tx("SPI WRITE", n,
                 sfmt("  mmspi_write(%s, %%s);", n),
                 sfmt("  mmspi_write_bytes(%s, %%s);", n));
    else
        comms_rx("SPI READ", n, sfmt("  mmspi_read(%s, %%s);", n),
                 sfmt("  mmspi_read_bytes(%s, %%s);", n));
}

/* mmb2c.py's do_web.  The WEB family, arriving in stages
   (PLAN-web.md §11).  Stage 1, UDP:

     WEB UDP SERVER PORT n     bind the receive socket
     WEB UDP INTERRUPT sub|0   fire on a received datagram
     WEB UDP SEND ip$, port, msg$

   Stage 2, the TCP client:

     WEB OPEN TCP CLIENT host$, port [,timeout]
     WEB TCP CLIENT REQUEST req$, a%() [,timeout]
     WEB TCP CLIENT READ a%() [,timeout]
     WEB TCP CLIENT WRITE ls%() [,timeout]
     WEB CLOSE TCP CLIENT

   SERVER PORT is the WebMite's saved OPTION UDP SERVER PORT as a
   statement - a compiled program owns its own sockets (PLAN-web.md
   §3.2); the OPTION spelling is accepted as an alias so WebMite
   listings move across unedited.  Anything else under WEB names the
   stage it is waiting on rather than pretending to be an unknown
   command. */
static void do_web(void)
{
    if (accept_kw("UDP")) {
        if (is_kw("SERVER", 0) && is_kw("PORT", 1)) {
            cv.i += 2;
            cv.uses_udp = 1;
            emit(sfmt("mmg_udp_port(%s);", as_int(expr())));
            return;
        }
        if (accept_kw("INTERRUPT")) {
            cv.uses_udp = 1;
            cv.uses_interrupts = 1;
            emit(sfmt("mmi_udp_int(%s);", int_target()));
            return;
        }
        if (accept_kw("SEND")) {
            const char *ip, *port, *msg;

            cv.uses_udp = 1;
            ip = as_str(expr());
            expect_op(",");
            port = as_int(expr());
            expect_op(",");
            msg = as_str(expr());
            emit(sfmt("mmg_udp_send(%s, %s, %s);", ip, port, msg));
            return;
        }
        cv_err("WEB UDP takes SERVER PORT, INTERRUPT or SEND");
    }
    if (accept_kw("OPEN")) {
        /* TCP and TLS CLIENT differ by one flag: the protocol on the
           socket, and the SNI name the header sends first - the two
           lines tlsget.c promised. */
        int tls = -1;

        if (is_kw("TCP", 0) && is_kw("CLIENT", 1))
            tls = 0;
        else if (is_kw("TLS", 0) && is_kw("CLIENT", 1))
            tls = 1;
        if (tls >= 0) {
            const char *host, *port, *tmo = "5000";

            cv.i += 2;
            cv.uses_webclient = 1;
            host = as_str(expr());
            expect_op(",");
            port = as_int(expr());
            if (accept_op(","))
                tmo = as_int(expr());
            emit(sfmt("mmg_webc_open(%s, %s, %s, %d);",
                      host, port, tmo, tls));
            return;
        }
        cv_err("this WEB OPEN form is not implemented yet - the "
               "family arrives in stages (PLAN-web.md)");
    }
    if (is_kw("TLS", 0)) {
        if (is_kw("CA", 1)) {
            cv.i += 2;
            cv.uses_webclient = 1;
            emit(sfmt("mmg_webc_tlsca(%s);", as_str(expr())));
            return;
        }
        if (is_kw("NOVERIFY", 1)) {
            cv.i += 2;
            cv.uses_webclient = 1;
            emit("mmg_webc_tlsnoverify();");
            return;
        }
        cv_err("WEB TLS takes CA or NOVERIFY");
    }
    if (accept_kw("CLOSE")) {
        if (is_kw("TCP", 0) && is_kw("CLIENT", 1)) {
            cv.i += 2;
            cv.uses_webclient = 1;
            emit("mmg_webc_close();");
            return;
        }
        cv_err("this WEB CLOSE form is not implemented yet - the "
               "family arrives in stages (PLAN-web.md)");
    }
    if (is_kw("TCP", 0) && is_kw("CLIENT", 1)) {
        struct flat ls;
        const char *tmo;

        cv.i += 2;
        cv.uses_webclient = 1;
        if (accept_kw("REQUEST")) {
            const char *req = as_str(expr());

            expect_op(",");
            ls = lsref();
            tmo = "5000";
            if (accept_op(","))
                tmo = as_int(expr());
            emit(sfmt("mmg_webc_request(%s, %s, %s, %s);",
                      req, ls.ptr, ls.cnt, tmo));
            return;
        }
        if (accept_kw("READ")) {
            ls = lsref();
            tmo = "5000";
            if (accept_op(","))
                tmo = as_int(expr());
            emit(sfmt("mmg_webc_read(%s, %s, %s);",
                      ls.ptr, ls.cnt, tmo));
            return;
        }
        if (accept_kw("WRITE")) {
            ls = lsref();
            tmo = "10000";
            if (accept_op(","))
                tmo = as_int(expr());
            emit(sfmt("mmg_webc_write(%s, %s);", ls.ptr, tmo));
            return;
        }
        cv_err("WEB TCP CLIENT takes REQUEST, READ or WRITE "
               "(STREAM arrives in stages - PLAN-web.md)");
    }
    /* the server family - stage 4 */
    if (is_kw("TCP", 0) && is_kw("SERVER", 1) && is_kw("PORT", 2)) {
        cv.i += 3;
        cv.uses_webserver = 1;
        emit(sfmt("mmg_webs_port(%s);", as_int(expr())));
        return;
    }
    if (is_kw("TCP", 0) && is_kw("INTERRUPT", 1)) {
        cv.i += 2;
        cv.uses_webserver = 1;
        cv.uses_interrupts = 1;
        emit(sfmt("mmi_webs_int(%s);", int_target()));
        return;
    }
    if (is_kw("TCP", 0) && is_kw("READ", 1)) {
        struct flat ls;
        const char *conn;

        cv.i += 2;
        cv.uses_webserver = 1;
        conn = as_int(expr());
        expect_op(",");
        ls = lsref();
        emit(sfmt("mmg_webs_read(%s, %s, %s);", conn, ls.ptr, ls.cnt));
        return;
    }
    if (is_kw("TCP", 0) && is_kw("SEND", 1)) {
        struct flat ls;
        const char *conn;

        cv.i += 2;
        cv.uses_webserver = 1;
        conn = as_int(expr());
        expect_op(",");
        ls = lsref();
        emit(sfmt("mmg_webs_send(%s, %s);", conn, ls.ptr));
        return;
    }
    if (is_kw("TCP", 0) && is_kw("CLOSE", 1)) {
        cv.i += 2;
        cv.uses_webserver = 1;
        emit(sfmt("mmg_webs_close(%s);", as_int(expr())));
        return;
    }
    if (accept_kw("TRANSMIT")) {
        if (accept_kw("CODE")) {
            const char *conn = as_int(expr());

            expect_op(",");
            cv.uses_webserver = 1;
            emit(sfmt("mmg_webs_code(%s, %s);", conn, as_int(expr())));
            return;
        }
        if (accept_kw("FILE")) {
            const char *conn, *fname, *mime;

            conn = as_int(expr());
            expect_op(",");
            fname = as_str(expr());
            expect_op(",");
            mime = as_str(expr());
            cv.uses_webserver = 1;
            emit(sfmt("mmg_webs_file(%s, %s, %s);", conn, fname, mime));
            return;
        }
        if (accept_kw("PAGE")) {
            do_web_page();
            return;
        }
        cv_err("WEB TRANSMIT takes CODE, FILE or PAGE");
    }
    if (accept_kw("NTP")) {
        /* WEB NTP [offset [, server$ [, timeout]]] - cmd_ntp
         * (MMntp.c) mapped onto ntpdate(8); mmb_net.h says how.  The
         * timeout is parsed and dropped: ntpdate carries its own
         * retry cadence, inside MMBasic's 5 s default. */
        const char *off = "0.0";
        const char *server = c_string_literal("");

        cv.uses_net = 1;
        if (!stmt_end()) {
            off = as_flt(expr());
            if (accept_op(",")) {
                server = as_str(expr());
                if (accept_op(","))
                    as_int(expr());
            }
        }
        emit(sfmt("mmg_web_ntp(%s, %s);", off, server));
        return;
    }
    if (accept_kw("PING")) {
        /* WEB PING addr$ [, count] - ping(8) with its output on the
         * console; the replicated WebMite build has no PING of its
         * own, so the mapping is the reference (PLAN-web.md 12.2). */
        const char *addr;
        const char *cnt = "4";

        cv.uses_net = 1;
        addr = as_str(expr());
        if (accept_op(","))
            cnt = as_int(expr());
        emit(sfmt("mmg_web_ping(%s, %s);", addr, cnt));
        return;
    }
    if (accept_kw("CONNECT")) {
        /* No arguments: rejoin unless joined (#163), from
         * /etc/wifi.conf - mmg_web_connect_chk.  With ssid$,
         * pass$: wifi(8) joins and waits, NOT persisted -
         * /etc/wifi.conf stays the owner of the boot-time join
         * (PLAN-web.md 12.2). */
        const char *ssid;
        const char *key;

        cv.uses_net = 1;
        if (stmt_end()) {
            emit("mmg_web_connect_chk();");
            return;
        }
        ssid = as_str(expr());
        expect_op(",");
        key = as_str(expr());
        emit("mm_run_begin();");
        emit(sfmt("mm_run_arg(%s);", c_string_literal("wifi")));
        emit(sfmt("mm_run_arg(%s);", ssid));
        emit(sfmt("mm_run_arg(%s);", key));
        emit("mm_run_exec();");
        return;
    }
    if (accept_kw("SCAN")) {
        /* WEB SCAN [a%()] - the networks in reach, printed or into a
         * LONGSTRING: "wifi scan" underneath (mmg_web_scan). */
        struct flat ls;

        cv.uses_net = 1;
        if (stmt_end()) {
            emit("mmg_web_scan(NULL, 0);");
            return;
        }
        ls = lsref();
        emit(sfmt("mmg_web_scan(%s, %s);", ls.ptr, ls.cnt));
        return;
    }
    cv_err("this WEB command is not implemented yet - the family "
           "arrives in stages (PLAN-web.md)");
}

/* mmb2c.py's websub_norm: a page expression's table key - verbatim
   inside a "string literal", upcased with whitespace dropped outside
   one.  mm_webpg_next applies the same rule at run time, and the three
   MUST agree or a page's expressions stop matching. */
static int websub_norm(const char *s, int n, char *out, int max)
{
    int q = 0, o = 0, i;
    char c;

    for (i = 0; i < n && o < max - 1; i++) {
        c = s[i];
        if (c == '"') {
            q = !q;
            out[o++] = c;
            continue;
        }
        if (q) {
            out[o++] = c;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
            continue;
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 'a' + 'A');
        out[o++] = c;
    }
    out[o] = 0;
    return o;
}

/* The fragment sub-parse's saved line: static, not stack - a board
   process cannot spare MAXTOKS of tok on its stack, and do_web_page
   never nests. */
static struct tok websub_save[MAXTOKS];

/* mmb2c.py's do_web_page.  WEB TRANSMIT PAGE conn, "file"
   [, bufsize] - PLAN-web.md §4, the call-site substitution: the page
   is read HERE, at translate time, and every {expression} in it is
   compiled through the normal expression pipeline INLINE in this
   statement, where the enclosing sub's locals and parameters are in
   scope.  The emitted switch is dispatched by mm_webpg_next matching
   each brace's normalised text against the __mmwebsub_N table. */
static void do_web_page(void)
{
    const char *conn, *bufsize = "4096", *fname;
    struct tok *t;
    char path[256], key[160];
    char *text;
    long size, got;
    FILE *f;
    struct websubtab *tab;
    int tno, i, n, j, kl, k, ci, saven, savei;
    const char *base;

    conn = as_int(expr());
    expect_op(",");
    t = peek(0);
    if (t == NULL || t->kind != T_STR)
        cv_err("WEB TRANSMIT PAGE needs a literal page name: a "
               "computed one cannot be pre-scanned (PLAN-web.md)");
    cv.i++;
    fname = pstr(t->text);
    if (accept_op(","))
        bufsize = as_int(expr());
    cv.uses_webserver = 1;
    if (cv.mode != M_EMIT)
        return;
    if (cv.nwebsubs >= MAXWEBSUB)
        cv_err("too many WEB TRANSMIT PAGE call sites");
    /* next to the program, or absolute - and it must exist NOW */
    base = strrchr(cv.srcname, '/');
    if (fname[0] == '/' || base == NULL)
        snprintf(path, sizeof(path), "%s", fname);
    else
        snprintf(path, sizeof(path), "%.*s/%s",
                 (int)(base - cv.srcname), cv.srcname, fname);
    f = fopen(path, "rb");
    if (f == NULL)
        cv_err(sfmt("cannot read page '%s': it must exist at "
                    "translate time, next to the program", fname));
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    text = malloc((size_t)size + 1);
    if (text == NULL) {
        fclose(f);
        cv_err("out of memory reading the page");
    }
    got = (long)fread(text, 1, (size_t)size, f);
    fclose(f);
    text[got < 0 ? 0 : got] = 0;
    n = (int)got;

    tab = &cv.websubs[cv.nwebsubs];
    tno = cv.nwebsubs++;
    tab->n = 0;

    /* pass 1 - mmb2c.py's websub_scan: every {expression}, raw text
       kept for compilation, deduped by normalised key */
    {
        static const char *raws[MAXWEBKEYS];

        i = 0;
        while (i < n) {
            char c = text[i++];
            char raw[160];
            int rn = 0;

            if (c != '{')
                continue;
            if (i < n && text[i] == '{') {
                i++;
                continue;
            }
            j = i;
            while (j < n && text[j] != '}')
                j++;
            while (i < j && rn < (int)sizeof(raw) - 1) {
                if (text[i] != '\x1a')
                    raw[rn++] = text[i];
                i++;
            }
            raw[rn] = 0;
            i = j + 1;
            kl = websub_norm(raw, rn, key, (int)sizeof(key));
            if (kl == 0)
                continue;
            for (k = 0; k < tab->n; k++)
                if (strcmp(tab->keys[k], key) == 0)
                    break;
            if (k < tab->n)
                continue;
            if (tab->n >= MAXWEBKEYS)
                cv_err("too many expressions in one page");
            raws[tab->n] = pstr(raw);
            tab->keys[tab->n] = pstr(key);
            tab->n++;
        }
        free(text);

        emit("{ struct mm_webpg __pg; int __pi;");
        emit(sfmt("mm_webpg_start(&__pg, %s, %s, %s);",
                  conn, c_string_literal(fname), bufsize));
        emit(sfmt("while ((__pi = mm_webpg_next(&__pg, __mmwebsub_%d, "
                  "%d)) >= 0) {", tno, tab->n));
        emit("    unsigned __pgm = mm_mark();");
        emit("    switch (__pi) {");

        /* pass 2: compile each raw text through the normal expression
           pipeline, IN the enclosing scope, via the non-resetting
           lexer (the suspended line's token texts stay live) */
        saven = cv.ntoks;
        savei = cv.i;
        memcpy(websub_save, cv.toks,
               (size_t)cv.ntoks * sizeof(struct tok));
        for (ci = 0; ci < tab->n; ci++) {
            struct val v;
            const char *put;

            cv.ntoks = tokenize_frag(raws[ci], cv.lineno, cv.toks);
            cv.i = 0;
            v = expr();
            if (!at_end())
                cv_err(sfmt("page expression '{%s}' does not parse as "
                            "one expression", raws[ci]));
            if (v.ty == TY_S)
                put = "mm_webpg_put_s";
            else if (v.ty == TY_F)
                put = "mm_webpg_put_f";
            else
                put = "mm_webpg_put_i";
            emit(sfmt("    case %d: %s(&__pg, %s); break;", ci, put,
                      v.code));
        }
        cv.ntoks = saven;
        cv.i = savei;
        memcpy(cv.toks, websub_save,
               (size_t)saven * sizeof(struct tok));
    }

    emit("    }");
    emit("    mm_release(__pgm);");
    emit("}");
    emit("mm_webpg_send(&__pg); }");
}

/* mmb2c.py's do_onewire.

     ONEWIRE RESET pin
     ONEWIRE WRITE pin, flag, count, <data>
     ONEWIRE READ  pin, flag, count, <destination>

   The data and destination are the shared forms - MMBasic's owWrite
   and owRead call GetCommsTxData and GetCommsRxDest at argument 6,
   exactly as I2C does.  That is why one-wire waited for mmb_comms.h
   rather than growing a third copy of them. */
static void do_onewire(void)
{
    const char *pin, *flag, *n;
    int wr;

    cv.uses_gpio = 1;
    cv.uses_onewire = 1;
    if (accept_kw("RESET")) {
        emit(sfmt("(void)mmow_reset(%s);", as_int(expr())));
        return;
    }
    wr = accept_kw("WRITE");
    if (!wr && !accept_kw("READ")) {
        cv_err("ONEWIRE takes RESET, WRITE or READ");
        return;
    }
    pin = as_int(expr());
    expect_op(",");
    flag = as_int(expr());
    expect_op(",");
    n = as_int(expr());
    expect_op(",");
    cv.tmp_used = 1;
    if (wr)
        comms_tx("ONEWIRE WRITE", n,
                 sfmt("  mmow_write(%s, %s, %s, %%s);", pin, flag, n),
                 sfmt("  mmow_write_bytes(%s, %s, %s, %%s);",
                      pin, flag, n));
    else
        comms_rx("ONEWIRE READ", n,
                 sfmt("  mmow_read(%s, %s, %s, %%s);", pin, flag, n),
                 sfmt("  mmow_read_bytes(%s, %s, %s, %%s);",
                      pin, flag, n));
}

/* mmb2c.py's comms_tx / comms_rx: the data arguments I2C, SPI and
   one-wire share.  MMBasic has ONE implementation of these and three
   callers (GetCommsTxData / GetCommsRxDest / PutCommsRxData in
   MMBasic.c, reached from I2C.c, Onewire.c and SPI.c), so this has one
   too - the two copies it replaced had drifted five ways.  See
   mmb_comms.h.

   callfmt carries the transfer statement with a single %s where the
   buffer or byte pointer goes; the Python passes a closure for the same
   job. */
static void comms_tx(const char *what, const char *n,
                     const char *callfmt, const char *bytesfmt)
{
    const char *v[64];
    int nv = 0, i;
    struct val v0;

    cv.uses_comms = 1;
    if (accept_kw("LONGSTRING")) {
        /* SPI WRITE n, LONGSTRING a() - the bytes of a long string, with
           no 255-byte cap and no copy.  Spelled out because a long
           string IS an integer array: written a() it is a numeric array
           and sends one byte per eight-byte cell, which is MMBasic's
           behaviour and stays. */
        struct flat f = lsref();

        emit(sfmt("{ const unsigned char *__b = mmc_tx_ls(%s, %s);",
                  f.ptr, n));
        emit(sfmt(bytesfmt, "__b"));
        emit("}");
        return;
    }
    if (is_array_arg()) {
        struct sym *sy = arrayref(1);
        struct flat f;

        if (sy->ty == TY_S) {
            cv_err(sfmt("%s needs a numeric array, and '%s' is a string "
                        "array", what, sy->name));
            return;
        }
        f = array_flat(sy);
        emit(sfmt("{ unsigned int *__b = mmc_buf_for(%s);", n));
        emit(sfmt("  mmc_tx_arr_%s(__b, %s, %s, %s);",
                  sy->ty == TY_I ? "i" : "f", n, f.ptr, f.cnt));
        emit(sfmt(callfmt, "__b"));
        emit("}");
        return;
    }
    v0 = expr();
    if (v0.ty == TY_S && !is_op(",", 0)) {
        /* A string: no copy, and no buffer.  MMBasic copies because its
           buffer is the only path it has; mmc_tx_str only checks the
           length and hands back where the bytes already are. */
        emit(sfmt("{ const unsigned char *__b = mmc_tx_str(%s, %s);",
                  v0.code, n));
        emit(sfmt(bytesfmt, "__b"));
        emit("}");
        return;
    }
    /* A list of expressions.  MMBasic requires as many as the count says
       and raises "Argument count" otherwise - which the old per-bus code
       did not check, so a short list left the driver reading past the
       buffer. */
    v[nv++] = as_int(v0);
    while (accept_op(",") && nv < 64)
        v[nv++] = as_int(expr());
    emit("{ unsigned int *__b;");
    emit(sfmt("  mmc_count(%s, %d);", n, nv));
    emit(sfmt("  __b = mmc_buf_for(%s);", n));
    for (i = 0; i < nv; i++)
        emit(sfmt("  __b[%d] = (unsigned int)(%s);", i, v[i]));
    emit(sfmt(callfmt, "__b"));
    emit("}");
}

static void comms_rx(const char *what, const char *n, const char *callfmt,
                     const char *bytesfmt)
{
    const char *tg[64];
    int nt = 0, i;
    struct tok *t;

    cv.uses_comms = 1;
    if (accept_kw("LONGSTRING")) {
        /* ... and the same as a destination, which is how a program
           reads more than 255 bytes back. */
        struct flat f = lsref();

        emit(sfmt("{ unsigned char *__b = mmc_rx_ls(%s, %s, %s);",
                  f.ptr, f.cnt, n));
        emit(sfmt(bytesfmt, "__b"));
        emit("}");
        return;
    }
    if (is_array_arg()) {
        struct sym *sy = arrayref(1);
        struct flat f;

        if (sy->ty == TY_S) {
            cv_err(sfmt("%s needs a numeric array, and '%s' is a string "
                        "array", what, sy->name));
            return;
        }
        f = array_flat(sy);
        /* Checked BEFORE the transfer, as GetCommsRxDest is: a read
           moves the bus, so a destination that cannot hold the answer
           has to be refused before it does. */
        emit(sfmt("{ unsigned int *__b = mmc_buf_for(%s);", n));
        emit(sfmt("  mmc_rx_fits(%s, %s);", f.cnt, n));
        emit(sfmt(callfmt, "__b"));
        emit(sfmt("  mmc_rx_arr_%s(%s, %s, __b, %s);",
                  sy->ty == TY_I ? "i" : "f", f.ptr, f.cnt, n));
        emit("}");
        return;
    }
    t = peek(0);
    /* a structure member goes to the list below, which takes a numeric
       one; a string member as the one destination is not translated
       (the reference bounds it by its own LENGTH) */
    if (t != NULL && t->kind == T_ID && !is_op(",", 1)
        && !struct_named(t->text)) {
        struct sym *s = reference(t->text, is_op("(", 1));

        wrote(s);
        if (s->ty == TY_S && !s->is_array) {
            cv.i++;
            emit(sfmt("{ unsigned int *__b = mmc_buf_for(%s);", n));
            emit(sfmt("  mmc_rx_strfits(%s);", n));
            emit(sfmt(callfmt, "__b"));
            emit(sfmt("  mmc_rx_str(%s, __b, %s);", s->acc, n));
            emit("}");
            return;
        }
    }
    /* A list of lvalues, one per value received - MMBasic's
       COMMS_RXD_LIST, which was missing here entirely.  A single scalar
       is the same form with one element, which is also MMBasic's rule
       that the count must then be 1. */
    tg[nt++] = lvalue_from_here(0);
    while (accept_op(",") && nt < 64)
        tg[nt++] = lvalue_from_here(0);
    emit("{ unsigned int *__b;");
    emit(sfmt("  mmc_count(%s, %d);", n, nt));
    emit(sfmt("  __b = mmc_buf_for(%s);", n));
    emit(sfmt(callfmt, "__b"));
    for (i = 0; i < nt; i++)
        emit(sfmt("  %s = __b[%d];", tg[i], i));
    emit("}");
}

/* mmb2c.py's do_i2c0.

     I2C WRITE addr, option, count, d1 [, d2 ...]
     I2C READ  addr, option, count, <destination>
     I2C CHECK addr

   The FIXED bus: GP20/GP21, the QWIIC socket and the DS3231 together.
   No SETPIN, no OPEN, no CLOSE - the pins are the board's and the
   controller is already running for the clock, which is why MMBasic's
   cmd_i2c has no pin test where cmd_i2c2 errors "Pin not set for I2C2".

   NOTHING HERE RAISES: MMBasic records the outcome in MM.I2C and
   returns.  See mmb_i2c.h. */
static void do_i2c0(void)
{
    const char *addr, *opt, *n;
    int wr;

    cv.i++;
    cv.uses_i2c0 = 1;
    if (accept_kw("CHECK")) {
        emit(sfmt("mmi2c0_check(%s);", as_int(expr())));
        return;
    }
    if (is_kw("OPEN", 0) || is_kw("CLOSE", 0)) {
        cv_err("the fixed I2C bus is always open - GP20/GP21 are the "
               "board's and the controller runs for the clock; OPEN and "
               "CLOSE are I2C2's");
        return;
    }
    wr = accept_kw("WRITE");
    if (!wr && !accept_kw("READ")) {
        cv_err("I2C takes WRITE, READ or CHECK");
        return;
    }
    addr = as_int(expr());
    expect_op(",");
    opt = as_int(expr());
    expect_op(",");
    n = as_int(expr());
    expect_op(",");
    cv.tmp_used = 1;
    if (wr)
        comms_tx("I2C WRITE", n,
                 sfmt("  mmi2c0_write(%s, %s, %s, %%s);", addr, opt, n),
                 sfmt("  mmi2c0_write_bytes(%s, %s, %s, %%s);",
                      addr, opt, n));
    else
        comms_rx("I2C READ", n,
                 sfmt("  mmi2c0_read(%s, %s, %s, %%s);", addr, opt, n),
                 sfmt("  mmi2c0_read_bytes(%s, %s, %s, %%s);",
                      addr, opt, n));
}

/* mmb2c.py's do_i2c2.

     I2C2 OPEN speed, timeout
     I2C2 WRITE addr, option, count, d1 [, d2 ...]
     I2C2 READ  addr, option, count, array()
     I2C2 CLOSE

   The second controller, on whatever header pins SETPIN gave it.
   MMBasic's split: the fixed bus needs no OPEN because it has fixed
   pins, and this one does because it has none. */
static void do_i2c2(void)
{
    const char *addr, *opt, *n;
    int wr;

    cv.i++;
    cv.uses_i2c = 1;
    if (accept_kw("CLOSE")) {
        emit("mmi2c_close();");
        return;
    }
    if (accept_kw("OPEN")) {
        const char *speed = as_int(expr());
        const char *tmo;
        expect_op(",");
        tmo = as_int(expr());
        emit(sfmt("mmi2c_open(__mmi2c_sda, __mmi2c_scl, %s, %s);",
                  speed, tmo));
        return;
    }
    wr = accept_kw("WRITE");
    if (!wr && !accept_kw("READ")) {
        cv_err("I2C2 takes OPEN, WRITE, READ or CLOSE");
        return;
    }
    addr = as_int(expr());
    expect_op(",");
    opt = as_int(expr());
    expect_op(",");
    n = as_int(expr());
    expect_op(",");
    cv.tmp_used = 1;
    /* All three of MMBasic's forms for the data, because its own BMP180
       example uses two of them in the same program: a list of byte
       expressions, a whole numeric array written a(), and a STRING -
       and the string is the interesting one, since STR2BIN() then pulls
       the sensor's 16- and 32-bit fields straight out of what was read.
       A read that only knew about arrays could not run that program at
       all. */
    if (wr)
        comms_tx("I2C2 WRITE", n,
                 sfmt("  mmi2c_write(%s, %s, %s, %%s);", addr, opt, n),
                 sfmt("  mmi2c_write_bytes(%s, %s, %s, %%s);",
                      addr, opt, n));
    else
        comms_rx("I2C2 READ", n,
                 sfmt("  mmi2c_read(%s, %s, %s, %%s);", addr, opt, n),
                 sfmt("  mmi2c_read_bytes(%s, %s, %s, %%s);",
                      addr, opt, n));
}

/* mmb2c.py's settick_id.  SETTICK's optional trailing timer number,
   1-4.  Absent is 1, which is MMBasic's irq = 0 when the argument is
   missing. */
static const char *settick_id(void)
{
    if (accept_op(","))
        return as_int(expr());
    return "1";
}

/* mmb2c.py's settick_pause.  SETTICK PAUSE|RESUME, target [, n].
   cmd_settick takes three arguments or five, reads n only from five, and
   never evaluates the target: PAUSE, 2 is timer 1, the 2 being the
   target.  With no target at all it is "Argument count". */
static void settick_pause(int resume)
{
    int depth = 0;

    if (!accept_op(",")) {
        emit("mm_error(\"Argument count\");");
        return;
    }
    while (!stmt_end() && !(depth == 0 && is_op(",", 0))) {
        if (is_op("(", 0))
            depth++;
        else if (is_op(")", 0))
            depth--;
        cv.i++;
    }
    emit(sfmt("mmi_settick_pause(%s, %d);", settick_id(), resume));
}

/* mmb2c.py's do_settick.

     SETTICK period, handler [, n]
     SETTICK 0, 0 [, n]          off
     SETTICK PAUSE|RESUME, target [, n]

   MMBasic counts milliseconds in an interrupt and fires when the count
   passes the period; this keeps a microsecond deadline and asks at the
   poll that is already happening.  The observable rules are copied:
   four timers, missed periods dropped rather than queued, and PAUSE
   freezing the time-to-go where it stands. */
static void do_settick(void)
{
    const char *ms, *fn;

    cv.i++;
    cv.uses_interrupts = 1;
    if (accept_kw("PAUSE")) {
        settick_pause(0);
        return;
    }
    if (accept_kw("RESUME")) {
        settick_pause(1);
        return;
    }
    ms = as_int(expr());
    expect_op(",");
    /* "SETTICK 0, 0" turns a timer off, and its handler slot is a
       literal 0 rather than a name - so the target is only resolved
       when there is one to resolve. */
    fn = int_target();
    if (!fn)
        return;
    emit(sfmt("mmi_settick(%s, %s, %s);", ms, fn, settick_id()));
}

/* mmb2c.py's setpin_pull.  MMBasic's optional PULLUP / PULLDOWN on an
   input SETPIN.  Absent means neither, which is MMBasic's default
   (External.c:1918-1935 leaves option = 0).  Hysteresis is not an
   option in either place - every digital input gets the Schmitt
   trigger. */
static const char *setpin_pull(void)
{
    if (!accept_op(","))
        return "0";
    if (accept_kw("PULLUP"))
        return "1";
    if (accept_kw("PULLDOWN"))
        return "-1";
    cv_err("SETPIN's last argument is PULLUP or PULLDOWN");
    return "0";
}

/* mmb2c.py's int_handler.  Resolve an interrupt target to the C
   function that is it.

   MMBasic's GetIntAddress (MM_Misc.c:10250) takes a SUB name, a label
   or a line number.  Only the SUB survives translation: compiled code
   cannot jump into the middle of a function from a poll site, so labels
   and line numbers are refused here with a clear message rather than
   half-working - the ON ERROR RESTART precedent.  The SUB is otherwise
   an ordinary generated function and may still be called normally.

   Returns NULL after cv_err, which does not return in the strict path
   but does in the lenient one. */
/* int_handler's checks on a name given as text - a serial port's
   interrupt, written inside its spec string */
static const char *handler_named(const char *name)
{
    struct routine *r;
    char *canon;
    int ty;

    canon = split_suffix(name, &ty);
    r = routine_get(canon);
    if (r == NULL) {
        cv_err(sfmt("no SUB called '%s' to handle the interrupt", name));
        return NULL;
    }
    if (r->is_func) {
        cv_err(sfmt("'%s' is a FUNCTION; an interrupt handler must be "
                    "a SUB", name));
        return NULL;
    }
    if (r->nparams) {
        cv_err(sfmt("interrupt handler '%s' must take no parameters",
                    name));
        return NULL;
    }
    return r->cname;
}

/* the interrupt a serial port's spec names, or NULL - mmb2c.py's
   com_interrupt */
static const char *com_interrupt(const char *spec)
{
    static const char *const opts[] = { "EVEN", "ODD", "INV", "DE", "OC",
                                        "9BIT", "S2", "7BIT", NULL };
    const char *f[32];
    char *buf, *p, *e;
    int nf = 0, r, o, k;

    p = (char *)strchr(spec, ':');   /* only buf, a copy, is written */
    if (p == NULL)
        return NULL;
    buf = sstr(p + 1);
    p = buf;
    for (;;) {
        e = strchr(p, ',');
        if (e)
            *e = 0;
        if (nf < 32)
            f[nf++] = stripped(p);
        if (!e)
            break;
        p = e + 1;
    }
    for (r = 0; r < 5; r++)
        for (o = 0; opts[o]; o++) {
            char *u;

            if (!nf)
                break;
            u = sstr(f[nf - 1]);
            for (k = 0; u[k]; k++)
                if (u[k] >= 'a' && u[k] <= 'z')
                    u[k] = (char)(u[k] - 32);
            if (strcmp(u, opts[o]) == 0)
                nf--;
        }
    if (nf >= 3 && f[2][0])
        return f[2];
    return NULL;
}

static const char *int_handler(void)
{
    struct tok *t = nxt();
    struct routine *r;
    char *canon;
    int ty;

    if (t->kind != T_ID) {
        cv_err("an interrupt handler must be the name of a SUB "
               "(MMBasic's labels and line numbers are not translated)");
        return NULL;
    }
    canon = split_suffix(t->up, &ty);
    r = routine_get(canon);
    if (r == NULL) {
        cv_err(sfmt("no SUB called '%s' to handle the interrupt",
                    t->text));
        return NULL;
    }
    if (r->is_func) {
        cv_err(sfmt("'%s' is a FUNCTION; an interrupt handler must be "
                    "a SUB", r->disp));
        return NULL;
    }
    if (r->nparams) {
        cv_err(sfmt("interrupt handler '%s' must take no parameters",
                    r->disp));
        return NULL;
    }
    return r->cname;
}

static void do_longstring(void)
{
    struct tok *t = nxt();
    const char *op;

    if (t->kind != T_ID)
        cv_err("LONGSTRING needs a sub-command");
    op = t->up;
    cv.uses_lstring = 1;

    if (strcmp(op, "CLEAR") == 0 || strcmp(op, "UCASE") == 0
        || strcmp(op, "LCASE") == 0) {
        struct flat f = lsref();
        if (strcmp(op, "CLEAR") == 0)
            emit(sfmt("mm_ls_clear(%s, %s);", f.ptr, f.cnt));
        else
            emit(sfmt("mm_ls_%s(%s);", lower(op), f.ptr));
        return;
    }

    if (strcmp(op, "APPEND") == 0 || strcmp(op, "REPLACE") == 0) {
        struct flat f = lsref();
        struct val v, st;
        expect_op(",");
        v = expr();
        if (v.ty != TY_S)
            cv_err("LONGSTRING %s needs a normal string", op);
        if (strcmp(op, "APPEND") == 0) {
            emit(sfmt("mm_ls_append(%s, %s, %s);", f.ptr, f.cnt,
                      v.code));
            return;
        }
        expect_op(",");
        st = expr();
        emit(sfmt("mm_ls_replace(%s, %s, %s, %s);",
                  f.ptr, f.cnt, v.code, as_int(st)));
        return;
    }

    if (strcmp(op, "LOAD") == 0) {
        struct flat f = lsref();
        struct val n, v;
        expect_op(",");
        n = expr();
        expect_op(",");
        v = expr();
        if (v.ty != TY_S)
            cv_err("LONGSTRING LOAD needs a normal string");
        emit(sfmt("mm_ls_load(%s, %s, %s, %s);",
                  f.ptr, f.cnt, as_int(n), v.code));
        return;
    }

    if (strcmp(op, "COPY") == 0 || strcmp(op, "CONCAT") == 0) {
        struct flat d = lsref();
        struct flat s;
        expect_op(",");
        s = lsref();
        emit(sfmt("mm_ls_%s(%s, %s, %s);",
                  lower(op), d.ptr, d.cnt, s.ptr));
        return;
    }

    if (strcmp(op, "LEFT") == 0 || strcmp(op, "RIGHT") == 0
        || strcmp(op, "MID") == 0) {
        struct flat d = lsref();
        struct flat s;
        struct val a;
        expect_op(",");
        s = lsref();
        expect_op(",");
        a = expr();
        if (strcmp(op, "MID") == 0) {
            const char *b = "-1LL";
            if (accept_op(","))
                b = as_int(expr());
            emit(sfmt("mm_ls_mid(%s, %s, %s, %s, %s);",
                      d.ptr, d.cnt, s.ptr, as_int(a), b));
            return;
        }
        emit(sfmt("mm_ls_%s(%s, %s, %s, %s);",
                  lower(op), d.ptr, d.cnt, s.ptr, as_int(a)));
        return;
    }

    if (strcmp(op, "RESIZE") == 0 || strcmp(op, "TRIM") == 0) {
        struct flat f = lsref();
        struct val n;
        expect_op(",");
        n = expr();
        emit(sfmt("mm_ls_%s(%s, %s, %s);",
                  lower(op), f.ptr, f.cnt, as_int(n)));
        return;
    }

    if (strcmp(op, "SETBYTE") == 0) {
        struct flat f = lsref();
        struct val n, v;
        expect_op(",");
        n = expr();
        expect_op(",");
        v = expr();
        emit(sfmt("mm_ls_setbyte(%s, %s, %s, %d, %s);",
                  f.ptr, f.cnt, as_int(n), cv.opt_base, as_int(v)));
        return;
    }

    if (strcmp(op, "PRINT") == 0) {
        const char *chan = "0";
        struct flat f;
        const char *nl = "1";
        if (is_op("#", 0)) {
            chan = channel();
            accept_op(",");
        }
        f = lsref();
        if (accept_op(";") || accept_op(","))
            nl = "0";
        emit(sfmt("mm_ls_print(%s, %s, %s);", chan, f.ptr, nl));
        return;
    }

    cv_err("LONGSTRING %s is not supported", t->text);
}

/* -- THREAD (MMBasic V8's threads) ------------------------------------
 *
 * The runtime is mmb_thread.c and the program's half mmb_thread.h;
 * PLAN-threads.md is the design.  A program that names THREAD gets the
 * poll sites (where the threads take turns) and the serviced waits, as
 * one that arms an interrupt does. */

/* ERASE, REDIM and CLEAR: refused while a thread runs, which may hold
   the address of the data in the middle of a statement. */
static void thread_solo(void)
{
    if (cv.uses_threads)
        emit("mm_thr_solo();");
}

/* THREAD LOCK's and THREAD WAIT's time limit: (given, ms). */
static void thread_limit(const char **has, const char **ms)
{
    if (accept_op(",")) {
        *has = "1";
        *ms = as_flt(expr());
        return;
    }
    *has = "0";
    *ms = "0.0";
}

static void do_thread(void)
{
    static const struct { const char *kw, *fn; } bare[] = {
        { "YIELD", "mm_thr_yield" }, { "EXIT", "mm_thr_exit" },
        { "HOLD", "mm_thr_hold" },
        { "RELEASE", "mm_thr_release" },
        { "LIST", "mm_thr_list" },
        { NULL, NULL }
    };
    static const struct { const char *kw, *fn; } one[] = {
        { "STOP", "mm_thr_stop" }, { "PAUSE", "mm_thr_pause" },
        { "RESUME", "mm_thr_resume" },
        { "SLICE", "mm_thr_slice" },
        { "UNLOCK", "mm_thr_unlock" },
        { NULL, NULL }
    };
    const char *k, *has, *ms;
    int j;

    cv.uses_threads = 1;
    cv.uses_interrupts = 1;
    cv.uses_wait = 1;
    if (accept_kw("START")) {
        thread_start();
        return;
    }
    for (j = 0; bare[j].kw != NULL; j++)
        if (accept_kw(bare[j].kw)) {
            emit(sfmt("%s();", bare[j].fn));
            return;
        }
    for (j = 0; one[j].kw != NULL; j++)
        if (accept_kw(one[j].kw)) {
            emit(sfmt("%s(%s);", one[j].fn, as_int(expr())));
            return;
        }
    if (accept_kw("PRIORITY")) {
        const char *n, *pr;

        n = as_int(expr());
        expect_op(",");
        pr = as_int(expr());
        emit(sfmt("mm_thr_priority(%s, %s);", n, pr));
        return;
    }
    if (accept_kw("SIZE")) {
        /* THREAD SIZE kb [, locals [, nest]], any of them blank.  The
           Python's list is unbounded and refused past three once it is
           read; the fourth and on are evaluated here too, so an error
           in one of them is still the one reported, and only not kept. */
        const char *vals[3];
        const char *v;
        int nvals = 0, given = 0;

        for (;;) {
            if (is_op(",", 0) || stmt_end())
                v = "-1LL";
            else {
                v = as_int(expr());
                given = 1;
            }
            if (nvals < 3)
                vals[nvals] = v;
            nvals++;
            if (!accept_op(","))
                break;
        }
        if (!given || nvals > 3)
            cv_err("syntax error");
        while (nvals < 3)
            vals[nvals++] = "-1LL";
        emit(sfmt("mm_thr_size(%s, %s, %s);", vals[0], vals[1], vals[2]));
        return;
    }
    if (accept_kw("LOCK")) {
        k = as_int(expr());
        thread_limit(&has, &ms);
        emit(sfmt("mmth_lock(%s, %s, %s);", k, has, ms));
        return;
    }
    if (accept_kw("WAIT")) {
        const char *kind = "MM_THR_THREAD";

        if (accept_kw("FLAG")) {
            kind = "MM_THR_FLAG";
            cv.uses_misc = 1;           /* FLAG()'s word */
        }
        k = as_int(expr());
        thread_limit(&has, &ms);
        emit(sfmt("(void)mmth_wait(%s, %s, %s, %s);", kind, k, has, ms));
        return;
    }
    cv_err("syntax error");
}

/* THREAD START n [SIZE kb] [LOCALS m] [NEST d] [PRIORITY p],
   sub [, argument ...].  The arguments are evaluated here and handed to
   the runtime by value; the thread's entry, written after the routines,
   takes them back and calls the SUB as a call statement would.  A global
   array goes by reference, named in the entry itself. */
static void thread_start(void)
{
    /* the Python's opt dict, by word: NULL is a word not given */
    static const char *const optw[] = {
        "SIZE", "LOCALS", "NEST", "PRIORITY", NULL
    };
    /* static, not on the stack: two lists are 2K or more, and this
       cannot be re-entered - a THREAD START is a statement */
    static struct arglist args, ent;
    struct arg spare;
    const char *opt[4];
    const char *pre[MAXARGS];
    const char *n, *w, *canon, *text, *name;
    struct tok *t;
    struct routine *r;
    int nargs = 0, npre = 0, v = 0, sfx, k, o;

    for (o = 0; o < 4; o++)
        opt[o] = NULL;
    n = as_int(expr());
    while (!is_op(",", 0)) {
        t = peek(0);
        w = (t != NULL && t->kind == T_ID) ? t->up : NULL;
        o = 4;
        if (w != NULL)
            for (o = 0; optw[o] != NULL; o++)
                if (strcmp(w, optw[o]) == 0)
                    break;
        if (o == 4 || opt[o] != NULL)
            cv_err("syntax error");
        cv.i += 1;
        opt[o] = as_int(expr());
    }
    expect_op(",");
    t = nxt();
    if (t->kind != T_ID)
        cv_err("expected the name of a SUB");
    canon = split_suffix(t->text, &sfx);
    r = routine_get(canon);
    if (r == NULL || r->is_func || sfx != TY_NONE)
        cv_late("%s is not a SUB", upper(t->text));
    /* Python's list is unbounded: past MAXARGS an argument is still
       read, into the spare, and counted - it is refused below either
       way, as it is there */
    while (accept_op(",")) {
        struct arg *a = nargs < MAXARGS ? &args.a[nargs] : &spare;

        if (is_op(",", 0) || stmt_end()) {
            a->kind = ARG_NONE;
            a->s = NULL;
            a->v.code = NULL;
            a->v.ty = TY_NONE;
            a->v.stype = NULL;
            a->v.tm = 0;
        } else
            arg_item(a);
        nargs++;
    }
    args.n = nargs < MAXARGS ? nargs : MAXARGS;
    if (nargs > 16)
        cv_late("Too many arguments for a thread");
    if (nargs > r->nparams)
        cv_err("too many arguments to '%s'", r->name);
    if (r->nparams > MAXARGS)
        mm_error("line %d: too many arguments", cv.lineno);
    ent.n = r->nparams;
    for (k = 0; k < r->nparams; k++) {
        struct sym *p = r->params[k];
        struct arg *a = (k < args.n) ? &args.a[k] : NULL;
        struct arg *e = &ent.a[k];
        struct val val;

        e->kind = ARG_NONE;
        e->s = NULL;
        e->v.code = NULL;
        e->v.ty = TY_NONE;
        e->v.stype = NULL;
        e->v.tm = 0;
        if (a == NULL || a->kind == ARG_NONE)
            continue;
        if (p->stype != NULL
            || ((a->kind == ARG_VAR || a->kind == ARG_ELEM)
                && a->s->stype != NULL))
            cv_late("Invalid argument for a thread");
        if (p->is_array) {
            if (a->kind != ARG_ARRAY)
                cv_err("'%s' expects a whole array here", r->name);
            if (a->s->is_param || strcmp(a->s->declared_in, "") != 0)
                cv_late("Only a global array can be passed to a thread");
            *e = *a;
            continue;
        }
        if (a->kind == ARG_ARRAY)
            cv_err("unexpected array argument");
        if (a->kind == ARG_VAR) {
            val.code = a->s->acc;
            val.ty = a->s->ty;
            val.stype = NULL;
            val.tm = 0;
        } else
            val = a->v;
        e->kind = ARG_VAL;
        if (p->ty == TY_S) {
            pre[npre++] = sfmt("mm_thr_args(%s);", as_str(val));
            e->v.code = sfmt("mm_thr_gets(%d)", v);
            e->v.ty = TY_S;
        } else if (p->ty == TY_I) {
            pre[npre++] = sfmt("mm_thr_argi(%s);", as_int(val));
            e->v.code = sfmt("mm_thr_geti(%d)", v);
            e->v.ty = TY_I;
        } else {
            pre[npre++] = sfmt("mm_thr_argf(%s);", as_flt(val));
            e->v.code = sfmt("mm_thr_getf(%d)", v);
            e->v.ty = TY_F;
        }
        v++;
    }
    text = emit_call(r, &ent).code;
    name = sfmt("__mm_thr_%d", cv.nthr_entries);
    if (cv.mode == M_EMIT) {
        GROW(cv.thr_entries, cv.nthr_entries, cv.cthr_entries);
        cv.thr_entries[cv.nthr_entries].name = pstr(name);
        cv.thr_entries[cv.nthr_entries].call = pstr(text);
        cv.nthr_entries++;
    }
    emit(sfmt("mm_thr_new(%s, %s, %s);", n,
              opt[0] ? opt[0] : "-1LL", opt[3] ? opt[3] : "-1LL"));
    if (opt[1] != NULL || opt[2] != NULL)
        emit(sfmt("mm_thr_size(-1LL, %s, %s);",
                  opt[1] ? opt[1] : "-1LL", opt[2] ? opt[2] : "-1LL"));
    for (k = 0; k < npre; k++)
        emit(pre[k]);
    emit(sfmt("mmth_go(%s);", name));
}

/* -- GOSUB / RETURN -------------------------------------------------- */

static const char *gosub_key(void)
{
    return cv.cur ? cv.cur->name : "";
}

static void do_gosub(void)
{
    struct tok *t = nxt();
    const char *canon = NULL;
    int sfx;

    if (t->kind == T_NUM && strcmp(t->up, "I") == 0)
        canon = t->text;
    else if (t->kind == T_ID)
        canon = split_suffix(t->text, &sfx);
    else
        cv_err("GOSUB needs a label or line number");
    emit_gosub(canon, t->text);
}

/* A jump to a label or line the program does not have.  The reference
 * finds out when the statement runs - findlabel's "Cannot find label",
 * findline's "Line number" - so that is when it is raised here too. */
/* findline's or findlabel's error for a target that is not there.
 * findlabel refuses a name of 32 characters or more before it looks. */
static const char *missing_msg(const char *canon)
{
    if (canon[0] >= '0' && canon[0] <= '9')
        return "Line number";
    if (strlen(canon) > 31)
        return "Label too long";
    return "Cannot find label";
}

static void missing_target(const char *canon, const char *what,
                           const char *disp)
{
    const char *msg = missing_msg(canon);

    cv_warn("%s %s: no such label or line - \"%s\" when the line runs",
            what, disp, msg);
    emit(sfmt("mm_error(\"%s\");", msg));
}

static void emit_gosub(const char *canon, const char *disp)
{
    struct label *l = label_rec(canon);
    const char *here, *there;
    int site;

    if (!l->placed) {
        missing_target(canon, "GOSUB", disp);
        return;
    }
    here = gosub_key();
    there = l->routine ? l->routine : "";
    if (strcmp(here, there) != 0)
        cv_err("GOSUB '%s' crosses a SUB/FUNCTION boundary; C cannot "
               "jump between functions, so move the target or use a "
               "SUB", disp);
    cv.gosub_n++;
    site = cv.gosub_n;
    l->used = 1;
    note_goto(canon);
    if (cv.mode == M_SCAN) {
        struct gsub *g = gsub_rec(here);
        GROW(g->sites, g->n, g->cap);
        g->sites[g->n++] = site;
    }
    cv.uses_misc = 1;
    emit(sfmt("mm_gosub_push(%d); goto %s;", site, clabel(canon)));
    raw(sfmt("__GR%d: ;", site));
}

static void do_return(void)
{
    struct gsub *g = gsub_find(gosub_key());
    int k;

    if (g == NULL || g->n == 0)
        cv_err("RETURN without any GOSUB in this part of the program");
    cv.uses_misc = 1;
    emit("switch (mm_gosub_pop()) {");
    for (k = 0; k < g->n; k++)
        emit(sfmt("    case %d: goto __GR%d;", g->sites[k],
                  g->sites[k]));
    emit("    default: mm_error(\"RETURN without GOSUB\");");
    emit("}");
}

/* -- DATA / READ / RESTORE ------------------------------------------- */

static void do_read(void)
{
    cv.uses_data = 1;
    if (accept_kw("SAVE")) {
        emit("mm_read_save();");
        return;
    }
    if (accept_kw("RESTORE")) {
        emit("mm_read_unsave();");
        return;
    }
    while (!stmt_end()) {
        struct tok *t = peek(0);
        if (t != NULL && t->kind == T_ID && is_op("(", 1)
            && is_op(")", 2)) {
            struct sym *sym = arrayref(1);
            struct flat f = array_flat(sym);
            char *k = newtmp("k");
            emit(sfmt("{ int %s; for (%s = 0; %s < %s; %s++)",
                      k, k, k, f.cnt, k));
            if (sym->ty == TY_S) {
                cv.reads_string = 1;
                emit(sfmt("    mm_sset((%s)[%s], mm_read_s()); }",
                          f.ptr, k));
            }
            else
                emit(sfmt("    (%s)[%s] = mm_read_%s(); }",
                          f.ptr, k, sym->ty == TY_I ? "i" : "f"));
            cv.tmp_used = 1;
        } else {
            int cap;
            struct val tgt = input_target(&cap);
            if (tgt.ty == TY_S) {
                cv.reads_string = 1;
                emit(swrite_cap(cap, tgt.code, "mm_read_s()"));
                cv.tmp_used = 1;
            } else {
                numwrite(tgt.code, sfmt("mm_read_%s()",
                                        tgt.ty == TY_I ? "i" : "f"),
                         tgt.ty, "=");
            }
        }
        if (!accept_op(","))
            break;
    }
}

/* -- TILEMAP --------------------------------------------------------- */

/* A label naming DATA, as TILEMAP CREATE and ATTR take one: the index
   of the item after it, which is what RESTORE resolves a label to.  The
   reference wants a name (isnamestart, "Expected label"), so a line
   number is not one here either. */
int data_label(const char *what)
{
    struct tok *t = nxt();
    const char *canon;
    struct label *l;
    int sfx;

    if (t->kind != T_ID)
        cv_err("%s: expected label", what);
    canon = split_suffix(t->text, &sfx);
    l = label_rec(canon);
    if (!l->has_data_at)
        cv_err("unknown label '%s' in %s", t->text, what);
    return l->data_at;
}

/* n comma-separated integer arguments, as C texts. */
void int_args(const char **out, int n)
{
    int k;

    out[0] = as_int(expr());
    for (k = 1; k < n; k++) {
        expect_op(",");
        out[k] = as_int(expr());
    }
}

/* One of DRAW3D CREATE's arrays: (first element, count). */
static struct flat d3_array(int ty)
{
    struct sym *s = arrayref(1);

    if (s->ty != ty)
        cv_err("DRAW3D: '%s' must be %s array", s->disp,
               ty == TY_F ? "a FLOAT" : "an INTEGER");
    return array_flat(s);
}

/* n [, n ...] as one statement.  Each call answers 1 to end it there,
 * as an error ends cmd_3D's loop over them.  HIDE skips an object
 * already hidden and goes on (PicoMite #132). */
static void d3_each(const char *fn, const char *pre)
{
    const char *calls = NULL, *call;

    for (;;) {
        call = sfmt("%s(%s%s)", fn, pre, as_int(expr()));
        calls = calls != NULL ? sfmt("%s || %s", calls, call) : call;
        if (!accept_op(","))
            break;
    }
    emit(sfmt("(void)(%s);", calls));
}

/* DRAW3D sub-command ... - Draw3D.c cmd_3D, in its order.  The engine
 * is mmb_draw3d.h, which says what each one does.  mmb2c.py's
 * do_draw3d. */
void do_draw3d(void)
{
    static const char *const kws[2] = { "SHOW", "WRITE" };
    const char *a[5];
    struct flat arr[6];
    struct tok *t;
    int k;

    cv.uses_draw3d = 1;
    if (accept_kw("CREATE")) {
        /* n, nv, nf, camera, vertices(), counts(), faces(), colours(),
           [edges()] [, fills()] - the edge colours' place must be there
           (argc >= 17) but may be empty */
        int_args(a, 4);
        for (k = 0; k < 4; k++) {
            expect_op(",");
            arr[k] = d3_array(k == 0 ? TY_F : TY_I);
        }
        expect_op(",");
        arr[4].ptr = arr[5].ptr = "(MMINTEGER *)0";
        arr[4].cnt = arr[5].cnt = "0";
        if (!(is_op(",", 0) || stmt_end()))
            arr[4] = d3_array(TY_I);
        if (accept_op(","))
            arr[5] = d3_array(TY_I);
        emit(sfmt("mmg3d_create(%s, %s, %s, %s, %s, %s, %s, %s, %s, %s, "
                  "%s, %s, %s, %s, %s, %s, %d);", a[0], a[1], a[2], a[3],
                  arr[0].ptr, arr[0].cnt, arr[1].ptr, arr[1].cnt,
                  arr[2].ptr, arr[2].cnt, arr[3].ptr, arr[3].cnt,
                  arr[4].ptr, arr[4].cnt, arr[5].ptr, arr[5].cnt,
                  cv.opt_base));
        return;
    }
    if (is_kw("DIAGNOSE", 0))
        cv_err("DRAW3D DIAGNOSE is not translated: it prints in the "
               "firmware's own number formats, which are not PRINT's");
    if (accept_kw("LIGHT")) {
        int_args(a, 5);
        emit(sfmt("mmg3d_light(%s, %s, %s, %s, %s);", a[0], a[1], a[2],
                  a[3], a[4]));
        return;
    }
    for (k = 0; k < 2; k++) {
        if (accept_kw(kws[k])) {
            /* n, x, y, z [, nonormals [, depthmode]] */
            const char *nn = "0LL", *dm = "0LL";

            int_args(a, 4);
            if (accept_op(",")) {
                if (!(is_op(",", 0) || stmt_end()))
                    nn = as_int(expr());
                if (accept_op(","))
                    dm = as_int(expr());
            }
            emit(sfmt("mmg3d_show(%s, %s, %s, %s, %s, %s, %d);", a[0],
                      a[1], a[2], a[3], nn, dm, k == 0));
            return;
        }
    }
    if (accept_kw("SET")) {
        /* SET FLAGS n, flag, face, count [, face, count ...] */
        const char *calls = NULL, *face, *nbr, *call;

        if (!accept_kw("FLAGS"))
            cv_err("DRAW3D SET FLAGS expected");
        int_args(a, 2);
        while (accept_op(",")) {
            face = as_int(expr());
            expect_op(",");
            nbr = as_int(expr());
            call = sfmt("mmg3d_flags(%s, %s, %s, %s)", a[0], a[1], face,
                        nbr);
            calls = calls != NULL ? sfmt("%s || %s", calls, call) : call;
        }
        if (calls == NULL)
            cv_err("DRAW3D SET FLAGS needs a face and a count");
        emit(sfmt("(void)(%s);", calls));
        return;
    }
    if (accept_kw("ROTATE")) {
        struct sym *q = arrayref(1);
        struct flat qf;

        if (q->ty != TY_F)
            cv_err("Argument 1 must be a 5 element floating point array");
        qf = array_flat(q);
        expect_op(",");
        d3_each("mmg3d_rotate", sfmt("%s, %s, ", qf.ptr, qf.cnt));
        return;
    }
    if (accept_kw("HIDE")) {
        if (accept_kw("ALL"))
            emit("mmg3d_hideall();");
        else
            d3_each("mmg3d_hide", "");
        return;
    }
    if (accept_kw("RESET")) {
        d3_each("mmg3d_reset", "");
        return;
    }
    if (accept_kw("RESTORE")) {
        d3_each("mmg3d_restore", "");
        return;
    }
    if (accept_kw("CLOSE")) {
        if (accept_kw("ALL"))
            emit("mmg3d_closeall();");
        else
            d3_each("mmg3d_close", "");
        return;
    }
    if (accept_kw("CAMERA")) {
        /* n, viewplane [, x [, y [, panx [, pany]]]], any of the last
           four left empty for 0 */
        const char *n, *vp, *rest[4];

        n = as_int(expr());
        expect_op(",");
        vp = as_flt(expr());
        rest[0] = rest[1] = "0.0";
        rest[2] = rest[3] = "0LL";
        k = 0;
        while (k < 4 && accept_op(",")) {
            if (!(is_op(",", 0) || stmt_end()))
                rest[k] = k < 2 ? as_flt(expr()) : as_int(expr());
            k++;
        }
        emit(sfmt("mmg3d_camera(%s, %s, %s, %s, %s, %s);", n, vp, rest[0],
                  rest[1], rest[2], rest[3]));
        return;
    }
    t = peek(0);
    cv_err("DRAW3D %s is not translated", t != NULL ? t->text : "");
}

void do_tilemap(void)
{
    /* TILEMAP CREATE label, id, slot, tw, th, tpr, cols, rows
       TILEMAP LOAD file$, id, slot, tw, th, tpr
       TILEMAP ATTR label, id, n
       TILEMAP DESTROY id
       TILEMAP SET id, col, row, tile
       TILEMAP DRAW id, dest, vx, vy, sx, sy, vw, vh [, t]
       TILEMAP SCROLL id, dx, dy
       TILEMAP VIEW id, x, y
       TILEMAP CLOSE
       TILEMAP SPRITE CREATE id, map, tile, x, y
       TILEMAP SPRITE MOVE id, x, y
       TILEMAP SPRITE SET id, tile
       TILEMAP SPRITE DRAW dest, t
       TILEMAP SPRITE DESTROY id
       TILEMAP SPRITE CLOSE

       cmd_tilemap (graphics/TileMap.c), engine in mmb_tilemap.h.  The
       label comes FIRST in CREATE and ATTR - the reference parses it
       before getcsargs sees the rest - and it resolves here to the
       DATA index RESTORE would use, so the run time reads the same
       table the program's own READ does.  Every range is checked at
       run time as the reference's getint does; the destination letter
       is fb_buf's N, F or L. */
    const char *a[7];
    const char *n, *dst, *blank;
    int at;

    cv.uses_tilemap = 1;
    cv.uses_blit = 1;
    cv.uses_flash = 1;
    cv.uses_data = 1;
    if (is_kw("CREATE", 1)) {
        cv.i += 2;
        at = data_label("TILEMAP CREATE");
        expect_op(",");
        int_args(a, 7);
        emit(sfmt("mmt_create(%d, %s, %s, %s, %s, %s, %s, %s);",
                  at, a[0], a[1], a[2], a[3], a[4], a[5], a[6]));
        return;
    }
    if (is_kw("LOAD", 1)) {
        /* TILEMAP LOAD file$, id, slot, tw, th, tpr (PicoMite
           dba7552): CREATE with the map from a text file */
        struct val v;

        cv.i += 2;
        v = expr();
        if (v.ty != TY_S)
            cv_err("TILEMAP LOAD wants a file name");
        expect_op(",");
        int_args(a, 5);
        emit(sfmt("mmt_load(%s, %s, %s, %s, %s, %s);",
                  v.code, a[0], a[1], a[2], a[3], a[4]));
        return;
    }
    if (is_kw("ATTR", 1)) {
        cv.i += 2;
        at = data_label("TILEMAP ATTR");
        expect_op(",");
        int_args(a, 2);
        emit(sfmt("mmt_attr(%d, %s, %s);", at, a[0], a[1]));
        return;
    }
    if (is_kw("DESTROY", 1)) {
        cv.i += 2;
        n = as_int(expr());
        emit(sfmt("mmt_destroy(%s);", n));
        return;
    }
    if (is_kw("SET", 1)) {
        cv.i += 2;
        int_args(a, 4);
        emit(sfmt("mmt_set(%s, %s, %s, %s);", a[0], a[1], a[2], a[3]));
        return;
    }
    if (is_kw("DRAW", 1)) {
        cv.i += 2;
        n = as_int(expr());
        expect_op(",");
        dst = fb_buf();
        expect_op(",");
        int_args(a, 6);
        blank = "-1LL";
        if (accept_op(","))
            blank = as_int(expr());
        emit(sfmt("mmt_draw(%s, %s, %s, %s, %s, %s, %s, %s, %s);",
                  n, dst, a[0], a[1], a[2], a[3], a[4], a[5], blank));
        return;
    }
    if (is_kw("SCROLL", 1)) {
        cv.i += 2;
        int_args(a, 3);
        emit(sfmt("mmt_scroll(%s, %s, %s);", a[0], a[1], a[2]));
        return;
    }
    if (is_kw("VIEW", 1)) {
        cv.i += 2;
        int_args(a, 3);
        emit(sfmt("mmt_view(%s, %s, %s);", a[0], a[1], a[2]));
        return;
    }
    if (is_kw("CLOSE", 1)) {
        cv.i += 2;
        emit("mmt_close();");
        return;
    }
    if (is_kw("SPRITE", 1)) {
        if (is_kw("CREATE", 2)) {
            cv.i += 3;
            int_args(a, 5);
            emit(sfmt("mmts_create(%s, %s, %s, %s, %s);",
                      a[0], a[1], a[2], a[3], a[4]));
            return;
        }
        if (is_kw("MOVE", 2)) {
            cv.i += 3;
            int_args(a, 3);
            emit(sfmt("mmts_move(%s, %s, %s);", a[0], a[1], a[2]));
            return;
        }
        if (is_kw("SET", 2)) {
            cv.i += 3;
            int_args(a, 2);
            emit(sfmt("mmts_set(%s, %s);", a[0], a[1]));
            return;
        }
        if (is_kw("DRAW", 2)) {
            cv.i += 3;
            dst = fb_buf();
            expect_op(",");
            blank = as_int(expr());
            emit(sfmt("mmts_draw(%s, %s);", dst, blank));
            return;
        }
        if (is_kw("DESTROY", 2)) {
            cv.i += 3;
            n = as_int(expr());
            emit(sfmt("mmts_destroy(%s);", n));
            return;
        }
        if (is_kw("CLOSE", 2)) {
            cv.i += 3;
            emit("mmts_close();");
            return;
        }
        cv_err("unknown TILEMAP SPRITE form");
    }
    cv_err("unknown TILEMAP form");
}

static void do_restore(void)
{
    cv.uses_data = 1;
    struct tok *t;
    const char *canon = NULL;
    struct label *l;
    struct val v;
    int sfx, single;

    if (stmt_end()) {
        emit("mm_restore(0);");
        return;
    }
    /* One token to the end of the statement: a line number, or a name
       that is a label first and a variable second (cmd_restore, PicoMite
       #103) - resolved here, as before. */
    t = peek(0);
    cv.i++;
    single = stmt_end();
    cv.i--;
    if (single && t->kind == T_NUM && strcmp(t->up, "I") == 0)
        canon = t->text;
    else if (single && t->kind == T_ID) {
        canon = split_suffix(t->text, &sfx);
        if (!label_rec(canon)->has_data_at && sym_lookup(canon) != NULL)
            canon = NULL;               /* a variable: the expression below */
    }
    if (canon != NULL) {
        cv.i++;
        l = label_rec(canon);
        if (!l->has_data_at) {
            missing_target(canon, "RESTORE", t->text);
            return;
        }
        emit(sfmt("mm_restore(%d);", l->data_at));
        return;
    }
    /* Anything else is an expression, evaluated when the statement runs:
       a string names a label, a number a line - RESTORE l$, RESTORE
       CHOICE(n = 1, "one", "two"), RESTORE b + 20.  The program carries
       a table of its labels for it. */
    v = expr();
    cv.uses_restore_expr = 1;
    if (v.ty == TY_S)
        emit(sfmt("mm_restore_name(%s, __mmb_rtab_k, __mmb_rtab_at);",
                  v.code));
    else
        emit(sfmt("mm_restore_line(%s, __mmb_rtab_k, __mmb_rtab_at);",
                  as_int(v)));
}

/* -- SORT ------------------------------------------------------------ */

static void do_sort(void)
{
    struct sym *sym = arrayref(1);
    struct flat f = array_flat(sym);
    const char *idx = "NULL";
    const char *flags = "0";
    const char *start = sfmt("%d", cv.opt_base);
    const char *count = "-1";
    const char *kind;

    if (accept_op(",")) {
        if (!(is_op(",", 0) || stmt_end())) {
            struct sym *isym = arrayref(1);
            if (isym->ty != TY_I)
                cv_err("the SORT index array must be an integer array");
            idx = array_flat(isym).ptr;
        }
        if (accept_op(",")) {
            if (!(is_op(",", 0) || stmt_end()))
                flags = as_int(expr());
            if (accept_op(",")) {
                if (!(is_op(",", 0) || stmt_end()))
                    start = as_int(expr());
                if (accept_op(",")) {
                    if (!stmt_end())
                        count = as_int(expr());
                }
            }
        }
    }
    kind = sym->ty == TY_I ? "i" : sym->ty == TY_F ? "f" : "s";
    cv.uses_sort = 1;
    emit(sfmt("mm_sort_%s(%s, %s, %s, (int)(%s), (int)(%s), (int)(%s));",
              kind, f.ptr, idx, f.cnt, start, count, flags));
}

/* -- PIXEL, the array form -------------------------------------------- */

/* The smallest of some element counts, as a C expression.

   Textually identical counts collapse to one term, which is the usual
   case - the arrays are dimensioned together - so this normally emits
   no comparison at all. */
static const char *shortest(const char **counts, int n)
{
    const char *seen[3];
    int nseen = 0, i, j;
    const char *e;

    for (i = 0; i < n; i++) {
        for (j = 0; j < nseen; j++)
            if (strcmp(seen[j], counts[i]) == 0)
                break;
        if (j == nseen)
            seen[nseen++] = counts[i];
    }
    e = seen[0];
    for (i = 1; i < nseen; i++)
        e = sfmt("((%s) < (%s) ? (%s) : (%s))", e, seen[i], e, seen[i]);
    return e;
}

/* PIXEL xa(), ya() [, c | ca()] - MMBasic's array form.

   Draw.c cmd_pixel, the branch it takes when getargaddress reports more
   than one element.  One call for the whole run: a syscall costs 1.3us
   and a pixel store 15ns, so plotting point by point spends its time
   crossing into the kernel rather than drawing.

   One deviation from MMBasic, and only in a program that is already
   wrong: it takes the count from the Y array and clamps it to the
   colour array, so an X array shorter than Y is read past its end.
   This takes the shortest of the three.  For arrays dimensioned
   together - every correct program - they agree. */
static void do_pixels(void)
{
    struct sym *xsym, *ysym;
    struct flat xf, yf;
    const char *cfp = "NULL", *cip = "NULL", *rgb = "MM_CUR";
    const char *counts[3];
    int ncounts = 0;
    const char *xfp, *xip, *yfp, *yip;

    xsym = arrayref(1);
    xf = array_flat(xsym);
    expect_op(",");
    ysym = arrayref(1);
    yf = array_flat(ysym);
    if (xsym->ty == TY_S)
        cv_err("PIXEL needs numeric coordinate arrays, and '%s' is a "
               "string array", xsym->name);
    if (ysym->ty == TY_S)
        cv_err("PIXEL needs numeric coordinate arrays, and '%s' is a "
               "string array", ysym->name);
    counts[ncounts++] = xf.cnt;
    counts[ncounts++] = yf.cnt;
    if (accept_op(",") && !stmt_end()) {
        if (is_array_arg()) {
            struct sym *csym = arrayref(1);
            struct flat cf = array_flat(csym);
            if (csym->ty == TY_S)
                cv_err("the PIXEL colour array must be numeric, and '%s' "
                       "is a string array", csym->name);
            if (csym->ty == TY_F)
                cfp = cf.ptr;
            else
                cip = cf.ptr;
            counts[ncounts++] = cf.cnt;
        } else {
            /* a single colour for the whole run - MMBasic's nc == 1 */
            rgb = as_int(expr());
        }
    }
    if (xsym->ty == TY_F) { xfp = xf.ptr; xip = "NULL"; }
    else                  { xfp = "NULL"; xip = xf.ptr; }
    if (ysym->ty == TY_F) { yfp = yf.ptr; yip = "NULL"; }
    else                  { yfp = "NULL"; yip = yf.ptr; }
    emit(sfmt("mm_pixels(%s, %s, %s, %s, %s, %s, %s, %s);",
              xfp, xip, yfp, yip, cfp, cip, rgb,
              shortest(counts, ncounts)));
}

/* -- INC / CAT / ERASE ----------------------------------------------- */

static void do_inc(void)
{
    int cap;
    struct val tgt = input_target(&cap);
    struct val v;

    if (accept_op(",")) {
        v = expr();
    } else {
        v.code = "1LL";
        v.ty = TY_I;
    }
    if (tgt.ty == TY_S) {
        if (v.ty != TY_S)
            cv_err("INC on a string needs a string increment");
        emit(swrite_cap(cap, tgt.code,
                        sfmt("mm_scat(%s, %s)", tgt.code, v.code)));
        cv.tmp_used = 1;
    } else if (tgt.ty == TY_I) {
        numwrite(tgt.code, as_int(v), TY_I, "+=");
    } else {
        numwrite(tgt.code, as_flt(v), TY_F, "+=");
    }
}

static void do_cat(void)
{
    int cap;
    struct val tgt = input_target(&cap);
    struct val v;

    if (tgt.ty != TY_S)
        cv_err("CAT needs a string variable");
    expect_op(",");
    v = expr();
    if (v.ty != TY_S)
        cv_err("CAT needs a string to append");
    emit(swrite_cap(cap, tgt.code,
                    sfmt("mm_scat(%s, %s)", tgt.code, v.code)));
    cv.tmp_used = 1;
}

static void do_erase(void)
{
    int warned = 0;

    while (!stmt_end()) {
        struct tok *t = peek(0);
        struct sym *sym;
        if (t == NULL || t->kind != T_ID)
            cv_err("ERASE needs a variable name");
        sym = reference(t->text, 0);
        cv.i++;
        if (accept_op("("))
            expect_op(")");
        if (sym->is_array && sym->dynamic && !sym->is_param) {
            /* This one really is given back: its elements are on the
               heap, so ERASE frees them and leaves it undimensioned,
               exactly as the interpreter's erase() does. */
            const char *old = newtmp("ae");
            cv.tmp_used = 1;
            emit(sfmt("{ void *%s = %s;", old, sym->acc));
            emit(sfmt("  %s = 0; %s[0] = 0;", sym->acc, sym->bacc));
            emit(sfmt("  if (%s) mm_lfree(%s); }", old, old));
        } else {
            if (!warned) {
                cv_warn("ERASE zeroes the variable; static storage "
                        "cannot be handed back the way the "
                        "interpreter does");
                warned = 1;
            }
            emit(zero_of(sym));
        }
        if (!accept_op(","))
            break;
    }
}

char *zero_of(struct sym *sym)
{
    if (sym->stype != NULL) {
        if (sym->is_array)
            return sfmt("memset(%s, 0, sizeof %s);", sym->acc,
                        sym->acc);
        return sfmt("memset(&%s, 0, sizeof %s);", sym->acc, sym->acc);
    }
    if (sym->is_array) {
        struct flat f = array_flat(sym);
        cv.uses_array = 1;
        if (sym->ty == TY_S)
            return sfmt("mm_arr_set_s(%s, %s, \"\\000\" \"\");",
                        f.ptr, f.cnt);
        return sfmt("mm_arr_set_%s(%s, %s, 0);",
                    sym->ty == TY_I ? "i" : "f", f.ptr, f.cnt);
    }
    if (sym->ty == TY_S)
        return sfmt("%s[0] = 0; %s[1] = 0;", sym->acc, sym->acc);
    return sfmt("%s = 0;", sym->acc);
}

/* -- ON ERROR --------------------------------------------------------- */

/* ABORT | CLEAR | IGNORE | SKIP [n]  (cmd_on, Commands.c:8299).  SKIP with
 * no count is 2 and SKIP n is n+1, because the ON ERROR statement
 * decrements the counter itself at its own end - so the count reaches the
 * next statement intact. */
static void do_on_error(void)
{
    struct tok *w = peek(0);
    const char *kw = (w != NULL && w->kind == T_ID) ? w->up : "";
    const char *n = "1";
    int mode;
    int nlit;

    if (strcmp(kw, "RESTART") == 0)
        cv_err("ON ERROR RESTART reboots the machine; a compiled "
               "program has no equivalent");
    if (strcmp(kw, "ABORT") == 0)
        mode = 0;
    else if (strcmp(kw, "CLEAR") == 0)
        mode = 1;
    else if (strcmp(kw, "IGNORE") == 0)
        mode = 2;
    else if (strcmp(kw, "SKIP") == 0)
        mode = 3;
    else {
        cv_err("ON ERROR ABORT|CLEAR|IGNORE|SKIP [n]");
        return;
    }
    cv.i += 1;
    cv.uses_onerror = 1;
    if (mode == 2)
        cv.onerror_global = 1;
    nlit = -1;
    if (mode == 3 && peek(0) != NULL && !is_op(":", 0)) {
        struct tok *w2 = peek(0);
        struct tok *w3 = peek(1);
        int alldig = (w2->kind == T_NUM && strcmp(w2->up, "I") == 0
                      && *w2->text);
        const char *p;

        if (alldig)
            for (p = w2->text; *p; p++)
                if (*p < '0' || *p > '9')
                    alldig = 0;
        if (alldig && (w3 == NULL ||
                       (w3->kind == T_OP && strcmp(w3->text, ":") == 0))) {
            nlit = atoi(w2->text);
            n = pstr(w2->text);
            cv.i += 1;
        } else {
            /* the count is a run-time value: the window cannot be laid
               out at compile time, so arm the whole program */
            n = as_int(expr());
            cv.onerror_global = 1;
        }
    } else if (mode == 3)
        nlit = 1;
    if (nlit >= 0)
        cv.err_window_pending = nlit;
    emit(sfmt("mm_on_error(%d, %s);", mode, n));
}

/* -- ON nbr GOTO ----------------------------------------------------- */

#define MAXTARGETS 128

static void do_on_goto(void)
{
    struct val v = expr();
    int is_gosub = 0;
    const char *targets[MAXTARGETS];
    int ntargets = 0;
    int k;

    if (accept_kw("GOSUB"))
        is_gosub = 1;
    else if (!accept_kw("GOTO"))
        cv_err("ON <expr> GOTO|GOSUB label, label, ...");
    for (;;) {
        struct tok *t = nxt();
        const char *canon = NULL;
        struct label *l;
        int sfx;
        if (t->kind == T_NUM && strcmp(t->up, "I") == 0)
            canon = t->text;
        else if (t->kind == T_ID)
            canon = split_suffix(t->text, &sfx);
        else
            cv_err("ON ... GOTO needs labels");
        l = label_rec(canon);
        if (l->placed) {
            l->used = 1;
            note_goto(canon);
        } else
            /* an error only when this arm is chosen, as findlabel's is
               there (FUZIX issue #20) */
            cv_warn("ON ... %s %s: no such label or line - \"%s\" when it "
                    "is chosen", is_gosub ? "GOSUB" : "GOTO", t->text,
                    missing_msg(canon));
        if (ntargets >= MAXTARGETS)
            mm_error("line %d: too many ON GOTO targets", cv.lineno);
        targets[ntargets++] = canon;
        if (!accept_op(","))
            break;
    }
    if (is_gosub) {
        /* each arm is its own GOSUB site so that RETURN lands
         * correctly */
        char *sel = newtmp("on");
        emit(sfmt("{ int %s = (int)(%s);", sel, as_int(v)));
        cv.indent++;
        for (k = 0; k < ntargets; k++) {
            emit(sfmt("if (%s == %d) {", sel, k + 1));
            cv.indent++;
            if (label_rec(targets[k])->placed)
                emit_gosub(targets[k], targets[k]);
            else
                emit(sfmt("mm_error(\"%s\");", missing_msg(targets[k])));
            cv.indent--;
            emit("}");
        }
        cv.indent--;
        emit("}");
        return;
    }
    emit(sfmt("switch ((int)(%s)) {", as_int(v)));
    for (k = 0; k < ntargets; k++) {
        if (label_rec(targets[k])->placed)
            emit(sfmt("    case %d: goto %s;", k + 1, clabel(targets[k])));
        else
            emit(sfmt("    case %d: mm_error(\"%s\"); break;", k + 1,
                      missing_msg(targets[k])));
    }
    emit("    default: break;");
    emit("}");
}

/* -- ARRAY / MATH whole array commands ------------------------------- */

/* C_MUL has two spellings in MMBasic and C_MULT is the older one;
   cmd_math checks for both.  The value is the C operator. */
static const struct { const char *kw; char op; } ccomb[] = {
    { "C_ADD", '+' }, { "C_SUB", '-' }, { "C_MUL", '*' },
    { "C_MULT", '*' }, { "C_DIV", '/' }, { "C_AND", '&' },
    { "C_OR", '|' },  { "C_XOR", '^' }, { NULL, 0 }
};

static void do_array_cmd(int is_math)
{
    struct tok *t = nxt();
    const char *op;
    int k;

    if (t->kind != T_ID)
        cv_err("ARRAY/MATH needs a sub-command");
    op = t->up;
    for (k = 0; ccomb[k].kw; k++) {
        if (strcmp(op, ccomb[k].kw) != 0)
            continue;
        /* MATH C_ADD a(), b(), c()   - c(i) = a(i) op b(i)
         *
         * MATH only: MMBasic has these in cmd_math and nowhere else,
         * so ARRAY C_ADD is a syntax error there and is one here.
         *
         * The loops live in mmb_math.h, included only by a program that
         * asks for one - the same bargain as the graphics and pin
         * headers.  Not the runtime: fourteen one-line loops would be
         * fourteen more wrappers in bcrun and fourteen more names in
         * its table, carried by every program on the machine whether or
         * not it says C_ADD. */
        {
            struct sym *a, *b, *c;
            struct flat af, bf, cf;

            if (!is_math)
                cv_err("%s is a MATH sub-command, not an ARRAY one", op);
            a = arrayref(1);
            expect_op(",");
            b = arrayref(1);
            expect_op(",");
            c = arrayref(1);
            if (a->ty == TY_S || b->ty == TY_S || c->ty == TY_S)
                cv_err("%s does not apply to a string array", op);
            if (a->ty != b->ty || b->ty != c->ty)
                cv_err("%s needs all three arrays to be the same type",
                       op);
            af = array_flat(a);
            bf = array_flat(b);
            cf = array_flat(c);
            cv.uses_math = 1;
            emit(sfmt("mmg_carr_%s(%s, %s, %s, %s, %s, %s, '%c');",
                      a->ty == TY_I ? "i" : "f",
                      af.ptr, af.cnt, bf.ptr, bf.cnt, cf.ptr, cf.cnt,
                      ccomb[k].op));
        }
        return;
    }
    if (strcmp(op, "SET") == 0) {
        struct val val = expr();
        struct sym *sym;
        struct flat f;
        expect_op(",");
        sym = arrayref(1);
        f = array_flat(sym);
        cv.uses_array = 1;
        if (sym->ty == TY_S) {
            if (val.ty != TY_S)
                cv_err("a string array needs a string value");
            emit(sfmt("mm_arr_set_s(%s, %s, %s);", f.ptr, f.cnt,
                      val.code));
        } else if (sym->ty == TY_I) {
            emit(sfmt("mm_arr_set_i(%s, %s, %s);", f.ptr, f.cnt,
                      as_int(val)));
        } else {
            emit(sfmt("mm_arr_set_f(%s, %s, %s);", f.ptr, f.cnt,
                      as_flt(val)));
        }
        return;
    }
    if (strcmp(op, "ADD") == 0 || strcmp(op, "SCALE") == 0) {
        /* ARRAY ADD src(), v, dst()   and   MATH SCALE src(), v, dst()
         *
         * SCALE is MATH's alone: `ARRAY SCALE` answers "Unknown
         * command" on a real MMBasic, because cmd_array has no such
         * sub-command and only cmd_math does. */
        struct sym *src, *dst;
        struct val val;
        struct flat sf, df;
        if (strcmp(op, "SCALE") == 0 && !is_math)
            cv_err("SCALE is a MATH sub-command, not an ARRAY one");
        src = arrayref(1);
        expect_op(",");
        val = expr();
        expect_op(",");
        dst = arrayref(1);
        if (src->ty != dst->ty && (src->ty == TY_S || dst->ty == TY_S))
            cv_err("%s needs both arrays to be the same type", op);
        sf = array_flat(src);
        df = array_flat(dst);
        cv.uses_array = 1;
        if (src->ty != dst->ty) {
            /* a float array into an integer one or the other way:
               MMBasic takes any mix (array_add, cmd_math SCALE) */
            emit(sfmt("mm_arr_%s_%s(%s, %s, %s, %s, %s);", lower(op),
                      src->ty == TY_F ? "fi" : "if", sf.ptr, sf.cnt,
                      as_flt(val), df.ptr, df.cnt));
            return;
        }
        if (src->ty == TY_S) {
            if (strcmp(op, "SCALE") == 0)
                cv_err("SCALE does not apply to a string array");
            if (val.ty != TY_S)
                cv_err("a string array needs a string value");
            emit(sfmt("mm_arr_add_s(%s, %s, %s, %s, %s);",
                      sf.ptr, sf.cnt, val.code, df.ptr, df.cnt));
            return;
        }
        {
            const char *fn = sfmt("mm_arr_%s_%s", lower(op),
                                  src->ty == TY_I ? "i" : "f");
            const char *cval;

            if (strcmp(op, "SCALE") == 0 && src->ty == TY_I
                && val.ty == TY_F) {
                /* a float scale on integers rounds each product, not
                   the scale (MATHS.c:1599) */
                fn = "mm_arr_scalef_i";
                cval = as_flt(val);
            } else
                cval = src->ty == TY_I ? as_int(val) : as_flt(val);
            emit(sfmt("%s(%s, %s, %s, %s, %s);",
                      fn, sf.ptr, sf.cnt, cval, df.ptr, df.cnt));
        }
        return;
    }
    if (strcmp(op, "CLAMP") == 0) {
        /* MATH CLAMP in(), lo, hi, out() - every element limited to
           lo..hi, any mix of integer and float (cmd_math CLAMP, MATH
           only).  The limits are evaluated before the out() array, as
           the reference's getnumber calls are. */
        struct sym *src, *dst;
        struct val lo, hi;
        struct flat sf, df;

        if (!is_math)
            cv_err("CLAMP is a MATH sub-command, not an ARRAY one");
        src = arrayref(1);
        expect_op(",");
        lo = expr();
        expect_op(",");
        hi = expr();
        expect_op(",");
        dst = arrayref(1);
        if (src->ty == TY_S || dst->ty == TY_S)
            cv_err("CLAMP does not apply to a string array");
        sf = array_flat(src);
        df = array_flat(dst);
        cv.uses_array = 1;
        emit(sfmt("mm_arr_clamp(%s, %d, %s, %s, %s, %s, %d, %s);",
                  sf.ptr, src->ty == TY_I, sf.cnt, as_flt(lo), as_flt(hi),
                  df.ptr, dst->ty == TY_I, df.cnt));
        return;
    }
    if (strcmp(op, "POWER") == 0) {
        /* MATH POWER a(), n, b()  - b(i) = a(i) ^ n
         *
         * MATH only, as the C_ operations are: cmd_math has it and
         * cmd_array does not.  Shaped exactly like ADD and SCALE, and
         * refuses mixed types for the same reason they do. */
        struct sym *src, *dst;
        struct val val;
        struct flat sf, df;

        if (!is_math)
            cv_err("POWER is a MATH sub-command, not an ARRAY one");
        src = arrayref(1);
        expect_op(",");
        val = expr();
        expect_op(",");
        dst = arrayref(1);
        if (src->ty == TY_S || dst->ty == TY_S)
            cv_err("POWER does not apply to a string array");
        if (src->ty != dst->ty)
            cv_err("POWER needs both arrays to be the same type "
                   "(MMBasic converts between integer and float here; "
                   "this does not, as ARRAY ADD does not)");
        sf = array_flat(src);
        df = array_flat(dst);
        cv.uses_math = 1;
        emit(sfmt("mmg_pow_%s(%s, %s, %s, %s, %s);",
                  src->ty == TY_I ? "i" : "f",
                  sf.ptr, sf.cnt, as_flt(val), df.ptr, df.cnt));
        return;
    }
    if (strcmp(op, "SHIFT") == 0) {
        /* MATH SHIFT a%(), n, b%() [, U]
         *
         * Integer arrays only - "Argument 1 must be an integer array"
         * is MMBasic's own refusal, made here because the types are
         * known before the program runs. */
        struct sym *src, *dst;
        struct flat sf, df;
        const char *n;
        const char *unsgn = "0";

        if (!is_math)
            cv_err("SHIFT is a MATH sub-command, not an ARRAY one");
        src = arrayref(1);
        if (src->ty != TY_I)
            cv_err("Argument 1 must be an integer array");
        expect_op(",");
        n = as_int(expr());
        expect_op(",");
        dst = arrayref(1);
        if (dst->ty != TY_I)
            cv_err("Argument 3 must be an integer array");
        if (accept_op(",")) {
            /* BARE U, not "U" - checked on a real MMBasic, where the
             * quoted form silently gives the ARITHMETIC shift:
             * checkstring compares the argument's own text, and the
             * quotes are part of it.  That is a wrong answer rather
             * than an error there, so this refuses it instead of
             * copying the silence. */
            if (!accept_kw("U"))
                cv_err("MATH SHIFT's fourth argument is U, unquoted "
                       "(a real MMBasic ignores \"U\" and shifts "
                       "arithmetically)");
            unsgn = "1";
        }
        sf = array_flat(src);
        df = array_flat(dst);
        cv.uses_math = 1;
        emit(sfmt("mmg_shift(%s, %s, %s, %s, %s, %s);",
                  sf.ptr, sf.cnt, n, df.ptr, df.cnt, unsgn));
        return;
    }
    if (strcmp(op, "V_NORMALISE") == 0 || strcmp(op, "V_CROSS") == 0) {
        /* MATH V_NORMALISE a(), b()      b = a / |a|
         * MATH V_CROSS     a(), b(), c() c = a x b
         *
         * One-dimensional float arrays: parsefloatarray takes 1 for its
         * dimension count in both.  array_line enforces the rank and
         * hands back the count MMBasic counts - the REACHABLE elements,
         * which is one fewer per dimension than ours under BASE 1. */
        struct sym *arrs[3];
        struct flat fl[3];
        int want = strcmp(op, "V_NORMALISE") == 0 ? 2 : 3;
        int n = 0, k;
        const char *args = NULL;

        if (!is_math)
            cv_err("%s is a MATH sub-command, not an ARRAY one", op);
        arrs[n++] = arrayref(1);
        while (accept_op(",")) {
            if (n == 3)
                cv_err("MATH %s takes %d arrays", op, want);
            arrs[n++] = arrayref(1);
        }
        if (n != want)
            cv_err("MATH %s takes %d arrays", op, want);
        for (k = 0; k < n; k++)
            if (arrs[k]->ty != TY_F)
                cv_err("Argument %d must be a floating point array", k + 1);
        for (k = 0; k < n; k++) {
            fl[k] = array_line(arrs[k]);
            args = args ? sfmt("%s, %s, %s", args, fl[k].ptr, fl[k].cnt)
                        : sfmt("%s, %s", fl[k].ptr, fl[k].cnt);
        }
        cv.uses_math = 1;
        emit(sfmt("%s(%s);",
                  want == 2 ? "mmg_vnorm" : "mmg_vcross", args));
        return;
    }
    if (strcmp(op, "WINDOW") == 0) {
        /* MATH WINDOW in(), outmin, outmax, out() [, minvar, maxvar]
         *
         * Any rank, and any mix of float and integer between in and
         * out - which is the point of the statement rather than an
         * accident, so all four combinations are here where ARRAY ADD
         * refuses them.  The last two are both or neither, and receive
         * the INPUT's own range. */
        struct sym *src, *dst;
        struct flat sf, df;
        struct wvar lo, hi;
        const char *omin, *omax, *fn;
        int have = 0;

        if (!is_math)
            cv_err("WINDOW is a MATH sub-command, not an ARRAY one");
        src = arrayref(1);
        expect_op(",");
        omin = as_flt(expr());
        expect_op(",");
        omax = as_flt(expr());
        expect_op(",");
        dst = arrayref(1);
        if (src->ty == TY_S || dst->ty == TY_S)
            cv_err("MATH WINDOW needs numeric arrays");
        if (accept_op(",")) {
            lo = window_var();
            expect_op(",");
            hi = window_var();
            have = 1;
        }
        sf = array_flat(src);
        df = array_flat(dst);
        fn = sfmt("mmg_window_%s%s", src->ty == TY_I ? "i" : "f",
                  dst->ty == TY_I ? "i" : "f");
        cv.uses_math = 1;
        if (!have) {
            emit(sfmt("%s(%s, %s, %s, %s, %s, %s, NULL, NULL);",
                      fn, sf.ptr, sf.cnt, omin, omax, df.ptr, df.cnt));
            return;
        }
        {
            const char *a = newtmp("wlo");
            const char *b = newtmp("whi");

            cv.tmp_used = 1;
            emit(sfmt("{ MMFLOAT %s, %s;", a, b));
            emit(sfmt("  %s(%s, %s, %s, %s, %s, %s, &%s, &%s);",
                      fn, sf.ptr, sf.cnt, omin, omax, df.ptr, df.cnt,
                      a, b));
            /* An INTEGER target rounds, as an assignment to an integer
               does (FloatToInt64, 9749c83); it was the truncating cast
               6.03.02 had. */
            emit(sfmt("  %s = %s;", lo.acc,
                      lo.ty == TY_F ? a : sfmt("mm_toint(%s)", a)));
            emit(sfmt("  %s = %s;", hi.acc,
                      hi.ty == TY_F ? b : sfmt("mm_toint(%s)", b)));
            emit("}");
        }
        return;
    }
    if (strcmp(op, "Q_INVERT") == 0 || strcmp(op, "Q_MULT") == 0
        || strcmp(op, "Q_ROTATE") == 0) {
        /* MATH Q_INVERT q(), n()
         * MATH Q_MULT   q1(), q2(), n()
         * MATH Q_ROTATE q(), v(), n()
         *
         * A quaternion is FIVE floats - w, x, y, z and the magnitude
         * taken out of them - so every array here is one-dimensional
         * and exactly five long.  The length is checked in the header
         * rather than here because a run-time DIM has no length until
         * then; for a DIMmed array the count is a constant and cc1
         * folds the test away. */
        struct sym *arrs[3];
        struct flat fl;
        int want = strcmp(op, "Q_INVERT") == 0 ? 2 : 3;
        int n = 0, k;
        const char *args = NULL;
        const char *fn;

        if (!is_math)
            cv_err("%s is a MATH sub-command, not an ARRAY one", op);
        arrs[n++] = arrayref(1);
        while (accept_op(",")) {
            if (n == 3)
                cv_err("MATH %s takes %d arrays", op, want);
            arrs[n++] = arrayref(1);
        }
        if (n != want)
            cv_err("MATH %s takes %d arrays", op, want);
        for (k = 0; k < n; k++)
            if (arrs[k]->ty != TY_F)
                cv_err("Argument %d must be a 5 element floating point "
                       "array", k + 1);
        for (k = 0; k < n; k++) {
            fl = array_line(arrs[k]);
            args = args ? sfmt("%s, %s, %s", args, fl.ptr, fl.cnt)
                        : sfmt("%s, %s", fl.ptr, fl.cnt);
        }
        cv.uses_math = 1;
        fn = strcmp(op, "Q_INVERT") == 0 ? "mmg_q_invert"
           : strcmp(op, "Q_MULT") == 0 ? "mmg_q_mult" : "mmg_q_rotate";
        emit(sfmt("%s(%s);", fn, args));
        return;
    }
    if (strcmp(op, "Q_CREATE") == 0 || strcmp(op, "Q_EULER") == 0
        || strcmp(op, "Q_VECTOR") == 0) {
        /* MATH Q_CREATE theta, x, y, z, q()
         * MATH Q_EULER  yaw, pitch, roll, q()
         * MATH Q_VECTOR x, y, z, q()
         *
         * OPTION ANGLE applies to the angles of the first two, as it
         * does to SIN and COS.  Q_CREATE halves theta on the way in -
         * cmd_math writes `theta / 2.0 / optionangle`, one division
         * done once - and Q_EULER NEGATES the yaw, which is the
         * reference's convention rather than a slip. */
        const char *nums[4];
        struct sym *q;
        struct flat qf;
        int nnum = strcmp(op, "Q_CREATE") == 0 ? 4 : 3;
        int k;
        const char *fn;
        const char *args;

        if (!is_math)
            cv_err("%s is a MATH sub-command, not an ARRAY one", op);
        nums[0] = as_flt(expr());
        for (k = 1; k < nnum; k++) {
            expect_op(",");
            nums[k] = as_flt(expr());
        }
        expect_op(",");
        q = arrayref(1);
        if (q->ty != TY_F)
            cv_err("Argument 4 must be a 5 element floating point array");
        if (strcmp(op, "Q_CREATE") == 0) {
            nums[0] = sfmt("(%s) / 2.0", nums[0]);
            if (cv.opt_angle != NULL)
                nums[0] = sfmt("((%s) / %s)", nums[0], cv.opt_angle);
            fn = "mmg_q_create";
        } else if (strcmp(op, "Q_EULER") == 0) {
            nums[0] = sfmt("(-(%s))", nums[0]);
            if (cv.opt_angle != NULL) {
                nums[0] = sfmt("((%s) / %s)", nums[0], cv.opt_angle);
                nums[1] = sfmt("((%s) / %s)", nums[1], cv.opt_angle);
                nums[2] = sfmt("((%s) / %s)", nums[2], cv.opt_angle);
            }
            fn = "mmg_q_euler";
        } else {
            fn = "mmg_q_vector";
        }
        qf = array_line(q);
        args = nums[0];
        for (k = 1; k < nnum; k++)
            args = sfmt("%s, %s", args, nums[k]);
        cv.uses_math = 1;
        emit(sfmt("%s(%s, %s, %s);", fn, args, qf.ptr, qf.cnt));
        return;
    }
    if (strcmp(op, "M_TRANSPOSE") == 0 || strcmp(op, "M_MULT") == 0
        || strcmp(op, "M_INVERSE") == 0) {
        /* MATH M_TRANSPOSE a(), b()
         * MATH M_MULT     a(), b(), c()
         * MATH M_INVERSE  a(), b()
         *
         * Two-dimensional float arrays throughout, which is
         * parsefloatarray's own restriction here (a dimension count of
         * 2 in every one of them).  array_plane hands back MMBasic's
         * own pair of names - dims[0] is the COLUMN count and dims[1]
         * the row count - and the shape rules are checked at run time
         * because a run-time DIM has no shape until then. */
        struct sym *arrs[3];
        struct plane pl;
        int want = strcmp(op, "M_MULT") == 0 ? 3 : 2;
        int n = 0, k;
        const char *args = NULL;
        const char *fn;

        if (!is_math)
            cv_err("%s is a MATH sub-command, not an ARRAY one", op);
        arrs[n++] = arrayref(1);
        while (accept_op(",")) {
            if (n == 3)
                cv_err("MATH %s takes %d arrays", op, want);
            arrs[n++] = arrayref(1);
        }
        if (n != want)
            cv_err("MATH %s takes %d arrays", op, want);
        for (k = 0; k < n; k++)
            if (arrs[k]->ty != TY_F)
                cv_err("Argument %d must be a floating point array", k + 1);
        for (k = 0; k < n; k++) {
            pl = array_plane(arrs[k]);
            args = args ? sfmt("%s, %s, %s, %s", args, pl.ptr, pl.nc, pl.nr)
                        : sfmt("%s, %s, %s", pl.ptr, pl.nc, pl.nr);
        }
        cv.uses_math = 1;
        fn = strcmp(op, "M_TRANSPOSE") == 0 ? "mmg_mtrans"
           : strcmp(op, "M_MULT") == 0 ? "mmg_mmult" : "mmg_minv";
        emit(sfmt("%s(%s);", fn, args));
        return;
    }
    if (strcmp(op, "V_MULT") == 0) {
        /* MATH V_MULT a(), b(), c()  - a matrix by a vector
         *
         * a is two-dimensional; b and c are one-dimensional, b as long
         * as a's COLUMN count and c as long as its row count. */
        struct sym *m, *v, *o;
        struct plane mp;
        struct flat vf, of;

        if (!is_math)
            cv_err("V_MULT is a MATH sub-command, not an ARRAY one");
        m = arrayref(1);
        expect_op(",");
        v = arrayref(1);
        expect_op(",");
        o = arrayref(1);
        if (m->ty != TY_F)
            cv_err("Argument 1 must be a floating point array");
        if (v->ty != TY_F)
            cv_err("Argument 2 must be a floating point array");
        if (o->ty != TY_F)
            cv_err("Argument 3 must be a floating point array");
        mp = array_plane(m);
        vf = array_line(v);
        of = array_line(o);
        cv.uses_math = 1;
        emit(sfmt("mmg_vmult(%s, %s, %s, %s, %s, %s, %s);",
                  mp.ptr, mp.nc, mp.nr, vf.ptr, vf.cnt, of.ptr, of.cnt));
        return;
    }
    if (strcmp(op, "V_ROTATE") == 0) {
        /* MATH V_ROTATE xo, yo, angle, xin(), yin(), xout(), yout()
         *
         * Four one-dimensional arrays of one type.  The angle goes in
         * divided by OPTION ANGLE's multiplier, as SIN and COS do -
         * cmd_math divides by `optionangle` before the cos and sin, and
         * this is the same division at the same place. */
        struct sym *arrs[4];
        struct flat fl;
        const char *ox, *oy, *ang, *args;
        int n = 0, k, ty;

        if (!is_math)
            cv_err("V_ROTATE is a MATH sub-command, not an ARRAY one");
        ox = as_flt(expr());
        expect_op(",");
        oy = as_flt(expr());
        expect_op(",");
        ang = as_flt(expr());
        if (cv.opt_angle != NULL)
            ang = sfmt("((%s) / %s)", ang, cv.opt_angle);
        while (accept_op(",")) {
            if (n == 4)
                cv_err("MATH V_ROTATE takes four arrays: xin(), yin(), "
                       "xout(), yout()");
            arrs[n++] = arrayref(1);
        }
        if (n != 4)
            cv_err("MATH V_ROTATE takes four arrays: xin(), yin(), "
                   "xout(), yout()");
        ty = arrs[0]->ty;
        if (ty == TY_S)
            cv_err("MATH V_ROTATE needs numeric arrays");
        for (k = 0; k < 4; k++)
            if (arrs[k]->ty != ty)
                cv_err("MATH V_ROTATE needs all four arrays to be the "
                       "same type (MMBasic takes any mix; this does not)");
        args = sfmt("%s, %s, %s", ox, oy, ang);
        for (k = 0; k < 4; k++) {
            fl = array_line(arrs[k]);
            args = sfmt("%s, %s, %s", args, fl.ptr, fl.cnt);
        }
        cv.uses_math = 1;
        emit(sfmt("mmg_vrotate%s(%s);", ty == TY_I ? "_i" : "", args));
        return;
    }
    if (strcmp(op, "V_PRINT") == 0 || strcmp(op, "M_PRINT") == 0) {
        /* MATH V_PRINT a() [, HEX]   one line
         * MATH M_PRINT a()           one line per row
         *
         * HEX is a literal, and only for an integer array: the
         * reference raises "Trying to print a float in HEX" at run
         * time, which is a translate-time refusal here. */
        struct sym *sym;
        int hexed = 0;

        if (!is_math)
            cv_err("%s is a MATH sub-command, not an ARRAY one", op);
        sym = arrayref(1);
        if (sym->ty == TY_S)
            cv_err("MATH %s needs a numeric array", op);
        if (accept_op(",")) {
            struct tok *h = nxt();

            if (h->kind != T_ID || strcmp(h->up, "HEX") != 0)
                cv_err("MATH %s's second argument is HEX", op);
            if (strcmp(op, "M_PRINT") == 0)
                cv_err("MATH M_PRINT takes one argument");
            if (sym->ty == TY_F)
                cv_err("Trying to print a float in HEX");
            hexed = 1;
        }
        cv.uses_math = 1;
        if (strcmp(op, "V_PRINT") == 0) {
            struct flat f = array_line(sym);

            if (sym->ty == TY_I)
                emit(sfmt("mmg_vprint_i(%s, %s, %d);",
                          f.ptr, f.cnt, hexed ? 16 : 10));
            else
                emit(sfmt("mmg_vprint_f(%s, %s);", f.ptr, f.cnt));
            return;
        }
        {
            struct plane p = array_plane(sym);

            emit(sfmt("mmg_mprint_%s(%s, %s, %s, %s);",
                      sym->ty == TY_I ? "i" : "f",
                      p.ptr, p.nc, p.nr, p.stride));
        }
        return;
    }
    if (strcmp(op, "SLICE") == 0 || strcmp(op, "INSERT") == 0) {
        /* ARRAY SLICE  from(), i1, , i3, to()     - read one line out
         * ARRAY INSERT into(), i1, , i3, from()   - write one line in
         *
         * MATH SLICE and MATH INSERT are the same two commands:
         * MMBasic's cmd_math calls array_slice and array_insert, the
         * very functions cmd_slice and cmd_insert call.
         *
         * Exactly one index is left blank, and that is the dimension
         * the line runs along.  The blank is a comma with nothing
         * before it, so it is recognised by finding a comma where an
         * expression should have started - and the array at the end is
         * recognised the way PIXEL recognises its array form, by the
         * a() spelling. */
        struct sym *arr, *line;
        const char *parts[MAXARGS];
        int nparts = 0, blank = -1;
        struct vec v;
        struct flat lf;
        const char *sfx;

        arr = arrayref(1);
        expect_op(",");
        while (!is_array_arg()) {
            if (nparts >= MAXARGS)
                cv_err("ARRAY %s: too many indices", op);
            if (is_op(",", 0)) {
                if (blank >= 0)
                    cv_err("ARRAY %s: only one index can be omitted", op);
                blank = nparts;
                parts[nparts++] = NULL;
            } else {
                const char *ix = as_int(expr());

                parts[nparts] = ix_check(arr, nparts, ix);
                nparts++;
            }
            if (!accept_op(","))
                cv_err("ARRAY %s wants the one-dimensional array last, "
                       "written b()", op);
        }
        line = arrayref(1);
        if (blank < 0)
            cv_err("ARRAY %s: leave one index blank to say which "
                   "dimension the line runs along", op);
        if (arr->ty != line->ty)
            cv_err("ARRAY %s needs both arrays to be the same type "
                   "(MMBasic converts between integer and float here; "
                   "this does not, as ARRAY ADD does not)", op);
        v = array_vector(arr, parts, nparts, blank);
        lf = array_line(line);
        sfx = arr->ty == TY_I ? "i" : (arr->ty == TY_F ? "f" : "s");
        cv.uses_array = 1;
        if (strcmp(op, "SLICE") == 0)
            emit(sfmt("mm_arr_copy_%s(%s, 1, %s, %s, %s, %s);",
                      sfx, lf.ptr, v.ptr, v.step, v.cnt, lf.cnt));
        else
            emit(sfmt("mm_arr_copy_%s(%s, %s, %s, 1, %s, %s);",
                      sfx, v.ptr, v.step, lf.ptr, v.cnt, lf.cnt));
        return;
    }
    if (strcmp(op, "RANDOMIZE") == 0) {
        /* MATH RANDOMIZE seeds the Mersenne Twister, and ONLY that -
           it has nothing to do with RND.  This used to call
           mm_randomize and so reseeded RND's generator, which made a
           seeded program reproducible here and hardware-random on a
           PicoMite.

           With no argument the reference seeds from the clock
           (4861a1a); it used to leave the generator alone. */
        if (!is_math)
            cv_err("RANDOMIZE is a MATH sub-command here; the bare "
                   "RANDOMIZE statement is a no-op, as it is on an "
                   "RP2350");
        cv.uses_mt = 1;
        if (stmt_end())
            emit("mmg_mt_randomize(0, 0);");
        else
            emit(sfmt("mmg_mt_randomize(%s, 1);", as_int(expr())));
        return;
    }
    cv_err("MATH/ARRAY %s is not supported", t->text);
}

/* -- files ----------------------------------------------------------- */

static void do_open(void)
{
    struct tok *t0 = peek(0);
    const char *lit = (t0 != NULL && t0->kind == T_STR && is_kw("AS", 1))
                      ? pstr(t0->text) : NULL;
    struct val name = expr();
    struct tok *t;
    const char *mode;
    const char *fn;

    if (name.ty != TY_S)
        cv_err("OPEN needs a file name string");
    if (!accept_kw("FOR")) {
        /* OPEN comspec$ AS #n - a serial port (Serial.c SerialOpen):
           "port:baud,buffer,interrupt,level,options".  The interrupt is
           a SUB named inside the string, so it can be armed only when
           the string is written out here; the runtime refuses one in a
           spec it is given otherwise. */
        const char *handler = NULL, *nm;

        if (!accept_kw("AS"))
            cv_err("OPEN comspec$ AS #n");
        if (is_kw("GPS", 0))
            cv_err("OPEN comspec$ AS GPS is not translated");
        fn = channel();
        if (lit != NULL) {
            nm = com_interrupt(lit);
            if (nm != NULL)
                handler = handler_named(nm);
        }
        emit(sfmt("mm_open_com(%s, %s, %d);", name.code, fn,
                  lit != NULL ? 1 : 0));
        if (handler != NULL) {
            cv.uses_interrupts = 1;
            emit(sfmt("mmi_com_int(%s, %s);", fn, handler));
        }
        return;
    }
    t = nxt();
    if (t->kind != T_ID || (strcmp(t->up, "INPUT") != 0
                            && strcmp(t->up, "OUTPUT") != 0
                            && strcmp(t->up, "APPEND") != 0
                            && strcmp(t->up, "RANDOM") != 0))
        cv_err("OPEN mode must be INPUT, OUTPUT, APPEND or RANDOM");
    mode = sfmt("MM_F_%s", t->up);
    if (!accept_kw("AS"))
        cv_err("OPEN ... FOR ... AS #n");
    fn = channel();
    emit(sfmt("mm_open(%s, %s, %s);", name.code, mode, fn));
}

static void do_close(void)
{
    while (!stmt_end()) {
        const char *fn = channel();
        emit(sfmt("mm_close(%s);", fn));
        if (!accept_op(","))
            break;
    }
}

static void do_fileword(const char *up)
{
    struct val v;

    if (strcmp(up, "FILES") == 0) {
        if (stmt_end()) {
            emit("mm_files(\"\\000\" \"\");");
            return;
        }
        v = expr();
        if (v.ty != TY_S)
            cv_err("FILES needs a file specification string");
        emit(sfmt("mm_files(%s);", v.code));
        skip_statement();        /* an optional sort order */
        return;
    }
    v = expr();
    if (v.ty != TY_S)
        cv_err("%s needs a string", up);
    emit(sfmt("mm_%s(%s);", lower(up), v.code));
    skip_statement();            /* KILL's optional 'all' */
}

/* A variable, possibly an array element, that INPUT can write. */
/*
 * A variable, possibly an array element, that INPUT can write.
 *
 * *cap comes back as the LENGTH of a string array element and 0 for
 * everything else - a plain string has room for its NUL and takes
 * mm_sset.
 */
struct val input_target(int *cap)
{
    struct tok *t = nxt();
    struct sym *sym;
    struct val r;
    int is_arr;
    int sfx;
    const char *canon;

    *cap = 0;
    if (t->kind != T_ID)
        cv_err("INPUT needs a variable");
    canon = split_suffix(t->text, &sfx);
    /* INSIDE A FUNCTION, ITS OWN NAME IS A VARIABLE - the return
       value - and CAT, INC and INPUT write it like any other.
       Without this the write went to an invisible implied GLOBAL of
       the same name: PETSCII Robots' path$() builds its result with
       `Cat path$, "/" + f$`, so every file path came back as the
       bare directory and loadimage read a DIRECTORY as its BMP -
       "not a BMP file" with a file that was perfectly good. */
    if (cv.cur != NULL && cv.cur->is_func
        && strcmp(canon, cv.cur->name) == 0 && !is_op("(", 0)) {
        if (sfx != TY_NONE && sfx != cv.cur->ty)
            cv_err("'%s' is %s but used as %s", canon,
                   tyname_of(cv.cur->ty), tyname_of(sfx));
        r.code = retacc();
        r.ty = cv.cur->ty;
        return r;
    }
    /* a structure member: a string one is LENGTH bytes with no NUL, the
       capacity a LENGTH array element has */
    {
        struct mpres res;

        if (member_target(t, &res)) {
            if (res.kind == MP_NUM) {
                r.code = res.code;
                r.ty = res.ty;
                return r;
            }
            if (res.kind == MP_STR) {
                member_written(res.code, 0);
                r.code = res.code;
                r.ty = TY_S;
                *cap = (int)res.slen;
                return r;
            }
            cv_err("a whole structure cannot be written here");
        }
    }
    is_arr = is_op("(", 0);
    sym = reference(t->text, 0);
    wrote(sym);
    if (sym->is_const)
        cv_err("'%s' is a CONST", sym->name);
    if (is_arr) {
        if (!sym->is_array)
            cv_err("'%s' is not an array", sym->name);
        r.code = index_of(sym);
        r.ty = sym->ty;
        *cap = sym->alen;
        return r;
    }
    if (sym->is_array)
        cv_err("cannot INPUT into a whole array");
    r.code = sym->acc;
    r.ty = sym->ty;
    return r;
}

static void do_input(void)
{
    const char *chan = "0";

    if (is_op("#", 0)) {
        chan = channel();
        accept_op(",");
    } else {
        struct tok *t = peek(0);
        if (t != NULL && t->kind == T_STR
            && (is_op(";", 1) || is_op(",", 1))) {
            cv.i++;
            emit(sfmt("mm_pr_s(%s);", c_string_literal(t->text)));
            if (is_op(";", 0))
                emit("mm_pr_s(\"\\002\" \"? \");");
            cv.i++;
        } else {
            emit("mm_pr_s(\"\\002\" \"? \");");
        }
    }
    emit(sfmt("mm_input_line(%s);", chan));
    while (!stmt_end()) {
        int cap;
        struct val tgt = input_target(&cap);
        if (tgt.ty == TY_S)
            emit(swrite_cap(cap, tgt.code, "mm_input_next()"));
        else if (tgt.ty == TY_I)
            numwrite(tgt.code, "mm_atoi(mm_input_next())", TY_I, "=");
        else
            numwrite(tgt.code, "mm_atof(mm_input_next())", TY_F, "=");
        cv.tmp_used = 1;
        if (!accept_op(","))
            break;
    }
}

static void do_line_input(void)
{
    const char *chan = "0";
    struct val tgt;
    int cap;

    if (is_op("#", 0)) {
        chan = channel();
        accept_op(",");
    } else {
        struct tok *t = peek(0);
        if (t != NULL && t->kind == T_STR
            && (is_op(",", 1) || is_op(";", 1))) {
            cv.i++;
            emit(sfmt("mm_pr_s(%s);", c_string_literal(t->text)));
            cv.i++;
        }
    }
    tgt = input_target(&cap);
    if (tgt.ty != TY_S)
        cv_err("LINE INPUT needs a string variable");
    emit(swrite_cap(cap, tgt.code, sfmt("mm_getline(%s)", chan)));
    cv.tmp_used = 1;
}

/* -- assignment / sub call ------------------------------------------- */

/* Scan ahead over an optional bracketed index for a top level '='. */
static int looks_like_assignment(void)
{
    int j = cv.i;

    if (j >= cv.ntoks || cv.toks[j].kind != T_ID)
        return 0;
    j++;
    if (j < cv.ntoks && cv.toks[j].kind == T_OP
        && strcmp(cv.toks[j].text, "(") == 0) {
        int depth = 0;
        while (j < cv.ntoks) {
            struct tok *tk = &cv.toks[j];
            if (tk->kind == T_OP && strcmp(tk->text, "(") == 0) {
                depth++;
            } else if (tk->kind == T_OP && strcmp(tk->text, ")") == 0) {
                depth--;
                if (depth == 0) {
                    j++;
                    break;
                }
            }
            j++;
        }
    }
    return j < cv.ntoks && cv.toks[j].kind == T_OP
        && strcmp(cv.toks[j].text, "=") == 0;
}

/* Past the rest of a statement being translated, stopping where
 * stmt_end() does - at an ELSE too, which belongs to the IF. */
static void skip_to_stmt_end(void)
{
    while (!stmt_end())
        cv.i++;
}

static void do_assign_or_call(void)
{
    struct tok *t = peek(0);
    int sfx;
    char *canon = split_suffix(t->text, &sfx);

    if (strcmp(t->up, "MID$") == 0 && !looks_like_assignment()) {
        /* MID$(s$, n, m) = x$   -- looks_like_assignment cannot see
         * it */
    }
    if (routine_get(canon) != NULL && !looks_like_assignment()) {
        struct routine *r;
        struct arglist args;
        struct val v;
        cv.i++;
        r = routine_get(canon);
        if (r->is_func) {
            /* A FUNCTION is not a command (edc7999).  No '=' follows the
             * name, so the tokeniser put no LET in front, and
             * ExecuteProgram's FindSubFun for a SUB finds nothing:
             * StandardError(36), before any argument is evaluated.  The
             * statement ends at an ELSE too, which must survive. */
            cv_warn("'%s' is a FUNCTION, not a command: \"Unknown "
                    "command\" when the line runs", r->name);
            skip_to_stmt_end();
            emit("mm_error(\"Unknown command\");");
            return;
        }
        call_args(0, &args);
        v = emit_call(r, &args);
        emit(sfmt("%s;", v.code));
        return;
    }
    if (strcmp(t->up, "MID$") == 0) {
        do_mid_assign();
        return;
    }
    if (peek(1) == NULL || is_op(":", 1) || is_kw("ELSE", 1)) {
        /* A name and nothing more is no assignment - the tokeniser puts a
           LET only before name = - and not a SUB, so it is
           ExecuteProgram's StandardError(36) when the line runs; one of
           32 characters or more is "Variable name too long" first (a
           PicoMitePC3 says so).  A long name with its ':' lands here
           too: it is no label to the tokeniser.  One of the firmware's
           own commands is no unknown name there - robots ends
           `play stop:run` - so it is a line we did not translate. */
        const char *msg = strlen(canon) > 31 ? "Variable name too long"
                                             : "Unknown command";

        if (fwcommand_in(t->up))
            cv_err("%s is not translated", t->text);
        cv.i++;
        cv_warn("'%s' is not a command: \"%s\" when the line runs",
                t->text, msg);
        emit(sfmt("mm_error(\"%s\");", msg));
        return;
    }
    do_assign();
}

static void do_callstmt(void)
{
    struct tok *t = peek(0);
    const char *canon;
    struct routine *r;
    struct arglist args;
    struct val v;
    struct calldisp *d;
    int sfx;

    if (t != NULL && t->kind == T_STR
        && (peek(1) == NULL || is_op(",", 1) || is_op(":", 1)
            || is_kw("ELSE", 1))) {
        /* a literal name - the whole of the name's expression - resolves
         * here and now: a direct call.  "Do" + "It" is not one. */
        cv.i++;
        canon = split_suffix(lower(t->text), &sfx);
        r = routine_get(canon);
        if (r == NULL || r->is_func) {
            /* cmd_call looks for a SUB only, and raises before the
             * arguments are touched */
            cv_warn("CALL \"%s\": no SUB of that name - \"Unknown "
                    "user subroutine\" when the line runs", t->text);
            skip_to_stmt_end();
            emit("mm_error(\"Unknown user subroutine\");");
            return;
        }
        accept_op(",");
        call_args(0, &args);
        v = emit_call(r, &args);
        emit(sfmt("%s;", v.code));
        return;
    }
    /* the name is a run-time string: dispatch by name.  A bare SUB name
     * is not one - getCstring reads it as a variable, which cannot share
     * the SUB's name; expr() says so. */
    v = expr();
    if (v.ty != TY_S)
        cv_err("CALL needs a SUB name or a string");
    args.n = 0;
    if (accept_op(",")) {
        while (1) {
            arg_item(&args.a[args.n++]);
            if (!accept_op(","))
                break;
        }
    }
    d = call_dispatch(0, &args);
    v = emit_call_byname(d, v.code, &args);
    emit(sfmt("%s;", v.code));
}

static void do_mid_assign(void)
{
    const char *tgt;
    struct val start, num, v;
    int has_num = 0;

    cv.i++;
    expect_op("(");
    tgt = lvalue_from_here(1);
    expect_op(",");
    start = expr();
    if (accept_op(",")) {
        num = expr();
        has_num = 1;
    }
    expect_op(")");
    expect_op("=");
    v = expr();
    if (v.ty != TY_S)
        cv_err("MID$() assignment needs a string");
    emit(sfmt("mm_mid_assign(%s, %s, %s, %s);",
              tgt, as_int(start), has_num ? as_int(num) : "-1LL",
              v.code));
}

/* A variable to write.  A string member only where it is written in
   place within its own length - MID$()= (strings) - since the LENGTH is
   not carried any further. */
static const char *lvalue_from_here(int strings)
{
    struct tok *t = nxt();
    struct sym *s;
    struct mpres res;

    if (t->kind != T_ID)
        cv_err("variable expected");
    if (member_target(t, &res)) {
        if (res.kind != MP_NUM && !(strings && res.kind == MP_STR))
            cv_note("only a numeric structure member can be written here");
        if (res.kind == MP_STR)
            member_written(res.code, 0);
        return res.code;
    }
    s = reference(t->text, is_op("(", 0));
    wrote(s);
    if (s->is_array)
        return index_of(s);
    return s->acc;
}

/* cmd_for's getargs on =, TO and STEP, from just after the counter's
 * name: the statement's top-level pieces, checked as it checks them.
 * makeargs refuses an eighth piece ("Invalid syntax"); then = and TO must
 * be the first two separators ("FOR with misplaced = or TO"), and a third
 * must be STEP ("Invalid syntax").  NULL when the shape is right. */
static const char *for_shape(void)
{
    int pieces = 1;                     /* the counter */
    const char *seps[8];
    int nseps = 0, last_sep = 0, k, depth = 0;

    for (k = 0;; k++) {
        struct tok *t = peek(k);
        const char *sep = NULL;

        if (t == NULL
            || (depth == 0 && (is_op(":", k) || is_kw("ELSE", k))))
            break;
        if (t->kind == T_OP) {
            if (strcmp(t->text, "(") == 0)
                depth++;
            else if (strcmp(t->text, ")") == 0)
                depth--;
            else if (strcmp(t->text, "=") == 0 && depth == 0)
                sep = "=";
        } else if (depth == 0 && (is_kw("TO", k) || is_kw("STEP", k)))
            sep = t->up;
        if (sep != NULL) {
            seps[nseps++] = sep;
            pieces++;
            last_sep = 1;
        } else if (last_sep) {
            pieces++;
            last_sep = 0;
        }
        if (pieces > 7)
            return "Invalid syntax";
    }
    if (pieces < 5 || pieces == 6 || strcmp(seps[0], "=") != 0
        || strcmp(seps[1], "TO") != 0)
        return "FOR with misplaced = or TO";
    if (pieces == 7 && strcmp(seps[2], "STEP") != 0)
        return "Invalid syntax";
    return NULL;
}

/* a() = b() - Commands.c cmd_let_arraycopy.  Both sides are whole
 * arrays of exactly the same type, with the same number of elements
 * whatever their shapes (a 2x3 array fills a 6 element one), and the
 * copy is one memcpy: our storage order is MMBasic's, so the flat copy
 * puts every element where the firmware's does.  The counts are
 * compared when the program runs, as there.
 *
 * The firmware's other right-hand side, a FUNCTION that returns an
 * array, is not translated. */
static void array_assign(struct sym *s, const char *canon)
{
    struct tok *t;
    struct sym *src;
    struct flat d, f;
    int sfx;

    if (!s->is_array)
        cv_err("'%s' is not an array", canon);
    expect_op("(");
    expect_op(")");
    expect_op("=");
    t = peek(0);
    if (t == NULL || t->kind != T_ID)
        cv_err("Expected an array");
    if (is_op("(", 1) && routine_get(split_suffix(t->text, &sfx)) != NULL)
        cv_err("a() = an array FUNCTION's result is not translated");
    src = arrayref(1);
    if (src->ty != s->ty)
        cv_err("Incompatible type: '%s' and '%s'", s->disp, src->disp);
    d = array_flat(s);
    f = array_flat(src);
    cv.uses_array = 1;
    emit(sfmt("mm_arr_copy(%s, %s, %s, %s, %s);", d.ptr, d.cnt, f.ptr,
              f.cnt, s->ty == TY_S ? "MM_STRSZ"
                     : sfmt("sizeof(%s)", ctype_of(s->ty))));
}

static void do_assign(void)
{
    struct tok *t = nxt();
    int sfx;
    char *canon;
    struct sym *s;
    struct val v;
    const char *target;
    struct shead sh;
    int is_arr;

    if (t->kind != T_ID)
        cv_err("assignment target expected");
    canon = split_suffix(t->text, &sfx);
    /* An = inside the target's subscript - a(i = 1) = 5 - is a
       comparison: cmd_let finds the assignment's = after skipvar has
       stepped over the indices (ad5caaf, PicoMite issue 101). */

    /* assignment to the enclosing function's name = set return value */
    if (cv.cur != NULL && cv.cur->is_func
        && strcmp(canon, cv.cur->name) == 0) {
        int ty;
        expect_op("=");
        v = expr();
        ty = cv.cur->ty;
        if (ty == TY_S) {
            if (v.ty != TY_S)
                cv_err("function '%s' returns a string", canon);
            emit(sfmt("mm_sset(__ret, %s);", v.code));
        } else if (ty == TY_I) {
            store("__ret", as_int(v), TY_I);
        } else {
            store("__ret", as_flt(v), TY_F);
        }
        return;
    }

    if (struct_head(t->text, &sh)) {
        const char *base = struct_base(sh.s);
        assign_member(member_path(base, sh.s->stype, sh.parts,
                                  sh.nparts, sh.sfx));
        return;
    }

    is_arr = is_op("(", 0);
    s = reference(t->text, 0);
    wrote(s);
    if (s->stype != NULL) {
        if (is_arr) {
            if (!s->is_array)
                cv_err("'%s' is not an array", canon);
            target = index_of(s);
        } else {
            if (s->is_array)
                cv_err("cannot assign to whole struct array '%s'",
                       canon);
            target = s->acc;
        }
        if (is_op(".", 0)) {
            assign_member(member_path(target, s->stype, NULL, 0,
                                      TY_NONE));
            return;
        }
        expect_op("=");
        assign_struct(target, s->stype);
        return;
    }
    if (is_arr && is_op(")", 1) && is_op("=", 2)) {
        array_assign(s, canon);
        return;
    }
    if (is_arr) {
        if (!s->is_array)
            cv_err("'%s' is not an array", canon);
        target = index_of(s);
    } else {
        if (s->is_array)
            cv_err("cannot assign to whole array '%s'", canon);
        target = s->acc;
    }
    if (s->is_const)
        cv_err("'%s' is a CONST and cannot be assigned to", canon);
    expect_op("=");
    v = expr();
    if (s->ty == TY_S) {
        if (v.ty != TY_S)
            cv_err("cannot assign a number to string '%s'", canon);
        emit(swrite_of(s, target, v.code));
    } else if (s->ty == TY_I) {
        store(target, as_int(v), TY_I);
    } else {
        store(target, as_flt(v), TY_F);
    }
}

/* A numeric assignment, guarded when the program uses ON ERROR.
 *
 * The interpreter never performs the assignment whose expression failed -
 * it jumps away before the store.  Here the expression has already run,
 * so the value goes to a temporary first and is committed only if the
 * statement survived.  Testing the flag before evaluating would be too
 * early: the flag is what evaluating sets.
 *
 * String assignment needs none of this: it goes through mm_sset, which
 * checks for itself. */
static void store(const char *target, const char *val, int ty)
{
    numwrite(target, val, ty, "=");
}

/* Every numeric write a statement makes - assignment, READ, INPUT, INC -
 * guarded as store() says.
 *
 * An element's subscript is checked by mm_ix, which can raise too, and C
 * would evaluate it only AFTER the flag had been tested: the write then
 * landed in element OPTION BASE, the index mm_ix hands back.  So a
 * checked subscript takes the element's address first, then the value -
 * findvar before evaluate, the reference's own order - and the write
 * goes through the pointer. */
void numwrite(const char *target, const char *val, int ty, const char *op)
{
    const char *ctype = (ty == TY_I) ? "MMINTEGER" : "MMFLOAT";
    char *tmp, *lv;

    if (!checks_on()) {
        emit(sfmt("%s %s %s;", target, op, val));
        return;
    }
    tmp = newtmp("cv");
    if (strstr(target, "mm_ix") != NULL) {
        lv = newtmp("lv");
        emit(sfmt("{ %s *%s = &(%s); %s %s = %s;",
                  ctype, lv, target, ctype, tmp, val));
        emit(sfmt("  if (!__mm_e[0]) *%s %s %s; }", lv, op, tmp));
        return;
    }
    emit(sfmt("{ %s %s = %s;", ctype, tmp, val));
    emit(sfmt("  if (!__mm_e[0]) %s %s %s; }", target, op, tmp));
}

/* What a block header does when its own condition raised.
 *
 * The interpreter resumes at the textually next statement, so the answer
 * depends on the form the translator is looking at, which is the one
 * thing it knows and the interpreter does not have to: for a multi-line
 * IF or a loop the next statement is inside the body, so it is entered;
 * for a single-line IF the next statement is the next line, so the whole
 * statement is skipped. */
static char *poisoned_cond(const char *c, int enter)
{
    if (!checks_on())
        return (char *)c;
    if (enter)
        return sfmt("__mm_e[0] ? 1 : (%s)", c);
    return sfmt("!__mm_e[0] && (%s)", c);
}

/* -- IF -------------------------------------------------------------- */

static char *cond(void)
{
    struct val v = expr();

    if (v.ty == TY_S)
        cv_err("a string cannot be used as a condition");
    /* a comparison is already a truth value: wrapping it in "!= 0"
       made the backend compare the compare, every time the condition
       ran */
    if (boolean_expr(v.code))
        return (char *)v.code;
    return sfmt("(%s) != 0", v.code);
}

static void do_if(void)
{
    char *c = cond();

    if (!accept_kw("THEN")) {
        if (is_kw("GOTO", 0)) {
            /* pass */
        } else {
            cv_err("IF without THEN");
        }
    }
    if (stmt_end()) {
        /* block IF.  A condition that failed leaves the interpreter
           resuming at the textually next statement - which for a
           MULTI-LINE IF is the first statement of the THEN body.  So the
           poisoned condition is TRUE here, and false below. */
        emit(sfmt("if (%s) {", poisoned_cond(c, 1)));
        cv.indent++;
        push_block("if", NULL, 0);
        return;
    }
    /* single line IF: the next statement is the next LINE, so a failed
       condition skips the whole thing */
    emit(sfmt("if (%s) {", poisoned_cond(c, 0)));
    cv.indent++;
    if (is_kw("GOTO", 0)) {
        cv.i++;
        do_goto();
    } else if (peek(0) != NULL && peek(0)->kind == T_NUM) {
        do_goto();              /* IF expr THEN <line number> */
    } else {
        inline_statements();
    }
    cv.indent--;
    if (accept_kw("ELSE")) {
        emit("} else {");
        cv.indent++;
        inline_statements();
        cv.indent--;
    }
    emit("}");
}

/* A block may open and close on the same line -
 * `If k Then For n = 1 To 3 : Print n; : Next n` - so the depth is
 * judged once the line's statements are done, not after each one.
 * Whatever happens inside, inline_depth comes back down and the blocks
 * this line opened go with it, as the Python's finally does: left
 * raised, every later END SUB read as a RETURN and the only error was
 * the last SUB in the file reported unterminated (#44). */
static void inline_statements(void)
{
    int depth = cv.nblocks;
    jmp_buf jb, *saved = err_jmp;

    cv.inline_depth++;
    err_jmp = &jb;
    if (setjmp(jb) == 0) {
        while (!at_end() && !is_kw("ELSE", 0)) {
            if (accept_op(":"))
                continue;
            statement();
        }
        err_jmp = saved;
    } else {
        /* re-raise as it stands: err_msg and err_late untouched */
        err_jmp = saved;
        cv.inline_depth--;
        cv.nblocks = depth;
        if (err_jmp == NULL) {
            fprintf(stderr, "mmbc: MMError: %s\n", err_msg);
            exit(2);
        }
        longjmp(*err_jmp, 1);
    }
    cv.inline_depth--;
    if (cv.nblocks != depth) {
        cv.nblocks = depth;
        cv_err("a single line IF cannot open a multi-line block");
    }
}

static void do_elseif(void)
{
    char *c;

    if (cv.nblocks == 0
        || strcmp(cv.blocks[cv.nblocks - 1].kind, "if") != 0)
        cv_err("ELSEIF without IF");
    c = cond();
    accept_kw("THEN");
    cv.indent--;
    emit(sfmt("} else if (%s) {", c));
    cv.indent++;
}

static void do_else(void)
{
    if (cv.nblocks == 0
        || strcmp(cv.blocks[cv.nblocks - 1].kind, "if") != 0)
        cv_err("ELSE without IF");
    cv.indent--;
    emit("} else {");
    cv.indent++;
}

static void close_block(const char *kind)
{
    if (cv.nblocks == 0
        || strcmp(cv.blocks[cv.nblocks - 1].kind, kind) != 0) {
        /* A block whose OPENER could not be translated leaves its close
           with nothing to match, and "mismatched end of if block" then
           reads as a second, separate fault in a line that is perfectly
           good.  Say which line actually caused it - one real error and
           one consequence, not two mysteries. */
        if (cv.nskipped > 0)
            cv_err("end of %s block with no start - line %d above could "
                   "not be translated", kind,
                   cv.skipped[cv.nskipped - 1].line);
        cv_err("mismatched end of %s block", kind);
    }
    cv.nblocks--;
    cv.indent--;
    emit("}");
}

/* -- FOR ------------------------------------------------------------- */

static void do_for(void)
{
    struct tok *t = nxt();
    int sfx;
    char *canon;
    struct sym *s;
    struct val start, limit;
    struct val step = { NULL, TY_NONE, NULL, 0 };
    int has_step = 0;
    const char *ct;
    const char *(*conv)(struct val);
    char *lim;
    const char *cmp_txt, *inc;

    if (t->kind != T_ID)
        cv_err("FOR needs a counter variable");
    canon = split_suffix(t->text, &sfx);
    s = reference(t->text, 0);
    if (s->ty == TY_S)
        cv_err("FOR counter cannot be a string");
    if (s->is_array)
        cv_err("FOR counter cannot be an array");
    /* cmd_for splits the rest on =, TO and STEP outside brackets, so a
       second = there - FOR i = k = 2 TO 3 - is its "FOR with misplaced =
       or TO" (112ce55), and FOR i = 1 TO n = 3 its "Invalid syntax";
       inside brackets an = is a comparison */
    {
        const char *shape = for_shape();

        if (shape != NULL)
            cv_note("%s", shape);
    }
    expect_op("=");
    start = expr();
    if (!accept_kw("TO"))
        cv_err("FOR without TO");
    limit = expr();
    if (accept_kw("STEP")) {
        step = expr();
        has_step = 1;
    }

    ct = ctype_of(s->ty);
    conv = (s->ty == TY_I) ? as_int : as_flt;
    lim = newtmp("lim");
    emit("{");
    cv.indent++;
    emit(sfmt("%s %s = %s;", ct, lim, conv(limit)));
    if (!has_step) {
        cmp_txt = sfmt("%s <= %s", s->acc, lim);
        inc = sfmt("%s += 1", s->acc);
    } else if (is_literal_number(step)) {
        const char *p = step.code;
        int neg;
        while (*p == '(')
            p++;
        neg = (*p == '-');
        cmp_txt = sfmt("%s %s %s", s->acc, neg ? ">=" : "<=", lim);
        inc = sfmt("%s += %s", s->acc, conv(step));
    } else {
        char *stp = newtmp("stp");
        emit(sfmt("%s %s = %s;", ct, stp, conv(step)));
        cmp_txt = sfmt("(%s >= 0 ? %s <= %s : %s >= %s)",
                       stp, s->acc, lim, s->acc, lim);
        inc = sfmt("%s += %s", s->acc, stp);
    }
    /* the comparison is against plain variables: no temps, and so no
     * per-iteration release point */
    emit(sfmt("for (%s = %s; %s; %s) {",
              s->acc, conv(start), cmp_txt, inc));
    cv.indent++;
    push_block("for", pstr(canon), 0);
}

/* Build a loop condition and say whether evaluating it consumes
 * string temporaries.  Only then is the per-iteration release point
 * needed: an unconditional one is a library call per trip that costs
 * more than the body of a tight FOR loop. */
static char *cond_release(int *used)
{
    int outer = cv.tmp_used;
    char *c;

    cv.tmp_used = 0;
    c = cond();
    *used = cv.tmp_used;
    cv.tmp_used = outer || cv.tmp_used;
    return c;
}

static void do_next(void)
{
    const char *names[MAXTOKS];
    int nnames = 0;
    int k;

    while (!stmt_end()) {
        struct tok *t = nxt();
        int sfx;
        if (t->kind != T_ID)
            cv_err("bad NEXT");
        if (nnames >= MAXTOKS)
            mm_error("line %d: too many names in NEXT", cv.lineno);
        names[nnames++] = split_suffix(t->text, &sfx);
        if (!accept_op(","))
            break;
    }
    if (nnames == 0)
        names[nnames++] = NULL;
    for (k = 0; k < nnames; k++) {
        const char *nm = names[k];
        struct block *blk;
        if (cv.nblocks == 0
            || strcmp(cv.blocks[cv.nblocks - 1].kind, "for") != 0)
            cv_err("NEXT without FOR");
        blk = &cv.blocks[cv.nblocks - 1];
        if (nm != NULL && strcmp(blk->a, nm) != 0)
            cv_err("NEXT %s does not match FOR %s", nm, blk->a);
        cv.nblocks--;
        cv.indent--;
        emit("}");
        cv.indent--;
        emit("}");
    }
}

/* -- DO / LOOP / WHILE ----------------------------------------------- */

static void do_do(void)
{
    if (accept_kw("WHILE")) {
        int used;
        char *c = cond_release(&used);
        emit(sfmt("while (%s) {", used ? loop_cond(c) : c));
        cv.indent++;
        push_block("do", "head", 0);
        return;
    }
    if (accept_kw("UNTIL")) {
        int used;
        char *c = cond_release(&used);
        c = sfmt("!(%s)", c);
        emit(sfmt("while (%s) {", used ? loop_cond(c) : c));
        cv.indent++;
        push_block("do", "head", 0);
        return;
    }
    emit("do {");
    cv.indent++;
    push_block("do", "tail", 0);
}

static void do_loop(void)
{
    struct block blk;

    if (cv.nblocks == 0
        || strcmp(cv.blocks[cv.nblocks - 1].kind, "do") != 0)
        cv_err("LOOP without DO");
    blk = cv.blocks[--cv.nblocks];
    cv.indent--;
    if (strcmp(blk.a, "head") == 0) {
        if (!stmt_end())
            cv_err("this DO already has its test at the top");
        emit("}");
        return;
    }
    if (accept_kw("UNTIL")) {
        int used;
        char *c = cond_release(&used);
        c = sfmt("!(%s)", c);
        emit(sfmt("} while (%s);", used ? loop_cond(c) : c));
    } else if (accept_kw("WHILE")) {
        int used;
        char *c = cond_release(&used);
        emit(sfmt("} while (%s);", used ? loop_cond(c) : c));
    } else {
        emit("} while (1);");
    }
}

static void do_while(void)
{
    int used;
    char *c = cond_release(&used);

    emit(sfmt("while (%s) {", used ? loop_cond(c) : c));
    cv.indent++;
    push_block("while", NULL, 0);
}

/* -- SELECT CASE ----------------------------------------------------- */

static void do_select(void)
{
    struct val v;
    char *name;

    if (!accept_kw("CASE"))
        cv_err("SELECT without CASE");
    v = expr();
    name = newtmp("sel");
    emit("{");
    cv.indent++;
    if (v.ty == TY_S) {
        emit(sfmt("char %s[MM_STRSZ]; mm_sset(%s, %s);",
                  name, name, v.code));
        cv.tmp_used = 1;
    } else {
        emit(sfmt("%s %s = %s;", ctype_of(v.ty), name, v.code));
    }
    emit("if (0) {");
    cv.indent++;
    push_block("select", pstr(name), v.ty);
}

static void do_case(void)
{
    struct block *blk;
    const char *name;
    const char *joined = NULL;
    int ty;

    if (cv.nblocks == 0
        || strcmp(cv.blocks[cv.nblocks - 1].kind, "select") != 0)
        cv_err("CASE outside SELECT CASE");
    blk = &cv.blocks[cv.nblocks - 1];
    name = blk->a;
    ty = blk->ty;
    cv.indent--;
    if (accept_kw("ELSE")) {
        emit("} else {");
        cv.indent++;
        return;
    }
    for (;;) {
        const char *tst = case_test(name, ty);
        joined = joined ? sfmt("%s || %s", joined, tst) : tst;
        if (!accept_op(","))
            break;
    }
    emit(sfmt("} else if (%s) {", joined));
    cv.indent++;
}

/* the Python's nested cmpv closure, with name/ty made explicit */
static const char *cmpv(const char *name, int ty, const char *op,
                        const char *code, int cty)
{
    if (ty == TY_S) {
        if (cty != TY_S)
            cv_err("CASE type mismatch");
        return sfmt("(mm_scmp(%s, %s) %s 0)", name, code, op);
    }
    return sfmt("((%s) %s (%s))", name, op, code);
}

static int is_cmp_op(const char *s)
{
    return strcmp(s, "=") == 0 || strcmp(s, "<>") == 0
        || strcmp(s, "<") == 0 || strcmp(s, ">") == 0
        || strcmp(s, "<=") == 0 || strcmp(s, ">=") == 0;
}

static const char *cop(const char *s)
{
    if (strcmp(s, "=") == 0)
        return "==";
    if (strcmp(s, "<>") == 0)
        return "!=";
    return s;
}

static const char *case_test(const char *name, int ty)
{
    struct tok *t;
    struct val lo, hi;

    if (accept_kw("IS")) {
        const char *op;
        struct val v;
        t = nxt();
        if (t->kind != T_OP || !is_cmp_op(t->text))
            cv_err("CASE IS needs a comparison operator");
        op = cop(t->text);
        v = expr();
        return cmpv(name, ty, op, v.code, v.ty);
    }
    t = peek(0);
    if (t != NULL && t->kind == T_OP && is_cmp_op(t->text)) {
        const char *op;
        struct val v;
        cv.i++;
        op = cop(t->text);
        v = expr();
        return cmpv(name, ty, op, v.code, v.ty);
    }
    lo = expr();
    if (accept_kw("TO")) {
        const char *c1, *c2;
        hi = expr();
        c1 = cmpv(name, ty, ">=", lo.code, lo.ty);
        c2 = cmpv(name, ty, "<=", hi.code, hi.ty);
        return sfmt("(%s && %s)", c1, c2);
    }
    return cmpv(name, ty, "==", lo.code, lo.ty);
}

/* -- EXIT / GOTO / END ----------------------------------------------- */

static void do_exit(void)
{
    int k;

    if (accept_kw("SUB")) {
        emit(sfmt("%s return;", routine_exit()));
        return;
    }
    if (accept_kw("FUNCTION")) {
        emit(sfmt("%s return __ret;", routine_exit()));
        return;
    }
    if (accept_kw("FOR") || accept_kw("DO")) {
        emit("break;");
        return;
    }
    if (stmt_end()) {
        /* bare EXIT: the manual documents it as "exit a DO loop", but
         * real programs also use it inside a SUB to mean EXIT SUB, so
         * take whichever the enclosing block actually is */
        for (k = cv.nblocks - 1; k >= 0; k--) {
            const char *kind = cv.blocks[k].kind;
            if (strcmp(kind, "for") == 0 || strcmp(kind, "do") == 0
                || strcmp(kind, "while") == 0) {
                emit("break;");
                return;
            }
            if (strcmp(kind, "routine") == 0)
                break;
        }
        if (cv.cur != NULL) {
            cv_warn("bare EXIT inside %s with no enclosing loop; "
                    "treated as EXIT %s", cv.cur->name,
                    cv.cur->is_func ? "FUNCTION" : "SUB");
            if (cv.cur->is_func)
                emit(sfmt("%s return __ret;", routine_exit()));
            else
                emit(sfmt("%s return;", routine_exit()));
            return;
        }
        cv_err("bare EXIT is outside any loop, SUB or FUNCTION");
    }
    cv_err("unknown EXIT variant");
}

static void note_goto(const char *canon)
{
    struct label *l;
    int depth = 0;
    int k;

    for (k = 0; k < cv.nblocks; k++)
        if (strcmp(cv.blocks[k].kind, "routine") != 0)
            depth++;
    l = label_rec(canon);
    if (!l->has_goto || depth < l->goto_depth) {
        l->has_goto = 1;
        l->goto_depth = depth;
    }
}

static void do_goto(void)
{
    struct tok *t = nxt();
    const char *canon = NULL;
    struct label *l;
    int sfx;

    if (t->kind == T_NUM && strcmp(t->up, "I") == 0)
        canon = t->text;
    else if (t->kind != T_ID)
        cv_err("GOTO needs a label or line number");
    else
        canon = split_suffix(t->text, &sfx);
    l = label_rec(canon);
    if (!l->placed) {
        missing_target(canon, "GOTO", t->text);
        return;
    }
    l->used = 1;
    note_goto(canon);
    emit(sfmt("goto %s;", clabel(canon)));
}

static void do_end(void)
{
    /* Inside a single-line IF, END SUB means RETURN NOW, not "the
     * routine's text stops here" -  is the
     * ordinary MMBasic way to leave a SUB early, and closing the block
     * there would end the routine in the middle of itself. */
    if (cv.inline_depth) {
        if (accept_kw("SUB")) {
            emit(sfmt("%s return;", routine_exit()));
            return;
        }
        if (accept_kw("FUNCTION")) {
            emit(sfmt("%s return __ret;", routine_exit()));
            return;
        }
    }
    if (accept_kw("SUB")) {
        close_routine(0);
        return;
    }
    if (accept_kw("FUNCTION")) {
        close_routine(1);
        return;
    }
    if (accept_kw("IF")) {
        close_block("if");
        return;
    }
    if (accept_kw("SELECT")) {
        close_block("select");
        cv.indent--;
        emit("}");
        return;
    }
    /* END runs SUB MM.END first, unless it says END NOEND - and END
       "command" runs it too, the command being for the prompt
       (Commands.c do_end) */
    {
        int noend = is_kw("NOEND", 0);
        const char *call;

        skip_statement();
        call = mm_end_call();
        if (call[0] && !noend)
            emit(call);
    }
    emit("mm_end();");
}

/* The call to SUB MM.END as a statement, or "" when there is none - or
   when this IS MM.END, where the reference's END would run it again
   inside itself, for ever. */
const char *mm_end_call(void)
{
    struct routine *r = routine_get("mm.end");
    struct arglist args;
    int k;

    if (r == NULL || r->is_func || r == cv.cur)
        return "";
    /* MM.END is called with no arguments, and an array or structure
       parameter cannot be left empty: DefinedSubFun stops there with
       "Incompatible type: " and whatever argument text it is holding (a
       PicoMitePC3 said "Incompatible type: 6").  When it runs, as there;
       the stray text has no counterpart. */
    for (k = 0; k < r->nparams; k++)
        if (r->params[k]->is_array || r->params[k]->stype != NULL)
            return "mm_error(\"Incompatible type: \");";
    args.n = 0;
    return sfmt("%s;", emit_call(r, &args).code);
}

/* -- SUB / FUNCTION bodies ------------------------------------------- */

static void open_routine(int is_func)
{
    struct tok *t = nxt();
    int sfx, k;
    char *canon = split_suffix(t->text, &sfx);
    struct routine *r = routine_get(canon);

    (void)is_func;              /* the Python ignores it too */
    if (r == NULL)
        cv_err("internal: routine '%s' not found", canon);
    skip_statement();
    cv.cur = r;
    cv.out = &cv.out_body;
    cv.indent = 0;
    raw("");
    raw(sfmt("%s {", signature(r)));
    cv.indent = 1;
    emit("unsigned __mark = mm_mark(); (void)__mark;");
    if (r->heap_locals)
        emit(sfmt("struct mm_l_%s *__L = mm_lheap(sizeof *__L);",
                  r->cname));
    /* hoist every local declaration to the top of the C function, in
     * declaration order so the output does not depend on the host
     * Python's dictionary ordering */
    for (k = 0; k < r->nlocal_order; k++) {
        struct sym *s = locals_get(r, r->local_order[k]);
        if (s->is_param)
            continue;
        emit_local_decl(s);
    }
    for (k = 0; k < r->mx_pairs[0]; k++)
        emit(sfmt("MMFLOAT __mxa%d, __mxb%d;   /* MAX/MIN */", k, k));
    for (k = 0; k < r->mx_pairs[1]; k++)
        emit(sfmt("MMINTEGER __mxia%d, __mxib%d;   /* MAX/MIN */", k, k));
    if (r->is_func) {
        if (r->ty == TY_S)
            emit("__ret[0] = 0; __ret[1] = 0;");
        else
            emit(sfmt("%s __ret = 0;", ctype_of(r->ty)));
    }
    if (cv.uses_onerror) {
        /* a lexical SKIP window never crosses into a routine body */
        cv.err_window = 0;
        cv.err_window_pending = -1;
        /* Entered with an error already recorded - which means an
           argument expression raised - so do nothing and go back.  The
           interpreter never gets here at all: it jumps away before the
           call.  Returning at once is the same thing observably, and it
           spends none of the skip count on statements in here. */
        emit(sfmt("if (__mm_e[0]) { %s%s }", routine_exit_at(1),
                  r->is_func ? " return __ret;" : " return;"));
        if (r->is_func)
            /* A FUNCTION's body runs one ExecuteProgram deeper, and the
               skip count is used up only at the depth ON ERROR SKIP
               recorded (PicoMite issue 34): [2] is that depth, and
               every way out takes it back (routine_exit).  Its END
               FUNCTION is counted there too, as a statement of the
               body. */
            emit("__mm_e[2]++;");
        else
            /* The SUB line is itself a statement the interpreter
               executes and counts on every call, so entering costs one
               of the skip count.  Without this our count ran one
               statement further into a called SUB than a real
               PicoMite's did.  (The caller's own guard, after the call,
               stands for END SUB.) */
            emit("if (__mm_e[1]) mm_err_stmt();");
    }
    push_block("routine", NULL, 0);
}

static void emit_local_decl(struct sym *s)
{
    const char *pfx = s->is_static ? "static " : "";

    /* An array, a string or a structure that is not STATIC lives in
     * the invocation's heap block, declared once in its struct and
     * zeroed by mm_lheap; there is nothing to declare here. */
    if (!s->is_static && (s->is_array || s->ty == TY_S
                          || s->stype != NULL))
        return;

    if (s->is_static && s->has_init)
        emit(sfmt("static int __once_%s = 0;", dunder("", s->name)));
    if (s->is_array && s->dynamic) {
        /* A STATIC whose bounds are worked out when it is made - a CONST
           from an expression, a variable: a pointer and its bounds table,
           allocated the first time its statement runs (do_declare).  As a
           C array the size had to be a constant, and was not: the C did
           not compile (FUZIX #31). */
        emit(sfmt("static %s;   /* DIM at run time */",
                  dyn_decl(s, s->acc)));
        emit(sfmt("static MMINTEGER %s[MM_MAXDIM + 1];", s->bacc));
        return;
    }
    if (s->is_array) {
        const char *dims = "";
        int k;
        for (k = 0; k < s->ndims; k++)
            dims = sfmt("%s[%s]", dims, s->dims[s->ndims - 1 - k]);
        if (s->ty == TY_S)
            emit(sfmt("%schar %s%s[%s];", pfx, s->acc, dims,
                      strsz_of(s)));
        else
            emit(sfmt("%s%s %s%s;", pfx, ctype_of(s->ty), s->acc,
                      dims));
        if (!s->is_static)
            emit(sfmt("memset(%s, 0, sizeof %s);", s->acc, s->acc));
    } else if (s->ty == TY_S) {
        emit(sfmt("%schar %s[MM_STRSZ];", pfx, s->acc));
        if (!s->is_static)
            emit(sfmt("%s[0] = 0; %s[1] = 0;", s->acc, s->acc));
    } else {
        if (s->is_static)
            emit(sfmt("static %s %s;", ctype_of(s->ty), s->acc));
        else
            emit(sfmt("%s %s = 0;", ctype_of(s->ty), s->acc));
    }
}

char *signature(struct routine *r)
{
    const char *joined = NULL;
    const char *ret;
    int k;

    if (r->is_func && r->ty == TY_S)
        joined = "char *__ret";
    for (k = 0; k < r->nparams; k++) {
        struct sym *p = r->params[k];
        char *nm = dunder("p_", p->name);
        const char *part;
        if (p->stype != NULL) {
            part = sfmt("struct t_%s *%s", p->stype, nm);
            joined = joined ? sfmt("%s, %s", joined, part) : part;
            continue;
        }
        if (p->is_array) {
            if (p->ty == TY_S)
                part = sfmt("char (*%s)[MM_STRSZ]", nm);
            else
                part = sfmt("%s *%s", ctype_of(p->ty), nm);
            joined = joined ? sfmt("%s, %s", joined, part) : part;
            /* BOUND() inside the routine reads the caller's bounds */
            part = sfmt("const MMINTEGER *__b_%s",
                        dunder("", p->name));
        } else if (p->ty == TY_S) {
            part = sfmt("char *%s", nm);
        } else if (p->byref) {
            part = sfmt("%s *%s", ctype_of(p->ty), nm);
        } else {
            part = sfmt("%s %s", ctype_of(p->ty), nm);
        }
        joined = joined ? sfmt("%s, %s", joined, part) : part;
    }
    if (joined == NULL)
        joined = "void";
    if (!r->is_func)
        ret = "void ";
    else if (r->ty == TY_S)
        ret = "char *";
    else
        ret = sfmt("%s ", ctype_of(r->ty));
    return sfmt("%s%s(%s)", ret, r->cname, joined);
}

/* The C prototype of a CALL-by-name dispatcher: the shape of its
 * representative routine with the name argument added. */
char *calld_head(struct calldisp *d)
{
    struct routine *rep = d->rep;
    const char *joined = NULL;
    const char *ret;
    int k;

    if (d->is_func && rep->ty == TY_S)
        joined = "char *__ret";
    {
        const char *part = "const char *__nm";

        joined = joined ? sfmt("%s, %s", joined, part) : part;
    }
    for (k = 0; k < d->nparams; k++) {
        struct sym *p = rep->params[k];
        char *nm = dunder("p_", p->name);
        const char *part;

        if (p->ty == TY_S)
            part = sfmt("char *%s", nm);
        else if (p->byref)
            part = sfmt("%s *%s", ctype_of(p->ty), nm);
        else
            part = sfmt("%s %s", ctype_of(p->ty), nm);
        joined = sfmt("%s, %s", joined, part);
    }
    if (!d->is_func)
        ret = "static void ";
    else if (rep->ty == TY_S)
        ret = "static char *";
    else
        ret = sfmt("static %s ", ctype_of(rep->ty));
    return sfmt("%s%s(%s)", ret, d->name, joined);
}

static void close_routine(int is_func)
{
    (void)is_func;              /* the Python ignores it too */
    if (cv.nblocks == 0
        || strcmp(cv.blocks[cv.nblocks - 1].kind, "routine") != 0)
        cv_err("END SUB/FUNCTION without SUB/FUNCTION");
    cv.nblocks--;
    if (cv.cur != NULL && cv.cur->is_func)
        emit(sfmt("%s return __ret;", routine_exit()));
    else
        emit(routine_exit());
    cv.indent = 0;
    raw("}");
    cv.cur = NULL;
    cv.out = &cv.out_main;
    cv.indent = 1;
}

/* ---- the Colour Maximite 2's own statements ---- */

/* Does this statement end k tokens on? */
static int stmt_ends(int k)
{
    return peek(k) == NULL || is_op(":", k) || is_kw("ELSE", k);
}

/* Does an argument end k tokens on? */
static int fw_sep(int k)
{
    return stmt_ends(k) || is_op(",", k) || is_kw("TO", k);
}

/* How many tokens on is the first comma outside brackets in what is left
   of this statement, or 0 with none. */
static int top_comma(void)
{
    int k = 0, depth = 0;

    while (peek(k) != NULL && !(depth == 0 && stmt_ends(k))) {
        if (is_op("(", k))
            depth++;
        else if (is_op(")", k))
            depth--;
        else if (depth == 0 && is_op(",", k))
            return k;
        k++;
    }
    return 0;
}

/* One argument of a firmware statement: what goes in its text, \001 for
   a value the program works out as it runs.  words: the words, each with
   a blank after it, that stand for themselves here. */
static const char *fw_arg(const char *words, int floats)
{
    struct tok *t = peek(0);
    struct val v;
    const char *c;
    long long n;

    if (t->kind == T_ID && fw_sep(1)
        && (strcmp(t->up, "FRAMEBUFFER") == 0
            || strstr(words, sfmt(" %s ", t->up)) != NULL)) {
        cv.i++;
        return t->up;
    }
    if (t->kind == T_STR && fw_sep(1)) {
        cv.i++;
        return sfmt("\"%s\"", t->text);
    }
    v = expr();
    if (v.ty == TY_S) {
        emit(sfmt("mm_fws(%s);", v.code));
        return "\001";
    }
    if (floats && v.ty == TY_F) {
        emit(sfmt("mm_fwf(%s);", v.code));
        return "\001";
    }
    c = as_int(v);
    if (int_literal(c, &n))
        return dec64(n);
    emit(sfmt("mm_fwi(%s);", c));
    return "\001";
}

/* A statement run by the firmware: its first nwords tokens are its name,
   each expression after them is compiled, and the values go into its text
   as it runs (mm_fw).  From the first'th argument a word in words (" I B ")
   stands for itself: PAGE COPY's I, not a variable I.  A number is an integer,
   which is what the firmware's getint makes of it, unless floats says it
   may not be. */
static void fw_stmt(int nwords, const char *words, int first, int floats)
{
    const char *text = "";
    int k, arg = 0;
    size_t n;

    for (k = 0; k < nwords; k++) {
        struct tok *t = nxt();

        text = sfmt("%s%s%s", text, k ? " " : "",
                    t->kind == T_ID ? t->up : t->text);
    }
    text = sfmt("%s ", text);
    while (!stmt_end()) {
        if (accept_op(",")) {
            text = sfmt("%s,", text);
            arg++;
        } else if (accept_op("#")) {
            text = sfmt("%s#", text);
        } else if (accept_kw("TO")) {
            text = sfmt("%s TO ", text);
            arg++;
        } else {
            text = sfmt("%s%s", text,
                        fw_arg(arg >= first ? words : "", floats));
        }
    }
    n = strlen(text);
    while (n > 0 && text[n - 1] == ' ')
        n--;
    emit(sfmt("mm_fw(%s);", c_string_literal(sfmt("%.*s", (int)n, text))));
}

/* The statements of a program written for the CMM2, which the PicoMite and
   the PC3 do not have or take fewer arguments of: the firmware has them
   all, so its code runs them, on what the compiled expressions give it.
   1 if this was one. */
static int cmm2_stmt(const char *up)
{
    if (strcmp(up, "PAGE") == 0) {
        struct tok *t = peek(1);
        int first = 99;

        if (t != NULL && strcmp(t->up, "COPY") == 0)
            first = 2;
        else if (t != NULL && strcmp(t->up, "DISPLAY") == 0)
            first = 1;
        fw_stmt(2, " I B D T ", first, 0);
        return 1;
    }
    if (strcmp(up, "IMAGE") == 0) {
        fw_stmt(2, "", 0, !(is_kw("RESIZE", 1) || is_kw("RESIZE_FAST", 1)));
        return 1;
    }
    if (strcmp(up, "MODE") == 0 && top_comma()) {
        fw_stmt(1, "", 0, 0);
        return 1;
    }
    if (strcmp(up, "BLIT") == 0 && is_kw("RESIZE", 1)) {
        /* BLIT RESIZE from, to, sx, sy, sw, sh, dx, dy, dw, dh [, t]: the
           firmware's (Rgb121BlitResize), its buffers named by their
           letters, which stand for themselves (2 is a number already) */
        fw_stmt(2, " N F L T ", 0, 0);
        return 1;
    }
    if (strcmp(up, "BLIT") == 0
        && !(is_kw("MEMORY", 1) || is_kw("COMPRESSED", 1)
             || is_kw("FRAMEBUFFER", 1) || is_kw("FLASH", 1)
             || is_kw("LOAD", 1) || is_kw("LOADBMP", 1))) {
        fw_stmt(is_kw("READ", 1) || is_kw("WRITE", 1) || is_kw("CLOSE", 1)
                ? 2 : 1, "", 0, 0);
        return 1;
    }
    if (strcmp(up, "LOAD") == 0
        && (is_kw("PNG", 1) || is_kw("BMP", 1) || is_kw("JPG", 1)
            || is_kw("IMAGE", 1))) {
        fw_stmt(2, "", 0, 0);
        return 1;
    }
    if (strcmp(up, "FRAMEBUFFER") == 0) {
        struct tok *t2 = peek(2);

        /* CREATE x, y is the CMM2's own; CREATE 2 is the PicoMite's,
           which the runtime keeps count of with the other buffers */
        if (is_kw("CREATE", 1) && !stmt_ends(2)
            && !(t2->kind == T_NUM && strcmp(t2->text, "2") == 0
                 && stmt_ends(3)))
            cv.fw_fb = 1;
        else if (!((is_kw("WRITE", 1) && stmt_ends(2))
                   || (cv.fw_fb && is_kw("CLOSE", 1))))
            return 0;
        fw_stmt(2, "", 0, 0);
        return 1;
    }
    if (strcmp(up, "PLAY") == 0) {
        if (is_kw("MODSAMPLE", 1)) {
            /* PLAY MODSAMPLE s, ch [, vol] [, rate] [, pan] [, LOOP],
               PLAY MODSAMPLE CHANGE ch [, vol] [, rate] [, pan] and PLAY
               MODSAMPLE STOP [ch] (V8.00.00b2, Audio.c): CHANGE and STOP
               are part of the name, and LOOP is itself, not a variable */
            fw_stmt(is_kw("CHANGE", 2) || is_kw("STOP", 2) ? 3 : 2,
                    " LOOP ", 2, 0);
            return 1;
        }
        if (is_kw("EFFECT", 1)) {
            /* PLAY EFFECT f$ [, interrupt]: over a MODFILE.  The interrupt
               is a compiled SUB, which the firmware cannot call, so the
               sound's end is watched as a player's is */
            struct val v;
            const char *fn = NULL;

            cv.i += 2;
            v = expr();
            if (v.ty != TY_S)
                cv_err("PLAY EFFECT wants a file name");
            if (accept_op(",")) {
                cv.uses_interrupts = 1;
                fn = int_handler();
            }
            emit(sfmt("mm_fws(%s);", v.code));
            emit(sfmt("mm_fw(%s);", c_string_literal("PLAY EFFECT \001")));
            if (fn != NULL)
                emit(sfmt("mmi_play_int(%s);", fn));
            return 1;
        }
        if (is_kw("MODFILE", 1)) {
            /* PLAY MODFILE f$, rate: a number there, not an interrupt */
            int k = top_comma();

            if (k) {
                struct tok *t = peek(k + 1);
                int sfx;

                if (t != NULL
                    && !(t->kind == T_ID && stmt_ends(k + 2)
                         && routine_name_known(split_suffix(t->text, &sfx)))) {
                    fw_stmt(2, "", 0, 0);
                    return 1;
                }
            }
        }
    }
    return 0;
}
