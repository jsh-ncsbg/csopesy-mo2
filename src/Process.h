#pragma once

#include "Instruction.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

enum STATUS { SLEEPING, READY, TERMINATED };

class MemoryManager;

struct Frame {
    std::vector<Instruction> instructions;
    uint64_t pc;
    int64_t loop_count;
};

class Process {
  private:
    std::vector<Frame> call_stack;
    std::unordered_map<std::string, uint16_t> variables; // the symbol table, at most MAX_VARIABLES entries
    std::shared_ptr<MemoryManager> memory;                // null = no memory simulation

    const Instruction *fetch();
    void execute(const Instruction &instruction);

    uint16_t var_value(const std::string &name) const; // 0 if undeclared, never declares
    uint16_t *var_slot(const std::string &name);       // declares (as 0) if new, nullptr if the table is full
    bool can_declare(const std::vector<const std::string *> &names) const;
    std::vector<uint64_t> pages_needed(const Instruction &instruction) const;
    void violate(uint64_t address);

  public:
    static constexpr size_t MAX_VARIABLES = 32; // 64-byte symbol table / 2 bytes per uint16

    const int pid;
    const std::string name;
    const uint64_t memory_size; // bytes
    std::vector<std::string> print_logs; // need mutex
    STATUS status = READY;               // need mutex
    uint8_t sleeps = 0;                  // need mutex
    int core_id = -1;                    // take inspo from linux rahh // need mutex

    const uint64_t loc;
    uint64_t executes = 0; // need mutex

    uint64_t busywait_left = 0;

    uint64_t page_fault_ticks = 0; // need mutex; ticks spent waiting on a page instead of executing
    bool violated = false;         // need mutex; shut down by a memory access violation
    uint64_t violation_address = 0;
    std::chrono::system_clock::time_point violation_time;

    const std::chrono::system_clock::time_point created_at = std::chrono::system_clock::now();

    Process(int pid, std::string name, const std::vector<Instruction> &instructions, uint64_t memory_size = 0,
            std::shared_ptr<MemoryManager> memory = nullptr);
    STATUS tick();

    // the scheduler calls this when the process leaves its core (preempted, sleeping, terminated)
    void release_pins();

    mutable std::mutex mtx;
};