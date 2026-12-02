CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Wpedantic

packages = fuse3 jansson
package_cflags = $(shell $(PKG_CONFIG) --cflags $(packages))
package_libs = $(shell $(PKG_CONFIG) --libs $(packages))

.PHONY: all clean check-deps
all: taskfs

taskfs: taskfs.o tasks.o
	$(CC) $(LDFLAGS) -o $@ $^ $(package_libs) $(LDLIBS)

taskfs.o: taskfs.c tasks.h
tasks.o: tasks.c tasks.h

taskfs.o tasks.o: | check-deps
	$(CC) $(CPPFLAGS) -D_FILE_OFFSET_BITS=64 $(package_cflags) $(CFLAGS) -c $< -o $@

check-deps:
	@$(PKG_CONFIG) --print-errors --exists $(packages)

clean:
	$(RM) taskfs taskfs.o tasks.o
