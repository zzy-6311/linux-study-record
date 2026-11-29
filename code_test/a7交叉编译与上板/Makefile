CC = gcc
OUT = build/host
CFLAGS = -std=c11 -Wall -Wextra -O2

$(OUT)/temp_read: $(OUT)/main.o
	$(CC) $(LDFLAGS) $< -o $@ $(LDLIBS)

$(OUT)/main.o: main.c config.h
	mkdir -p $(OUT)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c main.c -o $@
