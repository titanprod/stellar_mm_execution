#ifndef WEBSOCKET_MANAGER_HPP
#define WEBSOCKET_MANAGER_HPP


#include <boost/beast/ssl.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/beast/websocket/ssl.hpp>
#include <boost/asio.hpp>
#include <nlohmann/json.hpp>
#include <functional>
#include <string>
#include <unordered_map>


namespace beast = boost::beast;
namespace websocket = beast::websocket;
namespace net = boost::asio;
namespace http = beast::http;
namespace ssl = net::ssl;

using tcp = net::ip::tcp;

class WebSocketManager : public std::enable_shared_from_this<WebSocketManager> {
public:
    using OrderUpdateCallback = std::function<void(const std::string& order_id, const std::string& status, const std::string& executed_qty)>;
    
    //for position
    using RawMessageCallback = std::function<void(const std::string& message)>; 
    
       WebSocketManager(net::io_context& ioc, const std::string& api_key);
    
    void start();
    void stop();
    void subscribe_to_order_updates(OrderUpdateCallback callback);
    //position
    void set_raw_message_callback(RawMessageCallback callback);
    std::string get_listen_key();
    void keep_alive_listen_key();
    void start_keep_alive();
        //for position limit manager
    std::function<void(const std::string&)> raw_message_handler_;
    void set_raw_message_handler(std::function<void(const std::string&)> handler) {
    raw_message_handler_ = std::move(handler);
}
    
private:
    void connect();
    void on_connect(beast::error_code ec);
    void read();
    void on_read(beast::error_code ec, std::size_t bytes_transferred);
    void handle_message(const std::string& message);
  
    ssl::context ssl_ctx_; 
    net::io_context& ioc_;
    beast::websocket::stream<beast::ssl_stream<tcp::socket>> ws_;  
    std::string api_key_;
    std::string listen_key_;
    OrderUpdateCallback order_callback_;
    RawMessageCallback raw_message_callback_;  
    beast::flat_buffer buffer_;
    bool running_ = true;

    std::string host_ = "stream.testnet.binance.vision";  // ADD THIS
    net::strand<net::io_context::executor_type> strand_;  


};

#endif