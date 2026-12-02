/* mmbc_sym.c - Conv plumbing: token access, emission, error/warning
 * lists, symbol tables and the implied-global rule.
 *
 * Mirrors mmb2c.py Conv.err through Conv.note_touch plus as_int/as_flt.
 * Error message text is part of byte identity (skip reasons land in
 * the generated C's header comment) - keep every string exact. */

#include "mmbc.h"
#include "mmbc_expr.h"          /* struct arglist, for record_call */

struct conv cv;

/* ---- error / warning lists ---- */

void errors_add(const char *msg)
{
    GROW(cv.errors, cv.nerrors, cv.cerrors);
    cv.errors[cv.nerrors++] = pstr(msg);
}

void errors_add_dedup(const char *msg)
{
    int k;
    for (k = 0; k < cv.nerrors; k++)
        if (strcmp(cv.errors[k], msg) == 0)
            return;
    errors_add(msg);
}

/* self.err: raise MMError("line %d: %s").  As big as err_msg: MM.INFO's
 * list of what is translated passed 400 characters. */
void cv_err(const char *fmt, ...)
{
    char buf[512];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    mm_error("line %d: %s", cv.lineno, buf);
}

/* At most 31 characters without the suffix, and a STATIC's hidden global
 * - the SUB's name, a separator and the variable's - must fit the same 32
 * (MMBasic.c findvar, 2c747af).  When the line runs, as there: the
 * declaration pass only swallows it, so a statement that finds no symbol
 * for its name asks again here. */
void long_name(const char *canon, int is_static, int local)
{
    if (strlen(canon) > 31
        || (is_static && local && cv.cur
            && strlen(cv.cur->name) + strlen(canon) > 31))
        cv_late("Variable name too long");
}

/* self.late: cv_err for an error the reference raises when the line
 * runs (statement's late_out). */
void cv_late(const char *fmt, ...)
{
    char buf[400];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    late_next = 1;
    mm_error("line %d: %s", cv.lineno, buf);
}

/* self.note: an error that must not stop the parse.  Recorded exactly
 * as cv_err would record it, but the statement is allowed to finish so
 * one bad line does not cascade into twenty. */
void cv_note(const char *fmt, ...)
{
    char buf[400];
    char text[448];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    snprintf(text, sizeof(text), "line %d: %s", cv.lineno, buf);
    errors_add_dedup(text);
}

/* self.warn: "line %d: %s", appended once */
void cv_warn(const char *fmt, ...)
{
    char buf[400];
    char text[448];
    va_list ap;
    int k;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    snprintf(text, sizeof(text), "line %d: %s", cv.lineno, buf);
    for (k = 0; k < cv.nwarnings; k++)
        if (strcmp(cv.warnings[k], text) == 0)
            return;
    GROW(cv.warnings, cv.nwarnings, cv.cwarnings);
    cv.warnings[cv.nwarnings++] = pstr(text);
}

/* ---- token access ---- */

struct tok *peek(int k)
{
    int j = cv.i + k;
    if (j >= 0 && j < cv.ntoks)
        return &cv.toks[j];
    return NULL;
}

int at_end(void)
{
    return cv.i >= cv.ntoks;
}

struct tok *nxt(void)
{
    struct tok *t = peek(0);
    if (t == NULL)
        cv_err("unexpected end of line");
    cv.i++;
    return t;
}

int is_op(const char *s, int k)
{
    struct tok *t = peek(k);
    return t != NULL && t->kind == T_OP && strcmp(t->text, s) == 0;
}

int is_kw(const char *s, int k)
{
    struct tok *t = peek(k);
    return t != NULL && t->kind == T_ID && strcmp(t->up, s) == 0;
}

int accept_op(const char *s)
{
    if (is_op(s, 0)) {
        cv.i++;
        return 1;
    }
    return 0;
}

void expect_op(const char *s)
{
    /* "syntax error" first, because that is what it is and what MMBasic
       calls it.  A bare "expected ')'" reads as a missing bracket and
       sends the reader looking for one; the real cause is usually an
       argument form this translator does not take yet, with the ')'
       simply being where it gave up. */
    if (!accept_op(s))
        cv_err("syntax error (expected '%s')", s);
}

int accept_kw(const char *s)
{
    if (is_kw(s, 0)) {
        cv.i++;
        return 1;
    }
    return 0;
}

/* Does this text parse as a justification?  mmg_just's grammar and
   MMBasic's GetJustification: [L|C|R] then [T|M|B] then [N|V|I|U|D],
   each of them optional. */
static int looks_like_just(const char *s)
{
    static const char *sets[] = { "LCR", "TMB", "NVIUD" };
    int i = 0, k;
    char *u = upper(s);
    int n = (int)strlen(u);

    for (k = 0; k < 3; k++)
        if (i < n && strchr(sets[k], u[i]) != NULL)
            i++;
    return n > 0 && i == n;
}

/* TEXT's justification: a bare word or a string.

   MMBasic tries the argument's RAW TEXT as a justification before it
   evaluates anything (Draw.c:2148-2149), which is what makes
   `TEXT x, y, s$, CM' work unquoted - picofrog writes it that way and
   so does most PicoMite code.  The ambiguity that comes with it is the
   reference's too: a variable called C loses to the justification C,
   there and here.

   Only when the word IS the whole argument: `C + "M"' has to be
   evaluated, and MMBasic tries its whole text first for the same
   reason. */
const char *just_arg(void)
{
    struct tok *t = peek(0);

    if (t != NULL && t->kind == T_ID && looks_like_just(t->text)) {
        struct tok *n = peek(1);

        if (n == NULL ||
            (n->kind == T_OP && (strcmp(n->up, ",") == 0 ||
                                 strcmp(n->up, ":") == 0)) ||
            (n->kind == T_ID && strcmp(n->up, "ELSE") == 0)) {
            cv.i += 1;
            return c_string_literal(t->text);
        }
    }
    return as_str(expr());
}

/* A bare letter, a quoted letter, or a string at run time.

   MMBasic's own two-stage form, and both stages are in its source for
   each of these: cmd_framebuffer and cmd_play try checkstring()
   against the bare token first and fall through to getCstring() +
   strcasecmp() - which is why "b" and "B" and a bare B all work, and
   why a variable is allowed where the manual only ever shows a letter.

   A quoted letter is decided HERE rather than at run time: it is
   knowable now, and an unknown one is then a translation error instead
   of something the program discovers when it plays. */
const char *kw_or_str(const struct kwval *table, const char *rt,
                      const char *what)
{
    const struct kwval *k;
    struct tok *t;

    for (k = table; k->nm; k++)
        if (is_kw(k->nm, 0)) {
            cv.i += 1;
            return sfmt("%d", k->val);
        }
    t = peek(0);
    if (t != NULL && t->kind == T_STR) {
        /* .strip().upper(), as the Python does */
        const char *b = t->text;
        const char *e;
        char *cut;
        size_t n;
        char *up;

        while (*b == ' ' || *b == '\t')
            b++;
        e = b + strlen(b);
        while (e > b && (e[-1] == ' ' || e[-1] == '\t'))
            e--;
        n = (size_t)(e - b);
        cut = salloc(n + 1);
        memcpy(cut, b, n);
        cut[n] = 0;
        up = upper(cut);
        for (k = table; k->nm; k++)
            if (strcmp(up, k->nm) == 0) {
                cv.i += 1;
                return sfmt("%d", k->val);
            }
        cv_err("%s", what);
    }
    return sfmt("%s(%s)", rt, as_str(expr()));
}

/* Which framebuffer a FRAMEBUFFER argument names, as a C expression.
   N is the screen, F the off-screen buffer and L the layer; 2 and T are
   the VGA and HDMI PicoMite's second framebuffer and top layer, which
   the kernel has on a PC (display.h) and refuses on the board.  The 2 is
   a number to the lexer, so it is looked for first. */
const char *fb_buf(void)
{
    static const struct kwval bufs[] = {
        { "N", 0 }, { "F", 1 }, { "L", 2 }, { "2", 3 }, { "T", 4 },
        { NULL, 0 }
    };
    struct tok *t = peek(0);
    const char *e;

    if (t != NULL && t->kind == T_NUM && strcmp(t->text, "2") == 0
        && strcmp(t->up, "I") == 0) {
        cv.i += 1;
        return "3";
    }
    e = kw_or_str(bufs, "__mmb_fbsel", "expected N, F, L, 2 or T");
    if (!(e[0] >= '0' && e[0] <= '9'))
        cv.uses_fbsel = 1;
    return e;
}

/* ELSE terminates a statement too (single-line IF). */
int stmt_end(void)
{
    return at_end() || is_op(":", 0) || is_kw("ELSE", 0);
}

/* ---- emission ---- */

void out_append(struct outbuf *o, const char *line)
{
    GROW(o->lines, o->n, o->cap);
    o->lines[o->n++] = line;
}

void out_insert(struct outbuf *o, int where, const char *line)
{
    GROW(o->lines, o->n, o->cap);
    memmove(o->lines + where + 1, o->lines + where,
            sizeof(*o->lines) * (size_t)(o->n - where));
    o->lines[where] = line;
    o->n++;
}

void emit(const char *text)
{
    char *ln;
    int k;

    if (cv.mode != M_EMIT)
        return;
    ln = palloc((size_t)cv.indent * 4 + strlen(text) + 1);
    for (k = 0; k < cv.indent * 4; k++)
        ln[k] = ' ';
    strcpy(ln + k, text);
    out_append(cv.out, ln);
}

/* Index of the line emit() just wrote, or -1 outside emission.
 *
 * For patching a call after the fact - see do_print, which turns the
 * last item of a PRINT into its flushing variant. */
int last_line(void)
{
    if (cv.mode != M_EMIT)
        return -1;
    return cv.out->n - 1;
}

void raw(const char *text)
{
    if (cv.mode != M_EMIT)
        return;
    out_append(cv.out, pstr(text));
}

char *newtmp(const char *pfx)
{
    cv.tmpn++;
    return sfmt("__%s%d", pfx, cv.tmpn);
}

/* ---- labels: find-or-create the record for one name ---- */

struct label *label_rec(const char *canon)
{
    int k;
    struct label *l;

    for (k = 0; k < cv.nlabels; k++)
        if (strcmp(cv.labels[k].name, canon) == 0)
            return &cv.labels[k];
    GROW(cv.labels, cv.nlabels, cv.clabels);
    l = &cv.labels[cv.nlabels++];
    memset(l, 0, sizeof(*l));
    l->name = pstr(canon);
    return l;
}

/* ---- symbol lookup / creation ---- */

static struct sym *table_get(struct sym **tab, int n, const char *canon)
{
    int k;
    for (k = 0; k < n; k++)
        if (strcmp(tab[k]->name, canon) == 0)
            return tab[k];
    return NULL;
}

/* Local (or param) first, then global.  NULL if unknown. */
struct sym *sym_lookup(const char *canon)
{
    struct sym *s;

    if (cv.cur != NULL) {
        s = table_get(cv.cur->locals, cv.cur->nlocals, canon);
        if (s != NULL)
            return s;
    }
    return table_get(cv.globals, cv.nglobals, canon);
}

struct sym *sym_new(const char *canon, int ty, const char *acc)
{
    struct sym *s = palloc(sizeof(*s));

    memset(s, 0, sizeof(*s));
    s->name = pstr(canon);
    s->disp = s->name;
    s->ty = ty;
    s->acc = pstr(acc);
    s->declared_in = "";
    s->bacc = "";               /* (Sym.bacc: a NULL %s stops the CMM2's newlib) */
    return s;
}

/* findvar will not make a variable with a SUB or FUNCTION's name,
   whatever either's suffix (48b4680): DIM, LOCAL, STATIC, CONST, a
   parameter and an implied variable alike.  Only a FUNCTION's own result
   is exempt (V_FUNCT), and that never comes here. */
void sub_fun_named(const char *canon)
{
    /* when the line runs, as there; a parameter's is raised in the
       declaration pass, so it stays a refusal */
    if (routine_name_known(canon))
        cv_late("A sub/fun has the same name: %s", upper(canon));
}

/* s is written here.  For a parameter that decides how a string member
   is passed to it: a copy is the member exactly while the routine only
   reads it (pass_arg). */
void wrote(struct sym *s)
{
    if (s != NULL && s->is_param)
        s->written = 1;
}

/* Is parameter p written - by its routine, or by a by-reference
   parameter it is passed on to?  The depth bound ends a cycle of
   routines passing it round. */
/* A subscript's value when it is an integer literal - 1LL, or (int)(1LL)
 * as an element's index is written - else "". */
static const char *lv_index(const char *text)
{
    size_t len = strlen(text);
    long long n;

    if (strncmp(text, "(int)(", 6) == 0 && len >= 7 && text[len - 1] == ')'
        && whole_call(text + 5, "") != NULL)
        text = sfmt("%.*s", (int)(len - 7), text + 6);
    if (int_literal(text, &n))
        return sfmt("%s", dec64(n));
    return "";
}

/* A C lvalue as a write and an argument are compared: a subscript that is
 * an integer literal becomes its value and any other is blank -
 * H->v_a[(int)(1LL)].m_s is v_a[1].m_s, and v_a[(int)(i)].m_s is
 * v_a[].m_s - and lv_match lets a blank one match any: an index not
 * known here may be any, but two literals that differ are two elements
 * (FUZIX #38).  The globals' H-> goes too: the heap fixup adds it between
 * the scan, which records the writes, and the emit, which asks.  (A
 * routine's local structure of a global's name then reads as that
 * global: a refusal too many, never a wrong translation.) */
static char *norm_lvalue(const char *code)
{
    char *out = salloc(strlen(code) + 32), *o = out;
    char *sub = salloc(strlen(code) + 1);
    int depth = 0, ns = 0;

    for (; *code; code++) {
        if (strncmp(code, "H->", 3) == 0) {
            code += 2;
            continue;
        }
        if (*code == '[') {
            depth++;
            if (depth == 1) {
                ns = 0;
                continue;
            }
        } else if (*code == ']') {
            depth--;
            if (depth == 0) {
                sub[ns] = 0;
                o += sprintf(o, "[%s]", lv_index(sub));
                continue;
            }
        }
        if (depth == 0)
            *o++ = *code;
        else
            sub[ns++] = *code;
    }
    *o = 0;
    return out;
}

/* Do the normalised lvalues a and b reach the same thing - or, with
 * prefix, b something inside a?  A blank subscript matches any. */
static int lv_match(const char *a, const char *b, int prefix)
{
    while (*a && *b) {
        if (*a == '[' && *b == '[') {
            const char *ea = strchr(a, ']'), *eb = strchr(b, ']');
            size_t la = (size_t)(ea - a - 1), lb = (size_t)(eb - b - 1);

            if (la && lb && (la != lb || strncmp(a + 1, b + 1, la) != 0))
                return 0;
            a = ea + 1;
            b = eb + 1;
            continue;
        }
        if (*a != *b)
            return 0;
        a++;
        b++;
    }
    if (*a)
        return 0;
    return *b == 0 || (prefix && (*b == '.' || *b == '['));
}

/* A write w made through the structure parameter qa, as a write to the
 * structure sa the call gave it; NULL when w is not through qa. */
static const char *lv_through(const char *w, const char *qa, const char *sa)
{
    size_t n = strlen(qa);

    if (strncmp(w, qa, n) != 0
        || (w[n] != 0 && w[n] != '.' && w[n] != '['))
        return NULL;
    return sfmt("%s%s", sa, w + n);
}

/* A callee's write as it reaches the caller (close_writes): through a
 * structure parameter the call gave a structure, a write to that; a write
 * through another parameter, none; any other, itself. */
static const char *lv_reach(const char *w, const struct callrec *c)
{
    int k;

    for (k = 0; k < c->nb; k++) {
        const char *t = lv_through(w, c->qa[k], c->sa[k]);

        if (t != NULL)
            return t;
    }
    if (strncmp(w, "(*p_", 4) == 0)
        return NULL;
    return w;
}

/* A call made in the routine being scanned, with the structure arguments
 * it gives r's structure parameters: close_writes follows r's writes
 * through them back into this routine (FUZIX #38). */
void record_call(struct routine *r, struct arglist *args)
{
    int n = args->n < r->nparams ? args->n : r->nparams;
    struct callrec *c;
    int k;

    if (cv.mode != M_SCAN || cv.cur == NULL)
        return;
    GROW(cv.cur->calls, cv.cur->ncalls, cv.cur->ccalls);
    c = &cv.cur->calls[cv.cur->ncalls++];
    c->name = pstr(r->name);
    c->qa = palloc(sizeof(char *) * (size_t)(n ? n : 1));
    c->sa = palloc(sizeof(char *) * (size_t)(n ? n : 1));
    c->nb = 0;
    for (k = 0; k < n; k++) {
        struct sym *p = r->params[k];
        struct arg *a = &args->a[k];

        if (p->stype == NULL || a->kind == ARG_NONE)
            continue;
        c->qa[c->nb] = pstr(norm_lvalue(p->acc));
        c->sa[c->nb] = pstr(norm_lvalue(a->kind == ARG_VAR ? a->s->acc
                                                           : a->v.code));
        c->nb++;
    }
}

static int list_has(const char **l, int n, const char *s)
{
    int k;

    for (k = 0; k < n; k++)
        if (strcmp(l[k], s) == 0)
            return 1;
    return 0;
}

/* Each routine's member and structure writes with those of the routines
 * it calls, as they reach it: a callee's writes through a structure
 * parameter as writes to the argument it was given, and its writes under
 * a global's name as they are.  Its other writes - through a parameter
 * not given a structure here - are its own.  Before, a write made by a
 * routine the routine called was not followed, and ShowP g.s, g calling
 * Inner p, which set q.s, printed a where PicoMite prints b (FUZIX #38).
 * Struct types do not nest in themselves, so the lvalues stay finite;
 * the bound is a guard. */
void close_writes(void)
{
    int k, j, b, pass, w;

    for (k = 0; k < cv.nroutines; k++) {
        struct routine *r = cv.routines[k];

        for (j = 0; j < r->nmwrites; j++) {
            GROW(r->mwrites_all, r->nmwrites_all, r->cmwrites_all);
            r->mwrites_all[r->nmwrites_all++] = r->mwrites[j];
        }
        for (j = 0; j < r->nswrites; j++) {
            GROW(r->swrites_all, r->nswrites_all, r->cswrites_all);
            r->swrites_all[r->nswrites_all++] = r->swrites[j];
        }
    }
    for (pass = 0; pass < 64; pass++) {
        int changed = 0;

        for (k = 0; k < cv.nroutines; k++) {
            struct routine *r = cv.routines[k];

            for (j = 0; j < r->ncalls; j++) {
                const struct callrec *c = &r->calls[j];
                struct routine *s = NULL;

                for (b = 0; b < cv.nroutines; b++)
                    if (strcmp(cv.routines[b]->name, c->name) == 0) {
                        s = cv.routines[b];
                        break;
                    }
                if (s == NULL)
                    continue;
                for (w = 0; w < s->nmwrites_all; w++) {
                    const char *t = lv_reach(s->mwrites_all[w], c);

                    if (t != NULL
                        && !list_has(r->mwrites_all, r->nmwrites_all, t)) {
                        GROW(r->mwrites_all, r->nmwrites_all,
                             r->cmwrites_all);
                        r->mwrites_all[r->nmwrites_all++] = pstr(t);
                        changed = 1;
                    }
                }
                for (w = 0; w < s->nswrites_all; w++) {
                    const char *t = lv_reach(s->swrites_all[w], c);

                    if (t != NULL
                        && !list_has(r->swrites_all, r->nswrites_all, t)) {
                        GROW(r->swrites_all, r->nswrites_all,
                             r->cswrites_all);
                        r->swrites_all[r->nswrites_all++] = pstr(t);
                        changed = 1;
                    }
                }
            }
        }
        if (!changed)
            break;
    }
}

/* A string member (or, whole, a structure) written in the routine being
 * scanned, by the lvalue it is written through. */
void member_written(const char *code, int whole)
{
    struct routine *r = cv.cur;
    const char *k;
    int j;

    if (cv.mode != M_SCAN || r == NULL)
        return;
    k = norm_lvalue(code);
    if (whole) {
        for (j = 0; j < r->nswrites; j++)
            if (strcmp(r->swrites[j], k) == 0)
                return;
        GROW(r->swrites, r->nswrites, r->cswrites);
        r->swrites[r->nswrites++] = pstr(k);
    } else {
        for (j = 0; j < r->nmwrites; j++)
            if (strcmp(r->mwrites[j], k) == 0)
                return;
        GROW(r->mwrites, r->nmwrites, r->cmwrites);
        r->mwrites[r->nmwrites++] = pstr(k);
    }
}

/* Does routine r write this string member under its own name - the
 * member itself, or the structure (or array of them) it is in - itself
 * or in a routine it calls (close_writes)? */
int changes_member(const struct routine *r, const char *code)
{
    const char *k = norm_lvalue(code);
    int j;

    for (j = 0; j < r->nmwrites_all; j++)
        if (lv_match(r->mwrites_all[j], k, 0))
            return 1;
    for (j = 0; j < r->nswrites_all; j++)
        if (lv_match(r->swrites_all[j], k, 1))
            return 1;
    return 0;
}

/* Does routine r write this string member through its structure
 * parameter qacc, given the structure scode - (*p_p).m_s written where
 * the call passed &g for p, and the member is g.s?  The write is read
 * as the structure's own, by its lvalue. */
int changes_through(const struct routine *r, const char *code,
                    const char *qacc, const char *scode)
{
    const char *k = norm_lvalue(code);
    const char *qa = norm_lvalue(qacc);
    const char *sa = norm_lvalue(scode);
    int j;

    for (j = 0; j < r->nmwrites_all; j++) {
        const char *t = lv_through(r->mwrites_all[j], qa, sa);

        if (t != NULL && lv_match(t, k, 0))
            return 1;
    }
    for (j = 0; j < r->nswrites_all; j++) {
        const char *t = lv_through(r->swrites_all[j], qa, sa);

        if (t != NULL && lv_match(t, k, 1))
            return 1;
    }
    return 0;
}

int writes(struct sym *p, int depth)
{
    int k;

    if (p->written)
        return 1;
    if (depth >= 64 || p->npasses == 0)
        return 0;
    for (k = 0; k < p->npasses; k++)
        if (writes(p->passes[k], depth + 1))
            return 1;
    return 0;
}

/* Explicit DIM / LOCAL / STATIC / CONST / parameter. */
/* DIMmed again, after an ERASE, with other bounds: it is made again when
 * that line runs, so it cannot be a C array with the first DIM's bounds
 * in its type - the second wrote past it (FUZIX #31). */
int dimmed_again(const char *canon, const char *scope, const char **dims,
                 int ndims)
{
    struct sym *prev = strcmp(scope, "local") == 0
        ? table_get(cv.cur->locals, cv.cur->nlocals, canon)
        : table_get(cv.globals, cv.nglobals, canon);
    int k;

    if (prev == NULL || !prev->is_array || dims == NULL)
        return 0;
    if (prev->ndims != ndims)
        return 1;
    for (k = 0; k < ndims; k++)
        if (strcmp(prev->dims[k], dims[k]) != 0)
            return 1;
    return 0;
}

struct sym *declare(const char *canon, int ty, const char *scope,
                    const char **arr_dims, int ndims, int is_static)
{
    int local = strcmp(scope, "local") == 0;
    struct sym *old, *s;
    int pass;

    for (pass = 0; pass < 2; pass++) {
        /* only built-ins that can appear without brackets are genuinely
         * reserved; MIN, LEN and friends are told apart from a variable
         * by the '(' that follows them */
        char *nm = upper(pass ? sfmt("%s$", canon) : sstr(canon));
        if (bare_builtin(nm))
            cv_err("'%s' is a built-in function and cannot be used as "
                   "a variable name", canon);
    }
    long_name(canon, is_static, local);
    sub_fun_named(canon);
    old = local ? table_get(cv.cur->locals, cv.cur->nlocals, canon)
                : table_get(cv.globals, cv.nglobals, canon);
    if (old != NULL) {
        if (old->ty != ty)
            cv_err("'%s' already declared as %s", canon,
                   tyname_of(old->ty));
        return old;
    }
    s = sym_new(canon, ty, cvar(canon));
    s->where = cv.lineno;
    s->is_static = is_static;
    s->declared_in = (local && cv.cur) ? cv.cur->name : "";
    if (arr_dims != NULL) {
        int k;
        s->is_array = 1;
        s->ndims = ndims;
        s->dims = palloc(sizeof(char *) * (size_t)(ndims ? ndims : 1));
        for (k = 0; k < ndims; k++)
            s->dims[k] = pstr(arr_dims[k]);
    }
    if (local) {
        GROW(cv.cur->locals, cv.cur->nlocals, cv.cur->clocals);
        cv.cur->locals[cv.cur->nlocals++] = s;
        GROW(cv.cur->local_order, cv.cur->nlocal_order,
             cv.cur->clocal_order);
        cv.cur->local_order[cv.cur->nlocal_order++] = s->name;
        if (is_static) {
            GROW(cv.cur->statics, cv.cur->nstatics, cv.cur->cstatics);
            cv.cur->statics[cv.cur->nstatics++] = s;
        }
    } else {
        GROW(cv.globals, cv.nglobals, cv.cglobals);
        cv.globals[cv.nglobals++] = s;
    }
    return s;
}

/* The stand-in for a name OPTION EXPLICIT has not declared, in a
 * statement that opens or closes a block (late_out): a file static for
 * the name and type, made only by a program that needs it.  One per name,
 * so two loops on two such names do not share a counter: nested, they
 * never ended (FUZIX #34).  In the test of an ELSEIF or a CASE it is
 * reached through mm_undecl, which is the error itself - where findvar
 * raises it, when the test is made, which is only when the branches
 * before were not taken.  Elsewhere the error goes in front of the
 * statement (late_out). */
static struct sym *undecl_sym(const char *canon, int sfx)
{
    int ty = (sfx != TY_NONE) ? sfx : cv.opt_default;
    const char *nm, *msg;
    int k;

    if (ty == TY_NONE)
        cv_err("OPTION DEFAULT NONE: '%s' has no type", canon);
    nm = sfmt("__mm_ud%c_%s", ty == TY_I ? 'i' : ty == TY_F ? 'f' : 's',
              cvar(canon));
    for (k = 0; k < cv.nundecl; k++)
        if (strcmp(cv.undecl[k], nm) == 0)
            break;
    if (k == cv.nundecl) {
        GROW(cv.undecl, cv.nundecl, cv.cundecl);
        cv.undecl[cv.nundecl++] = pstr(nm);
    }
    if (!cv.undecl_test)
        return sym_new(canon, ty, nm);
    msg = sfmt("\"%s is not declared\"", upper(canon));
    if (ty == TY_S)
        return sym_new(canon, ty,
                       sfmt("((char *)mm_undecl(%s, %s))", nm, msg));
    return sym_new(canon, ty, sfmt("(*(%s *)mm_undecl(&%s, %s))",
                                   ty == TY_I ? "MMINTEGER" : "MMFLOAT",
                                   nm, msg));
}

/* A name used in an expression or as an assignment target.  If it is
 * not already known then MMBasic creates it, right here, as a GLOBAL -
 * even inside a subroutine.  The implied-declaration rule; this is the
 * one place it happens. */
struct sym *reference(const char *word, int as_array)
{
    int sfx;
    char *canon = split_suffix(word, &sfx);
    struct sym *s = sym_lookup(canon);
    int ty;

    if (s != NULL) {
        if (sfx != TY_NONE && sfx != s->ty)
            cv_err("'%s' is %s but used as %s", canon,
                   tyname_of(s->ty), tyname_of(sfx));
        note_touch(canon, s);
        return s;
    }
    /* One of the firmware's functions that is not translated -
     * GETSCANLINE bare, DEVICE(WII ...) with its brackets - is no variable
     * there, and "not declared" when it runs would be a wrong answer: an
     * honest gap, listed (FUZIX #25). */
    if (fwfunction_in(upper(word), as_array))
        cv_err("%s is not translated", word);
    /* at most 31 characters without the suffix (findvar, 2c747af), and
     * only when the line runs: a long name is never made, so every use of
     * one comes here */
    if (strlen(canon) > 31)
        cv_late("Variable name too long");
    /* MM. is MMBasic's own namespace, not the program's: a name in it
     * is a read we have not translated, and turning it into an implied
     * variable makes it answer 0 for ever.  MM.WIDTH did exactly that -
     * it compiled clean and printed 0 where a PicoMite prints 80.  The
     * translated ones never reach here; they are matched in the builtin
     * path above. */
    if (strncmp(canon, "mm.", 3) == 0)
        cv_err("%s is not translated", word);
    /* A structure's member reached from a place that takes only plain
     * variables: made implied, it was a FLOAT of its own called "p.x"
     * and the member never changed */
    if (strchr(canon, '.') != NULL && struct_named(canon))
        cv_note("structure member %s is not translated here", word);
    /* not known -> implied global.  A name with a '(' after it stays a
     * line we did not translate: it may be an array that was never made,
     * but it may as well be a firmware function we have not got -
     * DEVICE(WII RY) in robots - and "not declared" when it runs would be
     * a wrong answer where this is an honest gap. */
    if (as_array)
        cv_err("array '%s' used but never DIMensioned", canon);
    /* findvar's order, and when the line runs as there: anything under
     * OPTION EXPLICIT is "NAME is not declared"; only then is a SUB or
     * FUNCTION of the name "A sub/fun has the same name". */
    if (cv.opt_explicit) {
        if (cv.undecl_standin)
            return undecl_sym(canon, sfx);
        cv_late("%s is not declared", upper(canon));
    }
    ty = (sfx != TY_NONE) ? sfx : cv.opt_default;
    if (ty == TY_NONE)
        cv_err("OPTION DEFAULT NONE: '%s' has no type", canon);
    sub_fun_named(canon);
    if (cv.mode != M_EMIT) {
        struct implied_rec *r;
        s = sym_new(canon, ty, cvar(canon));
        s->disp = pstr(word);
        s->where = cv.lineno;
        s->implied = 1;
        GROW(cv.globals, cv.nglobals, cv.cglobals);
        cv.globals[cv.nglobals++] = s;
        GROW(cv.implied, cv.nimplied, cv.cimplied);
        r = &cv.implied[cv.nimplied++];
        r->name = s->name;
        r->ty = ty;
        r->line = cv.lineno;
        r->routine = cv.cur ? cv.cur->name : "";
        note_touch(canon, s);
        return s;
    }
    cv_err("internal: '%s' unresolved in emit pass", canon);
    return NULL;
}

/* Remember that this SUB/FUNCTION reached out to a global. */
void note_touch(const char *canon, struct sym *s)
{
    int k;

    if (cv.mode != M_SCAN || cv.cur == NULL)
        return;
    if (s->is_const || s->is_param)
        return;
    if (table_get(cv.cur->locals, cv.cur->nlocals, canon) != NULL)
        return;
    for (k = 0; k < cv.cur->ngtouch; k++)
        if (strcmp(cv.cur->gtouch[k].name, canon) == 0)
            return;
    GROW(cv.cur->gtouch, cv.cur->ngtouch, cv.cur->cgtouch);
    cv.cur->gtouch[cv.cur->ngtouch].name = pstr(canon);
    cv.cur->gtouch[cv.cur->ngtouch].line = cv.lineno;
    cv.cur->ngtouch++;
}

/* ---- value coercions ---- */

/* The argument text when code is exactly name(...) - the call is the
 * whole expression - else NULL.  Quoted C text is skipped. */
const char *whole_call(const char *code, const char *name)
{
    size_t ln = strlen(name);
    size_t n = strlen(code);
    size_t i;
    int depth = 0;

    if (strncmp(code, name, ln) != 0 || code[ln] != '(' || n < ln + 2
        || code[n - 1] != ')')
        return NULL;
    for (i = ln; i < n; i++) {
        char c = code[i];

        if (c == '"' || c == '\'') {
            i++;
            while (i < n && code[i] != c)
                i += code[i] == '\\' ? 2 : 1;
        } else if (c == '(') {
            depth++;
        } else if (c == ')') {
            depth--;
            if (depth == 0) {
                char *a;

                if (i != n - 1)
                    return NULL;
                a = palloc(i - ln);
                memcpy(a, code + ln + 1, i - ln - 1);
                a[i - ln - 1] = 0;
                return a;
            }
        }
    }
    return NULL;
}

/* The argument text when code is a VAL(...) - bracketed, or under unary
 * minuses, as deep as the program has it - with *neg set when there is
 * an odd number of minuses; else NULL.  Brackets leave a value as it is
 * and op_neg leaves an integer an integer, so -VAL(a$) and (VAL(a$))
 * still have StrVal's type, which PRINT and STR$ show (FUZIX #28). */
const char *val_of(const char *code, int *neg)
{
    *neg = 0;
    for (;;) {
        const char *a = whole_call(code, "mm_val");
        size_t n = strlen(code);

        if (a != NULL)
            return a;
        if (n >= 4 && strncmp(code, "(-(", 3) == 0 && code[n - 1] == ')') {
            char *mid = sfmt("%.*s", (int)(n - 2), code + 1);
            const char *inner = whole_call(mid, "-");

            if (inner != NULL) {
                code = inner;
                *neg = !*neg;
                continue;
            }
        }
        code = whole_call(code, "");
        if (code == NULL)
            return NULL;
    }
}

/* A CHOICE of an integer and a float, by its code: the Python's
 * mixed_choice dict, looked up linearly.  fun_ternary returns the chosen
 * argument with its own type, decided as it runs; PRINT, STR$ and an
 * integer target take each branch in its type. */
struct mixed { const char *code, *cond; struct val a, b; };
static struct mixed *mixed_tab;
static int nmixed, cmixed;

void mixed_choice_put(const char *code, const char *cond, struct val a,
                      struct val b)
{
    struct mixed *m;

    if (mixed_choice_get(code) != NULL)
        return;                     /* the dict keeps the first: same parts */
    if (nmixed == cmixed) {
        cmixed = cmixed ? cmixed * 2 : 16;
        mixed_tab = xrealloc(mixed_tab, sizeof *mixed_tab * (size_t)cmixed);
    }
    m = &mixed_tab[nmixed++];
    m->code = pstr(code);
    m->cond = pstr(cond);
    m->a = a;
    m->a.code = pstr(a.code);
    m->b = b;
    m->b.code = pstr(b.code);
}

const struct mixed *mixed_choice_get(const char *code)
{
    int k;

    for (k = 0; k < nmixed; k++)
        if (strcmp(mixed_tab[k].code, code) == 0)
            return &mixed_tab[k];
    return NULL;
}

const char *mixed_cond(const struct mixed *m) { return m->cond; }
struct val mixed_a(const struct mixed *m) { return m->a; }
struct val mixed_b(const struct mixed *m) { return m->b; }

const char *as_int(struct val v)
{
    if (v.ty == TY_I)
        return v.code;
    if (v.ty == TY_F) {
        /* VAL taken as an integer.  fun_val's answer is an INTEGER for an
           integer string, so an integer target, an integer argument or an
           integer operator gets it exactly - through a float
           VAL("9007199254740993") lost its last digit and
           HEX$(VAL("&H7FFFFFFFFFFFFFFF")) was "Number too large".
           -VAL(...) is the integer negated, as op_neg leaves an integer,
           and brackets change nothing. */
        int neg;
        const char *a = val_of(v.code, &neg);
        const struct mixed *mc;

        if (a != NULL)
            return sfmt(neg ? "(-(mm_vali(%s)))" : "mm_vali(%s)", a);
        /* a CHOICE of an integer and a float: each branch in its type */
        mc = mixed_choice_get(v.code);
        if (mc != NULL)
            return sfmt("((%s) != 0 ? (%s) : (%s))", mc->cond,
                        as_int(mc->a), as_int(mc->b));
        /* A float the program text fixes - a literal, or a CONST of one,
           MIN and MAX of literals among them - converted now, as mm_toint
           would convert it: a STATIC array's bound has to be a C constant
           (FUZIX #22).  Rounded half away from zero below 2^52 as the
           runtime does; beyond that, or a NaN, the runtime answers. */
        {
            double lv;

            if (literal_value(v.code, &lv) && lv == lv
                && lv <= 4503599627370495.0 && lv >= -4503599627370495.0) {
                long long k = lv < 0.0 ? (long long)(lv - 0.5)
                                       : (long long)(lv + 0.5);

                return k >= 0 ? sfmt("%sLL", dec64(k))
                              : sfmt("(-(%sLL))", dec64(-k));
            }
        }
        return sfmt("mm_toint(%s)", v.code);
    }
    if (v.ty == TY_T)
        cv_err("a whole structure cannot be used in an expression");
    cv_err("string used where a number is required");
    return NULL;
}

const char *as_flt(struct val v)
{
    if (v.ty == TY_F)
        return v.code;
    if (v.ty == TY_I) {
        /* integer ^ integer where a float is wanted: op_exp's float for
           a negative exponent, which the integer form cannot hold */
        const char *a = whole_call(v.code, "mm_ipow");
        const char *f;

        if (a != NULL)
            return sfmt("mm_ipowf(%s)", a);
        f = float_form_of_int_literal(v.code);
        return f != NULL ? f : sfmt("(MMFLOAT)(%s)", v.code);
    }
    if (v.ty == TY_T)
        cv_err("a whole structure cannot be used in an expression");
    cv_err("string used where a number is required");
    return NULL;
}

/* An MMBasic string - length byte, data, NUL - not a C one.  The callee
   is expected to know that and use mm_slen/mm_cstr. */
const char *as_str(struct val v)
{
    if (v.ty == TY_S)
        return v.code;
    if (v.ty == TY_T)
        cv_err("a whole structure cannot be used in an expression");
    cv_err("number used where a string is required");
    return NULL;
}

struct val need_num(struct val v)
{
    if (v.ty == TY_S)
        cv_err("string used where a number is required");
    return v;
}
