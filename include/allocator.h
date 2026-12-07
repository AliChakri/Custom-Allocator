#pragma once

#include <cstddef>
#include <array>

inline constexpr std::array<std::size_t, 9> kSizeClasses = {
    16, 32, 64, 128, 256, 512, 1024, 2048, 4096
};

constexpr std::size_t NUM_SIZE_CLASSES = 10;

struct alignas(std::max_align_t) BlockHeader
{
    std::size_t size;
    // lets us calculate the previous block's address directly:
    std::size_t prev_size;

    BlockHeader* free_prev;
    BlockHeader* free_next;

    bool is_free;
};

struct AllocatorState
{
    void* heap_start;
    std::size_t heap_size;

    BlockHeader* free_lists[NUM_SIZE_CLASSES];
};

bool allocator_init(std::size_t capacity);
void* allocator_alloc(std::size_t size);

bool allocator_free(void* ptr);
bool allocator_reset();
bool allocator_destroy();

extern AllocatorState allocator;
extern size_t kSizeClasses;