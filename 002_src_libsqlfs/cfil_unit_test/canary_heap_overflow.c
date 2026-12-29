/*
 * canary_heap_overflow.c - this program contains a bug ON PURPOSE.
 *
 * It writes one byte behind the end of a heap buffer. Fil-C must stop the
 * program at that write. If the last printf() is reached, then the memory
 * safety checks are not active and the whole test run is worthless.
 */
#include <stdio.h>
#include <stdlib.h>

#define BUFFER_SIZE 16

int main(void)
{
    char *buffer = malloc(BUFFER_SIZE);
    if (buffer == NULL)
    {
        return 1;
    }

    /* "volatile" stops the compiler from optimizing the bug away */
    volatile int bad_index = BUFFER_SIZE;
    buffer[bad_index] = 'X';

    printf("CANARY_SURVIVED %c\n", buffer[bad_index]);
    free(buffer);
    return 0;
}
