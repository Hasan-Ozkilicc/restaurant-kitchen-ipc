CC=gcc
CFLAGS=-Wall -Wextra -pthread

all: cozinha painel estatisticas

cozinha: kitchen.c common.c common.h
	$(CC) $(CFLAGS) kitchen.c common.c -o cozinha

painel: panel.c common.c common.h
	$(CC) $(CFLAGS) panel.c common.c -o painel

estatisticas: statistics.c common.c common.h
	$(CC) $(CFLAGS) statistics.c common.c -o estatisticas

clean:
	rm -f cozinha painel estatisticas

.PHONY: all clean
