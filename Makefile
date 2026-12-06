CC ?= gcc
CFLAGS = -Wall -Wextra -Werror -g -Iinc
LDLIBS = -lpthread -lrt -lm

BIN_DIR = bin

all: $(BIN_DIR)/job-queue3

$(BIN_DIR):
	mkdir -p $@

$(BIN_DIR)/job-queue3: src/job-queue3.o | $(BIN_DIR)
	$(CC) $^ $(LDLIBS) -o $@
	rm -f src/job-queue3.o

src/%.o: src/%.c
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f src/*.o
	rm -rf $(BIN_DIR)

.PHONY: all clean