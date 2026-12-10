#ifndef CRC_H
#define CRC_H

#include <stddef.h>
#include <stdint.h>

uint16_t CRC16_Calculate(const uint8_t *data, size_t length);
uint32_t CRC32_Calculate(const uint8_t *data, size_t length);

#endif