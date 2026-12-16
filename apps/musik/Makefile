CC ?= cc
CFLAGS ?= -O2
TOP := ../..
override CFLAGS += -std=c11 -D_GNU_SOURCE -Wall -Wextra -Isrc -I$(TOP)/src -Ithird_party/jsmn \
	$(shell pkg-config --cflags freetype2)
APP_CFLAGS := $(shell pkg-config --cflags wayland-client mpv libcurl)
# libmpv laddas med dlopen (player.c); bara dess headers behövs här.
APP_LIBS := $(shell pkg-config --libs wayland-client libcurl)
LDLIBS += $(shell pkg-config --libs freetype2) -lm
WAYLAND_SCANNER ?= wayland-scanner

B := build
# Från skalet, kompileras härifrån utan att ändras.
PK := fb font mm zones
# Det som går att testa på värden utan Wayland, mpv och curl.
CORE := list conf jf localdir gesture ui app
PK_O := $(PK:%=$(B)/pk_%.o)
CORE_O := $(CORE:%=$(B)/%.o)
APP_O := $(B)/http.o $(B)/player.o $(B)/main.o $(B)/xdg-shell-protocol.o

all: pkmusik

pkmusik: $(PK_O) $(CORE_O) $(APP_O)
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS) $(APP_LIBS)

$(B)/test_musik: $(PK_O) $(CORE_O) $(B)/test_musik.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

# Skalets Wayland-server, headless, för test_wl_musik (pkmusik som egen process mot den).
SRV := display display_kms surface touch timelog loop wl_server wl_keymap
SRV_O := $(SRV:%=$(B)/pk_%.o) $(B)/xdg-shell-protocol.o $(B)/xdg-decoration-unstable-v1-protocol.o
SRV_CFLAGS := $(shell pkg-config --cflags libdrm wayland-server)
SRV_LIBS := $(shell pkg-config --libs libdrm wayland-server)
SRV_H := $(B)/xdg-shell-server-protocol.h $(B)/xdg-decoration-unstable-v1-server-protocol.h

$(B)/test_wl_musik: $(SRV_O) $(B)/pk_fb.o $(B)/pk_mm.o $(B)/test_wl_musik.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS) $(SRV_LIBS)

# Hela skalet (app-rutan, applistan, wl_launch) för test_launch_musik.
SHELL_PK := fb display display_kms surface mm touch loop timelog logbuf prio repaint mixer volkeys \
	zones font kbd ui_home ui_shell applist ui_vol volume wl_server wl_keymap wl_app wl_launch
SHELL_O := $(SHELL_PK:%=$(B)/pk_%.o) $(B)/xdg-shell-protocol.o $(B)/xdg-decoration-unstable-v1-protocol.o

$(B)/test_launch_musik: $(SHELL_O) $(B)/test_launch_musik.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS) $(SRV_LIBS)

$(B)/test_launch_musik.o: tests/test_launch_musik.c $(TOP)/src/*.h | $(B)
	$(CC) $(CFLAGS) $(SRV_CFLAGS) -c -o $@ $<

$(B)/test_wl_musik.o: tests/test_wl_musik.c $(TOP)/src/*.h | $(B)
	$(CC) $(CFLAGS) $(SRV_CFLAGS) -c -o $@ $<

$(B)/pk_%.o: $(TOP)/src/%.c $(TOP)/src/*.h $(SRV_H) | $(B)
	$(CC) $(CFLAGS) $(SRV_CFLAGS) -I$(B) -c -o $@ $<

$(B)/main.o: src/main.c src/*.h $(B)/xdg-shell-client-protocol.h | $(B)
	$(CC) $(CFLAGS) $(APP_CFLAGS) -I$(B) -c -o $@ $<

$(B)/http.o $(B)/player.o: $(B)/%.o: src/%.c src/*.h | $(B)
	$(CC) $(CFLAGS) $(APP_CFLAGS) -c -o $@ $<

$(B)/%.o: src/%.c src/*.h third_party/jsmn/jsmn.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/test_http: $(B)/http.o $(B)/test_http.o
	$(CC) $(CFLAGS) -o $@ $^ $(shell pkg-config --libs libcurl)

$(B)/test_http.o: tests/test_http.c src/http.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/test_musik.o: tests/test_musik.c src/*.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/%-protocol.c: $(TOP)/protocol/%.xml | $(B)
	$(WAYLAND_SCANNER) private-code $< $@
$(B)/%-client-protocol.h: $(TOP)/protocol/%.xml | $(B)
	$(WAYLAND_SCANNER) client-header $< $@
$(B)/%-server-protocol.h: $(TOP)/protocol/%.xml | $(B)
	$(WAYLAND_SCANNER) server-header $< $@
$(B)/%-protocol.o: $(B)/%-protocol.c
	$(CC) $(CFLAGS) $(APP_CFLAGS) -c -o $@ $<

$(B):
	mkdir -p $@

test: $(B)/test_musik $(B)/test_http $(B)/test_wl_musik $(B)/test_launch_musik pkmusik
	cd $(B) && ./test_musik ../tests && ./test_http && ./test_wl_musik ../pkmusik && \
		./test_launch_musik ../pkmusik

clean:
	rm -rf $(B) pkmusik

.PHONY: all test clean
.SECONDARY:
