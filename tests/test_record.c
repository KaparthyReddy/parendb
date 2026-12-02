#include <math.h>
#include <string.h>

#include "harness.h"
#include "storage/record.h"

static void test_roundtrip(void) {
    RecValue in[5];
    memset(in, 0, sizeof in);
    in[0].type = RV_INT;
    in[0].i = -42;
    in[1].type = RV_REAL;
    in[1].r = 3.5;
    in[2].type = RV_TEXT;
    in[2].s = "hello";
    in[2].len = 5;
    in[3].type = RV_NULL;
    in[4].type = RV_TEXT;
    in[4].s = "";
    in[4].len = 0;

    uint8_t buf[128];
    size_t written = 0;
    CHECK_INT(record_encoded_size(in, 5), 2 + (1 + 8) + (1 + 8) + (1 + 4 + 5) + 1 + (1 + 4));
    CHECK(record_encode(in, 5, buf, sizeof buf, &written));
    CHECK_INT(written, record_encoded_size(in, 5));

    RecValue out[8];
    size_t n = 0;
    CHECK(record_decode(buf, written, out, 8, &n));
    CHECK_INT(n, 5);
    CHECK_INT(out[0].type, RV_INT);
    CHECK_INT(out[0].i, -42);
    CHECK_INT(out[1].type, RV_REAL);
    CHECK(out[1].r == 3.5);
    CHECK_INT(out[2].type, RV_TEXT);
    CHECK_INT(out[2].len, 5);
    CHECK(memcmp(out[2].s, "hello", 5) == 0);
    CHECK_INT(out[3].type, RV_NULL);
    CHECK_INT(out[4].type, RV_TEXT);
    CHECK_INT(out[4].len, 0);
}

static void test_extremes(void) {
    RecValue in[4];
    memset(in, 0, sizeof in);
    in[0].type = RV_INT;
    in[0].i = INT64_MIN;
    in[1].type = RV_INT;
    in[1].i = INT64_MAX;
    in[2].type = RV_REAL;
    in[2].r = -0.1;
    in[3].type = RV_TEXT;
    in[3].s = "a\0b";
    in[3].len = 3;

    uint8_t buf[128];
    size_t written = 0;
    CHECK(record_encode(in, 4, buf, sizeof buf, &written));
    RecValue out[4];
    size_t n = 0;
    CHECK(record_decode(buf, written, out, 4, &n));
    CHECK_INT(n, 4);
    CHECK(out[0].i == INT64_MIN);
    CHECK(out[1].i == INT64_MAX);
    CHECK(out[2].r == -0.1);
    CHECK_INT(out[3].len, 3);
    CHECK(memcmp(out[3].s, "a\0b", 3) == 0);
}

static void test_empty_record(void) {
    uint8_t buf[8];
    size_t written = 0;
    CHECK(record_encode(NULL, 0, buf, sizeof buf, &written));
    CHECK_INT(written, 2);
    RecValue out[1];
    size_t n = 99;
    CHECK(record_decode(buf, written, out, 1, &n));
    CHECK_INT(n, 0);
}

static void test_errors(void) {
    RecValue in[2];
    memset(in, 0, sizeof in);
    in[0].type = RV_INT;
    in[0].i = 7;
    in[1].type = RV_TEXT;
    in[1].s = "abc";
    in[1].len = 3;

    uint8_t small[4];
    size_t written = 0;
    CHECK(!record_encode(in, 2, small, sizeof small, &written));

    uint8_t buf[64];
    CHECK(record_encode(in, 2, buf, sizeof buf, &written));
    RecValue out[4];
    size_t n = 0;
    for (size_t cut = 0; cut < written; cut++) {
        CHECK(!record_decode(buf, cut, out, 4, &n));
    }
    CHECK(!record_decode(buf, written, out, 1, &n));
    uint8_t padded[80];
    memcpy(padded, buf, written);
    padded[written] = 0;
    CHECK(!record_decode(padded, written + 1, out, 4, &n));
    uint8_t bad[4] = {1, 0, 9, 0};
    CHECK(!record_decode(bad, sizeof bad, out, 4, &n));
}

int main(void) {
    RUN_TEST(test_roundtrip);
    RUN_TEST(test_extremes);
    RUN_TEST(test_empty_record);
    RUN_TEST(test_errors);
    return test_report();
}
