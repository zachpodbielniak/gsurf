#!/usr/bin/env bash
# test-build-config.sh - regression tests for the LRG_BACKEND build plumbing
#
# Copyright (C) 2026 Zach Podbielniak
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Exercises the Makefile without compiling anything, against a STUB libregnum
# (a directory whose Makefile records how it was called and touches the
# archives), in a throwaway BUILDDIR, so it never touches the real build tree
# or a real libregnum:
#
#   1. libregnum is no submodule; LRG_DIR (older name: LIBREGNUM_DIR) defaults
#      to ../libregnum, and LRG_BACKEND=1 with nothing there is a hard error.
#   2. The LRG objects are ordered after the libregnum build, because graylib.h
#      includes graylib's generated grl-version.h; `make -n' builds nothing.
#   3. tools/lrg-lib.sh gets none of gsurf's own variables through, and with
#      LRG_BUILD=0 (an embedder) never builds in LRG_DIR.
#   4. Toggling LRG_BACKEND rebuilds objects without `make clean' (the
#      $(OBJDIR)/.build-flags stamp), and an unchanged configuration does not.
#   5. With LRG_3D=1 (the --lrg=3d scene, the default) libregnum's library is
#      built as well, and only when stale; the stamp records LRG_3D.
#
# Usage: tests/test-build-config.sh [make-program] [builddir] [variant-suffix]
#   variant-suffix is the build tree suffix of the calling make ("" for
#   GTK3, "-gtk4" for GTK_BACKEND=gtk4: objects live in <type>-gtk4/obj).
#   Run from the gsurf source root (`make test' does this).

set -o errexit
set -o nounset
set -o pipefail

# fail - print a TAP "not ok" with a reason and remember the failure
fail () {
	if [[ $# -ne 2 ]]
	then
		echo 'fail() requires 2 positional arguments'
		echo 'fail <name> <reason>'
		exit 2
	fi

	local name="${1}"
	local reason="${2}"

	echo "not ok - ${name}: ${reason}"
	failures=$((failures + 1))
}

# pass - print a TAP "ok"
pass () {
	if [[ $# -ne 1 ]]
	then
		echo 'pass() requires 1 positional argument'
		echo 'pass <name>'
		exit 2
	fi

	echo "ok - ${1}"
}

# run_make - run the gsurf Makefile hermetically (no parent MAKEFLAGS, so a
# surrounding `make -j LRG_BACKEND=1 test' cannot leak its variables in, neither
# through MAKEFLAGS nor through the environment)
run_make () {
	env -u MAKEFLAGS -u MFLAGS -u MAKELEVEL -u MAKEOVERRIDES \
		-u LRG_BACKEND -u LRG_BUILD -u LRG_DIR -u LRG_3D -u LIBREGNUM_DIR -u DEBUG \
		"${make_prog}" --no-print-directory "$@"
}

# make_stub - create a stub libregnum at <dir> whose Makefile appends its goals
# and command-line variables to <dir>/calls and only touches the archives
make_stub () {
	if [[ $# -ne 1 ]]
	then
		echo 'make_stub() requires 1 positional argument'
		echo 'make_stub <dir>'
		exit 2
	fi

	local dir="${1}"

	rm -rf -- "${dir}"
	mkdir -p "${dir}/deps/graylib/src" "${dir}/deps/graylib/deps/raylib/src" "${dir}/src"
	printf '/* stub */\n' > "${dir}/deps/graylib/src/graylib.h"
	printf '/* stub */\n' > "${dir}/deps/graylib/deps/raylib/src/raylib.h"
	printf '/* stub */\n' > "${dir}/src/libregnum.h"
	cat > "${dir}/Makefile" <<'MK'
.PHONY: deps deps-graylib lib
deps deps-graylib:
	@echo '$(MAKECMDGOALS) $(MAKEOVERRIDES)'$${BUILDDIR:+" BUILDDIR=$$BUILDDIR"} >> calls
	@mkdir -p deps/graylib/build/lib
	@touch deps/graylib/build/lib/libgraylib.a deps/graylib/deps/raylib/src/libraylib.a
lib:
	@echo '$(MAKECMDGOALS) $(MAKEOVERRIDES)'$${BUILDDIR:+" BUILDDIR=$$BUILDDIR"} >> calls
	@mkdir -p build/release/lib
	@touch build/release/lib/liblibregnum.a
MK
	: > "${dir}/calls"
}

make_prog="${1:-make}"
failures=0
# A fixed scratch tree under build/ (gitignored, removed by `make clean-all'):
# every check below resets what it relies on, so nothing has to be deleted.
build_dir="${2:-build}"
[[ "${build_dir}" == /* ]] || build_dir="${PWD}/${build_dir}"
work="${build_dir}/build-config-test"
# The tree suffix of the configuration the nested makes inherit.
sfx="${3:-}"
mkdir -p "${work}"

if [[ ! -f Makefile || ! -d src/backend/lrg ]]
then
	echo 'test-build-config.sh must run from the gsurf source root'
	exit 2
fi

echo '# build-config: LRG_BACKEND plumbing'

# --- 1. where libregnum comes from ---------------------------------------------
name='libregnum is no submodule'
if grep -q libregnum .gitmodules
then
	fail "${name}" '.gitmodules names it'
else
	pass "${name}"
fi

name='LRG_DIR defaults to ../libregnum'
want_dir="$(cd .. && pwd)/libregnum"
out="$(run_make -p -n help 2>/dev/null | sed -n 's/^LIBREGNUM_DIR := //p' | head -n 1)"
if [[ "${out}" != "${want_dir}" ]]
then
	fail "${name}" "got '${out}'"
else
	pass "${name}"
fi

name='LIBREGNUM_DIR still names it'
out="$(run_make -p -n help LIBREGNUM_DIR=/elsewhere 2>/dev/null | grep -c -- '/elsewhere/deps/graylib/src' || true)"
if [[ "${out}" -eq 0 ]]
then
	fail "${name}" 'the older variable was ignored'
else
	pass "${name}"
fi

name='missing libregnum is a hard error'
mkdir -p "${work}/empty"
if out="$(run_make -n LRG_BACKEND=1 LRG_DIR="${work}/empty" BUILDDIR="${work}/b1" lib 2>&1)"
then
	fail "${name}" 'make succeeded without libregnum'
elif [[ "${out}" != *"there is none at LRG_DIR=${work}/empty"* ]]
then
	fail "${name}" "unexpected message: ${out}"
else
	pass "${name}"
fi

# --- 2./3. graylib is built first, once, with none of our variables ------------
stub="${work}/stub"
make_stub "${stub}"
view_o="${work}/b2/release${sfx}/obj/backend/lrg/gsurf-lrg-view.o"

name='LRG objects are ordered after the libregnum build'
if ! out="$(run_make -n LRG_BACKEND=1 LRG_3D=0 LRG_DIR="${stub}" \
	BUILDDIR="${work}/b2" "${view_o}" 2>&1)"
then
	fail "${name}" "make -n failed: ${out}"
else
	lrg_line="$(grep -n -- 'tools/lrg-lib.sh' <<< "${out}" | head -n 1 | cut -d: -f1 || true)"
	cc_line="$(grep -n -- "-o ${view_o}" <<< "${out}" | head -n 1 | cut -d: -f1 || true)"
	if [[ -z "${lrg_line}" || -z "${cc_line}" ]] || (( lrg_line >= cc_line ))
	then
		fail "${name}" "libregnum (${lrg_line:-none}) not before the compile (${cc_line:-none})"
	elif [[ -s "${stub}/calls" ]]
	then
		fail "${name}" 'make -n built libregnum'
	else
		pass "${name}"
	fi
fi

name='LRG_BUILD=0 never builds, and wants the archives'
if run_make LRG_BACKEND=1 LRG_BUILD=0 LRG_DIR="${stub}" BUILDDIR="${work}/b2" lrg-lib > /dev/null 2>&1
then
	fail "${name}" 'a missing archive was accepted'
elif [[ -s "${stub}/calls" ]]
then
	fail "${name}" "libregnum was built: $(cat "${stub}/calls")"
else
	pass "${name}"
fi

name='LRG_3D=0 builds only graylib, in release mode, without our variables'
run_make LRG_BACKEND=1 LRG_3D=0 LRG_DIR="${stub}" BUILDDIR="${work}/b2" DEBUG=1 \
	BUILD_GIR=1 lrg-lib > /dev/null 2>&1 || true
if [[ "$(cat "${stub}/calls")" != 'deps-graylib DEBUG=0' ]]
then
	fail "${name}" "calls: $(cat "${stub}/calls")"
else
	pass "${name}"
fi

# --- 4. the configuration stamp ------------------------------------------------
# Make one object look freshly built for LRG_BACKEND=0, then ask make (-q,
# nothing runs) whether it is up to date under each configuration.
name='LRG_BACKEND toggle rebuilds without make clean'
b3="${work}/b3"
backend_o="${b3}/release${sfx}/obj/core/gsurf-backend.o"
run_make -n BUILDDIR="${b3}" "${backend_o}" > /dev/null 2>&1 || true
stamp="${b3}/release${sfx}/obj/.build-flags"
if [[ ! -f "${stamp}" ]]
then
	fail "${name}" 'no .build-flags stamp was written'
else
	mkdir -p "$(dirname "${backend_o}")" "${b3}/include/gsurf"
	touch "${backend_o}"
	if ! run_make -q BUILDDIR="${b3}" "${backend_o}" > /dev/null 2>&1
	then
		fail "${name}" 'object not up to date under an unchanged configuration'
	elif run_make -q LRG_BACKEND=1 LRG_3D=0 LRG_DIR="${stub}" BUILDDIR="${b3}" \
		"${backend_o}" > /dev/null 2>&1
	then
		fail "${name}" 'object still up to date after LRG_BACKEND=0 -> 1'
	elif ! grep -q 'LRG_BACKEND=1' "${stamp}"
	then
		fail "${name}" 'stamp does not record LRG_BACKEND=1'
	else
		pass "${name}"
	fi
fi

# --- 5. the 3D build links libregnum itself ------------------------------------
name='LRG_3D=1 builds the libregnum library too, once'
: > "${stub}/calls"
for _ in 1 2
do
	run_make LRG_BACKEND=1 LRG_DIR="${stub}" BUILDDIR="${work}/b5" DEBUG=1 \
		BUILD_GIR=1 lrg-lib > /dev/null 2>&1 || true
done
if [[ "$(cat "${stub}/calls")" != $'deps DEBUG=0\nlib DEBUG=0' ]]
then
	fail "${name}" "calls: $(cat "${stub}/calls")"
else
	pass "${name}"
fi

name='LRG_BUILD=0 takes an existing archive as it is'
touch -d '+1 hour' "${stub}/src/libregnum.h"
: > "${stub}/calls"
if ! run_make LRG_BACKEND=1 LRG_BUILD=0 LRG_DIR="${stub}" BUILDDIR="${work}/b5" lrg-lib > /dev/null 2>&1 \
	|| [[ -s "${stub}/calls" ]]
then
	fail "${name}" "calls: $(cat "${stub}/calls")"
else
	pass "${name}"
fi

name='LRG_3D is part of the configuration stamp'
if ! grep -q 'LRG_3D=1' "${work}/b5/debug${sfx}/obj/.build-flags" 2>/dev/null
then
	fail "${name}" 'stamp does not record LRG_3D=1'
else
	pass "${name}"
fi

if [[ "${failures}" -gt 0 ]]
then
	echo "# ${failures} build-config test(s) failed"
	exit 1
fi
echo '# all build-config tests passed'
