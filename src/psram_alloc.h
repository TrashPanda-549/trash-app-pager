#pragma once
#include <cstddef>
#include <new>
#include <unordered_map>
#include <vector>

#ifdef ARDUINO
#include <esp_heap_caps.h>
#else
#include <cstdlib>
#endif

// Allocator that prefers PSRAM (SPIRAM) on ESP32 boards when available,
// with graceful fallback to standard 8-bit capable heap.
template <typename T>
/*
 *                          ▄▄▄      ▄▄▄▀▀█▄                   
 *            ▄▄▄▄    ▄▀▀▄ █▀ ██▄▄█▀▀     █▀                   
 *      ▄▄█▀▀▀    ▀▀▄▄█  ██   ▀▀  ▄▄▄  ▄██▄█▀▀▄                
 *   ▄█▀  ▄▄▄█▀▀▀█▄  ██       ▄▄█▀██  ▄██▀    █                
 *  █▀ ▄▄██▄█▀▀▀▀▀          ▀█▄  ▄█  ██▀ ▄██  ▀▀█▄             
 * █   ▀▀   ▄▄▄▄▄▀▀▀▀▀▀▀▀▀▄▄▄  ▀▄█  ██  ▄█▀     █   ▄▄▀▀▀▀▀▀█▄ 
 *  ▀█▄▄██▀▀▀█               █  ▀  ▄█  ██▀ ▄█  █   █▀▄▄█▀▀█▄ ▀█
 *     ▄▀  ▄█▀              ▄█     █  █▀  ▄▀█  █  █ █▀    ▄▀  █
 *     █  ██            ▄▄▀▀  ▄▄  ██    ▄█  ▀▄ █  ▀▄ ▀█  ▄▀  █ 
 *     ▀█  ▀█▄▄▄▄▄▄▄▄▀▀▀   ▄▄▀▀█  ██    ▀▀▄▄ █▄▀█   ▀▀▀▄█  ▄█▀ 
 *       ▀▄▄         ▄▄▄▀▀▀    █  █▀  ██▄  ▀▀▄█ █  ▄▄█▀  ▄█▀   
 *          ▀▀▀▀▀▀▀▀▀          █  ▀  ▀█ █▄██▄▄▄▄█▀▀▀ ▄▄█▀      
 *                       ▄▄▄▄▄▄██▄▄▄  █▄▄█▀▀▀▀   ▄▄█▀▀         
 *                      █▄▄█▀▀▀▀▀███▄▄▄▄▄▄▄██▀▀▀▀
 */
struct psram_allocator {
    using value_type = T;

    psram_allocator() noexcept = default;
    template <typename U> constexpr psram_allocator(const psram_allocator<U>&) noexcept {}

    T* allocate(std::size_t n) {
        if (n == 0) return nullptr;
        if (n > static_cast<std::size_t>(-1) / sizeof(T)) throw std::bad_alloc();
#if defined(ARDUINO) && defined(BOARD_HAS_PSRAM)
        void* p = heap_caps_malloc(n * sizeof(T), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!p) {
            // Fallback to internal heap if PSRAM allocation fails
            p = heap_caps_malloc(n * sizeof(T), MALLOC_CAP_8BIT);
        }
#else
        void* p = std::malloc(n * sizeof(T));
#endif
        if (!p) throw std::bad_alloc();
        return static_cast<T*>(p);
    }

    void deallocate(T* p, std::size_t) noexcept {
#if defined(ARDUINO)
        heap_caps_free(p);
#else
        std::free(p);
#endif
    }

    template <typename U>
    bool operator==(const psram_allocator<U>&) const noexcept { return true; }
    template <typename U>
    bool operator!=(const psram_allocator<U>&) const noexcept { return false; }
};

template <typename Key, typename Value>
using psram_unordered_map = std::unordered_map<
    Key, Value,
    std::hash<Key>,
    std::equal_to<Key>,
    psram_allocator<std::pair<const Key, Value>>
>;

template <typename T>
using psram_vector = std::vector<T, psram_allocator<T>>;

