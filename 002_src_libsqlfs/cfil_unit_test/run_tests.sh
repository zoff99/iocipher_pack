#! /bin/bash

# Compiles SQLCipher, sqlfs and all unit tests with Fil-C and runs them.
# This script runs INSIDE the docker container.
# To start it use: ./run_docker_cfil_unit_tests.sh

SRC_DIR=/src               # 002_src_libsqlfs from the host (read only)
WORK_DIR=/workspace        # everything is compiled here
OPENSSL_DIR=/opt/openssl   # OpenSSL compiled with Fil-C
CC=/opt/filc/build/bin/clang

TEST_MAX_TIME=300          # seconds for one test program
BUILD_MAX_TIME=3000        # seconds to compile SQLCipher and sqlfs

# SQLCipher locks its memory with mlock() and rounds the address down to
# the start of the memory page. That is harmless, but Fil-C stops the
# program because the address is outside of the allocated buffer.
# So use the SQLCipher option to compile without memory locking.
# The Makefile of sqlfs adds its own flags to this variable.
export CFLAGS="-DOMIT_MEMLOCK"

TEST_FLAGS="-std=c99 -g -O1 -pthread -D_GNU_SOURCE=1 -DHAVE_LIBSQLCIPHER \
    -I$WORK_DIR -I$WORK_DIR/sqlcipher -I$WORK_DIR/unit_test \
    -I$WORK_DIR/cfil_unit_test"
TEST_LIBS="$WORK_DIR/libsqlfs.a $WORK_DIR/sqlite3.a \
    $OPENSSL_DIR/lib/libcrypto.a -lm"

total_tests=0
total_passed=0
suites_run=0
suites_failed=0


# print an error message and stop
die()
{
    echo "** ERROR **: $1"
    exit 1
}

copy_sources()
{
    cd "$WORK_DIR" || die "no workspace"

    # delete old copies, so that files deleted on the host are gone here too
    rm -Rf unit_test cfil_unit_test

    # -a keeps the file times, so "make" only compiles what has changed.
    # Do not copy *.a files: those are not compiled with Fil-C.
    mkdir -p cfil_unit_test
    cp -a "$SRC_DIR"/Makefile "$SRC_DIR"/sqlfs.c "$SRC_DIR"/*.h . || die "copy"
    cp -a "$SRC_DIR"/sqlcipher "$SRC_DIR"/unit_test . || die "copy"
    cp -a "$SRC_DIR"/cfil_unit_test/*.[ch] cfil_unit_test/ || die "copy"

    # the Makefile of sqlfs looks for the OpenSSL headers here
    ln -sfn "$OPENSSL_DIR"/include openssl_includes
}

build_libs()
{
    cd "$WORK_DIR" || die "no workspace"

    # compile all again if the compiler flags could have changed
    if [ Makefile -nt sqlite3.o ] || [ "$0" -nt sqlite3.o ]; then
        make clean > /dev/null
    fi

    echo "compiling SQLCipher and sqlfs, the first run takes some minutes ..."
    timeout "$BUILD_MAX_TIME" make CC="$CC" sqlite3.a libsqlfs.a > build.log 2>&1
    if [ $? -ne 0 ]; then
        tail -n 50 build.log
        die "compiling SQLCipher and sqlfs failed"
    fi
}

# The canary has a memory bug on purpose. Fil-C must catch it.
run_canary()
{
    cd "$WORK_DIR"/cfil_unit_test || die "no workspace"

    "$CC" $TEST_FLAGS canary_heap_overflow.c -o canary || die "compile canary"
    timeout "$TEST_MAX_TIME" ./canary > canary.log 2>&1
    rc=$?

    if [ $rc -eq 0 ] || ! grep -q "filc safety error" canary.log; then
        cat canary.log
        die "Fil-C did not catch the bug in the canary"
    fi
    echo "OK : canary, Fil-C is active and catches memory bugs"
}

# get the number behind "Total:" or "Passed:" from the output of a test
get_number()
{
    number=$(grep -a "^  $1:" test.log | tail -n 1 | tr -dc '0-9')
    echo "${number:-0}"
}

# run_suite <c file> [more compiler flags]
run_suite()
{
    c_file="$1"
    more_flags="$2"
    name=$(basename "$c_file" .c)

    cd "$WORK_DIR"/cfil_unit_test || die "no workspace"
    echo ""
    echo "RUN: --------------- $name ---------------"
    "$CC" $TEST_FLAGS $more_flags "$c_file" $TEST_LIBS -o "$name" || die "compile $name"

    timeout -v -k 1 "$TEST_MAX_TIME" "./$name" > test.log 2>&1
    rc=$?
    cat test.log
    rm -f "./$name"   # each test program is about 70 MByte

    tests=$(get_number "Total")
    passed=$(get_number "Passed")
    suites_run=$((suites_run + 1))
    total_tests=$((total_tests + tests))
    total_passed=$((total_passed + passed))

    # A crashed test prints no summary, so the exit code and the number of
    # tests must be checked too.
    if [ $rc -ne 0 ] || [ "$tests" -eq 0 ] || [ "$tests" -ne "$passed" ]; then
        suites_failed=$((suites_failed + 1))
        echo "ERR: *************** $name (exit code $rc) ***************"
    else
        echo "OK : *************** $name ***************"
    fi
}

print_summary()
{
    echo ""
    echo "============================================================"
    echo "  GRAND TOTAL (Fil-C, SQLCipher encrypted)"
    echo "============================================================"
    echo "    Total:   $total_tests"
    echo "    Passed:  $total_passed"
    echo "    Suites:  $suites_run run, $suites_failed with failures"
    echo "============================================================"
}


"$CC" --version | head -n 1
copy_sources
build_libs
run_canary

# all normal sqlfs unit tests, but with an encrypted database
for c_file in "$WORK_DIR"/unit_test/test_*.c ; do
    run_suite "$c_file" "-include cfil_encrypted_open.h"
done

# the tests that exist only in this directory
for c_file in "$WORK_DIR"/cfil_unit_test/test_*.c ; do
    run_suite "$c_file"
done

print_summary

if [ $suites_failed -ne 0 ]; then
    exit 1
fi
exit 0
