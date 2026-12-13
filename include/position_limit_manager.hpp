#ifndef POSITION_LIMIT_MANAGER_HPP
#define POSITION_LIMIT_MANAGER_HPP

#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <mutex>
#include <chrono>
#include <iostream>
#include <unordered_map>
#include <nlohmann/json.hpp>

class PositionLimitManager : public std::enable_shared_from_this<PositionLimitManager> {
public:
    static std::shared_ptr<PositionLimitManager> create(
        const std::string& horizon_url,
        const std::string& account_id,
        const std::string& usdc_issuer,
        const std::string& base_asset = "XLM",
        const std::string& quote_asset = "USDC");

    ~PositionLimitManager();

    void start();
    void stop();

    double get_current_position() const;
    double get_valuation_asset_position() const { return valuation_asset_position_.load(); }
    double get_position_value() const;
    double get_unrealized_pnl() const;
    double get_position_limit_plus() const;
    double get_position_limit_minus() const;

    double get_initial_trading_position() const { return initial_trading_asset_position_; }
    double get_initial_valuation_position() const { return initial_valuation_asset_position_; }
    double get_alpha_limit() const { return alpha_limit_.load(); }
    double get_initial_price() const;
    double get_current_price() const;

    void set_alpha_limit(double alpha);
    bool check_alpha_breach() const;
    double get_rebalancing_quantity() const;
    double calculate_mm_valuation() const;

    void set_position_limits(double limit_plus, double limit_minus);
    void update_mark_price(double price);
    void export_pnl_report_csv(const std::string& filename) const;

private:
    PositionLimitManager(
        const std::string& horizon_url,
        const std::string& account_id,
        const std::string& usdc_issuer,
        const std::string& base_asset,
        const std::string& quote_asset);

    bool fetch_account_balances(double& xlm_balance, double& usdc_balance);
    void poll_loop();
    void calculate_position_value();
    double calculate_flat_trade_impact() const;
    void display_position_info() const;

    std::string horizon_url_;
    std::string account_id_;
    std::string usdc_issuer_;
    std::string base_asset_;
    std::string quote_asset_;

    std::atomic<double> current_position_{0.0};
    std::atomic<double> valuation_asset_position_{0.0};
    std::atomic<double> position_value_{0.0};
    std::atomic<double> unrealized_pnl_{0.0};
    std::atomic<double> position_limit_plus_{4000.0};
    std::atomic<double> position_limit_minus_{-4000.0};
    std::atomic<double> current_price_{0.0};
    std::atomic<double> alpha_limit_{0.50};

    double initial_trading_asset_position_{0.0};
    double initial_valuation_asset_position_{0.0};
    double initial_price_{0.0};

    std::atomic<bool> running_{false};
    std::atomic<bool> data_initialized_{false};
    std::thread monitor_thread_;
    mutable std::mutex data_mutex_;
    std::unordered_map<std::string, double> balances_;
};

#endif // POSITION_LIMIT_MANAGER_HPP