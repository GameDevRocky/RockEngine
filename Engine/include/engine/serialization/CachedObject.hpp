#pragma once

#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

#include "engine/serialization/Registry.hpp"

template <typename T>
struct CachedObject {
    CachedObject() = default;
    CachedObject(const CachedObject&) requires std::is_pointer_v<T> = default;
    CachedObject& operator=(const CachedObject&) requires std::is_pointer_v<T> = default;

    // Owned cache contents are rebuilt rather than copied.
    CachedObject(const CachedObject&) requires (!std::is_pointer_v<T>) {}
    CachedObject& operator=(const CachedObject&) requires (!std::is_pointer_v<T>) {
        generation = 0;
        value = T{};
        return *this;
    }

    bool Valid() const {
        return generation == Registry::Generation();
    }

    void Update(T val) {
        value = std::move(val);
        generation = Registry::Generation();
    }

    auto Value() {
        if constexpr (std::is_pointer_v<T>) return value;
        else return std::addressof(value);
    }

    auto Value() const {
        if constexpr (std::is_pointer_v<T>) return value;
        else return std::addressof(value);
    }

private:
    std::uint64_t generation = 0;
    T value{};
};
