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
        allocator.free_lists[index] = block->free_next;
    
    if (block->free_next != nullptr)
        block->free_next->free_prev = nullptr;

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
    
    for (size_t i = start_index; i < NUM_SIZE_CLASSES; i++)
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
        
        // Remove Selected block from its free list
        remove_free_block(current, i);

        const std::size_t remaining = current->size - aligned_size;

        constexpr std::size_t alignment = alignof(std::max_align_t);

        // Split if enough space remains for sueful block
        if (remaining >= sizeof(BlockHeader) + alignment)
        {
            auto* split_address = 
                reinterpret_cast<std::byte*> (current)
                + sizeof(BlockHeader) + aligned_size;

            const std::size_t new_size = remaining - sizeof(BlockHeader);

            BlockHeader* new_block = ::new (
                static_cast<void*> (split_address)
            ) BlockHeader {
                new_size,
                aligned_size,
                nullptr,
                nullptr,
                true
            };

            current->size =  aligned_size;

            // Update next physical block's previous size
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

            // Insert remainder into its appropriate size class
            insert_free_block(new_block);
        }

        // Mark selected block as allocated
        current->is_free = false;

        return reinterpret_cast<std::byte*>(current)
                + sizeof(BlockHeader);
    }
    
    return nullptr;
}

bool allocator_free(void* ptr)
{
    if (ptr == nullptr || allocator.heap_start == nullptr)
        return false;
    
    auto* heap_start = static_cast<std::byte*>(allocator.heap_start);
    auto* heap_end = heap_start + allocator.heap_size;
    
    const auto ptr_addr = reinterpret_cast<std::uintptr_t>(ptr);
    const auto start_addr = reinterpret_cast<std::uintptr_t>(heap_start);
    const auto end_addr = reinterpret_cast<std::uintptr_t>(heap_end);
    
    // Basic range and alignment checks before reading the header
    if  (ptr_addr < start_addr + sizeof(BlockHeader) ||
            ptr_addr >= end_addr || 
            ptr_addr % alignof(std::max_align_t) != 0
        )
        return false;

    auto* block = reinterpret_cast<BlockHeader*>(
        static_cast<std::byte*>(ptr) - sizeof(BlockHeader)
    );

    // Reject double free.
    if (block->is_free)
        return false;

    auto* block_address = reinterpret_cast<std::byte*>(block);

    // Check that this block's payload fits inside the heap.
    auto* payload_address = block_address + sizeof(BlockHeader);

    if (block->size > static_cast<std::size_t>(heap_end - payload_address))
        return false;

    block->is_free = true;

    BlockHeader* merged = block;
    
    // Merging with previous physical block
    if (block->prev_size != 0)
    {
        if (block->prev_size >
            static_cast<std::size_t>(block_address - heap_start)
                - sizeof(BlockHeader))
            return false;

        auto* prev_address = 
            block_address -  sizeof(BlockHeader) - block->prev_size;

        auto* prev_block =
            reinterpret_cast<BlockHeader*>(prev_address);

        if (prev_block->size != block->prev_size)
            return false;

        if (prev_block->is_free)
        {
            remove_free_block(
                prev_block,
                get_size_class(prev_block->size)
            );

            prev_block->size += sizeof(BlockHeader) + block->size;
            merged = prev_block;
        }
    }

    // Merging with next physical block
    auto* next_address = 
        reinterpret_cast<std::byte*>(merged)
        + sizeof(BlockHeader) + merged->size;
    
    if (next_address > heap_end)
        return false;

    // There must be enough room for a complete header.
    if  (static_cast<std::size_t>
        (heap_end - next_address) >= sizeof(BlockHeader)
        )
    {
        auto* next_block =
            reinterpret_cast<BlockHeader*>(next_address);

       if (next_block->is_free)
       {
            remove_free_block(
                next_block,
                get_size_class(next_block->size)
            );

            merged->size += sizeof(BlockHeader) + next_block->size;
       }
    }

    // Updating following physical block's prev_size
    auto* after_address = 
        reinterpret_cast<std::byte*>(merged)
        + sizeof(BlockHeader) + merged->size;

    if (static_cast<std::size_t>(heap_end - after_address)
        >= sizeof(BlockHeader))
    {
        auto* after_block =
            reinterpret_cast<BlockHeader*>(after_address);

        after_block->prev_size = merged->size;
    }

    // Insert the final merged block exactly once
    insert_free_block(merged);

    return true;
};

bool allocator_reset()
{
    if (allocator.heap_start == nullptr)
        return false;

    // Clear all segregated free lists.
    for (auto& list: allocator.free_lists)
        list = nullptr;
    
    constexpr std::size_t alignment = alignof(std::max_align_t);

    // Recalculate the usable payload size.
    std::size_t payload_size =
        allocator.heap_size - sizeof(BlockHeader);

    payload_size -= payload_size % alignment;

    // Recreate one large free block at the beginning of the heap.
    BlockHeader* initial_block = ::new (allocator.heap_start) BlockHeader{
        payload_size,
        0,
        nullptr,
        nullptr,
        true
    };

    // Put it into the appropriate size class.
    insert_free_block(initial_block);

    return true;
};

bool allocator_destroy()
{
    if (allocator.heap_start == nullptr)
        return false;
    
    if (munmap(allocator.heap_start, allocator.heap_size) == -1)
        return false;

    // Clear allocator state after successful unmapping.
    allocator.heap_start = nullptr;
    allocator.heap_size = 0;

    for (auto& list: allocator.free_lists)
        list = nullptr;

    return true;
};