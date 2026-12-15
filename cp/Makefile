CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wpedantic

SOURCES = src/main.c src/config.c src/graph.c src/scheduler.c
HEADERS = src/config.h src/graph.h src/scheduler.h

.PHONY: all clean test

all: dag_scheduler

dag_scheduler: $(SOURCES) $(HEADERS)
	$(CC) $(CPPFLAGS) -D_POSIX_C_SOURCE=200809L $(CFLAGS) $(LDFLAGS) -o $@ $(SOURCES) $(LDLIBS)

test: dag_scheduler
	sh tests/test_scheduler.sh

clean:
	$(RM) dag_scheduler
