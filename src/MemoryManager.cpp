#include "MemoryManager.h"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <stdexcept>

MemoryManager::MemoryManager(const Config &config, std::string backing_store_path)
    : frame_size(config.mem_per_frame), physical(config.max_overall_mem, 0), frames(config.num_frames()),
      backing_path(std::move(backing_store_path)) {
    std::lock_guard<std::mutex> lock(mtx);
    write_backing_store_locked(); // so the file exists from the start
}

MemoryManager::~MemoryManager() { flush_backing_store(); }

void MemoryManager::register_process(const int pid, const uint64_t size_bytes) {
    std::lock_guard<std::mutex> lock(mtx);
    if (size_bytes == 0) throw std::invalid_argument("process memory size must be positive");
    if (tables.count(pid)) throw std::invalid_argument("pid already registered");

    PageTable table;
    table.size = size_bytes;
    const uint64_t pages = std::max<uint64_t>(1, (size_bytes + frame_size - 1) / frame_size);
    table.frame_of_page.assign(pages, -1);
    tables.emplace(pid, std::move(table));
}

void MemoryManager::release_process(const int pid) {
    std::lock_guard<std::mutex> lock(mtx);
    const auto it = tables.find(pid);
    if (it == tables.end()) return;

    for (auto &frame : frames) {
        if (frame.used && frame.pid == pid) frame = Frame{};
    }
    const auto first = backing.lower_bound({pid, 0});
    auto last = first;
    while (last != backing.end() && last->first.first == pid) ++last;
    if (first != last) {
        backing.erase(first, last);
        store_dirty = true;
    }
    tables.erase(it);
}

bool MemoryManager::valid_address(const int pid, const uint64_t address) const {
    std::lock_guard<std::mutex> lock(mtx);
    const auto it = tables.find(pid);
    return it != tables.end() && address < it->second.size;
}

uint64_t MemoryManager::page_of(const uint64_t address) const { return (address & ~uint64_t{1}) / frame_size; }

bool MemoryManager::ensure_resident(const int pid, const std::vector<uint64_t> &requested) {
    std::lock_guard<std::mutex> lock(mtx);
    auto &table = tables.at(pid);

    std::vector<uint64_t> pages = requested;
    std::sort(pages.begin(), pages.end());
    pages.erase(std::unique(pages.begin(), pages.end()), pages.end());
    for (const auto page : pages)
        if (page >= table.frame_of_page.size()) throw std::out_of_range("page outside the process's address space");

    const bool all_resident =
        std::all_of(pages.begin(), pages.end(), [&](const uint64_t p) { return table.frame_of_page[p] >= 0; });

    // pin what is already here first, so loading the missing pages can never evict it
    for (const auto page : pages) {
        const int64_t frame = table.frame_of_page[page];
        if (frame < 0) continue;
        frames[frame].pinned = true;
        frames[frame].last_used = ++clock;
    }
    if (all_resident) return true;

    for (const auto page : pages) {
        if (table.frame_of_page[page] >= 0) continue;
        const int64_t frame = acquire_frame();
        if (frame < 0) { // every frame is pinned by someone else: give up this tick, keep nothing pinned
            unpin_all_locked(pid);
            return false;
        }
        load_page(pid, page, frame);
        frames[frame].pinned = true;
    }
    return false; // the fault itself costs this tick; the instruction restarts next tick
}

void MemoryManager::unpin_all(const int pid) {
    std::lock_guard<std::mutex> lock(mtx);
    unpin_all_locked(pid);
}

void MemoryManager::unpin_all_locked(const int pid) {
    for (auto &frame : frames)
        if (frame.used && frame.pid == pid) frame.pinned = false;
}

uint8_t *MemoryManager::frame_data(const int64_t frame) { return physical.data() + static_cast<size_t>(frame) * frame_size; }

int64_t MemoryManager::acquire_frame() {
    for (size_t i = 0; i < frames.size(); ++i)
        if (!frames[i].used) return static_cast<int64_t>(i);

    int64_t victim = -1;
    for (size_t i = 0; i < frames.size(); ++i) {
        if (frames[i].pinned) continue;
        if (victim < 0 || frames[i].last_used < frames[static_cast<size_t>(victim)].last_used)
            victim = static_cast<int64_t>(i);
    }
    if (victim < 0) return -1;

    auto &frame = frames[static_cast<size_t>(victim)];
    const uint8_t *data = frame_data(victim);
    backing[{frame.pid, frame.page}] = std::vector<uint8_t>(data, data + frame_size);
    tables.at(frame.pid).frame_of_page[frame.page] = -1;
    ++paged_out;
    store_dirty = true;
    frame = Frame{};
    return victim;
}

void MemoryManager::load_page(const int pid, const uint64_t page, const int64_t frame) {
    uint8_t *data = frame_data(frame);
    const auto stored = backing.find({pid, page});
    if (stored != backing.end()) {
        std::copy(stored->second.begin(), stored->second.end(), data);
        backing.erase(stored);
        store_dirty = true;
    } else {
        std::fill(data, data + frame_size, uint8_t{0}); // never touched before: uninitialized reads as 0
    }

    auto &f = frames[static_cast<size_t>(frame)];
    f.used = true;
    f.pinned = false;
    f.pid = pid;
    f.page = page;
    f.last_used = ++clock;
    tables.at(pid).frame_of_page[page] = frame;
    ++paged_in;
}

uint16_t MemoryManager::read16(const int pid, const uint64_t address) {
    std::lock_guard<std::mutex> lock(mtx);
    auto &table = tables.at(pid);
    const uint64_t aligned = address & ~uint64_t{1};
    if (aligned >= table.size) throw std::out_of_range("address outside the process's address space");
    const int64_t frame = table.frame_of_page[aligned / frame_size];
    if (frame < 0) throw std::logic_error("read16 on a page that is not resident");

    frames[static_cast<size_t>(frame)].last_used = ++clock;
    const uint8_t *p = frame_data(frame) + aligned % frame_size;
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

void MemoryManager::write16(const int pid, const uint64_t address, const uint16_t value) {
    std::lock_guard<std::mutex> lock(mtx);
    auto &table = tables.at(pid);
    const uint64_t aligned = address & ~uint64_t{1};
    if (aligned >= table.size) throw std::out_of_range("address outside the process's address space");
    const int64_t frame = table.frame_of_page[aligned / frame_size];
    if (frame < 0) throw std::logic_error("write16 on a page that is not resident");

    frames[static_cast<size_t>(frame)].last_used = ++clock;
    uint8_t *p = frame_data(frame) + aligned % frame_size;
    p[0] = static_cast<uint8_t>(value & 0xFF);
    p[1] = static_cast<uint8_t>(value >> 8);
}

MemoryStats MemoryManager::stats() const {
    std::lock_guard<std::mutex> lock(mtx);
    MemoryStats s;
    s.total_frames = frames.size();
    s.used_frames = static_cast<uint64_t>(
        std::count_if(frames.begin(), frames.end(), [](const Frame &f) { return f.used; }));
    s.total_bytes = physical.size();
    s.used_bytes = s.used_frames * frame_size;
    s.free_bytes = s.total_bytes - s.used_bytes;
    s.pages_paged_in = paged_in;
    s.pages_paged_out = paged_out;
    return s;
}

uint64_t MemoryManager::resident_bytes(const int pid) const {
    std::lock_guard<std::mutex> lock(mtx);
    uint64_t pages = 0;
    for (const auto &frame : frames)
        if (frame.used && frame.pid == pid) ++pages;
    return pages * frame_size;
}

void MemoryManager::flush_backing_store() {
    std::lock_guard<std::mutex> lock(mtx);
    if (store_dirty) write_backing_store_locked();
}

// opened and closed on every flush so the file can be opened in an editor while the emulator runs
void MemoryManager::write_backing_store_locked() {
    std::ofstream out(backing_path, std::ios::trunc);
    store_dirty = false;
    if (!out) return;

    out << "# CSOPESY backing store (pages currently swapped out)\n";
    out << "# frame size: " << frame_size << " bytes | pages stored: " << backing.size() << "\n";
    for (const auto &[key, bytes] : backing) {
        out << "pid " << key.first << " page " << key.second << ":";
        bool any = false;
        for (size_t off = 0; off + 1 < bytes.size(); off += 2) {
            const uint16_t v = static_cast<uint16_t>(bytes[off] | (bytes[off + 1] << 8));
            if (v == 0) continue;
            any = true;
            out << " 0x" << std::hex << std::uppercase << (key.second * frame_size + off) << std::dec << "=" << v;
        }
        if (!any) out << " (all zero)";
        out << "\n";
    }
}
