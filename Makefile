CC = gcc
CFLAGS = -std=c17 -Wall -Wextra -Wpedantic -O2 -g
CPPFLAGS = -D_GNU_SOURCE
PKG_CONFIG = pkg-config
GUI_CFLAGS = $(filter-out -Wpedantic,$(CFLAGS))
GTK_CFLAGS = $$($(PKG_CONFIG) --cflags gtk4)
GTK_LIBS = $$($(PKG_CONFIG) --libs gtk4)

THREAD_PROGRAMS = thread_demo bounded_buffer hello_turn
SOCKET_PROGRAMS = tcp_echo_server tcp_echo_client udp_echo_server udp_echo_client \
		  chat_server chat_client web_server
GUI_PROGRAMS = gtk_demo text_editor
TEAM_PROGRAMS = messenger_server messenger_gui
PROGRAMS = $(THREAD_PROGRAMS) $(SOCKET_PROGRAMS) $(GUI_PROGRAMS) $(TEAM_PROGRAMS)
CGI = www/cgi-bin/form.cgi

.PHONY: all thread socket gui team clean
all: $(addprefix bin/,$(PROGRAMS)) $(CGI)
thread: $(addprefix bin/,$(THREAD_PROGRAMS))
socket: $(addprefix bin/,$(SOCKET_PROGRAMS)) $(CGI)
gui: $(addprefix bin/,$(GUI_PROGRAMS))
team: $(addprefix bin/,$(TEAM_PROGRAMS))

bin:
	mkdir -p $@

$(addprefix bin/,$(THREAD_PROGRAMS)): bin/%: src/%.c | bin
	$(CC) $(CPPFLAGS) $(CFLAGS) -pthread $< -o $@

NET_PROGRAMS = tcp_echo_server tcp_echo_client chat_server chat_client web_server messenger_server
$(addprefix bin/,$(NET_PROGRAMS)): bin/%: src/%.c src/net.c src/net.h | bin
	$(CC) $(CPPFLAGS) $(CFLAGS) -pthread $< src/net.c $(LDLIBS) -o $@

bin/udp_echo_server bin/udp_echo_client: bin/%: src/%.c | bin
	$(CC) $(CPPFLAGS) $(CFLAGS) $< -o $@

bin/messenger_server: src/messenger.h
bin/messenger_server: LDLIBS += -lcrypt

$(CGI): src/cgi_form.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $< -o $@

bin/gtk_demo bin/text_editor: bin/%: src/%.c | bin
	$(CC) $(CPPFLAGS) $(GUI_CFLAGS) $(GTK_CFLAGS) $< $(GTK_LIBS) -o $@

bin/messenger_gui: src/messenger_gui.c src/messenger.h src/net.c src/net.h | bin
	$(CC) $(CPPFLAGS) $(GUI_CFLAGS) $(GTK_CFLAGS) src/messenger_gui.c src/net.c $(GTK_LIBS) -o $@

clean:
	rm -rf bin $(CGI)
