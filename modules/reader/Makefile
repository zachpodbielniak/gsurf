# Module Makefile - builds reader.so
#
# Invoked by the top-level `modules` target with OUTDIR, LIBDIR, CFLAGS
# (module cflags), and LDFLAGS (-shared -fPIC) passed in.
#
# The page engine (js/reader.js) and the vendored Mozilla Readability
# (vendor/Readability-$(READABILITY_VERSION).js and
# vendor/Readability-readerable-$(READABILITY_VERSION).js, see
# vendor/PROVENANCE.org) are compiled into reader.so as a compressed
# GResource, so the module ships as a single file and reads no assets at
# run time.

MODULE_NAME := $(notdir $(CURDIR))
SRCS := $(wildcard *.c)
CC ?= gcc
PKG_CONFIG ?= pkg-config
GLIB_COMPILE_RESOURCES ?= $(shell $(PKG_CONFIG) --variable=glib_compile_resources gio-2.0 2>/dev/null)
ifeq ($(GLIB_COMPILE_RESOURCES),)
GLIB_COMPILE_RESOURCES := glib-compile-resources
endif

READABILITY_VERSION := 0.6.0
JS := js/reader.js vendor/Readability-$(READABILITY_VERSION).js \
	vendor/Readability-readerable-$(READABILITY_VERSION).js

# libgsurf link flags. Empty for STATIC=1 builds, where the binary is
# linked --export-dynamic and modules resolve gsurf_* from the executable.
LIBGSURF_LINK ?= -L$(LIBDIR) -lgsurf

GENDIR := $(OUTDIR)/reader-gen
RES_XML := $(GENDIR)/gsurf-reader.gresource.xml
RES_C := $(GENDIR)/gsurf-reader-resources.c
RES_H := $(GENDIR)/gsurf-reader-resources.h

all: $(OUTDIR)/$(MODULE_NAME).so

# The resource manifest is generated so the vendored file names follow
# READABILITY_VERSION; they are always served under fixed aliases.
$(RES_XML): Makefile
	@mkdir -p $(GENDIR)
	@echo "  GEN     $@"
	@printf '%s\n' \
		'<?xml version="1.0" encoding="UTF-8"?>' \
		'<gresources>' \
		'  <gresource prefix="/org/gsurf/reader">' \
		'    <file alias="reader.js" compressed="true">js/reader.js</file>' \
		'    <file alias="Readability.js" compressed="true">vendor/Readability-$(READABILITY_VERSION).js</file>' \
		'    <file alias="Readability-readerable.js" compressed="true">vendor/Readability-readerable-$(READABILITY_VERSION).js</file>' \
		'  </gresource>' \
		'</gresources>' > $@

$(RES_C): $(RES_XML) $(JS)
	@echo "  GEN     $@"
	@$(GLIB_COMPILE_RESOURCES) --sourcedir=. --target=$@ --generate-source \
		--internal --manual-register --c-name gsurf_reader_res $(RES_XML)

$(RES_H): $(RES_XML) $(JS)
	@echo "  GEN     $@"
	@$(GLIB_COMPILE_RESOURCES) --sourcedir=. --target=$@ --generate-header \
		--internal --manual-register --c-name gsurf_reader_res $(RES_XML)

$(OUTDIR)/$(MODULE_NAME).so: $(SRCS) $(RES_C) $(RES_H) $(wildcard *.h) $(GSURF_HDRS)
	@mkdir -p $(OUTDIR)
	$(CC) $(CFLAGS) -I$(GENDIR) $(LDFLAGS) -o $@ $(SRCS) $(RES_C) $(LIBGSURF_LINK)

clean:
	rm -f $(OUTDIR)/$(MODULE_NAME).so
	rm -rf $(GENDIR)

.PHONY: all clean
