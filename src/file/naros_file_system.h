#pragma once

#include "base.h"

struct Block_Device;

b8 naf_initialize(const struct Block_Device *device);
b8 naf_create(const struct Block_Device *device, const Str8 path);
u32 naf_write(const struct Block_Device *device, const Str8 path, const Str8 data);
u32 naf_read(const struct Block_Device *device, const Str8 path, void *destination, const u32 capacity);
