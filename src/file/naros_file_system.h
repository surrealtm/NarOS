#pragma once

#include "base.h"

struct Block_Device;

b8 naf_write(const struct Block_Device *device, const Str8 path, const Str8 data);
