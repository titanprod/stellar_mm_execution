#ifndef STRATEGY_HPP
#define STRATEGY_HPP

#include "BinanceSession.hpp"
#include "BinanceOrder.hpp"
#include "ordertimer.hpp"
#include "TimeInForce.hpp"
#include "atomic_trading_data.hpp"
#include "OrderSequencer.hpp"
#include "websocket_manager.hpp"
#include "position_limit_manager.hpp"
#include <memory>
#include <functional>
#include <string>
#include <vector>
#include <deque>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <condition_variable>

class Strategy : public std::enable_shared_from_this<Strategy> {
public:
    using CompletionCallback = std::function<void()>;

    static std::shared_ptr<Strategy> create(
        std::vector<std::shared_ptr<BinanceSession>> sessions,
        OrderTimer& timer,
        const std::string& api_key,
        const std::string& secret_key,
        const std::string& symbol,
        CompletionCallback on_complete,
        std::shared_ptr<BinanceSession> retry_session,
        std::shared_ptr<AtomicTradingData> trading_data,
        std::shared_ptr<PositionLimitManager> position_manager = nullptr
    );

    void execute_lgn();
    void create_order_lgn(int index, const std::string& side, double price,
                          double mid_price, const std::string& tif,
                          const std::string& quoteId);

    void on_websocket_order_update(const std::string& order_id, const std::string& status);
    void set_on_complete(CompletionCallback cb);

    void stop_sequencer();
    void start_cleanup_cancellation();
    void cancel_all_pending_orders();
    void cancel_order_immediately(const std::string& order_id);

    void on_sessions_disconnected();
    void on_sessions_reconnected();
    void wait_for_sessions();

    std::atomic<bool> cleaning_cancel_complete_{false};
    std::thread cleanup_cancellation_thread_;

private:
    Strategy(
        std::vector<std::shared_ptr<BinanceSession>> sessions,
        OrderTimer& timer,
        const std::string& api_key,
        const std::string& secret_key,
        const std::string& symbol,
        CompletionCallback on_complete,
        std::shared_ptr<BinanceSession> retry_session,
        std::shared_ptr<AtomicTradingData> trading_data,
        std::shared_ptr<PositionLimitManager> position_manager
    );

    void cancel_orders_async(const std::vector<std::string>& order_ids);
    void execute_alpha_rebalance(double quantity);
    double format_price(double price) const;
    std::string generate_hmac_signature(const std::string& key, const std::string& data) const;

    std::vector<std::shared_ptr<BinanceSession>> sessions_;
    OrderTimer& timer_;
    std::string api_key_;
    std::string secret_key_;
    std::string symbol_;
    CompletionCallback on_complete_;
    std::shared_ptr<BinanceSession> retry_creation_session_;
    std::shared_ptr<BinanceSession> retry_cancellation_session_;
    std::shared_ptr<AtomicTradingData> trading_data_;
    std::shared_ptr<PositionLimitManager> position_manager_;

    OrderSequencer order_sequencer_;

    std::mutex order_mutex_;
    std::deque<std::string> recent_order_ids_;

    std::atomic<bool> shutdown_{false};
    std::atomic<bool> sessions_connected_{false};
    std::mutex session_state_mutex_;
    std::condition_variable session_state_cv_;

    // LGN strategy state
    std::atomic<bool> lgn_running_{false};
    std::atomic<bool> lgn_order1_filled_{false};
    std::atomic<bool> lgn_order2_filled_{false};
    std::atomic<bool> lgn_cancellation_scheduled_{false};
    std::chrono::steady_clock::time_point lgn_order1_fill_time_;
    std::chrono::steady_clock::time_point lgn_order2_fill_time_;
    std::string lgn_current_order1_id_;
    std::string lgn_current_order2_id_;
    std::mutex lgn_mutex_;

    // Post-fill price adjustment tracking
    std::string last_executed_order_side_;
    double last_executed_price_ = 0.0;
    bool adjustment_applied_ = false;
};

#endif // STRATEGY_HPP