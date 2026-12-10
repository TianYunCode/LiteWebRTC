#!/bin/sh
set -eu

build_dir=${1:-build}
if [ "$#" -gt 0 ]; then shift; fi
cmake -S . -B "$build_dir" -DCMAKE_BUILD_TYPE=MinSizeRel "$@"
cmake --build "$build_dir" -j"${JOBS:-2}"
if [ "${RUN_TESTS:-1}" = 1 ]; then
    ctest --test-dir "$build_dir" --output-on-failure
fi
