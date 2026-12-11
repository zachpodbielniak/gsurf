#!/usr/bin/env bash
# gsurf - GObject surf
# Copyright (C) 2026  Zach Podbielniak
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# run-gui-cases.sh - run every case of a GTest GUI binary in its own process
#
# `make test-gui` uses this for the GTK4 build. Under the headless mutter
# that `xvfb-run` provides, a WebKitGTK 6 view in a *second* toplevel
# window of one process gets devicePixelRatio = Infinity (a NaN zoom level,
# 1px fonts): the window apparently never learns its output there. A
# headless gowl (wlroots) and real sessions do not do this, so it is the
# test display, not gsurf. Suites that build a fresh window per test case
# therefore run each case alone, which is also each case's real situation
# (one browser window). Every case still runs, through the same xvfb-run,
# and the first failure fails the suite.

set -euo pipefail

usage () {
	cat << 'EOF'
run-gui-cases.sh - run each GTest case of a GUI test binary in its own process

USAGE:
	run-gui-cases.sh [-h|--help] [--license] <test-binary>

The binary runs under `xvfb-run -a` once per case (`-p PATH`), with the
environment it is given (GSURF_TEST_GUI, LD_LIBRARY_PATH). Pass the binary
by a relative path from the source tree, as make does: WebKitGTK 6's
sandbox needs it.

EXIT STATUS:
	0 when every case passed, else the first failing case's status.

EXAMPLES:
	# What `make GTK_BACKEND=gtk4 test-gui` does for one suite
	GSURF_TEST_GUI=1 tests/run-gui-cases.sh build/release-gtk4/test-control-webkit

	# Its usage
	tests/run-gui-cases.sh --help
EOF
}

show_license () {
	cat << 'EOF'
run-gui-cases.sh - Copyright (C) 2026  Zach Podbielniak
This program is free software: you can redistribute it and/or modify it
under the terms of the GNU Affero General Public License, version 3 or later.
See <https://www.gnu.org/licenses/agpl-3.0.html>.
EOF
}

run_cases () {
	if [[ $# -ne 1 ]]
	then
		echo 'run_cases() requires 1 positional argument'
		echo 'run_cases <test-binary>'
		exit 1
	fi

	local binary="${1}"
	local case_path
	local -a cases

	if [[ ! -x "${binary}" ]]
	then
		echo "run-gui-cases.sh: ${binary}: not an executable" >&2
		exit 1
	fi

	# The binary's own list of test paths (GTest's -l): one per line, as
	# "/path" or, in TAP output (GLib's default), as "# /path".
	mapfile -t cases < <(xvfb-run -a "${binary}" -l | sed -n 's|^\(# \)\{0,1\}\(/.*\)$|\2|p')
	# Nothing to split (a suite compiled without its cases, such as
	# test-backend-lrg without LRG_BACKEND=1): run it once, as is.
	if [[ ${#cases[@]} -eq 0 ]]
	then
		xvfb-run -a "${binary}"
		return
	fi

	for case_path in "${cases[@]}"
	do
		[[ -n "${case_path}" ]] || continue
		xvfb-run -a "${binary}" -p "${case_path}"
	done
}

main () {
	case "${1:-}" in
		-h|--help)
			usage
			exit 0
			;;
		--license)
			show_license
			exit 0
			;;
		"")
			usage >&2
			exit 1
			;;
	esac
	run_cases "${1}"
}

main "$@"
