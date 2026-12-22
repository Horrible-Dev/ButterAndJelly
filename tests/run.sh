#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Builds and runs the tests that need no console: a desktop compiler and
# libcurl (curl-config on PATH). From the repository's root: tests/run.sh
set -e
cd "$(dirname "$0")/.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
${CXX:-c++} -std=c++17 -Wall -Isrc $(curl-config --cflags) \
    tests/http_redirect_test.cpp src/platform/http_curl.cpp src/core/thread.cpp \
    $(curl-config --libs) -lpthread -o "$out/http_redirect_test"
"$out/http_redirect_test"
