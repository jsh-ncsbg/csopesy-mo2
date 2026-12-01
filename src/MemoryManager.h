#pragma once

#include "Config.h"

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

struct MemoryStats {
    uint64_t total_bytes = 0;
    uint64_t used_bytes = 0; // frames currently holding a page * frame size
    uint64_t free_bytes = 0;
    uint64_t total_frames = 0;
    uint64_t used_frames = 0;
    uint64_t pages_paged_in = 0;  // accumulated
    uint64_t pages_paged_out = 0; // accumulated
};

// Demand-paging memory manager.
//
// Layout of a process's virtual address space [0, size):
//   page 0 holds the 64-byte symbol table (frame size >= 64 guarantees it fits in one page); variables themselves
//   live in Process, but any instruction that touches a variable needs page 0 resident.
//   uint16 cells are 2-byte aligned (address is rounded down to even) so a value never straddles two pages.
//   => an instruction needs at most 2 pages: the symbol-table page and one data page.
//
// Typical use by Process::tick (while it holds a core):
//   1. if (!valid_address(pid, addr))  -> access violation, terminate the process
//   2. if (!ensure_resident(pid, pages)) return;   // page fault: this tick is spent loading, retry next tick
//   3. execute the instruction (read16 / write16)
//   4. unpin_all(pid)
// The scheduler must also call unpin_all(pid) when a process leaves its core (preempted, sleeping, terminated).
class MemoryManager {
  public:
    static constexpr uint64_t SYMBOL_TABLE_BYTES = 64;
    static constexpr uint64_t SYMBOL_TABLE_PAGE = 0;

    explicit MemoryManager(const Config &config, std::string backing_store_path = "csopesy-backing-store.txt");
    ~MemoryManager();

    // no frames are allocated here, pages are brought in on demand
    void register_process(int pid, uint64_t size_bytes);
    // frees the process's frames and drops its pages from the backing store
    void release_process(int pid);

    bool valid_address(int pid, uint64_t address) const; // address < process size
    uint64_t page_of(uint64_t address) const;            // page that holds the (aligned) uint16 at address

    // true  -> every page was already resident (and is now pinned): execute the instruction this tick
    // false -> page fault: missing pages were loaded (or no frame could be freed right now); do NOT execute,
    //          retry next tick. All-or-nothing: on false with no free victim, nothing stays pinned.
    bool ensure_resident(int pid, const std::vector<uint64_t> &pages);
    void unpin_all(int pid);

    // the page must be resident (ensure_resident returned true), otherwise std::logic_error
    uint16_t read16(int pid, uint64_t address);
    void write16(int pid, uint64_t address, uint16_t value);

    MemoryStats stats() const;
    uint64_t resident_bytes(int pid) const; // for process-smi
    uint64_t frame_count() const { return frames.size(); } // fixed after construction

    // rewrites csopesy-backing-store.txt if anything changed since the last flush
    void flush_backing_store();

  private:
    struct Frame {
        bool used = false;
        bool pinned = false;
        int pid = -1;
        uint64_t page = 0;
        uint64_t last_used = 0; // for LRU
    };
    struct PageTable {
        uint64_t size = 0;
        std::vector<int64_t> frame_of_page; // -1 when not resident
    };

    const uint64_t frame_size;
    std::vector<uint8_t> physical;
    std::vector<Frame> frames;
    std::unordered_map<int, PageTable> tables;
    std::map<std::pair<int, uint64_t>, std::vector<uint8_t>> backing; // pages currently swapped out

    uint64_t clock = 0;
    uint64_t paged_in = 0, paged_out = 0;
    bool store_dirty = true;
    const std::string backing_path;
    mutable std::mutex mtx;

    int64_t acquire_frame();             // free frame, else LRU unpinned victim (written out); -1 if none
    void load_page(int pid, uint64_t page, int64_t frame);
    void unpin_all_locked(int pid);
    uint8_t *frame_data(int64_t frame);
    void write_backing_store_locked();
};
