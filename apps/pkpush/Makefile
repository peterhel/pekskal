CC ?= cc
CFLAGS ?= -O2
MUSIK := ../musik
# JSON (jsmn) lånas från pkmusik och kompileras härifrån utan att ändras.
override CFLAGS += -std=c11 -D_GNU_SOURCE -Wall -Wextra -Isrc -I$(MUSIK)/src -I$(MUSIK)/third_party/jsmn \
	$(shell pkg-config --cflags libcurl)
LDLIBS += $(shell pkg-config --libs libcurl)

B := build
CORE := conf state ntfy srv wake stream
CORE_O := $(CORE:%=$(B)/%.o) $(B)/json.o

all: pkpush

pkpush: $(CORE_O) $(B)/main.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

$(B)/json.o: $(MUSIK)/src/json.c $(MUSIK)/src/json.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/%.o: src/%.c src/*.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/test_pkpush: $(CORE_O) $(B)/test_pkpush.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

$(B)/test_pkpush.o: tests/test_pkpush.c src/*.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B):
	mkdir -p $@

test: $(B)/test_pkpush pkpush
	cd $(B) && ./test_pkpush ../tests ../pkpush

clean:
	rm -rf $(B) pkpush

.PHONY: all test clean
