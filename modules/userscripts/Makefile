# Module Makefile - builds userscripts.so
#
# Invoked by the top-level `modules` target with OUTDIR, LIBDIR, CFLAGS
# (module cflags), and LDFLAGS (-shared -fPIC) passed in.
#
# js/gm-runtime.js (the GM API in the page) is embedded into the module as
# a C string constant. GM_xmlhttpRequest and downloads use libsoup;
# messages and values use json-glib.

MODULE_NAME := $(notdir $(CURDIR))
SRCS := $(wildcard *.c)
JS := js/gm-runtime.js
CC ?= gcc
PKG_CONFIG ?= pkg-config

# libgsurf link flags. Empty for STATIC=1 builds, where the binary is
# linked --export-dynamic and modules resolve gsurf_* from the executable.
LIBGSURF_LINK ?= -L$(LIBDIR) -lgsurf
DEP_LIBS := $(shell $(PKG_CONFIG) --libs libsoup-3.0 json-glib-1.0 2>/dev/null)

GENDIR := $(OUTDIR)/userscripts-gen
JS_HDR := $(GENDIR)/gsurf-userscripts-runtime-js.h

all: $(OUTDIR)/$(MODULE_NAME).so

# Embed the JS asset (the same sed idiom rules.mk and form_autofill use).
$(JS_HDR): $(JS)
	@mkdir -p $(GENDIR)
	@echo "  GEN     $@"
	@echo "/* Generated from modules/userscripts/js/ - do not edit. */" > $@
	@echo "static const gchar gsurf_userscripts_runtime_js[] =" >> $@
	@sed 's/\\/\\\\/g; s/"/\\"/g; s/^/"/; s/$$/\\n"/' $(JS) >> $@
	@echo ";" >> $@

$(OUTDIR)/$(MODULE_NAME).so: $(SRCS) $(JS_HDR) $(wildcard *.h) $(GSURF_HDRS)
	@mkdir -p $(OUTDIR)
	$(CC) $(CFLAGS) -I$(GENDIR) $(LDFLAGS) -o $@ $(SRCS) $(LIBGSURF_LINK) $(DEP_LIBS)

clean:
	rm -f $(OUTDIR)/$(MODULE_NAME).so
	rm -rf $(GENDIR)

.PHONY: all clean
