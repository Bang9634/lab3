#include "net.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int tcp_listen(unsigned short port, int backlog)
{
    struct sockaddr_in addr;
    int fd, on = 1;

    if ((fd = socket(AF_INET, SOCK_STREAM, 0)) < 0)
        return -1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(fd, backlog) < 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    return fd;
}

int tcp_connect(const char *host, const char *port)
{
    struct addrinfo hints, *res, *ai;
    int fd = -1, rc;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if ((rc = getaddrinfo(host, port, &hints, &res)) != 0) {
        errno = (rc == EAI_SYSTEM) ? errno : EHOSTUNREACH;
        return -1;
    }
    for (ai = res; ai != NULL; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0)
            continue;
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0)
            break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

int write_all(int fd, const void *data, size_t len)
{
    const char *p = data;

    while (len > 0) {
        ssize_t n = send(fd, p, len, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            if (errno == ENOTSOCK)
                n = write(fd, p, len);
            if (n < 0)
                return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

int read_exact(int fd, void *data, size_t len)
{
    char *p = data;

    while (len > 0) {
        ssize_t n = read(fd, p, len);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

void line_reader_init(line_reader_t *r, int fd)
{
    r->fd = fd;
    r->start = r->end = 0;
    r->discarding = 0;
}

ssize_t read_line(line_reader_t *r, char *out, size_t size)
{
    for (;;) {
        char *nl = memchr(r->buf + r->start, '\n', r->end - r->start);
        if (nl != NULL) {
            size_t len = (size_t)(nl - (r->buf + r->start));
            size_t next = r->start + len + 1;
            if (r->discarding) {
                r->discarding = 0;
                r->start = next;
                return -2;
            }
            if (len > 0 && r->buf[r->start + len - 1] == '\r')
                len--;
            if (len + 1 > size) {
                r->start = next;
                return -2;
            }
            memcpy(out, r->buf + r->start, len);
            out[len] = '\0';
            r->start = next;
            return (ssize_t)len;
        }
        if (r->start > 0) {
            memmove(r->buf, r->buf + r->start, r->end - r->start);
            r->end -= r->start;
            r->start = 0;
        }
        if (r->end == sizeof(r->buf)) {
            r->end = 0;
            r->discarding = 1;
        }
        ssize_t n = read(r->fd, r->buf + r->end, sizeof(r->buf) - r->end);
        if (n < 0 && errno == EINTR)
            continue;
        if (n == 0)
            errno = 0;
        if (n <= 0)
            return -1;
        r->end += (size_t)n;
    }
}

int reader_has_line(const line_reader_t *r)
{
    return memchr(r->buf + r->start, '\n', r->end - r->start) != NULL;
}

int reader_read_exact(line_reader_t *r, void *data, size_t len)
{
    size_t buffered = r->end - r->start;
    size_t take = buffered < len ? buffered : len;

    memcpy(data, r->buf + r->start, take);
    r->start += take;
    if (take == len)
        return 0;
    return read_exact(r->fd, (char *)data + take, len - take);
}
