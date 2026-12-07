// fn(i) for every i in [0, n), on all cores; returns when all are done. The calls must not
// share anything they write.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <thread>
#include <vector>

namespace vf::voxel {

template <class Fn>
void parallelFor(size_t n, const Fn& fn)
{
    std::atomic<size_t> next { 0 };
    const auto work = [&]() {
        for (size_t i = next.fetch_add(1); i < n; i = next.fetch_add(1))
            fn(i);
    };
    const size_t threads =
        std::min<size_t>(n, std::max(1u, std::thread::hardware_concurrency()));
    std::vector<std::thread> pool;
    for (size_t t = 1; t < threads; ++t)
        pool.emplace_back(work);
    work();
    for (std::thread& t : pool)
        t.join();
}

} // namespace vf::voxel
