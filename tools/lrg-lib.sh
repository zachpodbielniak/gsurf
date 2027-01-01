#!/usr/bin/env bash
# Copyright (C) 2027 Zach Podbielniak
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# lrg-lib.sh - keep the libregnum checkout's archives current.
#
# libregnum is not a submodule: a build that asks for it (LRG_BACKEND=1)
# uses the checkout named by LRG_DIR, ../libregnum by default.  This builds
# what is missing or stale there, with libregnum's own default options, so
# what other projects link from the same checkout stays theirs.
#
# The same file is in gst, gsurf and screensavers, after lattice's and
# clawtilla's helpers.  Called by `make lrg-lib'; see config.mk.

set -euo pipefail

usage () {
	echo 'lrg-lib.sh: build the archives of a libregnum checkout when missing or stale'
	echo
	echo 'Usage:'
	echo '  LRG_DIR=<checkout> LRG_LIBS="<archive> ..." LRG_GOALS="<target> ..." lrg-lib.sh'
	echo '  lrg-lib.sh -h | --help | --license'
	echo
	echo 'Environment:'
	echo '  LRG_DIR      the libregnum checkout'
	echo '  LRG_LIBS     archives that must exist; the first is compared with the sources'
	echo '  LRG_SOURCES  folders with the sources of that archive'
	echo '  LRG_GOALS    libregnum make targets that build them, run in order'
	echo '  LRG_BUILD    0: never build there, and fail when an archive is missing'
	echo '  MAKE_CMD     the make to use (default: make)'
	echo
	echo 'Examples:'
	echo '  make LRG_BACKEND=1 lrg-lib'
	echo '  make LRG_BACKEND=1 LRG_DIR=/src/libregnum lrg-lib'
}

# stale_reason: prints why the archives need building, or nothing.
stale_reason () {
	local lib
	local -a libs sources

	read -r -a libs <<< "${LRG_LIBS}"
	read -r -a sources <<< "${LRG_SOURCES}"

	for lib in "${libs[@]}"
	do
		if [[ ! -f "${lib}" ]]
		then
			echo "${lib##*/} is missing"
			return
		fi
	done

	if [[ ${#sources[@]} -gt 0 ]] && [[ -n "$(find "${sources[@]}" \
		-name '*.[ch]' -newer "${libs[0]}" -print -quit)" ]]
	then
		echo "its sources are newer than ${libs[0]##*/}"
	fi
}

# rebuild: libregnum's own targets with its own defaults and none of ours; a
# DEBUG, ASAN or BUILDDIR from our command line would otherwise reach it.
# Through MAKEFLAGS, and through the environment too: make exports what it
# was given on its command line, and libregnum's make then exports its own
# BUILDDIR, by that name, to the makes of its dependencies.
rebuild () {
	local reason="${1}"
	local goal word
	local -a goals words
	local -a clean=(-u MAKEFLAGS -u MAKEOVERRIDES -u MFLAGS)

	read -r -a words <<< "${MAKEFLAGS:-}"
	for word in "${words[@]}"
	do
		if [[ "${word}" =~ ^([A-Za-z_][A-Za-z0-9_]*)[:+?]*= ]]
		then
			clean+=(-u "${BASH_REMATCH[1]}")
		fi
	done

	read -r -a goals <<< "${LRG_GOALS}"
	echo "Building libregnum in ${LRG_DIR}: ${reason}"
	for goal in "${goals[@]}"
	do
		env "${clean[@]}" "${MAKE_CMD:-make}" -C "${LRG_DIR}" \
			-j"$(getconf _NPROCESSORS_ONLN)" DEBUG=0 "${goal}"
	done
}

main () {
	local reason

	case "${1:-}" in
		-h|--help)
			usage
			exit 0
			;;
		--license)
			echo 'AGPL-3.0-or-later: https://www.gnu.org/licenses/agpl-3.0.html'
			exit 0
			;;
	esac

	: "${LRG_DIR:?LRG_DIR is not set}"
	: "${LRG_LIBS:?LRG_LIBS is not set}"
	: "${LRG_GOALS:?LRG_GOALS is not set}"
	: "${LRG_SOURCES:=}"

	reason=$(stale_reason)

	if [[ "${LRG_BUILD:-1}" == 0 ]]
	then
		# Whoever passed LRG_BUILD=0 builds libregnum, with options this
		# project does not know; only an absent archive is an error.
		if [[ "${reason}" == *'is missing' ]]
		then
			echo "lrg-lib: ${reason} in ${LRG_DIR}, and LRG_BUILD=0 says not to build it" >&2
			exit 1
		fi
		exit 0
	fi

	if [[ -n "${reason}" ]]
	then
		rebuild "${reason}"
	fi
}

main "$@"
