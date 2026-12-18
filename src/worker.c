/* worker.c - runs jobs for the server on this machine.
 *
 *   ./worker <server-host> <server-port> [K]
 *
 * One process, one poll() loop, no threads. Each job is a child: fork, then
 * exec /bin/sh -c "<command>" in its own process group, stdout+stderr into a
 * pipe. The loop watches the server socket, every job's pipe, a self-pipe
 * that SIGCHLD and SIGTERM write to, and the nearest timeout.
 *
 * Why a job was killed is remembered in job->reason, because waitpid cannot
 * tell a timeout from a cancel from somebody else's kill.
 * Owner: Worker and limits.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <poll.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <netdb.h>
#include <stdarg.h>
#include "net.h"
#include "protocol.h"

#define MAX_JOBS 64

enum reason { R_NONE, R_TIMEOUT, R_CANCEL, R_SIGTERM };

struct job {
    int      active;
    int      num;
    pid_t    pid;              /* the shell; also its process group id */
    int      outfd;            /* read end of the pipe, -1 once it hit EOF */
    char    *buf;              /* captured output */
    size_t   len, cap;
    time_t   deadline;
    enum reason reason;
    int      exited;           /* waitpid has collected it */
    int      status;           /* from waitpid */
};

static struct job jobs[MAX_JOBS];
static int        njobs;
static int        sock = -1;   /* -1 while the server is unreachable */
static int        selfpipe[2];
static int        K = 1;
static const char *server_host;
static int        server_port;
static volatile sig_atomic_t got_term;

static void logline(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("worker: ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

/* ----------------------------------------------------------------- signals */

static void on_signal(int sig)
{
    int saved = errno;
    char c = (char)sig;
    if (sig == SIGTERM || sig == SIGINT) got_term = 1;
    if (write(selfpipe[1], &c, 1) < 0) { /* wake up poll(); async-signal-safe */ }
    errno = saved;
}

/* ----------------------------------------------------------------- the server */

static int connect_server(void)
{
    char portstr[16];
    struct addrinfo hints, *res;
    int fd;
    snprintf(portstr, sizeof portstr, "%d", server_port);
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(server_host, portstr, &hints, &res) != 0) return -1;
    fd = socket(res->ai_family, res->ai_socktype | SOCK_CLOEXEC, res->ai_protocol);
    if (fd >= 0 && connect(fd, res->ai_addr, res->ai_addrlen) < 0) {
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

static int say_hello(int fd)
{
    char line[64];
    snprintf(line, sizeof line, "HELLO %d", K);
    return write_line(fd, line);
}

/* Best effort: if the server is gone, the report is simply lost. */
static void report(struct job *j)
{
    char line[128];
    const char *result = "DONE";
    int code = 0;

    if (WIFEXITED(j->status)) {
        result = "DONE";
        code = WEXITSTATUS(j->status);
    } else if (WIFSIGNALED(j->status)) {
        code = WTERMSIG(j->status);
        switch (j->reason) {                 /* THIS is what turns a timeout kill into KILLED TIMEOUT */
        case R_TIMEOUT: result = "TIMEOUT"; break;
        case R_CANCEL:  result = "CANCELLED"; break;
        case R_SIGTERM: result = "SIGNAL"; code = SIGKILL; break;
        case R_NONE:    result = "SIGNAL"; break;        /* somebody else killed it: say which signal */
        }
    }
    logline("job %s%d finished: %s %d, %zu bytes of output", ID_PREFIX, j->num, result, code, j->len);
    if (sock < 0) return;
    snprintf(line, sizeof line, "REPORT %s%d %s %d %zu", ID_PREFIX, j->num, result, code, j->len);
    if (write_line(sock, line) < 0 || write_all(sock, j->buf, j->len) < 0) {
        logline("server unreachable, report for %s%d lost", ID_PREFIX, j->num);
        close(sock);
        sock = -1;
    }
}

/* ----------------------------------------------------------------- jobs */

static struct job *find_job(int num)
{
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].active && jobs[i].num == num) return &jobs[i];
    return NULL;
}

/* The one function that starts a job; nothing else calls fork. */
static void run_job(int num, int timeout, const char *cmd)
{
    struct job *j = NULL;
    int p[2];
    pid_t pid;

    for (int i = 0; i < MAX_JOBS; i++)
        if (!jobs[i].active) { j = &jobs[i]; break; }
    if (!j) { logline("no room for job %s%d", ID_PREFIX, num); return; }

    if (pipe2(p, O_CLOEXEC) < 0) { perror("pipe"); return; }
    pid = fork();
    if (pid < 0) { perror("fork"); close(p[0]); close(p[1]); return; }

    if (pid == 0) {                                  /* the child */
        struct sigaction sa;
        sigset_t none;
        setpgid(0, 0);                               /* its own process group: kill(-pid) takes all of it */
        dup2(p[1], STDOUT_FILENO);                   /* output -> pipe */
        dup2(p[1], STDERR_FILENO);
        close(p[0]);
        close(p[1]);                                 /* the dup'ed copies stay open */
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = SIG_DFL;
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGINT, &sa, NULL);
        sigaction(SIGCHLD, &sa, NULL);
        sigaction(SIGPIPE, &sa, NULL);
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);   /* exactly as in a terminal */
        _exit(127);
    }

    setpgid(pid, pid);                               /* parent side too, against the race */
    close(p[1]);                                     /* the closing rule: we only read */
    memset(j, 0, sizeof *j);
    j->active = 1;
    j->num = num;
    j->pid = pid;
    j->outfd = p[0];
    j->deadline = time(NULL) + timeout;
    njobs++;
    logline("job %s%d started, pid %d, timeout %ds: %s", ID_PREFIX, num, (int)pid, timeout, cmd);
}

static void kill_job(struct job *j, enum reason why)
{
    if (j->reason == R_NONE) j->reason = why;        /* remember the first reason */
    kill(-j->pid, SIGKILL);                          /* the whole process group */
}

static void read_output(struct job *j)
{
    char tmp[8192];
    ssize_t r = read(j->outfd, tmp, sizeof tmp);
    if (r > 0) {
        if (j->len + (size_t)r > j->cap) {
            size_t ncap = j->cap ? j->cap * 2 : 8192;
            while (ncap < j->len + (size_t)r) ncap *= 2;
            char *nb = realloc(j->buf, ncap);
            if (!nb) return;
            j->buf = nb;
            j->cap = ncap;
        }
        memcpy(j->buf + j->len, tmp, (size_t)r);
        j->len += (size_t)r;
    } else if (r == 0 || (r < 0 && errno != EINTR && errno != EAGAIN)) {
        close(j->outfd);                             /* EOF: every writer has gone */
        j->outfd = -1;
    }
}

/* The child is reaped; make sure nothing it started is left, drain the pipe, report. */
static void finish_job(struct job *j)
{
    kill(-j->pid, SIGKILL);                          /* stragglers it left behind (sleep 100 &) */
    while (j->outfd >= 0) read_output(j);            /* drains to EOF: all writers are dead now */
    report(j);
    free(j->buf);
    memset(j, 0, sizeof *j);
    njobs--;
}

/* Zero zombies: collect every child that has ended. */
static void reap(void)
{
    int status;
    pid_t pid;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        for (int i = 0; i < MAX_JOBS; i++)
            if (jobs[i].active && jobs[i].pid == pid) {
                jobs[i].exited = 1;
                jobs[i].status = status;
            }
    }
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].active && jobs[i].exited)
            finish_job(&jobs[i]);
}

static void check_timeouts(void)
{
    time_t now = time(NULL);
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].active && !jobs[i].exited && jobs[i].reason == R_NONE &&
            now >= jobs[i].deadline) {
            logline("job %s%d: timeout, killing", ID_PREFIX, jobs[i].num);
            kill_job(&jobs[i], R_TIMEOUT);
        }
}

/* SIGTERM: kill every job, reap, report (best effort), then exit. Never hangs. */
static void shutdown_now(void)
{
    logline("SIGTERM: killing %d running job(s) and exiting", njobs);
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].active && !jobs[i].exited)
            kill_job(&jobs[i], R_SIGTERM);
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].active && !jobs[i].exited) {
            int status;
            if (waitpid(jobs[i].pid, &status, 0) == jobs[i].pid) {   /* SIGKILL: returns at once */
                jobs[i].exited = 1;
                jobs[i].status = status;
            }
        }
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].active && jobs[i].exited)
            finish_job(&jobs[i]);
    if (sock >= 0) close(sock);
    exit(0);
}

/* A line from the server. */
static void handle_server_line(char *line)
{
    char idbuf[64];
    int timeout, consumed = 0;
    if (sscanf(line, "RUN %63s %d %n", idbuf, &timeout, &consumed) >= 2 && consumed > 0) {
        run_job(parse_id(idbuf), timeout, line + consumed);
    } else if (sscanf(line, "CANCEL %63s", idbuf) == 1) {
        struct job *j = find_job(parse_id(idbuf));
        if (j && !j->exited) {
            logline("job %s: cancel, killing", idbuf);
            kill_job(j, R_CANCEL);
        }
    } else {
        logline("bad line from server: %s", line);
    }
}

/* ----------------------------------------------------------------- main loop */

int main(int argc, char *argv[])
{
    struct sigaction sa;
    time_t next_retry = 0;

    if (argc < 3 || argc > 4) {
        fprintf(stderr, "usage: worker <server-host> <server-port> [K]\n");
        return 1;
    }
    server_host = argv[1];
    server_port = atoi(argv[2]);
    if (argc == 4) K = atoi(argv[3]);
    if (server_port <= 0 || K < 1 || K > MAX_JOBS) {
        fprintf(stderr, "worker: bad port or K\n");
        return 1;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);

    if (pipe2(selfpipe, O_CLOEXEC | O_NONBLOCK) < 0) { perror("pipe"); return 1; }
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sa.sa_flags = SA_RESTART;                        /* reads restart; poll() still wakes */
    sigaction(SIGCHLD, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    sock = connect_server();
    if (sock < 0 || say_hello(sock) < 0) {
        fprintf(stderr, "worker: cannot connect to %s:%d\n", server_host, server_port);
        return 3;
    }
    printf("worker: connected to %s:%d, K=%d\n", server_host, server_port, K);

    for (;;) {
        struct pollfd pfd[MAX_JOBS + 2];
        int owner[MAX_JOBS + 2];                     /* owner[i]: job index of pfd[i], or -1 */
        int n = 0, sockidx = -1, timeout_ms = -1, i;
        time_t now = time(NULL);

        pfd[n].fd = selfpipe[0]; pfd[n].events = POLLIN; owner[n] = -1; n++;
        if (sock >= 0) { sockidx = n; pfd[n].fd = sock; pfd[n].events = POLLIN; owner[n] = -1; n++; }
        for (i = 0; i < MAX_JOBS; i++) {
            if (!jobs[i].active) continue;
            if (jobs[i].outfd >= 0) { pfd[n].fd = jobs[i].outfd; pfd[n].events = POLLIN; owner[n] = i; n++; }
            if (!jobs[i].exited && jobs[i].reason == R_NONE) {
                long ms = (long)(jobs[i].deadline - now) * 1000;
                if (ms < 0) ms = 0;
                if (timeout_ms < 0 || ms < timeout_ms) timeout_ms = (int)ms;
            }
        }
        if (sock < 0 && (timeout_ms < 0 || timeout_ms > 1000))
            timeout_ms = 1000;                       /* retry the server every second */

        if (poll(pfd, (nfds_t)n, timeout_ms) < 0 && errno != EINTR) {
            perror("poll");
            break;
        }

        /* 1. signals: SIGTERM means shut down; SIGCHLD means reap */
        if (pfd[0].revents & POLLIN) {
            char c[64];
            while (read(selfpipe[0], c, sizeof c) > 0) ;
        }
        if (got_term) shutdown_now();
        reap();

        /* 2. output from jobs */
        for (i = 1; i < n; i++)
            if (owner[i] >= 0 && jobs[owner[i]].active && jobs[owner[i]].outfd == pfd[i].fd &&
                (pfd[i].revents & (POLLIN | POLLHUP | POLLERR)))
                read_output(&jobs[owner[i]]);

        /* 3. a line from the server, or the server going away */
        if (sockidx >= 0 && (pfd[sockidx].revents & (POLLIN | POLLHUP | POLLERR))) {
            char line[LINE_MAX_];
            if (read_line(sock, line, sizeof line) == 0) {
                logline("server went away; killing running jobs (the new server re-queues them)");
                close(sock);
                sock = -1;
                next_retry = time(NULL) + 1;
                for (int k = 0; k < MAX_JOBS; k++)
                    if (jobs[k].active && !jobs[k].exited)
                        kill_job(&jobs[k], R_SIGTERM);
            } else {
                handle_server_line(line);
            }
        }

        /* 4. timeouts, and reconnecting (welcome, not required) */
        check_timeouts();
        if (sock < 0 && time(NULL) >= next_retry) {
            int fd = connect_server();
            if (fd >= 0 && say_hello(fd) == 0) {
                sock = fd;
                logline("reconnected to %s:%d, K=%d", server_host, server_port, K);
            } else {
                if (fd >= 0) close(fd);
                next_retry = time(NULL) + 1;
            }
        }
    }
    return 0;
}
