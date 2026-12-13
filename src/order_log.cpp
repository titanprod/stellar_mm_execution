#include "order_log.hpp"
#include <iostream>

void OrderLog::add_order(const std::string& customOrderId, const std::string& quoteId, 
                        double price, double midPrice, bool is_ask_side, double spread) {

    auto now_steady = std::chrono::steady_clock::now();
    auto now_sys = std::chrono::system_clock::now();

    std::lock_guard<std::mutex> lock(m_mutex);
    m_orders.emplace(customOrderId, OrderInfo{
        0, // orderId not known yet
        customOrderId,
        quoteId,
        price,
        midPrice,
        now_steady,
        now_sys, 
        is_ask_side,
        spread
    });
}

void OrderLog::mark_order_filled(uint64_t orderId, const std::string& customOrderId) {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_orders.find(customOrderId);
    if (it != m_orders.end()) {
        it->second.orderId = orderId;
    }
}

std::vector<OrderInfo> OrderLog::get_snapshot_and_cleanup() {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<OrderInfo> snapshot;
    snapshot.reserve(m_orders.size());
    
    for (const auto& [key, value] : m_orders) {
        snapshot.push_back(value);
    }
    m_orders.clear();
    return snapshot;
}