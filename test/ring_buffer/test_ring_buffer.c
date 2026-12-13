#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "ring_buffer.h"

enum { TEST_CAPACITY = 3 };

static void push_u32(RingBuffer *buffer, uint32_t value)
{
    ring_buffer_push(buffer, &value);
}

static void expect_pop_u32(RingBuffer *buffer, uint32_t expected)
{
    uint32_t output = 0;
    bool success = ring_buffer_pop(buffer, &output);
    assert(success);
    assert(output == expected);
}

static void test_empty_read(void)
{
    uint32_t storage[TEST_CAPACITY];
    RingBuffer buffer;
    ring_buffer_init(&buffer, storage, sizeof(storage[0]), TEST_CAPACITY);

    uint32_t output = 99;
    bool success = ring_buffer_pop(&buffer, &output);
    assert(!success);
    assert(output == 99);
    assert(ring_buffer_is_empty(&buffer));
    assert(!ring_buffer_is_full(&buffer));
    assert(buffer.read_pos == 0);
    assert(buffer.write_pos == 0);
    assert(buffer.count == 0);
    assert(buffer.dropped == 0);
}

static void test_fill_and_read(void)
{
    uint32_t storage[TEST_CAPACITY];
    RingBuffer buffer;
    ring_buffer_init(&buffer, storage, sizeof(storage[0]), TEST_CAPACITY);

    push_u32(&buffer, 10);
    push_u32(&buffer, 20);
    assert(!ring_buffer_is_full(&buffer));
    push_u32(&buffer, 30);
    assert(ring_buffer_is_full(&buffer));
    assert(buffer.count == TEST_CAPACITY);
    assert(buffer.dropped == 0);

    expect_pop_u32(&buffer, 10);
    assert(!ring_buffer_is_full(&buffer));
    expect_pop_u32(&buffer, 20);
    expect_pop_u32(&buffer, 30);
    assert(ring_buffer_is_empty(&buffer));
}

static void test_overwrite_oldest(void)
{
    uint32_t storage[TEST_CAPACITY];
    RingBuffer buffer;
    ring_buffer_init(&buffer, storage, sizeof(storage[0]), TEST_CAPACITY);

    push_u32(&buffer, 10);
    push_u32(&buffer, 20);
    push_u32(&buffer, 30);
    push_u32(&buffer, 40);
    assert(buffer.dropped == 1);
    push_u32(&buffer, 50);

    assert(ring_buffer_is_full(&buffer));
    assert(buffer.count == TEST_CAPACITY);
    assert(buffer.dropped == 2);
    expect_pop_u32(&buffer, 30);
    expect_pop_u32(&buffer, 40);
    expect_pop_u32(&buffer, 50);
    assert(ring_buffer_is_empty(&buffer));
    assert(buffer.dropped == 2);
}

enum { TRY_CAPACITY = 4 };

static void fill_with_try_push(RingBuffer *buffer, uint32_t *storage)
{
    ring_buffer_init(buffer, storage, sizeof(storage[0]), TRY_CAPACITY);
    for (uint32_t i = 1; i <= TRY_CAPACITY; ++i) {
        uint32_t value = 10 * i;
        bool success = ring_buffer_try_push(buffer, &value);
        assert(success);
        assert(buffer->count == i);
        assert(buffer->dropped == 0);
    }
    assert(ring_buffer_is_full(buffer));
}

static void expect_rejected_u32(RingBuffer *buffer, uint32_t value)
{
    const RingBuffer before = *buffer;
    bool success = ring_buffer_try_push(buffer, &value);
    assert(!success);
    assert(buffer->read_pos == before.read_pos);
    assert(buffer->write_pos == before.write_pos);
    assert(buffer->count == before.count);
    assert(buffer->dropped == before.dropped);
}

static void test_try_push_full(void)
{
    uint32_t storage[TRY_CAPACITY];
    RingBuffer buffer;
    fill_with_try_push(&buffer, storage);

    expect_rejected_u32(&buffer, 50);
    expect_rejected_u32(&buffer, 60);

    expect_pop_u32(&buffer, 10);
    expect_pop_u32(&buffer, 20);
    expect_pop_u32(&buffer, 30);
    expect_pop_u32(&buffer, 40);
    assert(ring_buffer_is_empty(&buffer));
    assert(buffer.dropped == 0);
}

static void test_try_push_recovery(void)
{
    uint32_t storage[TRY_CAPACITY];
    RingBuffer buffer;
    fill_with_try_push(&buffer, storage);

    expect_rejected_u32(&buffer, 50);
    expect_pop_u32(&buffer, 10);
    assert(!ring_buffer_is_full(&buffer));

    uint32_t value = 50;
    bool success = ring_buffer_try_push(&buffer, &value);
    assert(success);
    assert(ring_buffer_is_full(&buffer));
    assert(buffer.dropped == 0);
    expect_rejected_u32(&buffer, 60);

    expect_pop_u32(&buffer, 20);
    expect_pop_u32(&buffer, 30);
    expect_pop_u32(&buffer, 40);
    expect_pop_u32(&buffer, 50);
    assert(ring_buffer_is_empty(&buffer));
    assert(buffer.dropped == 0);
}

static void test_wraparound(void)
{
    uint32_t storage[TEST_CAPACITY];
    RingBuffer buffer;
    ring_buffer_init(&buffer, storage, sizeof(storage[0]), TEST_CAPACITY);

    push_u32(&buffer, 10);
    push_u32(&buffer, 20);
    expect_pop_u32(&buffer, 10);
    push_u32(&buffer, 30);
    push_u32(&buffer, 40);

    expect_pop_u32(&buffer, 20);
    expect_pop_u32(&buffer, 30);
    expect_pop_u32(&buffer, 40);
    assert(ring_buffer_is_empty(&buffer));
    assert(buffer.dropped == 0);
}

static void test_reset(void)
{
    uint32_t storage[TEST_CAPACITY];
    RingBuffer buffer;
    ring_buffer_init(&buffer, storage, sizeof(storage[0]), TEST_CAPACITY);

    push_u32(&buffer, 10);
    push_u32(&buffer, 20);
    push_u32(&buffer, 30);
    push_u32(&buffer, 40);
    assert(buffer.dropped == 1);
    ring_buffer_reset(&buffer);

    assert(ring_buffer_is_empty(&buffer));
    assert(buffer.read_pos == 0);
    assert(buffer.write_pos == 0);
    assert(buffer.count == 0);
    assert(buffer.dropped == 0);
    push_u32(&buffer, 99);
    expect_pop_u32(&buffer, 99);
    assert(ring_buffer_is_empty(&buffer));
}

static void test_element_sizes(void)
{
    uint8_t byte_storage[TEST_CAPACITY];
    uint32_t word_storage[TEST_CAPACITY];
    RingBuffer bytes;
    RingBuffer words;
    ring_buffer_init(&bytes, byte_storage, sizeof(byte_storage[0]), TEST_CAPACITY);
    ring_buffer_init(&words, word_storage, sizeof(word_storage[0]), TEST_CAPACITY);

    uint8_t first = 0x12;
    uint8_t second = 0xA5;
    ring_buffer_push(&bytes, &first);
    ring_buffer_push(&bytes, &second);
    push_u32(&words, UINT32_C(0x12345678));
    push_u32(&words, UINT32_C(0xA1B2C3D4));

    uint8_t output = 0;
    bool success = ring_buffer_pop(&bytes, &output);
    assert(success && output == first);
    success = ring_buffer_pop(&bytes, &output);
    assert(success && output == second);
    expect_pop_u32(&words, UINT32_C(0x12345678));
    expect_pop_u32(&words, UINT32_C(0xA1B2C3D4));
    assert(ring_buffer_is_empty(&bytes));
    assert(ring_buffer_is_empty(&words));
}

static void test_repeated_read_write(void)
{
    uint32_t storage[TEST_CAPACITY];
    RingBuffer buffer;
    ring_buffer_init(&buffer, storage, sizeof(storage[0]), TEST_CAPACITY);

    for (uint32_t value = 0; value < 200; value += 2) {
        push_u32(&buffer, value);
        push_u32(&buffer, value + 1);
        expect_pop_u32(&buffer, value);
        expect_pop_u32(&buffer, value + 1);
        assert(ring_buffer_is_empty(&buffer));
        assert(buffer.dropped == 0);
    }
}

int main(void)
{
    test_empty_read();
    puts("PASS: empty read");
    test_fill_and_read();
    puts("PASS: fill and read");
    test_overwrite_oldest();
    puts("PASS: overwrite oldest");
    test_try_push_full();
    puts("PASS: try push full");
    test_try_push_recovery();
    puts("PASS: try push recovery");
    test_wraparound();
    puts("PASS: wraparound");
    test_reset();
    puts("PASS: reset");
    test_element_sizes();
    puts("PASS: element sizes");
    test_repeated_read_write();
    puts("PASS: repeated read/write");
    return 0;
}
