#!/bin/sh
set -eu
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
  -Icomponents/read_pico_pmu/include -Itools/pmu_host_stubs -Itools/app_loop_stubs \
  tools/pmu_host_test.c components/read_pico_pmu/read_pico_pmu.c -o "$out/test"
"$out/test"
