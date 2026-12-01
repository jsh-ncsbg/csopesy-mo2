#pragma once

#include "Config.h"
#include "MemoryManager.h"
#include "Process.h"
#include "ProgramGenerator.h"

#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

struct ProcessSnapshot {
    std::shared_ptr<const Process> process; // for the fields that never change
    STATUS status;
    int core_id;
    uint64_t executes;
};

class ProcessManager {
  public:
    ProcessManager(const Config &config, std::shared_ptr<MemoryManager> memory);
    
    // nullptr if the name is taken; memory_size is in bytes
    std::shared_ptr<Process> create_process(const std::string &name, uint64_t memory_size);
    // same, but with user-supplied instructions (screen -c) instead of generated ones
    std::shared_ptr<Process> create_process(const std::string &name, uint64_t memory_size,
                                            const std::vector<Instruction> &program);
    std::shared_ptr<Process> find_process(const std::string &name) const; // nullptr if missing or finished
    std::shared_ptr<Process> find_any_process(const std::string &name) const; // nullptr only if missing

    std::vector<ProcessSnapshot> snapshot() const;

  private:
    std::shared_ptr<MemoryManager> memory;
    ProgramGenerator generator;
    std::vector<std::shared_ptr<Process>> processes;
    std::unordered_map<std::string, std::shared_ptr<Process>> name_to_process;
    int next_pid = 1;

    mutable std::mutex mtx; // for processes and name_to_process

    std::shared_ptr<Process> _find_process(const std::string &name) const;
    std::shared_ptr<Process> _create(const std::string &name, uint64_t memory_size, const std::vector<Instruction> &program);
};