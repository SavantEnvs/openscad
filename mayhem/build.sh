#!/usr/bin/env bash
# mayhem/build.sh — OpenSCAD: sanitized headless library + libFuzzer harnesses, and the upstream
# Catch2 unit-test binary (normal flags) that mayhem/test.sh runs. Idempotent and offline: every
# dependency is an apt package or a static prefix under /opt/toolchains/deps (see mayhem/Dockerfile).
set -euo pipefail
[ -n "${SOURCE_DATE_EPOCH:-}" ] || unset SOURCE_DATE_EPOCH
: "${SANITIZER_FLAGS=-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer}"
: "${DEBUG_FLAGS:=-g -gdwarf-3}"
: "${CC:=clang}" ; : "${CXX:=clang++}" ; : "${LIB_FUZZING_ENGINE:=-fsanitize=fuzzer}"
: "${MAYHEM_JOBS:=$(nproc)}"
: "${COVERAGE_FLAGS=}"
: "${SRC:=/mayhem}"
export SANITIZER_FLAGS DEBUG_FLAGS CC CXX LIB_FUZZING_ENGINE MAYHEM_JOBS COVERAGE_FLAGS
cd "$SRC"

DEPS=/opt/toolchains/deps
CLIPPER2=$(echo $DEPS/clipper2-*); MANIFOLD=$(echo $DEPS/manifold-*); SANCMAKE=$(echo $DEPS/sanitizers-cmake-*/src/cmake)
COMMON_CMAKE=(-G Ninja -DHEADLESS=ON -DNULLGL=ON -DUSE_MIMALLOC=OFF -DUSE_CCACHE=OFF -DEXPERIMENTAL=ON
  -DENABLE_CGAL=ON -DENABLE_MANIFOLD=ON -DUSE_BUILTIN_MANIFOLD=OFF -DUSE_BUILTIN_CLIPPER2=OFF
  -DINFO=OFF -DCMAKE_PREFIX_PATH="$CLIPPER2;$MANIFOLD" -DCMAKE_MODULE_PATH="$SANCMAKE")

# 1) Sanitized + coverage-instrumented library (fuzz build). SanCov via -fsanitize=fuzzer-no-link.
# -fno-sanitize=function: the bundled libtess2 (src/ext/libtess2) calls its comparators through a
# void*-typed function pointer on every triangulation, which would abort every render input.
FUZZ_CFLAGS="$SANITIZER_FLAGS -fno-sanitize=function -fsanitize=fuzzer-no-link $DEBUG_FLAGS -O1"
cmake -S . -B build-fuzz "${COMMON_CMAKE[@]}" -DENABLE_TESTS=OFF -DCMAKE_BUILD_TYPE=None \
  -DCMAKE_C_FLAGS="$FUZZ_CFLAGS" -DCMAKE_CXX_FLAGS="$FUZZ_CFLAGS"
cmake --build build-fuzz -j"$MAYHEM_JOBS" --target OpenSCADExe

# The harnesses link exactly like the openscad executable: take its link line from ninja and swap
# main_wrapper.o for the harness object.
LINK_ARGS=$(ninja -C build-fuzz -t commands OpenSCADExe | python3 -c '
import shlex, sys
for line in sys.stdin:
    for seg in line.split("&&"):
        a = shlex.split(seg)
        if "-o" in a and a[a.index("-o") + 1] == "openscad":
            i = a.index("-o"); del a[i:i + 2]
            print(" ".join(shlex.quote(x) for x in a[1:] if "main_wrapper" not in x and x != "-v"))
')
[ -n "$LINK_ARGS" ] || { echo "could not find the openscad link line" >&2; exit 1; }

$CC $SANITIZER_FLAGS $DEBUG_FLAGS -c "$STANDALONE_FUZZ_MAIN" -o build-fuzz/standalone_main.o
$CXX $SANITIZER_FLAGS $DEBUG_FLAGS -c mayhem/lsan_off.cc -o build-fuzz/lsan_off.o
# include flags of the library target, from its compile database
INCS=$(python3 - <<'PY'
import json,shlex
for e in json.load(open("build-fuzz/compile_commands.json")):
    if e["file"].endswith("/src/core/SourceFile.cc"):
        a=shlex.split(e["command"]); out=[]
        for i,x in enumerate(a):
            if x.startswith(("-I","-D","-isystem","-std=")): out.append(x)
            if x=="-isystem": out.append(a[i+1])
        print(" ".join(shlex.quote(x) for x in out)); break
PY
)
MODES="parse eval render render_cgal stl off obj 3mf svg dxf json surface_dat surface_png customizer paramset"
for m in $MODES; do
  n=openscad_fuzz_$m
  eval $CXX $FUZZ_CFLAGS $INCS -DFUZZ_MODE="'\"$m\"'" -c mayhem/harnesses/openscad_fuzz.cc -o build-fuzz/$n.o
  (cd build-fuzz && $CXX $SANITIZER_FLAGS $DEBUG_FLAGS $LIB_FUZZING_ENGINE $n.o lsan_off.o $(eval echo $LINK_ARGS) -o "$SRC/$n")
  (cd build-fuzz && $CXX $SANITIZER_FLAGS $DEBUG_FLAGS $n.o standalone_main.o lsan_off.o $(eval echo $LINK_ARGS) -o "$SRC/$n-standalone")
done

# 2) Upstream's Catch2 unit tests with normal flags (functional oracle for mayhem/test.sh).
cmake -S . -B build-tests "${COMMON_CMAKE[@]}" -DENABLE_TESTS=ON -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_FLAGS="$COVERAGE_FLAGS" -DCMAKE_CXX_FLAGS="$COVERAGE_FLAGS"
cmake --build build-tests -j"$MAYHEM_JOBS" --target OpenSCADUnitTests
