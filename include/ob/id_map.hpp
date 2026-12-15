#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace ob {

// Open-addressing hash map from a non-zero 64-bit id to a pointer-sized value.
//
// Why not std::unordered_map: it allocates one heap node per insert and chases
// a pointer per lookup. Here every slot lives in one flat array, so an insert
// allocates nothing (until a rehash) and a lookup is usually a single cache line.
//
//  * Hashing: Fibonacci (multiplicative) hashing, so sequential ids spread out.
//  * Collisions: linear probing (cache friendly; clusters stay short because the
//    load factor is capped at 1/2).
//  * Deletion: backward-shift deletion instead of tombstones, so the table
//    never degrades under the add/cancel churn of an order book.
//  * Key 0 marks an empty slot, which is why ids must be non-zero.
//
// Lookup, insert and erase are O(1) on average. A rehash (doubling) is O(n),
// so pre-size the map from the expected number of live orders.
template <class V>
class IdMap {
public:
    explicit IdMap(std::size_t expected_size = 1024) {
        rehash(std::bit_ceil(std::max<std::size_t>(16, expected_size * 2)));
    }

    // Returns false (and does nothing) if the key is already present.
    bool insert(std::uint64_t key, V value) {
        if ((size_ + 1) * 2 > slots_.size()) [[unlikely]] {
            rehash(slots_.size() * 2);
        }
        std::size_t i = home(key);
        while (slots_[i].key != 0) {
            if (slots_[i].key == key) {
                return false;
            }
            i = (i + 1) & mask_;
        }
        slots_[i] = Slot{key, value};
        ++size_;
        return true;
    }

    // Returns a value-initialized V (nullptr for pointers) if absent.
    V find(std::uint64_t key) const noexcept {
        std::size_t i = home(key);
        while (slots_[i].key != 0) {
            if (slots_[i].key == key) {
                return slots_[i].value;
            }
            i = (i + 1) & mask_;
        }
        return V{};
    }

    bool erase(std::uint64_t key) noexcept {
        std::size_t i = home(key);
        while (slots_[i].key != key) {
            if (slots_[i].key == 0) {
                return false;
            }
            i = (i + 1) & mask_;
        }
        // Backward-shift: walk the cluster after the hole and pull back every
        // entry whose home slot is at or before the hole (cyclically), so no
        // probe sequence is ever broken by an empty slot.
        std::size_t hole = i;
        std::size_t j = i;
        while (true) {
            j = (j + 1) & mask_;
            if (slots_[j].key == 0) {
                break;
            }
            const std::size_t h = home(slots_[j].key);
            if (((j - h) & mask_) >= ((j - hole) & mask_)) {
                slots_[hole] = slots_[j];
                hole = j;
            }
        }
        slots_[hole] = Slot{};
        --size_;
        return true;
    }

    std::size_t size() const noexcept { return size_; }
    std::size_t capacity() const noexcept { return slots_.size(); }
    bool empty() const noexcept { return size_ == 0; }

private:
    struct Slot {
        std::uint64_t key = 0;
        V value{};
    };

    std::size_t home(std::uint64_t key) const noexcept {
        return static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ull) >> shift_);
    }

    void rehash(std::size_t new_capacity) {
        std::vector<Slot> old = std::move(slots_);
        slots_.assign(new_capacity, Slot{});
        mask_ = new_capacity - 1;
        shift_ = 64 - std::countr_zero(new_capacity);
        size_ = 0;
        for (const Slot& s : old) {
            if (s.key != 0) {
                insert(s.key, s.value);
            }
        }
    }

    std::vector<Slot> slots_;
    std::size_t mask_ = 0;
    int shift_ = 0;
    std::size_t size_ = 0;
};

}  // namespace ob
