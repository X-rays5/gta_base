//
// Created by X-ray on 13/09/2026.
//

#pragma once

#include <cstdint>
#include <vector>

namespace base::asjit::bench {

  struct NativeWorkload {
    const char* name;
    int iterations;
    std::uint64_t (*run)(int iterations);
  };

  const std::vector<NativeWorkload>& NativeWorkloads();

} // namespace base::asjit::bench
