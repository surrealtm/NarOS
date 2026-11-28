#include "naros_file_system.h"
#include "block_device/block_device.h"

#define NAF_CHUNK_ADDRESS_INVALID U32_MAX
#define NAF_CHUNK_PATH_CAPACITY 32

typedef u32 Naf_Chunk_Address;

typedef struct Naf_Chunk_Header {
    Naf_Chunk_Address next_file;
    Naf_Chunk_Address first_child_file;
    Naf_Chunk_Address next_chunk_for_file;
    u32 user_size_in_bytes;
    char path[NAF_CHUNK_PATH_CAPACITY];
} PACKED_STRUCT Naf_Chunk_Header;

static
Naf_Chunk_Header prepare_chunk_header(const Str8 path, const Str8 data) {
    assert(path.count <= NAF_CHUNK_PATH_CAPACITY, "The path for a Naf Chunk Header is too long.");
    Naf_Chunk_Header header;
    header.next_file           = NAF_CHUNK_ADDRESS_INVALID;
    header.first_child_file    = NAF_CHUNK_ADDRESS_INVALID;
    header.next_chunk_for_file = NAF_CHUNK_ADDRESS_INVALID;
    header.user_size_in_bytes  = data.count;
    clear_memory(header.path, sizeof(header.path));
    copy_memory(header.path, path.data, path.count);
    return header;
}

static
void write_chunk(const Block_Device *device, const Naf_Chunk_Address lba, const Naf_Chunk_Header header, const Str8 data) {
    assert((u32) data.count <= device->block_size_in_bytes - sizeof(Naf_Chunk_Header), "Trying to write too much data into a Naf Chunk");
    char buffer[device->block_size_in_bytes];
    copy_memory(&buffer[0], &header, sizeof(Naf_Chunk_Header));
    copy_memory(&buffer[sizeof(Naf_Chunk_Header)], data.data, data.count);
    block_device_write(device, lba, buffer);
}

b8 naf_write(const Block_Device *device, const Str8 path, const Str8 data) {
    const Naf_Chunk_Header header = prepare_chunk_header(path, data);
    const Naf_Chunk_Address address = device->block_count - 1;
    write_chunk(device, address, header, data);
    return true;
}

