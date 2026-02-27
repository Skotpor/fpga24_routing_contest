#pragma once

#include <cstddef>
#include <utility>
#include <vector>

// Simple D-ary priority queue (min-heap with custom comparator).
// Comparator follows std::priority_queue semantics: comp(a, b) is true if
// "a has lower priority than b".
template <unsigned D, typename T, typename Compare>
class DaryPriorityQueue {
 public:
  static_assert(D >= 2, "D must be >= 2");

  explicit DaryPriorityQueue(const Compare& compare = Compare())
      : comp_(compare) {
    heap_.resize(1);
  }

  bool empty() const {
    return heap_.size() == 1;
  }

  std::size_t size() const {
    return heap_.size() - 1;
  }

  const T& top() const {
    return heap_[1];
  }

  void clear() {
    heap_.resize(1);
  }

  void reserve(std::size_t new_cap) {
    heap_.reserve(new_cap + 1);
  }

  void push(const T& value) {
    heap_.push_back(value);
    SiftUp();
  }

  void push(T&& value) {
    heap_.push_back(std::move(value));
    SiftUp();
  }

  void pop() {
    if (heap_.size() <= 1) {
      return;
    }
    if (heap_.size() == 2) {
      heap_.pop_back();
      return;
    }
    heap_[1] = std::move(heap_.back());
    heap_.pop_back();
    SiftDownFrom(1);
  }

 private:
  static std::size_t ParentIndex(std::size_t i) {
    return (i + D - 2) / D;
  }

  static std::size_t FirstChildIndex(std::size_t i) {
    return D * (i - 1) + 2;
  }

  void SiftUp() {
    std::size_t index = heap_.size() - 1;
    T value = std::move(heap_[index]);
    while (index > 1) {
      std::size_t parent = ParentIndex(index);
      if (!comp_(heap_[parent], value)) {
        break;
      }
      heap_[index] = std::move(heap_[parent]);
      index = parent;
    }
    heap_[index] = std::move(value);
  }

  void SiftDownFrom(std::size_t index) {
    std::size_t length = heap_.size() - 1;
    T value = std::move(heap_[index]);
    while (true) {
      std::size_t first_child = FirstChildIndex(index);
      if (first_child > length) {
        break;
      }
      std::size_t last_child = first_child + (D - 1);
      if (last_child > length) {
        last_child = length;
      }
      std::size_t best_child = first_child;
      for (std::size_t child = first_child + 1; child <= last_child; ++child) {
        if (comp_(heap_[best_child], heap_[child])) {
          best_child = child;
        }
      }
      if (!comp_(value, heap_[best_child])) {
        break;
      }
      heap_[index] = std::move(heap_[best_child]);
      index = best_child;
    }
    heap_[index] = std::move(value);
  }

  Compare comp_;
  std::vector<T> heap_;
};
