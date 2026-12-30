/* Native allocation failures and repeated receiver sessions.
 * From the repository root:
 * gcc -O1 -fsanitize=address,undefined -Isrc/adsb/upstream tools/adsb/test_decoder_memory.c \
 *    src/adsb/upstream/decoder.c src/adsb/upstream/models.S -Wl,--wrap=calloc -lm -o /tmp/test_decoder_memory
 */
#include "receiver.h"
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>

static unsigned calls, fail_at;
void *__real_calloc(size_t count, size_t size);
void *__wrap_calloc(size_t count, size_t size) {
    return ++calls == fail_at ? NULL : __real_calloc(count, size);
}

static void discard(const Result *result) { (void)result; }

int main(void) {
    assert(decoder_init(discard));
    const unsigned allocations = calls;
    assert(allocations > 0);
    decoder_release();
    for (unsigned i = 1; i <= allocations; ++i) {
        calls = 0;
        fail_at = i;
        assert(!decoder_init(discard));
        decoder_release(); // normal worker cleanup also runs after a failed launch
        fail_at = 0;
        assert(decoder_init(discard));
        assert(decoder_self_test());
        Capture empty = {.dial_hz = 1089800000};
        decoder_capture(&empty);
        decoder_release();
    }
    printf("%u allocation failures and restarts OK\n", allocations);
}
