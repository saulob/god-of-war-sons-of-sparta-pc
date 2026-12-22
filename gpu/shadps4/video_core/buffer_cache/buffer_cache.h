// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "dcp_copy_pool.h"

#include <deque>
#include <span>
#include <tuple>
#include <vector>
#include <boost/container/small_vector.hpp>

#include "common/interval_set.h"
#include "common/types.h"
#include "shader_recompiler/profile.h"
#include "video_core/buffer_cache/arena_layout.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/buffer_cache/fault_manager.h"
#include "video_core/buffer_cache/range_set.h"
#include "video_core/renderer_vulkan/vk_semaphore.h"

namespace AmdGpu {
struct Liverpool;
}

namespace Core {
class MemoryManager;
}

namespace Vulkan {
class GraphicsPipeline;
struct SubmitInfo;
class Runtime;
class StagingBufferPool;
} // namespace Vulkan

namespace VideoCore {

class TextureCache;
class MemoryTracker;
class PageManager;

class BufferCache {
    static constexpr u64 ADDRESS_SPACE_BITS = ArenaLayout::ADDRESS_SPACE_BITS;
    static_assert(ADDRESS_SPACE_BITS == Shader::GuestAddressBits,
                  "get_bda_pointer rejects addresses past the page tables");
    // dcp: sparse arena pages are 4 GiB unless the driver's buffer size limit is lower (AMD's
    // Windows driver: 2 GiB); an arena spans up to two pages, so they shrink to half the limit.
    // Without sparse buffers the arenas are fully resident (arena_layout.h).
    static constexpr u64 MAX_ARENA_PAGE_BITS = ArenaLayout::MAX_SPARSE_PAGE_BITS;
    static constexpr u64 MIN_ARENA_PAGE_BITS = ArenaLayout::MIN_SPARSE_PAGE_BITS;
    static constexpr u64 MAX_ARENA_PAGES = u64{1} << (ADDRESS_SPACE_BITS - MIN_ARENA_PAGE_BITS);

public:
    /// Read-only bindings up to this size are copied into a stream buffer (dcp: public for
    /// the draw pipeline's constant ring).
    static constexpr u64 STREAM_THRESHOLD = 16_KB;

    explicit BufferCache(const Vulkan::Instance& instance, Vulkan::Scheduler& scheduler,
                         Vulkan::Runtime& runtime, AmdGpu::Liverpool* liverpool,
                         TextureCache& texture_cache, PageManager& tracker);
    ~BufferCache();

    /// Bound for indexed draws whose index range is empty or unmapped (reads index 0).
    [[nodiscard]] const Buffer* GetNullIndexBuffer() const noexcept {
        return null_index_buffer.get();
    }

    /// Returns a pointer to GDS device local buffer.
    [[nodiscard]] const Buffer* GetGdsBuffer() const noexcept {
        return &gds_buffer;
    }

    /// Retrieves the device local DBA page table buffer.
    [[nodiscard]] Buffer* GetBdaPageTableBuffer() noexcept {
        return bda_pagetable_buffer.get();
    }

    /// Retrieves the fault buffer.
    [[nodiscard]] Buffer* GetFaultBuffer() noexcept {
        return fault_manager->GetFaultBuffer();
    }

    /// Retrieves the stream buffer.
    StreamBuffer& GetStreamBuffer() noexcept {
        return stream_buffer;
    }

    /// Returns minimum granularity of a sparse memory bind.
    u32 GetSparsePageShift() const noexcept {
        return block_shift;
    }

    /// Invalidates any buffer in the logical page range.
    void InvalidateMemory(VAddr device_addr, u64 size, bool assume_locks = false);

    /// dcp: a guest write fault at `device_addr` was handled; unprotect its neighbourhood.
    void ExtendWriteFault(VAddr device_addr);

    /// Flushes any GPU modified buffer in the logical page range back to CPU memory.
    void ReadMemory(VAddr device_addr, u64 size, bool is_write = false, bool assume_locks = false);

    /// Finds a buffer for the specified region.
    [[nodiscard]] std::pair<const Buffer*, u64> ObtainBuffer(VAddr device_addr, u32 size,
                                                             bool is_written,
                                                             bool is_texel_buffer = false);

    /// Attempts to obtain a buffer without modifying the cache contents.
    [[nodiscard]] std::pair<const Buffer*, u64> ObtainBufferForImage(VAddr device_addr, u32 size);

    /// Return true when a region is modified from the CPU
    [[nodiscard]] bool IsRegionCpuModified(VAddr addr, size_t size);

    /// Return true when a region is modified from the GPU
    [[nodiscard]] bool IsRegionGpuModified(VAddr addr, size_t size);

    /// Processes the fault buffer.
    void ProcessFaultBuffer();

    /// Makes the pages reported by completed fault passes resident.
    void ResolveFaults();

    [[nodiscard]] bool HasDeferredFaults() const noexcept {
        return fault_manager->HasDeferredFaults();
    }

    /// Synchronizes all buffers needed for DMA.
    void SynchronizeDmaBuffers();

    /// Commits pending sparse buffer memory binds. Must be called before every scheduler submit.
    void SubmitPendingArenaBinds(Vulkan::SubmitInfo& info);

    /// dcp: false when the arenas are fully resident (no sparse buffers, or
    /// SOS_FORCE_NON_SPARSE_ARENAS).
    [[nodiscard]] bool SparseArenas() const noexcept {
        return sparse_arenas;
    }

    /// Changes whenever a fully resident arena migration replaces arenas (never with sparse arenas).
    [[nodiscard]] u64 ArenaGeneration() const noexcept {
        return arena_generation;
    }

    /// Redirects a binding resolved before a migration to the arena that now holds its range.
    /// Nothing is ever replaced with sparse arenas.
    void RefreshBinding(const Buffer*& buffer, u64& offset) const {
        if (retired_arenas.empty()) {
            return;
        }
        std::tie(buffer, offset) = ArenaLayout::CurrentBinding<Buffer>(
            resident_owners, retired_arenas, arena_page_bits, buffer, offset);
    }
    void RefreshBinding(vk::Buffer& handle, vk::DeviceSize& offset) const {
        if (!handle) {
            return;
        }
        for (const Buffer* arena : retired_arenas) {
            if (arena->Handle() == handle) {
                const Buffer* current = arena;
                u64 current_offset = offset;
                RefreshBinding(current, current_offset);
                handle = current->Handle();
                offset = current_offset;
                return;
            }
        }
    }

    /// Frees the arenas replaced by migrations once the GPU is done with them. Called between
    /// command lists, where no caller holds an arena.
    void RetireMigratedArenas();

private:
    struct ArenaBinds {
        const Buffer* arena;
        boost::container::small_vector<vk::SparseMemoryBind, 32> binds;
    };

    ArenaBinds* BindsForArena(const Buffer* arena) {
        ASSERT(sparse_arenas);
        auto it = std::ranges::find(pending_binds, arena, &ArenaBinds::arena);
        if (it != pending_binds.end()) {
            return std::addressof(*it);
        }
        return &pending_binds.emplace_back(arena);
    }

    const Buffer* GetArena(u64 first_block, u64 last_block);

    /// dcp: GetArena without sparse buffers: one fully resident arena per range of pages,
    /// migrated into a larger one when a request spans several (arena_layout.h).
    const Buffer* GetResidentArena(u64 first_block, u64 last_block);

    /// A fully resident arena of `size` bytes at `cpu_addr`, in device-local memory when it fits
    /// (the low VRAM fallback of allocation_fallback.h otherwise).
    Buffer* CreateResidentArena(VAddr cpu_addr, u64 size);

    const Buffer* FollowMigration(const Buffer* stale, VAddr device_addr, u32 size,
                                  u64 first_block, u64 last_block);

    void EnsureResident(const Buffer* arena, u64 first_block, u64 last_block);

    void PublishArenaBda(const Buffer* arena, std::span<const Interval> ranges);

    void DownloadOwnedRange(VAddr start, VAddr end);

    void DownloadMemory(const Buffer* arena, VAddr device_addr, u64 size);

    bool SynchronizeMemory(const Buffer* arena, VAddr device_addr, u32 size, bool is_written,
                           bool is_texel_buffer);

    /// dcp: batched small copies on the copy threads (DcpCopyPool::QueueCopy).
    static void RunGuestCopy(const DcpCopyPool::Item& item);
    void SmallGuestCopy(const DcpCopyPool::Item& item);

    const Buffer* UploadCopies(const Buffer* arena, std::span<vk::BufferCopy> copies,
                               size_t total_size_bytes);

    bool SynchronizeMemoryFromImage(const Buffer* arena, VAddr device_addr, u32 size);

    const Vulkan::Instance& instance;
    Vulkan::Scheduler& scheduler;
    // dcp: texel buffer ranges known not to alias an image, per image registry generation.
    struct ImageMiss {
        VAddr address = 0;
        u32 size = 0;
        u64 generation = ~0ULL;
    };
    std::array<ImageMiss, 256> image_miss_cache{};
    Vulkan::Runtime& runtime;
    Vulkan::StagingBufferPool& staging_pool;
    AmdGpu::Liverpool* liverpool;
    Core::MemoryManager* memory;
    TextureCache& texture_cache;
    std::unique_ptr<MemoryTracker> memory_tracker;

    StreamBuffer stream_buffer;
    Buffer gds_buffer;
    std::unique_ptr<Buffer> null_index_buffer;
    RangeSet gpu_modified_ranges;

    std::unique_ptr<FaultManager> fault_manager;
    std::unique_ptr<Buffer> bda_pagetable_buffer;

    std::array<const Buffer*, MAX_ARENA_PAGES> address_space{}; ///< sparse arenas only
    u64 arena_page_bits{MAX_ARENA_PAGE_BITS};
    u64 arena_page_size{u64{1} << MAX_ARENA_PAGE_BITS};
    u64 num_arena_pages{u64{1} << (ADDRESS_SPACE_BITS - MAX_ARENA_PAGE_BITS)};
    std::deque<Buffer> arenas; ///< never erased: retired arenas stay as empty entries
    std::vector<ArenaBinds> pending_binds;
    bool sparse_arenas{true};
    std::vector<Buffer*> resident_owners; ///< fully resident arena per page, without sparse arenas
    std::vector<Buffer*> retired_arenas;
    u64 arena_generation{};
    u64 resident_arena_bytes{};  ///< live fully resident arenas, for the size log
    u64 resident_arena_count{};
    u64 resident_logged_bytes{}; ///< the last total printed
    Vulkan::Semaphore memory_semaphore;

    struct Backing : public Interval {
        vk::DeviceMemory memory; ///< null in fully resident arenas: ranges never merge
        u64 offset; // in blocks, like start and end
        constexpr bool CanMergeWith(const Backing& other) const noexcept {
            return memory == other.memory && offset + (end - start) == other.offset;
        }
        constexpr Backing SubRange(u64 a, u64 b) const noexcept {
            return {{a, b}, memory, offset + (a - start)};
        }
    };
    IntervalList<Backing> resident_ranges;

    u32 arena_memory_type_index{};
    std::vector<u32> backing_memory_types;
    u32 block_size{};
    u32 block_shift{};
    u32 blocks_per_arena_page{};
    u32 blocks_per_arena_page_shift{};
};

} // namespace VideoCore
