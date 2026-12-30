CC ?= cc
CFLAGS ?= -O2 -g -std=c11 -Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations
CPPFLAGS += -MMD -MP -D_GNU_SOURCE -D_DARWIN_C_SOURCE -I/usr/local/include -I/usr/local/opt/libpq/include -Isrc
LDFLAGS += -L/usr/local/lib -L/usr/local/opt/libpq/lib
LDLIBS += -lpq -lssl -lcrypto -lpthread -lm

SRC := $(wildcard src/*.c)
OBJ := $(patsubst src/%.c,build/%.o,$(SRC))
BIN := build/kestrel

all: $(BIN)

$(BIN): $(OBJ)
	@mkdir -p build
	$(CC) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

build/%.o: src/%.c
	@mkdir -p build
	$(CC) $(CFLAGS) $(CPPFLAGS) -c -o $@ $<

clean:
	rm -rf build

test: $(BIN)
	./$(BIN) --selftest

-include $(OBJ:.o=.d)

.PHONY: all clean test
