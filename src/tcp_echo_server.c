#include <arpa/inet.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "net.h"

static void reap_children(int sig)
{
    int saved = errno;
    (void)sig;
    while (waitpid(-1, NULL, WNOHANG) > 0)
        ;
    errno = saved;
}

static void serve(int fd, const char *who)
{
    char buf[1024];
    ssize_t n;

    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        printf("[%d] %s: %zd bytes: %.*s", (int)getpid(), who, n, (int)n, buf);
        if (buf[n - 1] != '\n')
            putchar('\n');
        if (write_all(fd, buf, (size_t)n) < 0)
            break;
    }
    printf("[%d] %s: disconnected\n", (int)getpid(), who);
}

int main(int argc, char *argv[])
{
    unsigned short port = argc > 1 ? (unsigned short)atoi(argv[1]) : 9001;
    struct sigaction sa;
    int listen_fd;

    setvbuf(stdout, NULL, _IOLBF, 0);
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = reap_children;
    sa.sa_flags = SA_RESTART;
    sigaction(SIGCHLD, &sa, NULL);

    if ((listen_fd = tcp_listen(port, 10)) < 0) {
        perror("tcp_listen");
        return EXIT_FAILURE;
    }
    printf("TCP echo server listening on port %u\n", port);

    for (;;) {
        struct sockaddr_in client;
        socklen_t len = sizeof(client);
        char who[64];
        int fd = accept(listen_fd, (struct sockaddr *)&client, &len);

        if (fd < 0) {
            if (errno == EINTR)
                continue;
            perror("accept");
            break;
        }
        snprintf(who, sizeof(who), "%s:%u", inet_ntoa(client.sin_addr), ntohs(client.sin_port));
        printf("connected: %s\n", who);

        pid_t pid = fork();
        if (pid == 0) {
            close(listen_fd);
            serve(fd, who);
            close(fd);
            _exit(EXIT_SUCCESS);
        }
        if (pid < 0)
            perror("fork");
        close(fd);
    }
    close(listen_fd);
    return EXIT_FAILURE;
}
