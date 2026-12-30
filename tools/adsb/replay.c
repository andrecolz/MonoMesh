/* Host bridge for the exact decoder and model assets vendored by MonoMesh.
 * Input, one capture per line: block armed_ms capture_ms floor threshold hex.
 * Output: block<TAB>word<TAB>method. A single PC process runs one replay.
 */
#include "receiver.h"
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void emit(const Result *r) {
    unsigned df = r->word[0] >> 3;
    if (r->evidence_index ||
        !((r->length == 14 && df == 17) || (r->length == 7 && df == 11)) ||
        modes_crc(r->word, r->length)) return;
    printf("%" PRIu32 "\t", r->capture.block);
    for (unsigned i = 0; i < r->length; ++i) printf("%02X", r->word[i]);
    printf("\t%s\n", r->method ? r->method : "");
}

static unsigned nibble(char c) {
    if (c >= '0' && c <= '9') return (unsigned)(c - '0');
    if (c >= 'A' && c <= 'F') return (unsigned)(c - 'A') + 10;
    if (c >= 'a' && c <= 'f') return (unsigned)(c - 'a') + 10;
    return UINT_MAX;
}

static int replay(uint32_t dial) {
    char line[768], hex[2 * SAMPLES + 1], extra;
    uint32_t previous = 0;
    Capture c = {.dial_hz = dial};
    while (fgets(line, sizeof(line), stdin)) {
        unsigned floor, threshold;
        if (sscanf(line, "%" SCNu32 " %" SCNd64 " %" SCNd64 " %u %u %512s %c",
                   &c.block, &c.first_ms, &c.last_ms, &floor, &threshold, hex, &extra) != 6 ||
            c.block <= previous || c.first_ms < 0 || c.last_ms < c.first_ms ||
            c.last_ms > INT64_MAX - 40 || floor > 255 || threshold > 255 ||
            strlen(hex) != sizeof(hex) - 1) {
            fprintf(stderr, "Invalid native replay record after block %" PRIu32 "\n", previous);
            return 1;
        }
        c.floor = (uint8_t)floor;
        c.threshold = (uint8_t)threshold;
        for (unsigned i = 0; i < SAMPLES; ++i) {
            unsigned a = nibble(hex[2*i]), b = nibble(hex[2*i+1]);
            if (a > 15 || b > 15) {
                fputs("Invalid RSSI hex\n", stderr);
                return 1;
            }
            c.raw[i] = (uint8_t)(16*a+b);
        }
        if (previous) while (decoder_idle(c.last_ms)) {}
        previous = c.block;
        decoder_capture(&c);
        /* Drain after every input. Unlike on ESP, there is no real-time deadline.
         * Use the original capture time (not wall clock) for message pairing.
         * Leave the 40 ms DF11 wait to actual following captures. */
        while (decoder_idle(c.last_ms)) {}
    }
    /* One last 40 ms tick supports confirming short replies at EOF. */
    while (previous && decoder_idle(c.last_ms + 40)) {}
    return ferror(stdin) || fflush(stdout) == EOF;
}

int main(int argc, char **argv) {
    char *end;
    unsigned long dial;
    if (argc != 2) { fputs("usage: replay-native dial_hz\n", stderr); return 2; }
    errno = 0;
    dial = strtoul(argv[1], &end, 10);
    if (errno || *end || !dial || dial > UINT32_MAX) {
        fputs("Invalid dial frequency\n", stderr);
        return 2;
    }
    if (!decoder_init(emit) || !decoder_self_test()) {
        fputs("Vendor decoder initialization or self-test failed\n", stderr);
        decoder_release();
        return 1;
    }
    int status = replay((uint32_t)dial);
    decoder_release();
    return status;
}
