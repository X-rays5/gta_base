//
// Created by X-ray on 13/09/2026.
//

// Native C++ reference arm for the workload suite. Each workload is a hand-written C++ translation of
// the same script the JIT benchmark runs, compiled with the same Release optimisation settings. It
// measures the code-generation ceiling on this machine, not a runtime feature.

#include "native_workloads.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace base::asjit::bench {
  void NativeStubTouch(int) {}
} // namespace base::asjit::bench

int main(int argc, char** argv) {
  using namespace base::asjit::bench;
  using Clock = std::chrono::steady_clock;

  int repetitions = 5;
  const char* filter = nullptr;
  bool csv = false;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--reps") == 0 && i + 1 < argc)
      repetitions = std::max(1, std::atoi(argv[++i]));
    else if (std::strcmp(argv[i], "--filter") == 0 && i + 1 < argc)
      filter = argv[++i];
    else if (std::strcmp(argv[i], "--csv") == 0)
      csv = true;
    else {
      std::printf("usage: asjit_native_bench [--reps N] [--filter SUBSTRING] [--csv]\n");
      return 2;
    }
  }

  if (!csv)
    std::printf("%-22s %12s\n", "workload", "native ms");
  else
    std::printf("workload,native_ms\n");

  volatile std::uint64_t sink = 0;
  int rows = 0;
  for (const auto& workload : NativeWorkloads()) {
    if (filter != nullptr && std::strstr(workload.name, filter) == nullptr)
      continue;

    std::vector<double> samples;
    std::uint64_t result = 0;
    for (int r = 0; r < repetitions + 2; ++r) {
      const auto start = Clock::now();
      result = workload.run(workload.iterations);
      const auto end = Clock::now();
      if (r >= 2)
        samples.push_back(std::chrono::duration<double, std::milli>(end - start).count());
    }
    sink = sink ^ result;
    const double best = *std::min_element(samples.begin(), samples.end());
    if (csv)
      std::printf("%s,%.3f\n", workload.name, best);
    else
      std::printf("%-22s %12.3f\n", workload.name, best);
    ++rows;
  }
  return rows > 0 ? 0 : 1;
}
