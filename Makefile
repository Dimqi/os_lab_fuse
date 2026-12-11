CC ?= cc
PKG_CONFIG ?= pkg-config
PACKAGES = fuse3 jansson libcurl
CFLAGS ?= -O2 -g
CFLAGS += -std=gnu17 -Wall -Wextra -Wpedantic

tasksfs: src/tasksfs.c src/google_tasks.c src/google_tasks.h
	$(CC) $(CPPFLAGS) $(shell $(PKG_CONFIG) --cflags $(PACKAGES)) $(CFLAGS) -pthread $(LDFLAGS) -o $@ $(filter %.c,$^) $(shell $(PKG_CONFIG) --libs $(PACKAGES)) $(LDLIBS)

clean:
	$(RM) tasksfs

.PHONY: clean
