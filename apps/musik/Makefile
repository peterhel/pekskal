CC ?= cc
CFLAGS ?= -O2
TOP := ../..
override CFLAGS += -std=c11 -D_GNU_SOURCE -Wall -Wextra -Isrc -I$(TOP)/src -Ithird_party/jsmn \
	$(shell pkg-config --cflags freetype2)
APP_CFLAGS := $(shell pkg-config --cflags wayland-client mpv libcurl)
# libmpv laddas med dlopen (player.c, bara i pkspelare); bara dess headers behövs här.
APP_LIBS := $(shell pkg-config --libs wayland-client libcurl)
LDLIBS += $(shell pkg-config --libs freetype2) -lm
WAYLAND_SCANNER ?= wayland-scanner

B := build
# Från skalet, kompileras härifrån utan att ändras.
PK := fb font mm zones
# Det som går att testa på värden utan Wayland, mpv och curl.
CORE := list conf json proto jf localdir gesture ui app
PK_O := $(PK:%=$(B)/pk_%.o)
CORE_O := $(CORE:%=$(B)/%.o)
APP_O := $(B)/http.o $(B)/pclient.o $(B)/main.o $(B)/xdg-shell-protocol.o

all: pkmusik pkspelare

pkmusik: $(PK_O) $(CORE_O) $(APP_O)
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS) $(APP_LIBS)

# Uppspelningen: libmpv (dlopen), protokollet; ingen Wayland, ingen freetype.
SPELARE_O := $(B)/spelare.o $(B)/player.o $(B)/proto.o $(B)/json.o
pkspelare: $(SPELARE_O)
	$(CC) $(CFLAGS) -o $@ $^

$(B)/test_musik: $(PK_O) $(CORE_O) $(B)/test_musik.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

# Hela skalet (server, app-rutan, applistan, wl_launch …) för test_wl_musik och
# test_launch_musik. Listorna läses ur rotens Makefile, så att nya filer där följer med.
root_list = $(shell sed -n 's/^$(1) := //p' $(TOP)/Makefile)
SHELL_ALL := $(call root_list,CORE) $(call root_list,UI) $(call root_list,WL)
SHELL_PROTOS := $(call root_list,PROTOS)
SHELL_PK := $(filter-out %-protocol,$(SHELL_ALL))
SHELL_O := $(SHELL_PK:%=$(B)/pk_%.o) $(SHELL_PROTOS:%=$(B)/%-protocol.o)
SRV_CFLAGS := $(shell pkg-config --cflags libdrm wayland-server)
SRV_LIBS := $(shell pkg-config --libs libdrm wayland-server)
SRV_H := $(SHELL_PROTOS:%=$(B)/%-server-protocol.h)
ifeq ($(SHELL_PK),)
$(error kan inte läsa CORE/UI/WL ur $(TOP)/Makefile)
endif

$(B)/test_wl_musik: $(SHELL_O) $(B)/test_wl_musik.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS) $(SRV_LIBS)

$(B)/test_launch_musik: $(SHELL_O) $(B)/test_launch_musik.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS) $(SRV_LIBS)

# Musiken överlever skalet: skalet, pkmusik och pkspelare ihop.
$(B)/test_overlev: $(SHELL_O) $(B)/proto.o $(B)/json.o $(B)/test_overlev.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS) $(SRV_LIBS)

$(B)/test_overlev.o: tests/test_overlev.c $(TOP)/src/*.h src/proto.h | $(B)
	$(CC) $(CFLAGS) $(SRV_CFLAGS) -c -o $@ $<

$(B)/test_launch_musik.o: tests/test_launch_musik.c $(TOP)/src/*.h | $(B)
	$(CC) $(CFLAGS) $(SRV_CFLAGS) -c -o $@ $<

$(B)/test_wl_musik.o: tests/test_wl_musik.c $(TOP)/src/*.h | $(B)
	$(CC) $(CFLAGS) $(SRV_CFLAGS) -c -o $@ $<

# Skalets vendrade headers (stb_image.h för icon.c) ligger i $(TOP)/third_party.
$(B)/pk_%.o: $(TOP)/src/%.c $(TOP)/src/*.h $(SRV_H) | $(B)
	$(CC) $(CFLAGS) $(SRV_CFLAGS) -I$(TOP)/third_party -I$(B) -c -o $@ $<

$(B)/main.o: src/main.c src/*.h $(B)/xdg-shell-client-protocol.h | $(B)
	$(CC) $(CFLAGS) $(APP_CFLAGS) -I$(B) -c -o $@ $<

$(B)/http.o $(B)/player.o $(B)/spelare.o: $(B)/%.o: src/%.c src/*.h | $(B)
	$(CC) $(CFLAGS) $(APP_CFLAGS) -c -o $@ $<

$(B)/%.o: src/%.c src/*.h third_party/jsmn/jsmn.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/test_spelare: $(B)/proto.o $(B)/json.o $(B)/test_spelare.o
	$(CC) $(CFLAGS) -o $@ $^

$(B)/test_spelare.o: tests/test_spelare.c src/proto.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

# Falsk libmpv för test_spelare (ljudkortet upptaget), laddas av pkspelare via LD_LIBRARY_PATH.
$(B)/fake/libmpv.so.2: tests/fake_mpv.c | $(B)
	mkdir -p $(B)/fake
	$(CC) $(CFLAGS) $(APP_CFLAGS) -shared -fPIC -o $@ $<

# pkspelare med ASan/UBSan, test_spelare körs också mot den: frigjort minne och odefinierat beteende
# avbryter processen, och testet fallerar.
SAN := -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all
$(B)/asan/pkspelare: $(SPELARE_O:$(B)/%.o=src/%.c) src/*.h third_party/jsmn/jsmn.h
	mkdir -p $(B)/asan
	$(CC) $(CFLAGS) $(SAN) $(APP_CFLAGS) -o $@ $(filter %.c,$^)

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

test: $(B)/test_musik $(B)/test_http $(B)/test_spelare $(B)/fake/libmpv.so.2 $(B)/test_wl_musik $(B)/test_launch_musik \
		$(B)/test_overlev $(B)/asan/pkspelare pkmusik pkspelare
	@# Kontrollen av kvarlämnade processer körs också när ett test fallerar.
	cd $(B) && ./test_musik ../tests && ./test_http && ./test_spelare ../pkspelare fake && \
		./test_spelare asan/pkspelare fake && \
		./test_wl_musik ../pkmusik && ./test_launch_musik ../pkmusik && \
		./test_overlev ../pkmusik ../pkspelare; st=$$?; $(MAKE) -s -C $(CURDIR) leftovers || st=1; exit $$st

# Inget test får lämna en pkspelare eller pkmusik från den här katalogen kvar (de startas med
# egen session och är inte make:s barn). Finns någon: visa, döda, och fel.
leftovers:
	@left=; for p in $$(pgrep -x pkspelare; pgrep -x pkmusik); do \
		case "$$(readlink /proc/$$p/exe 2>/dev/null)" in $(CURDIR)/pkspelare|$(CURDIR)/$(B)/asan/pkspelare|$(CURDIR)/pkmusik) left="$$left $$p";; esac; \
	done; \
	if [ -n "$$left" ]; then ps -o pid=,args= -p "$${left# }" | sed 's/^/kvar: /'; kill $$left; exit 1; fi
	@echo "ok: ingen pkspelare eller pkmusik kvar"

clean:
	rm -rf $(B) pkmusik pkspelare

.PHONY: all test clean leftovers
.SECONDARY:
