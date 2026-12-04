/*
 * Copyright (c) 2024 Particle Industries, Inc.  All rights reserved.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation, either
 * version 3 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see <http://www.gnu.org/licenses/>.
 */

#pragma once

#include <stdint.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif // __cplusplus

#define EFUSE_LOGICAL_SIZE      1024
#define EFUSE_SUCCESS           1
#define EFUSE_FAILURE           0

int efuse_read_logical(uint32_t offset, uint8_t* buf, size_t size);
int efuse_write_logical(uint32_t offset, const uint8_t* buf, size_t size);
void efuse_lock(void);
void efuse_unlock(void);

#ifdef __cplusplus
}
#endif // __cplusplus
