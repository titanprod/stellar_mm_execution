#include "websocket_manager.hpp"
#include <boost/asio.hpp>
#include <boost/asio/connect.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/asio/ssl/error.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/beast.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/ssl.hpp>
#include <boost/beast/version.hpp>
#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <chrono>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

namespace beast = boost::beast;
namespace http = beast::http;
namespace net = boost::asio;
namespace ssl = net::ssl;
using tcp = net::ip::tcp;

WebSocketManager::WebSocketManager(net::io_context& ioc, const std::string& api_key)
    : ioc_(ioc),
      strand_(net::make_strand(ioc)),
      ssl_ctx_(ssl::context::tlsv12_client),
      ws_(ioc, ssl_ctx_),
      api_key_(api_key)
{
    ssl_ctx_.set_default_verify_paths();
    ssl_ctx_.set_verify_mode(ssl::verify_peer);
    ssl_ctx_.set_options(
        ssl::context::default_workarounds |
        ssl::context::no_sslv2 |
        ssl::context::no_sslv3 |
        ssl::context::single_dh_use);
}

static size_t WriteCallback(void* contents, size_t size, size_t nmemb, std::string* response) {
    size_t totalSize = size * nmemb;
    response->append((char*)contents, totalSize);
    return totalSize;
}

void WebSocketManager::start() {
    running_ = true;
    connect();
    start_keep_alive();
}

void WebSocketManager::stop() {
    running_ = false;

    if (ws_.is_open()) {
        ws_.async_close(websocket::close_code::normal,
            [self = shared_from_this()](beast::error_code ec) {
                if (ec)
                    std::cerr << "[WebSocket] Close error: " << ec.message() << "\n";
                else
                    std::cout << "[WebSocket] Closed gracefully\n";
            });
    }
}

void WebSocketManager::subscribe_to_order_updates(OrderUpdateCallback callback) {
    order_callback_ = std::move(callback);
}

void WebSocketManager::connect() {
    std::cout << "[WebSocket] === CONNECT START ===\n";
    std::cout << "[WebSocket] Running: " << running_ << "\n";

    if (!running_) {
        std::cout << "[WebSocket] NOT RUNNING - aborting\n";
        return;
    }

    std::cout << "[WebSocket] Getting listen key...\n";
    listen_key_ = get_listen_key();
    if (listen_key_.empty()) {
        std::cout << "[WebSocket] FAILED to get listen key\n";
        return;
    }
    std::cout << "[WebSocket] Got listen key: " << listen_key_ << "\n";

    std::string host = "stream.testnet.binance.vision";
    std::string port = "9443";

    std::cout << "[WebSocket] Starting DNS resolution for " << host << ":" << port << "\n";

    auto resolver = std::make_shared<tcp::resolver>(ioc_);
    resolver->async_resolve(host, port,
        net::bind_executor(strand_, [self = shared_from_this(), host, resolver](beast::error_code ec, tcp::resolver::results_type results) {
            std::cout << "[WebSocket] DNS resolution result: " << (ec ? ec.message() : "SUCCESS") << "\n";
            if (ec) {
                std::cout << "[WebSocket] DNS FAILED: " << ec.message() << "\n";
                return self->on_connect(ec);
            }

            std::cout << "[WebSocket] Attempting TCP connection...\n";
            net::async_connect(beast::get_lowest_layer(self->ws_), results,
                net::bind_executor(self->strand_, [self, host](beast::error_code ec, const tcp::endpoint& /*endpoint*/) {
                    std::cout << "[WebSocket] TCP connection result: " << (ec ? ec.message() : "SUCCESS") << "\n";
                    if (ec) {
                        std::cout << "[WebSocket] TCP FAILED: " << ec.message() << "\n";
                        return self->on_connect(ec);
                    }

                    std::cout << "[WebSocket] Starting SSL handshake...\n";
                    self->ws_.next_layer().async_handshake(ssl::stream_base::client,
                        net::bind_executor(self->strand_, [self, host](beast::error_code ec) {
                            std::cout << "[WebSocket] SSL handshake result: " << (ec ? ec.message() : "SUCCESS") << "\n";
                            if (ec) {
                                std::cout << "[WebSocket] SSL FAILED: " << ec.message() << "\n";
                                return self->on_connect(ec);
                            }

                            std::cout << "[WebSocket] Starting WebSocket handshake...\n";
                            self->ws_.async_handshake(host, "/ws/" + self->listen_key_,
                                net::bind_executor(self->strand_, [self](beast::error_code ec) {
                                    std::cout << "[WebSocket] WebSocket handshake result: " << (ec ? ec.message() : "SUCCESS") << "\n";
                                    if (!ec) {
                                        std::cout << "[WebSocket] TCP connected, WebSocket ready\n";
                                        self->read();
                                    } else {
                                        self->on_connect(ec);
                                    }
                                }));
                        }));
                }));
        }));
    std::cout << "[WebSocket] === CONNECT ASYNC STARTED ===\n";
}

void WebSocketManager::on_connect(beast::error_code ec) {
    if (ec) {
        std::cerr << "[WebSocket] Connect error: " << ec.message() << "\n";
        if (running_) {
            net::post(ioc_, [self = shared_from_this()]() {
                net::steady_timer timer(self->ioc_, std::chrono::seconds(5));
                timer.async_wait([self](beast::error_code) { self->connect(); });
            });
        }
        return;
    }
}

void WebSocketManager::read() {
    if (!running_) return;

    ws_.async_read(buffer_,
        [self = shared_from_this()](beast::error_code ec, std::size_t bytes_transferred) {
            self->on_read(ec, bytes_transferred);
        });
}

void WebSocketManager::on_read(beast::error_code ec, std::size_t bytes_transferred) {
    if (ec) {
        std::cerr << "[WebSocket] Read error: " << ec.message() << "\n";
        if (running_) connect();
        return;
    }

    std::string message = beast::buffers_to_string(buffer_.data());
    buffer_.consume(buffer_.size());

    handle_message(message);
    read();
}

void WebSocketManager::handle_message(const std::string& message) {
    if (raw_message_handler_) {
        raw_message_handler_(message);
    }

    try {
        auto json = nlohmann::json::parse(message);

        if (json.contains("e") && json["e"] == "executionReport") {
            std::string order_id = std::to_string(json["i"].get<long>());
            std::string status = json["X"].get<std::string>();

            if (order_callback_) {
                std::string executed_qty = json.contains("z") ? json["z"].get<std::string>() : "0";
                order_callback_(order_id, status, executed_qty);
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "[WebSocket] Message parse error: " << e.what() << "\n";
    }
}

void WebSocketManager::set_raw_message_callback(RawMessageCallback callback) {
    raw_message_callback_ = std::move(callback);
}

std::string WebSocketManager::get_listen_key() {
    CURL* curl;
    CURLcode res;
    std::string response;

    curl = curl_easy_init();
    if (!curl) {
        std::cerr << "[WebSocket] Failed to initialize CURL for listen key\n";
        return "";
    }

    try {
        std::string url = "https://testnet.binance.vision/api/v3/userDataStream";

        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, "");
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);

        struct curl_slist* headers = NULL;
        headers = curl_slist_append(headers, ("X-MBX-APIKEY: " + api_key_).c_str());
        headers = curl_slist_append(headers, "Content-Type: application/x-www-form-urlencoded");
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);

        curl_easy_setopt(curl, CURLOPT_USERAGENT, "libcurl/1.0");
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 5L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);

        res = curl_easy_perform(curl);

        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);

        if (res != CURLE_OK) {
            std::cerr << "[WebSocket] CURL error getting listen key: " << curl_easy_strerror(res) << "\n";
            return "";
        }

        std::cout << "[WebSocket] Listen key response: " << response << "\n";

        nlohmann::json response_json = nlohmann::json::parse(response);

        if (response_json.contains("listenKey")) {
            std::string listen_key = response_json["listenKey"];
            std::cout << "[WebSocket] Got listen key: " << listen_key << "\n";
            return listen_key;
        } else if (response_json.contains("code")) {
            std::cerr << "[WebSocket] API error getting listen key: " << response_json["msg"] << "\n";
        }

    } catch (const std::exception& e) {
        std::cerr << "[WebSocket] Exception getting listen key: " << e.what() << "\n";
    }

    return "";
}

void WebSocketManager::keep_alive_listen_key() {
    if (listen_key_.empty()) return;

    CURL* curl;
    CURLcode res;

    curl = curl_easy_init();
    if (!curl) return;

    std::string url = "https://testnet.binance.vision/api/v3/userDataStream?listenKey=" + listen_key_;

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "PUT");

    struct curl_slist* headers = NULL;
    headers = curl_slist_append(headers, ("X-MBX-APIKEY: " + api_key_).c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);

    curl_easy_setopt(curl, CURLOPT_USERAGENT, "libcurl/1.0");
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);

    res = curl_easy_perform(curl);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res == CURLE_OK) {
        std::cout << "[WebSocket] Listen key kept alive\n";
    }
}

void WebSocketManager::start_keep_alive() {
    std::thread([this]() {
        while (running_) {
            std::this_thread::sleep_for(std::chrono::minutes(15));
            keep_alive_listen_key();
        }
    }).detach();
}
