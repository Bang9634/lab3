#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

int main(int argc, char *argv[])
{
    const char *host = argc > 1 ? argv[1] : "127.0.0.1";
    const char *port = argc > 2 ? argv[2] : "9002";
    struct addrinfo hints, *server;
    struct timeval timeout = { 2, 0 };
    char line[1024], reply[1500];
    int fd, rc;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if ((rc = getaddrinfo(host, port, &hints, &server)) != 0) {
        fprintf(stderr, "getaddrinfo: %s\n", gai_strerror(rc));
        return EXIT_FAILURE;
    }
    if ((fd = socket(AF_INET, SOCK_DGRAM, 0)) < 0) {
        perror("socket");
        return EXIT_FAILURE;
    }
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    printf("sending to %s:%s (Ctrl-D to quit)\n", host, port);

    while (fgets(line, sizeof(line), stdin) != NULL) {
        size_t len = strcspn(line, "\n");
        ssize_t n;

        if (sendto(fd, line, len, 0, server->ai_addr, server->ai_addrlen) < 0) {
            perror("sendto");
            continue;
        }
        n = recvfrom(fd, reply, sizeof(reply) - 1, 0, NULL, NULL);
        if (n < 0) {
            printf("no reply within 2s (datagram lost or server down)\n");
            continue;
        }
        reply[n] = '\0';
        printf("reply: %s\n", reply);
    }
    freeaddrinfo(server);
    close(fd);
    return EXIT_SUCCESS;
}
