#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// FOR must stay the last of the original opcodes: ProgramGenerator rolls opcodes in [PRINT, FOR]
enum OPCODE { PRINT, DECLARE, ADD, SUBTRACT, SLEEP, FOR, READ, WRITE };

struct Instruction;

// one struct to rule them all
// hacky/cheesy/inefficient lol but simple
struct Argument {
    // PRINT
    std::string msg;                   // C-style format string, e.g. "x = %d, y = %04x"
    std::vector<std::string> msg_vars; // variables consumed by msg's conversions, in order

    // DECLARE
    std::string var_name;
    uint16_t value = 0;

    // ADD / SUBTRACT
    int arg_config = 0; // 00 for both immediates, 01 for var1 imm, 10 for var2
                        // imm, 11 for both vars
    std::string var1_name;
    std::string var2_name;
    uint16_t var2_value = 0;
    std::string var3_name;
    uint16_t var3_value = 0;

    // SLEEP
    uint8_t sleep_arg = 0; // number of CPU ticks

    // READ: var_name = destination variable, address = source
    // WRITE: address = target, value is an immediate or a variable
    uint64_t address = 0;
    bool write_value_is_var = false;
    std::string write_var_name;
    uint16_t write_value = 0;

    // FOR
    std::vector<Instruction> body;
    uint32_t loop_count = 0;
};

struct Instruction {
    OPCODE opcode;
    Argument argument;
};

uint64_t count_loc(const std::vector<Instruction> &instructions);
// Parses the semicolon-separated string of `screen -c` (e.g. "DECLARE x 5; WRITE 0x500 x; PRINT(\"v: \" + x)").
// nullopt if the string is empty, has more than max_count statements, or any statement is malformed.
std::optional<std::vector<Instruction>> parse_instructions(const std::string &text, size_t max_count = 50);