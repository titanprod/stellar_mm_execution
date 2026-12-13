#include "OrderSequencer.hpp"
#include <iostream>

OrderSequencer::OrderSequencer() : running_(false) {}

OrderSequencer::~OrderSequencer() {
    stop();
}

void OrderSequencer::enqueue(OrderTask task) {
    bool should_notify = false;
    
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        
        std::cout << "[SEQUENCER] Enqueuing task. Current size: " 
                  << order_queue_.size() << "/" << MAX_QUEUE_SIZE << "\n";

        // If full, drop the oldest task ONLY
        if (order_queue_.size() >= MAX_QUEUE_SIZE) {
            std::cerr << "[SEQUENCER] WARNING: Queue full (" 
                      << MAX_QUEUE_SIZE << "). Dropping ONE oldest task.\n";
            order_queue_.pop();  // ⚠️ ONLY DROP ONE
        }

        order_queue_.push(std::move(task));
        should_notify = true;
    }

    // Wake up processor OUTSIDE the lock
    if (should_notify) {
        cv_.notify_one();
    }
}

void OrderSequencer::start() {
    if (!running_) {
        running_ = true;
        processor_thread_ = std::thread(&OrderSequencer::process_orders, this);
    }
}

void OrderSequencer::stop() {
    if (running_) {
        running_ = false;
        cv_.notify_all();
        if (processor_thread_.joinable()) {
            processor_thread_.join();
        }
    }
}



void OrderSequencer::process_orders() {
    while (running_) {
        OrderTask task;

        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            
            std::cout << "[SEQUENCER] Waiting for tasks. Queue size: " 
                      << order_queue_.size() << ", running: " << running_ << "\n";

            // ⚠️ TIMEOUT ADDED HERE
            bool has_task = cv_.wait_for(lock, std::chrono::seconds(5), [this] { 
                return !order_queue_.empty() || !running_; 
            });

            // ⚠️ TIMEOUT HANDLING
            if (!has_task && order_queue_.empty() && running_) {
                std::cout << "[SEQUENCER] Wake-up timeout (5s), no tasks available. Continuing...\n";
                continue;
            }

            if (!running_) break;

            if (!order_queue_.empty()) {
                task = std::move(order_queue_.front());
                order_queue_.pop();
                
                std::cout << "[SEQUENCER] Processing task. Remaining: "
                          << order_queue_.size() << "\n";
            }
        }  // ⚠️ LOCK RELEASED HERE

        // Execute task WITHOUT holding the lock
        if (task) {
            std::cout << "[SEQUENCER] Executing task START\n";
            try {
                task();
                std::cout << "[SEQUENCER] Executing task COMPLETE\n";
            } catch (const std::exception& e) {
                std::cerr << "[SEQUENCER] Task failed: " << e.what() << "\n";
            }
        }
    }
    std::cout << "[SEQUENCER] Processor thread stopped\n";
}

void OrderSequencer::reset() {
    // First, stop the current processor
    stop();
    
    // Clear the queue
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        while (!order_queue_.empty()) {
            order_queue_.pop();
        }
        std::cout << "[SEQUENCER] Queue cleared. Size: " << order_queue_.size() << "\n";
    }
    
    // Restart the processor thread
    start();
    std::cout << "[SEQUENCER] Reset completed\n";
}