/* websharness - the WEB TCP server against a real client, on the host.
 *
 * The .bas gate (webservz) covers the peer-less semantics; a
 * one-process client-and-server round trip would deadlock by design
 * (interrupts fire at statement boundaries, on both firmwares), so
 * the live paths are proven here with a forked plain-socket client:
 *
 *   - accept into a slot, READ hands over the request ONCE
 *     (inttrig consumed), nulls arrive as spaces;
 *   - TRANSMIT CODE is the three-digits-over-404 status line;
 *   - TRANSMIT FILE sends the reference header and the exact bytes;
 *   - SEND pushes raw payload;
 *   - a second connection lands in the next slot.
 *
 * Exit status is the verdict, as make check's harness pass expects.
 */

#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/time.h>
#include <sys/wait.h>
#include "mmb_runtime.h"

/* ---- the little the headers need from the runtime ------------------- */

/* An error ends the run, unless an exchange is waiting for one: then it
   is counted and the runtime carries on, as after an ON ERROR SKIP. */
static int expect_error, errors;

void mm_error(const char *msg)
{
    if (expect_error) {
        errors++;
        return;
    }
    fprintf(stderr, "websharness: mm_error: %s\n", msg);
    exit(1);
}

MMINTEGER mm_us(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (MMINTEGER)tv.tv_sec * 1000000 + tv.tv_usec;
}

void mm_pause(MMFLOAT ms)
{
    usleep((useconds_t)(ms * 1000.0));
}

void *mm_lheap(unsigned long n)
{
    return calloc(1, n);
}

void mm_lfree(void *p)
{
    free(p);
}

void mm_int_to_str(char *p, long long v, int base)
{
    (void)base;
    sprintf(p, "%lld", v);
}

void mm_float_to_str(char *p, MMFLOAT v, int m, int n, unsigned char c)
{
    (void)m; (void)n; (void)c;
    sprintf(p, "%g", (double)v);
}

MMINTEGER mm_filesize(const char *m)
{
    char path[256];
    FILE *f;
    long sz;
    int n = (unsigned char)m[0];

    memcpy(path, m + 1, n);
    path[n] = 0;
    f = fopen(path, "rb");
    if (!f)
        return -1;
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fclose(f);
    return sz;
}

#include "mmb_net.h"
#include "mmb_webs.h"

static void mstr(char *dst, const char *s)
{
    size_t n = strlen(s);
    dst[0] = (char)n;
    memcpy(dst + 1, s, n);
}

static int fails;

static void check(const char *what, int ok)
{
    if (ok)
        printf("ok %s\n", what);
    else {
        fprintf(stderr, "FAIL %s\n", what);
        fails++;
    }
}

/* wait for a slot to hold a request, pumping the poll */
static int pump_until_trig(int deadline_ms)
{
    int i, t;

    for (t = 0; t < deadline_ms; t += 5) {
        mmg_webs_poll();
        for (i = 0; i < MMW_NSLOT; i++)
            if (mm_webs_trig[i])
                return i;
        usleep(5000);
    }
    return -1;
}

/* ---- the client (forked) -------------------------------------------- */

/* rcvbuf: a receive buffer this small, or 0 for the default */
static int cconnect_buf(int port, int rcvbuf)
{
    unsigned char sa[16], loop[4] = { 127, 0, 0, 1 };
    int fd = socket(AF_INET, SOCK_STREAM, 0);

    if (fd >= 0 && rcvbuf)
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof rcvbuf);
    mmn_sin(sa, loop, port);
    if (fd < 0 || connect(fd, (struct sockaddr *)sa, 16) < 0)
        _exit(3);
    return fd;
}

static int cconnect(int port)
{
    return cconnect_buf(port, 0);
}

/* exchanges 5 and 6: a SEND bigger than every buffer between the two */
#define SLOWN	(512L * 1024)

/* exchange 7: a request that arrives in two pieces */
#define POSTHEAD "POST /form HTTP/1.1\r\nContent-Length: 13\r\n\r\n"
#define POSTBODY "name=fred&x=1"

static long creadall(int fd, char *buf, long max)
{
    long got = 0;
    int n;

    for (;;) {
        n = read(fd, buf + got, max - got);
        if (n <= 0)
            break;
        got += n;
    }
    return got;
}

static void client(int port)
{
    char buf[4096];
    long n;
    int fd;

    /* exchange 1: a request with an embedded NUL; expect 204 */
    fd = cconnect(port);
    if (write(fd, "AB\0CD", 5) != 5)
        _exit(4);
    n = creadall(fd, buf, sizeof(buf));
    if (n != 16 || memcmp(buf, "HTTP/1.0 204\r\n\r\n", 16))
        _exit(5);
    close(fd);

    /* exchange 2: expect the served file, header and body */
    fd = cconnect(port);
    if (write(fd, "GET", 3) != 3)
        _exit(6);
    n = creadall(fd, buf, sizeof(buf));
    buf[n > 0 ? n : 0] = 0;
    if (!strstr(buf, "HTTP/1.1 200 OK\r\nServer:CPi\r\n"))
        _exit(7);
    if (!strstr(buf, "Content-type:text/plain\r\nContent-Length:26\r\n\r\n"))
        _exit(8);
    if (!strstr(buf, "abcdefghijklmnopqrstuvwxyz"))
        _exit(9);
    close(fd);

    /* exchange 3: raw SEND then server close */
    fd = cconnect(port);
    if (write(fd, "PING", 4) != 4)
        _exit(10);
    n = creadall(fd, buf, sizeof(buf));
    if (n != 4 || memcmp(buf, "PONG", 4))
        _exit(11);
    close(fd);

    /* exchange 4: TRANSMIT PAGE - substitution, the '{{' escape, and
       the CRLF CRLF tail inside the counted body */
    fd = cconnect(port);
    if (write(fd, "PAGE", 4) != 4)
        _exit(12);
    n = creadall(fd, buf, sizeof(buf));
    buf[n > 0 ? n : 0] = 0;
    if (!strstr(buf, "HTTP/1.1 200 OK\r\nServer:CPi\r\n"))
        _exit(13);
    if (!strstr(buf, "Content-type:text/html\r\nContent-Length:21\r\n"))
        _exit(14);
    if (!strstr(buf, "\r\n\r\nT=42 N={X}} L=200\r\n\r\n"))
        _exit(15);
    close(fd);

    /* exchange 5: a slow reader (#51).  A 4K receive buffer, read 4K
       every 50 ms: the 512K SEND keeps the server's window full for
       about 7 s, acknowledged all the way.  Every byte is checked. */
    {
        static char big[4096];
        long tot = 0, k;

        fd = cconnect_buf(port, 4096);
        if (write(fd, "SLOW", 4) != 4)
            _exit(16);
        for (;;) {
            n = read(fd, big, sizeof(big));
            if (n <= 0)
                break;
            for (k = 0; k < n; k++)
                if (big[k] != (char)((tot + k) * 7))
                    _exit(17);
            tot += n;
            usleep(50000);
        }
        if (tot != SLOWN)
            _exit(18);
        close(fd);
    }

    /* exchange 6: the client asks and goes, with a reset (SO_LINGER
       0): the server's send must fail at once, not after 5 s (#51) */
    {
        struct linger lg = { 1, 0 };

        fd = cconnect(port);
        if (write(fd, "GONE", 4) != 4)
            _exit(19);
        setsockopt(fd, SOL_SOCKET, SO_LINGER, &lg, sizeof lg);
        close(fd);
    }

    /* exchange 7: a POST in two pieces, the body 300 ms after its
       header (PicoMite ee2a448): both must reach the program */
    fd = cconnect(port);
    if (write(fd, POSTHEAD, sizeof(POSTHEAD) - 1) != sizeof(POSTHEAD) - 1)
        _exit(20);
    usleep(300000);
    if (write(fd, POSTBODY, sizeof(POSTBODY) - 1) != sizeof(POSTBODY) - 1)
        _exit(21);
    n = creadall(fd, buf, sizeof(buf));
    if (n != 16 || memcmp(buf, "HTTP/1.0 204\r\n\r\n", 16))
        _exit(22);
    close(fd);
    _exit(0);
}

static double since(const struct timeval *a)
{
    struct timeval b;

    gettimeofday(&b, NULL);
    return (b.tv_sec - a->tv_sec) + (b.tv_usec - a->tv_usec) / 1e6;
}

/* ---- the server side, driven exactly as generated code drives it ---- */

int main(void)
{
    static MMINTEGER req[257];
    static MMINTEGER pay[8];
    char fname[64], mime[32];
    struct sockaddr_in bound;
    socklen_t bl = sizeof(bound);
    FILE *f;
    int slot, port, st;
    pid_t pid;

    signal(SIGPIPE, SIG_IGN);

    /* a fixed high port: the BASIC-facing range check (1-65535) is
       right to refuse the ephemeral 0 */
    port = 48200;
    mmg_webs_port(port);
    (void)bound; (void)bl;

    f = fopen("websharness.dat", "w");
    fputs("abcdefghijklmnopqrstuvwxyz", f);
    fclose(f);

    pid = fork();
    if (pid == 0)
        client(port);

    /* exchange 1: request in, nulls to spaces, 204 out */
    slot = pump_until_trig(3000);
    check("request-arrives", slot >= 0);
    if (slot >= 0) {
        mmg_webs_read(slot + 1, req, 257);
        check("read-nulls-spaced", req[0] == 5 &&
              memcmp(&req[1], "AB CD", 5) == 0);
        mmg_webs_read(slot + 1, req, 257);
        check("read-consumed", req[0] == 0);
        mmg_webs_code(slot + 1, 204);
    }

    /* exchange 2: serve the file */
    slot = pump_until_trig(3000);
    check("second-connection", slot >= 0);
    if (slot >= 0) {
        mstr(fname, "websharness.dat");
        mstr(mime, "text/plain");
        mmg_webs_file(slot + 1, fname, mime);
    }

    /* exchange 3: raw SEND, then close */
    slot = pump_until_trig(3000);
    check("third-connection", slot >= 0);
    if (slot >= 0) {
        pay[0] = 4;
        memcpy(&pay[1], "PONG", 4);
        mmg_webs_send(slot + 1, pay);
        mmg_webs_close(slot + 1);
    }

    /* exchange 4: the page engine, driven exactly as the emitted
       switch drives it.  The second expression is 207 characters
       normalised: PicoMite takes up to 253 (d3e952d), and a 160-byte
       buffer cut it short of its table entry. */
    slot = pump_until_trig(3000);
    check("page-connection", slot >= 0);
    if (slot >= 0) {
        static char longex[220];
        const char *ptab[2];
        struct mm_webpg pg;
        int pi, hits = 0, lhits = 0;

        memcpy(longex, "LEN(\"", 5);
        memset(longex + 5, 'x', 200);
        memcpy(longex + 205, "\")", 3);
        ptab[0] = "T";
        ptab[1] = longex;
        f = fopen("websharness.htm", "w");
        fputs("T={ t } N={{X}} L={ len(\"", f);
        fputs(longex + 5, f);		/* the x's and the close */
        fputs(" }", f);
        fclose(f);
        mstr(fname, "websharness.htm");
        mm_webpg_start(&pg, slot + 1, fname, 64);
        while ((pi = mm_webpg_next(&pg, ptab, 2)) >= 0) {
            if (pi == 0) {
                mm_webpg_put_i(&pg, 42);
                hits++;
            } else if (pi == 1) {
                mm_webpg_put_i(&pg, 200);
                lhits++;
            }
        }
        check("page-substituted-once", hits == 1);
        check("page-long-expression", lhits == 1);
        mm_webpg_send(&pg);
        unlink("websharness.htm");
    }

    /* exchanges 5 and 6, the send's timeout (#51): 5 s WITHOUT
       PROGRESS, as PicoMite #157 made it.  It was 5 s from the start,
       so the slow reader's 7 s transfer was cut off, and a peer that
       had gone was waited out for the whole 5 s.  Both use one 512K
       payload, bytes (i * 7) & 255. */
    {
        static MMINTEGER slowpay[SLOWN / 8 + 1];
        char *d = (char *)&slowpay[1];
        struct timeval t;
        int sb = 4096;
        long k;
        double s;

        for (k = 0; k < SLOWN; k++)
            d[k] = (char)(k * 7);
        slowpay[0] = SLOWN;

        slot = pump_until_trig(3000);
        check("slow-connection", slot >= 0);
        if (slot >= 0) {
            /* a small send buffer too, so the window is the limit */
            setsockopt(mm_webs_fd[slot], SOL_SOCKET, SO_SNDBUF, &sb,
                       sizeof sb);
            gettimeofday(&t, NULL);
            expect_error = 1;
            errors = 0;
            mmg_webs_send(slot + 1, slowpay);
            expect_error = 0;
            s = since(&t);
            printf("   slow send: %.1f s\n", s);
            check("slow-send-not-cut-off", errors == 0);
            check("slow-send-outlasted-5s", s > 5.0);
            mmg_webs_close(slot + 1);
        }

        slot = pump_until_trig(3000);
        check("gone-connection", slot >= 0);
        if (slot >= 0) {
            usleep(200000);         /* the client's reset arrives */
            gettimeofday(&t, NULL);
            expect_error = 1;
            errors = 0;
            mmg_webs_send(slot + 1, slowpay);
            expect_error = 0;
            s = since(&t);
            printf("   send to a gone peer: error after %.2f s\n", s);
            check("gone-send-errors", errors == 1);
            check("gone-send-fails-at-once", s < 2.0);
            mmg_webs_close(slot + 1);
        }
    }

    /* exchange 7: the program reads only once the second piece has
       come too.  The server used to replace the first piece with it,
       as the WebMite did until ee2a448: the header was lost. */
    slot = pump_until_trig(3000);
    check("post-connection", slot >= 0);
    if (slot >= 0) {
        int t;
        const char *want = POSTHEAD POSTBODY;
        long wl = (long)strlen(want);

        for (t = 0; t < 600; t += 5) {      /* the body arrives */
            mmg_webs_poll();
            usleep(5000);
        }
        mmg_webs_read(slot + 1, req, 257);
        check("post-pieces-put-together", req[0] == wl &&
              memcmp(&req[1], want, (size_t)wl) == 0);
        mmg_webs_read(slot + 1, req, 257);
        check("post-read-consumed", req[0] == 0);
        mmg_webs_code(slot + 1, 204);
    }

    if (waitpid(pid, &st, 0) < 0 || !WIFEXITED(st) ||
        WEXITSTATUS(st) != 0) {
        fprintf(stderr, "FAIL client exited %d\n",
                WIFEXITED(st) ? WEXITSTATUS(st) : -1);
        fails++;
    } else
        printf("ok client-side-checks\n");

    unlink("websharness.dat");
    if (fails) {
        fprintf(stderr, "websharness: %d failure(s)\n", fails);
        return 1;
    }
    printf("websharness: all passed\n");
    return 0;
}
