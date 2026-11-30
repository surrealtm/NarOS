#include "naros_file_system.h"
#include "alloc/alloc_kernel.h"
#include "block_device/block_device.h"
#include "output.h"

#define NAF_CHUNK_ADDRESS_INVALID U32_MAX
#define NAF_CHUNK_PATH_CAPACITY 32
#define NAF_DELIMITER '/'
#define BITS_PER_BUCKET 32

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

typedef struct Naf_Block_Occupation {
    u32 block_count;
    u32 *bits;
} Naf_Block_Occupation;

typedef struct Naf_Block_Occupation_List {
    struct Naf_Block_Occupation_List *next;
    Naf_Block_Occupation occupation;
    const Block_Device *device;
} Naf_Block_Occupation_List;

typedef struct Write_Result {
    b8 success;
    u32 bytes_written;
} Write_Result;

typedef struct Read_Result {
    b8 success;
    Naf_Chunk_Header header;
    u32 bytes_read;
} Read_Result;

static Naf_Block_Occupation_List *first_occupation;

// ---------------------------------------------------------------------------------------------------------------
// Block Occupation
// ---------------------------------------------------------------------------------------------------------------

static Naf_Chunk_Address root_chunk_address(const Block_Device *);
static Read_Result read_chunk_header(const Block_Device *, const Naf_Chunk_Address);

static inline
u32 bucket_count_for_block_count(const u32 block_count) {
    return align(block_count, BITS_PER_BUCKET) / BITS_PER_BUCKET;
}

static inline
void initialize_block_occupation(Naf_Block_Occupation *occupation, const u32 block_count) {
    alloc_deallocate_region(occupation->bits);
    const u32 bucket_count  = bucket_count_for_block_count(block_count);
    occupation->block_count = block_count;
    occupation->bits = alloc_allocate_region(bucket_count * sizeof(u32));
}

static inline
void update_block_occupation(Naf_Block_Occupation *occupation, const Naf_Chunk_Address address, const b8 occupied) {
    sanity_check(address < occupation->block_count, "Tried to access the naf block occupation out-of-bounds.");
    const u32 bucket_idx = address / BITS_PER_BUCKET;
    const u32 idx_in_bucket = address % BITS_PER_BUCKET;
    occupation->bits[bucket_idx] = (occupied << idx_in_bucket) | (occupation->bits[bucket_idx] & ~(1 << idx_in_bucket));
}

static inline
void occupy_walk_file_chunks(Naf_Block_Occupation *occupation, const Block_Device *device, Naf_Chunk_Address current_address) {
    while (current_address != NAF_CHUNK_ADDRESS_INVALID) {
        update_block_occupation(occupation, current_address, true);

        const Read_Result current_chunk = read_chunk_header(device, current_address);
        sanity_check(current_chunk.success, "Failed to read a chunk while filling the block occupation.");
        current_address = current_chunk.header.next_chunk_for_file;
    }
}

static inline
void occupy_walk_neighbors(Naf_Block_Occupation *occupation, const Block_Device *device, Naf_Chunk_Address current_address) {
    while (current_address != NAF_CHUNK_ADDRESS_INVALID) {
        occupy_walk_file_chunks(occupation, device, current_address);

        const Read_Result current_chunk = read_chunk_header(device, current_address);
        sanity_check(current_chunk.success, "Failed to read a chunk while filling the block occupation.");
        occupy_walk_neighbors(occupation, device, current_chunk.header.first_child_file);
        current_address = current_chunk.header.next_file;
    }
}

static inline
void fill_block_occupation(Naf_Block_Occupation *occupation, const Block_Device *device) {
    occupy_walk_neighbors(occupation, device, root_chunk_address(device));
}

static
Naf_Chunk_Address occupy_chunk(Naf_Block_Occupation *occupation) {
    const u32 bucket_count = bucket_count_for_block_count(occupation->block_count);
    for (s64 bucket_idx = bucket_count - 1; bucket_idx >= 0; --bucket_idx) {
        const u32 inverted_bucket = ~occupation->bits[bucket_idx];
        if (inverted_bucket == 0) continue;
        const u32 idx_in_bucket = highest_bit_set(inverted_bucket);
        const Naf_Chunk_Address address = (bucket_idx * BITS_PER_BUCKET) + idx_in_bucket;
        update_block_occupation(occupation, address, true);
        return address;
    }

    return NAF_CHUNK_ADDRESS_INVALID;
}

static
Naf_Block_Occupation *lookup_occupation(const Block_Device *device) {
    Naf_Block_Occupation_List *entry = first_occupation;

    while (entry) {
        if (entry->device == device) return &entry->occupation;
    }

    entry = alloc_allocate_region(sizeof(Naf_Block_Occupation_List));
    ZERO_STRUCT(entry);
    entry->next = first_occupation;
    entry->device = device;
    initialize_block_occupation(&entry->occupation, device->block_count);
    fill_block_occupation(&entry->occupation, device);
    first_occupation = entry;
    return &entry->occupation;
}

// ---------------------------------------------------------------------------------------------------------------
// Chunk API
// ---------------------------------------------------------------------------------------------------------------

static
Naf_Chunk_Address root_chunk_address(const Block_Device *device) {
    return device->block_count - 1;
}

static
Naf_Chunk_Header prepare_chunk_header(const Str8 path, const Str8 data) {
    sanity_check(path.count <= NAF_CHUNK_PATH_CAPACITY, "The path for a Naf Chunk Header is too long.");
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
void update_chunk_header(Naf_Chunk_Header *header, const u32 user_size_in_bytes) {
    header->user_size_in_bytes = user_size_in_bytes;
}

static inline
b8 chunk_matches_path(const Naf_Chunk_Header *header, const Str8 path) {
    return str8_equals(str8_from_array(header->path), path);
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
Write_Result write_chunk(const Block_Device *device, const Naf_Chunk_Address address, const Naf_Chunk_Header header, const Str8 data) {
    if (address == NAF_CHUNK_ADDRESS_INVALID) return (Write_Result) { .success = false };
    sanity_check((u32) data.count <= device->block_size_in_bytes - sizeof(Naf_Chunk_Header), "Trying to write too much data into a Naf Chunk");
    char buffer[device->block_size_in_bytes];
    clear_memory(buffer, sizeof(buffer));
    copy_memory(&buffer[0], &header, sizeof(Naf_Chunk_Header));
    copy_memory(&buffer[sizeof(Naf_Chunk_Header)], data.data, data.count);
    const b8 success = block_device_write(device, address, buffer);
    return (Write_Result) { success, data.count };
}

static
Write_Result write_chunk_header(const Block_Device *device, const Naf_Chunk_Address address, const Naf_Chunk_Header header) {
    char user_data[device->block_size_in_bytes - sizeof(Naf_Chunk_Header)];
    const Read_Result read_result = read_chunk(device, address, user_data, sizeof(user_data));
    if (!read_result.success) return (Write_Result) { .success = false };

    return write_chunk(device, address, header, (Str8) { user_data, read_result.header.user_size_in_bytes });
}

static
Read_Result read_root_chunk(const Block_Device *device) {
    const Naf_Chunk_Address root_address = root_chunk_address(device);
    const Read_Result result = read_chunk_header(device, root_address);
    if (!result.success) return result;

    if (compare_memory(result.header.path, NAF_ROOT_CHUNK_MAGIC, sizeof(NAF_ROOT_CHUNK_MAGIC)) != 0) {
        // This is not a valid root chunk!
        return (Read_Result) { .success = false };
    }

    return result;
}

// ---------------------------------------------------------------------------------------------------------------
// Path Management
// ---------------------------------------------------------------------------------------------------------------

static
Str8 next_component_from_path(Str8 *path) {
    const s32 delimiter = str8_find_character(*path, NAF_DELIMITER);
    if (delimiter == path->count) {
        const Str8 component = *path;
        *path = str8("");
        return component;
    }

    const Str8 component = str8_substring(*path, 0, delimiter - 1);
    *path = str8_substring(*path, delimiter + 1, path->count - 1);
    return component;
}

static
Naf_Chunk_Address resolve_chunk_address(const Block_Device *device, const Str8 path) {
    if (path.count == 0 || path.data[0] != NAF_DELIMITER) return NAF_CHUNK_ADDRESS_INVALID;

    Naf_Chunk_Address current_address = root_chunk_address(device);
    Str8 remaining_path = str8_substring(path, 1, path.count - 1); // Cut away the root delimiter

    while (current_address != NAF_CHUNK_ADDRESS_INVALID && remaining_path.count > 0) {
        const Str8 component = next_component_from_path(&remaining_path);

        const Read_Result parent_chunk = read_chunk_header(device, current_address);
        if (!parent_chunk.success) {
            return NAF_CHUNK_ADDRESS_INVALID;
        }

        current_address = parent_chunk.header.first_child_file;

        while (current_address != NAF_CHUNK_ADDRESS_INVALID) {
            const Read_Result child_chunk = read_chunk_header(device, current_address);

            if (!child_chunk.success) {
                return NAF_CHUNK_ADDRESS_INVALID;
            }

            if (chunk_matches_path(&child_chunk.header, component)) {
                // Found the chunk for this component, continue with the next component
                break;
            }

            current_address = child_chunk.header.next_file;
        }
    }

    return (current_address != NAF_CHUNK_ADDRESS_INVALID && remaining_path.count == 0) ? current_address : NAF_CHUNK_ADDRESS_INVALID;
}

static
Naf_Chunk_Address create_single_file(const Block_Device *device, const Naf_Chunk_Address parent_address, const Str8 path) {
    const Str8 data = str8("");

    Read_Result parent_header = read_chunk_header(device, parent_address);
    if (!parent_header.success) return false;

    Naf_Block_Occupation *occupation = lookup_occupation(device);
    const Naf_Chunk_Address address = occupy_chunk(occupation);
    if (address == NAF_CHUNK_ADDRESS_INVALID) return false;

    Naf_Chunk_Header header = prepare_chunk_header(path, data);
    header.next_file = parent_header.header.first_child_file;
    const Write_Result result = write_chunk(device, address, header, data);

    if (result.success) {
        parent_header.header.first_child_file = address;
        return write_chunk_header(device, parent_address, parent_header.header).success ? address : NAF_CHUNK_ADDRESS_INVALID;
    }

    return NAF_CHUNK_ADDRESS_INVALID;
}

// ---------------------------------------------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------------------------------------------

b8 naf_initialize(const Block_Device *device) {
    const Read_Result result = read_root_chunk(device);
    if (!result.success) {
        const Str8 data = str8("");
        const Naf_Chunk_Header root_header = prepare_chunk_header(str8(NAF_ROOT_CHUNK_MAGIC), data);
        if (!write_chunk(device, root_chunk_address(device), root_header, data).success) return false;
    }

    lookup_occupation(device);
    return true;
}

b8 naf_create(const Block_Device *device, const Str8 path) {
    if (path.count == 0 || path.data[0] != NAF_DELIMITER) return false;

    Naf_Chunk_Address parent_address = root_chunk_address(device);
    Str8 remaining_path = str8_substring(path, 1, path.count - 1);

    while (parent_address != NAF_CHUNK_ADDRESS_INVALID && remaining_path.count > 0) {
        const Str8 component = next_component_from_path(&remaining_path);
        Naf_Chunk_Address component_address = resolve_chunk_address(device, component);
        if (component_address == NAF_CHUNK_ADDRESS_INVALID) {
            component_address = create_single_file(device, parent_address, component);
        }

        parent_address = component_address;
    }

    return parent_address != NAF_CHUNK_ADDRESS_INVALID && remaining_path.count == 0;
}

u32 naf_write(const Block_Device *device, const Str8 path, const Str8 data) {
    // @Incomplete: Handle multiple chunks per file
    const Naf_Chunk_Address address = resolve_chunk_address(device, path);
    Read_Result header = read_chunk_header(device, address);
    update_chunk_header(&header.header, data.count);
    const Write_Result result = write_chunk(device, address, header.header, data);
    return result.success ? result.bytes_written : 0;
}

u32 naf_read(const Block_Device *device, const Str8 path, void *destination, const u32 capacity) {
    // @Incomplete: Handle multiple chunks per file
    const Naf_Chunk_Address address = resolve_chunk_address(device, path);
    const Read_Result result = read_chunk(device, address, destination, capacity);
    return result.success ? result.bytes_read : 0;
}

