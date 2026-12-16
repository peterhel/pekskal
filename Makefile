CC ?= cc
CFLAGS ?= -O2
override CFLAGS += -std=c11 -D_GNU_SOURCE -Wall -Wextra $(shell pkg-config --cflags libdrm freetype2)
override LDLIBS += $(shell pkg-config --libs libdrm freetype2)

B := build
CORE := fb display display_kms surface mm touch loop timelog
CORE_O := $(CORE:%=$(B)/%.o)
UI := zones font kbd ui_home ui_shell
UI_O := $(UI:%=$(B)/%.o)

all: pekskal

pekskal: $(CORE_O) $(UI_O) $(B)/main.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

$(B)/test_core: $(CORE_O) $(B)/test_core.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

$(B)/test_ui: $(CORE_O) $(UI_O) $(B)/test_ui.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

$(B)/%.o: src/%.c src/*.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/test_%.o: tests/test_%.c src/*.h | $(B)
	$(CC) $(CFLAGS) -Isrc -c -o $@ $<

$(B):
	mkdir -p $@

test: $(B)/test_core $(B)/test_ui
	cd $(B) && ./test_core && ./test_ui

clean:
	rm -rf $(B) pekskal

.PHONY: all test clean
