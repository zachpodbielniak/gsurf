# rules.mk - GSURF Build Rules
# Pattern rules and common build recipes

# All library/main objects depend on the generated version header
# ldconfig after a live install. Linux rebuilds its cache from ld.so.conf;
# FreeBSD's ldconfig run bare (or with a directory) *replaces* the loader
# hints with that list, dropping every directory ports registered (FFmpeg,
# gcc's runtime, ...) until the next boot -- -m merges LIBDIR in instead.
LDCONFIG = $(if $(filter FreeBSD,$(shell uname -s)),ldconfig -m $(LIBDIR),ldconfig)

$(LIB_OBJS) $(MAIN_OBJ): src/gsurf-version.h

# This source includes crispy.h, which includes crispy's generated version
# header. Let crispy's own build generate it before this object compiles,
# including when CRISPY_DIR points at an embedder's copy.
$(OBJDIR)/config/gsurf-config-compiler.o: | crispy-lib

# main.o (and its .d) depends on the generated embedded-config header
$(MAIN_OBJ) $(OBJDIR)/main.d: $(OUTDIR)/gsurf-default-config.h

# The keymap manager embeds the built-in profiles (data/keymap-profiles.yaml)
$(OBJDIR)/config/gsurf-keymap.o $(OBJDIR)/config/gsurf-keymap.d: $(OUTDIR)/gsurf-keymap-profiles.h

# Generic object compilation (handles src/ and all subdirs incl. backend/).
# -MMD -MP writes the object's header dependencies (.d) as it compiles, so
# a changed header (a struct gaining a member) rebuilds every object that
# includes it; the Makefile includes the .d files that exist.
$(OBJDIR)/%.o: src/%.c | $(BUILDDIR)/include/gsurf
	@$(MKDIR_P) $(@D)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

# Header dependency generation
$(OBJDIR)/%.d: src/%.c | $(BUILDDIR)/include/gsurf
	@$(MKDIR_P) $(@D)
	@$(CC) $(CFLAGS) -MM -MT '$(@:.d=.o)' $< > $@

# Test compilation
$(OBJDIR)/tests/%.o: tests/%.c
	@$(MKDIR_P) $(@D)
	$(CC) $(TEST_CFLAGS) -MMD -MP -c $< -o $@

# Module compilation (generic rule: modules/<name>/*.c -> modules/<name>.so)
$(OUTDIR)/modules/%.so: modules/%/*.c | $(OUTDIR)/modules
	@$(MKDIR_P) $(dir $@)
	$(CC) $(MODULE_CFLAGS) $(MODULE_LDFLAGS) -o $@ $^ $(LDFLAGS) -L$(OUTDIR) -lgsurf

# yaml-glib dependency compilation
$(OBJDIR)/deps/yaml-glib/src/%.o: $(YAMLGLIB_DIR)/src/%.c
	@$(MKDIR_P) $(@D)
	$(CC) $(CFLAGS) -c $< -o $@

# crispy dependency compilation (wired in Phase 3)
$(OBJDIR)/deps/crispy/src/%.o: deps/crispy/src/%.c deps/crispy/src/crispy-version.h
	@$(MKDIR_P) $(@D)
	$(CC) $(CFLAGS) -c $< -o $@

# Static library creation (merge gsurf objects + crispy archive via ar MRI)
$(OUTDIR)/$(LIB_STATIC): $(LIB_OBJS) $(YAMLGLIB_OBJS) $(CRISPY_LIB) | $(OUTDIR)
	@$(MKDIR_P) $(dir $@)
	@rm -f $@
	@{ echo "create $@"; \
	   for o in $(LIB_OBJS) $(YAMLGLIB_OBJS); do echo "addmod $$o"; done; \
	   echo "addlib $(CRISPY_LIB)"; \
	   echo "save"; echo "end"; } | $(AR) -M

# Shared library creation (links only the referenced crispy objects)
$(OUTDIR)/$(LIB_SHARED_FULL): $(LIB_OBJS) $(YAMLGLIB_OBJS) $(CRISPY_LIB) | $(OUTDIR)
	@$(MKDIR_P) $(dir $@)
	$(CC) $(LDFLAGS_SHARED) -o $@ $(LIB_OBJS) $(YAMLGLIB_OBJS) $(CRISPY_LIB) $(LDFLAGS)
	cd $(OUTDIR) && ln -sf $(LIB_SHARED_FULL) $(LIB_SHARED_MAJOR)
	cd $(OUTDIR) && ln -sf $(LIB_SHARED_MAJOR) $(LIB_SHARED)

# Executable linking.
ifeq ($(STATIC),1)
# Static: link the library objects directly into the binary. The gsurf and
# yaml-glib objects are pulled in --whole-archive so every GType/boxed/enum
# registration and yaml_* symbol the runtime modules rely on is present even
# when main.c doesn't reference it; crispy is linked normally (only the
# config-compiler objects it actually needs, not its readline-based REPL).
# --export-dynamic exposes those symbols so loaded module .so files resolve
# gsurf_*/yaml_* against the executable — one library instance, no
# libgsurf.so runtime dependency.
$(OUTDIR)/gsurf: $(MAIN_OBJ) $(LIB_OBJS) $(YAMLGLIB_OBJS) $(CRISPY_LIB)
	$(CC) -o $@ $(MAIN_OBJ) \
		-Wl,--whole-archive $(LIB_OBJS) $(YAMLGLIB_OBJS) -Wl,--no-whole-archive \
		$(CRISPY_LIB) $(LDFLAGS) -Wl,--export-dynamic
else
# Shared: link libgsurf.so (rpath $ORIGIN so it is found beside the binary).
$(OUTDIR)/gsurf: $(MAIN_OBJ) $(OUTDIR)/$(LIB_SHARED_FULL)
	$(CC) -o $@ $(MAIN_OBJ) -L$(OUTDIR) -lgsurf $(LDFLAGS) -Wl,-rpath,'$$ORIGIN'
endif

# gsurfctl: the control-socket client, a thin binary over libgsurf.
$(GSURFCTL_OBJ): tools/gsurfctl/gsurfctl.c src/gsurf-version.h | $(BUILDDIR)/include/gsurf
	@$(MKDIR_P) $(@D)
	$(CC) $(CFLAGS) -c $< -o $@

ifeq ($(STATIC),1)
$(OUTDIR)/gsurfctl: $(GSURFCTL_OBJ) $(OUTDIR)/$(LIB_STATIC)
	$(CC) -o $@ $(GSURFCTL_OBJ) $(OUTDIR)/$(LIB_STATIC) $(LDFLAGS)
else
$(OUTDIR)/gsurfctl: $(GSURFCTL_OBJ) $(OUTDIR)/$(LIB_SHARED_FULL)
	$(CC) -o $@ $(GSURFCTL_OBJ) -L$(OUTDIR) -lgsurf $(LDFLAGS) -Wl,-rpath,'$$ORIGIN'
endif

# GIR generation
$(OUTDIR)/$(GIR_FILE): $(LIB_SRCS) $(LIB_HDRS) | $(OUTDIR)/$(LIB_SHARED_FULL)
	$(GIR_SCANNER) \
		--namespace=$(GIR_NAMESPACE) \
		--nsversion=$(GIR_VERSION) \
		--library=gsurf \
		--library-path=$(OUTDIR) \
		--include=GLib-2.0 \
		--include=GObject-2.0 \
		--include=Gio-2.0 \
		--include=Json-1.0 \
		--pkg=glib-2.0 \
		--pkg=gobject-2.0 \
		--pkg=gio-2.0 \
		--pkg=json-glib-1.0 \
		--output=$@ \
		--warn-all \
		-Isrc \
		$(LIB_HDRS) $(LIB_SRCS)

# Typelib compilation
$(OUTDIR)/$(TYPELIB_FILE): $(OUTDIR)/$(GIR_FILE)
	$(GIR_COMPILER) --output=$@ $<

# Development include symlink so <gsurf/gsurf.h> resolves when crispy
# compiles a user C config against the in-tree headers.
$(BUILDDIR):
	@$(MKDIR_P) $(BUILDDIR)

$(BUILDDIR)/include/gsurf: | $(BUILDDIR)
	@$(MKDIR_P) $(BUILDDIR)/include
	@ln -sfn $(CURDIR)/src $(BUILDDIR)/include/gsurf

# Directory creation
$(OUTDIR):
	@$(MKDIR_P) $(OUTDIR)

$(OUTDIR)/modules:
	@$(MKDIR_P) $(OUTDIR)/modules

# pkg-config file generation
$(OUTDIR)/gsurf.pc: gsurf.pc.in | $(OUTDIR)
	sed \
		-e 's|@PREFIX@|$(PREFIX)|g' \
		-e 's|@LIBDIR@|$(LIBDIR)|g' \
		-e 's|@INCLUDEDIR@|$(INCLUDEDIR)|g' \
		-e 's|@VERSION@|$(VERSION)|g' \
		$< > $@

# Version header generation
src/gsurf-version.h: src/gsurf-version.h.in config.mk
	sed \
		-e 's|@GSURF_VERSION_MAJOR@|$(VERSION_MAJOR)|g' \
		-e 's|@GSURF_VERSION_MINOR@|$(VERSION_MINOR)|g' \
		-e 's|@GSURF_VERSION_MICRO@|$(VERSION_MICRO)|g' \
		-e 's|@GSURF_VERSION@|$(VERSION)|g' \
		$< > $@

# Crispy version header generation (for the vendored crispy sources)
deps/crispy/src/crispy-version.h: deps/crispy/src/crispy-version.h.in
	sed \
		-e 's|@CRISPY_VERSION_MAJOR@|0|g' \
		-e 's|@CRISPY_VERSION_MINOR@|1|g' \
		-e 's|@CRISPY_VERSION_MICRO@|0|g' \
		-e 's|@CRISPY_VERSION@|0.1.0|g' \
		$< > $@

# Default config header generation (embeds YAML + C config as string constants)
$(OUTDIR)/gsurf-default-config.h: data/default-config.yaml data/default-config.c | $(OUTDIR)
	@echo "  GEN     $@"
	@echo "static const gchar *default_yaml_config =" > $@
	@sed 's/\\/\\\\/g; s/"/\\"/g; s/^/"/; s/$$/\\n"/' data/default-config.yaml >> $@
	@echo ";" >> $@
	@echo "" >> $@
	@echo "static const gchar *default_c_config =" >> $@
	@sed 's/\\/\\\\/g; s/"/\\"/g; s/^/"/; s/$$/\\n"/' data/default-config.c >> $@
	@echo ";" >> $@

# Built-in keymap profiles header (embeds the YAML as a string constant)
$(OUTDIR)/gsurf-keymap-profiles.h: data/keymap-profiles.yaml | $(OUTDIR)
	@echo "  GEN     $@"
	@echo "static const gchar *gsurf_keymap_profiles_yaml =" > $@
	@sed 's/\\/\\\\/g; s/"/\\"/g; s/^/"/; s/$$/\\n"/' data/keymap-profiles.yaml >> $@
	@echo ";" >> $@

# Clean rules
.PHONY: clean clean-all
clean:
	rm -rf $(BUILDDIR)/$(BUILD_TYPE)
	rm -f src/gsurf-version.h
	rm -f deps/crispy/src/crispy-version.h

clean-all:
	rm -rf $(BUILDDIR)
	rm -f src/gsurf-version.h
	rm -f deps/crispy/src/crispy-version.h

# Installation rules
.PHONY: install install-lib install-bin install-headers install-pc install-gir install-modules install-desktop install-icon install-man install-gsurf-mcp install-gsurfctl
install: install-lib install-bin install-gsurfctl install-headers install-pc install-desktop install-icon install-man
ifeq ($(BUILD_GIR),1)
install: install-gir
endif
ifeq ($(BUILD_MODULES),1)
install: install-modules
endif
ifeq ($(MCP_AVAILABLE),1)
ifneq ($(wildcard tools/gsurf-mcp/Makefile),)
install: install-gsurf-mcp
endif
endif

ifeq ($(STATIC),1)
install-bin: $(MAIN_OBJ) $(LIB_OBJS) $(YAMLGLIB_OBJS) $(CRISPY_LIB)
	$(MKDIR_P) $(DESTDIR)$(BINDIR)
	$(CC) -o $(DESTDIR)$(BINDIR)/gsurf $(MAIN_OBJ) \
		-Wl,--whole-archive $(LIB_OBJS) $(YAMLGLIB_OBJS) -Wl,--no-whole-archive \
		$(CRISPY_LIB) $(LDFLAGS) -Wl,--export-dynamic
	chmod 755 $(DESTDIR)$(BINDIR)/gsurf
else
install-bin: $(MAIN_OBJ) $(OUTDIR)/$(LIB_SHARED_FULL)
	$(MKDIR_P) $(DESTDIR)$(BINDIR)
	$(CC) -o $(DESTDIR)$(BINDIR)/gsurf $(MAIN_OBJ) \
		-L$(OUTDIR) -lgsurf $(LDFLAGS) -Wl,-rpath,$(LIBDIR)
	chmod 755 $(DESTDIR)$(BINDIR)/gsurf
endif

# gsurfctl (relinked with the install rpath) and its bash completion,
# generated by the built binary itself.
install-gsurfctl: $(OUTDIR)/gsurfctl
	$(MKDIR_P) $(DESTDIR)$(BINDIR)
ifeq ($(STATIC),1)
	$(INSTALL_PROGRAM) $(OUTDIR)/gsurfctl $(DESTDIR)$(BINDIR)/gsurfctl
else
	$(CC) -o $(DESTDIR)$(BINDIR)/gsurfctl $(GSURFCTL_OBJ) \
		-L$(OUTDIR) -lgsurf $(LDFLAGS) -Wl,-rpath,$(LIBDIR)
	chmod 755 $(DESTDIR)$(BINDIR)/gsurfctl
endif
	$(MKDIR_P) $(DESTDIR)$(DATADIR)/bash-completion/completions
	$(OUTDIR)/gsurfctl --completion bash > $(DESTDIR)$(DATADIR)/bash-completion/completions/gsurfctl
	chmod 644 $(DESTDIR)$(DATADIR)/bash-completion/completions/gsurfctl

install-lib: $(OUTDIR)/$(LIB_STATIC) $(OUTDIR)/$(LIB_SHARED_FULL)
	$(MKDIR_P) $(DESTDIR)$(LIBDIR)
	$(INSTALL_DATA) $(OUTDIR)/$(LIB_STATIC) $(DESTDIR)$(LIBDIR)/
	$(INSTALL_PROGRAM) $(OUTDIR)/$(LIB_SHARED_FULL) $(DESTDIR)$(LIBDIR)/
	cd $(DESTDIR)$(LIBDIR) && ln -sf $(LIB_SHARED_FULL) $(LIB_SHARED_MAJOR)
	cd $(DESTDIR)$(LIBDIR) && ln -sf $(LIB_SHARED_MAJOR) $(LIB_SHARED)
	@if [ -z "$(DESTDIR)" ] && command -v ldconfig >/dev/null 2>&1; then \
		echo "Updating shared library cache..."; $(LDCONFIG); \
	fi

install-headers:
	$(MKDIR_P) $(DESTDIR)$(INCLUDEDIR)/gsurf
	@for h in $(LIB_HDRS); do \
		sub=$$(dirname $$h | sed 's|^src||; s|^/||'); \
		$(MKDIR_P) $(DESTDIR)$(INCLUDEDIR)/gsurf/$$sub; \
		$(INSTALL_DATA) $$h $(DESTDIR)$(INCLUDEDIR)/gsurf/$$sub/; \
	done

install-pc: $(OUTDIR)/gsurf.pc
	$(MKDIR_P) $(DESTDIR)$(PKGCONFIGDIR)
	$(INSTALL_DATA) $(OUTDIR)/gsurf.pc $(DESTDIR)$(PKGCONFIGDIR)/

install-gir: $(OUTDIR)/$(GIR_FILE) $(OUTDIR)/$(TYPELIB_FILE)
	$(MKDIR_P) $(DESTDIR)$(GIRDIR)
	$(MKDIR_P) $(DESTDIR)$(TYPELIBDIR)
	$(INSTALL_DATA) $(OUTDIR)/$(GIR_FILE) $(DESTDIR)$(GIRDIR)/
	$(INSTALL_DATA) $(OUTDIR)/$(TYPELIB_FILE) $(DESTDIR)$(TYPELIBDIR)/

install-modules:
	$(MKDIR_P) $(DESTDIR)$(MODULEDIR)
	@for mod in $(OUTDIR)/modules/*.so; do \
		if [ -f "$$mod" ]; then $(INSTALL_DATA) "$$mod" $(DESTDIR)$(MODULEDIR)/; fi \
	done
	@# A module's web-process extension (modules/<name>-webext/) must sit
	@# next to <name>.so: the module finds it relative to itself.
	@for ext in $(OUTDIR)/modules/*-webext/*.so; do \
		if [ -f "$$ext" ]; then \
			dir=$$(basename "$$(dirname "$$ext")"); \
			$(MKDIR_P) $(DESTDIR)$(MODULEDIR)/$$dir; \
			$(INSTALL_DATA) "$$ext" $(DESTDIR)$(MODULEDIR)/$$dir/; \
		fi \
	done

install-gsurf-mcp: gsurf-mcp
	$(MKDIR_P) $(DESTDIR)$(BINDIR)
	$(INSTALL_PROGRAM) $(OUTDIR)/gsurf-mcp $(DESTDIR)$(BINDIR)/

install-desktop:
	$(MKDIR_P) $(DESTDIR)$(DATADIR)/applications
	$(INSTALL_DATA) data/gsurf.desktop $(DESTDIR)$(DATADIR)/applications/

install-icon:
	$(MKDIR_P) $(DESTDIR)$(ICONDIR)/256x256/apps
	$(INSTALL_DATA) data/logo-256.png $(DESTDIR)$(ICONDIR)/256x256/apps/gsurf.png

install-man:
	$(MKDIR_P) $(DESTDIR)$(MANDIR)/man1
	sed 's|@DATADIR@|$(DATADIR)|g' data/gsurf.1 > $(DESTDIR)$(MANDIR)/man1/gsurf.1
	chmod 644 $(DESTDIR)$(MANDIR)/man1/gsurf.1
	sed 's|@DATADIR@|$(DATADIR)|g' data/gsurfctl.1 > $(DESTDIR)$(MANDIR)/man1/gsurfctl.1
	chmod 644 $(DESTDIR)$(MANDIR)/man1/gsurfctl.1

# Uninstall
.PHONY: uninstall
uninstall:
	rm -f $(DESTDIR)$(BINDIR)/gsurf
	rm -f $(DESTDIR)$(BINDIR)/gsurf-mcp
	rm -f $(DESTDIR)$(BINDIR)/gsurfctl
	rm -f $(DESTDIR)$(DATADIR)/bash-completion/completions/gsurfctl
	rm -f $(DESTDIR)$(MANDIR)/man1/gsurfctl.1
	rm -f $(DESTDIR)$(LIBDIR)/$(LIB_STATIC)
	rm -f $(DESTDIR)$(LIBDIR)/$(LIB_SHARED_FULL)
	rm -f $(DESTDIR)$(LIBDIR)/$(LIB_SHARED_MAJOR)
	rm -f $(DESTDIR)$(LIBDIR)/$(LIB_SHARED)
	rm -rf $(DESTDIR)$(INCLUDEDIR)/gsurf
	rm -f $(DESTDIR)$(PKGCONFIGDIR)/gsurf.pc
	rm -f $(DESTDIR)$(GIRDIR)/$(GIR_FILE)
	rm -f $(DESTDIR)$(TYPELIBDIR)/$(TYPELIB_FILE)
	rm -rf $(DESTDIR)$(MODULEDIR)
	rm -f $(DESTDIR)$(DATADIR)/applications/gsurf.desktop
	rm -f $(DESTDIR)$(ICONDIR)/256x256/apps/gsurf.png
	rm -f $(DESTDIR)$(MANDIR)/man1/gsurf.1

# ---------------------------------------------------------------------------
# Agent skill (/gsurf)
#
# skills/gsurf/ is copied (or, with SKILLS_LINK=1, symlinked from this tree)
# into $(AGENTS_HOME)/skills/gsurf and then symlinked from the Claude and
# Grok skills directories. A destination that exists but is not this skill
# (its SKILL.md has no `name: gsurf' line) is left alone and the install
# fails. Nothing is built, and `make install' does not install the skill.
# tests/test-install-skill.sh exercises all of this in a temporary HOME.
# ---------------------------------------------------------------------------

SKILL_NAME  := gsurf
SKILL_SRC   := $(CURDIR)/skills/$(SKILL_NAME)
SKILL_DST   := $(AGENTS_HOME)/skills/$(SKILL_NAME)
# Quoted one by one in the recipes, so the paths may contain spaces.
SKILL_LINKS := "$(CLAUDE_DIR)/skills/$(SKILL_NAME)" "$(GROK_DIR)/skills/$(SKILL_NAME)"

.PHONY: install-skill install-skills uninstall-skill uninstall-skills
install-skill:
	@test -f "$(SKILL_SRC)/SKILL.md" || { echo "missing $(SKILL_SRC)/SKILL.md"; exit 1; }
	@$(MKDIR_P) "$(AGENTS_HOME)/skills"
	@parent="$$(cd "$(AGENTS_HOME)/skills" && pwd -P)"; \
	src="$$(cd "$(SKILL_SRC)" && pwd -P)"; \
	if [ "$$parent/$(SKILL_NAME)" = "$$src" ]; then \
		echo "refusing: $(SKILL_DST) is this tree's skills/$(SKILL_NAME)"; exit 1; fi
	@dst="$(SKILL_DST)"; \
	if [ -L "$$dst" ]; then \
		if [ -e "$$dst" ] && ! grep -qx "name: $(SKILL_NAME)" "$$dst/SKILL.md" 2>/dev/null; then \
			echo "$$dst links to $$(readlink "$$dst"), not the $(SKILL_NAME) skill; leaving it"; exit 1; \
		fi; \
		rm -f "$$dst" || exit 1; \
	elif [ -e "$$dst" ]; then \
		grep -qx "name: $(SKILL_NAME)" "$$dst/SKILL.md" 2>/dev/null || \
			{ echo "$$dst exists and is not the $(SKILL_NAME) skill; leaving it"; exit 1; }; \
		rm -rf "$$dst" || exit 1; \
	fi; \
	if [ "$(SKILLS_LINK)" = "1" ]; then ln -s "$(SKILL_SRC)" "$$dst" || exit 1; \
	else cp -R "$(SKILL_SRC)" "$$dst" && chmod -R u+rwX,go+rX "$$dst" || exit 1; fi; \
	echo "  INSTALL $$dst"
	@parent="$$(cd "$(AGENTS_HOME)/skills" && pwd -P)"; \
	for link in $(SKILL_LINKS); do \
		$(MKDIR_P) "$$(dirname "$$link")"; \
		if [ "$$(cd "$$(dirname "$$link")" && pwd -P)" = "$$parent" ]; then \
			echo "  SKIP    $$link (the same directory as $(SKILL_DST))"; continue; \
		fi; \
		if [ -L "$$link" ]; then \
			t="$$(readlink "$$link")"; \
			if [ -e "$$link" ] && [ "$$t" != "$(SKILL_DST)" ] && [ "$$t" != "$(SKILL_SRC)" ] && \
			   ! grep -qx "name: $(SKILL_NAME)" "$$link/SKILL.md" 2>/dev/null; then \
				echo "$$link links to $$t, not the $(SKILL_NAME) skill; leaving it"; exit 1; \
			fi; \
			rm -f "$$link" || exit 1; \
		elif [ -e "$$link" ]; then \
			grep -qx "name: $(SKILL_NAME)" "$$link/SKILL.md" 2>/dev/null || \
				{ echo "$$link exists and is not the $(SKILL_NAME) skill; leaving it"; exit 1; }; \
			rm -rf "$$link" || exit 1; \
		fi; \
		ln -s "$(SKILL_DST)" "$$link" && echo "  LINK    $$link -> $(SKILL_DST)" || exit 1; \
	done

# Removes only this skill: links to the installed copy or to this tree (or
# to anything whose SKILL.md says `name: gsurf'), and copies whose SKILL.md
# says so. A foreign directory or link of the same name is left alone.
uninstall-skill:
	@parent="$$(cd "$(AGENTS_HOME)/skills" 2>/dev/null && pwd -P)"; \
	src="$$(cd "$(SKILL_SRC)" && pwd -P)"; \
	if [ -n "$$parent" ] && [ "$$parent/$(SKILL_NAME)" = "$$src" ]; then \
		echo "refusing: $(SKILL_DST) is this tree's skills/$(SKILL_NAME)"; exit 1; fi
	@for p in $(SKILL_LINKS) "$(SKILL_DST)"; do \
		if [ -L "$$p" ]; then \
			t="$$(readlink "$$p")"; \
			if [ "$$t" = "$(SKILL_DST)" ] || [ "$$t" = "$(SKILL_SRC)" ] || \
			   grep -qx "name: $(SKILL_NAME)" "$$p/SKILL.md" 2>/dev/null; then \
				rm -f "$$p" && echo "  REMOVE  $$p"; \
			else echo "  KEEP    $$p (not the $(SKILL_NAME) skill)"; fi; \
		elif [ -e "$$p" ] && grep -qx "name: $(SKILL_NAME)" "$$p/SKILL.md" 2>/dev/null; then \
			rm -rf "$$p" && echo "  REMOVE  $$p"; \
		elif [ -e "$$p" ]; then echo "  KEEP    $$p (not the $(SKILL_NAME) skill)"; fi; \
	done

install-skills: install-skill
uninstall-skills: uninstall-skill

# Always out of date, so the stamp above is re-evaluated every run.
.PHONY: FORCE
FORCE:
