#include "pathfinder_common.h"

#include <algorithm>

std::size_t UserCountMap::NextPow2(std::size_t value)
{
  std::size_t n = 1;
  while (n < value)
  {
    n <<= 1;
  }
  return n;
}

void UserCountMap::Rehash(std::size_t new_capacity)
{
  std::vector<std::uint64_t> old_keys = std::move(keys_);
  std::vector<std::uint16_t> old_values = std::move(values_);
  std::vector<std::uint8_t> old_states = std::move(states_);

  keys_.assign(new_capacity, 0);
  values_.assign(new_capacity, 0);
  states_.assign(new_capacity, kEmpty);
  size_ = 0;
  filled_ = 0;

  for (std::size_t i = 0; i < old_states.size(); ++i)
  {
    if (old_states[i] != kFilled)
    {
      continue;
    }
    // Re-insert with original value directly.
    std::uint64_t key = old_keys[i];
    std::uint16_t value = old_values[i];

    std::size_t mask = states_.size() - 1;
    std::size_t idx = static_cast<std::size_t>(Hash(key)) & mask;
    while (true)
    {
      if (states_[idx] == kEmpty)
      {
        keys_[idx] = key;
        values_[idx] = value;
        states_[idx] = kFilled;
        size_++;
        filled_++;
        break;
      }
      idx = (idx + 1) & mask;
    }
  }
}

void UserCountMap::Clear()
{
  keys_.clear();
  values_.clear();
  states_.clear();
  size_ = 0;
  filled_ = 0;
}

void UserCountMap::Reserve(std::size_t count)
{
  std::size_t cap = NextPow2(std::max(count * 2, kMinCapacity));
  if (cap <= states_.size())
  {
    return;
  }
  Rehash(cap);
}

bool UserCountMap::Inc(std::uint64_t key)
{
  if (states_.empty())
  {
    Reserve(kMinCapacity);
  }
  if ((filled_ + 1) * 10 >= states_.size() * 7)
  {
    Rehash(states_.size() * 2);
  }

  std::size_t mask = states_.size() - 1;
  std::size_t idx = static_cast<std::size_t>(Hash(key)) & mask;
  std::size_t first_tombstone = states_.size();
  while (true)
  {
    std::uint8_t st = states_[idx];
    if (st == kEmpty)
    {
      if (first_tombstone != states_.size())
      {
        idx = first_tombstone;
      }
      else
      {
        filled_++;
      }
      keys_[idx] = key;
      values_[idx] = 1;
      states_[idx] = kFilled;
      size_++;
      return true;
    }
    if (st == kTombstone)
    {
      if (first_tombstone == states_.size())
      {
        first_tombstone = idx;
      }
    }
    else if (keys_[idx] == key)
    {
      values_[idx]++;
      return false;
    }
    idx = (idx + 1) & mask;
  }
}

bool UserCountMap::Dec(std::uint64_t key)
{
  if (states_.empty())
  {
    return false;
  }
  std::size_t mask = states_.size() - 1;
  std::size_t idx = static_cast<std::size_t>(Hash(key)) & mask;
  while (true)
  {
    std::uint8_t st = states_[idx];
    if (st == kEmpty)
    {
      return false;
    }
    if (st == kFilled && keys_[idx] == key)
    {
      if (values_[idx] > 1)
      {
        values_[idx]--;
        return false;
      }
      else
      {
        values_[idx] = 0;
        states_[idx] = kTombstone;
        size_--;
        return true;
      }
    }
    idx = (idx + 1) & mask;
  }
}
