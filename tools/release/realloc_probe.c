#include <stdio.h>
#include <stdlib.h>

int main(void) {
    unsigned char *data = NULL;
    size_t old = 0;
    for (size_t size = 4u << 20; size <= (64u << 20); size *= 2) {
        unsigned char *grown = realloc(data, size);
        if (!grown) goto fail;
        data = grown;
        for (size_t i = 0; i < old; i += 4096)
            if (data[i] != (unsigned char)(i / 4096)) goto fail;
        for (size_t i = old; i < size; i += 4096) data[i] = i / 4096;
        old = size;
    }
    free(data);
    puts("PASS realloc");
    return 0;
fail:
    puts("FAIL realloc");
    free(data);
    return 1;
}
