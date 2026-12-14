#include <gtk/gtk.h>

typedef struct {
    GtkWidget *greeting;
    GtkWidget *entry;
    GtkWidget *counter;
    int clicks;
} demo_t;

static void on_greet(GtkWidget *widget, gpointer data)
{
    demo_t *d = data;
    const char *name = gtk_editable_get_text(GTK_EDITABLE(d->entry));
    char *text;

    (void)widget;
    if (name[0] == '\0')
        name = "GTK";
    text = g_strdup_printf("안녕하세요, %s님!", name);
    gtk_label_set_text(GTK_LABEL(d->greeting), text);
    g_print("clicked: greet -> %s\n", text);
    g_free(text);
}

static void on_count(GtkButton *button, gpointer data)
{
    demo_t *d = data;
    char *text = g_strdup_printf("클릭 %d회", ++d->clicks);

    gtk_button_set_label(button, text);
    g_print("clicked: counter = %d\n", d->clicks);
    g_free(text);
}

static void on_bold_toggled(GtkCheckButton *check, gpointer data)
{
    demo_t *d = data;
    gboolean active = gtk_check_button_get_active(check);

    if (active)
        gtk_widget_add_css_class(d->greeting, "highlight");
    else
        gtk_widget_remove_css_class(d->greeting, "highlight");
    g_print("toggled: highlight = %s\n", active ? "on" : "off");
}

static gboolean on_dark_switch(GtkSwitch *sw, gboolean state, gpointer data)
{
    (void)data;
    g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", state, NULL);
    gtk_switch_set_state(sw, state);
    g_print("switch: dark theme = %s\n", state ? "on" : "off");
    return TRUE;
}

static void on_dialog_answer(GObject *source, GAsyncResult *res, gpointer data)
{
    demo_t *d = data;
    GError *error = NULL;
    int index = gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), res, &error);
    const char *answer = index == 0 ? "예" : index == 1 ? "아니요" : "닫힘";

    if (error != NULL)
        g_clear_error(&error);
    char *text = g_strdup_printf("대화상자 응답: %s", answer);
    gtk_label_set_text(GTK_LABEL(d->greeting), text);
    g_print("dialog: %s\n", answer);
    g_free(text);
}

static void on_show_dialog(GtkWidget *button, gpointer data)
{
    GtkAlertDialog *dialog = gtk_alert_dialog_new("GTK4 대화상자");
    const char *buttons[] = { "예", "아니요", NULL };

    gtk_alert_dialog_set_detail(dialog, "GtkAlertDialog는 응답을 비동기 콜백으로 전달합니다.");
    gtk_alert_dialog_set_buttons(dialog, buttons);
    gtk_alert_dialog_set_default_button(dialog, 0);
    gtk_alert_dialog_set_cancel_button(dialog, 1);
    gtk_alert_dialog_choose(dialog, GTK_WINDOW(gtk_widget_get_root(button)), NULL,
                on_dialog_answer, data);
    g_object_unref(dialog);
}

static void on_quit(GtkWidget *widget, gpointer app)
{
    (void)widget;
    g_print("clicked: quit\n");
    g_application_quit(G_APPLICATION(app));
}

static void load_css(void)
{
    GtkCssProvider *provider = gtk_css_provider_new();

    gtk_css_provider_load_from_string(provider,
        ".title { font-size: 18pt; font-weight: bold; }"
        ".highlight { color: #c01c28; font-weight: bold; font-size: 14pt; }");
    gtk_style_context_add_provider_for_display(gdk_display_get_default(),
                           GTK_STYLE_PROVIDER(provider),
                           GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
}

static void activate(GtkApplication *app, gpointer data)
{
    demo_t *d = data;
    GtkWidget *window, *box, *title, *row, *button, *check, *sw, *label;

    load_css();
    window = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(window), "Lab3 GTK4 위젯 연습");
    gtk_window_set_default_size(GTK_WINDOW(window), 420, 360);

    box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_top(box, 16);
    gtk_widget_set_margin_bottom(box, 16);
    gtk_widget_set_margin_start(box, 16);
    gtk_widget_set_margin_end(box, 16);
    gtk_window_set_child(GTK_WINDOW(window), box);

    title = gtk_label_new("GTK4 Widgets");
    gtk_widget_add_css_class(title, "title");
    gtk_box_append(GTK_BOX(box), title);

    d->greeting = gtk_label_new("이름을 입력하고 인사하기를 누르세요.");
    gtk_box_append(GTK_BOX(box), d->greeting);

    row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    d->entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(d->entry), "이름");
    gtk_widget_set_hexpand(d->entry, TRUE);
    g_signal_connect(d->entry, "activate", G_CALLBACK(on_greet), d);
    button = gtk_button_new_with_label("인사하기");
    g_signal_connect(button, "clicked", G_CALLBACK(on_greet), d);
    gtk_box_append(GTK_BOX(row), d->entry);
    gtk_box_append(GTK_BOX(row), button);
    gtk_box_append(GTK_BOX(box), row);

    d->counter = gtk_button_new_with_label("클릭 0회");
    g_signal_connect(d->counter, "clicked", G_CALLBACK(on_count), d);
    gtk_box_append(GTK_BOX(box), d->counter);

    check = gtk_check_button_new_with_label("결과 강조 (CSS 클래스)");
    g_signal_connect(check, "toggled", G_CALLBACK(on_bold_toggled), d);
    gtk_box_append(GTK_BOX(box), check);

    row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    label = gtk_label_new("어두운 테마");
    gtk_widget_set_hexpand(label, TRUE);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    sw = gtk_switch_new();
    g_signal_connect(sw, "state-set", G_CALLBACK(on_dark_switch), NULL);
    gtk_box_append(GTK_BOX(row), label);
    gtk_box_append(GTK_BOX(row), sw);
    gtk_box_append(GTK_BOX(box), row);

    button = gtk_button_new_with_label("대화상자 열기");
    g_signal_connect(button, "clicked", G_CALLBACK(on_show_dialog), d);
    gtk_box_append(GTK_BOX(box), button);

    button = gtk_button_new_with_label("종료");
    g_signal_connect(button, "clicked", G_CALLBACK(on_quit), app);
    gtk_box_append(GTK_BOX(box), button);

    gtk_window_present(GTK_WINDOW(window));
}

int main(int argc, char *argv[])
{
    demo_t demo = { 0 };
    GtkApplication *app = gtk_application_new("org.lab3.GtkDemo", G_APPLICATION_DEFAULT_FLAGS);
    int status;

    g_signal_connect(app, "activate", G_CALLBACK(activate), &demo);
    status = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return status;
}
