CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -pedantic
CPPFLAGS ?= -I../../src

BIN = test_keychain
SRCS = test_keychain.c \
	../../src/identity.c \
	../../src/protocol.c \
	../../src/remote_tracker.c \
	../../src/sender_state.c

.PHONY: all run clean

all: run

$(BIN): $(SRCS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $(SRCS)

run: $(BIN)
	./$(BIN)

clean:
	rm -f $(BIN)
