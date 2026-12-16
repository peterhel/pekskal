CC ?= cc
CFLAGS ?= -O2
override CFLAGS += -std=c11 -D_GNU_SOURCE -Wall -Wextra -Isrc -Ithird_party/jsmn

B := build
# Det som går att testa på värden utan Wayland, mpv och curl.
CORE := list conf jf localdir gesture
CORE_O := $(CORE:%=$(B)/%.o)

all: $(B)/test_musik

$(B)/test_musik: $(CORE_O) $(B)/test_musik.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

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
