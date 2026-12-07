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

// Determine which free list should contain a block
static std::size_t get_size_class(std::size_t size)
{
    for (std::size_t i = 0; i < kSizeClasses.size(); i++)
    {
        if (size <= kSizeClasses[i])
            return i;
    }

    // Large Block
    return NUM_SIZE_CLASSES - 1;
}

// Removing Free Blocks
static void remove_free_block(BlockHeader* block, std::size_t index)
{
    if (block->free_prev != nullptr)
        block->free_prev->free_next = block->free_next;
    else
        allocator.free_lists[index] = block->free_prev;
    
    if (block->free_next != nullptr)
        block->free_next->free_prev = block->free_prev;

    block->free_prev = nullptr;
    block->free_next = nullptr;
}

// Inserting block at first
static void insert_free_block(BlockHeader* block)
{
    const std::size_t index = get_size_class(block->size);

    block->free_prev = nullptr;
    block->free_next = allocator.free_lists[index];

    if (block->free_next != nullptr)
        block->free_next->free_prev = block;

    allocator.free_lists[index] = block;
}

// ----- Main Functions -----

bool allocator_init(std::size_t capacity)
{
    constexpr std::size_t alignment = alignof(std::max_align_t);

    if (allocator.heap_start != nullptr)
        return false;
    
    
    if (capacity < sizeof(BlockHeader) + alignment)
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

    for (auto& list: allocator.free_lists)
        list = nullptr;

    // calculating aligned payload capacity
    std::size_t payload_size = capacity - sizeof(BlockHeader);

    payload_size -= payload_size % alignment;

    // Create initial free block
    BlockHeader* init_block = ::new (memory) BlockHeader{
        payload_size,
        0,
        nullptr,
        nullptr,
        true
    };

    // INset it into its appropriate size class
    const std::size_t index = get_size_class(init_block->size);

    allocator.free_lists[index] = init_block;

    return true;
};

void* allocator_alloc(std::size_t size)
{
    if (allocator.heap_start == nullptr || size == 0)
        return nullptr;

    const std::size_t aligned_size = align_size(size);

    if (aligned_size == 0)
        return nullptr;

    const std::size_t start_index = get_size_class(aligned_size);

    // Search this class and all larger classes
    for (size_t i =start_index; i < NUM_SIZE_CLASSES; i++)
    {
        BlockHeader* current = allocator.free_lists[i];

        while (current != nullptr)
        {
            if (current->size >= aligned_size)
                break;

            current = current->free_next;
        }

        if (current == nullptr)
            continue;

        // Remove selected block from its free list
        remove_free_block(current, i);

        const std::size_t remaining = current->size - aligned_size;

        constexpr std::size_t alignment = alignof(std::max_align_t);

        // Split if enough space remains for a useful block.
        if (remaining >= sizeof(BlockHeader) + alignment)
        {
            auto* split_address = 
                reinterpret_cast<std::byte*>(current)
                + sizeof(BlockHeader) + aligned_size;

            const std::size_t new_size = 
                remaining - sizeof(BlockHeader);

            BlockHeader* new_block = ::new (
                static_cast<void*> (split_address)
            ) BlockHeader {
                new_size,
                aligned_size,
                nullptr,
                nullptr,
                true
            };

            current->size = aligned_size;

           // Update the next physical block's previous size.
            auto* next_address =
                reinterpret_cast<std::byte*>(new_block)
                + sizeof(BlockHeader) + new_block->size;

            auto* heap_end =
                reinterpret_cast<std::byte*>(allocator.heap_start)
                + allocator.heap_size;

            if (next_address < heap_end)
            {
                auto* next_block =
                    reinterpret_cast<BlockHeader*>(next_address);

                next_block->prev_size = new_block->size;
            }

            // Insert remainder into its appropriate size class.
            insert_free_block(new_block);

        }

        // Mark selected block as allocated.
        current->is_free = false;

        return reinterpret_cast<std::byte*>(current)
               + sizeof(BlockHeader);

    }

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