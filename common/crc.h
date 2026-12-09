/*
 * crc.h - CRC-32 (IEEE 802.3 / zlib, used by the .cnry format) and CRC-8
 * (poly 0x07, init 0x00, used by the optional UART frame protocol).
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef CANARY_CRC_H
#define CANARY_CRC_H

#include <stddef.h>
#include <stdint.h>

uint32_t crc32_ieee(const void *data, size_t len);
uint8_t crc8_07(const void *data, size_t len);

#endif /* CANARY_CRC_H */
