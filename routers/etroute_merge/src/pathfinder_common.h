#pragma once

#include <cstdint>
#include <vector>

// Shared helper for pathfinder-style algorithms (extracted from route_engine_pathfinder).
// SoA layout: separate arrays for states, keys, values.
// states_ is 1 byte/entry = 64 entries/cache line → very compact first-tier filter.
class UserCountMap
{
public:
  void Clear();
  void Reserve(std::size_t count);
  std::size_t Size() const { return size_; }

  // Inline Get for hot-path performance.
  inline std::uint16_t Get(std::uint64_t key) const
  {
    if (states_.empty())
    {
      return 0;
    }
    std::size_t mask = states_.size() - 1;
    std::size_t idx = static_cast<std::size_t>(Hash(key)) & mask;
    while (true)
    {
      std::uint8_t st = states_[idx];
      if (st == kEmpty)
      {
        return 0;
      }
      if (st == kFilled && keys_[idx] == key)
      {
        return values_[idx];
      }
      idx = (idx + 1) & mask;
    }
  }

  // Prefetch the hash table bucket for a key. Call early to hide latency.
  inline void PrefetchSlot(std::uint64_t key) const
  {
    if (!states_.empty())
    {
      std::size_t mask = states_.size() - 1;
      std::size_t idx = static_cast<std::size_t>(Hash(key)) & mask;
      __builtin_prefetch(&states_[idx], 0, 0);
      __builtin_prefetch(&keys_[idx], 0, 0);
    }
  }

  // Returns true if a new key is inserted.
  bool Inc(std::uint64_t key);
  // Returns true if the key is fully removed (count reaches zero).
  bool Dec(std::uint64_t key);

  template <typename Fn>
  void ForEach(Fn fn) const
  {
    for (std::size_t i = 0; i < states_.size(); ++i)
    {
      if (states_[i] == kFilled)
      {
        fn(keys_[i], values_[i]);
      }
    }
  }

  // Hash function (public for prefetch computation).
  static inline std::uint64_t Hash(std::uint64_t key)
  {
    key ^= key >> 33;
    key *= 0xff51afd7ed558ccdULL;
    key ^= key >> 33;
    key *= 0xc4ceb9fe1a85ec53ULL;
    key ^= key >> 33;
    return key;
  }

private:
  static constexpr std::uint8_t kEmpty = 0;
  static constexpr std::uint8_t kFilled = 1;
  static constexpr std::uint8_t kTombstone = 2;
  static constexpr std::size_t kMinCapacity = 1024;

  static std::size_t NextPow2(std::size_t value);
  void Rehash(std::size_t new_capacity);

  std::vector<std::uint64_t> keys_;
  std::vector<std::uint16_t> values_;
  std::vector<std::uint8_t> states_;
  std::size_t size_ = 0;
  std::size_t filled_ = 0;
};
