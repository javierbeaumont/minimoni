#!/bin/sh
# minimoni: zero-dependency system monitoring
#
# Copyright (C) 2026 Javier Beaumont <noreply@javier.beaumont.eus>
#
# This file is part of minimoni.
#
# minimoni is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# minimoni is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with minimoni. If not, see <https://www.gnu.org/licenses/>.

# Each clang-tidy run mirrors its binary's -std, -D and -I flags in the Makefile, with $generated
# in place of build/.
set -eu

sh tools/toolchain-image.sh tidy minimoni-toolchain-tidy
docker run --rm -v "$PWD":/work -w /work minimoni-toolchain-tidy sh -ec '
    generated=$(mktemp -d)
    sh tools/bundle.sh > "$generated/dashboard.html"
    xxd -i -n dashboard_index_html "$generated/dashboard.html" > "$generated/embed.h"

    status=0
    clang-tidy src/*.c -- \
        -std=c23 -DMINIMONI_VERSION=\"dev\" \
        -DSQLITE_THREADSAFE=1 -DSQLITE_DEFAULT_MEMSTATUS=0 -DSQLITE_LIKE_DOESNT_MATCH_BLOBS \
        -DNO_SSL -DNO_CGI -DNO_CACHING -DUSE_WEBSOCKET=0 -DUSE_IPV6=0 \
        -DNO_FILES -DNDEBUG \
        -Ivendor/bearssl/inc -Ivendor -Isrc -I"$generated" || status=1
    clang-tidy src/migrate/*.c -- \
        -std=c23 -DMINIMONI_VERSION=\"dev\" -Isrc/migrate || status=1

    exit "$status"
'
