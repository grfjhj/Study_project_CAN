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


size_t ring_buffer_peek_batch(
    const RingBuffer *buffer,
    void *output,
    size_t max_count)
{
    // 1. 检查输入参数
    if (buffer == NULL ||
        output == NULL ||
        max_count == 0U)
    {
        return 0U;
    }

    // 2. 检查缓冲区状态
    if (buffer->storage == NULL ||
        buffer->capacity == 0U ||
        buffer->element_size == 0U ||
        buffer->count == 0U)
    {
        return 0U;
    }

    // 3. 确定实际复制数量
    size_t copy_count = buffer->count;

    if (copy_count > max_count)
    {
        copy_count = max_count;
    }

    // 4. 计算从当前读取位置到数组末尾的元素数量
    size_t first_count =
        buffer->capacity - buffer->read_pos;

    if (first_count > copy_count)
    {
        first_count = copy_count;
    }

    // 5. 计算第一段数据的起始地址
    const unsigned char *src =
        buffer->storage +
        buffer->read_pos * buffer->element_size;

    unsigned char *dst = output;

    // 6. 复制第一段连续数据
    memcpy(
        dst,
        src,
        first_count * buffer->element_size
    );

    // 7. 计算跨越数组尾部后的剩余数量
    size_t second_count =
        copy_count - first_count;

    // 8. 如果发生回绕，从数组起始位置继续复制
    if (second_count > 0U)
    {
        memcpy(
            dst + first_count * buffer->element_size,
            buffer->storage,
            second_count * buffer->element_size
        );
    }

    // 9. 返回实际复制数量
    return copy_count;
}