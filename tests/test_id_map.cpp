#include <algorithm>
#include <cstdint>
#include <random>
#include <unordered_map>
#include <vector>

#include "ob/id_map.hpp"
#include "test_framework.hpp"

using ob::IdMap;

namespace {
int g_values[8];
int* v(std::uint64_t i) { return &g_values[i % 8]; }
}  // namespace

TEST(id_map_insert_find_erase) {
    IdMap<int*> m(4);
    CHECK(m.empty());
    CHECK(m.insert(1, v(1)));
    CHECK(m.insert(42, v(2)));
    CHECK(!m.insert(42, v(3)));  // duplicate rejected, value unchanged
    CHECK_EQ(m.find(42), v(2));
    CHECK_EQ(m.find(1), v(1));
    CHECK(m.find(7) == nullptr);
    CHECK_EQ(m.size(), std::size_t{2});
    CHECK(m.erase(1));
    CHECK(!m.erase(1));
    CHECK(m.find(1) == nullptr);
    CHECK_EQ(m.find(42), v(2));
    CHECK_EQ(m.size(), std::size_t{1});
}

TEST(id_map_grows_and_keeps_entries) {
    IdMap<int*> m(2);
    const std::size_t initial = m.capacity();
    for (std::uint64_t k = 1; k <= 10'000; ++k) CHECK(m.insert(k, v(k % 8)));
    CHECK(m.capacity() > initial);
    CHECK(m.size() * 2 <= m.capacity());  // load factor <= 1/2
    for (std::uint64_t k = 1; k <= 10'000; ++k) CHECK_EQ(m.find(k), v(k % 8));
}

TEST(id_map_backward_shift_keeps_clusters_reachable) {
    // Small, half-full table: lots of collisions and wrap-around clusters.
    // After every single erase every remaining key must still be found.
    std::mt19937_64 rng(7);
    for (int round = 0; round < 50; ++round) {
        IdMap<int*> m(32);  // capacity 64
        std::vector<std::uint64_t> keys;
        while (keys.size() < 32) {
            const std::uint64_t k = rng() | 1;
            if (m.insert(k, v(0))) keys.push_back(k);
        }
        std::shuffle(keys.begin(), keys.end(), rng);
        for (std::size_t i = 0; i < keys.size(); ++i) {
            CHECK(m.erase(keys[i]));
            for (std::size_t j = i + 1; j < keys.size(); ++j) CHECK(m.find(keys[j]) != nullptr);
            CHECK(m.find(keys[i]) == nullptr);
        }
        CHECK(m.empty());
    }
}

TEST(id_map_matches_unordered_map_under_random_churn) {
    std::mt19937_64 rng(12345);
    IdMap<int*> m(64);
    std::unordered_map<std::uint64_t, int*> ref;
    std::vector<std::uint64_t> live;
    std::uint64_t next = 1;
    for (int step = 0; step < 300'000; ++step) {
        const auto r = rng() % 10;
        if (r < 5 || live.empty()) {
            // mostly sequential ids (like the engine), sometimes random ones
            const std::uint64_t k = (r == 0) ? (rng() | 1) : next++;
            int* val = v(k);
            const bool inserted = m.insert(k, val);
            CHECK_EQ(inserted, ref.emplace(k, val).second);
            if (inserted) live.push_back(k);
        } else if (r < 8) {
            const std::size_t i = rng() % live.size();
            const std::uint64_t k = live[i];
            live[i] = live.back();
            live.pop_back();
            CHECK(m.erase(k));
            ref.erase(k);
        } else {
            const std::uint64_t k = (rng() % 2 == 0 && !live.empty()) ? live[rng() % live.size()]
                                                                       : next + 1000;
            auto it = ref.find(k);
            CHECK_EQ(m.find(k), it == ref.end() ? nullptr : it->second);
        }
        CHECK_EQ(m.size(), ref.size());
    }
    for (const auto& [k, val] : ref) CHECK_EQ(m.find(k), val);
}
