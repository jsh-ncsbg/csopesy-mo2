#pragma once

#include "Instruction.h"

#include <cstdint>
#include <random>
#include <string>
#include <vector>

class ProgramGenerator {
  public:
    static constexpr int MAX_FOR_DEPTH = 3;
    // must stay <= 32 (the symbol table holds 32 uint16s); smaller keeps the symbol table from ever filling up
    static constexpr int VARIABLE_POOL_SIZE = 16;

    ProgramGenerator(uint64_t min_ins, uint64_t max_ins, uint64_t seed = std::random_device{}());

    // memory_size = the process's memory in bytes; READ/WRITE addresses are generated inside it
    std::vector<Instruction> generate(const std::string &process_name, uint64_t memory_size);

  private:
    std::mt19937 rng;
    const uint64_t min_ins, max_ins;

    std::vector<Instruction> gen(uint64_t budget, int depth, const std::string &print_msg, uint64_t memory_size);
    Instruction fill_instruction(OPCODE opcode, const std::string &print_msg, uint64_t memory_size);

    uint64_t rand_in(uint64_t lo, uint64_t hi);
    std::string random_var();
    uint64_t random_address(uint64_t memory_size); // even, in [SYMBOL_TABLE_BYTES, memory_size - 2]
};