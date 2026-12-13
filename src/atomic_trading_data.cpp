#include "atomic_trading_data.hpp"
#include <iostream>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#include <chrono>
#include <atomic>

AtomicTradingData* AtomicTradingDataManager::create_or_open(const char* name) {
    // Calculate FULL size including order log array
    const size_t header_size = sizeof(AtomicTradingData);
    const size_t order_log_size = sizeof(OrderLogEntry) * 100;
    const size_t total_size = header_size + order_log_size;  // ← FULL size
    
    int fd = shm_open(name, O_RDWR, 0666);
    if (fd == -1) {
        fd = shm_open(name, O_CREAT | O_RDWR, 0666);
        // Only call ftruncate when CREATING new shared memory
        if (ftruncate(fd, total_size) == -1) {
            std::cerr << "ftruncate failed: " << strerror(errno) << std::endl;
            ::close(fd);
            return nullptr;
        }
    }
    // DON'T call ftruncate when opening existing memory

    void* ptr = mmap(nullptr, total_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    ::close(fd);
    
    if (ptr == MAP_FAILED) {
        std::cerr << "mmap failed: " << strerror(errno) << std::endl;
        return nullptr;
    }
    
    // Only initialize if it's new memory
  static std::atomic<bool> initialized(false);
bool expected = false;
if (initialized.compare_exchange_strong(expected, true)) {
    new (ptr) AtomicTradingData();  // ✅ Only one process initializes
}
    
    return static_cast<AtomicTradingData*>(ptr);
}

void AtomicTradingDataManager::close(AtomicTradingData* data) {
    if (data) {
        // Calculate the EXACT same size used in create_or_open()
        const size_t header_size = sizeof(AtomicTradingData);
        const size_t order_log_size = sizeof(OrderLogEntry) * 100;
        const size_t total_size = header_size + order_log_size;  // ← MUST match creation size
        
        munmap(data, total_size);  // ✅ Now correct size
    }
}

void AtomicTradingDataManager::write_data(AtomicTradingData* data, // ONLY FROM MODEL TO EXECUTION, timestamp not used
                                        double bid, double ask, double mid,
                                        const std::string& quoteId) {
    if (!data) return;
    
    // Store values with relaxed ordering (will be synchronized by fences)
    data->optimal_bid.store(bid, std::memory_order_relaxed);
    data->optimal_ask.store(ask, std::memory_order_relaxed);
    data->mid_price.store(mid, std::memory_order_relaxed);
    data->timestamp.store(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::system_clock::now().time_since_epoch()
        ).count(), 
        std::memory_order_relaxed
    );
    
    // Store quote ID
    if (!quoteId.empty()) {
        strncpy(data->current_quote_id, quoteId.c_str(), sizeof(data->current_quote_id) - 1);
        data->current_quote_id[sizeof(data->current_quote_id) - 1] = '\0';
    }
    
    // Release fence: ensure all previous writes are visible to other threads
    // before the updated flags are set
    std::atomic_thread_fence(std::memory_order_release);
    
    // Set update flags - this publishes the new data
    data->bid_updated.store(true, std::memory_order_release);
    data->ask_updated.store(true, std::memory_order_release);
    
    // Increment write counter
    data->write_count.fetch_add(1, std::memory_order_relaxed);
}

bool AtomicTradingDataManager::read_bid_data(AtomicTradingData* data, 
                                           double& bid, double& mid, uint64_t& ts) {
    if (!data) return false;
    
    // Check if bid data is updated (acquire load for synchronization)
    if (data->bid_updated.load(std::memory_order_acquire)) {
        // Acquire fence: ensure we see all writes that happened before
        // the updated flag was set
        std::atomic_thread_fence(std::memory_order_acquire);
        
        // Read the actual data (relaxed ordering is safe after the fence)
        bid = data->optimal_bid.load(std::memory_order_relaxed);
        mid = data->mid_price.load(std::memory_order_relaxed);
        ts = data->timestamp.load(std::memory_order_relaxed);
        
        // Clear the update flag (release store)
        data->bid_updated.store(false, std::memory_order_release);
        
        // Update statistics
        data->bid_read_count.fetch_add(1, std::memory_order_relaxed);
        
        return true;
    }
    
    return false;
}

bool AtomicTradingDataManager::read_ask_data(AtomicTradingData* data,
                                           double& ask, double& mid, uint64_t& ts) {
    if (!data) return false;
    
    if (data->ask_updated.load(std::memory_order_acquire)) {
        std::atomic_thread_fence(std::memory_order_acquire);
        
        ask = data->optimal_ask.load(std::memory_order_relaxed);
        mid = data->mid_price.load(std::memory_order_relaxed);
        ts = data->timestamp.load(std::memory_order_relaxed);
        
        data->ask_updated.store(false, std::memory_order_release);
        data->ask_read_count.fetch_add(1, std::memory_order_relaxed);
        
        return true;
    }
    
    return false;
}

void AtomicTradingDataManager::get_stats(AtomicTradingData* data, // NOT USED FOR NOW
                                       uint64_t& bid_reads, uint64_t& ask_reads, 
                                       uint64_t& writes) {
    if (data) {
        bid_reads = data->bid_read_count.load(std::memory_order_relaxed);
        ask_reads = data->ask_read_count.load(std::memory_order_relaxed);
        writes = data->write_count.load(std::memory_order_relaxed);
    }
}

bool AtomicTradingDataManager::read_order_log_debug(AtomicTradingData* data, std::vector<OrderInfo>& snapshot) {
    if (!data) return false;
    
    // Check update flag with acquire semantics
    if (data->order_log_updated.load(std::memory_order_acquire)) {
    
        size_t count = data->order_log_entries_count.load(std::memory_order_acquire);
        snapshot.clear();
        snapshot.reserve(count);
        
        // Read all order data directly from the array
        for (size_t i = 0; i < count; i++) {
            const OrderLogEntry& src = data->order_log_entries[i];
            OrderInfo dest;
            
            // Reconstruct orderId from is_filled
              
            dest.customOrderId = std::string(src.customOrderId);
            dest.quoteId = std::string(src.quoteId);
            dest.orderId = src.orderId;
            dest.price = src.price;
            dest.midPrice = src.midPrice;
            dest.spread = src.spread;

        dest.createdAt = std::chrono::steady_clock::time_point(std::chrono::milliseconds(src.createdAt));
            dest.createdAtSys = std::chrono::system_clock::time_point(std::chrono::milliseconds(src.createdAtSys));

            dest.is_ask_side = src.is_ask_side;
            
            snapshot.push_back(dest);
        }
        
        // Clear update flag with release semantics
        data->order_log_updated.store(false, std::memory_order_release);
        return true;
    }
    
    return false;
}

void AtomicTradingDataManager::print_order_log_debug(AtomicTradingData* data) { // NOT USED FOR NOW
    std::vector<OrderInfo> snapshot;
    if (!read_order_log_debug(data, snapshot)) {
        std::cout << "No order log data available." << std::endl;
        return;
    }
    
    std::cout << "\n=== ORDER LOG DEBUG SNAPSHOT ===" << std::endl;
    std::cout << "Count: " << snapshot.size() << std::endl;
    
    for (const auto& entry : snapshot) {
        auto duration = entry.createdAt.time_since_epoch();
        auto seconds = std::chrono::duration_cast<std::chrono::seconds>(duration).count();
        
        std::cout << "ID: " << entry.customOrderId
                  << " | QuoteID: " << entry.quoteId
                  << " | Side: " << (entry.is_ask_side ? "ASK" : "BID")
                  << " | Price: " << entry.price
                  << " | Mid: " << entry.midPrice
                  << " | Spread: " << entry.spread
        
                  << " | Time: " << seconds << "s" << std::endl;
    }
    std::cout << "================================\n" << std::endl;
}

// AtomicDouble implementation
AtomicDouble::AtomicDouble(double value) {
    store(value);
}

void AtomicDouble::store(double value, std::memory_order order) {
    uint64_t bits;
    std::memcpy(&bits, &value, sizeof(double));
    this->bits.store(bits, order);
}

double AtomicDouble::load(std::memory_order order) const {
    uint64_t bits = this->bits.load(order);
    double value;
    std::memcpy(&value, &bits, sizeof(double));
    return value;
}

// AtomicTradingData constructor implementation
AtomicTradingData::AtomicTradingData() :
    optimal_bid(0.0),
    optimal_ask(0.0),
    mid_price(0.0),
    timestamp(0),
    bid_updated(false),
    ask_updated(false),
    bid_read_count(0),
    ask_read_count(0),
    write_count(0),
    order_log_updated(false),
    order_log_entries_count(0)
{
    // Initialize current_quote_id
    current_quote_id[0] = '\0';
    
    // Initialize order_log_entries array if needed
    for (auto& entry : order_log_entries) {
        entry.customOrderId[0] = '\0';
        entry.quoteId[0] = '\0';
        entry.price = 0.0;
        entry.midPrice = 0.0;
        entry.spread = 0.0;
        entry.createdAt = 0;
        entry.is_ask_side = false;
        entry.is_filled = false;
    }
}

void AtomicTradingDataManager::write_order_log_debug(AtomicTradingData* data, const std::vector<OrderInfo>& orders) {
    if (!data) return;
    
    // Clear existing entries
    data->order_log_entries_count.store(0, std::memory_order_relaxed);
    
    // Copy new orders to shared memory
    size_t count = std::min(orders.size(), static_cast<size_t>(100));
    for (size_t i = 0; i < count; i++) {
        OrderLogEntry& dest = data->order_log_entries[i];
        const OrderInfo& src = orders[i];
        
   // Copy customOrderId
snprintf(dest.customOrderId, sizeof(dest.customOrderId), "%s", src.customOrderId.c_str());
dest.customOrderId[sizeof(dest.customOrderId) - 1] = '\0';

// Copy quoteId  
snprintf(dest.quoteId, sizeof(dest.quoteId), "%s", src.quoteId.c_str());
dest.quoteId[sizeof(dest.quoteId) - 1] = '\0';

// Copy orderId
snprintf(dest.orderId, sizeof(dest.orderId), "%s", src.orderId.c_str());
dest.orderId[sizeof(dest.orderId) - 1] = '\0';
        
       
        dest.price = src.price;
        dest.midPrice = src.midPrice;
        dest.spread = src.spread;

    dest.createdAt = std::chrono::duration_cast<std::chrono::nanoseconds>(
    src.createdAt.time_since_epoch()).count();

dest.createdAtSys = std::chrono::duration_cast<std::chrono::milliseconds>(
    src.createdAtSys.time_since_epoch()).count();  

        dest.is_ask_side = src.is_ask_side;
        dest.is_filled = !src.orderId.empty(); // Mark as filled if orderId is non-zero
    }
    
    // Set the count and update flag with release semantics
    data->order_log_entries_count.store(count, std::memory_order_release);
    data->order_log_updated.store(true, std::memory_order_release);
    
 
}