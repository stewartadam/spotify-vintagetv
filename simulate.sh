#!/bin/sh
# SPDX-License-Identifier: MIT OR GPL-3.0-or-later
set -eu
cd "$(dirname "$0")"
mkdir -p build
sdl_flags=$(pkg-config --cflags --libs sdl2)
${CC:-cc} -std=c11 -Wall -Wextra -Werror -O2 -Isrc \
    simulator/main.c simulator/stream.c src/pattern.c src/tuning.c $sdl_flags -o build/vintagetv
if [ "${1:-}" = --spotify ]; then
    shift
    exec python3 simulator/spotify.py "$@"
fi
if [ "${1:-}" = --art ]; then
    exec python3 simulator/spotify.py "$@"
fi
exec build/vintagetv "$@"
