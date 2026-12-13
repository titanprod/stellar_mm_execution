#include "BinanceSession.hpp"
#include <iostream>
#include <chrono>
#include <thread>

namespace beast = boost::beast;
namespace http = beast::http;
namespace net = boost::asio;
namespace ssl = net::ssl;
using tcp = net::ip::tcp;

BinanceSession::BinanceSession(net::io_context& ioc, ssl::context& ctx)
    : resolver_(net::make_strand(ioc)),
      stream_(net::make_strand(ioc), ctx),
      strand_(net::make_strand(ioc))
{
}

BinanceSession::~BinanceSession() {
    shutting_down_ = true;
    net::post(strand_, [this]() {
        request_queue_.clear();
        request_in_progress_ = false;
        if (beast::get_lowest_layer(stream_).socket().is_open()) {
            stream_.async_shutdown([this](boost::system::error_code ec) {
                if (ec && ec != boost::system::errc::not_connected &&
                    ec != ssl::error::stream_truncated) {
                    std::cerr << "SSL shutdown error: " << ec.message() << "\n";
                }
                beast::get_lowest_layer(stream_).socket().close();
            });
        }
    });
}

void BinanceSession::shutdown() {
    shutting_down_ = true;
    auto self = shared_from_this();
    net::post(strand_, [self]() {
        self->request_queue_.clear();
        self->request_in_progress_ = false;

        if (beast::get_lowest_layer(self->stream_).socket().is_open()) {
            self->stream_.async_shutdown([self](boost::system::error_code ec) {
                if (ec && ec != boost::system::errc::not_connected &&
                    ec != ssl::error::stream_truncated) {
                    std::cerr << "SSL shutdown error: " << ec.message() << "\n";
                }
                beast::get_lowest_layer(self->stream_).socket().close();
            });
        }
    });
}

void BinanceSession::connect_and_handshake(
    std::function<void()> on_connected,
    std::function<void(boost::system::error_code)> on_error)
{
    if (shutting_down_) return;

    on_connected_ = std::move(on_connected);
    on_error_ = std::move(on_error);

    auto self = shared_from_this();
    resolver_.async_resolve("testnet.binance.vision", "443",
        net::bind_executor(strand_, [self](boost::system::error_code ec, tcp::resolver::results_type results) {
            if (self->shutting_down_) return;
            if (ec) return self->on_error(ec);
            self->on_resolve(ec, results);
        }));
}

void BinanceSession::on_error(boost::system::error_code ec) {
    if (shutting_down_) return;

    std::cerr << "[SESSION ERROR] " << ec.message() << "\n";
    if (on_error_) {
        on_error_(ec);
    }
}

void BinanceSession::on_resolve(boost::system::error_code ec,
                                tcp::resolver::results_type results)
{
    if (shutting_down_) return;
    if (ec) {
        std::cerr << "[RESOLVE ERROR] " << ec.message() << "\n";
        return on_error(ec);
    }

    auto self = shared_from_this();
    beast::get_lowest_layer(stream_).async_connect(results,
        net::bind_executor(strand_, [self](boost::system::error_code ec, const tcp::endpoint& endpoint) {
            if (self->shutting_down_) return;
            if (ec) return self->on_error(ec);
            self->on_connect(ec, endpoint);
        }));
}

void BinanceSession::on_connect(boost::system::error_code ec, const tcp::endpoint& endpoint)
{
    if (shutting_down_) return;
    if (ec) return on_error(ec);

    if (!SSL_set_tlsext_host_name(stream_.native_handle(), "testnet.binance.vision")) {
        ec = beast::error_code(static_cast<int>(::ERR_get_error()),
                               net::error::get_ssl_category());
        return on_error(ec);
    }

    auto self = shared_from_this();
    stream_.async_handshake(ssl::stream_base::client,
        net::bind_executor(strand_, [self](boost::system::error_code ec) {
            if (self->shutting_down_) return;
            if (ec) return self->on_error(ec);
            if (self->on_connected_) self->on_connected_();
        }));
}

void BinanceSession::send_request(
    http::request<http::string_body> req,
    std::function<void(http::response<http::string_body>)> on_response,
    std::function<void(boost::system::error_code)> on_error)
{
    if (shutting_down_) return;

    auto self = shared_from_this();
    net::post(strand_, [self, req = std::move(req),
                       on_response = std::move(on_response),
                       on_error = std::move(on_error)]() mutable {
        if (self->shutting_down_) return;

        self->request_queue_.emplace_back(
            std::move(req),
            std::move(on_response),
            std::move(on_error)
        );

        if (!self->request_in_progress_) {
            self->process_next_request();
        }
    });
}

void BinanceSession::process_next_request()
{
    if (shutting_down_ || request_queue_.empty()) {
        request_in_progress_ = false;
        return;
    }

    request_in_progress_ = true;
    auto& front = request_queue_.front();
    auto& req = std::get<0>(front);

    auto self = shared_from_this();
    http::async_write(stream_, req,
        net::bind_executor(strand_, [self](boost::system::error_code ec, std::size_t bytes_transferred) {
            if (self->shutting_down_) return;
            if (ec) return self->on_error(ec);
            self->on_write(ec, bytes_transferred);
        }));
}

void BinanceSession::on_write(boost::system::error_code ec, std::size_t bytes_transferred)
{
    if (shutting_down_) return;
    if (ec) return on_error(ec);

    auto self = shared_from_this();
    http::async_read(stream_, buffer_, res_,
        net::bind_executor(strand_, [self](boost::system::error_code ec, std::size_t bytes_transferred) {
            if (self->shutting_down_) return;
            if (ec) return self->on_error(ec);
            self->on_read(ec, bytes_transferred);
        }));
}

void BinanceSession::on_read(boost::system::error_code ec, std::size_t bytes_transferred)
{
    if (shutting_down_) return;
    if (ec) return on_error(ec);

    if (!request_queue_.empty()) {
        auto on_response = std::get<1>(request_queue_.front());
        request_queue_.pop_front();

        process_next_request();

        if (on_response) {
            on_response(std::move(res_));
        }
    } else {
        process_next_request();
    }
}