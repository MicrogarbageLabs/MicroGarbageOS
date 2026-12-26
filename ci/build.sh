#!/usr/bin/env bash
# ci/build.sh -- the builds CI makes, all with hxide (github.com/MicrogarbageLabs/hxide):
# the library from microgarbage.hxproj, and each example from its own project
# (examples/*/*.hxproj).
#
#   ci/build.sh examples [CONFIG]   the library in release, then every example's
#                                   and board's targets in CONFIG (default: release).
#                                   The VM's tests load the 01, 02 and 04 guests
#                                   from these.
#   ci/build.sh dist                the release packages in dist/packages/
#                                   (microgarbage.hxproj's [package]s), and the dev kit
#   ci/build.sh devkit              just the dev kit: dist/packages/microgarbage-devkit.tar.gz
#
# HXIDE is the hxide to run (default: hxide on the PATH). The tests themselves
# are hxide test (see .github/workflows/test.yml and microgarbage.hxproj).
set -euo pipefail
cd "$(dirname "$0")/.."

HXIDE=${HXIDE:-hxide}

# Every example project, in an order that works: host_files_src before 05_shell
# (the shell's host mounts its package).
EXAMPLES="examples/01_hello examples/02_counter examples/03_mailbox examples/04_keydump
          examples/05_shell/host_files_src examples/05_shell examples/06_scheduler
          examples/07_vm_task examples/08_rtos_demo"

# The boards: each an hxide project, a target per core.
BOARDS="boards/nucleo-h745"

# The release libraries: the hosts link them, and the dev kit and packages ship them.
build_libs() {
    local t
    for t in linux linux-presched windows windows-presched; do
        "$HXIDE" build release -t "$t"
    done
    # The library for the STM32H745's two cores, not shipped yet: the
    # board links cm7's, with guests from host_files_src (built before it).
    for t in cm7 cm4; do
        "$HXIDE" build release -t "$t"
    done
}

build_examples() {
    local config=${1:-release} d
    build_libs
    for d in $EXAMPLES; do
        echo "== $d ($config)"
        (cd "$d" && "$HXIDE" build "$config" --all-targets)
    done
    (cd examples/05_shell/host_files_src && "$HXIDE" dist)
    for d in $BOARDS; do
        echo "== $d ($config)"
        # The native benchmarks it links (release in either config: -O2).
        if [ -d "$d/bench" ]; then (cd "$d/bench" && "$HXIDE" build release --all-targets); fi
        (cd "$d" && "$HXIDE" build "$config" --all-targets)
    done
    bash examples/common/package-guest-sdk.sh build/guest-sdk-check > /dev/null
    (cd build/guest-sdk-check && "$HXIDE" build "$config")
}

make_dist() {
    build_examples release
    rm -rf dist/packages
    "$HXIDE" dist
    make_devkit
    ls -l dist/packages/*.tar.gz dist/packages/*.zip
}

# The dev kit (docs/devkit.md, its README): the release libraries for Linux
# and Windows and their headers, the examples with their hxide projects, the
# guest runtime and linker script, and the guest SDK, but none of the OS's
# source. Needs the release builds of linux, linux-presched, windows and
# windows-presched. The examples are what git tracks, less what only builds
# in the repo: the guest template and its packager (guest-sdk/ is the
# packaged template).
make_devkit() {
    local k=dist/packages/microgarbage-devkit plat lib
    rm -rf "$k" "$k.tar.gz"
    for plat in linux windows; do
        lib="$k/lib/$plat-x86_64"
        mkdir -p "$lib"
        cp "dist/$plat/release/libmicrogarbage.a" "dist/$plat-presched/release/libmicrogarbage-presched.a" "$lib/"
    done
    cp -r include docs LICENSE "$k/"
    mv "$k/docs/devkit.md" "$k/README.md"
    git ls-files examples | grep -v -e '^examples/common/guest_template/' -e '^examples/common/package-guest-sdk\.sh$' |
        while read -r f; do mkdir -p "$k/$(dirname "$f")"; cp "$f" "$k/$f"; done
    bash examples/common/package-guest-sdk.sh "$k/guest-sdk" > /dev/null
    (cd dist/packages && tar czf microgarbage-devkit.tar.gz microgarbage-devkit)
    echo "   dist/packages/microgarbage-devkit.tar.gz"
}

case ${1:-} in
    examples) build_examples "${2:-release}" ;;
    dist)     make_dist ;;
    devkit)   build_libs; make_devkit ;;
    *)        sed -n '2,15p' "$0"; exit 2 ;;
esac
