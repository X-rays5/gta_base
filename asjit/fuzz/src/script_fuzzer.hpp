//
// Created by X-ray on 13/09/2026.
//

#pragma once

#include <engine_harness.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace base::asjit::fuzz {

  // The engine configurations a generated program is checked under. Each seed builds a fresh pair of
  // engines for the interpreted and compiled arms; only `use_jit` differs between them.
  enum class Config {
    Plain,
    LineCallback,
    NoOptimizer,
    FullCoverage,
  };

  [[nodiscard]] const char* ConfigName(Config config);
  [[nodiscard]] support::EngineConfig EngineConfigFor(Config config);

  // A deterministic generator: the same seed always produces the same script.
  [[nodiscard]] std::string GenerateProgram(std::uint64_t seed);

  struct FailureReport {
    std::uint64_t seed = 0;
    std::string config;
    std::string program;
    std::string message;
  };

  struct FuzzSummary {
    std::uint64_t iterations = 0;
    std::uint64_t checks = 0;
    bool failed = false;
    FailureReport failure;

    // Union over every compiled arm that succeeded, so a caller can assert that the generated corpus
    // actually reaches a broad slice of the translator rather than only the same handful of opcodes.
    std::array<std::uint64_t, 256> opcodes_translated{};
    std::array<std::uint64_t, 256> opcodes_walked{};
    std::uint64_t instructions_translated = 0;
    std::uint64_t instructions_total = 0;
  };

  struct FuzzOptions {
    std::uint64_t start_seed = 0xA5A5C0DE12345678ull;
    std::uint64_t iterations = 100;

    // Using EveryConfig runs all four configurations per seed; otherwise Plain plus one rotated
    // alternate is checked, which keeps the default test time down without losing coverage over a run.
    bool every_config = false;

    // Empty means choose from the options above. Non-empty runs exactly these configurations.
    std::vector<Config> configs;

    // Called on the first mismatch. Continuing after a mismatch is useful for corpus sweeps, but the
    // default run stops so the first failure is not buried under later ones.
    bool continue_on_failure = false;
  };

  // Checks one generated program under one configuration. Returns an empty string on agreement, or a
  // description of the divergence.
  [[nodiscard]] std::string CheckProgram(const std::string& program, const support::EngineConfig& config,
                                         FuzzSummary* summary);

  [[nodiscard]] FuzzSummary RunFuzz(const FuzzOptions& options, const std::function<void(const FailureReport&)>& on_failure = {});

} // namespace base::asjit::fuzz
