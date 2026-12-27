#!/usr/bin/env bash
#
# Host build and run of the error_log test (fake NAND flash, no target toolchain needed).
# Usage: tools/test_error_log.sh
set -euo pipefail
cd "$(dirname "$0")/.."
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
gcc -std=c11 -Wall -Wextra -Werror -ICore/Inc \
    tools/test_error_log.c -o "$out/test_error_log"
"$out/test_error_log"
