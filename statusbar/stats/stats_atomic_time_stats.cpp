// Copyright 2026 Jeff Koftinoff <jeff.koftinoff@statusbar.com>
// SPDX-License-Identifier: MIT

#include "statusbar/stats/stats_atomic_time_stats.hpp"

namespace statusbar::stats {

AtomicTimeStatsBase::AtomicTimeStatsBase() noexcept
{
    reset_atomics();
}

auto AtomicTimeStatsBase::reset_atomics() noexcept -> void
{
    count_.store(0, std::memory_order_relaxed);
    sum_ns_.store(0, std::memory_order_relaxed);
    sum_sq_.store(0, std::memory_order_relaxed);
    min_ns_.store(std::numeric_limits<int64_t>::max(), std::memory_order_relaxed);
    max_ns_.store(std::numeric_limits<int64_t>::min(), std::memory_order_relaxed);
}

namespace {

// floor(sqrt(INT64_MAX)): the largest magnitude whose square fits int64_t.
constexpr uint64_t max_exact_square_root = 3'037'000'499U;

/// The square of a duration's magnitude, clamped so that it fits int64_t.
///
/// Squares without signed-overflow UB: |value_ns| above ~3.037 s would
/// overflow the multiply, so the magnitude is taken in uint64 (well-defined
/// even for INT64_MIN) and clamped first. A clamped square is ~INT64_MAX
/// and saturates the accumulator on its own.
[[nodiscard]] auto clamped_square(int64_t const value_ns) noexcept -> uint64_t
{
    uint64_t const mag = value_ns < 0 ? 0U - static_cast<uint64_t>(value_ns) : static_cast<uint64_t>(value_ns);
    uint64_t const capped = mag < max_exact_square_root ? mag : max_exact_square_root;
    return capped * capped;
}

/// Add to a sum of squares, saturating at INT64_MAX instead of wrapping.
///
/// A wrapped sum of squares silently yields garbage stddev, a saturated one
/// degrades deterministically. The sum is monotone non-negative, so the
/// unsigned addition cannot wrap (INT64_MAX + INT64_MAX < UINT64_MAX).
auto add_saturating(std::atomic<int64_t>& sum, uint64_t const amount) noexcept -> void
{
    int64_t cur = sum.load(std::memory_order_relaxed);
    while (true) {
        uint64_t const total = static_cast<uint64_t>(cur) + amount;
        int64_t const next = total > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())
            ? std::numeric_limits<int64_t>::max()
            : static_cast<int64_t>(total);
        if (sum.compare_exchange_weak(cur, next, std::memory_order_relaxed)) {
            break;
        }
    }
}

/// Lower a recorded minimum to a value below it.
auto lower_to(std::atomic<int64_t>& minimum, int64_t const value_ns) noexcept -> void
{
    int64_t current_min = minimum.load(std::memory_order_relaxed);
    while ((value_ns < current_min) && (!minimum.compare_exchange_weak(current_min, value_ns, std::memory_order_relaxed))) {
    }
}

/// Raise a recorded maximum to a value above it.
auto raise_to(std::atomic<int64_t>& maximum, int64_t const value_ns) noexcept -> void
{
    int64_t current_max = maximum.load(std::memory_order_relaxed);
    while ((value_ns > current_max) && (!maximum.compare_exchange_weak(current_max, value_ns, std::memory_order_relaxed))) {
    }
}

}  // namespace

auto AtomicTimeStatsBase::update_atomics(int64_t value_ns) noexcept -> void
{
    count_.fetch_add(1, std::memory_order_relaxed);
    sum_ns_.fetch_add(value_ns, std::memory_order_relaxed);
    add_saturating(sum_sq_, clamped_square(value_ns));
    lower_to(min_ns_, value_ns);
    raise_to(max_ns_, value_ns);
}

auto AtomicTimeStatsBase::load_count() const noexcept -> int64_t
{
    return count_.load(std::memory_order_relaxed);
}
auto AtomicTimeStatsBase::load_sum_ns() const noexcept -> int64_t
{
    return sum_ns_.load(std::memory_order_relaxed);
}
auto AtomicTimeStatsBase::load_sum_sq() const noexcept -> int64_t
{
    return sum_sq_.load(std::memory_order_relaxed);
}
auto AtomicTimeStatsBase::load_min_ns() const noexcept -> int64_t
{
    return min_ns_.load(std::memory_order_relaxed);
}
auto AtomicTimeStatsBase::load_max_ns() const noexcept -> int64_t
{
    return max_ns_.load(std::memory_order_relaxed);
}

}  // namespace statusbar::stats
