/* test_wii_words.c - wii_words.h on the host (the portable versions); the ARM ones are compared with them at the 3DS start */
#include "wii_words.h"
#include <stdio.h>
int main(void)
{
    unsigned n = 0; const unsigned bad = wii_words_check(&n);
    printf("wii_words: %u checks, %u failures\n", n, bad);
    return bad != 0 || n < 3000;
}
