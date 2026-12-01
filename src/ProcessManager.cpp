#include "ProcessManager.h"

ProcessManager::ProcessManager(const Config &config, std::shared_ptr<MemoryManager> memory)
    : memory(std::move(memory)), generator(config.min_ins, config.max_ins) {}

std::shared_ptr<Process> ProcessManager::create_process(const std::string &name, const uint64_t memory_size) {
    std::lock_guard<std::mutex> lock(mtx);
    return _create(name, memory_size, generator.generate(name, memory_size));
}

std::shared_ptr<Process> ProcessManager::create_process(const std::string &name, const uint64_t memory_size,
                                                        const std::vector<Instruction> &program) {
    std::lock_guard<std::mutex> lock(mtx);
    return _create(name, memory_size, program);
}

// caller holds mtx
std::shared_ptr<Process> ProcessManager::_create(const std::string &name, const uint64_t memory_size,
                                                 const std::vector<Instruction> &program) {
    if (_find_process(name)) return nullptr;

    const int pid = next_pid++;
    memory->register_process(pid, memory_size);
    auto process = std::make_shared<Process>(pid, name, program, memory_size, memory);
    processes.push_back(process);
    name_to_process[name] = process;
    return process;
}

std::shared_ptr<Process> ProcessManager::find_process(const std::string &name) const {
    std::lock_guard<std::mutex> lock(mtx);
    return _find_process(name);
}

std::shared_ptr<Process> ProcessManager::find_any_process(const std::string &name) const {
    std::lock_guard<std::mutex> lock(mtx);
    const auto it = name_to_process.find(name);
    return it == name_to_process.end() ? nullptr : it->second;
}

std::shared_ptr<Process> ProcessManager::_find_process(const std::string &name) const {
    const auto it = name_to_process.find(name);

    if (it == name_to_process.end()) { return nullptr; }

    auto p = it->second;
    std::lock_guard<std::mutex> lock(p->mtx);
    if (p->status == TERMINATED) return nullptr;

    return p;
}

std::vector<ProcessSnapshot> ProcessManager::snapshot() const {
    std::lock_guard<std::mutex> lock(mtx);

    std::vector<ProcessSnapshot> result;
    result.reserve(processes.size());
    for (const auto &process : processes) {
        std::lock_guard<std::mutex> process_lock(process->mtx);
        result.push_back({process, process->status, process->core_id, process->executes});
    }
    return result;
}