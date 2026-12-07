#!/usr/bin/env bash
# Host-side checks for the firmware. Needs g++ only; no ESP32 and no Arduino.
#   bash firmware/tests/run_tests.sh
set -euo pipefail
cd "$(dirname "$0")/.."

echo "== protocol.h copies must be identical =="
for d in node camera; do
  cmp gateway/protocol.h "$d/protocol.h" && echo "gateway/protocol.h == $d/protocol.h"
done

echo "== build and run unit tests =="
g++ -std=c++11 -Wall -Wextra -Werror -o tests/protocol_test tests/protocol_test.cpp
./tests/protocol_test
g++ -std=c++11 -Wall -Wextra -Werror -o tests/command_test tests/command_test.cpp
./tests/command_test
rm -f tests/protocol_test tests/protocol_test.exe tests/command_test tests/command_test.exe

echo "== no real secrets in tracked firmware sources =="
if grep -rnE "BEGIN PRIVATE KEY|AKfycb[A-Za-z0-9_-]{20,}" --include=*.ino --include=*.cpp --include=*.h --include=*.example . \
   | grep -v "tests/run_tests.sh"; then
  echo "FOUND a secret-looking string above" >&2
  exit 1
fi
echo "none found"
