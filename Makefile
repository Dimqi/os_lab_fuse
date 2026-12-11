CC ?= cc
PKG_CONFIG ?= pkg-config
PACKAGES = fuse3 jansson libcurl
CFLAGS ?= -O2 -g
CFLAGS += -std=gnu17 -Wall -Wextra -Wpedantic

all: tasksfs tasks-notify

tasksfs: src/tasksfs.c src/google_tasks.c src/google_tasks.h src/notifications.c src/notifications.h
	$(CC) $(CPPFLAGS) $(shell $(PKG_CONFIG) --cflags $(PACKAGES)) $(CFLAGS) -pthread $(LDFLAGS) -o $@ $(filter %.c,$^) $(shell $(PKG_CONFIG) --libs $(PACKAGES)) $(LDLIBS)

tasks-notify: src/tasks-notify.c src/google_tasks.c src/google_tasks.h src/notifications.c src/notifications.h
	$(CC) $(CPPFLAGS) $(shell $(PKG_CONFIG) --cflags jansson libcurl) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^) $(shell $(PKG_CONFIG) --libs jansson libcurl) $(LDLIBS)

clean:
	$(RM) tasksfs tasks-notify

.PHONY: all clean
