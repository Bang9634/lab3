#include <arpa/inet.h>
#include <crypt.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "messenger.h"
#include "net.h"

#define MAX_ROOMS 32
#define MAX_FILES 256

typedef struct client {
    int fd;
    char addr[32];
    char name[MSG_NAME_MAX + 1];
    int room;
    pthread_mutex_t write_lock;
    struct client *next;
} client_t;

typedef struct {
    int id, room;
    long size;
    char from[MSG_NAME_MAX + 1];
    char name[MSG_FILENAME_MAX + 1];
} shared_file_t;

static pthread_mutex_t state_lock = PTHREAD_MUTEX_INITIALIZER;
static client_t *clients;
static char rooms[MAX_ROOMS][MSG_NAME_MAX + 1];
static int room_count;
static shared_file_t files[MAX_FILES];
static int file_count, next_file_id = 1;

static pthread_mutex_t users_lock = PTHREAD_MUTEX_INITIALIZER;
static char data_dir[PATH_MAX], users_path[PATH_MAX + 16], files_dir[PATH_MAX + 16];
static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;

static void log_msg(const char *fmt, ...)
{
    va_list ap;

    pthread_mutex_lock(&log_lock);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    pthread_mutex_unlock(&log_lock);
}

static void send_line_locked(client_t *c, const char *fmt, va_list ap)
{
    char line[MSG_LINE_MAX + 64];
    int n = vsnprintf(line, sizeof(line) - 1, fmt, ap);

    if (n < 0)
        return;
    if ((size_t)n > sizeof(line) - 2)
        n = (int)sizeof(line) - 2;
    line[n++] = '\n';
    if (write_all(c->fd, line, (size_t)n) < 0)
        shutdown(c->fd, SHUT_RDWR);
}

static void send_to(client_t *c, const char *fmt, ...)
{
    va_list ap;

    pthread_mutex_lock(&c->write_lock);
    va_start(ap, fmt);
    send_line_locked(c, fmt, ap);
    va_end(ap);
    pthread_mutex_unlock(&c->write_lock);
}

static void broadcast_locked(int room, const char *fmt, ...)
{
    for (client_t *c = clients; c != NULL; c = c->next) {
        va_list ap;
        if (c->name[0] == '\0' || (room >= 0 && c->room != room))
            continue;
        pthread_mutex_lock(&c->write_lock);
        va_start(ap, fmt);
        send_line_locked(c, fmt, ap);
        va_end(ap);
        pthread_mutex_unlock(&c->write_lock);
    }
}

static void broadcast_rooms_locked(void)
{
    char line[MSG_LINE_MAX] = "ROOMS";
    size_t used = strlen(line);

    for (int r = 0; r < room_count; r++) {
        int count = 0;
        for (client_t *c = clients; c != NULL; c = c->next)
            count += (c->name[0] != '\0' && c->room == r);
        used += (size_t)snprintf(line + used, sizeof(line) - used, " %s:%d", rooms[r], count);
    }
    broadcast_locked(-1, "%s", line);
}

static void broadcast_users_locked(int room)
{
    char line[MSG_LINE_MAX];
    size_t used = (size_t)snprintf(line, sizeof(line), "USERS %s", rooms[room]);

    for (client_t *c = clients; c != NULL; c = c->next)
        if (c->name[0] != '\0' && c->room == room && used + MSG_NAME_MAX + 2 < sizeof(line))
            used += (size_t)snprintf(line + used, sizeof(line) - used, " %s", c->name);
    broadcast_locked(room, "%s", line);
}

static bool valid_name(const char *s)
{
    size_t len = strlen(s);

    if (len == 0 || len > MSG_NAME_MAX)
        return false;
    for (size_t i = 0; i < len; i++)
        if (!isalnum((unsigned char)s[i]) && s[i] != '_' && s[i] != '-')
            return false;
    return true;
}

static bool valid_password(const char *s)
{
    size_t len = strlen(s);
    return len >= 4 && len <= MSG_PASSWORD_MAX;
}

static bool find_user_locked(const char *name, char *hash, size_t size)
{
    FILE *fp = fopen(users_path, "r");
    char line[512];
    bool found = false;

    if (fp == NULL)
        return false;
    while (!found && fgets(line, sizeof(line), fp) != NULL) {
        char *colon = strchr(line, ':');
        if (colon == NULL)
            continue;
        *colon = '\0';
        if (strcmp(line, name) == 0) {
            colon[1 + strcspn(colon + 1, "\r\n")] = '\0';
            snprintf(hash, size, "%s", colon + 1);
            found = true;
        }
    }
    fclose(fp);
    return found;
}

static bool hash_password(const char *password, const char *setting, char *out, size_t size)
{
    struct crypt_data *data = calloc(1, sizeof(*data));
    char *salt = NULL, *hashed;
    bool ok = false;

    if (data == NULL)
        return false;
    if (setting == NULL)
        setting = salt = crypt_gensalt_ra(NULL, 0, NULL, 0);
    if (setting != NULL) {
        hashed = crypt_r(password, setting, data);
        if (hashed != NULL && hashed[0] != '*') {
            snprintf(out, size, "%s", hashed);
            ok = true;
        }
    }
    free(salt);
    free(data);
    return ok;
}

static const char *register_user(const char *name, const char *password)
{
    char hash[256];
    const char *error = NULL;

    if (!valid_name(name))
        return "user name must be 1-16 letters, digits, _ or -";
    if (!valid_password(password))
        return "password must be 4-64 characters";
    if (!hash_password(password, NULL, hash, sizeof(hash)))
        return "cannot hash password";

    pthread_mutex_lock(&users_lock);
    char existing[256];
    if (find_user_locked(name, existing, sizeof(existing))) {
        error = "user already exists";
    } else {
        int fd = open(users_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
        char line[300];
        int n = snprintf(line, sizeof(line), "%s:%s\n", name, hash);
        if (fd < 0 || write_all(fd, line, (size_t)n) < 0)
            error = "cannot save user";
        if (fd >= 0)
            close(fd);
    }
    pthread_mutex_unlock(&users_lock);
    return error;
}

static bool check_password(const char *name, const char *password)
{
    char stored[256], hashed[256];
    bool found;

    pthread_mutex_lock(&users_lock);
    found = find_user_locked(name, stored, sizeof(stored));
    pthread_mutex_unlock(&users_lock);
    return found && hash_password(password, stored, hashed, sizeof(hashed)) &&
           strcmp(stored, hashed) == 0;
}

static int find_room_locked(const char *name)
{
    for (int r = 0; r < room_count; r++)
        if (strcmp(rooms[r], name) == 0)
            return r;
    return -1;
}

static void move_to_room_locked(client_t *c, int room)
{
    int old = c->room;

    if (old >= 0) {
        c->room = -1;
        broadcast_locked(old, "INFO %s %s left the room", rooms[old], c->name);
        broadcast_users_locked(old);
    }
    c->room = room;
    send_to(c, "JOINED %s", rooms[room]);
    for (int i = 0; i < file_count; i++)
        if (files[i].room == room)
            send_to(c, "FILE %d %ld %s %s", files[i].id, files[i].size, files[i].from,
                files[i].name);
    broadcast_locked(room, "INFO %s %s joined the room", rooms[room], c->name);
    broadcast_users_locked(room);
    broadcast_rooms_locked();
}

static bool valid_filename(const char *s)
{
    size_t len = strlen(s);

    if (len == 0 || len > MSG_FILENAME_MAX || strcmp(s, ".") == 0 || strcmp(s, "..") == 0)
        return false;
    for (size_t i = 0; i < len; i++)
        if ((unsigned char)s[i] < 0x20 || s[i] == '/' || s[i] == '\\' || s[i] == 0x7f)
            return false;
    return true;
}

static int receive_upload(client_t *c, line_reader_t *r, long size, const char *name)
{
    char path[PATH_MAX + 64], chunk[65536];
    const char *error = NULL;
    long left = size;
    int id, fd = -1;

    pthread_mutex_lock(&state_lock);
    id = next_file_id++;
    pthread_mutex_unlock(&state_lock);

    if (!valid_filename(name))
        error = "invalid file name";
    else if (file_count >= MAX_FILES)
        error = "too many files on server";
    snprintf(path, sizeof(path), "%s/%d", files_dir, id);
    if (error == NULL && (fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600)) < 0)
        error = "cannot store file";

    while (left > 0) {
        size_t n = left < (long)sizeof(chunk) ? (size_t)left : sizeof(chunk);
        if (reader_read_exact(r, chunk, n) < 0) {
            if (fd >= 0) {
                close(fd);
                unlink(path);
            }
            return -1;
        }
        if (fd >= 0 && error == NULL && write_all(fd, chunk, n) < 0)
            error = "cannot store file";
        left -= (long)n;
    }
    if (fd >= 0 && close(fd) < 0 && error == NULL)
        error = "cannot store file";
    if (error != NULL) {
        if (fd >= 0)
            unlink(path);
        send_to(c, "ERR SEND %s", error);
        return 0;
    }

    pthread_mutex_lock(&state_lock);
    if (file_count < MAX_FILES && c->room >= 0) {
        shared_file_t *f = &files[file_count++];
        f->id = id;
        f->room = c->room;
        f->size = size;
        snprintf(f->from, sizeof(f->from), "%s", c->name);
        snprintf(f->name, sizeof(f->name), "%s", name);
        send_to(c, "OK SEND %d", id);
        broadcast_locked(c->room, "FILE %d %ld %s %s", id, size, c->name, name);
        log_msg("%s uploaded #%d %s (%ld bytes) to %s", c->name, id, name, size, rooms[c->room]);
    } else {
        unlink(path);
        send_to(c, "ERR SEND too many files on server");
    }
    pthread_mutex_unlock(&state_lock);
    return 0;
}

static void send_download(client_t *c, int id)
{
    shared_file_t f;
    bool found = false;
    char path[PATH_MAX + 64], header[MSG_LINE_MAX], chunk[65536];
    int fd;

    pthread_mutex_lock(&state_lock);
    for (int i = 0; i < file_count && !found; i++) {
        if (files[i].id == id && files[i].room == c->room) {
            f = files[i];
            found = true;
        }
    }
    pthread_mutex_unlock(&state_lock);
    if (!found) {
        send_to(c, "ERR GET no such file in this room");
        return;
    }
    snprintf(path, sizeof(path), "%s/%d", files_dir, id);
    if ((fd = open(path, O_RDONLY | O_CLOEXEC)) < 0) {
        send_to(c, "ERR GET file is missing on server");
        return;
    }
    pthread_mutex_lock(&c->write_lock);
    int n = snprintf(header, sizeof(header), "DATA %d %ld %s\n", f.id, f.size, f.name);
    bool ok = write_all(c->fd, header, (size_t)n) == 0;
    long left = f.size;
    while (ok && left > 0) {
        ssize_t got = read(fd, chunk, left < (long)sizeof(chunk) ? (size_t)left : sizeof(chunk));
        if (got <= 0) {
            ok = false;
            break;
        }
        ok = write_all(c->fd, chunk, (size_t)got) == 0;
        left -= got;
    }
    pthread_mutex_unlock(&c->write_lock);
    close(fd);
    if (!ok)
        shutdown(c->fd, SHUT_RDWR);
    else
        log_msg("%s downloaded #%d %s", c->name, f.id, f.name);
}

static char *split_arg(char *s, char **rest)
{
    char *space = strchr(s, ' ');
    if (space == NULL) {
        *rest = s + strlen(s);
        return s;
    }
    *space = '\0';
    *rest = space + 1;
    return s;
}

static bool handle_command(client_t *c, line_reader_t *r, char *line)
{
    char *args, *cmd = split_arg(line, &args);
    bool logged_in = c->name[0] != '\0';

    if (strcmp(cmd, "QUIT") == 0) {
        send_to(c, "OK QUIT");
        return false;
    }
    if (strcmp(cmd, "REGISTER") == 0 || strcmp(cmd, "LOGIN") == 0) {
        char *password, *user = split_arg(args, &password);
        if (logged_in) {
            send_to(c, "ERR %s already logged in", cmd);
        } else if (cmd[0] == 'R') {
            const char *error = register_user(user, password);
            if (error != NULL)
                send_to(c, "ERR REGISTER %s", error);
            else {
                send_to(c, "OK REGISTER %s", user);
                log_msg("registered user %s from %s", user, c->addr);
            }
        } else if (!valid_name(user) || !check_password(user, password)) {
            send_to(c, "ERR LOGIN wrong user name or password");
        } else {
            bool online = false;
            pthread_mutex_lock(&state_lock);
            for (client_t *o = clients; o != NULL; o = o->next)
                online = online || strcmp(o->name, user) == 0;
            if (online) {
                send_to(c, "ERR LOGIN user is already online");
            } else {
                snprintf(c->name, sizeof(c->name), "%s", user);
                send_to(c, "OK LOGIN %s", user);
                log_msg("%s logged in from %s", user, c->addr);
                move_to_room_locked(c, find_room_locked(MSG_LOBBY));
            }
            pthread_mutex_unlock(&state_lock);
        }
        return true;
    }
    if (!logged_in) {
        send_to(c, "ERR %s login first", cmd);
        return true;
    }

    if (strcmp(cmd, "MSG") == 0) {
        if (args[0] == '\0')
            return true;
        pthread_mutex_lock(&state_lock);
        broadcast_locked(c->room, "MSG %s %s %s", rooms[c->room], c->name, args);
        pthread_mutex_unlock(&state_lock);
    } else if (strcmp(cmd, "ROOMS") == 0) {
        pthread_mutex_lock(&state_lock);
        broadcast_rooms_locked();
        pthread_mutex_unlock(&state_lock);
    } else if (strcmp(cmd, "WHO") == 0) {
        pthread_mutex_lock(&state_lock);
        broadcast_users_locked(c->room);
        pthread_mutex_unlock(&state_lock);
    } else if (strcmp(cmd, "CREATE") == 0 || strcmp(cmd, "JOIN") == 0) {
        pthread_mutex_lock(&state_lock);
        int room = find_room_locked(args);
        if (cmd[0] == 'C') {
            if (!valid_name(args))
                send_to(c, "ERR CREATE room name must be 1-16 letters, digits, _ or -");
            else if (room >= 0)
                send_to(c, "ERR CREATE room already exists");
            else if (room_count == MAX_ROOMS)
                send_to(c, "ERR CREATE too many rooms");
            else {
                room = room_count++;
                snprintf(rooms[room], sizeof(rooms[room]), "%s", args);
                send_to(c, "OK CREATE %s", args);
                log_msg("%s created room %s", c->name, args);
                move_to_room_locked(c, room);
            }
        } else if (room < 0) {
            send_to(c, "ERR JOIN no such room");
        } else if (room != c->room) {
            move_to_room_locked(c, room);
        }
        pthread_mutex_unlock(&state_lock);
    } else if (strcmp(cmd, "SEND") == 0) {
        char *name, *end;
        errno = 0;
        long size = strtol(split_arg(args, &name), &end, 10);
        if (errno != 0 || *end != '\0' || size < 0 || size > MSG_FILE_MAX) {
            send_to(c, "ERR SEND file size must be 0-%ld bytes", MSG_FILE_MAX);
            return false;
        }
        return receive_upload(c, r, size, name) == 0;
    } else if (strcmp(cmd, "GET") == 0) {
        send_download(c, atoi(args));
    } else {
        send_to(c, "ERR %s unknown command", cmd);
    }
    return true;
}

static void *client_thread(void *arg)
{
    client_t *c = arg;
    line_reader_t reader;
    char line[MSG_LINE_MAX];

    line_reader_init(&reader, c->fd);
    send_to(c, "HELLO " MSG_SERVER_NAME);
    for (;;) {
        ssize_t n = read_line(&reader, line, sizeof(line));
        if (n == -2) {
            send_to(c, "ERR LINE too long");
            continue;
        }
        if (n < 0 || !handle_command(c, &reader, line))
            break;
    }

    pthread_mutex_lock(&state_lock);
    for (client_t **p = &clients; *p != NULL; p = &(*p)->next) {
        if (*p == c) {
            *p = c->next;
            break;
        }
    }
    if (c->name[0] != '\0') {
        broadcast_locked(c->room, "INFO %s %s left the room", rooms[c->room], c->name);
        broadcast_users_locked(c->room);
        broadcast_rooms_locked();
    }
    pthread_mutex_unlock(&state_lock);
    log_msg("disconnected: %s (%s)", c->name[0] ? c->name : "-", c->addr);

    close(c->fd);
    pthread_mutex_destroy(&c->write_lock);
    free(c);
    return NULL;
}

static int make_dirs(void)
{
    if (mkdir(data_dir, 0700) < 0 && errno != EEXIST)
        return -1;
    if (mkdir(files_dir, 0700) < 0 && errno != EEXIST)
        return -1;
    return 0;
}

int main(int argc, char *argv[])
{
    unsigned short port = (unsigned short)atoi(argc > 1 ? argv[1] : MSG_DEFAULT_PORT);
    pthread_attr_t attr;
    int listen_fd;

    snprintf(data_dir, sizeof(data_dir), "%s", argc > 2 ? argv[2] : "data");
    snprintf(users_path, sizeof(users_path), "%s/users.txt", data_dir);
    snprintf(files_dir, sizeof(files_dir), "%s/files", data_dir);
    if (make_dirs() < 0) {
        fprintf(stderr, "messenger_server: cannot create %s: %s\n", files_dir, strerror(errno));
        return EXIT_FAILURE;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    snprintf(rooms[room_count++], sizeof(rooms[0]), "%s", MSG_LOBBY);

    if ((listen_fd = tcp_listen(port, 32)) < 0) {
        perror("tcp_listen");
        return EXIT_FAILURE;
    }
    log_msg("messenger server listening on port %u, data in %s/", port, data_dir);

    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    for (;;) {
        struct sockaddr_in addr;
        socklen_t len = sizeof(addr);
        struct timeval timeout = { 15, 0 };
        int fd = accept(listen_fd, (struct sockaddr *)&addr, &len);
        client_t *c;
        pthread_t tid;

        if (fd < 0) {
            if (errno != EINTR)
                perror("accept");
            continue;
        }
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        if ((c = calloc(1, sizeof(*c))) == NULL) {
            close(fd);
            continue;
        }
        c->fd = fd;
        c->room = -1;
        snprintf(c->addr, sizeof(c->addr), "%s:%u", inet_ntoa(addr.sin_addr), ntohs(addr.sin_port));
        pthread_mutex_init(&c->write_lock, NULL);

        pthread_mutex_lock(&state_lock);
        c->next = clients;
        clients = c;
        pthread_mutex_unlock(&state_lock);
        log_msg("connected: %s", c->addr);

        if (pthread_create(&tid, &attr, client_thread, c) != 0) {
            pthread_mutex_lock(&state_lock);
            clients = c->next;
            pthread_mutex_unlock(&state_lock);
            close(fd);
            free(c);
        }
    }
}
