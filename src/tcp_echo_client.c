#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "net.h"

int main(int argc, char *argv[])
{
    const char *host = argc > 1 ? argv[1] : "127.0.0.1";
    const char *port = argc > 2 ? argv[2] : "9001";
    char line[1024], echo[1024];
    line_reader_t reader;
    int fd;

    if ((fd = tcp_connect(host, port)) < 0) {
        perror("connect");
        return EXIT_FAILURE;
    }
    printf("connected to %s:%s (Ctrl-D to quit)\n", host, port);
    line_reader_init(&reader, fd);

    while (fgets(line, sizeof(line), stdin) != NULL) {
        size_t len = strlen(line);
        if (len == 0 || line[len - 1] != '\n') {
            if (len + 1 >= sizeof(line))
                len--;
            line[len++] = '\n';
        }
        if (write_all(fd, line, len) < 0 || read_line(&reader, echo, sizeof(echo)) < 0) {
            fprintf(stderr, "server closed the connection\n");
            break;
        }
        printf("echo: %s\n", echo);
    }
    close(fd);
    return EXIT_SUCCESS;
}
