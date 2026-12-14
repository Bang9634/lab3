#include <gtk/gtk.h>

typedef enum { AFTER_NOTHING, AFTER_NEW, AFTER_OPEN, AFTER_QUIT } after_t;

typedef struct {
    GtkApplication *app;
    GtkWindow *window;
    GtkTextBuffer *buffer;
    GtkLabel *status;
    GFile *file;
    after_t after_save;
    gboolean closing;
} editor_t;

static editor_t editor;

static void perform(after_t action);
static void save_document(after_t then);

static void update_title(void)
{
    char *name = editor.file ? g_file_get_basename(editor.file) : g_strdup("제목 없음");
    char *title = g_strdup_printf("%s%s — Lab3 Editor", gtk_text_buffer_get_modified(editor.buffer) ? "*" : "",
                      name);
    gtk_window_set_title(editor.window, title);
    g_free(title);
    g_free(name);
}

static void update_status(void)
{
    GtkTextIter iter;
    char *text;

    gtk_text_buffer_get_iter_at_mark(editor.buffer, &iter, gtk_text_buffer_get_insert(editor.buffer));
    text = g_strdup_printf("줄 %d, 열 %d  |  %d자  |  %s", gtk_text_iter_get_line(&iter) + 1,
                   gtk_text_iter_get_line_offset(&iter) + 1,
                   gtk_text_buffer_get_char_count(editor.buffer),
                   editor.file ? g_file_peek_path(editor.file) : "저장되지 않은 새 문서");
    gtk_label_set_text(editor.status, text);
    g_free(text);
}

static void on_mark_set(GtkTextBuffer *buffer, GtkTextIter *iter, GtkTextMark *mark, gpointer data)
{
    (void)buffer, (void)iter, (void)data;
    if (mark == gtk_text_buffer_get_insert(editor.buffer))
        update_status();
}

static void show_error(const char *message, const GError *error)
{
    GtkAlertDialog *dialog = gtk_alert_dialog_new("%s", message);
    if (error != NULL)
        gtk_alert_dialog_set_detail(dialog, error->message);
    gtk_alert_dialog_show(dialog, editor.window);
    g_object_unref(dialog);
}

static void set_file(GFile *file)
{
    g_set_object(&editor.file, file);
    update_title();
    update_status();
}

static gboolean load_file(GFile *file)
{
    char *contents = NULL;
    gsize length = 0;
    GError *error = NULL;
    GtkTextIter start;

    if (!g_file_load_contents(file, NULL, &contents, &length, NULL, &error)) {
        show_error("파일을 열 수 없습니다.", error);
        g_error_free(error);
        return FALSE;
    }
    if (!g_utf8_validate_len(contents, length, NULL)) {
        show_error("UTF-8 텍스트 파일이 아닙니다.", NULL);
        g_free(contents);
        return FALSE;
    }
    gtk_text_buffer_begin_irreversible_action(editor.buffer);
    gtk_text_buffer_set_text(editor.buffer, contents, (int)length);
    gtk_text_buffer_end_irreversible_action(editor.buffer);
    g_free(contents);
    gtk_text_buffer_get_start_iter(editor.buffer, &start);
    gtk_text_buffer_place_cursor(editor.buffer, &start);
    gtk_text_buffer_set_modified(editor.buffer, FALSE);
    set_file(file);
    return TRUE;
}

static gboolean write_file(GFile *file)
{
    GtkTextIter start, end;
    GError *error = NULL;
    char *text;
    gboolean ok;

    gtk_text_buffer_get_bounds(editor.buffer, &start, &end);
    text = gtk_text_buffer_get_text(editor.buffer, &start, &end, TRUE);
    ok = g_file_replace_contents(file, text, strlen(text), NULL, FALSE, G_FILE_CREATE_NONE, NULL, NULL,
                     &error);
    g_free(text);
    if (!ok) {
        show_error("파일을 저장할 수 없습니다.", error);
        g_error_free(error);
        return FALSE;
    }
    gtk_text_buffer_set_modified(editor.buffer, FALSE);
    set_file(file);
    return TRUE;
}

static void on_open_chosen(GObject *source, GAsyncResult *res, gpointer data)
{
    GFile *file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), res, NULL);

    (void)data;
    if (file != NULL) {
        load_file(file);
        g_object_unref(file);
    }
}

static void choose_file_to_open(void)
{
    GtkFileDialog *dialog = gtk_file_dialog_new();
    GtkFileFilter *text_filter = gtk_file_filter_new(), *all_filter = gtk_file_filter_new();
    GListStore *filters = g_list_store_new(GTK_TYPE_FILE_FILTER);

    gtk_file_filter_set_name(text_filter, "텍스트 파일");
    gtk_file_filter_add_mime_type(text_filter, "text/*");
    gtk_file_filter_set_name(all_filter, "모든 파일");
    gtk_file_filter_add_pattern(all_filter, "*");
    g_list_store_append(filters, text_filter);
    g_list_store_append(filters, all_filter);
    gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
    gtk_file_dialog_set_title(dialog, "파일 열기");
    gtk_file_dialog_open(dialog, editor.window, NULL, on_open_chosen, NULL);
    g_object_unref(filters);
    g_object_unref(text_filter);
    g_object_unref(all_filter);
    g_object_unref(dialog);
}

static void on_save_chosen(GObject *source, GAsyncResult *res, gpointer data)
{
    GFile *file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), res, NULL);
    after_t then = (after_t)GPOINTER_TO_INT(data);

    if (file == NULL)
        return;
    if (write_file(file))
        perform(then);
    g_object_unref(file);
}

static void choose_file_to_save(after_t then)
{
    GtkFileDialog *dialog = gtk_file_dialog_new();

    gtk_file_dialog_set_title(dialog, "다른 이름으로 저장");
    if (editor.file != NULL)
        gtk_file_dialog_set_initial_file(dialog, editor.file);
    else
        gtk_file_dialog_set_initial_name(dialog, "untitled.txt");
    gtk_file_dialog_save(dialog, editor.window, NULL, on_save_chosen, GINT_TO_POINTER(then));
    g_object_unref(dialog);
}

static void save_document(after_t then)
{
    if (editor.file == NULL)
        choose_file_to_save(then);
    else if (write_file(editor.file))
        perform(then);
}

static void on_confirm_answer(GObject *source, GAsyncResult *res, gpointer data)
{
    after_t action = (after_t)GPOINTER_TO_INT(data);
    int button = gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), res, NULL);

    if (button == 0)
        perform(action);
    else if (button == 2)
        save_document(action);
}

static void request(after_t action)
{
    GtkAlertDialog *dialog;
    const char *buttons[] = { "저장 안 함", "취소", "저장", NULL };
    char *name;

    if (!gtk_text_buffer_get_modified(editor.buffer)) {
        perform(action);
        return;
    }
    name = editor.file ? g_file_get_basename(editor.file) : g_strdup("제목 없음");
    dialog = gtk_alert_dialog_new("'%s'의 변경 내용을 저장할까요?", name);
    gtk_alert_dialog_set_detail(dialog, "저장하지 않으면 변경 내용이 사라집니다.");
    gtk_alert_dialog_set_buttons(dialog, buttons);
    gtk_alert_dialog_set_cancel_button(dialog, 1);
    gtk_alert_dialog_set_default_button(dialog, 2);
    gtk_alert_dialog_choose(dialog, editor.window, NULL, on_confirm_answer, GINT_TO_POINTER(action));
    g_object_unref(dialog);
    g_free(name);
}

static void perform(after_t action)
{
    switch (action) {
    case AFTER_NEW:
        gtk_text_buffer_begin_irreversible_action(editor.buffer);
        gtk_text_buffer_set_text(editor.buffer, "", 0);
        gtk_text_buffer_end_irreversible_action(editor.buffer);
        gtk_text_buffer_set_modified(editor.buffer, FALSE);
        set_file(NULL);
        break;
    case AFTER_OPEN:
        choose_file_to_open();
        break;
    case AFTER_QUIT:
        editor.closing = TRUE;
        gtk_window_destroy(editor.window);
        break;
    case AFTER_NOTHING:
        break;
    }
}

static void act_new(GSimpleAction *a, GVariant *p, gpointer d) { (void)a, (void)p, (void)d; request(AFTER_NEW); }
static void act_open(GSimpleAction *a, GVariant *p, gpointer d) { (void)a, (void)p, (void)d; request(AFTER_OPEN); }
static void act_save(GSimpleAction *a, GVariant *p, gpointer d) { (void)a, (void)p, (void)d; save_document(AFTER_NOTHING); }
static void act_save_as(GSimpleAction *a, GVariant *p, gpointer d) { (void)a, (void)p, (void)d; choose_file_to_save(AFTER_NOTHING); }
static void act_quit(GSimpleAction *a, GVariant *p, gpointer d) { (void)a, (void)p, (void)d; request(AFTER_QUIT); }

static void act_wrap(GSimpleAction *action, GVariant *state, gpointer view)
{
    gboolean wrap = g_variant_get_boolean(state);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), wrap ? GTK_WRAP_WORD_CHAR : GTK_WRAP_NONE);
    g_simple_action_set_state(action, state);
}

static gboolean on_close_request(GtkWindow *window, gpointer data)
{
    (void)window, (void)data;
    if (editor.closing)
        return FALSE;
    request(AFTER_QUIT);
    return TRUE;
}

static void on_changed(GtkTextBuffer *buffer, gpointer data)
{
    (void)buffer, (void)data;
    update_status();
}

static void on_modified_changed(GtkTextBuffer *buffer, gpointer data)
{
    (void)buffer, (void)data;
    update_title();
}

static GMenuModel *build_menu(void)
{
    GMenu *bar = g_menu_new(), *file = g_menu_new(), *view = g_menu_new();
    GMenu *file_section = g_menu_new(), *quit_section = g_menu_new();

    g_menu_append(file_section, "새 파일", "app.new");
    g_menu_append(file_section, "열기…", "app.open");
    g_menu_append(file_section, "저장", "app.save");
    g_menu_append(file_section, "다른 이름으로 저장…", "app.save-as");
    g_menu_append(quit_section, "끝내기", "app.quit");
    g_menu_append_section(file, NULL, G_MENU_MODEL(file_section));
    g_menu_append_section(file, NULL, G_MENU_MODEL(quit_section));
    g_menu_append(view, "자동 줄 바꿈", "win.wrap");
    g_menu_append_submenu(bar, "파일", G_MENU_MODEL(file));
    g_menu_append_submenu(bar, "보기", G_MENU_MODEL(view));
    g_object_unref(file_section);
    g_object_unref(quit_section);
    g_object_unref(file);
    g_object_unref(view);
    return G_MENU_MODEL(bar);
}

static void startup(GApplication *app, gpointer data)
{
    static const GActionEntry entries[] = {
        { .name = "new", .activate = act_new },
        { .name = "open", .activate = act_open },
        { .name = "save", .activate = act_save },
        { .name = "save-as", .activate = act_save_as },
        { .name = "quit", .activate = act_quit },
    };
    static const struct { const char *action, *accels[3]; } shortcuts[] = {
        { "app.new", { "<Control>n", NULL } },
        { "app.open", { "<Control>o", NULL } },
        { "app.save", { "<Control>s", NULL } },
        { "app.save-as", { "<Control><Shift>s", NULL } },
        { "app.quit", { "<Control>q", NULL } },
    };
    GMenuModel *menu = build_menu();

    (void)data;
    g_action_map_add_action_entries(G_ACTION_MAP(app), entries, G_N_ELEMENTS(entries), NULL);
    for (size_t i = 0; i < G_N_ELEMENTS(shortcuts); i++)
        gtk_application_set_accels_for_action(GTK_APPLICATION(app), shortcuts[i].action,
                              shortcuts[i].accels);
    gtk_application_set_menubar(GTK_APPLICATION(app), menu);
    g_object_unref(menu);
}

static void create_window(GtkApplication *app)
{
    GtkWidget *window, *box, *scroller, *view, *status;
    GSimpleAction *wrap;

    if (editor.window != NULL)
        return;
    editor.app = app;
    window = gtk_application_window_new(app);
    editor.window = GTK_WINDOW(window);
    gtk_application_window_set_show_menubar(GTK_APPLICATION_WINDOW(window), TRUE);
    gtk_window_set_default_size(editor.window, 720, 520);
    g_signal_connect(window, "close-request", G_CALLBACK(on_close_request), NULL);

    box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    scroller = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(scroller, TRUE);
    view = gtk_text_view_new();
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(view), TRUE);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(view), 8);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(view), 6);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), view);
    status = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(status), 0);
    gtk_label_set_ellipsize(GTK_LABEL(status), PANGO_ELLIPSIZE_START);
    gtk_widget_set_margin_start(status, 8);
    gtk_widget_set_margin_end(status, 8);
    gtk_widget_set_margin_top(status, 4);
    gtk_widget_set_margin_bottom(status, 4);
    gtk_box_append(GTK_BOX(box), scroller);
    gtk_box_append(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    gtk_box_append(GTK_BOX(box), status);
    gtk_window_set_child(editor.window, box);

    wrap = g_simple_action_new_stateful("wrap", NULL, g_variant_new_boolean(FALSE));
    g_signal_connect(wrap, "change-state", G_CALLBACK(act_wrap), view);
    g_action_map_add_action(G_ACTION_MAP(window), G_ACTION(wrap));
    g_object_unref(wrap);

    editor.status = GTK_LABEL(status);
    editor.buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    gtk_text_buffer_set_enable_undo(editor.buffer, TRUE);
    g_signal_connect(editor.buffer, "modified-changed", G_CALLBACK(on_modified_changed), NULL);
    g_signal_connect(editor.buffer, "changed", G_CALLBACK(on_changed), NULL);
    g_signal_connect(editor.buffer, "mark-set", G_CALLBACK(on_mark_set), NULL);
    update_title();
    update_status();
    gtk_window_present(editor.window);
    gtk_widget_grab_focus(view);
}

static void activate(GtkApplication *app, gpointer data)
{
    (void)data;
    create_window(app);
}

static void open_files(GApplication *app, GFile **files, int n_files, const char *hint, gpointer data)
{
    (void)hint, (void)data;
    create_window(GTK_APPLICATION(app));
    if (n_files > 0) {
        if (g_file_query_exists(files[0], NULL)) {
            load_file(files[0]);
        } else {
            set_file(files[0]);
        }
    }
}

int main(int argc, char *argv[])
{
    GtkApplication *app = gtk_application_new("org.lab3.TextEditor",
                          G_APPLICATION_HANDLES_OPEN | G_APPLICATION_NON_UNIQUE);
    int status;

    g_signal_connect(app, "startup", G_CALLBACK(startup), NULL);
    g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
    g_signal_connect(app, "open", G_CALLBACK(open_files), NULL);
    status = g_application_run(G_APPLICATION(app), argc, argv);
    g_clear_object(&editor.file);
    g_object_unref(app);
    return status;
}
