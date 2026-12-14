#ifndef LAB3_NET_H
#define LAB3_NET_H

#include <stddef.h>
#include <sys/types.h>

typedef struct {
    int fd;
    char buf[8192];
    size_t start, end;
    int discarding;
} line_reader_t;

int tcp_listen(unsigned short port, int backlog);

int tcp_connect(const char *host, const char *port);

int write_all(int fd, const void *data, size_t len);

int read_exact(int fd, void *data, size_t len);

void line_reader_init(line_reader_t *r, int fd);

ssize_t read_line(line_reader_t *r, char *out, size_t size);

int reader_has_line(const line_reader_t *r);

int reader_read_exact(line_reader_t *r, void *data, size_t len);

#endif
