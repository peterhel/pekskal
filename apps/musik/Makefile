CC ?= cc
CFLAGS ?= -O2
TOP := ../..
override CFLAGS += -std=c11 -D_GNU_SOURCE -Wall -Wextra -Isrc -I$(TOP)/src -Ithird_party/jsmn \
	$(shell pkg-config --cflags freetype2)
LDLIBS += $(shell pkg-config --libs freetype2) -lm

B := build
# Från skalet, kompileras härifrån utan att ändras.
PK := fb font mm zones
# Det som går att testa på värden utan Wayland, mpv och curl.
CORE := list conf jf localdir gesture ui app
PK_O := $(PK:%=$(B)/pk_%.o)
CORE_O := $(CORE:%=$(B)/%.o)

all: $(B)/test_musik

$(B)/test_musik: $(PK_O) $(CORE_O) $(B)/test_musik.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

$(B)/pk_%.o: $(TOP)/src/%.c $(TOP)/src/*.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/%.o: src/%.c src/*.h third_party/jsmn/jsmn.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/test_musik.o: tests/test_musik.c src/*.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B):
	mkdir -p $@

test: $(B)/test_musik
	cd $(B) && ./test_musik ../tests

clean:
	rm -rf $(B)

.PHONY: all test clean
