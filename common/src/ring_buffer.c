#include "ring_buffer.h"

#include <string.h>

static size_t next_position(size_t position, size_t capacity)
{
    ++position;
    return position == capacity ? 0 : position;
}

void ring_buffer_init(RingBuffer *buffer, void *storage,
                      size_t element_size, size_t capacity)
{
    buffer->storage = storage;
    buffer->element_size = element_size;
    buffer->capacity = capacity;
    ring_buffer_reset(buffer);
}

void ring_buffer_reset(RingBuffer *buffer)
{
    buffer->read_pos = 0;
    buffer->write_pos = 0;
    buffer->count = 0;
    buffer->dropped = 0;
}

bool ring_buffer_is_empty(const RingBuffer *buffer)
{
    return buffer->count == 0;
}

bool ring_buffer_is_full(const RingBuffer *buffer)
{
    return buffer->count == buffer->capacity;
}

void ring_buffer_push(RingBuffer *buffer, const void *element)
{
    unsigned char * slot=
        buffer->storage +   buffer->write_pos * buffer->element_size;
        if (ring_buffer_is_full(buffer)) {
        buffer->read_pos = next_position(buffer->read_pos, buffer->capacity);
        ++buffer->dropped;
    } else {
        ++buffer->count;
    }

    memcpy(slot, element, buffer->element_size);
    buffer->write_pos = next_position(buffer->write_pos, buffer->capacity);
}

bool ring_buffer_try_push(RingBuffer *buffer, const void *element)
{
    // 缓冲区已满，拒绝写入
    if (ring_buffer_is_full(buffer))
    {
        return false;
    }

    // 缓冲区未满，复用原有写入接口
    ring_buffer_push(buffer, element);

    return true;
}

bool ring_buffer_pop(RingBuffer *buffer, void *output)
{
    if (ring_buffer_is_empty(buffer)) {
        return false;
    }

    const unsigned char *slot =
        buffer->storage + buffer->read_pos * buffer->element_size;

    memcpy(output, slot, buffer->element_size);
    buffer->read_pos = next_position(buffer->read_pos, buffer->capacity);
    --buffer->count;
    return true;
}