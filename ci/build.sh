#!/usr/bin/env bash
# ci/build.sh -- builds microgarbage.hxproj's targets without hxide, for CI.
#
# Locally, use hxide (github.com/MicrogarbageLabs/hxide): it reads
# microgarbage.hxproj, and this script follows it. Keep the two in step. The
# outputs land where hxide puts them, so hxci.toml finds the same programs:
#
#   build/<target>/<config>/run_tests_<file>[.exe]   one test program per test file
#   dist/<target>/<config>/libmicrogarbage*.a        the library
#   dist/<target>/<config>/host[.exe]                the shell host (shell targets)
#
# Usage:
#   ci/build.sh TARGET [CONFIG]   linux linux-presched linux-audio-small shell
#                                 windows windows-presched windows-audio-small shell-windows
#                                 CONFIG: debug (default), release, or san (address and
#                                 UB sanitizers; Linux targets; what CI tests)
#   ci/build.sh guests            the RISC-V guest ELFs the VM tests load, with clang + lld
#   ci/build.sh dist              release packages in dist/packages/ (as hxide dist does),
#                                 and the dev kit
#   ci/build.sh devkit            just the dev kit: dist/packages/microgarbage-devkit.tar.gz
#
# CC and MINGW_CC pick the compilers (default: clang, x86_64-w64-mingw32-gcc).
# HXCI points at the hxci checkout for hxtests.h (default: ../hxci).
set -euo pipefail
cd "$(dirname "$0")/.."

HXCI=${HXCI:-../hxci}
CC_LINUX=${CC:-clang}
CC_WIN=${MINGW_CC:-x86_64-w64-mingw32-gcc}
JOBS=$(nproc 2>/dev/null || echo 4)

WIN_ONLY="src/host/platform_win.c src/vm/channel_win32.c src/vm/vm_host_stdio_win32.c
          src/audio/audio_sink_wasapi.c src/audio/audio_sink_waveout.c"
POSIX_ONLY="src/host/platform_posix.c src/vm/channel_thread.c"
AUDIO_SMALL_TESTS="src/audio/tests/test_audio_pool.c src/audio/tests/test_audio_arbiter.c
                   src/audio/tests/test_audio_pool_stream.c"
SHELL_SRCS="examples/05_shell/host_audio.c examples/05_shell/host_cli.c examples/05_shell/host_config.c
            examples/05_shell/host_mounts.c examples/05_shell/host_pty.c examples/05_shell/host_runloop.c
            examples/05_shell/host_tcp.c examples/05_shell/host_util.c examples/05_shell/shell_elf_none.c"

in_list() { local x=$1; shift; for y in $*; do [ "$x" = "$y" ] && return 0; done; return 1; }

build_target() {
    local target=$1 config=${2:-debug}
    local cc=$CC_LINUX exe="" skip="$WIN_ONLY" libs="-lm -lpthread" ldflags="" defines="" tests="" main=""
    case $target in
        windows*|shell-windows)
            cc=$CC_WIN exe=.exe skip="$POSIX_ONLY"
            libs="-lm -lpthread -lwinmm -lws2_32 -lole32" ldflags="-static" ;;
    esac
    local all_tests
    all_tests=$(ls src/*/tests/test_*.c)
    case $target in
        linux|windows)
            for t in $all_tests; do
                case $t in src/vm/tests/test_presched*) continue ;; esac
                in_list "$t" $AUDIO_SMALL_TESTS && continue
                tests="$tests $t"
            done ;;
        linux-presched|windows-presched)
            defines="-DGARBAGE_SCHED_MODE=1"
            tests=$(ls src/vm/tests/test_presched*.c) ;;
        linux-audio-small|windows-audio-small)
            defines="-DAUDIO_POOL_BLOCK_SIZE=64 -DAUDIO_ARBITER_MAX_TRACKS=4"
            tests=$AUDIO_SMALL_TESTS ;;
        shell)          main=examples/05_shell/host.c ;;
        shell-windows)  main=examples/05_shell/host.c defines="-D__USE_MINGW_ANSI_STDIO=1" ;;
        *) echo "ci/build.sh: unknown target '$target'" >&2; exit 2 ;;
    esac
    local opt
    case $config in
        debug)   opt="-O0 -g3" ;;
        release) opt="-O2 -DNDEBUG" ;;
        san)     opt="-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined"
                 ldflags="$ldflags -fsanitize=address,undefined" ;;
        *) echo "ci/build.sh: unknown config '$config'" >&2; exit 2 ;;
    esac

    local srcs=""
    for s in $(find src -name '*.c' -not -path '*/tests/*' | sort); do
        [ "$s" = src/host/platform_stub.c ] && continue
        in_list "$s" $skip && continue
        srcs="$srcs $s"
    done
    [ -n "$main" ] && srcs="$srcs $SHELL_SRCS"

    local obj="build/obj/$target/$config" out="build/$target/$config" dist="dist/$target/$config"
    mkdir -p "$out" "$dist"
    local cflags="-std=c11 -Wall -Wextra -Wpedantic $opt $defines -Iinclude -I$HXCI/include"
    echo "== $target ($config): $cc"

    # Compile the library's sources (and the host's), in parallel.
    printf '%s\n' $srcs $main $tests | xargs -P "$JOBS" -I{} sh -c '
        o="$1/{}.o"; mkdir -p "$(dirname "$o")"
        $2 $3 -c {} -o "$o" || { echo "FAILED {}" >&2; exit 255; }' _ "$obj" "$cc" "$cflags"
    local objs=""
    for s in $srcs; do objs="$objs $obj/$s.o"; done

    if [ -n "$main" ]; then
        $cc $ldflags -o "$dist/host$exe" "$obj/$main.o" $objs $libs
        echo "   $dist/host$exe"
        return
    fi
    local name=microgarbage
    case $target in *-presched) name=microgarbage-presched ;; *-audio-small) name=microgarbage-audio-small ;; esac
    local ar=ar
    [ -n "$exe" ] && ar=x86_64-w64-mingw32-ar
    rm -f "$dist/lib$name.a"
    $ar rcs "$dist/lib$name.a" $objs
    echo "   $dist/lib$name.a"
    for t in $tests; do
        local b
        b=$(basename "$t" .c)
        $cc $ldflags -o "$out/run_tests_$b$exe" "$obj/$t.o" $objs $libs
    done
    echo "   $(echo $tests | wc -w) test programs in $out/"
}

build_guests() {
    local g="clang --target=riscv32-unknown-elf -march=rv32imc -mabi=ilp32 -nostdlib -ffreestanding -O2
             -fuse-ld=lld -Wl,-T,examples/common/guest.ld"
    for p in 01_hello/guest 01_hello/guest_minimal 01_hello/guest_factorial 01_hello/guest_squares \
             02_counter/guest 04_keydump/guest; do
        mkdir -p "examples/$(dirname $p)/build"
        $g -o "examples/$(dirname $p)/build/$(basename $p).elf" "examples/$p.c"
    done
    mkdir -p examples/05_shell/build
    $g -Os -o examples/05_shell/build/shell.elf examples/05_shell/shell.c
    echo "guests: examples/*/build/*.elf"
}

# The packages, laid out as microgarbage.hxproj's [package]s (hxide dist).
make_dist() {
    build_guests
    for t in linux linux-presched windows windows-presched shell shell-windows; do build_target $t release; done
    rm -rf dist/packages; mkdir -p dist/packages
    local plat p exe strip shell lib
    for plat in linux windows; do
        p=dist/packages/microgarbage-$plat-x86_64
        exe="" strip=strip shell=shell lib=linux
        [ $plat = windows ] && exe=.exe strip=x86_64-w64-mingw32-strip shell=shell-windows lib=windows
        mkdir -p "$p"
        cp "dist/$shell/release/host$exe" "dist/$lib/release/libmicrogarbage.a" "$p/"
        $strip "$p/host$exe"
        cp examples/05_shell/build/shell.elf examples/05_shell/vm.cfg.example "$p/"
        cp -r include docs README.md LICENSE "$p/"
    done
    sed -i 's/\r*$/\r/' dist/packages/microgarbage-windows-x86_64/vm.cfg.example
    (cd dist/packages && tar czf microgarbage-linux-x86_64.tar.gz microgarbage-linux-x86_64)
    (cd dist/packages && zip -qr microgarbage-windows-x86_64.zip microgarbage-windows-x86_64)
    make_devkit
    ls -l dist/packages/*.tar.gz dist/packages/*.zip
}

# The dev kit (docs/devkit.md, its README): the release libraries for Linux
# and Windows and their headers, the examples with their hxide projects, the
# guest runtime and linker script, and the guest SDK, but none of the OS's
# source. Needs the release builds of linux, linux-presched, windows and
# windows-presched. The examples are what git tracks, less what only builds
# in the repo: the guest template and its packager (guest-sdk/ is the
# packaged template), and build-win.ps1's source list.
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
    git ls-files examples | grep -v -e '^examples/common/guest_template/' -e '^examples/common/package-guest-sdk\.sh$' \
                                     -e '^examples/05_shell/host_sources\.txt$' |
        while read -r f; do mkdir -p "$k/$(dirname "$f")"; cp "$f" "$k/$f"; done
    bash examples/common/package-guest-sdk.sh "$k/guest-sdk" > /dev/null
    (cd dist/packages && tar czf microgarbage-devkit.tar.gz microgarbage-devkit)
    echo "   dist/packages/microgarbage-devkit.tar.gz"
}

case ${1:-} in
    guests) build_guests ;;
    dist)   make_dist ;;
    devkit) for t in linux linux-presched windows windows-presched; do build_target $t release; done
            make_devkit ;;
    ""|-h|--help) sed -n '2,24p' "$0"; exit 2 ;;
    *)      build_target "$@" ;;
esac
