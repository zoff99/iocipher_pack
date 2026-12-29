/*
 * cfil_encrypted_open.h - run the normal sqlfs unit tests encrypted.
 *
 * The tests in ../unit_test/ open their database with sqlfs_open(), which
 * does not use a password. The Fil-C run adds this file to every one of
 * those tests with the compiler option "-include". Every sqlfs_open() call
 * then opens an encrypted database instead, so SQLCipher and OpenSSL are
 * tested too. The test files themselves are not changed.
 */
#ifndef CFIL_ENCRYPTED_OPEN_H
#define CFIL_ENCRYPTED_OPEN_H

/* sqlfs.h must come first: it declares the real sqlfs_open() function */
#include "sqlfs.h"

#define CFIL_TEST_PASSWORD "cfil-unit-test-password"

#define sqlfs_open(db_file, psqlfs) \
    sqlfs_open_password((db_file), CFIL_TEST_PASSWORD, (psqlfs))

#endif /* CFIL_ENCRYPTED_OPEN_H */
