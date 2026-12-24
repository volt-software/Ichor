#pragma once

#include <vector>
#include <algorithm>
#include <cassert>
#include <utility>

// The SectionalPriorityQueue is specialized for one purpose only: an ordered, vector-mapped queue for unique_ptr's, which only gets pushed/popped to.
// This ensures that the compare function never gets un-set unique_ptrs. (except when they get pushed, which this queue considers a user-mistake, for performance reasons)

namespace Ichor::v1 {
    template <typename T, typename Compare>
    struct SectionalPriorityQueue final {
        [[nodiscard]] constexpr bool empty() const noexcept {
            return c.empty();
        }

        [[nodiscard]] constexpr typename std::vector<T>::size_type size() const noexcept {
            return c.size();
        }

        [[nodiscard]] constexpr typename std::vector<T>::size_type maxSize() const noexcept {
            return c.max_size();
        }

        /// The element that pop() would return. The queue must not be empty.
        [[nodiscard]] constexpr T const &top() const noexcept {
            assert(!c.empty());
            return c.front();
        }

        constexpr void push(T const &t) {
            c.push_back(t);
            std::push_heap(c.begin(), c.end(), comp);
        }

        constexpr void push(T &&t) {
            c.push_back(std::move(t));
            std::push_heap(c.begin(), c.end(), comp);
        }

        template <typename... Args>
        constexpr void emplace(Args&&... args) {
            c.emplace_back(std::forward<Args>(args)...);
            std::push_heap(c.begin(), c.end(), comp);
        }

        /**
         * removes the top element (the one ordered first by Compare) and returns it (note: different than std::priority_queue, which returns void!)
         * The queue must not be empty.
         * @return the former top element
         */
        constexpr T pop() {
            assert(!c.empty());
            std::pop_heap(c.begin(), c.end(), comp);
            T t = std::move(c.back());
            c.pop_back();
            return t;
        }

        /// Calls fn for every element, which can change how it is ordered. Takes linear time.
        template <typename Fn>
        constexpr void update(Fn &&fn) {
            for(auto &t : c) {
                fn(t);
            }
            std::make_heap(c.begin(), c.end(), comp);
        }

        constexpr void reserve(typename std::vector<T>::size_type size) {
            c.reserve(size);
        }

    private:
        std::vector<T> c;
        [[no_unique_address]] Compare comp{};
    };
}
