/* protocol.h - the wire format of Team 10's job runner, on one page.
 *
 * Every message is ONE line ending in '\n', read with read_line() from net.h.
 * The only exception is a block of raw bytes (job output) that follows a line
 * announcing its length: the receiver then reads exactly that many bytes.
 *
 * Job ids look like T10-7 (team 10, job number 7).
 *
 * ---------------------------------------------------------------- client -> server
 *   SUBMIT <timeout> <priority> <command...>   the command is the rest of the line
 *   STATUS <id>
 *   CANCEL <id>
 *   FETCH  <id>
 *
 * ---------------------------------------------------------------- server -> client
 *   OK <text>                 print <text> on stdout, exit 0      e.g. OK T10-7 DONE 0
 *   ERR <code> <text>         print <text>, exit <code>            e.g. ERR 2 T10-99 UNKNOWN
 *                             (for FETCH, "NOT FINISHED" goes to stderr)
 *   DATA <len>\n<len bytes>   the answer to FETCH: the output, byte for byte
 *
 * ---------------------------------------------------------------- worker -> server
 *   HELLO <K>                                  first message: how many jobs at once
 *   REPORT <id> <result> <code> <len>\n<len bytes of output>
 *        <result> is DONE (code = exit status), TIMEOUT, CANCELLED, SIGNAL (code = signal)
 *
 * ---------------------------------------------------------------- server -> worker
 *   RUN <id> <timeout> <command...>
 *   CANCEL <id>
 *
 * The server decides whether a connection is a client or a worker by its first
 * line: HELLO means worker, anything else means client.
 */
#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <errno.h>
#include <string.h>
#include <unistd.h>

#define TEAM        10
#define ID_PREFIX   "T10-"
#define LINE_MAX_   4096          /* same as JOURNAL_LINE */
#define CMD_MAX     3000          /* a command longer than this is refused   */

/* The five client-visible states. The number is what the journal stores. */
enum jstate { ST_QUEUED, ST_RUNNING, ST_DONE, ST_KILLED_TIMEOUT, ST_KILLED_SIGNAL, ST_CANCELLED };

static inline int state_is_final(enum jstate s)
{
    return s == ST_DONE || s == ST_KILLED_TIMEOUT || s == ST_KILLED_SIGNAL || s == ST_CANCELLED;
}

/* write() may write less than asked; loop until everything is out. */
static inline int write_all(int fd, const void *buf, size_t n)
{
    const char *p = buf;
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

/* Send one line: the text plus '\n', in a single write. */
static inline int write_line(int fd, const char *text)
{
    char buf[LINE_MAX_ + 1];
    size_t n = strlen(text);
    if (n > LINE_MAX_ - 1) return -1;
    memcpy(buf, text, n);
    buf[n] = '\n';
    return write_all(fd, buf, n + 1);
}

/* Read exactly n bytes (one read is not one write). 0 on success, -1 on EOF/error. */
static inline int read_n(int fd, void *buf, size_t n)
{
    char *p = buf;
    while (n > 0) {
        ssize_t r = read(fd, p, n);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

/* Parse "T10-7" into 7; -1 if it is not one of our ids. */
static inline int parse_id(const char *s)
{
    size_t plen = strlen(ID_PREFIX);
    int n = 0;
    if (strncmp(s, ID_PREFIX, plen) != 0) return -1;
    s += plen;
    if (*s == '\0') return -1;
    for (; *s; s++) {
        int digit;
        if (*s < '0' || *s > '9') return -1;
        digit = *s - '0';
        /* Check before multiplying: checking afterwards can itself overflow. */
        if (n > (100000000 - digit) / 10) return -1;
        n = n * 10 + digit;
    }
    return n;
}

#endif
