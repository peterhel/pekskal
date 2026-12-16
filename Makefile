CC ?= cc
CFLAGS ?= -O2
override CFLAGS += -std=c11 -D_GNU_SOURCE -Wall -Wextra $(shell pkg-config --cflags libdrm freetype2 wayland-server)
override LDLIBS += $(shell pkg-config --libs libdrm freetype2 wayland-server)
WAYLAND_SCANNER ?= wayland-scanner

B := build
CORE := fb display display_kms surface mm touch loop timelog
UI := zones font kbd ui_home ui_shell
WL := wl_server wl_keymap wl_app xdg-shell-protocol
CORE_O := $(CORE:%=$(B)/%.o)
UI_O := $(UI:%=$(B)/%.o)
WL_O := $(WL:%=$(B)/%.o)
GEN_H := $(B)/xdg-shell-server-protocol.h $(B)/xdg-shell-client-protocol.h

all: pekskal

pekskal: $(CORE_O) $(UI_O) $(WL_O) $(B)/main.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

$(B)/test_core: $(CORE_O) $(B)/test_core.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

$(B)/test_ui: $(CORE_O) $(UI_O) $(B)/test_ui.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

# Klienten bor i en egen fil: server- och klienthuvudena för wayland krockar i samma fil.
$(B)/test_wl: $(CORE_O) $(UI_O) $(WL_O) $(B)/test_wl.o $(B)/test_wl_client.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS) $(shell pkg-config --libs wayland-client)

$(B)/xdg-shell-protocol.c: protocol/xdg-shell.xml | $(B)
	$(WAYLAND_SCANNER) private-code $< $@
$(B)/xdg-shell-server-protocol.h: protocol/xdg-shell.xml | $(B)
	$(WAYLAND_SCANNER) server-header $< $@
$(B)/xdg-shell-client-protocol.h: protocol/xdg-shell.xml | $(B)
	$(WAYLAND_SCANNER) client-header $< $@

$(B)/xdg-shell-protocol.o: $(B)/xdg-shell-protocol.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/%.o: src/%.c src/*.h $(GEN_H) | $(B)
	$(CC) $(CFLAGS) -I$(B) -c -o $@ $<

$(B)/test_%.o: tests/test_%.c src/*.h tests/*.h $(GEN_H) | $(B)
	$(CC) $(CFLAGS) -Isrc -I$(B) -c -o $@ $<

$(B):
	mkdir -p $@

test: $(B)/test_core $(B)/test_ui $(B)/test_wl
	cd $(B) && ./test_core && ./test_ui && ./test_wl

clean:
	rm -rf $(B) pekskal

.PHONY: all test clean
