CFLAGS ?= -O2 -g
CFLAGS += -std=c99 -Wall -Wextra -pedantic

ginsh: shell.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $<

run: ginsh
	./ginsh

test: ginsh
	./tests/run.sh ./ginsh

clean:
	$(RM) ginsh

.PHONY: run test clean
