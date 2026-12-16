CC ?= cc
CFLAGS ?= -O2
override CFLAGS += -std=c11 -D_GNU_SOURCE -Wall -Wextra $(shell pkg-config --cflags libdrm)
override LDLIBS += $(shell pkg-config --libs libdrm)

B := build
CORE := fb display display_kms surface mm touch loop timelog
CORE_O := $(CORE:%=$(B)/%.o)

all: pekskal

pekskal: $(CORE_O) $(B)/main.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

$(B)/test_core: $(CORE_O) $(B)/test_core.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

$(B)/%.o: src/%.c src/*.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/test_%.o: tests/test_%.c src/*.h | $(B)
	$(CC) $(CFLAGS) -Isrc -c -o $@ $<

$(B):
	mkdir -p $@

test: $(B)/test_core
	cd $(B) && ./test_core

clean:
	rm -rf $(B) pekskal

.PHONY: all test clean
