#!/usr/bin/env bash
#
# Host build and run of the hv_duty_limit unit test (no target toolchain needed).
# Usage: tools/test_hv_duty_limit.sh
set -euo pipefail
cd "$(dirname "$0")/.."
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
gcc -std=c11 -Wall -Wextra -Werror -ICore/Inc \
    tools/test_hv_duty_limit.c -lm -o "$out/test_hv_duty_limit"
"$out/test_hv_duty_limit"
