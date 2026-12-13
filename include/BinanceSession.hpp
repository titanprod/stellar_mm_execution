#ifndef BINANCE_SESSION_HPP
#define BINANCE_SESSION_HPP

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
#include <chrono>
#include <functional>
#include <iostream>
#include <memory>
#include <nlohmann/json.hpp>
#include <openssl/hmac.h>
#include <string>
#include <deque>
#include <tuple> 

namespace net = boost::asio;
namespace ssl = net::ssl;
namespace beast = boost::beast;
namespace http = beast::http;

class BinanceSession : public std::enable_shared_from_this<BinanceSession> {
public:
    BinanceSession(net::io_context& ioc, ssl::context& ctx);
    ~BinanceSession();

    bool is_shutting_down() const { return shutting_down_; }


    auto get_executor() { return strand_; }

    void connect_and_handshake(
        std::function<void()> on_connected,
        std::function<void(boost::system::error_code)> on_error
        );
    
    void send_request(
        http::request<http::string_body> req,
        std::function<void(http::response<http::string_body>)> on_response,
        std::function<void(boost::system::error_code)> on_error);

    void shutdown();

private:
    void on_resolve(boost::system::error_code ec, net::ip::tcp::resolver::results_type results);
    void on_connect(boost::system::error_code ec, const net::ip::tcp::endpoint& endpoint);
    //void on_handshake(boost::system::error_code ec);
    void process_next_request();
    void on_write(boost::system::error_code ec, std::size_t bytes_transferred);
    void on_read(boost::system::error_code ec, std::size_t bytes_transferred);
    void on_error(boost::system::error_code ec);

    int reconnect_attempts_{0};
    const int max_reconnect_attempts_{5};
    const std::chrono::milliseconds reconnect_delay_{2000};
    std::unique_ptr<boost::asio::steady_timer> reconnect_timer_;
    bool reconnecting_{false};

   

     

     

    net::ip::tcp::resolver resolver_;
    beast::ssl_stream<beast::tcp_stream> stream_;
    net::strand<net::io_context::executor_type> strand_;

    std::mutex queue_mutex_;  
    
    beast::flat_buffer buffer_;
    http::response<http::string_body> res_;
    
     // Corrected deque declaration:
    std::deque<std::tuple<
        boost::beast::http::request<boost::beast::http::string_body>,
        std::function<void(boost::beast::http::response<boost::beast::http::string_body>)>,
        std::function<void(boost::system::error_code)>
    >> request_queue_;  // Fixed: Removed extra '>' and properly closed the tupl
    
    std::atomic<bool> request_in_progress_{false};
    std::atomic<bool> shutting_down_{false};
    
    std::function<void()> on_connected_;
    std::function<void(boost::system::error_code)> on_error_;
};

#endif