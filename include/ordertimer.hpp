#ifndef ORDER_TIMER_HPP
#define ORDER_TIMER_HPP

#include <chrono>
#include <vector>
#include <mutex>
#include <algorithm>
#include <string>
#include <iomanip>
#include <atomic>
#include <thread>
#include <memory>
#include <deque>
#include "atomic_trading_data.hpp"
#include "websocket_manager.hpp"

class OrderTimer {
public:
    using Duration = std::chrono::milliseconds;
    using TimePoint = std::chrono::steady_clock::time_point;

    OrderTimer();
    ~OrderTimer();
    
    struct OrderRecord {
        Duration duration;
        TimePoint created_at;
        std::chrono::system_clock::time_point created_at_sys;
        std::string side;
        std::string price;
        std::string orderId;
        std::string customOrderId;
        std::string original_id;
        std::string orderIdToCancel;
        std::string execQty;
        std::string totalQty;
        bool success;
        bool is_retry;
        std::string fail_reason;
        std::string timeInForce;
        std::string binance_status;
        const std::string quoteId;
        double mid_price;
        double spread;
        std::chrono::steady_clock::time_point fill_time;
        
    };
    
    void start_batch();
    void start_order();
    void end_order(Duration duration, 
                 TimePoint created_at,
                 std::chrono::system_clock::time_point created_at_sys,
                 const std::string& side, 
                 const std::string& price,
                 const std::string& orderId,
                 const std::string& customOrderId,
                 const std::string& original_id,
                 const std::string& orderIdToCancel,
                 const std::string& execQty,
                 const std::string& totalQty,
                 bool success,
                 bool is_retry,
                 const std::string& fail_reason,
                 const std::string& timeInForce,
                 const std::string& binance_status,
                const std::string& quoteId,
            double mid_price);
    void print_statistics() const;
    void print_individual_times() const;

    // for order infos sending to model
    void set_trading_data(std::shared_ptr<AtomicTradingData> trading_data);
    void start_order_info_sender();
    void stop_order_info_sender();
    std::vector<OrderInfo> get_order_info_snapshot() const;

    void export_individual_times_csv(const std::string& filename) ;
    void export_statistics_csv(const std::string& filename) ;
    void export_operations_analysis_csv(const std::string& filename) ;
    void set_websocket_manager(std::shared_ptr<WebSocketManager> websocket_manager);
    mutable std::mutex mutex_;
    void update_order_status(const std::string& order_id, const std::string& status, const std::string& executed_qty = "");
    
private:
    TimePoint batch_start_;
    std::vector<OrderRecord> order_records_;

    // for order infos sending to model
    std::deque<OrderInfo> order_info_records_;
    mutable std::mutex info_mutex_;
    std::atomic<bool> info_sender_running_{false};
    std::thread info_sender_thread_;
    std::shared_ptr<AtomicTradingData> trading_data_;



     std::string fetch_order_status(const std::string& order_id, const std::string& symbol) const;
    // static size_t WriteCallback(void* contents, size_t size, size_t nmemb, std::string* response);
     std::string generate_signature(const std::string& secret_key, const std::string& query_string) const;
     std::string fetch_executed_quantity(const std::string& order_id, const std::string& symbol) const; 
     std::vector<OrderTimer::OrderRecord> get_updated_order_records() ;


    std::shared_ptr<WebSocketManager> websocket_manager_;
    mutable std::unordered_map<std::string, std::string> order_status_cache_; // Cache for WebSocket updates
 


};

#endif