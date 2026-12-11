#!/bin/sh
# Compile-check QRig.h against the mock QPI (syntax, names, types, fields only).
# Usage: sh contracts/test/check.sh
set -e
cd "$(dirname "$0")/.."
g++ -std=c++17 -fsyntax-only -Wall -Wno-unused-const-variable -include test/qpi_mock.h -x c++ QRig.h
echo "QRig.h: compiles against the mock QPI"
