#ifndef BINANCE_ORDER_HPP
#define BINANCE_ORDER_HPP

#include "BinanceSession.hpp"
#include "ordertimer.hpp"
#include "TimeInForce.hpp"
#include <memory>
#include <functional>
#include <string>
#include <chrono>


class Strategy;

class BinanceOrder : public std::enable_shared_from_this<BinanceOrder> {
public:
    using CompletionCallback = std::function<void(std::chrono::milliseconds, bool)>;

    BinanceOrder(std::shared_ptr<BinanceSession> session,
                const std::string& api_key,
                const std::string& secret_key,
                const std::string& symbol,
                const std::string& side,
                const std::string& price,
                const std::string& quantity,
                OrderTimer& timer,
                std::shared_ptr<BinanceSession> retry_session = nullptr,
                 std::shared_ptr<Strategy> strategy = nullptr,
                 const std::string& tif = TimeInForce::GTC,
                 const std::string& quoteId = "",
                 double mid_price = 0.0
            );

    void execute(CompletionCallback on_complete = nullptr);
    void cancel(const std::string& order_id, CompletionCallback on_complete = nullptr);
   
    const std::string& get_side() const { return side_; }
    const std::string& get_price() const { return price_; }
    const std::string& get_order_id() const { return order_id_; }
    
    
    static std::string get_timestamp();
    std::string generate_signature(const std::string& query) const;
    static void log_request(const http::request<http::string_body>& req);

private:
    std::shared_ptr<BinanceSession> session_;
    std::weak_ptr<BinanceSession> retry_session_;
    std::string api_key_;
    std::string secret_key_;
    std::string symbol_;
    std::string side_;
    std::string price_;
    std::string quantity_;
    std::string order_id_;
    OrderTimer& timer_;
    std::string original_custom_id_;
    bool is_retry_ = false;
    std::string tif_;
    double mid_price_;

    std::weak_ptr<Strategy> strategy_;

    std::string quote_id_;

    

    void attempt_retry(std::chrono::steady_clock::time_point start_time,
                     const std::string& fail_reason,
                     CompletionCallback cb);

    std::string hmac_sha256(const std::string& key, const std::string& data) const;


    

    
};

#endif 