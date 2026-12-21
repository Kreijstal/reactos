/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>
#include <stddef.h>

#define MDNS_MAX 1400
size_t DisplayQuery(uint8_t *packet);
int DisplayQuestion(const uint8_t *packet, size_t length);
size_t DisplayAnswer(uint8_t *packet, const char *name, const char *id,
                     const uint8_t *ip, unsigned transaction);
int DisplayName(const uint8_t *packet, size_t length, char *name);
