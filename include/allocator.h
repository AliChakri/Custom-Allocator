#pragma once

#include <cstddef>

struct alignas(std::max_align_t) BlockHeader
{
    std::size_t size;
    BlockHeader* next;
    bool is_free;
};

struct AllocatorState
{
    void* heap_start;
    std::size_t heap_size;
    BlockHeader* free_list;
};

bool allocator_init(std::size_t capacity);
void* allocator_alloc(std::size_t size);

bool allocator_free(void* ptr);
bool allocator_reset();
bool allocator_destroy();

extern AllocatorState allocator;