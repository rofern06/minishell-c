CC      = gcc
CFLAGS  = -Wall -Wextra -std=c11

minishell: main.c
	$(CC) $(CFLAGS) -o minishell main.c

clean:
	rm -f minishell

.PHONY: clean
