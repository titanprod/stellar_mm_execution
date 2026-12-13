#include "BinanceSession.hpp"
#include "BinanceOrder.hpp"
#include "ordertimer.hpp"
#include "Strategy.hpp"
#include "atomic_trading_data.hpp"
#include "global_declarations_2.hpp"
#include "position_limit_manager.hpp"
#include "stellar_tx_logger.hpp"
#include <boost/asio.hpp>
#include <memory>
#include <iostream>
#include <vector>
#include <thread>
#include <csignal>
#include <chrono>

namespace net = boost::asio;
namespace ssl = net::ssl;

std::shared_ptr<StellarTxLogger> g_shared_tx_logger = std::make_shared<StellarTxLogger>();

void signal_handler(int /*signal*/) {
    g_shutdown_requested.store(true);
    std::cout << "\n[SHUTDOWN] Signal received, stopping...\n";
}

int main() {
    std::cout << "=== LGN EXECUTION PROGRAM START (STELLAR XLM/USDC) ===\n";

    const std::string API_KEY = "hyDGVZTKh3BYzLBrW7rwLbBJJD8kSck2BYnZ0lol9id1PPwLA5oqquF4UUqYHPmS";
    const std::string SECRET_KEY = "3FK38LZuhT8j2wBBLZTMQx4VXiBz1M3iiVTXBSaX4zUkwAi1uEFkaglsFlan3wyJ";
    const std::string TRADING_SYMBOL = "XLMUSDC";

    const std::string HORIZON_TESTNET_URL = "https://horizon-testnet.stellar.org";
    const std::string STELLAR_PUBLIC_KEY = "GCCZV7T3DPRNW3HTTM6OCVTAUMJ4BASKQWSXECRRTZKJDFTJJVEZTFU3";
    const std::string STELLAR_SECRET_KEY = "SDOJQXQRC4DQAFYRJY6JGTQYR2EL434HN3K3H2V5DPUSUFGRID22N7PE";
    const std::string USDC_TESTNET_ISSUER = "GBBD47IF6LWK7P7MDEVSCWR7DPUWV3NY3DTQEVFL4NAT4AQH3ZLLFLA5";

    (void)STELLAR_SECRET_KEY;

    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    // 1. Open shared memory for atomic spread reception
    AtomicTradingData* raw_trading_data = AtomicTradingDataManager::create_or_open("trading_data");
    if (!raw_trading_data) {
        std::cerr << "Failed to open trading data shared memory\n";
        return 1;
    }

    std::shared_ptr<AtomicTradingData> trading_data(raw_trading_data, [](AtomicTradingData* ptr) {
        if (ptr) AtomicTradingDataManager::close(ptr);
    });

    // 2. Initialize OrderTimer
    OrderTimer timer;
    timer.start_batch();
    timer.set_trading_data(trading_data);
    timer.start_order_info_sender();

    // 3. Setup Boost ASIO IO contexts & SSL
    net::io_context order_ioc;
    net::io_context retry_ioc;

    ssl::context ssl_ctx{ssl::context::tlsv12_client};
    ssl_ctx.set_default_verify_paths();

    auto order_work = net::make_work_guard(order_ioc);
    auto retry_work = net::make_work_guard(retry_ioc);

    std::vector<std::shared_ptr<BinanceSession>> sessions;
    sessions.push_back(std::make_shared<BinanceSession>(order_ioc, ssl_ctx));
    auto retry_session = std::make_shared<BinanceSession>(retry_ioc, ssl_ctx);

    std::thread order_thread([&order_ioc]() { order_ioc.run(); });
    std::thread retry_thread([&retry_ioc]() { retry_ioc.run(); });

    // 4. Initialize Stellar XLM/USDC PositionLimitManager & LGN Strategy
    auto position_manager = PositionLimitManager::create(
        HORIZON_TESTNET_URL,
        STELLAR_PUBLIC_KEY,
        USDC_TESTNET_ISSUER,
        "XLM",
        "USDC"
    );

    auto lgn_strategy = Strategy::create(
        sessions,
        timer,
        API_KEY,
        SECRET_KEY,
        TRADING_SYMBOL,
        nullptr,
        retry_session,
        trading_data,
        position_manager
    );

    // 5. Connect HTTP sessions
    sessions[0]->connect_and_handshake(
        []() {
            std::cout << "[SESSION] Primary session connected\n";
        },
        [&](auto ec) {
            std::cerr << "[SESSION] Connection error: " << ec.message() << "\n";
            if (ec == boost::beast::http::error::end_of_stream) {
                g_shared_tx_logger->export_single_csv();
                std::exit(100);
            }
        }
    );

    retry_session->connect_and_handshake(
        []() { std::cout << "[SESSION] Retry session connected\n"; },
        [](auto ec) { std::cerr << "[SESSION] Retry session error: " << ec.message() << "\n"; }
    );

    position_manager->start();

    // 6. Run LGN execution loop (peek atomics without clearing updated flags)
    std::thread lgn_thread([&]() {
        auto start_time = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - start_time < std::chrono::hours(72)
               && !g_shutdown_requested.load()) {
            double bid = trading_data->optimal_bid.load(std::memory_order_acquire);
            double ask = trading_data->optimal_ask.load(std::memory_order_acquire);
            double mid = trading_data->mid_price.load(std::memory_order_acquire);

            if (mid > 0.0) {
                position_manager->update_mark_price(mid);
            }

            if (bid <= 0.0 || ask <= 0.0) {
                std::cout << "[LGN WAIT] Waiting for valid shared-memory spread (bid="
                          << bid << ", ask=" << ask << ", mid=" << mid << ")\n";
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                continue;
            }

            lgn_strategy->execute_lgn();
            if (g_shutdown_requested.load()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    });

    if (lgn_thread.joinable()) {
        lgn_thread.join();
    }

    // 7. Single unified shutdown + single transaction CSV export
    if (position_manager) {
        std::cout << "[SHUTDOWN] Stopping position manager...\n";
        position_manager->stop();
    }

    lgn_strategy->stop_sequencer();
    lgn_strategy->start_cleanup_cancellation();
    if (lgn_strategy->cleanup_cancellation_thread_.joinable()) {
        lgn_strategy->cleanup_cancellation_thread_.join();
    }

    timer.stop_order_info_sender();

    for (auto& s : sessions) s->shutdown();
    retry_session->shutdown();

    order_work.reset();
    retry_work.reset();
    order_ioc.stop();
    retry_ioc.stop();

    if (order_thread.joinable()) order_thread.join();
    if (retry_thread.joinable()) retry_thread.join();

    g_shared_tx_logger->export_single_csv();

    std::cout << "=== LGN EXECUTION PROGRAM COMPLETE ===\n";
    return 0;
}