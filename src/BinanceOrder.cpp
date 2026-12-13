#include "BinanceOrder.hpp"
#include "OrderIdGenerator.hpp"
#include <openssl/hmac.h>
#include <chrono>
#include <boost/beast/http.hpp>
#include <iostream>
#include <nlohmann/json.hpp>
#include <cctype>
#include <iomanip>
#include <sstream>

using namespace boost::beast;

namespace {
    std::string url_encode(const std::string& value) {
        std::ostringstream escaped;
        escaped.fill('0');
        escaped << std::hex;

        for (char c : value) {
            if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.' || c == '~') {
                escaped << c;
            } else {
                escaped << '%' << std::setw(2) << static_cast<int>(static_cast<unsigned char>(c));
            }
        }
        return escaped.str();
    }

    std::string generate_unique_timestamp(const std::string& customOrderId) {
        using namespace std::chrono;
        long long ts = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
        std::size_t h = std::hash<std::string>{}(customOrderId);
        ts += static_cast<long long>(h & 0xF);

        static std::atomic<long long> lastTimestamp{0};
        long long prev = lastTimestamp.load();
        if (ts <= prev) {
            ts = prev + 1;
        }
        lastTimestamp.store(ts);
        return std::to_string(ts);
    }
}

std::string BinanceOrder::hmac_sha256(const std::string& key, const std::string& data) const {
    unsigned char* digest = HMAC(
        EVP_sha256(),
        key.c_str(), static_cast<int>(key.length()),
        reinterpret_cast<const unsigned char*>(data.c_str()),
        static_cast<int>(data.length()),
        nullptr, nullptr
    );
    char mdString[65];
    for (int i = 0; i < 32; ++i) {
        sprintf(&mdString[i * 2], "%02x", digest[i]);
    }
    mdString[64] = '\0';
    return std::string(mdString);
}

std::string BinanceOrder::get_timestamp() {
    using namespace std::chrono;
    return std::to_string(duration_cast<milliseconds>(
        system_clock::now().time_since_epoch()).count());
}

std::string BinanceOrder::generate_signature(const std::string& query) const {
    return hmac_sha256(secret_key_, query);
}

void BinanceOrder::log_request(const http::request<http::string_body>& req) {
    std::cout << "[REQUEST] " << req.method() << " " << req.target() << "\n";
}

BinanceOrder::BinanceOrder(std::shared_ptr<BinanceSession> session,
                           const std::string& api_key,
                           const std::string& secret_key,
                           const std::string& symbol,
                           const std::string& side,
                           const std::string& price,
                           const std::string& quantity,
                           OrderTimer& timer,
                           std::shared_ptr<BinanceSession> retry_session,
                           std::shared_ptr<Strategy> strategy,
                           const std::string& tif,
                           const std::string& quoteId,
                           double mid_price)
    : session_(std::move(session)),
      retry_session_(retry_session),
      api_key_(api_key),
      secret_key_(secret_key),
      symbol_(symbol),
      side_(side),
      price_(price),
      quantity_(quantity),
      timer_(timer),
      tif_(tif),
      strategy_(std::move(strategy)),
      quote_id_(quoteId),
      mid_price_(mid_price) {}

void BinanceOrder::attempt_retry(std::chrono::steady_clock::time_point start_time,
                                 const std::string& fail_reason,
                                 CompletionCallback cb) {
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start_time);
    auto start_time_sys = std::chrono::system_clock::now();
    std::string customOrderId = OrderIdGenerator::generate();

    timer_.end_order(
        duration, start_time, start_time_sys,
        side_, price_, "", customOrderId,
        is_retry_ ? original_custom_id_ : "",
        "", "0", quantity_, false, is_retry_,
        fail_reason, tif_, "RETRY_ATTEMPT", quote_id_, mid_price_
    );

    if (auto retry_session = retry_session_.lock()) {
        if (!retry_session->is_shutting_down() && !is_retry_) {
            std::cout << "[RETRY] Attempting retry (" << fail_reason << ")\n";
            auto retry_order = std::make_shared<BinanceOrder>(
                retry_session, api_key_, secret_key_, symbol_,
                side_, price_, quantity_, timer_,
                nullptr, nullptr, tif_, quote_id_, mid_price_
            );
            retry_order->is_retry_ = true;
            retry_order->original_custom_id_ = customOrderId;

            retry_order->execute([cb, start_time](auto /*retry_duration*/, bool retry_success) {
                auto total_duration = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - start_time);
                if (cb) cb(total_duration, retry_success);
            });
            return;
        }
    }

    if (cb) cb(duration, false);
}

void BinanceOrder::execute(CompletionCallback on_complete) {
    auto self = shared_from_this();
    auto start_time = std::chrono::steady_clock::now();
    auto start_time_sys = std::chrono::system_clock::now();
    std::string customOrderId = OrderIdGenerator::generate();

    if (!is_retry_) {
        original_custom_id_ = customOrderId;
    }

    if (!session_) {
        auto duration = std::chrono::milliseconds(0);
        timer_.end_order(
            duration, start_time, start_time_sys,
            side_, price_, "", customOrderId, "",
            "", "0", quantity_, false, is_retry_,
            "Null session", tif_, "SESSION_ERROR", quote_id_, mid_price_
        );
        if (on_complete) on_complete(duration, false);
        return;
    }

    try {
        std::string timestamp = generate_unique_timestamp(customOrderId);

        std::string query = "newClientOrderId=" + url_encode(customOrderId) +
                            "&price=" + url_encode(price_) +
                            "&quantity=" + url_encode(quantity_) +
                            "&recvWindow=10000" +
                            "&side=" + url_encode(side_) +
                            "&symbol=" + url_encode(symbol_) +
                            "&timeInForce=" + url_encode(tif_) +
                            "&timestamp=" + timestamp +
                            "&type=LIMIT";

        query += "&signature=" + generate_signature(query);
        std::string target = "/api/v3/order?" + query;

        http::request<http::string_body> req{http::verb::post, target, 11};
        req.set(http::field::host, "testnet.binance.vision");
        req.set(http::field::user_agent, BOOST_BEAST_VERSION_STRING);
        req.set("X-MBX-APIKEY", api_key_);
        req.body() = "";
        req.prepare_payload();

        log_request(req);

        session_->send_request(
            std::move(req),
            [self, start_time, start_time_sys, customOrderId, on_complete](http::response<http::string_body> res) {
                auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - start_time);

                bool success = (res.result() == http::status::ok);
                std::string orderId;
                std::string original_id = self->is_retry_ ? self->original_custom_id_ : "";
                std::string execQty = "0";
                std::string fail_reason;
                std::string binance_status = "UNKNOWN";

                try {
                    nlohmann::json response_json = nlohmann::json::parse(res.body());
                    if (success) {
                        success = !response_json.contains("code") || response_json["code"] >= 0;
                        self->order_id_ = response_json.contains("orderId")
                                            ? std::to_string(response_json["orderId"].get<long>())
                                            : "";
                        orderId = self->order_id_;
                        execQty = response_json.contains("executedQty")
                                    ? response_json["executedQty"].get<std::string>()
                                    : "0";
                        if (response_json.contains("status")) {
                            binance_status = response_json["status"].get<std::string>();
                        }
                    }
                    if (!success) {
                        fail_reason = response_json.contains("msg")
                                        ? response_json["msg"].get<std::string>()
                                        : res.body();
                        self->attempt_retry(start_time, fail_reason, on_complete);
                        return;
                    }
                } catch (const std::exception& e) {
                    self->attempt_retry(start_time, std::string("JSON parse error: ") + e.what(), on_complete);
                    return;
                }

                self->timer_.end_order(
                    duration, start_time, start_time_sys,
                    self->side_, self->price_, orderId, customOrderId, original_id,
                    "", execQty, self->quantity_, success, self->is_retry_,
                    fail_reason, self->tif_, binance_status, self->quote_id_, self->mid_price_
                );

                if (on_complete) on_complete(duration, success);
            },
            [self, start_time, on_complete](boost::system::error_code ec) {
                self->attempt_retry(start_time, ec.message(), on_complete);
            }
        );
    } catch (const std::exception& e) {
        attempt_retry(start_time, std::string("Exception: ") + e.what(), on_complete);
    }
}

void BinanceOrder::cancel(const std::string& order_id, CompletionCallback on_complete) {
    auto self = shared_from_this();
    auto start_time = std::chrono::steady_clock::now();
    auto start_time_sys = std::chrono::system_clock::now();
    std::string customOrderId = OrderIdGenerator::generate();

    if (!is_retry_) {
        original_custom_id_ = customOrderId;
    }

    if (!session_ || symbol_.empty()) {
        auto duration = std::chrono::milliseconds(0);
        const char* err_msg = !session_ ? "Null session" : "Symbol not provided";
        const char* err_code = !session_ ? "SESSION_ERROR" : "SYMBOL_ERROR";
        timer_.end_order(
            duration, start_time, start_time_sys,
            "CANCEL", "", "", customOrderId, "",
            order_id, "0", "0", false, is_retry_,
            err_msg, "", err_code, "", 0.0
        );
        if (on_complete) on_complete(duration, false);
        return;
    }

    try {
        std::string timestamp = generate_unique_timestamp(customOrderId);

        std::string query = "newClientOrderId=" + url_encode(customOrderId) +
                            "&orderId=" + url_encode(order_id) +
                            "&recvWindow=10000" +
                            "&symbol=" + url_encode(symbol_) +
                            "&timestamp=" + timestamp;

        query += "&signature=" + generate_signature(query);
        std::string target = "/api/v3/order?" + query;

        http::request<http::string_body> req{http::verb::delete_, target, 11};
        req.set(http::field::host, "testnet.binance.vision");
        req.set(http::field::user_agent, BOOST_BEAST_VERSION_STRING);
        req.set("X-MBX-APIKEY", api_key_);
        req.body() = "";
        req.prepare_payload();

        log_request(req);

        session_->send_request(
            std::move(req),
            [self, start_time, start_time_sys, order_id, customOrderId, on_complete](http::response<http::string_body> res) {
                auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - start_time);

                bool success = (res.result() == http::status::ok);
                std::string execQty = "0";
                std::string fail_reason;
                std::string original_id = self->is_retry_ ? self->original_custom_id_ : "";
                std::string binance_status = "UNKNOWN";

                try {
                    nlohmann::json response_json = nlohmann::json::parse(res.body());
                    if (success) {
                        success = !response_json.contains("code") || response_json["code"] >= 0;
                        execQty = response_json.contains("executedQty")
                                    ? response_json["executedQty"].get<std::string>()
                                    : "0";
                        if (response_json.contains("status")) {
                            binance_status = response_json["status"].get<std::string>();
                        }
                    }

                    if (!success && response_json.contains("msg")) {
                        fail_reason = response_json["msg"].get<std::string>();
                        if (fail_reason.find("Unknown order") != std::string::npos) {
                            std::cout << "[CANCEL] Order already gone: " << order_id << "\n";
                            if (on_complete) on_complete(duration, true);
                            return;
                        }
                    }

                    self->timer_.end_order(
                        duration, start_time, start_time_sys,
                        "CANCEL", "", "", customOrderId, original_id,
                        order_id, execQty, "0", success, self->is_retry_,
                        success ? "" : (response_json.contains("msg")
                                            ? response_json["msg"].get<std::string>()
                                            : res.body()),
                        "", binance_status, "", 0.0
                    );

                    if (!success && !self->is_retry_) {
                        if (auto retry_session = self->retry_session_.lock()) {
                            if (!retry_session->is_shutting_down()) {
                                auto retry_order = std::make_shared<BinanceOrder>(
                                    retry_session, self->api_key_, self->secret_key_, self->symbol_,
                                    "", "", "", self->timer_, nullptr, nullptr, "", "", 0.0
                                );
                                retry_order->is_retry_ = true;
                                retry_order->original_custom_id_ = self->original_custom_id_;
                                retry_order->cancel(order_id, [on_complete, start_time](auto /*retry_duration*/, bool retry_success) {
                                    auto total_duration = std::chrono::duration_cast<std::chrono::milliseconds>(
                                        std::chrono::steady_clock::now() - start_time);
                                    if (on_complete) on_complete(total_duration, retry_success);
                                });
                                return;
                            }
                        }
                    }

                    if (on_complete) on_complete(duration, success);
                } catch (const std::exception& e) {
                    self->timer_.end_order(
                        duration, start_time, start_time_sys,
                        "CANCEL", "", "", customOrderId, original_id,
                        order_id, execQty, "0", false, self->is_retry_,
                        std::string("JSON parse error: ") + e.what(),
                        "", "JSON_ERROR", "", 0.0
                    );
                    if (on_complete) on_complete(duration, false);
                }
            },
            [self, start_time, start_time_sys, order_id, customOrderId, on_complete](boost::system::error_code ec) {
                auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - start_time);

                self->timer_.end_order(
                    duration, start_time, start_time_sys,
                    "CANCEL", "", "", customOrderId,
                    self->is_retry_ ? self->original_custom_id_ : "",
                    order_id, "0", "0", false, self->is_retry_,
                    ec.message(), "", "NETWORK_ERROR", "", 0.0
                );

                if (on_complete) on_complete(duration, false);
            }
        );
    } catch (const std::exception& e) {
        auto duration = std::chrono::milliseconds(0);
        timer_.end_order(
            duration, start_time, start_time_sys,
            "CANCEL", "", "", customOrderId,
            is_retry_ ? original_custom_id_ : "",
            order_id, "0", "0", false, is_retry_,
            std::string("Exception: ") + e.what(),
            "", "EXCEPTION", "", 0.0
        );
        if (on_complete) on_complete(duration, false);
    }
}