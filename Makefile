CC ?= cc
CFLAGS ?= -O2
override CFLAGS += -std=c11 -D_GNU_SOURCE -Wall -Wextra -Ithird_party $(shell pkg-config --cflags libdrm freetype2 wayland-server)
override LDLIBS += $(shell pkg-config --libs libdrm freetype2 wayland-server) -lm
WAYLAND_SCANNER ?= wayland-scanner

B := build
CORE := fb pngw display display_kms surface mm touch loop timelog logbuf prio repaint mixer volkeys powerkey audio orient
UI := zones font kbd icon ui_bar ui_home ui_shell applist appwatch recent ui_vol volume metakey ui_note ui_toast ui_load battery ui_wifi
WL := cgroup sleep wifi chime wl_server wl_dmabuf wl_keymap wl_app wl_launch power wake ctl xdg-shell-protocol xdg-decoration-unstable-v1-protocol xdg-activation-v1-protocol linux-dmabuf-v1-protocol text-input-unstable-v3-protocol viewporter-protocol
CORE_O := $(CORE:%=$(B)/%.o)
UI_O := $(UI:%=$(B)/%.o)
WL_O := $(WL:%=$(B)/%.o)
PROTOS := xdg-shell xdg-decoration-unstable-v1 xdg-activation-v1 linux-dmabuf-v1 text-input-unstable-v3 viewporter
GEN_H := $(PROTOS:%=$(B)/%-server-protocol.h) $(PROTOS:%=$(B)/%-client-protocol.h)

all: pekskal pkctl pkopen

pekskal: $(CORE_O) $(UI_O) $(WL_O) $(B)/main.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

# Kontrollsocketens klient: bara ctl.h (konstanterna), ingen länkning mot skalet.
pkctl: tools/pkctl.c src/ctl.h src/loop.h src/touch.h
	$(CC) $(CFLAGS) -Isrc -o $@ $<

# pkopen (och xdg-open) är pkctl under ett annat namn: 'open URL' till väckningssocketen.
pkopen: pkctl
	ln -sf pkctl $@

$(B)/test_core: $(CORE_O) $(B)/test_core.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

$(B)/test_ui: $(CORE_O) $(UI_O) $(B)/test_ui.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

$(B)/test_vol: $(CORE_O) $(UI_O) $(B)/test_vol.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

$(B)/test_power: $(CORE_O) $(UI_O) $(WL_O) $(B)/test_power.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

# Klienten bor i en egen fil: server- och klienthuvudena för wayland krockar i samma fil.
$(B)/test_wl: $(CORE_O) $(UI_O) $(WL_O) $(B)/test_wl.o $(B)/test_wl_client.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS) $(shell pkg-config --libs wayland-client)

$(B)/test_ctl: $(CORE_O) $(UI_O) $(WL_O) $(B)/test_ctl.o $(B)/test_wl_client.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS) $(shell pkg-config --libs wayland-client)

# Mätbänken för en app i helskärm (make bench); ingår inte i make test.
$(B)/bench_scanout: $(CORE_O) $(UI_O) $(WL_O) $(B)/bench_scanout.o $(B)/test_wl_client.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS) $(shell pkg-config --libs wayland-client)

$(B)/bench_scanout.o: tests/bench_scanout.c src/*.h tests/*.h $(GEN_H) | $(B)
	$(CC) $(CFLAGS) -Isrc -I$(B) -c -o $@ $<

bench: $(B)/bench_scanout
	$(B)/bench_scanout

# Appen som test_wl startar via app-rutan.
$(B)/launch_client: tests/launch_client.c $(B)/xdg-shell-protocol.o $(B)/xdg-activation-v1-protocol.o $(GEN_H) | $(B)
	$(CC) $(CFLAGS) -I$(B) -o $@ $< $(B)/xdg-shell-protocol.o $(B)/xdg-activation-v1-protocol.o $(shell pkg-config --libs wayland-client)

$(B)/%-protocol.c: protocol/%.xml | $(B)
	$(WAYLAND_SCANNER) private-code $< $@
$(B)/%-server-protocol.h: protocol/%.xml | $(B)
	$(WAYLAND_SCANNER) server-header $< $@
$(B)/%-client-protocol.h: protocol/%.xml | $(B)
	$(WAYLAND_SCANNER) client-header $< $@

$(B)/%-protocol.o: $(B)/%-protocol.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/%.o: src/%.c src/*.h $(GEN_H) | $(B)
	$(CC) $(CFLAGS) -I$(B) -c -o $@ $<

$(B)/test_%.o: tests/test_%.c src/*.h tests/*.h $(GEN_H) | $(B)
	$(CC) $(CFLAGS) -Isrc -I$(B) -c -o $@ $<

$(B):
	mkdir -p $@

test: $(B)/test_core $(B)/test_ui $(B)/test_vol $(B)/test_power $(B)/test_wl $(B)/test_ctl $(B)/launch_client pkctl pkopen
	cd $(B) && ./test_core && ./test_ui && ./test_vol && ./test_power && ./test_wl && ./test_ctl
	@# pkctl utan skal: status 2 och en förklaring; fel användning: status 2.
	./pkctl -s $(B)/finns-inte state 2>/dev/null; test $$? = 2
	./pkctl 2>/dev/null; test $$? = 2
	@# pkopen: en länk, till väckningssocketen; utan skal status 2, utan länk eller med två status 2.
	./pkopen -s $(B)/finns-inte https://a.se 2>&1 | grep -q "$(B)/finns-inte"
	./pkopen -s $(B)/finns-inte https://a.se 2>/dev/null; test $$? = 2
	./pkopen 2>/dev/null; test $$? = 2
	./pkopen a b 2>/dev/null; test $$? = 2
	@echo "ok: pkctl, pkopen" 

clean:
	rm -rf $(B) pekskal pkctl pkopen

.PHONY: all test bench clean
