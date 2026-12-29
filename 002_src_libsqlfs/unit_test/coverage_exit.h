/*
 * coverage_exit.h - do not lose coverage numbers of child processes.
 *
 * Some tests run in a child process that ends with _exit(). The compiler
 * saves the coverage numbers only at a normal exit(), so they would be
 * lost. run_coverage.sh adds this file to every test with the compiler
 * option "-include". Then the numbers are saved before every _exit().
 */
#ifndef COVERAGE_EXIT_H
#define COVERAGE_EXIT_H

#include <unistd.h>

/* this function is part of gcc, it writes the coverage numbers to disk */
extern void __gcov_dump(void);

#define _exit(status) (__gcov_dump(), _exit(status))

#endif /* COVERAGE_EXIT_H */
