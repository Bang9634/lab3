#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "net.h"

#define MAX_CLIENTS 64
#define MAX_EVENTS 32
#define NAME_MAX_LEN 16
#define LINE_MAX_LEN 1024

typedef struct {
    int fd;
    bool closing;
    char name[NAME_MAX_LEN + 1];
    char addr[32];
    char in[LINE_MAX_LEN];
    size_t in_len;
} client_t;

static client_t clients[MAX_CLIENTS];
static int epfd, guest_seq;

static void send_to(client_t *c, const char *fmt, ...)
{
    char msg[LINE_MAX_LEN + 128];
    va_list ap;
    int n;

    if (c->fd < 0 || c->closing)
        return;
    va_start(ap, fmt);
    n = vsnprintf(msg, sizeof(msg) - 1, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if ((size_t)n > sizeof(msg) - 2)
        n = (int)sizeof(msg) - 2;
    msg[n++] = '\n';
    if (write_all(c->fd, msg, (size_t)n) < 0)
        c->closing = true;
}

static void broadcast(const client_t *except, const char *fmt, ...)
{
    char msg[LINE_MAX_LEN + 128];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    printf("%s\n", msg);
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (clients[i].fd >= 0 && &clients[i] != except)
            send_to(&clients[i], "%s", msg);
}

static client_t *find_by_fd(int fd)
{
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (clients[i].fd == fd)
            return &clients[i];
    return NULL;
}

static bool valid_name(const char *name)
{
    size_t len = strlen(name);

    if (len == 0 || len > NAME_MAX_LEN)
        return false;
    for (size_t i = 0; i < len; i++)
        if (!isalnum((unsigned char)name[i]) && name[i] != '_' && name[i] != '-')
            return false;
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (clients[i].fd >= 0 && strcmp(clients[i].name, name) == 0)
            return false;
    return true;
}

static void drop_client(client_t *c)
{
    int fd = c->fd;

    epoll_ctl(epfd, EPOLL_CTL_DEL, fd, NULL);
    close(fd);
    c->fd = -1;
    broadcast(NULL, "* %s left the chat", c->name);
}

static void accept_client(int listen_fd)
{
    struct sockaddr_in addr;
    socklen_t len = sizeof(addr);
    struct timeval timeout = { 2, 0 };
    struct epoll_event ev;
    client_t *c = NULL;
    int fd = accept(listen_fd, (struct sockaddr *)&addr, &len);

    if (fd < 0)
        return;
    for (int i = 0; i < MAX_CLIENTS && c == NULL; i++)
        if (clients[i].fd < 0)
            c = &clients[i];
    if (c == NULL) {
        write_all(fd, "* server is full\n", 17);
        close(fd);
        return;
    }
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    ev.events = EPOLLIN;
    ev.data.fd = fd;
    if (epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev) < 0) {
        close(fd);
        return;
    }
    memset(c, 0, sizeof(*c));
    c->fd = fd;
    snprintf(c->name, sizeof(c->name), "guest%d", ++guest_seq);
    snprintf(c->addr, sizeof(c->addr), "%s:%u", inet_ntoa(addr.sin_addr), ntohs(addr.sin_port));
    printf("connected: %s from %s (fd %d)\n", c->name, c->addr, fd);
    send_to(c, "* welcome, %s. /nick NAME to rename, /who, /help, /quit", c->name);
    broadcast(c, "* %s joined the chat", c->name);
}

static void handle_line(client_t *c, char *line)
{
    if (line[0] == '\0')
        return;
    if (strncmp(line, "/nick ", 6) == 0) {
        char *name = line + 6;
        if (!valid_name(name)) {
            send_to(c, "* name must be 1-%d letters, digits, _ or - and not in use",
                NAME_MAX_LEN);
            return;
        }
        broadcast(NULL, "* %s is now known as %s", c->name, name);
        snprintf(c->name, sizeof(c->name), "%s", name);
    } else if (strcmp(line, "/who") == 0) {
        char list[LINE_MAX_LEN] = "";
        int count = 0;
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (clients[i].fd < 0)
                continue;
            if (strlen(list) + strlen(clients[i].name) + 2 >= sizeof(list))
                break;
            if (count++ > 0)
                strcat(list, ", ");
            strcat(list, clients[i].name);
        }
        send_to(c, "* %d online: %s", count, list);
    } else if (strcmp(line, "/help") == 0) {
        send_to(c, "* /nick NAME, /who, /quit; other lines are sent to everyone");
    } else if (strcmp(line, "/quit") == 0) {
        send_to(c, "* bye");
        c->closing = true;
    } else if (line[0] == '/') {
        send_to(c, "* unknown command: %s", line);
    } else {
        broadcast(c, "[%s] %s", c->name, line);
    }
}

static void handle_input(client_t *c)
{
    ssize_t n = read(c->fd, c->in + c->in_len, sizeof(c->in) - c->in_len);
    char *start, *nl;

    if (n <= 0) {
        if (n < 0 && errno == EINTR)
            return;
        c->closing = true;
        return;
    }
    c->in_len += (size_t)n;
    start = c->in;
    while (!c->closing && (nl = memchr(start, '\n', c->in_len - (size_t)(start - c->in))) != NULL) {
        *nl = '\0';
        if (nl > start && nl[-1] == '\r')
            nl[-1] = '\0';
        handle_line(c, start);
        start = nl + 1;
    }
    c->in_len -= (size_t)(start - c->in);
    memmove(c->in, start, c->in_len);
    if (c->in_len == sizeof(c->in)) {
        c->in[sizeof(c->in) - 1] = '\0';
        handle_line(c, c->in);
        c->in_len = 0;
    }
}

int main(int argc, char *argv[])
{
    unsigned short port = argc > 1 ? (unsigned short)atoi(argv[1]) : 9003;
    struct epoll_event ev, events[MAX_EVENTS];
    int listen_fd;

    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    for (int i = 0; i < MAX_CLIENTS; i++)
        clients[i].fd = -1;

    if ((listen_fd = tcp_listen(port, 16)) < 0) {
        perror("tcp_listen");
        return EXIT_FAILURE;
    }
    if ((epfd = epoll_create1(0)) < 0) {
        perror("epoll_create1");
        return EXIT_FAILURE;
    }
    ev.events = EPOLLIN;
    ev.data.fd = listen_fd;
    epoll_ctl(epfd, EPOLL_CTL_ADD, listen_fd, &ev);
    printf("chat server (epoll) listening on port %u\n", port);

    for (;;) {
        int n = epoll_wait(epfd, events, MAX_EVENTS, -1);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            perror("epoll_wait");
            break;
        }
        for (int i = 0; i < n; i++) {
            int fd = events[i].data.fd;
            client_t *c;
            if (fd == listen_fd)
                accept_client(listen_fd);
            else if ((c = find_by_fd(fd)) != NULL)
                handle_input(c);
        }
        for (bool again = true; again;) {
            again = false;
            for (int i = 0; i < MAX_CLIENTS; i++) {
                if (clients[i].fd >= 0 && clients[i].closing) {
                    drop_client(&clients[i]);
                    again = true;
                }
            }
        }
    }
    close(epfd);
    close(listen_fd);
    return EXIT_FAILURE;
}
