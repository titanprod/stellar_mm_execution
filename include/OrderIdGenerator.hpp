#ifndef ORDER_ID_GENERATOR_HPP
#define ORDER_ID_GENERATOR_HPP

#include <atomic>
#include <chrono>
#include <array>
#include <thread>
#include <random>
#include <string>
#include <functional>
#include <cstdint>
#include <cstring>


/* a Simpler genrator model
class OrderIdGenerator {
public:
    static std::string generate() {
        // Use simple counter-based approach to avoid hex pattern issues
        static std::atomic<uint64_t> counter{0};
        uint64_t value = ++counter;
        
        // Mix with timestamp for uniqueness across restarts
        auto now = std::chrono::steady_clock::now();
        uint64_t timestamp = std::chrono::duration_cast<std::chrono::milliseconds>(
            now.time_since_epoch()).count();
        
        // Combine and convert to simple numeric string (no hex)
        uint64_t combined = (timestamp << 20) | (value & 0xFFFFF);
        return std::to_string(combined);
    }

 
};

#endif */




class OrderIdGenerator {
public:
    // Ultra-fast generation (9-14ns typical)
    static std::string generate() {
        // Get components (32-bit timestamp for optimization #2)
        uint32_t timestamp = get_timestamp();
        uint16_t thread_id = get_thread_id();
        uint16_t random = get_random();
        
        // Format directly into pre-allocated buffer (optimization #3)
        thread_local std::array<char, 16> buffer; // "FFFFFFFFXXXX\0"
        format_hex<decltype(timestamp)>(buffer.data(), timestamp);
        format_hex<decltype(thread_id)>(buffer.data()+8, thread_id);
        format_hex<decltype(random)>(buffer.data()+12, random);
        
        return std::string(buffer.data(), 16); // Optimization #1 (no sequence)
    }

private:
    // Get 32-bit timestamp (optimization #2)
    static uint32_t get_timestamp() {
        static const auto start = std::chrono::steady_clock::now();
        return static_cast<uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start).count() & 0xFFFFFFFF);
    }

    // Get thread ID as integer
    static uint16_t get_thread_id() {
        static thread_local const uint16_t tid = []{
            std::hash<std::thread::id> hasher;
            return static_cast<uint16_t>(hasher(std::this_thread::get_id()) & 0xFFFF);
        }();
        return tid;
    }

    // Fast thread-local random (xorshift32)
    static uint16_t get_random() {
        thread_local uint32_t state = []{
            uint32_t seed = 0;
            std::random_device rd;
            for (size_t i = 0; i < sizeof(seed); ++i) {
                seed = (seed << 8) | (rd() & 0xFF);
            }
            return seed;
        }();
        
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return static_cast<uint16_t>(state & 0xFFFF);
    }

    // Template-based hex formatting (optimization #3)
    template <typename T>
    static void format_hex(char* buf, T value) {
        static constexpr char digits[] = "0123456789ABCDEF";
        for (int i = sizeof(T)*2-1; i >= 0; --i) {
            buf[i] = digits[value & 0xF];
            value >>= 4;
        }
    }
};

#endif

