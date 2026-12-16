//
// Created by X-ray on 13/09/2026.
//

#include "test_support.hpp"

#include <script_fuzzer.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <string>

namespace base::asjit::test {
  namespace {
    using namespace base::asjit::fuzz;

    std::size_t DistinctTranslatedOpcodes(const FuzzSummary& summary) {
      std::size_t count = 0;
      for (const auto value : summary.opcodes_translated)
        count += value > 0 ? 1 : 0;
      return count;
    }

    void ExpectClean(const FuzzOptions& options, std::size_t minimum_opcodes) {
      const auto summary = RunFuzz(options);
      if (summary.failed) {
        const auto& failure = summary.failure;
        ADD_FAILURE() << "seed " << failure.seed << " config=" << failure.config << ": " << failure.message
                      << "\n---- program ----\n"
                      << failure.program << "\n---- end ----";
      }
      EXPECT_GT(summary.checks, 0u);
      EXPECT_GE(DistinctTranslatedOpcodes(summary), minimum_opcodes)
          << "the generated corpus is not exercising enough of the translator";
    }
  } // namespace

  TEST(Fuzz, GeneratedProgramsAgreeAcrossRotatingConfigurations) {
    FuzzOptions options;
    options.start_seed = 0x51F0A11CE0000001ull;
    options.iterations = 200;
    ExpectClean(options, 90);
  }

  TEST(Fuzz, GeneratedProgramsAgreeAcrossEveryConfiguration) {
    FuzzOptions options;
    options.start_seed = 0xC0FFEE1234000002ull;
    options.iterations = 30;
    options.every_config = true;
    ExpectClean(options, 80);
  }

  TEST(Fuzz, GeneratorIsDeterministicAndSeedSensitive) {
    const auto a = GenerateProgram(1234567);
    const auto b = GenerateProgram(1234567);
    const auto c = GenerateProgram(1234568);
    EXPECT_EQ(a, b);
    EXPECT_NE(a, c);
    EXPECT_FALSE(a.empty());
  }

  TEST(Fuzz, LineCallbackConfigurationHandsBackEachStatement) {
    FuzzOptions options;
    options.start_seed = 0x1AB0070000000003ull;
    options.iterations = 40;
    options.configs = {Config::LineCallback};
    ExpectClean(options, 50);
  }
} // namespace base::asjit::test
