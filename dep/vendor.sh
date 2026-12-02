#!/bin/sh

# The C libraries the cargo crate compiles in (Cargo.toml, build.rs; ATT-54): their
# source at one pinned commit each, kept in the repo so every machine builds the
# same, as at-terminal keeps at-protocol (rio-vt/at-protocol/update.sh). Never edit
# dep/<name>/ by hand: change the pin, run this, commit what it wrote.
#
#   sh dep/vendor.sh [name...]      every library when none is named
#
# Where each pin is chosen:
#   at-protocol, logline  dep/vcpkg-overlay-ports/<name>/portfile.cmake (REF), the one
#                         place the Windows CMake build and the Mac and Linux builds
#                         (dep/fetch.sh) take it from too
#   libevent, utf8proc    this file: the commits vcpkg's registry builds at vcpkg.json's
#                         builtin-baseline (ports/libevent and ports/utf8proc there), so
#                         the CMake build and the cargo build compile the same source.
#                         Moving the baseline means moving these.
#
# <NAME>_URL (AT_PROTOCOL_URL, LOGLINE_URL, ...) names another copy, as fetch.sh
# takes: the work machines can't reach Forgejo and use the GitHub mirrors.

set -eu

here=$(cd "$(dirname "$0")" && pwd)

# vcpkg 9eec002df1cd109f8f104cd966a763daf9751489: libevent 2.1.12+20230128, utf8proc 2.12.0.
LIBEVENT_REF=4d85d28acdbb83bb60e500e9345bab757b64d6d1
UTF8PROC_REF=79cdd5ab40c79afa559f689ffc13b76812dee1ac

port_ref() {
	sed -n 's/^set(REF \([0-9a-f]\{40\}\))$/\1/p' "$here/vcpkg-overlay-ports/$1/portfile.cmake"
}

# fetch <name> <url> <ref> <path>...: the paths, at the commit, into dep/<name>/.
fetch() {
	name=$1 url=$2 ref=$3
	shift 3
	variable=$(echo "$name" | tr 'a-z-' 'A-Z_')_URL
	eval "url=\${$variable:-$url}"
	work=$(mktemp -d)
	git init -q "$work"
	GIT_TERMINAL_PROMPT=0 git -C "$work" fetch -q --depth 1 "$url" "$ref"
	git -C "$work" -c core.autocrlf=false -c advice.detachedHead=false checkout -q FETCH_HEAD
	rm -rf "$here/$name"
	mkdir -p "$here/$name"
	for path in "$@"; do
		mkdir -p "$here/$name/$(dirname "$path")"
		cp -R "$work/$path" "$here/$name/$path"
	done
	echo "$ref" >"$here/$name/.ref"
	rm -rf "$work"
	echo "$name is at $ref"
}

# libevent's configure step over the whole fetched tree, for the two headers it
# writes (evconfig-private.h, event2/event-config.h), on the machine running this:
# msvc/ on Windows (the Visual Studio generator, so no build environment is needed
# first), linux/ on Linux. Each is marked with the commit it was configured at
# (<dir>/.ref), which build.rs checks, so a pin moved on one machine fails the
# build on the other until this runs there too.
libevent_configure() {
	cmake=$(command -v cmake || true)
	case $(uname -s) in
	MINGW* | MSYS* | CYGWIN*)
		dir=msvc
		vs="/c/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools"
		[ -n "$cmake" ] || cmake="$vs/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe"
		set -- -G "Visual Studio 17 2022" -A x64
		;;
	Linux)
		dir=linux
		# No signalfd: libevent's main branch would read signals through one,
		# which blocks them in tmux's mask, and every pane and job inherits a
		# blocked mask (a killed session's programs never get SIGHUP). tmux's
		# signals are handlers, as libevent 2.1 gives them.
		set -- -DEVENT__HAVE_SYS_SIGNALFD_H=OFF
		;;
	*)
		# macOS: kqueue.c is vendored; its configuration comes with ATT-24.
		echo "vendor.sh: no libevent configuration for $(uname -s) yet (ATT-24)" >&2
		exit 1
		;;
	esac
	if [ -z "$cmake" ] || [ ! -x "$cmake" ]; then
		echo "vendor.sh: libevent's configuration needs cmake and a C compiler" >&2
		exit 1
	fi
	work=$(mktemp -d)
	build=$(mktemp -d)
	git init -q "$work"
	GIT_TERMINAL_PROMPT=0 git -C "$work" fetch -q --depth 1 "${LIBEVENT_URL:-https://github.com/libevent/libevent.git}" "$LIBEVENT_REF"
	git -C "$work" -c core.autocrlf=false -c advice.detachedHead=false checkout -q FETCH_HEAD
	"$cmake" -S "$work" -B "$build" "$@" \
	    -DEVENT__LIBRARY_TYPE=STATIC -DEVENT__DISABLE_OPENSSL=ON -DEVENT__DISABLE_MBEDTLS=ON \
	    -DEVENT__DISABLE_BENCHMARK=ON -DEVENT__DISABLE_TESTS=ON -DEVENT__DISABLE_REGRESS=ON \
	    -DEVENT__DISABLE_SAMPLES=ON >/dev/null
	rm -rf "${here:?}/libevent/$dir"
	mkdir -p "$here/libevent/$dir/event2"
	cp "$build/include/evconfig-private.h" "$here/libevent/$dir/"
	cp "$build/include/event2/event-config.h" "$here/libevent/$dir/event2/"
	echo "$LIBEVENT_REF" >"$here/libevent/$dir/.ref"
	rm -rf "$work" "$build"
	echo "libevent's $dir configuration is written"
}

vendor() {
	case $1 in
	at-protocol)
		fetch at-protocol https://forgejo.romaine.life/romaine-life/at-protocol.git \
		    "$(port_ref at-protocol)" include/at_protocol.h src/at_protocol.c
		;;
	logline)
		fetch logline https://forgejo.romaine.life/romaine-life/logline.git \
		    "$(port_ref logline)" c/logline.c c/logline.h
		;;
	libevent)
		# The core library as its CMakeLists.txt builds it (SRC_CORE), with its
		# headers: on Windows the wepoll backend, the IOCP and win32select files
		# and Windows threads; on Linux the epoll, poll, select and signal
		# backends; kqueue for macOS. build.rs picks each machine's
		# files. tmux uses none of the extras (http, dns, rpc). The commit is a
		# snapshot of libevent's main branch, which has no hand-written
		# configuration, so the two headers its configure step writes are
		# generated with libevent's own CMake and the options vcpkg's port passes
		# (libevent_configure). fetch replaces dep/libevent, so the other
		# machine's configuration is kept across it; its .ref says if it still
		# matches.
		keep=$(mktemp -d)
		for dir in msvc linux; do
			[ ! -d "$here/libevent/$dir" ] || cp -R "$here/libevent/$dir" "$keep/"
		done
		fetch libevent https://github.com/libevent/libevent.git "$LIBEVENT_REF" \
		    LICENSE include compat \
		    buffer.c bufferevent.c bufferevent_filter.c bufferevent_pair.c \
		    bufferevent_ratelim.c bufferevent_sock.c event.c evmap.c evthread.c \
		    evutil.c evutil_rand.c evutil_time.c watch.c listener.c log.c signal.c \
		    strlcpy.c epoll.c wepoll.c wepoll.h buffer_iocp.c bufferevent_async.c \
		    event_iocp.c win32select.c evthread_win32.c arc4random.c \
		    poll.c select.c kqueue.c \
		    bufferevent-internal.h changelist-internal.h defer-internal.h \
		    epolltable-internal.h evbuffer-internal.h event-internal.h \
		    evmap-internal.h evsignal-internal.h evthread-internal.h ht-internal.h \
		    iocp-internal.h ipv6-internal.h kqueue-internal.h log-internal.h \
		    mbedtls-compat.h minheap-internal.h mm-internal.h openssl-compat.h \
		    ratelim-internal.h ssl-compat.h strlcpy-internal.h time-internal.h \
		    util-internal.h
		for dir in msvc linux; do
			[ ! -d "$keep/$dir" ] || cp -R "$keep/$dir" "$here/libevent/"
		done
		rm -rf "$keep"
		libevent_configure
		;;
	utf8proc)
		fetch utf8proc https://github.com/JuliaStrings/utf8proc.git "$UTF8PROC_REF" \
		    LICENSE.md utf8proc.c utf8proc.h utf8proc_data.c
		;;
	*)
		echo "vendor.sh: no library called $1" >&2
		exit 1
		;;
	esac
}

if [ $# -eq 0 ]; then
	set -- at-protocol logline libevent utf8proc
fi
for name in "$@"; do
	vendor "$name"
done
