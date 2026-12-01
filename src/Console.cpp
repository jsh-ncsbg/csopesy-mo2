#include "Console.h"

#include "Utils.h"

#include <charconv>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>

namespace {
constexpr const char *PROMPT = "root:\\> ";
constexpr const char *CONFIG_PATH = "config.txt";
constexpr const char *LOG_PATH = "csopesy-log.txt";

// nothing abt this in the spec...
constexpr auto TICK_INTERVAL = std::chrono::microseconds(100);

constexpr const char *DEVELOPERS[] = {"Billones, Francis", "Nacasabog, Joshua", "Santiago, Juan Ramon", "Tan, Roberta"};
constexpr const char *LAST_UPDATED = "12-02-2026";

std::vector<std::string> split(const std::string &line) {
    std::istringstream in(line);
    std::vector<std::string> words;
    for (std::string word; in >> word;) words.push_back(word);
    return words;
}

// power of 2 in [64, 65536]; rejects "abc", "-64", "64x", "100"
bool parse_process_memory(const std::string &text, uint64_t &out) {
    uint64_t v = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), v);
    if (ec != std::errc() || end != text.data() + text.size()) return false;
    if (v < 64 || v > 65536 || (v & (v - 1)) != 0) return false;
    out = v;
    return true;
}

void clear_screen() {
#ifdef _WIN32
    std::system("cls");
#else
    std::system("clear");
#endif
}
} // namespace

Console::~Console() {
    running = false;
    if (tick_thread.joinable()) tick_thread.join();
}

void Console::run() {
    print_header();

    std::string line;
    while (std::cout << PROMPT && std::getline(std::cin, line)) {
        const auto args = split(line);
        if (args.empty()) continue;
        const auto &command = args[0];

        if (command == "exit") break;

        if (command == "initialize") {
            initialize();
            continue;
        }

        if (!process_manager) {
            std::cout << "Please run \"initialize\" first.\n";
            continue;
        }

        if (command == "screen")
            screen(line);
        else if (command == "process-smi")
            process_smi();
        else if (command == "vmstat")
            vmstat();
        else if (command == "scheduler-start") {
            batch_enabled = true;
            std::cout << "Scheduler started generating processes.\n";
        } else if (command == "scheduler-stop") {
            batch_enabled = false;
            std::cout << "Scheduler stopped generating processes.\n";
        } else if (command == "report-util")
            report_util();
        else
            std::cout << "Unknown command: " << command << "\n";
    }
}

void Console::print_header() {
    std::cout << R"ART(  ____ ____   ___  ____  _____ ______   __
 / ___/ ___| / _ \|  _ \| ____/ ___\ \ / /
| |   \___ \| | | | |_) |  _| \___ \\ V /
| |___ ___) | |_| |  __/| |___ ___) || |
 \____|____/ \___/|_|   |_____|____/ |_|
)ART";
    std::cout << "----------------------------------------\n";
    std::cout << "Welcome to CSOPESY Emulator!\n\n";
    std::cout << "Developers:\n";
    for (const char *const developer : DEVELOPERS) std::cout << developer << "\n";
    std::cout << "\nLast updated: " << LAST_UPDATED << "\n";
    std::cout << "----------------------------------------\n\n";
}

void Console::initialize() {
    if (process_manager) {
        std::cout << "Already initialized.\n";
        return;
    }

    try {
        config = Config::load(CONFIG_PATH);
        memory = std::make_shared<MemoryManager>(config);
        process_manager = std::make_unique<ProcessManager>(config, memory);
        scheduler = make_scheduler(config);

        running = true;
        tick_thread = std::thread(&Console::tick_loop, this);
        std::cout << "Initialized using " << CONFIG_PATH << ".\n";
    } catch (const std::exception &e) { std::cout << "Failed to initialize: " << e.what() << "\n"; }
}

void Console::screen(const std::string &line) {
    const auto args = split(line);
    const std::string usage = "Usage: screen -s <name> <size> | screen -c <name> <size> \"<instructions>\" | "
                              "screen -r <name> | screen -ls\n";

    if (args.size() == 2 && args[1] == "-ls") {
        std::cout << status_report();
        return;
    }

    if (args.size() == 3 && args[1] == "-r") {
        const auto process = process_manager->find_any_process(args[2]);
        if (!process) {
            std::cout << "Process " << args[2] << " not found.\n";
            return;
        }
        bool violated, terminated;
        {
            std::lock_guard<std::mutex> lock(process->mtx);
            violated = process->violated;
            terminated = process->status == TERMINATED;
        }
        if (violated)
            print_violation(*process);
        else if (terminated)
            std::cout << "Process " << args[2] << " not found.\n"; // finished normally
        else
            attach(*process);
        return;
    }

    if (args.size() == 4 && args[1] == "-s") {
        uint64_t size;
        if (!parse_process_memory(args[3], size)) {
            std::cout << "invalid memory allocation\n";
            return;
        }
        const auto process = spawn(args[2], size);
        if (!process)
            std::cout << "Process " << args[2] << " already exists.\n";
        else
            attach(*process);
        return;
    }

    if (args.size() >= 5 && args[1] == "-c") {
        // split() would shred the quoted part, so find it on the raw line: first quote .. last quote
        const auto open = line.find('"');
        const auto close = line.rfind('"');
        if (open == std::string::npos || close == open) {
            std::cout << "invalid command\n";
            return;
        }
        const auto head = split(line.substr(0, open)); // screen -c <name> <size>
        if (head.size() != 4) {
            std::cout << usage;
            return;
        }
        uint64_t size;
        if (!parse_process_memory(head[3], size)) {
            std::cout << "invalid memory allocation\n";
            return;
        }

        std::string body = line.substr(open + 1, close - open - 1);
        for (size_t pos; (pos = body.find("\\\"")) != std::string::npos;) body.replace(pos, 2, "\""); // \" -> "

        const auto program = parse_instructions(body); // 1..50 instructions, nullopt if malformed
        if (!program) {
            std::cout << "invalid command\n";
            return;
        }
        const auto process = spawn(head[2], size, program);
        if (!process)
            std::cout << "Process " << head[2] << " already exists.\n";
        else
            attach(*process);
        return;
    }

    std::cout << usage;
}

std::shared_ptr<Process> Console::spawn(const std::string &name, const uint64_t memory_size,
                                        const std::optional<std::vector<Instruction>> &program) {
    auto process = program ? process_manager->create_process(name, memory_size, *program)
                           : process_manager->create_process(name, memory_size);
    if (process) scheduler->add(process);
    return process;
}

uint64_t Console::random_process_memory() {
    // config guarantees both bounds are powers of 2 and min <= max, so pick an exponent uniformly
    auto exponent = [](uint64_t v) {
        int e = 0;
        while (v > 1) v >>= 1, ++e;
        return e;
    };
    const int e = std::uniform_int_distribution<int>(exponent(config.min_mem_per_proc),
                                                     exponent(config.max_mem_per_proc))(size_rng);
    return uint64_t{1} << e;
}

std::string Console::next_batch_name() {
    std::ostringstream name;
    name << "p" << std::setw(2) << std::setfill('0') << ++batch_count;
    return name.str();
}

void Console::tick_loop() {
    while (running) {
        scheduler->tick();
        if (batch_enabled && scheduler->ticks % config.batch_process_freq == 0) {
            const uint64_t size = random_process_memory();
            while (!spawn(next_batch_name(), size)) {} // skip names already taken by "screen -s"
        }
        if (scheduler->ticks % 1024 == 0) memory->flush_backing_store();
        std::this_thread::sleep_for(TICK_INTERVAL);
    }
}

std::string Console::status_report() const {
    std::vector<ProcessSnapshot> snapshot;
    {
        auto paused = scheduler->pause();
        snapshot = process_manager->snapshot();
    }
    return format_status_report(snapshot); // formatting doesn't hold up the ticks
}

std::string Console::format_status_report(const std::vector<ProcessSnapshot> &snapshot) const {
    uint32_t cores_used = 0;
    std::ostringstream running, finished;
    for (const auto &row : snapshot) {
        const auto &process = row.process;
        if (row.status == TERMINATED) {
            finished << std::left << std::setw(12) << process->name << format_time(process->created_at)
                     << "    Finished    " << row.executes << " / " << process->loc << "\n";
        } else if (row.core_id != -1) {
            ++cores_used;
            running << std::left << std::setw(12) << process->name << format_time(process->created_at)
                    << "    Core: " << std::setw(6) << row.core_id << row.executes << " / " << process->loc << "\n";
        }
    }

    std::ostringstream out;
    out << "CPU utilization: " << (cores_used * 100 / config.num_cpu) << "%\n";
    out << "Cores used: " << cores_used << "\n";
    out << "Cores available: " << (config.num_cpu - cores_used) << "\n\n";
    out << "----------------------------------------\n";
    out << "Running processes:\n" << running.str();
    out << "\nFinished processes:\n" << finished.str();
    out << "----------------------------------------\n";
    return out.str();
}

void Console::report_util() const {
    std::ofstream log(LOG_PATH);
    if (!log) {
        std::cout << "Could not write " << LOG_PATH << "\n";
        return;
    }
    log << status_report();
    std::cout << "Report generated at " << std::filesystem::absolute(LOG_PATH).string() << "!\n";
}

void Console::attach(const Process &process) {
    clear_screen();
    print_process_smi(process);

    std::string line;
    while (std::cout << PROMPT && std::getline(std::cin, line)) {
        const auto args = split(line);
        if (args.empty()) continue;

        if (args[0] == "exit") break;

        if (args[0] == "process-smi")
            print_process_smi(process);
        else
            std::cout << "Unknown command: " << args[0] << "\n";
    }

    clear_screen();
    print_header();
}

void Console::print_process_smi(const Process &process) {
    std::vector<std::string> print_logs;
    STATUS status;
    uint64_t executes;
    bool violated;
    {
        std::lock_guard<std::mutex> lock(process.mtx);
        print_logs = process.print_logs;
        status = process.status;
        executes = process.executes;
        violated = process.violated;
    }
    std::cout << "\nProcess name: " << process.name << "\n";
    std::cout << "ID: " << process.pid << "\n";
    std::cout << "Logs:\n";
    for (const auto &log : print_logs) std::cout << log << "\n";
    std::cout << "\n";

    if (violated)
        print_violation(process);
    else if (status == TERMINATED)
        std::cout << "Finished!\n\n";
    else {
        std::cout << "Current instruction line: " << executes << "\n";
        std::cout << "Lines of code: " << process.loc << "\n\n";
    }
}

void Console::print_violation(const Process &process) {
    std::chrono::system_clock::time_point when;
    uint64_t address;
    {
        std::lock_guard<std::mutex> lock(process.mtx);
        when = process.violation_time;
        address = process.violation_address;
    }
    std::cout << "Process " << process.name << " shut down due to memory access violation error that occurred at "
              << format_hms(when) << ". 0x" << std::hex << address << std::dec << " invalid.\n";
}

// main-menu "process-smi": memory overview, not to be confused with the per-process one inside an attached screen
void Console::process_smi() const {
    std::vector<ProcessSnapshot> snapshot;
    std::vector<std::pair<std::string, uint64_t>> usage; // name, resident bytes
    MemoryStats mem;
    {
        auto paused = scheduler->pause(); // consistent view across processes and memory
        snapshot = process_manager->snapshot();
        mem = memory->stats();
        for (const auto &row : snapshot) {
            if (row.status == TERMINATED) continue;
            const uint64_t bytes = memory->resident_bytes(row.process->pid);
            if (bytes > 0) usage.emplace_back(row.process->name, bytes);
        }
    }

    uint32_t cores_used = 0;
    for (const auto &row : snapshot)
        if (row.status != TERMINATED && row.core_id != -1) ++cores_used;

    const std::string bar = "----------------------------------------------\n";
    std::cout << "\n" << bar << "| PROCESS-SMI V01.00 Driver Version: 01.00 |\n" << bar;
    std::cout << "CPU-Util: " << (cores_used * 100 / config.num_cpu) << "%\n";
    std::cout << "Memory Usage: " << mem.used_bytes << "B / " << mem.total_bytes << "B\n";
    std::cout << "Memory Util: " << (mem.total_bytes ? mem.used_bytes * 100 / mem.total_bytes : 0) << "%\n\n";
    std::cout << "==============================================\n";
    std::cout << "Running processes and memory usage:\n" << bar;
    for (const auto &[name, bytes] : usage) std::cout << name << " " << bytes << "B\n";
    std::cout << bar << "\n";
}

void Console::vmstat() const {
    MemoryStats mem;
    uint64_t active, idle;
    {
        auto paused = scheduler->pause();
        mem = memory->stats();
        active = scheduler->active_ticks;
        idle = scheduler->idle_ticks;
    }
    std::cout << std::setw(12) << mem.total_bytes << " bytes total memory\n";
    std::cout << std::setw(12) << mem.used_bytes << " bytes used memory\n";
    std::cout << std::setw(12) << mem.free_bytes << " bytes free memory\n";
    std::cout << std::setw(12) << idle << " idle cpu ticks\n";
    std::cout << std::setw(12) << active << " active cpu ticks\n";
    std::cout << std::setw(12) << (active + idle) << " total cpu ticks\n";
    std::cout << std::setw(12) << mem.pages_paged_in << " pages paged in\n";
    std::cout << std::setw(12) << mem.pages_paged_out << " pages paged out\n";
}