#! /bin/bash

# Runs the sqlfs unit tests with SQLCipher, sqlfs and OpenSSL compiled
# with Fil-C (a memory safe C compiler, see https://fil-c.org/).
#
# usage:
#   ./run_docker_cfil_unit_tests.sh build   # make the docker image (once)
#   ./run_docker_cfil_unit_tests.sh         # compile and run all tests

_HOME2_=$(dirname "$0")
export _HOME2_
_HOME_=$(cd "$_HOME2_" || exit;pwd)
export _HOME_

echo "$_HOME_"
cd "$_HOME_" || exit 1

image_name="sqlfs_cfil_deb12_001"
build_max_time=3600   # seconds
run_max_time=5400     # seconds

if [ "$1""x" == "buildx" ]; then
    # objects from an older compiler must not be used again
    rm -Rf "$_HOME_"/workspace

    cp ../../000_deps/openssl.tar.gz . || exit 1
    timeout "$build_max_time" docker build -f Dockerfile_deb12 -t "$image_name" .
    rc=$?
    rm -f openssl.tar.gz
    exit $rc
fi

mkdir -p "$_HOME_"/workspace

# the sources are mounted read only, all output goes to the workspace
timeout "$run_max_time" docker run --rm --init \
  --user "$(id -u):$(id -g)" \
  -v "$_HOME_"/../:/src:ro \
  -v "$_HOME_"/workspace:/workspace \
  "$image_name" \
  /bin/bash /src/cfil_unit_test/run_tests.sh
rc=$?

if [ $rc -ne 0 ]; then
    echo "** ERROR **: Fil-C unit tests failed"
else
    echo "--SUCCESS--: Fil-C unit tests"
fi
exit $rc
