# Build the xdg-desktop-portal-ash daemon and install its files.
#
# Built with plain make + g++ against libdbus-1 (pkg-config flags when
# available, well-known fallbacks otherwise) so it builds offline with only
# the system toolchain installed.

BIN := xdg-desktop-portal-ash

CXX ?= c++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra

MULTIARCH := $(shell $(CXX) -dumpmachine 2>/dev/null)
DBUS_CFLAGS := $(shell pkg-config --cflags dbus-1 2>/dev/null || echo -I/usr/include/dbus-1.0 -I/usr/lib/$(MULTIARCH)/dbus-1.0/include -I/usr/lib/dbus-1.0/include)
DBUS_LIBS := $(shell pkg-config --libs dbus-1 2>/dev/null || echo -ldbus-1)

SCREENCAST_SRCS := $(wildcard screencast_session.cpp)
SCREENCAST_HDRS := $(wildcard screencast_session.h)
SRCS := portal.cpp daemon.cpp $(SCREENCAST_SRCS) xdg-desktop-portal-ash.cpp
OBJS := $(SRCS:.cpp=.o)

ifeq ($(SCREENCAST_SRCS),)
PIPEWIRE_CFLAGS :=
PIPEWIRE_LIBS :=
PNG_CFLAGS :=
PNG_LIBS :=
else
PIPEWIRE_CFLAGS := $(shell pkg-config --cflags libpipewire-0.3 2>/dev/null)
PIPEWIRE_LIBS := $(shell pkg-config --libs libpipewire-0.3 2>/dev/null || echo -lpipewire-0.3)
PNG_CFLAGS := $(shell pkg-config --cflags libpng 2>/dev/null || echo -I/usr/include/libpng16)
PNG_LIBS := $(shell pkg-config --libs libpng 2>/dev/null || echo -lpng16)
endif

all: $(BIN)

$(BIN): $(OBJS)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(DBUS_LIBS) $(PIPEWIRE_LIBS) $(PNG_LIBS)

%.o: %.cpp portal.h daemon.h $(SCREENCAST_HDRS)
	$(CXX) $(CXXFLAGS) $(DBUS_CFLAGS) $(PIPEWIRE_CFLAGS) $(PNG_CFLAGS) -c -o $@ $<

DESTDIR ?=
PREFIX ?= /usr
LIBEXECDIR ?= $(PREFIX)/libexec

install: $(BIN)
	install -Dm755 $(BIN) "$(DESTDIR)$(LIBEXECDIR)/xdg-desktop-portal-ash"
	install -Dm644 ash.portal "$(DESTDIR)$(PREFIX)/share/xdg-desktop-portal/portals/ash.portal"
	install -Dm644 ash-portals.conf "$(DESTDIR)$(PREFIX)/share/xdg-desktop-portal/ash-portals.conf"
	install -d "$(DESTDIR)$(PREFIX)/lib/systemd/user" "$(DESTDIR)$(PREFIX)/share/dbus-1/services"
	sed "s|/usr/libexec/xdg-desktop-portal-ash|$(LIBEXECDIR)/xdg-desktop-portal-ash|g" xdg-desktop-portal-ash.service > "$(DESTDIR)$(PREFIX)/lib/systemd/user/xdg-desktop-portal-ash.service"
	sed "s|/usr/libexec/xdg-desktop-portal-ash|$(LIBEXECDIR)/xdg-desktop-portal-ash|g" org.freedesktop.impl.portal.desktop.ash.service > "$(DESTDIR)$(PREFIX)/share/dbus-1/services/org.freedesktop.impl.portal.desktop.ash.service"
	chmod 0644 "$(DESTDIR)$(PREFIX)/lib/systemd/user/xdg-desktop-portal-ash.service" "$(DESTDIR)$(PREFIX)/share/dbus-1/services/org.freedesktop.impl.portal.desktop.ash.service"

clean:
	rm -f $(OBJS) $(BIN)

.PHONY: all clean install
