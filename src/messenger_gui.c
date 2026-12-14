#include <gtk/gtk.h>

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "messenger.h"
#include "net.h"

typedef enum { JOB_LINE, JOB_FILE, JOB_STOP } job_kind_t;

typedef struct {
    job_kind_t kind;
    char *text;
} job_t;

typedef struct {
    GtkApplication *app;
    GtkWindow *window;
    GtkStack *stack;
    GtkEditable *host, *port, *user, *password;
    GtkLabel *login_status;
    GtkWidget *login_button, *register_button;
    GtkListBox *rooms, *users, *files;
    GtkEditable *new_room, *message;
    GtkLabel *room_title;
    GtkTextView *log_view;
    GtkTextBuffer *log;

    int fd;
    GThread *reader, *writer;
    GAsyncQueue *jobs;
    GMutex downloads_lock;
    GHashTable *downloads;
    char *me, *room;
    int generation;
    gboolean shutting_down;
} app_t;

typedef struct {
    int generation;
    char *line;
} event_t;

static app_t A = { .fd = -1 };

static void disconnect(void);

static gboolean handle_event(gpointer data);

static void post_event(int generation, const char *fmt, ...) G_GNUC_PRINTF(2, 3);
static void post_event(int generation, const char *fmt, ...)
{
    event_t *ev = g_new(event_t, 1);
    va_list ap;

    ev->generation = generation;
    va_start(ap, fmt);
    ev->line = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    g_idle_add(handle_event, ev);
}

static char *human_size(long size)
{
    return g_format_size((guint64)size);
}

static gboolean receive_download(int gen, line_reader_t *r, int id, long size, const char *name)
{
    char chunk[65536];
    char *path, *partial;
    long left = size;
    int fd = -1;

    g_mutex_lock(&A.downloads_lock);
    path = g_strdup(g_hash_table_lookup(A.downloads, GINT_TO_POINTER(id)));
    g_hash_table_remove(A.downloads, GINT_TO_POINTER(id));
    g_mutex_unlock(&A.downloads_lock);

    partial = path ? g_strconcat(path, ".part", NULL) : NULL;
    if (partial != NULL)
        fd = open(partial, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    gboolean write_ok = fd >= 0;
    while (left > 0) {
        size_t n = left < (long)sizeof(chunk) ? (size_t)left : sizeof(chunk);
        if (reader_read_exact(r, chunk, n) < 0) {
            if (fd >= 0) {
                close(fd);
                unlink(partial);
            }
            g_free(path);
            g_free(partial);
            return FALSE;
        }
        if (write_ok && write_all(fd, chunk, n) < 0)
            write_ok = FALSE;
        left -= (long)n;
    }
    if (fd >= 0 && close(fd) < 0)
        write_ok = FALSE;
    if (write_ok && rename(partial, path) == 0) {
        post_event(gen, "#DOWNLOADED %s", path);
    } else {
        if (partial != NULL)
            unlink(partial);
        post_event(gen, "#ERROR '%s'을(를) 저장하지 못했습니다.", name);
    }
    g_free(path);
    g_free(partial);
    return TRUE;
}

static gpointer reader_main(gpointer data)
{
    int gen = GPOINTER_TO_INT(data);
    line_reader_t reader;
    char line[MSG_LINE_MAX + 64];

    line_reader_init(&reader, A.fd);
    for (;;) {
        ssize_t n = read_line(&reader, line, sizeof(line));
        if (n == -2)
            continue;
        if (n < 0)
            break;
        if (strncmp(line, "DATA ", 5) == 0) {
            int id = 0, offset = 0;
            long size = -1;
            if (sscanf(line + 5, "%d %ld %n", &id, &size, &offset) < 2 || size < 0 || offset == 0)
                break;
            if (!receive_download(gen, &reader, id, size, line + 5 + offset))
                break;
            continue;
        }
        post_event(gen, "%s", line);
    }
    post_event(gen, "#DISCONNECTED");
    return NULL;
}

static gboolean upload_file(int gen, const char *path)
{
    char *name = g_path_get_basename(path), chunk[65536];
    struct stat st;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    gboolean ok = TRUE;

    if (fd < 0 || fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size > MSG_FILE_MAX) {
        post_event(gen, "#ERROR '%s'은(는) 보낼 수 없습니다 (일반 파일, 최대 %ld MiB).", name,
               MSG_FILE_MAX / (1024 * 1024));
        if (fd >= 0)
            close(fd);
        g_free(name);
        return TRUE;
    }
    for (char *p = name; *p; p++)
        if ((unsigned char)*p < 0x20 || *p == '\\')
            *p = '_';
    char *header = g_strdup_printf("SEND %ld %s\n", (long)st.st_size, name);
    post_event(gen, "#UPLOADING %s", name);
    ok = write_all(A.fd, header, strlen(header)) == 0;
    for (long left = st.st_size; ok && left > 0;) {
        ssize_t n = read(fd, chunk, left < (long)sizeof(chunk) ? (size_t)left : sizeof(chunk));
        if (n <= 0) {
            ok = FALSE;
            break;
        }
        ok = write_all(A.fd, chunk, (size_t)n) == 0;
        left -= n;
    }
    close(fd);
    g_free(header);
    g_free(name);
    return ok;
}

static gpointer writer_main(gpointer data)
{
    int gen = GPOINTER_TO_INT(data);

    for (;;) {
        job_t *job = g_async_queue_pop(A.jobs);
        gboolean ok = TRUE;
        job_kind_t kind = job->kind;

        if (kind == JOB_LINE)
            ok = write_all(A.fd, job->text, strlen(job->text)) == 0;
        else if (kind == JOB_FILE)
            ok = upload_file(gen, job->text);
        g_free(job->text);
        g_free(job);
        if (kind == JOB_STOP)
            break;
        if (!ok)
            shutdown(A.fd, SHUT_RDWR);
    }
    return NULL;
}

static void queue_job(job_kind_t kind, char *text)
{
    job_t *job = g_new0(job_t, 1);
    job->kind = kind;
    job->text = text;
    g_async_queue_push(A.jobs, job);
}

static void send_command(const char *fmt, ...) G_GNUC_PRINTF(1, 2);
static void send_command(const char *fmt, ...)
{
    va_list ap;
    char *line;

    if (A.fd < 0)
        return;
    va_start(ap, fmt);
    line = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    g_strdelimit(line, "\r\n", ' ');
    queue_job(JOB_LINE, g_strconcat(line, "\n", NULL));
    g_free(line);
}

static void append_log(const char *tag, const char *who, const char *text)
{
    GtkTextIter end;
    GDateTime *now = g_date_time_new_now_local();
    char *stamp = g_date_time_format(now, "%H:%M ");

    gtk_text_buffer_get_end_iter(A.log, &end);
    gtk_text_buffer_insert_with_tags_by_name(A.log, &end, stamp, -1, "time", NULL);
    if (who != NULL) {
        gtk_text_buffer_insert_with_tags_by_name(A.log, &end, who, -1,
                             g_strcmp0(who, A.me) == 0 ? "me" : "name", NULL);
        gtk_text_buffer_insert(A.log, &end, "  ", -1);
    }
    gtk_text_buffer_insert_with_tags_by_name(A.log, &end, text, -1, tag, NULL);
    gtk_text_buffer_insert(A.log, &end, "\n", -1);
    gtk_text_buffer_get_end_iter(A.log, &end);
    GtkTextMark *mark = gtk_text_buffer_create_mark(A.log, NULL, &end, FALSE);
    gtk_text_view_scroll_mark_onscreen(A.log_view, mark);
    gtk_text_buffer_delete_mark(A.log, mark);
    g_free(stamp);
    g_date_time_unref(now);
}

static void clear_list(GtkListBox *list)
{
    gtk_list_box_remove_all(list);
}

static void set_login_status(const char *text, gboolean error)
{
    gtk_label_set_text(A.login_status, text);
    if (error)
        gtk_widget_add_css_class(GTK_WIDGET(A.login_status), "error");
    else
        gtk_widget_remove_css_class(GTK_WIDGET(A.login_status), "error");
}

static void on_download_path(GObject *source, GAsyncResult *res, gpointer data)
{
    int id = GPOINTER_TO_INT(data);
    GFile *file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), res, NULL);
    char *path;

    if (file == NULL)
        return;
    path = g_file_get_path(file);
    g_object_unref(file);
    if (path == NULL)
        return;
    g_mutex_lock(&A.downloads_lock);
    g_hash_table_insert(A.downloads, GINT_TO_POINTER(id), path);
    g_mutex_unlock(&A.downloads_lock);
    send_command("GET %d", id);
    append_log("info", NULL, "파일을 받는 중…");
}

static void on_download_clicked(GtkButton *button, gpointer data)
{
    GtkFileDialog *dialog = gtk_file_dialog_new();
    const char *name = g_object_get_data(G_OBJECT(button), "file-name");

    (void)data;
    gtk_file_dialog_set_title(dialog, "받은 파일 저장");
    gtk_file_dialog_set_initial_name(dialog, name);
    gtk_file_dialog_save(dialog, A.window, NULL, on_download_path,
                 g_object_get_data(G_OBJECT(button), "file-id"));
    g_object_unref(dialog);
}

static void add_file_row(int id, long size, const char *from, const char *name)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    char *size_text = human_size(size);
    char *text = g_strdup_printf("%s  (%s, %s)", name, size_text, from);
    GtkWidget *label = gtk_label_new(text);
    GtkWidget *button = gtk_button_new_with_label("받기");

    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_set_hexpand(label, TRUE);
    gtk_widget_set_tooltip_text(label, name);
    g_object_set_data(G_OBJECT(button), "file-id", GINT_TO_POINTER(id));
    g_object_set_data_full(G_OBJECT(button), "file-name", g_strdup(name), g_free);
    gtk_accessible_update_property(GTK_ACCESSIBLE(button), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION,
                       text, -1);
    g_signal_connect(button, "clicked", G_CALLBACK(on_download_clicked), NULL);
    gtk_box_append(GTK_BOX(row), label);
    gtk_box_append(GTK_BOX(row), button);
    gtk_list_box_prepend(A.files, row);
    g_free(text);
    g_free(size_text);
}

static void update_rooms(char *args)
{
    char **items = g_strsplit(args, " ", -1);

    clear_list(A.rooms);
    for (char **it = items; *it != NULL; it++) {
        char *colon = strrchr(*it, ':');
        if (colon == NULL)
            continue;
        *colon = '\0';
        char *text = g_strdup_printf("%s  (%s명)", *it, colon + 1);
        GtkWidget *label = gtk_label_new(text);
        gtk_label_set_xalign(GTK_LABEL(label), 0);
        g_object_set_data_full(G_OBJECT(label), "room", g_strdup(*it), g_free);
        gtk_list_box_append(A.rooms, label);
        if (g_strcmp0(*it, A.room) == 0)
            gtk_list_box_select_row(A.rooms, GTK_LIST_BOX_ROW(gtk_widget_get_parent(label)));
        g_free(text);
    }
    g_strfreev(items);
}

static void update_users(char **names)
{
    clear_list(A.users);
    for (char **it = names; *it != NULL; it++) {
        char *text = g_strcmp0(*it, A.me) == 0 ? g_strdup_printf("%s (나)", *it) : g_strdup(*it);
        GtkWidget *label = gtk_label_new(text);
        gtk_label_set_xalign(GTK_LABEL(label), 0);
        gtk_list_box_append(A.users, label);
        g_free(text);
    }
}

static void handle_server_line(char *line)
{
    char **f;

    if (g_str_has_prefix(line, "MSG ")) {
        f = g_strsplit(line + 4, " ", 3);
        if (g_strv_length(f) == 3 && g_strcmp0(f[0], A.room) == 0)
            append_log("text", f[1], f[2]);
        g_strfreev(f);
    } else if (g_str_has_prefix(line, "INFO ")) {
        f = g_strsplit(line + 5, " ", 2);
        if (g_strv_length(f) == 2 && g_strcmp0(f[0], A.room) == 0)
            append_log("info", NULL, f[1]);
        g_strfreev(f);
    } else if (g_str_has_prefix(line, "ROOMS")) {
        update_rooms(line[5] == ' ' ? line + 6 : line + 5);
    } else if (g_str_has_prefix(line, "USERS ")) {
        f = g_strsplit(line + 6, " ", -1);
        if (f[0] != NULL && g_strcmp0(f[0], A.room) == 0)
            update_users(f + 1);
        g_strfreev(f);
    } else if (g_str_has_prefix(line, "JOINED ")) {
        g_free(A.room);
        A.room = g_strdup(line + 7);
        char *title = g_strdup_printf("# %s", A.room);
        gtk_label_set_text(A.room_title, title);
        g_free(title);
        clear_list(A.files);
        char *text = g_strdup_printf("── %s 방에 들어왔습니다 ──", A.room);
        append_log("info", NULL, text);
        g_free(text);
    } else if (g_str_has_prefix(line, "FILE ")) {
        int id = 0, offset = 0;
        long size = 0;
        char from[MSG_NAME_MAX + 1] = "";
        if (sscanf(line + 5, "%d %ld %16s %n", &id, &size, from, &offset) >= 3 && offset > 0) {
            const char *name = line + 5 + offset;
            add_file_row(id, size, from, name);
            char *size_text = human_size(size);
            char *text = g_strdup_printf("파일을 올렸습니다: %s (%s)", name, size_text);
            append_log("file", from, text);
            g_free(text);
            g_free(size_text);
        }
    } else if (g_str_has_prefix(line, "OK LOGIN ")) {
        g_free(A.me);
        A.me = g_strdup(line + 9);
        char *title = g_strdup_printf("Lab3 Messenger — %s", A.me);
        gtk_window_set_title(A.window, title);
        g_free(title);
        gtk_text_buffer_set_text(A.log, "", 0);
        gtk_editable_set_text(A.password, "");
        gtk_stack_set_visible_child_name(A.stack, "chat");
        gtk_widget_grab_focus(GTK_WIDGET(A.message));
    } else if (g_str_has_prefix(line, "OK REGISTER ")) {
        char *text = g_strdup_printf("'%s' 가입 완료. 로그인하세요.", line + 12);
        set_login_status(text, FALSE);
        g_free(text);
    } else if (g_str_has_prefix(line, "OK SEND ")) {
        append_log("info", NULL, "파일을 올렸습니다.");
    } else if (g_str_has_prefix(line, "ERR ")) {
        f = g_strsplit(line + 4, " ", 2);
        const char *reason = f[0] && f[1] ? f[1] : line + 4;
        if (A.me == NULL) {
            set_login_status(reason, TRUE);
        } else {
            char *text = g_strdup_printf("오류 (%s): %s", f[0] ? f[0] : "?", reason);
            append_log("error", NULL, text);
            g_free(text);
        }
        g_strfreev(f);
    }
}

static gboolean handle_event(gpointer data)
{
    event_t *ev = data;
    char *line = ev->line;

    if (A.shutting_down || ev->generation != A.generation || A.fd < 0) {
        g_free(line);
        g_free(ev);
        return G_SOURCE_REMOVE;
    }
    if (line[0] != '#') {
        handle_server_line(line);
    } else if (g_str_has_prefix(line, "#DISCONNECTED")) {
        gboolean was_logged_in = A.me != NULL;
        disconnect();
        gtk_stack_set_visible_child_name(A.stack, "login");
        gtk_window_set_title(A.window, "Lab3 Messenger");
        if (was_logged_in)
            set_login_status("서버와의 연결이 끊어졌습니다.", TRUE);
    } else if (g_str_has_prefix(line, "#DOWNLOADED ")) {
        char *text = g_strdup_printf("저장했습니다: %s", line + 12);
        append_log("info", NULL, text);
        g_free(text);
    } else if (g_str_has_prefix(line, "#UPLOADING ")) {
        char *text = g_strdup_printf("올리는 중: %s", line + 11);
        append_log("info", NULL, text);
        g_free(text);
    } else if (g_str_has_prefix(line, "#ERROR ")) {
        append_log("error", NULL, line + 7);
    }
    g_free(line);
    g_free(ev);
    return G_SOURCE_REMOVE;
}

static gboolean ensure_connected(void)
{
    const char *host = gtk_editable_get_text(A.host);
    const char *port = gtk_editable_get_text(A.port);

    if (A.fd >= 0)
        return TRUE;
    set_login_status("연결 중…", FALSE);
    A.fd = tcp_connect(host, port);
    if (A.fd < 0) {
        char *text = g_strdup_printf("%s:%s에 연결할 수 없습니다: %s", host, port, g_strerror(errno));
        set_login_status(text, TRUE);
        g_free(text);
        return FALSE;
    }
    fcntl(A.fd, F_SETFD, FD_CLOEXEC);
    A.jobs = g_async_queue_new();
    A.generation++;
    A.reader = g_thread_new("reader", reader_main, GINT_TO_POINTER(A.generation));
    A.writer = g_thread_new("writer", writer_main, GINT_TO_POINTER(A.generation));
    return TRUE;
}

static void disconnect(void)
{
    if (A.fd < 0)
        return;
    shutdown(A.fd, SHUT_RDWR);
    queue_job(JOB_STOP, NULL);
    g_thread_join(A.writer);
    g_thread_join(A.reader);
    close(A.fd);
    A.fd = -1;
    A.reader = A.writer = NULL;
    g_async_queue_unref(A.jobs);
    A.jobs = NULL;
    g_mutex_lock(&A.downloads_lock);
    g_hash_table_remove_all(A.downloads);
    g_mutex_unlock(&A.downloads_lock);
    g_clear_pointer(&A.me, g_free);
    g_clear_pointer(&A.room, g_free);
}

static void on_login_or_register(GtkButton *button, gpointer data)
{
    gboolean is_register = GPOINTER_TO_INT(data);
    const char *user = gtk_editable_get_text(A.user);
    const char *password = gtk_editable_get_text(A.password);

    (void)button;
    if (user[0] == '\0' || password[0] == '\0') {
        set_login_status("사용자 이름과 비밀번호를 입력하세요.", TRUE);
        return;
    }
    if (!ensure_connected())
        return;
    set_login_status(is_register ? "가입 요청 중…" : "로그인 중…", FALSE);
    send_command("%s %s %s", is_register ? "REGISTER" : "LOGIN", user, password);
}

static void on_send_message(GtkWidget *widget, gpointer data)
{
    const char *text = gtk_editable_get_text(A.message);

    (void)widget, (void)data;
    if (text[0] == '\0')
        return;
    send_command("MSG %s", text);
    gtk_editable_set_text(A.message, "");
}

static void on_create_room(GtkWidget *widget, gpointer data)
{
    const char *name = gtk_editable_get_text(A.new_room);

    (void)widget, (void)data;
    if (name[0] == '\0')
        return;
    send_command("CREATE %s", name);
    gtk_editable_set_text(A.new_room, "");
}

static void on_room_activated(GtkListBox *box, GtkListBoxRow *row, gpointer data)
{
    const char *room = g_object_get_data(G_OBJECT(gtk_list_box_row_get_child(row)), "room");

    (void)box, (void)data;
    if (room != NULL && g_strcmp0(room, A.room) != 0)
        send_command("JOIN %s", room);
}

static void on_upload_chosen(GObject *source, GAsyncResult *res, gpointer data)
{
    GFile *file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), res, NULL);
    char *path;

    (void)data;
    if (file == NULL)
        return;
    path = g_file_get_path(file);
    g_object_unref(file);
    if (path != NULL && A.fd >= 0)
        queue_job(JOB_FILE, path);
    else
        g_free(path);
}

static void on_send_file(GtkWidget *widget, gpointer data)
{
    GtkFileDialog *dialog = gtk_file_dialog_new();

    (void)widget, (void)data;
    gtk_file_dialog_set_title(dialog, "보낼 파일 선택");
    gtk_file_dialog_open(dialog, A.window, NULL, on_upload_chosen, NULL);
    g_object_unref(dialog);
}

static void on_logout(GtkWidget *widget, gpointer data)
{
    (void)widget, (void)data;
    disconnect();
    gtk_stack_set_visible_child_name(A.stack, "login");
    gtk_window_set_title(A.window, "Lab3 Messenger");
    set_login_status("로그아웃했습니다.", FALSE);
}

static gboolean on_close_request(GtkWindow *window, gpointer data)
{
    (void)window, (void)data;
    disconnect();
    A.shutting_down = TRUE;
    return FALSE;
}

static GtkEditable *labeled_entry(GtkGrid *grid, int row, const char *label_text, const char *value,
                  gboolean password)
{
    GtkWidget *label = gtk_label_new(label_text);
    GtkWidget *entry = password ? gtk_password_entry_new() : gtk_entry_new();

    gtk_label_set_xalign(GTK_LABEL(label), 1);
    gtk_widget_set_hexpand(entry, TRUE);
    gtk_editable_set_text(GTK_EDITABLE(entry), value);
    if (password)
        gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(entry), TRUE);
    gtk_accessible_update_property(GTK_ACCESSIBLE(entry), GTK_ACCESSIBLE_PROPERTY_LABEL, label_text, -1);
    gtk_grid_attach(grid, label, 0, row, 1, 1);
    gtk_grid_attach(grid, entry, 1, row, 1, 1);
    return GTK_EDITABLE(entry);
}

static GtkWidget *build_login_page(const char *host, const char *port)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    GtkWidget *title = gtk_label_new("Lab3 Messenger");
    GtkWidget *grid = gtk_grid_new();
    GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *status = gtk_label_new("서버에 로그인하거나 새 사용자로 가입하세요.");

    gtk_widget_set_halign(box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
    gtk_widget_set_size_request(box, 360, -1);
    gtk_widget_add_css_class(title, "title-1");
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
    A.host = labeled_entry(GTK_GRID(grid), 0, "서버", host, FALSE);
    A.port = labeled_entry(GTK_GRID(grid), 1, "포트", port, FALSE);
    A.user = labeled_entry(GTK_GRID(grid), 2, "사용자", "", FALSE);
    A.password = labeled_entry(GTK_GRID(grid), 3, "비밀번호", "", TRUE);
    g_signal_connect(A.password, "activate", G_CALLBACK(on_login_or_register), GINT_TO_POINTER(FALSE));

    A.login_button = gtk_button_new_with_label("로그인");
    gtk_widget_add_css_class(A.login_button, "suggested-action");
    A.register_button = gtk_button_new_with_label("회원가입");
    g_signal_connect(A.login_button, "clicked", G_CALLBACK(on_login_or_register), GINT_TO_POINTER(FALSE));
    g_signal_connect(A.register_button, "clicked", G_CALLBACK(on_login_or_register), GINT_TO_POINTER(TRUE));
    gtk_widget_set_hexpand(A.login_button, TRUE);
    gtk_widget_set_hexpand(A.register_button, TRUE);
    gtk_box_append(GTK_BOX(buttons), A.register_button);
    gtk_box_append(GTK_BOX(buttons), A.login_button);

    A.login_status = GTK_LABEL(status);
    gtk_label_set_wrap(A.login_status, TRUE);
    gtk_box_append(GTK_BOX(box), title);
    gtk_box_append(GTK_BOX(box), grid);
    gtk_box_append(GTK_BOX(box), buttons);
    gtk_box_append(GTK_BOX(box), status);
    return box;
}

static GtkWidget *section_label(const char *text)
{
    GtkWidget *label = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_widget_add_css_class(label, "heading");
    return label;
}

static GtkWidget *scrolled(GtkWidget *child, int min_height)
{
    GtkWidget *sw = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), child);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(sw, -1, min_height);
    return sw;
}

static GtkWidget *build_chat_page(void)
{
    GtkWidget *paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    GtkWidget *side = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *main = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *row, *button, *w;

    gtk_widget_set_margin_top(side, 10);
    gtk_widget_set_margin_bottom(side, 10);
    gtk_widget_set_margin_start(side, 10);
    gtk_widget_set_margin_end(side, 6);
    gtk_box_append(GTK_BOX(side), section_label("채팅방 (눌러서 이동)"));
    w = gtk_list_box_new();
    A.rooms = GTK_LIST_BOX(w);
    gtk_list_box_set_activate_on_single_click(A.rooms, TRUE);
    g_signal_connect(w, "row-activated", G_CALLBACK(on_room_activated), NULL);
    gtk_widget_add_css_class(w, "boxed-list");
    gtk_box_append(GTK_BOX(side), scrolled(w, 140));

    row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    w = gtk_entry_new();
    A.new_room = GTK_EDITABLE(w);
    gtk_entry_set_placeholder_text(GTK_ENTRY(w), "새 방 이름");
    gtk_accessible_update_property(GTK_ACCESSIBLE(w), GTK_ACCESSIBLE_PROPERTY_LABEL, "새 방 이름", -1);
    gtk_widget_set_hexpand(w, TRUE);
    g_signal_connect(w, "activate", G_CALLBACK(on_create_room), NULL);
    button = gtk_button_new_with_label("만들기");
    g_signal_connect(button, "clicked", G_CALLBACK(on_create_room), NULL);
    gtk_box_append(GTK_BOX(row), w);
    gtk_box_append(GTK_BOX(row), button);
    gtk_box_append(GTK_BOX(side), row);

    gtk_box_append(GTK_BOX(side), section_label("참여자"));
    w = gtk_list_box_new();
    A.users = GTK_LIST_BOX(w);
    gtk_list_box_set_selection_mode(A.users, GTK_SELECTION_NONE);
    gtk_box_append(GTK_BOX(side), scrolled(w, 120));
    gtk_widget_set_vexpand(gtk_widget_get_parent(w), TRUE);

    button = gtk_button_new_with_label("로그아웃");
    g_signal_connect(button, "clicked", G_CALLBACK(on_logout), NULL);
    gtk_box_append(GTK_BOX(side), button);

    gtk_widget_set_margin_top(main, 10);
    gtk_widget_set_margin_bottom(main, 10);
    gtk_widget_set_margin_start(main, 6);
    gtk_widget_set_margin_end(main, 10);
    w = gtk_label_new("#");
    A.room_title = GTK_LABEL(w);
    gtk_label_set_xalign(A.room_title, 0);
    gtk_widget_add_css_class(w, "title-3");
    gtk_box_append(GTK_BOX(main), w);

    w = gtk_text_view_new();
    A.log_view = GTK_TEXT_VIEW(w);
    A.log = gtk_text_view_get_buffer(A.log_view);
    gtk_text_view_set_editable(A.log_view, FALSE);
    gtk_text_view_set_cursor_visible(A.log_view, FALSE);
    gtk_text_view_set_wrap_mode(A.log_view, GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(A.log_view, 6);
    gtk_text_view_set_top_margin(A.log_view, 4);
    gtk_text_buffer_create_tag(A.log, "time", "foreground", "#888888", NULL);
    gtk_text_buffer_create_tag(A.log, "name", "weight", PANGO_WEIGHT_BOLD, "foreground", "#1a5fb4", NULL);
    gtk_text_buffer_create_tag(A.log, "me", "weight", PANGO_WEIGHT_BOLD, "foreground", "#26a269", NULL);
    gtk_text_buffer_create_tag(A.log, "text", NULL);
    gtk_text_buffer_create_tag(A.log, "info", "foreground", "#777777", "style", PANGO_STYLE_ITALIC, NULL);
    gtk_text_buffer_create_tag(A.log, "file", "foreground", "#9141ac", NULL);
    gtk_text_buffer_create_tag(A.log, "error", "foreground", "#c01c28", NULL);
    GtkWidget *log_scroll = scrolled(w, 200);
    gtk_widget_set_vexpand(log_scroll, TRUE);
    gtk_widget_add_css_class(log_scroll, "frame");
    gtk_box_append(GTK_BOX(main), log_scroll);

    gtk_box_append(GTK_BOX(main), section_label("이 방의 파일"));
    w = gtk_list_box_new();
    A.files = GTK_LIST_BOX(w);
    gtk_list_box_set_selection_mode(A.files, GTK_SELECTION_NONE);
    GtkWidget *files_scroll = scrolled(w, 90);
    gtk_widget_add_css_class(files_scroll, "frame");
    gtk_box_append(GTK_BOX(main), files_scroll);

    row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    w = gtk_entry_new();
    A.message = GTK_EDITABLE(w);
    gtk_entry_set_placeholder_text(GTK_ENTRY(w), "메시지 입력 후 Enter");
    gtk_accessible_update_property(GTK_ACCESSIBLE(w), GTK_ACCESSIBLE_PROPERTY_LABEL, "메시지", -1);
    gtk_widget_set_hexpand(w, TRUE);
    g_signal_connect(w, "activate", G_CALLBACK(on_send_message), NULL);
    gtk_box_append(GTK_BOX(row), w);
    button = gtk_button_new_with_label("보내기");
    gtk_widget_add_css_class(button, "suggested-action");
    g_signal_connect(button, "clicked", G_CALLBACK(on_send_message), NULL);
    gtk_box_append(GTK_BOX(row), button);
    button = gtk_button_new_with_label("파일 보내기…");
    g_signal_connect(button, "clicked", G_CALLBACK(on_send_file), NULL);
    gtk_box_append(GTK_BOX(row), button);
    gtk_box_append(GTK_BOX(main), row);

    gtk_paned_set_start_child(GTK_PANED(paned), side);
    gtk_paned_set_end_child(GTK_PANED(paned), main);
    gtk_paned_set_resize_start_child(GTK_PANED(paned), FALSE);
    gtk_paned_set_shrink_start_child(GTK_PANED(paned), FALSE);
    gtk_paned_set_position(GTK_PANED(paned), 230);
    return paned;
}

static void activate(GtkApplication *app, gpointer data)
{
    char **argv = data;
    GtkWidget *window = gtk_application_window_new(app);
    GtkWidget *stack = gtk_stack_new();
    GtkCssProvider *css = gtk_css_provider_new();

    A.app = app;
    A.window = GTK_WINDOW(window);
    A.stack = GTK_STACK(stack);
    gtk_window_set_title(A.window, "Lab3 Messenger");
    gtk_window_set_default_size(A.window, 860, 600);
    gtk_css_provider_load_from_string(css, ".error { color: #c01c28; }");
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
                           GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    gtk_stack_set_transition_type(A.stack, GTK_STACK_TRANSITION_TYPE_CROSSFADE);
    gtk_stack_add_named(A.stack, build_login_page(argv[0], argv[1]), "login");
    gtk_stack_add_named(A.stack, build_chat_page(), "chat");
    gtk_window_set_child(A.window, stack);
    g_signal_connect(window, "close-request", G_CALLBACK(on_close_request), NULL);
    gtk_window_present(A.window);
    gtk_widget_grab_focus(GTK_WIDGET(A.user));
}

int main(int argc, char *argv[])
{
    char *conn[2] = { argc > 1 ? argv[1] : "127.0.0.1", argc > 2 ? argv[2] : MSG_DEFAULT_PORT };
    GtkApplication *app = gtk_application_new("org.lab3.Messenger", G_APPLICATION_NON_UNIQUE);
    int status;

    g_mutex_init(&A.downloads_lock);
    A.downloads = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
    g_signal_connect(app, "activate", G_CALLBACK(activate), conn);
    status = g_application_run(G_APPLICATION(app), 1, argv);
    disconnect();
    g_hash_table_destroy(A.downloads);
    g_mutex_clear(&A.downloads_lock);
    g_object_unref(app);
    return status;
}
