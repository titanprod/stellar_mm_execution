#ifndef ORDER_SEQUENCER_HPP
#define ORDER_SEQUENCER_HPP

#include <functional>
#include <queue>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <atomic>
#include <iostream>

class OrderSequencer {
public:
    using OrderTask = std::function<void()>;
    
    OrderSequencer();
    ~OrderSequencer();
    
    void enqueue(OrderTask task);
    void start();
    void stop();


     void reset(); 


    // For congestion queue management
    static const size_t MAX_QUEUE_SIZE = 6;  // Reasonable limit
    static const size_t CONGESTION_THRESHOLD = 4;  // Warning level
    
    bool is_congested() const {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        return order_queue_.size() > MAX_QUEUE_SIZE;
    }
    
    size_t queue_size() const {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        return order_queue_.size();
    }

 
   
    
private:
    void process_orders();
    
    std::queue<OrderTask> order_queue_;
    mutable std::mutex queue_mutex_;
    std::condition_variable cv_;
    std::atomic<bool> running_{false};
    std::thread processor_thread_;
};

#endif