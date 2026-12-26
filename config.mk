# config.mk - GSURF Configuration
# GObject Surf - a GLib/GObject web browser (port of suckless surf)
#
# This file contains all configurable build options.
# Override any variable on the command line:
#   make DEBUG=1
#   make PREFIX=/usr/local
#   make GTK_BACKEND=gtk4
#   make MCP=1

# Version
VERSION_MAJOR := 0
VERSION_MINOR := 11
VERSION_MICRO := 4
VERSION := $(VERSION_MAJOR).$(VERSION_MINOR).$(VERSION_MICRO)

# Installation directories
PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin

# Auto-detect lib vs lib64.  NOT `test -d /usr/lib64': that directory
# exists on Ubuntu (a real directory holding only the loader) and on Arch
# (a symlink to lib), so the old test answered lib64 on two distros whose
# pkg-config searches /usr/lib/pkgconfig and never /usr/lib64/pkgconfig.
# Every .pc we installed there was invisible, which is how cad-glib's
# `pkg-config --exists crispy' probe silently answered no on Ubuntu.
# gcc's own multi-os directory is the authoritative answer: ../lib64 on
# Fedora/RHEL/SUSE, ../lib on Debian/Ubuntu/Arch.  The old test survives
# as the fallback for a toolchain that cannot answer.
# Override with: make LIBDIR=...
LIBDIR_SUFFIX_DETECTED := $(shell if [ "$$(cc -print-multi-os-directory 2>/dev/null)" = ../lib64 ]; then echo lib64; elif cc -print-multi-os-directory >/dev/null 2>&1; then echo lib; elif [ -d /usr/lib64 ]; then echo lib64; else echo lib; fi)
LIBDIR_SUFFIX ?= $(LIBDIR_SUFFIX_DETECTED)
LIBDIR ?= $(PREFIX)/$(LIBDIR_SUFFIX)
INCLUDEDIR ?= $(PREFIX)/include
DATADIR ?= $(PREFIX)/share
MANDIR ?= $(DATADIR)/man
ICONDIR ?= $(DATADIR)/icons/hicolor
PKGCONFIGDIR ?= $(LIBDIR)/pkgconfig
GIRDIR ?= $(DATADIR)/gir-1.0
TYPELIBDIR ?= $(LIBDIR)/girepository-1.0
MODULEDIR ?= $(LIBDIR)/gsurf/modules
SYSCONFDIR ?= /etc

# Build options (0 or 1)
DEBUG ?= 0
ASAN ?= 0
BUILD_GIR ?= 0
BUILD_TESTS ?= 1
BUILD_MODULES ?= 1
MCP ?= 0
AI ?= 0

# WebKit/GTK backend selection: gtk3 (WebKit2GTK 4.1) or gtk4 (WebKitGTK 6.0)
GTK_BACKEND ?= gtk3

# Build directories.  Every build lives under build/ (the one ignored
# directory), one tree per build type and variant: build/release and
# build/debug for GTK3, build/release-gtk4 and build/debug-gtk4 for GTK4, so
# the two backends never clobber each other and need no BUILDDIR=.
# BUILD_VARIANT names any other side-by-side tree (`make BUILD_VARIANT=asan
# ASAN=1` builds into build/release-asan); the vendored deps always build
# into their own build/ directories whatever the variant.
BUILDDIR := build
BUILD_VARIANT ?= $(if $(filter gtk4,$(GTK_BACKEND)),gtk4,)
BUILD_SUFFIX := $(if $(BUILD_VARIANT),-$(BUILD_VARIANT),)
OBJDIR_DEBUG := $(BUILDDIR)/debug$(BUILD_SUFFIX)/obj
OBJDIR_RELEASE := $(BUILDDIR)/release$(BUILD_SUFFIX)/obj
BINDIR_DEBUG := $(BUILDDIR)/debug$(BUILD_SUFFIX)
BINDIR_RELEASE := $(BUILDDIR)/release$(BUILD_SUFFIX)

# Select build directories based on DEBUG
ifeq ($(DEBUG),1)
    OBJDIR := $(OBJDIR_DEBUG)
    OUTDIR := $(BINDIR_DEBUG)
    BUILD_TYPE := debug
else
    OBJDIR := $(OBJDIR_RELEASE)
    OUTDIR := $(BINDIR_RELEASE)
    BUILD_TYPE := release
endif

# Compiler and tools
CC := gcc
AR := ar
PKG_CONFIG ?= pkg-config
GIR_SCANNER ?= g-ir-scanner
GIR_COMPILER ?= g-ir-compiler
INSTALL := install
INSTALL_PROGRAM := $(INSTALL) -m 755
INSTALL_DATA := $(INSTALL) -m 644
MKDIR_P := mkdir -p

# AppImage tool (override: make APPIMAGETOOL=/path/to/appimagetool appimage)
APPIMAGETOOL ?= appimagetool-x86_64.AppImage
APPDIR := $(BUILDDIR)/AppDir

# Agent skill install locations (make install-skill; mirrors
# agent-skills/scripts/install.sh). The skill is copied (or, with
# SKILLS_LINK=1, symlinked from this tree) into $(AGENTS_HOME)/skills and
# linked from each agent's skills directory.
AGENTS_HOME ?= $(HOME)/.agents
CLAUDE_DIR  ?= $(HOME)/.claude
GROK_DIR    ?= $(HOME)/.grok
SKILLS_LINK ?= 0

# C standard and dialect
CSTD := -std=gnu11

# Base compiler flags
CFLAGS_BASE := $(CSTD) -Wall -Wextra -Wno-unused-parameter
CFLAGS_BASE += -fPIC
CFLAGS_BASE += -DGSURF_VERSION=\"$(VERSION)\"
CFLAGS_BASE += -DGSURF_VERSION_MAJOR=$(VERSION_MAJOR)
CFLAGS_BASE += -DGSURF_VERSION_MINOR=$(VERSION_MINOR)
CFLAGS_BASE += -DGSURF_VERSION_MICRO=$(VERSION_MICRO)
CFLAGS_BASE += -DGSURF_MODULEDIR=\"$(MODULEDIR)\"
CFLAGS_BASE += -DGSURF_SYSCONFDIR=\"$(SYSCONFDIR)\"
CFLAGS_BASE += -DGSURF_DATADIR=\"$(DATADIR)\"
CFLAGS_BASE += -DGSURF_DEV_INCLUDE_DIR=\"$(CURDIR)/$(BUILDDIR)/include\"

# WebKit/GTK backend dependencies + feature macro
ifeq ($(GTK_BACKEND),gtk4)
    DEPS_BACKEND := webkitgtk-6.0 gtk4 javascriptcoregtk-6.0
    CFLAGS_BASE += -DGSURF_BACKEND_GTK4=1
    BACKEND_NAME := gtk4
else
    DEPS_BACKEND := webkit2gtk-4.1 gtk+-3.0 javascriptcoregtk-4.1
    CFLAGS_BASE += -DGSURF_BACKEND_GTK3=1
    BACKEND_NAME := gtk3
endif
BACKEND_AVAILABLE := $(shell $(PKG_CONFIG) --exists $(DEPS_BACKEND) 2>/dev/null && echo 1 || echo 0)

# Debug/Release flags
ifeq ($(DEBUG),1)
    CFLAGS_BUILD := -g -O0 -DDEBUG
    ifeq ($(ASAN),1)
        CFLAGS_BUILD += -fsanitize=address -fsanitize=undefined
        LDFLAGS_ASAN := -fsanitize=address -fsanitize=undefined
    endif
else
    CFLAGS_BUILD := -O2 -DNDEBUG
endif

# Required dependencies (core library + selected backend)
DEPS_REQUIRED := glib-2.0 gobject-2.0 gio-2.0 gmodule-2.0
DEPS_REQUIRED += yaml-0.1 json-glib-1.0
# PWA favicons (src/util/gsurf-pwa-favicon.c): fetched before GTK starts.
# WebKit already links both; they are listed for their headers.
DEPS_REQUIRED += libsoup-3.0 gdk-pixbuf-2.0
DEPS_REQUIRED += $(DEPS_BACKEND)

# Optional MCP dependencies (requires mcp-glib submodule at deps/mcp-glib)
ifeq ($(MCP),1)
DEPS_MCP := libsoup-3.0 libdex-1 libpng
MCP_AVAILABLE := $(shell $(PKG_CONFIG) --exists $(DEPS_MCP) 2>/dev/null && echo 1 || echo 0)
else
MCP_AVAILABLE := 0
endif

# Optional AI dependencies (ai-glib integration; DEFERRED - reserved for future)
ifeq ($(AI),1)
DEPS_AI := libsoup-3.0 json-glib-1.0
AI_AVAILABLE := $(shell $(PKG_CONFIG) --exists $(DEPS_AI) 2>/dev/null && echo 1 || echo 0)
else
AI_AVAILABLE := 0
endif

# Check for required dependencies
define check_dep
$(if $(shell $(PKG_CONFIG) --exists $(1) && echo yes),,$(error Missing dependency: $(1)))
endef

# Get flags from pkg-config
CFLAGS_DEPS := $(shell $(PKG_CONFIG) --cflags $(DEPS_REQUIRED) 2>/dev/null)
LDFLAGS_DEPS := $(shell $(PKG_CONFIG) --libs $(DEPS_REQUIRED) 2>/dev/null)

# crispy (C-config compiler) is built via its own Makefile and its static
# archive is linked into libgsurf. Only referenced objects are pulled in.
# The crispy-lib target runs `make -C deps/crispy`, and DEBUG propagates to
# that sub-make via MAKEFLAGS — so crispy lands in build/debug when we build
# DEBUG=1 and build/release otherwise. Track the same path here, or the
# libgsurf.a/binary link looks for the archive in the wrong directory.
CRISPY_DIR ?= deps/crispy
ifeq ($(DEBUG),1)
CRISPY_BUILD := $(CRISPY_DIR)/build/debug
else
CRISPY_BUILD := $(CRISPY_DIR)/build/release
endif
CRISPY_LIB := $(CRISPY_BUILD)/libcrispy.a

# Include paths
# Where the vendored yaml-glib and mcp-glib come from.  gsurf compiles
# yaml-glib's sources into libgsurf, so an embedder shipping its own copy
# gets two of every yaml_* symbol in one binary.  Set these on the make
# command line to point at the canonical checkout; `?=' keeps a bare
# `make' in a standalone clone on the submodules.  (CRISPY_DIR is below
# and already works this way -- gsurf links crispy's archive rather than
# compiling it.)
YAMLGLIB_DIR ?= deps/yaml-glib
MCP_GLIB_DIR ?= deps/mcp-glib

CFLAGS_INC := -I. -Isrc -I$(YAMLGLIB_DIR)/src -I$(CRISPY_DIR)/src -I$(OUTDIR)

# Combine all CFLAGS
CFLAGS := $(CFLAGS_BASE) $(CFLAGS_BUILD) $(CFLAGS_INC) $(CFLAGS_DEPS)

# Linker flags
LDFLAGS := $(LDFLAGS_DEPS) $(LDFLAGS_ASAN)
LDFLAGS_SHARED := -shared -Wl,-soname,libgsurf.so.$(VERSION_MAJOR)

# libregnum (LRG) backend (LRG_BACKEND=1). Additive to the GTK backend.
#
# graylib/libregnum are vendored under the cmacs tree (a sibling checkout of
# this gsurf dir). The WebKitGTK engine reuses the GTK/WebKit already in
# DEPS_BACKEND and only needs graylib's headers (for #GrlTexture etc.); the WPE
# engine (GTK-free builds) additionally needs WPE + EGL. The engine is chosen
# automatically: WebKitGTK whenever a GTK backend is linked (always, here).
#
# For libgsurf.a (the archive cmacs consumes) only the compile flags matter —
# graylib symbols resolve from the canonical liblibregnum.a when the final
# binary links. The link libs below are for gsurf's own .so / standalone binary.
LRG_BACKEND ?= 0

# libregnum location.  Default to gsurf's OWN bundled copy (deps/libregnum, a
# git submodule) so the LRG backend builds self-contained standalone; fall back
# to a sibling checkout (../libregnum) for trees that share one.  An embedder
# (e.g. cmacs) overrides `LIBREGNUM_DIR=<path>` on the make command line to point
# at its canonical copy, so only ONE libregnum is ever linked into the host.
# A command-line override wins over both branches below (make precedence).
ifndef LIBREGNUM_DIR
  # Prefer the bundled copy only when it is RECURSIVELY checked out (its nested
  # graylib is present, hence buildable); otherwise fall back to a sibling tree.
  ifneq ($(wildcard $(CURDIR)/deps/libregnum/deps/graylib/src/graylib.h),)
    LIBREGNUM_DIR := $(CURDIR)/deps/libregnum
  else
    LIBREGNUM_DIR := $(CURDIR)/../libregnum
  endif
endif
GRAYLIB_DIR    ?= $(LIBREGNUM_DIR)/deps/graylib
LRG_GRAYLIB_INC := $(GRAYLIB_DIR)/src
LRG_LIBREGNUM_INC := $(LIBREGNUM_DIR)/src
LRG_GRAYLIB_LIB := $(GRAYLIB_DIR)/build/lib/libgraylib.a
LRG_RAYLIB_LIB  := $(GRAYLIB_DIR)/deps/raylib/src/libraylib.a
LRG_PLATFORM_LIBS := -lGL -lm -lpthread -ldl -lrt -lX11

# --lrg=3d renders tabs as panels in libregnum's 3D scene (Lrg3DSurface, the
# term/ module cmacs lrgterm uses), so it links libregnum itself, not only
# graylib.  liblibregnum.a already merges graylib + raylib (+ its yaml-glib),
# so in a 3D build it REPLACES the two graylib archives on the link line; the
# static link pulls only the objects the scene reaches (term/, graphics/,
# vr/ stubs), which need nothing beyond GLib/GIO, json-glib and X11.
# LRG_3D=0 keeps the old graylib-only build (--lrg=3d then reports that the
# build has no 3D support).  An embedder that builds libregnum itself points
# LRG_LIBREGNUM_LIB at its archive.
LRG_3D ?= 1
LRG_LIBREGNUM_LIB ?= $(LIBREGNUM_DIR)/build/release/lib/liblibregnum.a
# How gsurf builds its vendored libregnum when the archive is missing: only the
# library, without the optional pieces the scene never touches (editor, GIR,
# tests, examples, OpenXR, fribidi, crispy, ALSA, Steam).  DEBUG is pinned so
# libregnum and its own vendored deps all build into build/release.  BUILDDIR
# must NOT be passed: a command-line BUILDDIR reaches every nested make, and
# libregnum's yaml-glib would then build into build/release/release (the
# Makefile strips a gsurf BUILDDIR from that recipe's MAKEOVERRIDES instead).
LRG_LIBREGNUM_MAKEFLAGS := DEBUG=0 SANITIZE=0 ASAN=0 \
	BUILD_SHARED=0 BUILD_GIR=0 BUILD_TESTS=0 BUILD_EXAMPLES=0 BUILD_DOCS=0 \
	BUILD_EDITOR=0 BUILD_EDITOR_UI=0 OPENXR=0 FRIBIDI=0 CRISPY=0 ALSA=0 STEAM=0

ifeq ($(LRG_BACKEND),1)
    # WebKitGTK offscreen engine unless explicitly building the GTK-free WPE one.
    LRG_ENGINE ?= webkitgtk
    LRG_AVAILABLE := $(shell test -f $(LRG_GRAYLIB_INC)/graylib.h && echo 1 || echo 0)
    # An explicit LRG_BACKEND=1 with no graylib is a configuration error, not
    # a reason to quietly build a GTK-only libgsurf whose `--lrg' then fails at
    # runtime.  Say exactly where we looked and how to fix it.  (clean/help
    # style goals don't need the backend, so they are let through.)
    ifneq ($(LRG_AVAILABLE),1)
        ifeq ($(filter clean clean-all help show-config check-deps install-deps,$(MAKECMDGOALS)),)
            $(error LRG_BACKEND=1 but graylib was not found at $(LRG_GRAYLIB_INC)/graylib.h \
(LIBREGNUM_DIR=$(LIBREGNUM_DIR)).  Run `git submodule update --init --recursive' \
for the bundled deps/libregnum, or pass LIBREGNUM_DIR=<a recursively checked-out libregnum>)
        endif
    endif
    ifeq ($(LRG_AVAILABLE),1)
        CFLAGS += -DGSURF_HAVE_LRG_BACKEND=1
        ifeq ($(LRG_ENGINE),wpe)
            CFLAGS += -DGSURF_LRG_ENGINE_WPE=1
        else
            CFLAGS += -DGSURF_LRG_ENGINE_WEBKITGTK=1
            # The offscreen-WebKitGTK engine resolves the chrome font to a file
            # via fontconfig (match the GTK client's font family).  GTK already
            # pulls fontconfig in transitively, but link it explicitly so the
            # Fc* symbols are guaranteed present.
            CFLAGS  += $(shell pkg-config --cflags fontconfig 2>/dev/null)
            LRG_FONT_LIBS := $(shell pkg-config --libs fontconfig 2>/dev/null)
        endif
        # -isystem so graylib's own headers don't trip -Wall -Wextra.
        CFLAGS += -isystem $(LRG_GRAYLIB_INC) -isystem $(LRG_LIBREGNUM_INC)
        ifeq ($(LRG_3D),1)
            # libregnum.h needs json-glib's headers (gsurf links json-glib
            # already for the control socket).
            CFLAGS += -DGSURF_HAVE_LRG_3D=1 \
                      $(shell pkg-config --cflags json-glib-1.0 2>/dev/null)
            # liblibregnum.a carries graylib + raylib inside it.
            LRG_LIBS := $(LRG_LIBREGNUM_LIB) $(LRG_PLATFORM_LIBS) $(LRG_FONT_LIBS)
        else
            # graylib calls raylib, so libgraylib.a must precede libraylib.a.
            LRG_LIBS := $(LRG_GRAYLIB_LIB) $(LRG_RAYLIB_LIB) $(LRG_PLATFORM_LIBS) \
                        $(LRG_FONT_LIBS)
        endif
        LDFLAGS += $(LRG_LIBS)
    endif
else
    LRG_AVAILABLE := 0
endif

# Library names
LIB_NAME := gsurf
LIB_STATIC := lib$(LIB_NAME).a
LIB_SHARED := lib$(LIB_NAME).so
LIB_SHARED_FULL := lib$(LIB_NAME).so.$(VERSION)
LIB_SHARED_MAJOR := lib$(LIB_NAME).so.$(VERSION_MAJOR)

# Static build (STATIC=1): link libgsurf.a directly into the gsurf binary
# instead of libgsurf.so, so the binary has no runtime dependency on the
# shared library. System libraries (GTK/WebKit/GLib/...) stay dynamic —
# WebKit cannot be statically linked, so a fully-static binary is not
# possible. Modules remain runtime .so plugins; the binary is linked with
# --export-dynamic and the modules link no libgsurf of their own, so they
# resolve gsurf_* symbols from the executable (one library instance, no
# duplicate GType registrations). See rules.mk for the link recipes.
STATIC ?= 0
ifeq ($(STATIC),1)
    STATIC_MODULE_FLAGS := LIBGSURF_LINK=
else
    STATIC_MODULE_FLAGS :=
endif

# GIR settings
GIR_NAMESPACE := Gsurf
GIR_VERSION := $(VERSION_MAJOR).$(VERSION_MINOR)
GIR_FILE := $(GIR_NAMESPACE)-$(GIR_VERSION).gir
TYPELIB_FILE := $(GIR_NAMESPACE)-$(GIR_VERSION).typelib

# Test framework
# gio-unix-2.0: test-pwa uses GDesktopAppInfo; GTK3 pulls the header path in
# transitively, GTK4 does not.
TEST_CFLAGS := $(CFLAGS) $(shell $(PKG_CONFIG) --cflags glib-2.0 gio-unix-2.0)
# libgsurf before LDFLAGS, as gsurf itself is linked: in an LRG build LDFLAGS
# holds libregnum's archive, whose own (older) yaml-glib would otherwise be
# linked into the test and take the place of libgsurf's at run time.
TEST_LDFLAGS := -L$(OUTDIR) -lgsurf $(LDFLAGS) -Wl,-rpath,$(OUTDIR)

# Module flags (absolute include paths for out-of-tree compilation).
# The build/include/gsurf symlink lets modules use <gsurf/gsurf.h> exactly
# as an installed consumer would.
MODULE_CFLAGS_INC := -I$(CURDIR)/$(BUILDDIR)/include -I$(CURDIR) -I$(CURDIR)/src -I$(abspath $(YAMLGLIB_DIR))/src -I$(abspath $(CRISPY_DIR))/src
MODULE_CFLAGS := $(CFLAGS_BASE) $(CFLAGS_BUILD) $(MODULE_CFLAGS_INC) $(CFLAGS_DEPS)
MODULE_LDFLAGS := -shared -fPIC

# MCP module flags (extra includes/libs for mcp-glib).
#
# The vendored mcp-glib archive (built -fPIC) is embedded directly into the
# mcp module in BOTH shared and static builds, so the module never depends
# on an external libmcp-glib-1.0.so — we ship our pinned version, not a
# system one that could deviate. This matches how the other vendored deps/
# are handled: yaml-glib is compiled straight into libgsurf and crispy is
# linked from libcrispy.a, so neither is an external runtime dependency
# either. Only true system libraries (libsoup/libdex/libpng/json-glib/glib)
# stay dynamic.
ifeq ($(MCP_AVAILABLE),1)
MCP_CFLAGS := -I$(abspath $(MCP_GLIB_DIR))/src $(shell $(PKG_CONFIG) --cflags $(DEPS_MCP) json-glib-1.0 2>/dev/null)
MCP_LDFLAGS := $(abspath $(MCP_GLIB_DIR))/build/libmcp-glib-1.0.a $(shell $(PKG_CONFIG) --libs $(DEPS_MCP) json-glib-1.0 2>/dev/null)
endif

# Print configuration (for debugging)
.PHONY: show-config
show-config:
	@echo "GSURF Build Configuration"
	@echo "========================="
	@echo "Version:           $(VERSION)"
	@echo "Build type:        $(BUILD_TYPE)"
	@echo "Output dir:        $(OUTDIR)"
	@echo "Compiler:          $(CC)"
	@echo "GTK_BACKEND:       $(GTK_BACKEND)"
	@echo "BACKEND_AVAILABLE: $(BACKEND_AVAILABLE)"
	@echo "CFLAGS:            $(CFLAGS)"
	@echo "LDFLAGS:           $(LDFLAGS)"
	@echo "PREFIX:            $(PREFIX)"
	@echo "MODULEDIR:         $(MODULEDIR)"
	@echo "DEBUG:             $(DEBUG)"
	@echo "ASAN:              $(ASAN)"
	@echo "STATIC:            $(STATIC)"
	@echo "BUILD_GIR:         $(BUILD_GIR)"
	@echo "BUILD_TESTS:       $(BUILD_TESTS)"
	@echo "BUILD_MODULES:     $(BUILD_MODULES)"
	@echo "MCP:               $(MCP)"
	@echo "MCP_AVAILABLE:     $(MCP_AVAILABLE)"
	@echo "AI:                $(AI)"

# Distro auto-detection via /etc/os-release
# Override with: make DISTRO=fedora install-deps
DISTRO_ID := $(shell . /etc/os-release 2>/dev/null && echo $$ID)
DISTRO_ID_LIKE := $(shell . /etc/os-release 2>/dev/null && echo $$ID_LIKE)

ifeq ($(DISTRO),)
    ifneq ($(filter fedora,$(DISTRO_ID)),)
        DISTRO := fedora
    else ifneq ($(filter rhel centos,$(DISTRO_ID)),)
        DISTRO := fedora
    else ifneq ($(filter debian ubuntu,$(DISTRO_ID)),)
        DISTRO := debian
    else ifneq ($(filter arch,$(DISTRO_ID)),)
        DISTRO := arch
    else ifneq ($(filter fedora rhel centos,$(DISTRO_ID_LIKE)),)
        DISTRO := fedora
    else ifneq ($(filter debian ubuntu,$(DISTRO_ID_LIKE)),)
        DISTRO := debian
    else ifneq ($(filter arch,$(DISTRO_ID_LIKE)),)
        DISTRO := arch
    endif
endif

# Fedora / RHEL / CentOS (dnf)
FEDORA_DEPS_TOOLS := gcc make pkgconf-pkg-config
FEDORA_DEPS_REQUIRED := glib2-devel libyaml-devel json-glib-devel libsoup3-devel gdk-pixbuf2-devel
FEDORA_DEPS_GTK3 := gtk3-devel webkit2gtk4.1-devel
FEDORA_DEPS_GTK4 := gtk4-devel webkitgtk6.0-devel
FEDORA_DEPS_GIR := gobject-introspection-devel
FEDORA_DEPS_MCP := libsoup3-devel libdex-devel json-glib-devel libpng-devel

# Debian / Ubuntu (apt)
DEBIAN_DEPS_TOOLS := gcc make pkg-config
DEBIAN_DEPS_REQUIRED := libglib2.0-dev libyaml-dev libjson-glib-dev libsoup-3.0-dev libgdk-pixbuf-2.0-dev
DEBIAN_DEPS_GTK3 := libgtk-3-dev libwebkit2gtk-4.1-dev
DEBIAN_DEPS_GTK4 := libgtk-4-dev libwebkitgtk-6.0-dev
DEBIAN_DEPS_GIR := gobject-introspection libgirepository1.0-dev
DEBIAN_DEPS_MCP := libsoup-3.0-dev libjson-glib-dev libpng-dev

# Arch Linux (pacman)
ARCH_DEPS_TOOLS := gcc make pkgconf
ARCH_DEPS_REQUIRED := glib2 libyaml json-glib libsoup3 gdk-pixbuf2
ARCH_DEPS_GTK3 := gtk3 webkit2gtk-4.1
ARCH_DEPS_GTK4 := gtk4 webkitgtk-6.0
ARCH_DEPS_GIR := gobject-introspection
ARCH_DEPS_MCP := libsoup3 libdex json-glib libpng

# Install build dependencies (auto-detects distro)
.PHONY: install-deps
install-deps:
ifeq ($(DISTRO),fedora)
	sudo dnf install -y $(FEDORA_DEPS_TOOLS) $(FEDORA_DEPS_REQUIRED) \
		$(if $(filter gtk4,$(GTK_BACKEND)),$(FEDORA_DEPS_GTK4),$(FEDORA_DEPS_GTK3)) \
		$(if $(filter 1,$(BUILD_GIR)),$(FEDORA_DEPS_GIR)) \
		$(if $(filter 1,$(MCP)),$(FEDORA_DEPS_MCP))
else ifeq ($(DISTRO),debian)
	sudo apt-get update
	sudo apt-get install -y $(DEBIAN_DEPS_TOOLS) $(DEBIAN_DEPS_REQUIRED) \
		$(if $(filter gtk4,$(GTK_BACKEND)),$(DEBIAN_DEPS_GTK4),$(DEBIAN_DEPS_GTK3)) \
		$(if $(filter 1,$(BUILD_GIR)),$(DEBIAN_DEPS_GIR)) \
		$(if $(filter 1,$(MCP)),$(DEBIAN_DEPS_MCP))
else ifeq ($(DISTRO),arch)
	sudo pacman -S --needed --noconfirm $(ARCH_DEPS_TOOLS) $(ARCH_DEPS_REQUIRED) \
		$(if $(filter gtk4,$(GTK_BACKEND)),$(ARCH_DEPS_GTK4),$(ARCH_DEPS_GTK3)) \
		$(if $(filter 1,$(BUILD_GIR)),$(ARCH_DEPS_GIR)) \
		$(if $(filter 1,$(MCP)),$(ARCH_DEPS_MCP))
else
	$(error Unsupported distro "$(DISTRO_ID)". Override with: make DISTRO=fedora|debian|arch install-deps)
endif
