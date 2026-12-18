CC      = gcc
CFLAGS  = -Wall -Wextra -O2 -pthread
HDRS    = src/net.h src/journal.h src/protocol.h

all: server worker client

server: src/server.c $(HDRS)
	$(CC) $(CFLAGS) -o server src/server.c

worker: src/worker.c $(HDRS)
	$(CC) $(CFLAGS) -o worker src/worker.c

client: src/client.c $(HDRS)
	$(CC) $(CFLAGS) -o client src/client.c

clean:
	rm -f server worker client

.PHONY: all clean
