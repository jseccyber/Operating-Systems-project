/* server.c - the job server: accepts clients and workers, keeps the job table,
 * picks the next job (the policy), and journals every change to jobs.log.
 *
 *   ./server <port> [prio|fifo|sjf]
 *
 * One thread per connection; the job table is protected by one mutex.
 * Owners: Scheduler and policy (queue, policy_next, dispatch),
 *         Durability and recovery (job table, states, set_state, journal, replay, cancel).
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <pthread.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include "net.h"
#include "journal.h"
#include "protocol.h"

#define MAX_WORKERS   64
#define AGING_SECONDS 10         /* a waiting job gains one priority level per 10 s */

/* ----------------------------------------------------------------- the job table */

struct job {
    int          num;            /* 7 for T10-7 */
    int          timeout;        /* seconds, chosen by the client */
    int          prio;           /* 0 (lowest, default) .. 9 (highest) */
    char        *cmd;
    enum jstate  state;
    int          code;           /* exit code for DONE, signal number for KILLED SIGNAL */
    time_t       submitted;
    int          worker;         /* index into workers[] while RUNNING, else -1 */
    int          has_output;     /* out/<id> has been written */
};

struct worker {
    int fd;
    int k;                       /* jobs it runs at once */
    int running;                 /* jobs we sent it that have not reported back */
    int alive;
    int num;                     /* 1, 2, ... for log lines */
};

static struct job    *jobs;      /* all jobs, in id order: jobs[i].num == i + 1 */
static int            njobs, capjobs;
static struct worker  workers[MAX_WORKERS];
static int            nworkers_ever;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static int   jfd = -1;           /* the journal, open for appending; -1 while replaying */
static int   listen_fd = -1;
static enum { POL_PRIO, POL_FIFO, POL_SJF } policy = POL_PRIO;
static volatile sig_atomic_t stopping;

static void logline(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("server: ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

static struct job *find_job(int num)
{
    if (num < 1 || num > njobs) return NULL;
    return &jobs[num - 1];
}

/* The one place that turns a state into the words the client sees. */
static void state_text(const struct job *j, char *buf, size_t size)
{
    switch (j->state) {
    case ST_QUEUED:         snprintf(buf, size, "QUEUED"); break;
    case ST_RUNNING:        snprintf(buf, size, "RUNNING"); break;
    case ST_DONE:           snprintf(buf, size, "DONE %d", j->code); break;
    case ST_KILLED_TIMEOUT: snprintf(buf, size, "KILLED TIMEOUT"); break;
    case ST_KILLED_SIGNAL:  snprintf(buf, size, "KILLED SIGNAL %d", j->code); break;
    case ST_CANCELLED:      snprintf(buf, size, "CANCELLED"); break;
    }
}

static int parse_state_text(const char *s, enum jstate *st, int *code)
{
    *code = 0;
    if (strcmp(s, "QUEUED") == 0)          { *st = ST_QUEUED; return 0; }
    if (strcmp(s, "RUNNING") == 0)         { *st = ST_RUNNING; return 0; }
    if (strcmp(s, "CANCELLED") == 0)       { *st = ST_CANCELLED; return 0; }
    if (strcmp(s, "KILLED TIMEOUT") == 0)  { *st = ST_KILLED_TIMEOUT; return 0; }
    if (sscanf(s, "DONE %d", code) == 1)   { *st = ST_DONE; return 0; }
    if (sscanf(s, "KILLED SIGNAL %d", code) == 1) { *st = ST_KILLED_SIGNAL; return 0; }
    return -1;
}

/* ----------------------------------------------------------------- the journal
 *
 * Two kinds of line:
 *   SUBMIT T10-7 <timeout> <priority> <command...>
 *   STATE  T10-7 <state text>            e.g. STATE T10-7 DONE 0
 *
 * apply() changes the table and NEVER writes the journal. At start it is
 * called on every line of jobs.log (replay). While serving, every change goes
 * through journal_and_apply(): the line is on disk before the table changes
 * and before any client gets an answer.
 */
static int apply(const char *line)
{
    char idbuf[64];
    int num;

    if (strncmp(line, "SUBMIT ", 7) == 0) {
        int timeout, prio, consumed = 0;
        if (sscanf(line + 7, "%63s %d %d %n", idbuf, &timeout, &prio, &consumed) < 3)
            return -1;
        num = parse_id(idbuf);
        if (num < 1 || num != njobs + 1) return -1;        /* ids are issued in order */
        if (njobs == capjobs) {
            int ncap = capjobs ? capjobs * 2 : 64;
            struct job *nj = realloc(jobs, (size_t)ncap * sizeof *nj);
            if (!nj) return -1;
            jobs = nj;
            capjobs = ncap;
        }
        struct job *j = &jobs[njobs++];
        memset(j, 0, sizeof *j);
        j->num = num;
        j->timeout = timeout;
        j->prio = prio;
        j->cmd = strdup(line + 7 + consumed);
        j->state = ST_QUEUED;
        j->submitted = time(NULL);
        j->worker = -1;
        return 0;
    }
    if (strncmp(line, "STATE ", 6) == 0) {
        enum jstate st;
        int code;
        const char *rest;
        if (sscanf(line + 6, "%63s", idbuf) != 1) return -1;
        rest = line + 6 + strlen(idbuf);
        while (*rest == ' ') rest++;
        num = parse_id(idbuf);
        struct job *j = find_job(num);
        if (!j || parse_state_text(rest, &st, &code) < 0) return -1;
        j->state = st;
        j->code = code;
        if (st != ST_RUNNING) j->worker = -1;
        if (st == ST_QUEUED) j->submitted = time(NULL);      /* re-queued: age from now */
        return 0;
    }
    return -1;                                                /* unknown line: skipped */
}

/* Write first, then change. Returns -1 if the line could not be made safe. */
static int journal_and_apply(const char *line)
{
    if (jfd >= 0 && journal_append(jfd, line) != 0)
        return -1;
    return apply(line);
}

static int set_state(struct job *j, enum jstate st, int code)
{
    char line[LINE_MAX_], text[64];
    struct job tmp = *j;
    tmp.state = st;
    tmp.code = code;
    state_text(&tmp, text, sizeof text);
    snprintf(line, sizeof line, "STATE %s%d %s", ID_PREFIX, j->num, text);
    if (journal_and_apply(line) < 0)
        return -1;
    logline("job %s%d %s", ID_PREFIX, j->num, text);
    return 0;
}

/* Returns the new job's number, or -1. */
static int submit_job(int timeout, int prio, const char *cmd)
{
    char line[LINE_MAX_];
    int num = njobs + 1;
    snprintf(line, sizeof line, "SUBMIT %s%d %d %d %s", ID_PREFIX, num, timeout, prio, cmd);
    if (journal_and_apply(line) < 0)
        return -1;
    logline("job %s%d accepted: %s", ID_PREFIX, num, cmd);
    return num;
}

/* out/<id>: the job's output, written before the job is journalled as finished. */
static void save_output(struct job *j, const char *data, size_t len)
{
    char path[64];
    int fd;
    snprintf(path, sizeof path, "out/%s%d", ID_PREFIX, j->num);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    write_all(fd, data, len);
    fsync(fd);
    close(fd);
    j->has_output = 1;
}

/* ----------------------------------------------------------------- the policy */

/* Priority with aging: a job's effective priority is its own priority plus one
 * level per AGING_SECONDS it has waited, capped at 9. Highest first, oldest
 * among equals. A job that says nothing (priority 0) never jumps the queue,
 * but after waiting long enough it overtakes newer high-priority jobs, so
 * nobody starves. */
static int effective_prio(const struct job *j, time_t now)
{
    long waited = (long)(now - j->submitted);
    int p = j->prio + (int)(waited / AGING_SECONDS);
    return p > 9 ? 9 : p;
}

static struct job *policy_next(void)
{
    struct job *best = NULL;
    time_t now = time(NULL);
    int i;
    for (i = 0; i < njobs; i++) {
        struct job *j = &jobs[i];
        if (j->state != ST_QUEUED) continue;
        if (!best) { best = j; continue; }
        switch (policy) {
        case POL_FIFO:                                   /* oldest first: first found */
            break;
        case POL_SJF:                                    /* smallest timeout first */
            if (j->timeout < best->timeout) best = j;
            break;
        case POL_PRIO:
            if (effective_prio(j, now) > effective_prio(best, now)) best = j;
            break;
        }
        if (policy == POL_FIFO) break;
    }
    return best;
}

/* Give every free slot a job. Called, with the lock held, whenever something
 * changed: a submit, a worker's report, a new worker, a cancel. */
static void dispatch(void)
{
    int w;
    for (w = 0; w < MAX_WORKERS; w++) {
        struct worker *wk = &workers[w];
        while (wk->alive && wk->running < wk->k) {
            struct job *j = policy_next();
            char line[LINE_MAX_];
            if (!j) return;
            snprintf(line, sizeof line, "RUN %s%d %d %s", ID_PREFIX, j->num, j->timeout, j->cmd);
            if (set_state(j, ST_RUNNING, 0) < 0) return;
            j->worker = w;
            wk->running++;
            if (write_line(wk->fd, line) < 0) {              /* worker gone: its thread cleans up */
                wk->alive = 0;
                break;
            }
            logline("job %s%d sent to worker %d (prio %d, waited %lds)", ID_PREFIX, j->num,
                    wk->num, j->prio, (long)(time(NULL) - j->submitted));
        }
    }
}

/* ----------------------------------------------------------------- clients */

static void handle_submit(int fd, char *args)
{
    int timeout, prio, consumed = 0, num;
    char reply[64];
    if (sscanf(args, "%d %d %n", &timeout, &prio, &consumed) < 2 || consumed == 0 ||
        timeout < 1 || prio < 0 || prio > 9 || args[consumed] == '\0' ||
        strlen(args + consumed) > CMD_MAX) {
        write_line(fd, "ERR 1 BAD REQUEST");
        return;
    }
    pthread_mutex_lock(&lock);
    num = submit_job(timeout, prio, args + consumed);       /* journalled before the answer */
    if (num > 0) dispatch();
    pthread_mutex_unlock(&lock);
    if (num < 0) {
        write_line(fd, "ERR 1 JOURNAL FAILED");
        return;
    }
    snprintf(reply, sizeof reply, "OK %s%d", ID_PREFIX, num);
    write_line(fd, reply);
}

static void handle_status(int fd, const char *idstr)
{
    char reply[128], text[64];
    int num = parse_id(idstr);
    struct job *j;
    pthread_mutex_lock(&lock);
    j = find_job(num);
    if (!j) {
        pthread_mutex_unlock(&lock);
        snprintf(reply, sizeof reply, "ERR 2 %.40s UNKNOWN", idstr);
        write_line(fd, reply);
        return;
    }
    /* Copy everything needed while locked: submit may realloc the job table. */
    num = j->num;
    state_text(j, text, sizeof text);
    pthread_mutex_unlock(&lock);
    snprintf(reply, sizeof reply, "OK %s%d %s", ID_PREFIX, num, text);
    write_line(fd, reply);
}

/* Cancel: a QUEUED job just becomes CANCELLED. A RUNNING job becomes CANCELLED
 * in the table (journalled first), and its worker is told to kill it; the
 * worker's later REPORT only frees the slot and saves whatever output there was. */
static void handle_cancel(int fd, const char *idstr)
{
    char reply[128], line[64];
    struct job *j;
    int num;
    pthread_mutex_lock(&lock);
    num = parse_id(idstr);
    j = find_job(num);
    if (!j) {
        pthread_mutex_unlock(&lock);
        snprintf(reply, sizeof reply, "ERR 2 %.40s UNKNOWN", idstr);
        write_line(fd, reply);
        return;
    }
    if (state_is_final(j->state)) {
        pthread_mutex_unlock(&lock);
        snprintf(reply, sizeof reply, "ERR 1 %s%d ALREADY FINISHED", ID_PREFIX, num);
        write_line(fd, reply);
        return;
    }
    if (j->state == ST_RUNNING && j->worker >= 0 && workers[j->worker].alive) {
        snprintf(line, sizeof line, "CANCEL %s%d", ID_PREFIX, num);
        write_line(workers[j->worker].fd, line);              /* the worker kills the process group */
    }
    if (set_state(j, ST_CANCELLED, 0) < 0) {
        pthread_mutex_unlock(&lock);
        write_line(fd, "ERR 1 JOURNAL FAILED");
        return;
    }
    dispatch();
    pthread_mutex_unlock(&lock);
    snprintf(reply, sizeof reply, "OK %s%d CANCELLED", ID_PREFIX, num);
    write_line(fd, reply);
}

static void handle_fetch(int fd, const char *idstr)
{
    char reply[128], path[64];
    struct job *j;
    int num, ofd;
    struct stat st;
    pthread_mutex_lock(&lock);
    num = parse_id(idstr);
    j = find_job(num);
    if (!j) {
        pthread_mutex_unlock(&lock);
        snprintf(reply, sizeof reply, "ERR 2 %.40s UNKNOWN", idstr);
        write_line(fd, reply);
        return;
    }
    if (!state_is_final(j->state)) {
        pthread_mutex_unlock(&lock);
        snprintf(reply, sizeof reply, "ERR 1 %s%d NOT FINISHED", ID_PREFIX, num);
        write_line(fd, reply);
        return;
    }
    pthread_mutex_unlock(&lock);

    snprintf(path, sizeof path, "out/%s%d", ID_PREFIX, num);
    ofd = open(path, O_RDONLY);
    if (ofd < 0 || fstat(ofd, &st) < 0) {                     /* cancelled before any output */
        if (ofd >= 0) close(ofd);
        write_line(fd, "DATA 0");
        return;
    }
    snprintf(reply, sizeof reply, "DATA %ld", (long)st.st_size);
    if (write_line(fd, reply) == 0) {
        char buf[8192];
        ssize_t r;
        while ((r = read(ofd, buf, sizeof buf)) > 0)
            if (write_all(fd, buf, (size_t)r) < 0) break;
    }
    close(ofd);
}

/* ----------------------------------------------------------------- workers */

static void serve_worker(int fd, char *hello)
{
    int k = atoi(hello + 6), w;
    struct worker *wk = NULL;
    char line[LINE_MAX_];

    if (k < 1) k = 1;
    pthread_mutex_lock(&lock);
    for (w = 0; w < MAX_WORKERS; w++)
        if (!workers[w].alive && workers[w].running == 0) { wk = &workers[w]; break; }
    if (!wk) {
        pthread_mutex_unlock(&lock);
        logline("too many workers, refusing one");
        return;
    }
    memset(wk, 0, sizeof *wk);
    wk->fd = fd;
    wk->k = k;
    wk->alive = 1;
    wk->num = ++nworkers_ever;
    logline("worker %d connected, K=%d", wk->num, k);
    dispatch();
    pthread_mutex_unlock(&lock);

    /* REPORT <id> <result> <code> <len>\n<len bytes> */
    while (read_line(fd, line, sizeof line) > 0) {
        char idbuf[64], result[32];
        int code = 0, num;
        long len = 0;
        char *data = NULL;
        if (sscanf(line, "REPORT %63s %31s %d %ld", idbuf, result, &code, &len) != 4) {
            logline("worker %d: bad line: %s", wk->num, line);
            break;
        }
        if (len < 0) break;
        data = malloc((size_t)len + 1);
        if (!data || read_n(fd, data, (size_t)len) < 0) {
            free(data);
            break;
        }
        num = parse_id(idbuf);

        pthread_mutex_lock(&lock);
        struct job *j = find_job(num);
        if (wk->running > 0) wk->running--;                   /* the slot is free again */
        if (j) {
            if (j->state == ST_RUNNING && j->worker == w) {
                save_output(j, data, (size_t)len);            /* output first ... */
                if (strcmp(result, "DONE") == 0)              /* ... then the final state */
                    set_state(j, ST_DONE, code);
                else if (strcmp(result, "TIMEOUT") == 0)
                    set_state(j, ST_KILLED_TIMEOUT, 0);
                else if (strcmp(result, "CANCELLED") == 0)
                    set_state(j, ST_CANCELLED, 0);
                else
                    set_state(j, ST_KILLED_SIGNAL, code);
            } else if (state_is_final(j->state) && !j->has_output) {
                save_output(j, data, (size_t)len);            /* cancelled meanwhile: keep what it printed */
            }
        }
        dispatch();
        pthread_mutex_unlock(&lock);
        free(data);
    }

    /* The worker said goodbye (or vanished): its running jobs go back to the queue. */
    pthread_mutex_lock(&lock);
    wk->alive = 0;
    wk->running = 0;
    for (int i = 0; i < njobs; i++)
        if (jobs[i].state == ST_RUNNING && jobs[i].worker == w)
            set_state(&jobs[i], ST_QUEUED, 0);
    logline("worker %d disconnected", wk->num);
    dispatch();
    pthread_mutex_unlock(&lock);
}

/* ----------------------------------------------------------------- connections */

static void *connection_thread(void *arg)
{
    int fd = (int)(long)arg;
    char line[LINE_MAX_];

    /* A client that connects and says nothing just keeps this thread waiting;
     * every other connection has its own thread, so nobody else is blocked. */
    if (read_line(fd, line, sizeof line) == 0) {
        close(fd);
        return NULL;
    }
    if (strncmp(line, "HELLO ", 6) == 0) {
        serve_worker(fd, line);
    } else if (strncmp(line, "SUBMIT ", 7) == 0) {
        handle_submit(fd, line + 7);
    } else if (strncmp(line, "STATUS ", 7) == 0) {
        handle_status(fd, line + 7);
    } else if (strncmp(line, "CANCEL ", 7) == 0) {
        handle_cancel(fd, line + 7);
    } else if (strncmp(line, "FETCH ", 6) == 0) {
        handle_fetch(fd, line + 6);
    } else {
        write_line(fd, "ERR 1 BAD REQUEST");
    }
    close(fd);                                                /* every connection we finish with */
    return NULL;
}

/* Start a detached thread with SIGTERM blocked, so the signal always reaches main(). */
static void spawn(int fd)
{
    pthread_t t;
    pthread_attr_t attr;
    sigset_t set, old;
    sigemptyset(&set);
    sigaddset(&set, SIGTERM);
    sigaddset(&set, SIGINT);
    pthread_sigmask(SIG_BLOCK, &set, &old);
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &attr, connection_thread, (void *)(long)fd) != 0)
        close(fd);
    pthread_attr_destroy(&attr);
    pthread_sigmask(SIG_SETMASK, &old, NULL);
}

static void on_sigterm(int sig)
{
    (void)sig;
    stopping = 1;                                             /* accept() returns EINTR */
}

/* ----------------------------------------------------------------- start-up */

static void replay_journal(void)
{
    char line[JOURNAL_LINE];
    int r = journal_read_open("jobs.log"), n = 0;
    while (journal_next(r, line, sizeof line) == 1)
        if (apply(line) == 0) n++;                            /* apply only: never writes */
    journal_read_close(r);
    if (r >= 0) logline("journal replayed: %d lines, %d jobs", n, njobs);
}

int main(int argc, char *argv[])
{
    struct sigaction sa;
    int port, i;

    if (argc < 2 || argc > 3 || (port = atoi(argv[1])) <= 0) {
        fprintf(stderr, "usage: server <port> [prio|fifo|sjf]\n");
        return 1;
    }
    if (argc == 3) {
        if (strcmp(argv[2], "fifo") == 0) policy = POL_FIFO;
        else if (strcmp(argv[2], "sjf") == 0) policy = POL_SJF;
        else if (strcmp(argv[2], "prio") == 0) policy = POL_PRIO;
        else { fprintf(stderr, "unknown policy %s\n", argv[2]); return 1; }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);                         /* one line per event, even into a pipe */
    signal(SIGPIPE, SIG_IGN);                                 /* a vanished peer is an error, not a death */
    mkdir("out", 0755);

    /* Part 2: the table is rebuilt from jobs.log before anyone is served. */
    replay_journal();
    jfd = journal_open("jobs.log");
    if (jfd < 0) { perror("jobs.log"); return 1; }
    for (i = 0; i < njobs; i++)                               /* RUNNING when we died: run again */
        if (jobs[i].state == ST_RUNNING)
            set_state(&jobs[i], ST_QUEUED, 0);

    listen_fd = server_listen(port);
    printf("server: listening on port %d\n", port);
    logline("policy: %s", policy == POL_PRIO ? "priority with aging" : policy == POL_SJF ? "shortest job first" : "fifo");

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sigterm;                               /* no SA_RESTART: accept() must return */
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    while (!stopping) {
        int fd = accept(listen_fd, NULL, NULL);
        if (fd < 0) {
            if (errno == EINTR) continue;
            perror("accept");
            break;
        }
        logline("client connected");
        spawn(fd);
    }

    logline("SIGTERM: closing port %d and exiting", port);
    close(listen_fd);                                         /* a new server can bind at once */
    return 0;
}
