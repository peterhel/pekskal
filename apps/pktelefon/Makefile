CC ?= cc
CFLAGS ?= -O2
TOP := ../..
MUSIK := ../musik
override CFLAGS += -std=c11 -D_GNU_SOURCE -Wall -Wextra -Isrc -I$(TOP)/src -I$(MUSIK)/src -I$(MUSIK)/third_party/jsmn \
	$(shell pkg-config --cflags freetype2)
APP_CFLAGS := $(shell pkg-config --cflags wayland-client alsa)
APP_LIBS := $(shell pkg-config --libs wayland-client)
ALSA_LIBS := $(shell pkg-config --libs alsa)
LDLIBS += $(shell pkg-config --libs freetype2) -lm
WAYLAND_SCANNER ?= wayland-scanner

B := build
# Från skalet och från pkmusik, kompileras härifrån utan att ändras.
PK := fb font mm zones mixer
MU := json gesture
# Det som går att testa på värden utan Wayland, baresip och ljudkort.
CORE := netstr ctrl phone ui bclient ring
PK_O := $(PK:%=$(B)/pk_%.o)
MU_O := $(MU:%=$(B)/mu_%.o)
CORE_O := $(CORE:%=$(B)/%.o)
APP_O := $(B)/main.o $(B)/xdg-shell-protocol.o $(B)/xdg-activation-v1-protocol.o

all: pktelefon

pktelefon: $(PK_O) $(MU_O) $(CORE_O) $(APP_O)
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS) $(APP_LIBS) $(ALSA_LIBS)

$(B)/test_telefon: $(PK_O) $(MU_O) $(CORE_O) $(B)/test_telefon.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS) $(ALSA_LIBS)

$(B)/test_ctrl: $(MU_O) $(CORE_O) $(PK_O) $(B)/test_ctrl.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS) $(ALSA_LIBS)

# Hela skalet (server, app-rutan …) för test_wl_telefon. Listorna läses ur rotens Makefile.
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

$(B)/test_wl_telefon: $(SHELL_O) $(B)/test_wl_telefon.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS) $(SRV_LIBS)

$(B)/test_wl_telefon.o: tests/test_wl_telefon.c $(TOP)/src/*.h | $(B)
	$(CC) $(CFLAGS) $(SRV_CFLAGS) -c -o $@ $<

$(B)/pk_%.o: $(TOP)/src/%.c $(TOP)/src/*.h $(SRV_H) | $(B)
	$(CC) $(CFLAGS) $(SRV_CFLAGS) -I$(TOP)/third_party -I$(B) -c -o $@ $<

$(B)/mu_%.o: $(MUSIK)/src/%.c $(MUSIK)/src/*.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/main.o: src/main.c src/*.h $(B)/xdg-shell-client-protocol.h $(B)/xdg-activation-v1-client-protocol.h | $(B)
	$(CC) $(CFLAGS) $(APP_CFLAGS) -I$(B) -c -o $@ $<

$(B)/ring.o: src/ring.c src/*.h | $(B)
	$(CC) $(CFLAGS) $(APP_CFLAGS) -c -o $@ $<

$(B)/%.o: src/%.c src/*.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/test_%.o: tests/test_%.c src/*.h | $(B)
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

test: $(B)/test_telefon $(B)/test_ctrl $(B)/test_wl_telefon pktelefon
	@# Kontrollen av kvarlämnade processer körs också när ett test fallerar.
	cd $(B) && ./test_telefon && ./test_ctrl && ./test_wl_telefon ../pktelefon; st=$$?; \
		$(MAKE) -s -C $(CURDIR) leftovers || st=1; exit $$st

# Inget test får lämna en pktelefon från den här katalogen kvar.
leftovers:
	@left=; for p in $$(pgrep -x pktelefon); do \
		case "$$(readlink /proc/$$p/exe 2>/dev/null)" in $(CURDIR)/pktelefon) left="$$left $$p";; esac; \
	done; \
	if [ -n "$$left" ]; then ps -o pid=,args= -p "$${left# }" | sed 's/^/kvar: /'; kill $$left; exit 1; fi
	@echo "ok: ingen pktelefon kvar"

clean:
	rm -rf $(B) pktelefon

.PHONY: all test clean leftovers
.SECONDARY:
