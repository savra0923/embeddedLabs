CC ?= gcc
CFLAGS = -Wall -Wextra -Werror -g -pthread -Iinc
LDLIBS = -lpthread -lrt -lm

BIN_DIR = bin

all: $(BIN_DIR)/job-queue3

test: $(BIN_DIR)/job-queue3-tests
	./$(BIN_DIR)/job-queue3-tests

$(BIN_DIR):
	mkdir -p $@

$(BIN_DIR)/job-queue3: src/job-queue3.o | $(BIN_DIR)
	$(CC) $^ $(LDLIBS) -o $@
	rm -f src/job-queue3.o

$(BIN_DIR)/job-queue3-tests: tests/job-queue3-tests.c src/job-queue3.c | $(BIN_DIR)
	$(CC) $(CFLAGS) $< $(LDLIBS) -o $@

src/%.o: src/%.c
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f src/*.o
	rm -rf $(BIN_DIR)

.PHONY: all clean test
