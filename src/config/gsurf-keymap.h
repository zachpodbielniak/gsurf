/*
 * gsurf-keymap.h - Key sequence keymaps and keymap profiles
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A #GsurfKeymap is a prefix tree of key sequences ("C-x C-f", "SPC b b")
 * bound to command strings ("find-file", "open https://example.com").
 *
 * A keymap *profile* (default, vim, doom, emacs, or one a config defines)
 * is a named set of keymaps, one per *state*:
 *
 *   - global: works everywhere, also while a text field has the focus
 *     (a sequence must then start with a key that has Ctrl, Alt or Super);
 *   - normal: works only while no text is being typed (modal NORMAL, or no
 *     focused field without the modal module);
 *   - leader: rooted at the profile's leader key (doom: SPC) in the normal
 *     state, and at its alt key (doom: M-SPC) in every state;
 *   - localleader: rooted at the local leader (doom: SPC m), plus per-site
 *     keymaps chosen by a host regex.
 *
 * A profile can inherit another, and it can turn modules on or off and
 * hand option overrides to modules that follow profiles (wmux: prefix and
 * root bindings). Each profile has three layers, applied in order: the
 * built-in definition, the user's config, and bindings made through the
 * API at run time (C config, embedders, the control socket).
 *
 * #GsurfKeymapManager owns the profiles and the active one, and feeds key
 * events through it: it tracks a pending prefix, takes the window's key
 * grab while one is pending, reports what may follow (for which-key) and
 * runs the bound command through gsurf_module_manager_execute_command().
 * See docs/keymap.org.
 */

#ifndef GSURF_KEYMAP_H
#define GSURF_KEYMAP_H

#include <glib-object.h>

#include "config/gsurf-config.h"

G_BEGIN_DECLS

typedef struct _GsurfWindow GsurfWindow;
typedef struct _GsurfView GsurfView;

/**
 * GSURF_KEYMAP_ERROR:
 *
 * The error domain of keymaps and profiles.
 */
#define GSURF_KEYMAP_ERROR (gsurf_keymap_error_quark())

/**
 * GsurfKeymapError:
 * @GSURF_KEYMAP_ERROR_NO_PROFILE: no profile has that name
 * @GSURF_KEYMAP_ERROR_BAD_STATE: not a state name
 * @GSURF_KEYMAP_ERROR_BAD_PROFILE: a profile definition is malformed
 * @GSURF_KEYMAP_ERROR_INHERIT_LOOP: profiles inherit each other in a loop
 *
 * Errors in %GSURF_KEYMAP_ERROR. Key notation errors use
 * %GSURF_KEYSEQ_ERROR.
 */
typedef enum {
	GSURF_KEYMAP_ERROR_NO_PROFILE,
	GSURF_KEYMAP_ERROR_BAD_STATE,
	GSURF_KEYMAP_ERROR_BAD_PROFILE,
	GSURF_KEYMAP_ERROR_INHERIT_LOOP
} GsurfKeymapError;

GQuark gsurf_keymap_error_quark(void);

/**
 * GsurfKeymapState:
 * @GSURF_KEYMAP_STATE_GLOBAL: every state, also while typing
 * @GSURF_KEYMAP_STATE_NORMAL: only while not typing
 * @GSURF_KEYMAP_STATE_LEADER: under the leader key
 * @GSURF_KEYMAP_STATE_LOCALLEADER: under the local leader key
 *
 * The keymaps of a profile.
 */
typedef enum {
	GSURF_KEYMAP_STATE_GLOBAL,
	GSURF_KEYMAP_STATE_NORMAL,
	GSURF_KEYMAP_STATE_LEADER,
	GSURF_KEYMAP_STATE_LOCALLEADER
} GsurfKeymapState;

/**
 * gsurf_keymap_state_from_string:
 * @name: "global", "normal", "leader" or "localleader"
 * @state: (out): the state
 *
 * Returns: %TRUE when @name is a state
 */
gboolean gsurf_keymap_state_from_string(const gchar *name, GsurfKeymapState *state);

/**
 * gsurf_keymap_state_to_string:
 * @state: a #GsurfKeymapState
 *
 * Returns: (transfer none): the state's name
 */
const gchar *gsurf_keymap_state_to_string(GsurfKeymapState state);

/**
 * GsurfKeymapMatch:
 * @GSURF_KEYMAP_MATCH_NONE: nothing is bound to the keys or below them
 * @GSURF_KEYMAP_MATCH_PREFIX: the keys are a prefix of longer sequences
 * @GSURF_KEYMAP_MATCH_COMMAND: the keys are bound to a command
 *
 * What a key sequence is in a keymap.
 */
typedef enum {
	GSURF_KEYMAP_MATCH_NONE,
	GSURF_KEYMAP_MATCH_PREFIX,
	GSURF_KEYMAP_MATCH_COMMAND
} GsurfKeymapMatch;

/* ------------------------------------------------------------------ */
/* GsurfKeymapEntry                                                    */
/* ------------------------------------------------------------------ */

#define GSURF_TYPE_KEYMAP_ENTRY (gsurf_keymap_entry_get_type())

/**
 * GsurfKeymapEntry:
 * @sequence: the whole key sequence ("C-x C-f")
 * @key: its last key ("C-f")
 * @command: (nullable): the bound command, %NULL for a prefix
 * @label: (nullable): a label given in the profile ("+buffer", "Save page")
 * @is_prefix: whether more keys follow (a prefix, which which-key shows
 *   as "+label")
 *
 * One binding or prefix of a keymap, as listed for which-key, help and
 * documentation.
 */
typedef struct {
	gchar    *sequence;
	gchar    *key;
	gchar    *command;
	gchar    *label;
	gboolean  is_prefix;
} GsurfKeymapEntry;

GType             gsurf_keymap_entry_get_type(void) G_GNUC_CONST;
GsurfKeymapEntry *gsurf_keymap_entry_copy(const GsurfKeymapEntry *entry);
void              gsurf_keymap_entry_free(GsurfKeymapEntry *entry);

/**
 * gsurf_keymap_entry_describe:
 * @entry: a #GsurfKeymapEntry
 *
 * What which-key shows for the entry: its label, else "+prefix" for a
 * prefix, else the description of the registered command or the action
 * it names (a command with arguments, or an unknown one, shows its own
 * text).
 *
 * Returns: (transfer full): the description
 */
gchar *gsurf_keymap_entry_describe(const GsurfKeymapEntry *entry);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(GsurfKeymapEntry, gsurf_keymap_entry_free)

/* ------------------------------------------------------------------ */
/* GsurfKeymap                                                         */
/* ------------------------------------------------------------------ */

#define GSURF_TYPE_KEYMAP (gsurf_keymap_get_type())

G_DECLARE_FINAL_TYPE(GsurfKeymap, gsurf_keymap, GSURF, KEYMAP, GObject)

/**
 * gsurf_keymap_new:
 *
 * Returns: (transfer full): an empty keymap
 */
GsurfKeymap *gsurf_keymap_new(void);

/**
 * gsurf_keymap_bind:
 * @self: a #GsurfKeymap
 * @sequence: keys separated by spaces ("C-x C-f")
 * @command: (nullable): the command, or %NULL / "" to unbind: the keymap
 *   then remembers that the sequence is unbound, so merging it over
 *   another keymap removes the sequence there (gsurf_keymap_merge())
 * @error: return location for a #GError
 *
 * Binds @sequence. Like Emacs, the last binding wins: binding a prefix
 * of existing sequences replaces them, and binding a sequence through a
 * bound key turns that key into a prefix.
 *
 * Returns: %TRUE on success, %FALSE with @error set for a bad sequence
 */
gboolean gsurf_keymap_bind(GsurfKeymap *self, const gchar *sequence,
                           const gchar *command, GError **error);

/**
 * gsurf_keymap_set_label:
 * @self: a #GsurfKeymap
 * @sequence: keys separated by spaces; a prefix or a binding
 * @label: (nullable): the label which-key shows, %NULL to remove it
 * @error: return location for a #GError
 *
 * Returns: %TRUE on success
 */
gboolean gsurf_keymap_set_label(GsurfKeymap *self, const gchar *sequence,
                                const gchar *label, GError **error);

/**
 * gsurf_keymap_lookup:
 * @self: a #GsurfKeymap
 * @keys: (array length=n_keys): canonical keys (gsurf_keyseq_parse())
 * @n_keys: how many keys of @keys to look up
 * @command: (out) (optional) (transfer none) (nullable): the command for
 *   %GSURF_KEYMAP_MATCH_COMMAND
 *
 * Returns: what the keys are in the keymap
 */
GsurfKeymapMatch gsurf_keymap_lookup(GsurfKeymap *self, const gchar *const *keys,
                                     guint n_keys, const gchar **command);

/**
 * gsurf_keymap_lookup_sequence:
 * @self: a #GsurfKeymap
 * @sequence: keys separated by spaces
 * @command: (out) (optional) (transfer none) (nullable): the command
 *
 * gsurf_keymap_lookup() for a written sequence. A sequence that does not
 * parse is %GSURF_KEYMAP_MATCH_NONE.
 *
 * Returns: what the sequence is in the keymap
 */
GsurfKeymapMatch gsurf_keymap_lookup_sequence(GsurfKeymap *self, const gchar *sequence,
                                              const gchar **command);

/**
 * gsurf_keymap_list_continuations:
 * @self: a #GsurfKeymap
 * @keys: (array length=n_keys) (nullable): a prefix
 * @n_keys: the length of @keys (0: the top level)
 *
 * The keys that may follow @keys, in the order they were bound, for
 * which-key.
 *
 * Returns: (transfer full) (element-type GsurfKeymapEntry): the entries;
 *   empty when @keys is not a prefix
 */
GPtrArray *gsurf_keymap_list_continuations(GsurfKeymap *self, const gchar *const *keys,
                                           guint n_keys);

/**
 * gsurf_keymap_list:
 * @self: a #GsurfKeymap
 *
 * Every binding (not prefixes, not unbinds), depth first in the order the
 * keys were bound.
 *
 * Returns: (transfer full) (element-type GsurfKeymapEntry): the bindings
 */
GPtrArray *gsurf_keymap_list(GsurfKeymap *self);

/**
 * gsurf_keymap_merge:
 * @self: the keymap to change
 * @other: the keymap laid over it
 * @root: (array length=n_root) (nullable): keys to root @other under
 *   (the leader key), or %NULL
 * @n_root: the length of @root
 *
 * Lays @other over @self under @root: its bindings replace, its unbinds
 * remove, and its labels are copied.
 */
void gsurf_keymap_merge(GsurfKeymap *self, GsurfKeymap *other,
                        const gchar *const *root, guint n_root);

/**
 * gsurf_keymap_get_n_bindings:
 * @self: a #GsurfKeymap
 *
 * Returns: the number of bound sequences
 */
guint gsurf_keymap_get_n_bindings(GsurfKeymap *self);

/* ------------------------------------------------------------------ */
/* GsurfKeymapManager                                                  */
/* ------------------------------------------------------------------ */

/**
 * GSURF_KEYMAP_DEFAULT_PROFILE:
 *
 * The profile in effect when nothing chose one: gsurf's keys before
 * profiles existed, unchanged.
 */
#define GSURF_KEYMAP_DEFAULT_PROFILE "default"

/**
 * GsurfKeymapFeed:
 * @GSURF_KEYMAP_FEED_NONE: the key is not the keymap's; route it as usual
 *   (also a key that does not continue a passthrough prefix, and ends it)
 * @GSURF_KEYMAP_FEED_PENDING: the key started or continued a prefix
 * @GSURF_KEYMAP_FEED_DONE: the key completed or ended a sequence (a
 *   command ran, or the sequence was undefined or cancelled)
 * @GSURF_KEYMAP_FEED_PENDING_PASS: the key started a passthrough prefix
 *   (a profile's `passthrough:`, such as C-c in doom and emacs): the
 *   sequence is pending AND the key goes on to the page as usual, so
 *   Ctrl+C still copies (since 0.10.0)
 *
 * What gsurf_keymap_manager_feed_key() did with a key. The caller
 * consumes the key for %GSURF_KEYMAP_FEED_PENDING and
 * %GSURF_KEYMAP_FEED_DONE, and lets it through for
 * %GSURF_KEYMAP_FEED_NONE and %GSURF_KEYMAP_FEED_PENDING_PASS.
 */
typedef enum {
	GSURF_KEYMAP_FEED_NONE,
	GSURF_KEYMAP_FEED_PENDING,
	GSURF_KEYMAP_FEED_DONE,
	GSURF_KEYMAP_FEED_PENDING_PASS
} GsurfKeymapFeed;

/**
 * GSURF_KEYMAP_PASSTHROUGH_DELAY_MS:
 *
 * How long a passthrough prefix (C-c) waits before the echo area shows
 * what may follow it: usually it was only a copy.
 *
 * Since: 0.10.0
 */
#define GSURF_KEYMAP_PASSTHROUGH_DELAY_MS 600

#define GSURF_TYPE_KEYMAP_MANAGER (gsurf_keymap_manager_get_type())

G_DECLARE_FINAL_TYPE(GsurfKeymapManager, gsurf_keymap_manager, GSURF, KEYMAP_MANAGER, GObject)

/**
 * gsurf_keymap_manager_get_default:
 *
 * The process-wide manager, created on first use with the built-in
 * profiles loaded and %GSURF_KEYMAP_DEFAULT_PROFILE active.
 *
 * Returns: (transfer none): the manager
 */
GsurfKeymapManager *gsurf_keymap_manager_get_default(void);

/**
 * gsurf_keymap_manager_new:
 *
 * A manager of its own (tests, a second embedding), with the built-in
 * profiles loaded.
 *
 * Returns: (transfer full): a new manager
 */
GsurfKeymapManager *gsurf_keymap_manager_new(void);

/**
 * gsurf_keymap_manager_get_builtin_yaml:
 *
 * The YAML the built-in profiles are defined in (data/keymap-profiles.yaml,
 * compiled in).
 *
 * Returns: (transfer none): the YAML text
 */
const gchar *gsurf_keymap_manager_get_builtin_yaml(void);

/**
 * gsurf_keymap_manager_set_use_user_config:
 * @self: a #GsurfKeymapManager
 * @use: whether gsurf_keymap_manager_load_config() reads the user's
 *   `keymap:` section
 *
 * An embedder that owns the keys passes %FALSE before the config is
 * loaded: the user's profile choice and profile overrides are then
 * ignored, and only the built-in profiles and the embedder's own API
 * bindings apply. Default %TRUE.
 */
void     gsurf_keymap_manager_set_use_user_config(GsurfKeymapManager *self, gboolean use);
gboolean gsurf_keymap_manager_get_use_user_config(GsurfKeymapManager *self);

/**
 * gsurf_keymap_manager_load_config:
 * @self: a #GsurfKeymapManager
 * @config: the configuration
 *
 * Replaces the config layer of every profile with the `keymap.profiles`
 * sections of @config, takes `keymap.which_key_delay`, and switches to
 * `keymap.profile` when it is set. Does nothing (but the switch to the
 * config's profile) when gsurf_keymap_manager_get_use_user_config() is
 * %FALSE: then nothing of the config applies. Problems are reported as
 * warnings and skipped.
 */
void gsurf_keymap_manager_load_config(GsurfKeymapManager *self, GsurfConfig *config);

/**
 * gsurf_keymap_manager_load_profiles_from_data:
 * @self: a #GsurfKeymapManager
 * @data: YAML with a `profiles:` mapping (the schema of
 *   data/keymap-profiles.yaml)
 * @length: the length of @data, or -1
 * @error: return location for a #GError
 *
 * Adds the profiles in @data to the API layer (an embedder's own
 * profiles, or overrides of built-in ones). Problems inside a profile are
 * warnings; only YAML that does not parse is an error.
 *
 * Returns: %TRUE on success
 */
gboolean gsurf_keymap_manager_load_profiles_from_data(GsurfKeymapManager *self,
                                                      const gchar *data, gssize length,
                                                      GError **error);

/**
 * gsurf_keymap_manager_list_profiles:
 * @self: a #GsurfKeymapManager
 *
 * Returns: (transfer full) (array zero-terminated=1): the profile names,
 *   built-in ones first in their order, then the others by name
 */
gchar **gsurf_keymap_manager_list_profiles(GsurfKeymapManager *self);

/**
 * gsurf_keymap_manager_has_profile:
 * @self: a #GsurfKeymapManager
 * @name: a profile name
 *
 * Returns: whether a profile named @name exists
 */
gboolean gsurf_keymap_manager_has_profile(GsurfKeymapManager *self, const gchar *name);

/**
 * gsurf_keymap_manager_get_profile_description:
 * @self: a #GsurfKeymapManager
 * @name: a profile name
 *
 * Returns: (transfer none) (nullable): its description
 */
const gchar *gsurf_keymap_manager_get_profile_description(GsurfKeymapManager *self,
                                                          const gchar *name);

/**
 * gsurf_keymap_manager_set_profile:
 * @self: a #GsurfKeymapManager
 * @name: the profile to make active
 * @error: return location for a #GError
 *
 * Switches profiles at run time: cancels a pending sequence, applies the
 * profile's module switches (`modules.NAME.enabled`, a module not named
 * goes back to its configured state) and emits
 * #GsurfKeymapManager::profile-changed, on which modules that follow
 * profiles (wmux) re-read gsurf_keymap_manager_get_module_overrides().
 *
 * Returns: %TRUE on success, %FALSE when there is no such profile or it
 *   inherits in a loop
 */
gboolean gsurf_keymap_manager_set_profile(GsurfKeymapManager *self, const gchar *name,
                                          GError **error);

/**
 * gsurf_keymap_manager_get_profile:
 * @self: a #GsurfKeymapManager
 *
 * Returns: (transfer none): the active profile's name
 */
const gchar *gsurf_keymap_manager_get_profile(GsurfKeymapManager *self);

/**
 * gsurf_keymap_manager_cycle_profile:
 * @self: a #GsurfKeymapManager
 *
 * Switches to the next profile of gsurf_keymap_manager_list_profiles(),
 * wrapping around.
 *
 * Returns: (transfer none): the profile now active
 */
const gchar *gsurf_keymap_manager_cycle_profile(GsurfKeymapManager *self);

/**
 * gsurf_keymap_manager_bind:
 * @self: a #GsurfKeymapManager
 * @profile: a profile; one that does not exist is created (empty,
 *   inheriting nothing)
 * @state: "global", "normal", "leader" or "localleader"
 * @sequence: keys separated by spaces; for "leader" and "localleader"
 *   relative to the leader key ("b b" under SPC is SPC b b)
 * @command: (nullable): the command, or %NULL / "" to unbind
 * @error: return location for a #GError
 *
 * Binds in the API layer, over the built-in and config layers. Takes
 * effect at the next key. This is what a C config and an embedder call;
 * the control socket's keymap.bind too. Not saved anywhere.
 *
 * Returns: %TRUE on success
 */
gboolean gsurf_keymap_manager_bind(GsurfKeymapManager *self, const gchar *profile,
                                   const gchar *state, const gchar *sequence,
                                   const gchar *command, GError **error);

/**
 * gsurf_keymap_manager_bind_module:
 * @self: a #GsurfKeymapManager
 * @module: the module's name ("modal")
 * @state: "global" or "normal"
 * @sequence: keys separated by spaces ("g g")
 * @command: (nullable): the command, or %NULL / "" to unbind
 * @error: return location for a #GError
 *
 * A binding a module contributes while it runs, in every profile, below
 * the profiles' own layers: a profile, the config or
 * gsurf_keymap_manager_bind() may bind the same sequence over it, and a
 * profile's sequences share prefixes with it ("g h" from a config next to
 * modal's "g g" and "g t" under one `g`). This is how a module binds key
 * sequences instead of parsing them itself; it removes them with
 * gsurf_keymap_manager_unbind_module() when it stops or changes its keys.
 *
 * Returns: %TRUE on success
 *
 * Since: 0.8.1
 */
gboolean gsurf_keymap_manager_bind_module(GsurfKeymapManager *self, const gchar *module,
                                          const gchar *state, const gchar *sequence,
                                          const gchar *command, GError **error);

/**
 * gsurf_keymap_manager_unbind_module:
 * @self: a #GsurfKeymapManager
 * @module: the module's name
 *
 * Removes every binding @module made with gsurf_keymap_manager_bind_module().
 * A sequence half typed in one of them is cancelled.
 *
 * Since: 0.8.1
 */
void gsurf_keymap_manager_unbind_module(GsurfKeymapManager *self, const gchar *module);

/**
 * gsurf_keymap_manager_bind_site:
 * @self: a #GsurfKeymapManager
 * @profile: a profile (created when missing)
 * @match: a case-insensitive regex matched against the page's host
 *   (`(^|\.)github\.com$`)
 * @sequence: keys under the local leader
 * @command: (nullable): the command, or %NULL / "" to unbind
 * @error: return location for a #GError
 *
 * A local leader binding for pages whose host matches @match.
 *
 * Returns: %TRUE on success
 */
gboolean gsurf_keymap_manager_bind_site(GsurfKeymapManager *self, const gchar *profile,
                                        const gchar *match, const gchar *sequence,
                                        const gchar *command, GError **error);

/**
 * gsurf_keymap_manager_build_keymap:
 * @self: a #GsurfKeymapManager
 * @profile: (nullable): a profile, %NULL for the active one
 * @normal: %TRUE for the keys of the normal state (not typing), %FALSE
 *   for the keys that work while typing
 * @host: (nullable): the page's host, for site keymaps under the local
 *   leader
 * @error: return location for a #GError
 *
 * The keymap in effect: every layer of the profile and of the profiles it
 * inherits, the leader and local leader keymaps rooted at their keys.
 *
 * Returns: (transfer full) (nullable): the keymap, or %NULL with @error set
 */
GsurfKeymap *gsurf_keymap_manager_build_keymap(GsurfKeymapManager *self, const gchar *profile,
                                               gboolean normal, const gchar *host,
                                               GError **error);

/**
 * gsurf_keymap_manager_get_module_overrides:
 * @self: a #GsurfKeymapManager
 * @module: a module name ("wmux")
 *
 * The active profile's `modules.MODULE` options, merged over the profiles
 * it inherits (two levels deep, so `root_bindings` entries merge too).
 * The `enabled` member is the manager's own (it activates and deactivates
 * the module); the rest is for the module.
 *
 * Returns: (transfer none) (nullable) (type gpointer): a YamlMapping*,
 *   or %NULL when the profile changes nothing for @module
 */
gpointer gsurf_keymap_manager_get_module_overrides(GsurfKeymapManager *self,
                                                   const gchar *module);

/**
 * gsurf_keymap_manager_set_which_key_delay:
 * @self: a #GsurfKeymapManager
 * @delay_ms: how long a prefix waits before the continuations are listed;
 *   0 lists them at once, -1 never (the typed keys are still echoed)
 */
void gsurf_keymap_manager_set_which_key_delay(GsurfKeymapManager *self, gint delay_ms);
gint gsurf_keymap_manager_get_which_key_delay(GsurfKeymapManager *self);

/**
 * gsurf_keymap_manager_feed_key:
 * @self: a #GsurfKeymapManager
 * @window: the window the key was pressed in
 * @view: (nullable): its active view
 * @keyval: a GDK keyval
 * @state: a #GsurfKeyMod mask
 * @typing: whether the key is text for a focused field (the normal
 *   state's keymaps are then off, and a sequence may only start with a
 *   key carrying Ctrl, Alt or Super)
 *
 * Feeds one key event through the active profile. A key that starts or
 * continues a sequence takes @window's key grab until the sequence ends,
 * so the next key reaches the keymap even in a focused field. C-g (and
 * ESC) while a prefix is pending cancels it; a key no sequence continues
 * with ends it as undefined. A completed sequence runs its command with
 * gsurf_module_manager_execute_command().
 *
 * Returns: what was done with the key
 */
GsurfKeymapFeed gsurf_keymap_manager_feed_key(GsurfKeymapManager *self, GsurfWindow *window,
                                              GsurfView *view, guint keyval, guint state,
                                              gboolean typing);

/**
 * gsurf_keymap_manager_is_pending:
 * @self: a #GsurfKeymapManager
 *
 * Returns: whether a prefix is waiting for its next key
 */
gboolean gsurf_keymap_manager_is_pending(GsurfKeymapManager *self);

/**
 * gsurf_keymap_manager_get_pending_sequence:
 * @self: a #GsurfKeymapManager
 *
 * Returns: (transfer full) (nullable): the keys typed so far ("C-x"), or
 *   %NULL when nothing is pending
 */
gchar *gsurf_keymap_manager_get_pending_sequence(GsurfKeymapManager *self);

/**
 * gsurf_keymap_manager_cancel:
 * @self: a #GsurfKeymapManager
 *
 * Drops a pending prefix (a click, another view becoming active) and
 * releases the key grab. Does nothing when nothing is pending.
 */
void gsurf_keymap_manager_cancel(GsurfKeymapManager *self);

/**
 * gsurf_keymap_manager_show_message:
 * @self: a #GsurfKeymapManager
 * @window: (nullable): the window the message is for
 * @text: a short message ("Quit", "Keymap profile: doom")
 *
 * Shows @text in the echo area: emits #GsurfKeymapManager::message, which
 * the minibuffer (or an embedder's own echo area) displays. Commands use
 * it for their feedback.
 */
void gsurf_keymap_manager_show_message(GsurfKeymapManager *self, GsurfWindow *window,
                                       const gchar *text);

/**
 * gsurf_keymap_manager_describe_bindings:
 * @self: a #GsurfKeymapManager
 * @profile: (nullable): a profile, %NULL for the active one
 *
 * Every sequence the profile binds, in both states, as keybind help rows
 * (source "keymap:PROFILE", the description from the label or action).
 *
 * Returns: (transfer full) (element-type GsurfKeybindHelp): the rows
 */
GPtrArray *gsurf_keymap_manager_describe_bindings(GsurfKeymapManager *self,
                                                  const gchar *profile);

G_END_DECLS

#endif /* GSURF_KEYMAP_H */
