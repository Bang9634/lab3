#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include "net.h"

int main(int argc, char *argv[])
{
    const char *host = argc > 1 ? argv[1] : "127.0.0.1";
    const char *port = argc > 2 ? argv[2] : "9003";
    char line[1200];
    line_reader_t server, keyboard;
    bool stdin_open = true;
    int fd;

    if ((fd = tcp_connect(host, port)) < 0) {
        perror("connect");
        return EXIT_FAILURE;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    line_reader_init(&server, fd);
    line_reader_init(&keyboard, STDIN_FILENO);
    if (argc > 3) {
        snprintf(line, sizeof(line), "/nick %s\n", argv[3]);
        write_all(fd, line, strlen(line));
    }

    for (;;) {
        fd_set readfds;

        FD_ZERO(&readfds);
        FD_SET(fd, &readfds);
        if (stdin_open)
            FD_SET(STDIN_FILENO, &readfds);
        if (select(fd + 1, &readfds, NULL, NULL, NULL) < 0) {
            if (errno == EINTR)
                continue;
            perror("select");
            break;
        }
        if (FD_ISSET(fd, &readfds)) {
            do {
                ssize_t n = read_line(&server, line, sizeof(line));
                if (n == -1) {
                    printf("disconnected from server\n");
                    close(fd);
                    return EXIT_SUCCESS;
                }
                if (n >= 0)
                    printf("%s\n", line);
            } while (reader_has_line(&server));
        }
        if (stdin_open && FD_ISSET(STDIN_FILENO, &readfds)) {
            do {
                ssize_t n = read_line(&keyboard, line, sizeof(line) - 1);
                if (n == -1) {
                    stdin_open = false;
                    write_all(fd, "/quit\n", 6);
                    break;
                }
                if (n < 0)
                    continue;
                line[n] = '\n';
                if (write_all(fd, line, (size_t)n + 1) < 0) {
                    printf("send failed\n");
                    close(fd);
                    return EXIT_FAILURE;
                }
            } while (reader_has_line(&keyboard));
        }
    }
    close(fd);
    return EXIT_FAILURE;
}
