/* client.c - one request, one answer, exit.
 *
 *   ./client <host> <port> submit "<command>" <timeout> [priority]
 *   ./client <host> <port> status <id>
 *   ./client <host> <port> cancel <id>
 *   ./client <host> <port> fetch  <id>
 *
 * Prints exactly what the command-line contract (Details 1 §5.3) asks for on
 * the first line of standard output, and exits with the contract's code.
 * Owner: Protocol and client.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <netdb.h>
#include <sys/socket.h>
#include "net.h"
#include "protocol.h"

static void usage(void)
{
    fprintf(stderr,
        "usage: client <host> <port> submit \"<command>\" <timeout> [priority]\n"
        "       client <host> <port> status|cancel|fetch <id>\n");
    exit(1);
}

/* Like client_connect() in net.h, but on failure it prints the line the
 * contract asks for and exits 3 instead of 1. */
static int connect_or_exit(const char *host, int port)
{
    char portstr[16];
    struct addrinfo hints, *res;
    int fd;

    snprintf(portstr, sizeof portstr, "%d", port);
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, portstr, &hints, &res) != 0)
        goto fail;
    fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0 || connect(fd, res->ai_addr, res->ai_addrlen) < 0) {
        freeaddrinfo(res);
        goto fail;
    }
    freeaddrinfo(res);
    return fd;
fail:
    fprintf(stderr, "client: cannot connect to %s:%d\n", host, port);
    exit(3);
}

int main(int argc, char *argv[])
{
    char request[LINE_MAX_], reply[LINE_MAX_];
    const char *host, *verb;
    int port, fd, is_fetch = 0;

    if (argc < 5) usage();
    host = argv[1];
    port = atoi(argv[2]);
    verb = argv[3];
    if (port <= 0) usage();

    if (strcmp(verb, "submit") == 0) {
        const char *cmd = argv[4];
        int timeout, prio = 0;
        if (argc != 6 && argc != 7) usage();
        timeout = atoi(argv[5]);
        if (argc == 7) prio = atoi(argv[6]);
        if (timeout < 1 || prio < 0 || prio > 9 || cmd[0] == '\0' ||
            strlen(cmd) > CMD_MAX || strchr(cmd, '\n') != NULL)
            usage();
        snprintf(request, sizeof request, "SUBMIT %d %d %s", timeout, prio, cmd);
    } else if (strcmp(verb, "status") == 0 || strcmp(verb, "cancel") == 0 ||
               strcmp(verb, "fetch") == 0) {
        if (argc != 5) usage();
        if (parse_id(argv[4]) < 0) {           /* not even the shape of our ids */
            printf("%s UNKNOWN\n", argv[4]);
            return 2;
        }
        is_fetch = strcmp(verb, "fetch") == 0;
        snprintf(request, sizeof request, "%s %s",
                 is_fetch ? "FETCH" : strcmp(verb, "status") == 0 ? "STATUS" : "CANCEL",
                 argv[4]);
    } else {
        usage();
    }

    fd = connect_or_exit(host, port);
    if (write_line(fd, request) < 0 || read_line(fd, reply, sizeof reply) == 0) {
        fprintf(stderr, "client: connection lost\n");
        return 1;
    }

    if (strncmp(reply, "OK ", 3) == 0) {
        printf("%s\n", reply + 3);
        close(fd);
        return 0;
    }
    if (strncmp(reply, "ERR ", 4) == 0) {
        int code = atoi(reply + 4);
        const char *text = strchr(reply + 4, ' ');
        text = text ? text + 1 : "";
        if (is_fetch)
            fprintf(stderr, "%s\n", text);      /* "T10-7 NOT FINISHED" on stderr */
        else
            printf("%s\n", text);
        close(fd);
        return code;
    }
    if (strncmp(reply, "DATA ", 5) == 0) {      /* the output, byte for byte */
        long len = atol(reply + 5), left = len;
        char buf[8192];
        while (left > 0) {
            size_t want = left < (long)sizeof buf ? (size_t)left : sizeof buf;
            if (read_n(fd, buf, want) < 0) break;
            fwrite(buf, 1, want, stdout);
            left -= (long)want;
        }
        close(fd);
        return 0;
    }
    fprintf(stderr, "client: bad reply: %s\n", reply);
    close(fd);
    return 1;
}
