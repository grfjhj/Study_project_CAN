#ifndef COMMON_RING_BUFFER_H
#define COMMON_RING_BUFFER_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    unsigned char *storage; //存储区起始地址
    size_t element_size;    //	一条记录占多少字节
    size_t capacity;
    size_t read_pos;
    size_t write_pos;
    size_t count;           //	当前有多少条记录可以读
    size_t dropped;         //	自初始化或上次重置以来，被覆盖的旧记录数
} RingBuffer;


void ring_buffer_init(RingBuffer *buffer, void *storage,
                      size_t element_size, size_t capacity);
void ring_buffer_reset(RingBuffer *buffer);

bool ring_buffer_is_empty(const RingBuffer *buffer);
bool ring_buffer_is_full(const RingBuffer *buffer);

void ring_buffer_push(RingBuffer *buffer, const void *element);
/* 尝试写入记录，缓冲区满时拒绝写入 */
bool ring_buffer_try_push(RingBuffer *buffer, const void *element);
bool ring_buffer_pop(RingBuffer *buffer, void *output);

/* 批量复制最旧的若干条记录，不移除原始记录 */
size_t ring_buffer_peek_batch(const RingBuffer *buffer,void *output,size_t max_count);

#endif