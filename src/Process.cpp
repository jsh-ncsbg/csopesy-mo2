#include "Process.h"
#include "MemoryManager.h"
#include "Utils.h"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <stdexcept>
#include <utility>

Process::Process(const int pid, std::string name, const std::vector<Instruction> &instructions,
                 const uint64_t memory_size, std::shared_ptr<MemoryManager> memory)
    : call_stack({Frame{instructions, 0, 0}}), memory(std::move(memory)), pid(pid), name(std::move(name)),
      memory_size(memory_size), loc(count_loc(instructions)) {}

void Process::release_pins() {
    if (memory) memory->unpin_all(pid);
}

uint16_t Process::var_value(const std::string &name) const {
    const auto it = variables.find(name);
    return it == variables.end() ? 0 : it->second;
}

uint16_t *Process::var_slot(const std::string &name) {
    const auto it = variables.find(name);
    if (it != variables.end()) return &it->second;
    if (variables.size() >= MAX_VARIABLES) return nullptr;
    return &variables.emplace(name, 0).first->second;
}

// would declaring every name in `names` (the new ones) still fit in the symbol table?
bool Process::can_declare(const std::vector<const std::string *> &names) const {
    std::vector<const std::string *> fresh;
    for (const auto *name : names) {
        if (variables.count(*name)) continue;
        const bool seen = std::any_of(fresh.begin(), fresh.end(), [&](const std::string *f) { return *f == *name; });
        if (!seen) fresh.push_back(name);
    }
    return variables.size() + fresh.size() <= MAX_VARIABLES;
}

// pages that must be resident before the instruction may run
std::vector<uint64_t> Process::pages_needed(const Instruction &instruction) const {
    const auto &arg = instruction.argument;
    const uint64_t symbol = MemoryManager::SYMBOL_TABLE_PAGE;
    switch (instruction.opcode) {
        case PRINT:
            if (arg.msg_vars.empty()) return {};
            return {symbol};
        case DECLARE:
        case ADD:
        case SUBTRACT:
            return {symbol};
        case READ:
            // with a single frame two pages can never be resident together, so only the data page is required
            if (memory->frame_count() < 2) return {memory->page_of(arg.address)};
            return {symbol, memory->page_of(arg.address)};
        case WRITE:
            if (arg.write_value_is_var && memory->frame_count() >= 2) return {symbol, memory->page_of(arg.address)};
            return {memory->page_of(arg.address)};
        default:
            return {};
    }
}

void Process::violate(const uint64_t address) {
    violated = true;
    violation_address = address;
    violation_time = std::chrono::system_clock::now();
    status = TERMINATED;
    memory->release_process(pid); // also drops any pins
}

const Instruction *Process::fetch() {
    while (!call_stack.empty()) {
        auto &current_frame = call_stack.back();

        if (current_frame.pc >= current_frame.instructions.size()) {
            if (--current_frame.loop_count > 0)
                current_frame.pc = 0;
            else {
                call_stack.pop_back();
                if (!call_stack.empty()) call_stack.back().pc++;
            }
            continue;
        }

        const auto &instruction = current_frame.instructions[current_frame.pc];
        if (instruction.opcode == FOR) {
            const auto &arg = instruction.argument;
            if (arg.loop_count > 0 && !arg.body.empty())
                call_stack.push_back(Frame{arg.body, 0, arg.loop_count});
            else
                current_frame.pc++;
            continue;
        }

        return &instruction;
    }

    return nullptr;
}

void Process::execute(const Instruction &instruction) {
    // guaranteed we have the mutex
    const auto &op = instruction.opcode;
    const auto &arg = instruction.argument;
    switch (op) {
        case PRINT: {
            std::vector<uint16_t> values;
            values.reserve(arg.msg_vars.size());
            for (const auto &var : arg.msg_vars) values.push_back(var_value(var));

            print_logs.push_back(format_time(std::chrono::system_clock::now()) + " Core:" + std::to_string(core_id) +
                                 " \"" + format_c(arg.msg, values) + "\"");
            break;
        }
        case DECLARE:
            if (uint16_t *const slot = var_slot(arg.var_name)) *slot = arg.value; // ignored when the table is full
            break;
        case SUBTRACT:
        case ADD: {
            std::vector<const std::string *> names{&arg.var1_name};
            if (arg.arg_config & 0b10) names.push_back(&arg.var2_name);
            if (arg.arg_config & 0b01) names.push_back(&arg.var3_name);
            if (!can_declare(names)) break; // symbol table full: the instruction is ignored

            // operands that are variables are auto-declared as 0
            const int32_t var2_value = (arg.arg_config & 0b10) ? *var_slot(arg.var2_name) : arg.var2_value;
            int32_t var3_value = (arg.arg_config & 0b01) ? *var_slot(arg.var3_name) : arg.var3_value;

            if (op == SUBTRACT) var3_value = -var3_value;

            *var_slot(arg.var1_name) = static_cast<uint16_t>(std::clamp(var2_value + var3_value, 0, (1 << 16) - 1));
            break;
        }
        case READ: {
            if (!can_declare({&arg.var_name})) break; // destination can't be declared: ignored
            *var_slot(arg.var_name) = memory->read16(pid, arg.address);
            break;
        }
        case WRITE:
            memory->write16(pid, arg.address, arg.write_value_is_var ? var_value(arg.write_var_name) : arg.write_value);
            break;
        case SLEEP:
            if (arg.sleep_arg > 0) {
                sleeps = arg.sleep_arg;
                status = SLEEPING;
            }
            break;
        case FOR:
            // should never reach
            break;
        default:
            // Handle unknown opcode
            throw std::runtime_error("Unknown opcode encountered");
    }
}

STATUS Process::tick() {
    std::lock_guard<std::mutex> lock(mtx);
    assert(status == READY);
    if (const Instruction *const instruction = fetch()) {
        if (memory) {
            // 1. an address outside the process's memory kills it
            if ((instruction->opcode == READ || instruction->opcode == WRITE) &&
                !memory->valid_address(pid, instruction->argument.address)) {
                violate(instruction->argument.address);
                return status;
            }
            // 2. page fault: this tick is spent bringing pages in, the instruction restarts next tick
            const auto pages = pages_needed(*instruction);
            if (!pages.empty() && !memory->ensure_resident(pid, pages)) {
                ++page_fault_ticks;
                return status;
            }
        }

        // 3. every page it needs is resident (and pinned)
        execute(*instruction);
        ++executes;
        if (memory) memory->unpin_all(pid);

        if (!call_stack.empty()) call_stack.back().pc++;
    }

    if (status != SLEEPING && !fetch()) {
        status = TERMINATED;
        if (memory) memory->release_process(pid);
    }

    return status;
}