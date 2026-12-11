#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "sample.h"

static uint16_t read_sample(void)
{
    uint16_t value = 0;
    bool success = sample_read(&value);

    assert(success);
    assert(value <= 4095);
    return value;
}

static void test_triangle(void)
{
    const uint16_t expected[] = {
        0, 273, 546, 819, 1092, 1365, 1638, 1911,
        2184, 2457, 2730, 3003, 3276, 3549, 3822, 4095,
        3822, 3549, 3276, 3003, 2730, 2457, 2184, 1911,
        1638, 1365, 1092, 819, 546, 273, 0
    };

    sample_init(SAMPLE_SOURCE_TRIANGLE);
    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
        uint16_t value = read_sample();
        assert(value == expected[i]);
    }

    puts("PASS: triangle");
}

static void test_constant(void)
{
    sample_init(SAMPLE_SOURCE_CONSTANT);
    for (int i = 0; i < 5; ++i) {
        uint16_t value = read_sample();
        assert(value == 2048);
    }

    puts("PASS: constant");
}

static void test_step(void)
{
    sample_init(SAMPLE_SOURCE_STEP);
    for (int i = 1; i <= 12; ++i) {
        uint16_t value = read_sample();
        uint16_t expected = (i <= 10) ? 500 : 3500;
        assert(value == expected);
    }

    puts("PASS: step");
}

static void test_noise(void)
{
    uint16_t first_run[32];
    const size_t sample_count = sizeof(first_run) / sizeof(first_run[0]);

    sample_init(SAMPLE_SOURCE_NOISE);
    for (size_t i = 0; i < sample_count; ++i) {
        first_run[i] = read_sample();
    }

    sample_init(SAMPLE_SOURCE_NOISE);
    bool changed = false;
    for (size_t i = 0; i < sample_count; ++i) {
        uint16_t value = read_sample();
        assert(value == first_run[i]);
        if (value != first_run[0]) {
            changed = true;
        }
    }

    assert(changed);
    puts("PASS: reproducible noise");
}

int main(void)
{
    test_triangle();
    test_constant();
    test_step();
    test_noise();
    return 0;
}
