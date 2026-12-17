#!/bin/sh
# Unit-test coverage of the flight logic (fsw/core), via gcov + lcov.
#
#   docker compose run --rm fsw-build /src/tools/coverage.sh
#
# Builds a separate instrumented tree (build-cov, -O0 --coverage), runs ctest,
# then prints the summary and writes:
#   results/coverage/index.html   browsable report (line + branch)
#   results/coverage/coverage.info lcov data, e.g. for CI artifacts
# Report only: there is deliberately NO pass/fail threshold (DESIGN.md §10).
set -eu

SRC=/src
BUILD=$SRC/build-cov
OUT=$SRC/results/coverage
LCOV_RC="--rc lcov_branch_coverage=1"

cmake -S "$SRC/fsw" -B "$BUILD" -DOV_TARGET=sim -DCMAKE_BUILD_TYPE=Debug -DOV_COVERAGE=ON >/dev/null
cmake --build "$BUILD" -j"$(nproc)" --target ov_unit_tests >/dev/null
lcov --zerocounters --directory "$BUILD" >/dev/null 2>&1 || true
(cd "$BUILD" && ctest --output-on-failure)

mkdir -p "$OUT"
lcov $LCOV_RC --quiet --capture --directory "$BUILD" --output-file "$OUT/all.info"
lcov $LCOV_RC --quiet --extract "$OUT/all.info" '*/fsw/core/*' --output-file "$OUT/coverage.info"
rm -f "$OUT/all.info"

echo
echo "=== Coverage of fsw/core (unit tests) ==="
lcov $LCOV_RC --list "$OUT/coverage.info"
lcov $LCOV_RC --summary "$OUT/coverage.info"
genhtml $LCOV_RC --quiet --title "OV-1 fsw/core unit-test coverage" "$OUT/coverage.info" -o "$OUT"
echo "HTML report: results/coverage/index.html"
