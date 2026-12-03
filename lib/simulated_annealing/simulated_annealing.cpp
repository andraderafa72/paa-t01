#include "simulated_annealing.h"

#include "improved/improved.h"

#include <chrono>
#include <cmath>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace warehouse {
namespace {

constexpr double kEps = 1e-9;
constexpr double kGamma = 0.95;
constexpr double kTminRatio = 1e-4;
constexpr double kAccept = 0.8;
constexpr int kSample = 100;
constexpr int kAttempts = 20;

enum class Kind { Swap, Relocate };

struct Move {
  Kind kind = Kind::Swap;
  int first = -1;
  int second = -1;
  double delta = 0;
};

double relocate_delta(
    const Instance& instance,
    const std::vector<int>& slot_of_product,
    int product,
    int new_slot) {
  const int old_slot = slot_of_product[product];
  const double access = instance.products[product].frequency
    * (instance.slots[new_slot].access_cost - instance.slots[old_slot].access_cost);

  double separation = 0;
  const int product_count = static_cast<int>(instance.products.size());
  for (int other = 0; other < product_count; ++other) {
    if (other == product || slot_of_product[other] < 0) {
      continue;
    }
    const int slot_other = slot_of_product[other];
    separation += instance.cooccurrence[product][other]
      * (instance.distance[new_slot][slot_other] - instance.distance[old_slot][slot_other]);
  }

  return instance.alpha * access + instance.beta * separation;
}

bool fail_check(const std::string& reason) {
  std::cerr << "Checagem do recozimento: " << reason << "\n";
  return false;
}

}

AllocationResult run_simulated_annealing(const Instance& instance, std::uint32_t seed) {
  const auto started = std::chrono::steady_clock::now();
  const AllocationResult initial = run_improved(instance);
  const auto elapsed_ms = [&]() {
    const auto finished = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(finished - started).count();
  };

  const int product_count = static_cast<int>(instance.products.size());
  const int slot_count = static_cast<int>(instance.slots.size());
  std::vector<int> slot_of = initial.slot_of_product;
  std::vector<int> product_at(slot_count, -1);
  int empty_count = slot_count;
  for (int product = 0; product < product_count; ++product) {
    const int slot = slot_of[product];
    if (slot < 0 || slot >= slot_count) {
      continue;
    }
    product_at[slot] = product;
    --empty_count;
  }

  auto finish = [&](std::vector<int> chosen, int moves, const std::string& extra) {
    AllocationResult result = build_result(
      instance, std::move(chosen), "Recozimento simulado", moves, elapsed_ms());
    result.summary += extra;
    return result;
  };

  if (product_count == 0 || slot_count == 0) {
    return finish(std::move(slot_of), initial.moves_evaluated, " Instância sem produtos ou posições.");
  }

  std::mt19937 rng(seed);
  std::uniform_int_distribution<int> coin(0, 1);
  std::uniform_int_distribution<int> product_dist(0, product_count - 1);
  std::uniform_int_distribution<int> slot_dist(0, slot_count - 1);
  std::uniform_real_distribution<double> unit(0.0, 1.0);

  auto propose = [&](Move& move) {
    for (int attempt = 0; attempt < kAttempts; ++attempt) {
      const bool relocate = empty_count > 0 && (product_count < 2 || coin(rng) == 0);
      if (relocate) {
        const int product = product_dist(rng);
        const int old_slot = slot_of[product];
        if (old_slot < 0) {
          continue;
        }
        const int slot = slot_dist(rng);
        if (product_at[slot] >= 0) {
          continue;
        }
        if (instance.products[product].volume > instance.slots[slot].capacity) {
          continue;
        }
        move.kind = Kind::Relocate;
        move.first = product;
        move.second = slot;
        move.delta = relocate_delta(instance, slot_of, product, slot);
        return true;
      }
      if (product_count < 2) {
        continue;
      }
      const int first = product_dist(rng);
      const int second = product_dist(rng);
      if (first == second || !swap_is_feasible(instance, slot_of, first, second)) {
        continue;
      }
      move.kind = Kind::Swap;
      move.first = first;
      move.second = second;
      move.delta = incremental_swap_delta(instance, slot_of, first, second);
      return true;
    }
    return false;
  };

  auto apply = [&](const Move& move) {
    if (move.kind == Kind::Swap) {
      const int first_slot = slot_of[move.first];
      const int second_slot = slot_of[move.second];
      std::swap(slot_of[move.first], slot_of[move.second]);
      product_at[first_slot] = move.second;
      product_at[second_slot] = move.first;
      return;
    }
    const int old_slot = slot_of[move.first];
    product_at[old_slot] = -1;
    product_at[move.second] = move.first;
    slot_of[move.first] = move.second;
  };

  int moves = initial.moves_evaluated;
  int worsening = 0;
  double worsening_sum = 0;
  int valid = 0;
  const int guard_limit = kSample * kAttempts;
  for (int guard = 0; valid < kSample && guard < guard_limit; ++guard) {
    Move move;
    if (!propose(move)) {
      continue;
    }
    ++valid;
    ++moves;
    if (move.delta > kEps) {
      worsening_sum += move.delta;
      ++worsening;
    }
  }

  if (worsening == 0) {
    return finish(
      std::move(slot_of), moves, " Nenhum movimento pior na amostra; mantida a heurística.");
  }

  const double t0 = -(worsening_sum / static_cast<double>(worsening)) / std::log(kAccept);
  const double tmin = t0 * kTminRatio;
  const int per_temperature = 10 * product_count;
  double temperature = t0;
  double current = initial.total_cost;
  double best_cost = current;
  std::vector<int> best = slot_of;
  int swaps = 0;
  int relocates = 0;
  int uphills = 0;

  while (temperature > tmin) {
    for (int step = 0; step < per_temperature; ++step) {
      Move move;
      if (!propose(move)) {
        continue;
      }
      ++moves;
      const bool downhill = move.delta < -kEps;
      if (!downhill && unit(rng) >= std::exp(-move.delta / temperature)) {
        continue;
      }
      apply(move);
      current += move.delta;
      if (move.kind == Kind::Swap) {
        ++swaps;
      } else {
        ++relocates;
      }
      if (move.delta > kEps) {
        ++uphills;
      }
      if (current < best_cost - kEps) {
        best_cost = current;
        best = slot_of;
      }
    }
    temperature *= kGamma;
  }

  const double best_true = total_cost(compute_cost(instance, best), instance.alpha, instance.beta);
  const double current_true = total_cost(compute_cost(instance, slot_of), instance.alpha, instance.beta);
  std::vector<int> chosen = current_true + kEps < best_true ? slot_of : best;

  std::ostringstream extra;
  extra << " Trocas: " << swaps
        << ". Realocações: " << relocates
        << ". Pioras aceitas: " << uphills
        << ". Temperatura inicial: " << t0 << ".";
  return finish(std::move(chosen), moves, extra.str());
}

bool annealing_self_check() {
  Instance toy;
  toy.name = "checagem";
  toy.loaded = true;
  toy.alpha = 1;
  toy.beta = 1;
  toy.products = {{1, "A", 5, 10}, {2, "B", 3, 4}};
  toy.slots = {{1, 10, 1}, {2, 10, 5}, {3, 10, 9}};
  toy.distance = {{0, 4, 7}, {4, 0, 2}, {7, 2, 0}};
  toy.cooccurrence = {{0, 3}, {3, 0}};

  std::vector<int> slots = {0, 1};
  const double before = total_cost(compute_cost(toy, slots), toy.alpha, toy.beta);
  const double delta = relocate_delta(toy, slots, 0, 2);
  slots[0] = 2;
  const double after = total_cost(compute_cost(toy, slots), toy.alpha, toy.beta);
  if (std::abs((after - before) - delta) > 1e-6) {
    return fail_check("delta da realocação difere do custo completo.");
  }

  const AllocationResult result = run_simulated_annealing(toy, 1);
  if (!result.valid || result.slot_of_product.size() != toy.products.size()) {
    return fail_check("a execução de checagem não alocou todos os produtos.");
  }

  std::vector<char> used(toy.slots.size(), 0);
  for (int product = 0; product < static_cast<int>(toy.products.size()); ++product) {
    const int slot = result.slot_of_product[product];
    if (slot < 0 || slot >= static_cast<int>(toy.slots.size()) || used[slot] != 0) {
      return fail_check("a alocação da checagem repetiu ou perdeu uma posição.");
    }
    if (toy.products[product].volume > toy.slots[slot].capacity) {
      return fail_check("a alocação da checagem estourou a capacidade.");
    }
    used[slot] = 1;
  }

  const double again = total_cost(compute_cost(toy, result.slot_of_product), toy.alpha, toy.beta);
  if (std::abs(again - result.total_cost) > 1e-6) {
    return fail_check("o custo devolvido não bate com a função objetivo.");
  }
  return true;
}

}
