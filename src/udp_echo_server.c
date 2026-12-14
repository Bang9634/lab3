#include <arpa/inet.h>
#include <ctype.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(int argc, char *argv[])
{
    unsigned short port = argc > 1 ? (unsigned short)atoi(argv[1]) : 9002;
    struct sockaddr_in addr;
    int fd;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if ((fd = socket(AF_INET, SOCK_DGRAM, 0)) < 0) {
        perror("socket");
        return EXIT_FAILURE;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        return EXIT_FAILURE;
    }
    printf("UDP echo server on port %u\n", port);

    for (;;) {
        char buf[1500];
        struct sockaddr_in from;
        socklen_t len = sizeof(from);
        ssize_t n = recvfrom(fd, buf, sizeof(buf), 0, (struct sockaddr *)&from, &len);

        if (n < 0) {
            perror("recvfrom");
            continue;
        }
        printf("%s:%u sent %zd bytes: %.*s\n", inet_ntoa(from.sin_addr), ntohs(from.sin_port),
               n, (int)n, buf);
        for (ssize_t i = 0; i < n; i++)
            buf[i] = (char)toupper((unsigned char)buf[i]);
        if (sendto(fd, buf, (size_t)n, 0, (struct sockaddr *)&from, len) < 0)
            perror("sendto");
    }
}
