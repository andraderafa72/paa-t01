#ifndef SIMULATED_ANNEALING_H
#define SIMULATED_ANNEALING_H

#include "cost.h"

#include <cstdint>

namespace warehouse {

AllocationResult run_simulated_annealing(const Instance& instance, std::uint32_t seed);

bool annealing_self_check();

}

#endif
