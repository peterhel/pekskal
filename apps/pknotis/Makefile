CC ?= cc
CFLAGS ?= -O2
override CFLAGS += -std=c11 -D_GNU_SOURCE -Wall -Wextra -Isrc $(shell pkg-config --cflags dbus-1)
LDLIBS += $(shell pkg-config --libs dbus-1)

B := build
CORE := notify server
CORE_O := $(CORE:%=$(B)/%.o)

all: pknotis

pknotis: $(CORE_O) $(B)/main.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

$(B)/%.o: src/%.c src/*.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/test_pknotis: $(CORE_O) $(B)/test_pknotis.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

$(B)/test_pknotis.o: tests/test_pknotis.c src/*.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B):
	mkdir -p $@

test: $(B)/test_pknotis pknotis
	cd $(B) && ./test_pknotis ../tests ../pknotis

clean:
	rm -rf $(B) pknotis

.PHONY: all test clean
