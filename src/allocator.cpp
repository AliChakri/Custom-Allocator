#include "../include/allocator.h";

#include <sys/mman.h>
#include <limits>
#include <cstdint>
#include <new>

AllocatorState allocator{};

// ----- Helpers -----

// Round a requested size up to max_align_t alignment.
static std::size_t align_size(std::size_t size)
{
    constexpr std::size_t alignment = alignof(std::max_align_t);

    const std::size_t remainder = size % alignment;

    if (remainder == 0)
        return size;

    const std::size_t padding = alignment - remainder;

    // Prevent integer overflow.
    if (size > std::numeric_limits<std::size_t>::max() - padding)
        return 0;

    return size + padding;
}

// ----- Main Functions -----

bool allocator_init(std::size_t capacity)
{
    if (capacity == 0)
        return false;
    
    void* memory = mmap(
        nullptr, // Let Kernel choose cirtual address
        capacity, 
        PROT_READ | PROT_WRITE, // Memory can Be Read & Modified
        MAP_PRIVATE | MAP_ANONYMOUS, // Private mapping for process & not Backed by File
        -1, // No FIle Descriptor
        0   // no file offset
    );

    if (memory == MAP_FAILED)
        return false;

    // Init the Global Heap
    allocator.heap_start = memory;
    allocator.heap_size = capacity;

    allocator.free_list = static_cast<BlockHeader*>(memory);

    allocator.free_list->size = capacity - sizeof(BlockHeader);
    allocator.free_list->next = nullptr;
    allocator.free_list->is_free = true;

    return true;
};

void* allocator_alloc(std::size_t size)
{
    if (size == 0)
        return nullptr;

    const std::size_t aligned_size = align_size(size);

    if (aligned_size == 0)
        return nullptr;

    // Pointer to the link ( prev node's next) that points to the current free block.
    BlockHeader** current_link = &allocator.free_list;

    while (*current_link != nullptr)
    {
        BlockHeader* current = *current_link;

        // First Fit: skip blocks that are too small.
        if (current->size < aligned_size)
        {
            current_link = &current->next;
            continue;
        }

        // Calculate remaining payload space.
        const std::size_t remaining = current->size - aligned_size;

        constexpr std::size_t alignment = alignof(std::max_align_t);

        // Split only if the remainder can hold another header
        // and at least one aligned payload unit.
        if (remaining >= sizeof(BlockHeader) + alignment)
        {
            auto* payload =
                reinterpret_cast<std::byte*>(current) + sizeof(BlockHeader);

            auto* split_address = payload + aligned_size;

            BlockHeader* new_block = ::new (
                static_cast<void*>(split_address)
            ) BlockHeader{
                remaining - sizeof(BlockHeader),
                current->next,
                true
            };

            // Replace the original free-list entry with the remainder.
            *current_link = new_block;

            current->size = aligned_size;
        }
        else
        {
            // Not enough room for another useful block.
            // Allocate the entire block.
            *current_link = current->next;
        }

        current->next = nullptr;
        current->is_free = false;

        // Return the address immediately after the header.
        return reinterpret_cast<std::byte*>(current)
               + sizeof(BlockHeader);
    }

    // No suitable free block was found.
    return nullptr;
};

bool allocator_free(void* ptr)
{
    if (ptr == nullptr || allocator.heap_start == nullptr)
        return false;
    
    // Get the block header located immediately before the payload.
    auto* block = reinterpret_cast<BlockHeader*>(
        static_cast<std::byte*>(ptr) - sizeof(BlockHeader)
    );

    // Check that pointer belongs to our heap
    const auto start = reinterpret_cast<std::uintptr_t>(allocator.heap_start);
    const auto end = start + allocator.heap_size;
    const auto address = reinterpret_cast<std::uintptr_t>(block);

    if (address < start || address + sizeof(BlockHeader) > end)
        return false;
    
    if (block->is_free)
        return false;

    // Find correct possition(addr order)
    BlockHeader* prev = nullptr;
    BlockHeader* current = allocator.free_list;

    while
    (current != nullptr && reinterpret_cast<std::uintptr_t>(current) < address)
    {
        prev = current;
        current = current->next;
    }

    // Inserting Block
    block->is_free = true;
    block->next = current;

    if (prev != nullptr)
        prev->next = block;
    else
        allocator.free_list = block;
    
    // Calculate Physiscal end of block
    auto block_end = [](BlockHeader* b)
    {
        return reinterpret_cast<std::byte*>(b)
                + sizeof(BlockHeader) + b->size;
    };

    // Merge with next block if adjacent
    if (current != nullptr && block_end(block) == reinterpret_cast<std::byte*>(current))
    {
        block->size += sizeof(BlockHeader) + current->size;
        block->next = current->next;
    }

    // Merge with the previous block if adjacent.
    if (prev != nullptr && block_end(prev) ==
                reinterpret_cast<std::byte*>(block))
    {
        prev->size += sizeof(BlockHeader) + block->size;
        prev->next = block->next;
    }
    
    return true;
};

bool allocator_reset()
{
    if (allocator.heap_start == nullptr)
        return false;

    // Recreate one large free block covering the entire heap.
    allocator.free_list = static_cast<BlockHeader*>(allocator.heap_start);

    allocator.free_list->size = 
        allocator.heap_size - sizeof(BlockHeader);
    
    allocator.free_list->next = nullptr;
    allocator.free_list->is_free = true;

    return true;
};

bool allocator_destroy()
{
    if (allocator.heap_start == nullptr)
        return false;
    
    if (munmap(allocator.heap_start, allocator.heap_size) == -1)
        return false;

    allocator.heap_start = nullptr;
    allocator.heap_size = 0;
    allocator.free_list = nullptr;

    return true;
};