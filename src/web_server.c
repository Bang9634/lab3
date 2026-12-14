#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "net.h"

#define SERVER_NAME "lab3-web/1.0"
#define MAX_HEADER (16 * 1024)
#define MAX_BODY (1024 * 1024)
#define MAX_CGI_OUTPUT (8 * 1024 * 1024)
#define CGI_TIMEOUT_MS 10000

static char docroot[PATH_MAX];
static unsigned short server_port = 8080;
static pthread_mutex_t log_mutex = PTHREAD_MUTEX_INITIALIZER;

typedef struct {
    int fd;
    char addr[INET_ADDRSTRLEN];
} conn_t;

typedef struct {
    char method[16];
    char target[2048];
    char path[2048];
    char query[2048];
    char version[16];
    char content_type[256];
    char host[256];
    char user_agent[256];
    long content_length;
    char *body;
    size_t body_len;
} request_t;

static void log_request(const conn_t *c, const request_t *r, int status, size_t bytes)
{
    pthread_mutex_lock(&log_mutex);
    printf("%s \"%s %s\" %d %zu\n", c->addr, r->method[0] ? r->method : "-",
           r->target[0] ? r->target : "-", status, bytes);
    pthread_mutex_unlock(&log_mutex);
}

static const char *reason_phrase(int status)
{
    switch (status) {
    case 200: return "OK";
    case 302: return "Found";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 411: return "Length Required";
    case 413: return "Content Too Large";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 502: return "Bad Gateway";
    case 504: return "Gateway Timeout";
    default:  return "Unknown";
    }
}

static int send_head(int fd, int status, const char *reason, const char *type, size_t len,
             const char *extra)
{
    char head[1024];
    int n = snprintf(head, sizeof(head),
             "HTTP/1.1 %d %s\r\n"
             "Server: " SERVER_NAME "\r\n"
             "Content-Type: %s\r\n"
             "Content-Length: %zu\r\n"
             "Connection: close\r\n"
             "%s\r\n",
             status, reason ? reason : reason_phrase(status), type, len, extra ? extra : "");
    if (n < 0 || (size_t)n >= sizeof(head))
        return -1;
    return write_all(fd, head, (size_t)n);
}

static size_t send_error(int fd, int status, const char *detail, bool head_only, const char *extra)
{
    char body[512];
    int n = snprintf(body, sizeof(body),
             "<!DOCTYPE html>\n<html><head><meta charset=\"utf-8\"><title>%d %s</title></head>\n"
             "<body><h1>%d %s</h1><p>%s</p><hr><small>" SERVER_NAME "</small></body></html>\n",
             status, reason_phrase(status), status, reason_phrase(status), detail);
    send_head(fd, status, NULL, "text/html; charset=utf-8", (size_t)n, extra);
    if (!head_only)
        write_all(fd, body, (size_t)n);
    return (size_t)n;
}

static int hex_value(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    c = tolower(c);
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static int percent_decode(const char *in, char *out, size_t size)
{
    size_t o = 0;

    for (size_t i = 0; in[i] != '\0'; i++) {
        int c = (unsigned char)in[i];
        if (c == '%') {
            int hi = hex_value((unsigned char)in[i + 1]);
            int lo = hi < 0 ? -1 : hex_value((unsigned char)in[i + 2]);
            if (lo < 0)
                return -1;
            c = hi * 16 + lo;
            i += 2;
            if (c == 0)
                return -1;
        }
        if (o + 1 >= size)
            return -1;
        out[o++] = (char)c;
    }
    out[o] = '\0';
    return 0;
}

static bool safe_path(const char *path)
{
    if (path[0] != '/' || strchr(path, '\\') != NULL)
        return false;
    for (const char *p = path; (p = strstr(p, "..")) != NULL; p += 2) {
        bool start = (p == path || p[-1] == '/');
        bool end = (p[2] == '\0' || p[2] == '/');
        if (start && end)
            return false;
    }
    return true;
}

static const char *mime_type(const char *path)
{
    static const struct { const char *ext, *type; } types[] = {
        { ".html", "text/html; charset=utf-8" }, { ".htm", "text/html; charset=utf-8" },
        { ".css", "text/css; charset=utf-8" },   { ".js", "text/javascript; charset=utf-8" },
        { ".txt", "text/plain; charset=utf-8" }, { ".json", "application/json" },
        { ".png", "image/png" },                 { ".jpg", "image/jpeg" },
        { ".jpeg", "image/jpeg" },               { ".gif", "image/gif" },
        { ".svg", "image/svg+xml" },             { ".ico", "image/x-icon" },
    };
    const char *dot = strrchr(path, '.');

    if (dot != NULL && strchr(dot, '/') == NULL)
        for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++)
            if (strcasecmp(dot, types[i].ext) == 0)
                return types[i].type;
    return "application/octet-stream";
}

static int read_request(int fd, request_t *r)
{
    char *buf = malloc(MAX_HEADER + 1);
    size_t len = 0;
    char *end = NULL, *line, *save;
    int status = 0;

    if (buf == NULL)
        return 500;
    memset(r, 0, sizeof(*r));
    r->content_length = -1;

    while (end == NULL) {
        ssize_t n;
        if (len == MAX_HEADER) {
            status = 431;
            goto out;
        }
        n = read(fd, buf + len, MAX_HEADER - len);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            status = (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) ? 408 : 400;
            goto out;
        }
        len += (size_t)n;
        buf[len] = '\0';
        end = strstr(buf, "\r\n\r\n");
    }
    *end = '\0';
    char *body_start = end + 4;
    size_t buffered_body = len - (size_t)(body_start - buf);

    line = strtok_r(buf, "\r\n", &save);
    if (line == NULL || sscanf(line, "%15s %2047s %15s", r->method, r->target, r->version) != 3 ||
        strncmp(r->version, "HTTP/1.", 7) != 0) {
        status = 400;
        goto out;
    }
    while ((line = strtok_r(NULL, "\r\n", &save)) != NULL) {
        char *colon = strchr(line, ':');
        char *value;
        if (colon == NULL)
            continue;
        *colon = '\0';
        value = colon + 1;
        while (*value == ' ' || *value == '\t')
            value++;
        if (strcasecmp(line, "Content-Length") == 0) {
            char *e;
            errno = 0;
            r->content_length = strtol(value, &e, 10);
            if (errno || *e != '\0' || r->content_length < 0) {
                status = 400;
                goto out;
            }
        } else if (strcasecmp(line, "Content-Type") == 0) {
            snprintf(r->content_type, sizeof(r->content_type), "%s", value);
        } else if (strcasecmp(line, "Host") == 0) {
            snprintf(r->host, sizeof(r->host), "%s", value);
        } else if (strcasecmp(line, "User-Agent") == 0) {
            snprintf(r->user_agent, sizeof(r->user_agent), "%s", value);
        } else if (strcasecmp(line, "Transfer-Encoding") == 0) {
            status = 501;
            goto out;
        }
    }

    char target_copy[sizeof(r->target)];
    snprintf(target_copy, sizeof(target_copy), "%s", r->target);
    char *q = strchr(target_copy, '?');
    if (q != NULL) {
        *q = '\0';
        snprintf(r->query, sizeof(r->query), "%s", q + 1);
    }
    if (percent_decode(target_copy, r->path, sizeof(r->path)) < 0 || !safe_path(r->path)) {
        status = 400;
        goto out;
    }

    if (strcmp(r->method, "POST") == 0 && r->content_length < 0) {
        status = 411;
        goto out;
    }
    if (r->content_length > MAX_BODY) {
        status = 413;
        goto out;
    }
    if (r->content_length > 0) {
        r->body_len = (size_t)r->content_length;
        r->body = malloc(r->body_len + 1);
        if (r->body == NULL) {
            status = 500;
            goto out;
        }
        size_t take = buffered_body < r->body_len ? buffered_body : r->body_len;
        memcpy(r->body, body_start, take);
        if (take < r->body_len && read_exact(fd, r->body + take, r->body_len - take) < 0) {
            status = 400;
            goto out;
        }
        r->body[r->body_len] = '\0';
    }
out:
    free(buf);
    return status;
}

static int serve_file(int fd, const request_t *r, bool head_only, size_t *sent)
{
    char file[PATH_MAX + 2048];
    struct stat st;
    int file_fd;

    snprintf(file, sizeof(file), "%s%s", docroot, r->path);
    if (stat(file, &st) == 0 && S_ISDIR(st.st_mode)) {
        if (r->path[strlen(r->path) - 1] != '/') {
            char loc[2100];
            snprintf(loc, sizeof(loc), "Location: %s/\r\n", r->path);
            *sent = send_error(fd, 302, "Moved to the directory URL.", head_only, loc);
            return 302;
        }
        strncat(file, "index.html", sizeof(file) - strlen(file) - 1);
    }
    file_fd = open(file, O_RDONLY | O_CLOEXEC);
    if (file_fd < 0 || fstat(file_fd, &st) < 0 || !S_ISREG(st.st_mode)) {
        int status = (file_fd < 0 && errno == EACCES) ? 403 : 404;
        if (file_fd >= 0)
            close(file_fd);
        *sent = send_error(fd, status, "The requested file is not available.", head_only, NULL);
        return status;
    }
    send_head(fd, 200, NULL, mime_type(file), (size_t)st.st_size, NULL);
    *sent = 0;
    if (!head_only) {
        char chunk[16384];
        ssize_t n;
        while ((n = read(file_fd, chunk, sizeof(chunk))) > 0) {
            if (write_all(fd, chunk, (size_t)n) < 0)
                break;
            *sent += (size_t)n;
        }
    }
    close(file_fd);
    return 200;
}

static char *env_entry(const char *name, const char *value)
{
    size_t len = strlen(name) + strlen(value) + 2;
    char *s = malloc(len);
    if (s != NULL)
        snprintf(s, len, "%s=%s", name, value);
    return s;
}

static int exchange_with_cgi(int in_fd, int out_fd, const request_t *r, char **out, size_t *out_len)
{
    size_t written = 0, cap = 65536, len = 0;
    char *buf = malloc(cap);
    struct timespec start, now;

    if (buf == NULL)
        return -1;
    if (r->body_len == 0) {
        close(in_fd);
        in_fd = -1;
    }
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (;;) {
        struct pollfd pfd[2];
        int nfds = 0, wait_ms;

        clock_gettime(CLOCK_MONOTONIC, &now);
        wait_ms = CGI_TIMEOUT_MS - (int)((now.tv_sec - start.tv_sec) * 1000 +
                         (now.tv_nsec - start.tv_nsec) / 1000000);
        if (wait_ms <= 0) {
            free(buf);
            if (in_fd >= 0)
                close(in_fd);
            return -2;
        }
        pfd[nfds++] = (struct pollfd){ .fd = out_fd, .events = POLLIN };
        if (in_fd >= 0)
            pfd[nfds++] = (struct pollfd){ .fd = in_fd, .events = POLLOUT };
        if (poll(pfd, (nfds_t)nfds, wait_ms) < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (in_fd >= 0 && (pfd[1].revents & (POLLOUT | POLLERR | POLLHUP))) {
            ssize_t n = write(in_fd, r->body + written, r->body_len - written);
            if (n > 0)
                written += (size_t)n;
            if (n < 0 || written == r->body_len) {
                close(in_fd);
                in_fd = -1;
            }
        }
        if (pfd[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            if (len == cap) {
                if (cap >= MAX_CGI_OUTPUT) {
                    free(buf);
                    if (in_fd >= 0)
                        close(in_fd);
                    return -3;
                }
                char *bigger = realloc(buf, cap * 2);
                if (bigger == NULL)
                    break;
                buf = bigger;
                cap *= 2;
            }
            ssize_t n = read(out_fd, buf + len, cap - len);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                break;
            len += (size_t)n;
        }
    }
    if (in_fd >= 0)
        close(in_fd);
    *out = buf;
    *out_len = len;
    return 0;
}

static int run_cgi(int fd, const conn_t *c, const request_t *r, const char *script, size_t *sent)
{
    char port[8], length[24], dir[PATH_MAX + 2048];
    char *envp[20] = { NULL };
    int in_pipe[2] = { -1, -1 }, out_pipe[2] = { -1, -1 }, n = 0, status = 500;
    char *output = NULL;
    size_t output_len = 0;
    pid_t pid;

    snprintf(port, sizeof(port), "%u", server_port);
    snprintf(length, sizeof(length), "%zu", r->body_len);
    snprintf(dir, sizeof(dir), "%s", script);
    *strrchr(dir, '/') = '\0';

    envp[n++] = env_entry("GATEWAY_INTERFACE", "CGI/1.1");
    envp[n++] = env_entry("SERVER_SOFTWARE", SERVER_NAME);
    envp[n++] = env_entry("SERVER_PROTOCOL", r->version);
    envp[n++] = env_entry("SERVER_NAME", r->host[0] ? r->host : "localhost");
    envp[n++] = env_entry("SERVER_PORT", port);
    envp[n++] = env_entry("REQUEST_METHOD", r->method);
    envp[n++] = env_entry("REQUEST_URI", r->target);
    envp[n++] = env_entry("SCRIPT_NAME", r->path);
    envp[n++] = env_entry("QUERY_STRING", r->query);
    envp[n++] = env_entry("REMOTE_ADDR", c->addr);
    envp[n++] = env_entry("CONTENT_LENGTH", r->content_length >= 0 ? length : "");
    envp[n++] = env_entry("CONTENT_TYPE", r->content_type);
    envp[n++] = env_entry("HTTP_USER_AGENT", r->user_agent);
    envp[n++] = env_entry("PATH", "/usr/local/bin:/usr/bin:/bin");
    for (int i = 0; i < n; i++)
        if (envp[i] == NULL)
            goto fail;

    if (pipe2(in_pipe, O_CLOEXEC) < 0 || pipe2(out_pipe, O_CLOEXEC) < 0)
        goto fail;
    pid = fork();
    if (pid < 0)
        goto fail;
    if (pid == 0) {
        char *argv[] = { (char *)script, NULL };
        if (dup2(in_pipe[0], STDIN_FILENO) < 0 || dup2(out_pipe[1], STDOUT_FILENO) < 0 ||
            chdir(dir) < 0)
            _exit(127);
        execve(script, argv, envp);
        _exit(127);
    }
    close(in_pipe[0]);
    close(out_pipe[1]);
    in_pipe[0] = out_pipe[1] = -1;

    int rc = exchange_with_cgi(in_pipe[1], out_pipe[0], r, &output, &output_len);
    in_pipe[1] = -1;
    close(out_pipe[0]);
    out_pipe[0] = -1;
    if (rc < 0)
        kill(pid, SIGKILL);
    int wstatus;
    while (waitpid(pid, &wstatus, 0) < 0 && errno == EINTR)
        ;
    if (rc == -2) {
        *sent = send_error(fd, 504, "The CGI script did not finish in time.", false, NULL);
        status = 504;
        goto cleanup;
    }
    if (rc < 0 || (WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 127 && output_len == 0))
        goto fail;

    size_t header_len = 0, body_off = 0;
    for (size_t i = 0; i < output_len; i++) {
        if (output[i] != '\n')
            continue;
        if (i + 1 < output_len && output[i + 1] == '\n') {
            header_len = i + 1, body_off = i + 2;
            break;
        }
        if (i + 2 < output_len && output[i + 1] == '\r' && output[i + 2] == '\n') {
            header_len = i + 1, body_off = i + 3;
            break;
        }
    }
    if (body_off == 0) {
        *sent = send_error(fd, 502, "The CGI script returned no header block.", false, NULL);
        status = 502;
        goto cleanup;
    }

    char type[256] = "text/html; charset=utf-8", extra[2048] = "", reason[64] = "";
    bool has_location = false;
    status = 200;
    output[header_len] = '\0';
    for (char *save, *line = strtok_r(output, "\r\n", &save); line != NULL;
         line = strtok_r(NULL, "\r\n", &save)) {
        char *colon = strchr(line, ':');
        char *value;
        if (colon == NULL)
            continue;
        *colon = '\0';
        value = colon + 1;
        while (*value == ' ')
            value++;
        if (strcasecmp(line, "Status") == 0) {
            int code = atoi(value);
            const char *sp = strchr(value, ' ');
            if (code >= 100 && code <= 599)
                status = code;
            snprintf(reason, sizeof(reason), "%s", sp ? sp + 1 : "");
        } else if (strcasecmp(line, "Content-Type") == 0) {
            snprintf(type, sizeof(type), "%s", value);
        } else if (strcasecmp(line, "Content-Length") != 0 &&
               strcasecmp(line, "Connection") != 0) {
            if (strcasecmp(line, "Location") == 0)
                has_location = true;
            size_t used = strlen(extra);
            snprintf(extra + used, sizeof(extra) - used, "%s: %s\r\n", line, value);
        }
    }
    if (has_location && status == 200)
        status = 302;
    send_head(fd, status, reason[0] ? reason : NULL, type, output_len - body_off, extra);
    if (strcmp(r->method, "HEAD") != 0)
        write_all(fd, output + body_off, output_len - body_off);
    *sent = output_len - body_off;
    goto cleanup;

fail:
    *sent = send_error(fd, 500, "The CGI script could not be executed.", false, NULL);
    status = 500;
cleanup:
    for (int i = 0; i < 2; i++) {
        if (in_pipe[i] >= 0)
            close(in_pipe[i]);
        if (out_pipe[i] >= 0)
            close(out_pipe[i]);
    }
    for (int i = 0; i < n; i++)
        free(envp[i]);
    free(output);
    return status;
}

static void *handle_connection(void *arg)
{
    conn_t *c = arg;
    request_t req;
    struct timeval timeout = { 10, 0 };
    size_t sent = 0;
    int status;

    setsockopt(c->fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(c->fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    status = read_request(c->fd, &req);
    bool head_only = strcmp(req.method, "HEAD") == 0;
    if (status != 0) {
        sent = send_error(c->fd, status, "The request could not be processed.", head_only, NULL);
    } else if (strncmp(req.path, "/cgi-bin/", 9) == 0) {
        char script[PATH_MAX + 2048];
        struct stat st;
        snprintf(script, sizeof(script), "%s%s", docroot, req.path);
        if (strcmp(req.method, "GET") != 0 && strcmp(req.method, "POST") != 0 && !head_only) {
            status = 405;
            sent = send_error(c->fd, status, "CGI accepts GET, HEAD and POST.", false,
                      "Allow: GET, HEAD, POST\r\n");
        } else if (stat(script, &st) < 0 || !S_ISREG(st.st_mode)) {
            status = 404;
            sent = send_error(c->fd, status, "No such CGI script.", head_only, NULL);
        } else if (access(script, X_OK) < 0) {
            status = 403;
            sent = send_error(c->fd, status, "The CGI script is not executable.", head_only, NULL);
        } else {
            status = run_cgi(c->fd, c, &req, script, &sent);
        }
    } else if (strcmp(req.method, "GET") == 0 || head_only) {
        status = serve_file(c->fd, &req, head_only, &sent);
    } else if (strcmp(req.method, "POST") == 0) {
        status = 405;
        sent = send_error(c->fd, status, "POST is only accepted by /cgi-bin/ scripts.", false,
                  "Allow: GET, HEAD\r\n");
    } else {
        status = 501;
        sent = send_error(c->fd, status, "Supported methods: GET, HEAD, POST.", false, NULL);
    }
    log_request(c, &req, status, sent);

    free(req.body);
    shutdown(c->fd, SHUT_WR);
    close(c->fd);
    free(c);
    return NULL;
}

int main(int argc, char *argv[])
{
    const char *root = argc > 2 ? argv[2] : "www";
    pthread_attr_t attr;
    int listen_fd;

    if (argc > 1)
        server_port = (unsigned short)atoi(argv[1]);
    if (realpath(root, docroot) == NULL) {
        fprintf(stderr, "web_server: document root %s: %s\n", root, strerror(errno));
        return EXIT_FAILURE;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);

    if ((listen_fd = tcp_listen(server_port, 64)) < 0) {
        perror("tcp_listen");
        return EXIT_FAILURE;
    }
    fcntl(listen_fd, F_SETFD, FD_CLOEXEC);
    printf("serving %s on http://localhost:%u/\n", docroot, server_port);

    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    for (;;) {
        struct sockaddr_in addr;
        socklen_t len = sizeof(addr);
        int fd = accept4(listen_fd, (struct sockaddr *)&addr, &len, SOCK_CLOEXEC);
        pthread_t tid;
        conn_t *c;

        if (fd < 0) {
            if (errno != EINTR)
                perror("accept");
            continue;
        }
        if ((c = malloc(sizeof(*c))) == NULL) {
            close(fd);
            continue;
        }
        c->fd = fd;
        inet_ntop(AF_INET, &addr.sin_addr, c->addr, sizeof(c->addr));
        if (pthread_create(&tid, &attr, handle_connection, c) != 0) {
            close(fd);
            free(c);
        }
    }
}
