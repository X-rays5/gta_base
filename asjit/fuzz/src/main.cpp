//
// Created by X-ray on 13/09/2026.
//

// Standalone driver for the structural differential fuzzer. A bounded run is registered with ctest
// through asjit_test; this executable is for long sweeps and for saving a failing seed's script.

#include "script_fuzzer.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace base::asjit::fuzz {
  namespace {
    [[nodiscard]] bool ParseConfig(const char* text, Config* out) {
      if (std::strcmp(text, "plain") == 0)
        *out = Config::Plain;
      else if (std::strcmp(text, "linecb") == 0)
        *out = Config::LineCallback;
      else if (std::strcmp(text, "noopt") == 0)
        *out = Config::NoOptimizer;
      else if (std::strcmp(text, "fullcov") == 0)
        *out = Config::FullCoverage;
      else
        return false;
      return true;
    }

    void SaveFailure(const FailureReport& failure, const std::string& directory) {
      std::string path = directory;
      if (!path.empty() && path.back() != '/' && path.back() != '\\')
        path += '/';
      path += "asjit_fuzz_failure_" + std::to_string(failure.seed) + "_" + failure.config + ".as";

      std::FILE* file = std::fopen(path.c_str(), "wb");
      if (file == nullptr) {
        std::printf("could not write %s\n", path.c_str());
        return;
      }
      std::fwrite(failure.program.data(), 1, failure.program.size(), file);
      std::fclose(file);
      std::printf("saved failing script to %s\n", path.c_str());
    }

    [[nodiscard]] std::size_t DistinctTranslatedOpcodes(const FuzzSummary& summary) {
      std::size_t count = 0;
      for (const auto value : summary.opcodes_translated)
        count += value > 0 ? 1 : 0;
      return count;
    }
  } // namespace
} // namespace base::asjit::fuzz

int main(int argc, char** argv) {
  using namespace base::asjit::fuzz;

  FuzzOptions options;
  std::string out_dir = ".";
  bool print_script = false;

  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
      options.start_seed = std::strtoull(argv[++i], nullptr, 0);
    } else if (std::strcmp(argv[i], "--iterations") == 0 && i + 1 < argc) {
      options.iterations = std::strtoull(argv[++i], nullptr, 0);
    } else if (std::strcmp(argv[i], "--all-configs") == 0) {
      options.every_config = true;
    } else if (std::strcmp(argv[i], "--continue") == 0) {
      options.continue_on_failure = true;
    } else if (std::strcmp(argv[i], "--out-dir") == 0 && i + 1 < argc) {
      out_dir = argv[++i];
    } else if (std::strcmp(argv[i], "--print-script") == 0) {
      print_script = true;
    } else if (std::strcmp(argv[i], "--configs") == 0 && i + 1 < argc) {
      std::string list = argv[++i];
      std::size_t start = 0;
      while (start <= list.size()) {
        const auto comma = list.find(',', start);
        const auto token = list.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        Config config{};
        if (!token.empty()) {
          if (!ParseConfig(token.c_str(), &config)) {
            std::printf("unknown config: %s\n", token.c_str());
            return 2;
          }
          options.configs.push_back(config);
        }
        if (comma == std::string::npos)
          break;
        start = comma + 1;
      }
    } else {
      std::printf("usage: asjit_fuzz [--seed N] [--iterations N] [--configs plain,linecb,noopt,fullcov]\n"
                  "                 [--all-configs] [--continue] [--out-dir DIR] [--print-script]\n");
      return 2;
    }
  }

  if (print_script && options.iterations == 1)
    std::printf("%s\n", GenerateProgram(options.start_seed).c_str());

  const auto summary = RunFuzz(options, [&](const FailureReport& failure) {
    std::printf("FAIL seed=%llu config=%s\n%s\n", static_cast<unsigned long long>(failure.seed),
                failure.config.c_str(), failure.message.c_str());
    if (!print_script)
      std::printf("---- program ----\n%s\n---- end ----\n", failure.program.c_str());
    SaveFailure(failure, out_dir);
  });

  std::printf("%llu seeds, %llu checks, %zu distinct translated opcodes, %s\n",
              static_cast<unsigned long long>(summary.iterations),
              static_cast<unsigned long long>(summary.checks), DistinctTranslatedOpcodes(summary),
              summary.failed ? "FAILED" : "ok");
  return summary.failed ? 1 : 0;
}
