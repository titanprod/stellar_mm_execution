#pragma once

#include <unordered_map>
#include <string>
#include <chrono>
#include <mutex>
#include <vector>

struct OrderInfo {
    std::string  orderId;  // MUST be first field in both programs
    std::string customOrderId;
    std::string quoteId;
    double price;
    double midPrice;
    std::chrono::steady_clock::time_point createdAt;
    std::chrono::system_clock::time_point createdAtSys;
    bool is_ask_side;
    double spread;
};

class OrderLog {
public:
    void add_order(const std::string& customOrderId, const std::string& quoteId, 
                   double price, double midPrice, bool is_ask_side, double spread);
    void mark_order_filled(uint64_t orderId, const std::string& customOrderId);
    std::vector<OrderInfo> get_snapshot_and_cleanup();

private:
    std::unordered_map<std::string, OrderInfo> m_orders;
    std::mutex m_mutex;
};