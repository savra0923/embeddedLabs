CC ?= gcc
CFLAGS = -Wall -Wextra -Werror -g -Iinc
LDLIBS = -lpthread -lrt -lm

BIN_DIR = bin

all: $(BIN_DIR)/client\
     $(BIN_DIR)/server

$(BIN_DIR):
	mkdir -p $@

$(BIN_DIR)/client: src/client.o | $(BIN_DIR)
	$(CC) $^ $(LDLIBS) -o $@
	rm -f src/client.o

$(BIN_DIR)/server: src/server.o | $(BIN_DIR)
	$(CC) $^ $(LDLIBS) -o $@
	rm -f src/server.o

# $(BIN_DIR)/sysmond: src/sysmond.o \
#                     $(BIN_DIR)/cpu_sensor \
#                     $(BIN_DIR)/mem_sensor \
#                     $(BIN_DIR)/proc_sensor | $(BIN_DIR)
# 	$(CC) src/sysmond.o $(LDLIBS) -o $@
# 	rm -f src/sysmond.o

src/%.o: src/%.c
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f src/*.o
	rm -rf $(BIN_DIR)

.PHONY: all clean