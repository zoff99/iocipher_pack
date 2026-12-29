#! /bin/bash

# Shows how much of sqlfs.c is tested by the unit tests.
#
# Needs gcc and gcovr (on Debian and Ubuntu: apt-get install gcovr).
#
# usage:
#   ./run_coverage.sh
#
# sqlfs.c has some code that is only compiled with SQLCipher. So the tests
# run in 2 steps, and gcovr adds the results of both steps:
#   step 1: all unit tests with normal SQLite
#   step 2: all unit tests with SQLCipher (encrypted)

_HOME2_=$(dirname "$0")
export _HOME2_
_HOME_=$(cd "$_HOME2_" || exit;pwd)
export _HOME_

cd "$_HOME_" || exit 1

ENC_DIR="./_build/encrypted"   # "make clean" deletes this directory, too

BUILD_MAX_TIME=1200            # seconds for one compiler run
TEST_MAX_TIME=300              # seconds for one test program
ALL_TESTS_MAX_TIME=1800        # seconds for all tests of step 1

# "atomic" is needed to get correct numbers from tests with many threads
COVERAGE_FLAGS="--coverage -fprofile-update=atomic"

TEST_FLAGS="-std=c99 -g -O0 -w -pthread -D_GNU_SOURCE=1 \
    -DHAVE_LIBSQLCIPHER -I.. -I../sqlcipher -I. -I../cfil_unit_test"

SQLCIPHER_FLAGS="-std=c99 -g -O0 -w -pthread -D_GNU_SOURCE=1 \
    -DHAVE_STDINT_H -DSQLITE_HAS_CODEC -DSQLCIPHER_CRYPTO_OPENSSL \
    -DSQLITE_TEMP_STORE=2 -DSQLITE_THREADSAFE=1 \
    -DSQLITE_EXTRA_INIT=sqlcipher_extra_init \
    -DSQLITE_EXTRA_SHUTDOWN=sqlcipher_extra_shutdown \
    -I../openssl_includes"


# print an error message and stop
die()
{
    echo "** ERROR **: $1"
    exit 1
}

run_normal_tests()
{
    make clean || die "make clean"
    timeout "$ALL_TESTS_MAX_TIME" make CFLAGS_EXTRA="$COVERAGE_FLAGS" test_all \
        || die "unit tests failed"
}

build_encrypted_libs()
{
    mkdir -p "$ENC_DIR" || die "mkdir"

    echo "=== Compiling SQLCipher ==="
    timeout "$BUILD_MAX_TIME" gcc -c $SQLCIPHER_FLAGS \
        ../sqlcipher/sqlite3.c -o "$ENC_DIR"/sqlite3.o || die "compile SQLCipher"

    echo "=== Compiling sqlfs.c with SQLCipher ==="
    timeout "$BUILD_MAX_TIME" gcc -c $TEST_FLAGS $COVERAGE_FLAGS \
        ../sqlfs.c -o "$ENC_DIR"/sqlfs.o || die "compile sqlfs.c"
}

# run_encrypted_test <c file> [more compiler flags]
run_encrypted_test()
{
    c_file="$1"
    more_flags="$2"
    name=$(basename "$c_file" .c)

    sqlfs_object="$ENC_DIR"/sqlfs.o
    if [ "$name" == "test_fault_injection" ]; then
        # this test includes sqlfs.c, so it must not be linked with sqlfs.o
        sqlfs_object=""
    fi

    echo ""
    echo "=== Running $name with SQLCipher ==="
    timeout "$BUILD_MAX_TIME" gcc $TEST_FLAGS $COVERAGE_FLAGS $more_flags \
        -include coverage_exit.h "$c_file" $sqlfs_object "$ENC_DIR"/sqlite3.o \
        ../openssl_libs/libcrypto.a -lm -ldl -o "$ENC_DIR"/"$name" \
        || die "compile $name"
    timeout "$TEST_MAX_TIME" "$ENC_DIR"/"$name" || die "$name failed"
}

run_encrypted_tests()
{
    # this header lets the normal tests open an encrypted database
    for c_file in ./test_*.c ; do
        run_encrypted_test "$c_file" "-include cfil_encrypted_open.h"
    done

    # these tests use passwords themselves
    for c_file in ../cfil_unit_test/test_*.c ; do
        run_encrypted_test "$c_file"
    done
}

print_coverage()
{
    echo ""
    echo "Coverage of sqlfs.c by the unit tests"
    echo ""
    gcovr --root .. --filter ../sqlfs.c --print-summary . 2> /dev/null \
        || die "gcovr failed"
}


run_normal_tests
build_encrypted_libs
run_encrypted_tests
print_coverage
