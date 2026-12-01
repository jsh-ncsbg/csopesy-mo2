#pragma once

#include "Config.h"
#include "ProcessManager.h"
#include "Scheduler.h"
#include "MemoryManager.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>

class Console {
  public:
    ~Console();

    void run();

  private:
    std::shared_ptr<MemoryManager> memory;
    std::unique_ptr<ProcessManager> process_manager; // null until "initialize" succeeds
    std::unique_ptr<Scheduler> scheduler;            // null until "initialize" succeeds
    Config config;

    std::thread tick_thread; // runs from "initialize" until exit
    std::atomic<bool> running{false};
    std::atomic<bool> batch_enabled{false};
    uint64_t batch_count = 0; // only touched by tick_thread
    std::mt19937_64 size_rng{std::random_device{}()}; // only touched by tick_thread

    std::shared_ptr<Process> spawn(const std::string &name, uint64_t memory_size,
                                   const std::optional<std::vector<Instruction>> &program = std::nullopt);
    std::string next_batch_name();
    uint64_t random_process_memory(); // random power of 2 in [min-mem-per-proc, max-mem-per-proc]
    void tick_loop();

    static void print_header();
    void initialize();
    void screen(const std::string &line); // takes the raw line: screen -c has a quoted argument
    void process_smi() const;             // main-menu version (memory overview)
    void vmstat() const;
    void report_util() const;
    std::string status_report() const; // shared by screen -ls and report-util
    std::string format_status_report(const std::vector<ProcessSnapshot> &snapshot) const;

    static void attach(const Process &process);
    static void print_process_smi(const Process &process);
    static void print_violation(const Process &process);
};