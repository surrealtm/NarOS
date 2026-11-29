#include "naros_file_system.h"
#include "block_device/block_device.h"

#define NAF_CHUNK_ADDRESS_INVALID U32_MAX
#define NAF_CHUNK_PATH_CAPACITY 32

static const char NAF_ROOT_CHUNK_MAGIC[] = "naros_file_system";

STATIC_ASSERT(sizeof(NAF_ROOT_CHUNK_MAGIC) <= NAF_CHUNK_PATH_CAPACITY);

typedef u32 Naf_Chunk_Address;

typedef struct Naf_Chunk_Header {
    Naf_Chunk_Address next_file;
    Naf_Chunk_Address first_child_file;
    Naf_Chunk_Address next_chunk_for_file;
    u32 user_size_in_bytes;
    char path[NAF_CHUNK_PATH_CAPACITY];
} PACKED_STRUCT Naf_Chunk_Header;

typedef struct Write_Result {
    b8 success;
    u32 bytes_written;
} Write_Result;

typedef struct Read_Result {
    b8 success;
    Naf_Chunk_Header header;
    u32 bytes_read;
} Read_Result;

static
Naf_Chunk_Address root_chunk_address(const Block_Device *device) {
    return device->block_count - 1;
}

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

static inline
b8 chunk_matches_path(const Naf_Chunk_Header *header, const Str8 path) {
    return str8_equals(str8_from_array(header->path), path);
}

static
Write_Result write_chunk(const Block_Device *device, const Naf_Chunk_Address address, const Naf_Chunk_Header header, const Str8 data) {
    if (address == NAF_CHUNK_ADDRESS_INVALID) return (Write_Result) { .success = false };
    assert((u32) data.count <= device->block_size_in_bytes - sizeof(Naf_Chunk_Header), "Trying to write too much data into a Naf Chunk");
    char buffer[device->block_size_in_bytes];
    clear_memory(buffer, sizeof(buffer));
    copy_memory(&buffer[0], &header, sizeof(Naf_Chunk_Header));
    copy_memory(&buffer[sizeof(Naf_Chunk_Header)], data.data, data.count);
    const b8 success = block_device_write(device, address, buffer);
    return (Write_Result) { success, data.count };
}

static
Read_Result read_chunk(const Block_Device *device, const Naf_Chunk_Address address, void *destination, const u32 capacity) {
    if (address == NAF_CHUNK_ADDRESS_INVALID) return (Read_Result) { .success = false };
    char buffer[device->block_size_in_bytes];
    const b8 success = block_device_read(device, address, buffer);
    const Naf_Chunk_Header header = *(Naf_Chunk_Header *) buffer;
    const u32 bytes_read = min(capacity, header.user_size_in_bytes);
    copy_memory(destination, &buffer[sizeof(Naf_Chunk_Header)], bytes_read);
    return (Read_Result) { success, header, bytes_read };
}

static inline
Read_Result read_chunk_header(const Block_Device *device, const Naf_Chunk_Address address) {
    return read_chunk(device, address, null, 0);
}

static
Read_Result read_root_chunk(const Block_Device *device) {
    const Naf_Chunk_Address root_address = root_chunk_address(device);
    const Read_Result result = read_chunk_header(device, root_address);

    if (compare_memory(result.header.path, NAF_ROOT_CHUNK_MAGIC, sizeof(NAF_ROOT_CHUNK_MAGIC)) != 0) {
        // This is not a valid root chunk!
        return (Read_Result) { .success = false };
    }

    return result;
}

static
Naf_Chunk_Address resolve_chunk_address(const Block_Device *device, const Str8 path) {
    const Read_Result root_chunk = read_root_chunk(device);
    if (!root_chunk.success) return NAF_CHUNK_ADDRESS_INVALID;

    Naf_Chunk_Address current_address = root_chunk.header.first_child_file;
    while (current_address != NAF_CHUNK_ADDRESS_INVALID) {
        const Read_Result current_chunk = read_chunk_header(device, current_address);
        assert(current_chunk.success, "Failed to read a chunk during path resolution.");
        if (chunk_matches_path(&current_chunk.header, path)) return current_address;
        current_address = current_chunk.header.next_file;
    }

    return NAF_CHUNK_ADDRESS_INVALID;
}

// ---------------------------------------------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------------------------------------------

b8 naf_initialize(const Block_Device *device) {
    const Read_Result result = read_root_chunk(device);
    if (result.success) return true;

    const Str8 data = str8("");
    const Naf_Chunk_Header root_header = prepare_chunk_header(str8(NAF_ROOT_CHUNK_MAGIC), data);
    return write_chunk(device, root_chunk_address(device), root_header, data).success;
}

u32 naf_write(const Block_Device *device, const Str8 path, const Str8 data) {
    const Naf_Chunk_Address address = resolve_chunk_address(device, path);
    const Naf_Chunk_Header header = prepare_chunk_header(path, data);
    const Write_Result result = write_chunk(device, address, header, data);
    return result.success ? result.bytes_written : 0;
}

u32 naf_read(const Block_Device *device, const Str8 path, void *destination, const u32 capacity) {
    const Naf_Chunk_Address address = resolve_chunk_address(device, path);
    const Read_Result result = read_chunk(device, address, destination, capacity);
    return result.success ? result.bytes_read : 0;
}

