#include "position_limit_manager.hpp"
#include <curl/curl.h>
#include <fstream>
#include <iomanip>
#include <cmath>

namespace {
    size_t WriteCallback(void* contents, size_t size, size_t nmemb, std::string* response) {
        size_t totalSize = size * nmemb;
        response->append(static_cast<char*>(contents), totalSize);
        return totalSize;
    }
}

std::shared_ptr<PositionLimitManager> PositionLimitManager::create(
    const std::string& horizon_url,
    const std::string& account_id,
    const std::string& usdc_issuer,
    const std::string& base_asset,
    const std::string& quote_asset)
{
    return std::shared_ptr<PositionLimitManager>(new PositionLimitManager(
        horizon_url, account_id, usdc_issuer, base_asset, quote_asset
    ));
}

PositionLimitManager::PositionLimitManager(
    const std::string& horizon_url,
    const std::string& account_id,
    const std::string& usdc_issuer,
    const std::string& base_asset,
    const std::string& quote_asset)
    : horizon_url_(horizon_url),
      account_id_(account_id),
      usdc_issuer_(usdc_issuer),
      base_asset_(base_asset),
      quote_asset_(quote_asset)
{
}

PositionLimitManager::~PositionLimitManager() {
    stop();
}

void PositionLimitManager::start() {
    if (running_.exchange(true)) return;

    double xlm = 0.0, usdc = 0.0;
    if (fetch_account_balances(xlm, usdc)) {
        std::lock_guard<std::mutex> lock(data_mutex_);
        current_position_.store(xlm);
        valuation_asset_position_.store(usdc);
        balances_[base_asset_] = xlm;
        balances_[quote_asset_] = usdc;
        if (!data_initialized_.load()) {
            initial_trading_asset_position_ = xlm;
            initial_valuation_asset_position_ = usdc;
            data_initialized_.store(true);
        }
        calculate_position_value();
    }

    monitor_thread_ = std::thread(&PositionLimitManager::poll_loop, this);
}

void PositionLimitManager::stop() {
    running_.store(false);
    if (monitor_thread_.joinable()) {
        monitor_thread_.join();
    }
}

bool PositionLimitManager::fetch_account_balances(double& xlm_balance, double& usdc_balance) {
    CURL* curl = curl_easy_init();
    if (!curl) return false;

    std::string url = horizon_url_ + "/accounts/" + account_id_;
    std::string response;

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "libcurl/1.0");
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 5L);

    CURLcode res = curl_easy_perform(curl);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        std::cerr << "[PositionLimitManager] Horizon error: " << curl_easy_strerror(res) << "\n";
        return false;
    }

    try {
        auto json = nlohmann::json::parse(response);
        if (!json.contains("balances") || !json["balances"].is_array()) {
            return false;
        }

        double found_xlm = 0.0;
        double found_usdc = 0.0;

        for (const auto& entry : json["balances"]) {
            std::string asset_type = entry.value("asset_type", "");
            std::string bal_str = entry.value("balance", "0");
            double bal = std::stod(bal_str);

            if (asset_type == "native") {
                found_xlm = bal;
            } else {
                std::string code = entry.value("asset_code", "");
                std::string issuer = entry.value("asset_issuer", "");
                if (code == quote_asset_ && (usdc_issuer_.empty() || issuer == usdc_issuer_)) {
                    found_usdc = bal;
                }
            }
        }

        xlm_balance = found_xlm;
        usdc_balance = found_usdc;
        return true;
    } catch (const std::exception& e) {
        std::cerr << "[PositionLimitManager] JSON parse error: " << e.what() << "\n";
        return false;
    }
}

void PositionLimitManager::poll_loop() {
    while (running_.load()) {
        double xlm = 0.0, usdc = 0.0;
        if (fetch_account_balances(xlm, usdc)) {
            std::lock_guard<std::mutex> lock(data_mutex_);
            current_position_.store(xlm);
            valuation_asset_position_.store(usdc);
            balances_[base_asset_] = xlm;
            balances_[quote_asset_] = usdc;
            if (initial_price_ == 0.0 && current_price_.load() > 0.0) {
                initial_price_ = current_price_.load();
            }
            calculate_position_value();
            display_position_info();
        }
        std::this_thread::sleep_for(std::chrono::seconds(2));
    }
}

void PositionLimitManager::update_mark_price(double price) {
    if (price > 0.0 && std::isfinite(price)) {
        std::lock_guard<std::mutex> lock(data_mutex_);
        current_price_.store(price);
        if (initial_price_ == 0.0) {
            initial_price_ = price;
        }
        calculate_position_value();
    }
}

void PositionLimitManager::calculate_position_value() {
    double pos = current_position_.load();
    double px = current_price_.load();
    position_value_.store(pos * px);
    unrealized_pnl_.store((pos - initial_trading_asset_position_) * (px - initial_price_));
}

double PositionLimitManager::calculate_flat_trade_impact() const {
    double delta = initial_trading_asset_position_ - current_position_.load();
    return delta * current_price_.load();
}

double PositionLimitManager::calculate_mm_valuation() const {
    return valuation_asset_position_.load() + position_value_.load() + calculate_flat_trade_impact();
}

void PositionLimitManager::display_position_info() const {
    double pos = current_position_.load();
    double usdc = valuation_asset_position_.load();
    double px = current_price_.load();
    double total_val = usdc + (pos * px);

    std::cout << "=== POSITION MANAGER ===\n"
              << "Pair: " << base_asset_ << "/" << quote_asset_ << "\n"
              << "Position: " << std::fixed << std::setprecision(6) << pos << " " << base_asset_ << "\n"
              << quote_asset_ << " Position: " << usdc << " " << quote_asset_ << "\n"
              << "Current Price: " << px << " " << quote_asset_ << "\n"
              << "Total Value in valuation currency: " << total_val << " " << quote_asset_ << "\n"
              << "Flat Trade Impact: " << calculate_flat_trade_impact() << " " << quote_asset_ << "\n"
              << "MM Valuation: " << calculate_mm_valuation() << " " << quote_asset_ << "\n"
              << "========================\n";
}

double PositionLimitManager::get_current_position() const { return current_position_.load(); }
double PositionLimitManager::get_position_value() const { return position_value_.load(); }
double PositionLimitManager::get_unrealized_pnl() const { return unrealized_pnl_.load(); }
double PositionLimitManager::get_position_limit_plus() const { return position_limit_plus_.load(); }
double PositionLimitManager::get_position_limit_minus() const { return position_limit_minus_.load(); }
double PositionLimitManager::get_initial_price() const { return initial_price_; }
double PositionLimitManager::get_current_price() const { return current_price_.load(); }

void PositionLimitManager::set_alpha_limit(double alpha) { alpha_limit_.store(alpha); }

bool PositionLimitManager::check_alpha_breach() const {
    double alpha = alpha_limit_.load();
    if (alpha <= 0.0 || initial_trading_asset_position_ == 0.0) return false;
    double ratio = std::abs(current_position_.load() - initial_trading_asset_position_) /
                   std::abs(initial_trading_asset_position_);
    return ratio > alpha;
}

double PositionLimitManager::get_rebalancing_quantity() const {
    return initial_trading_asset_position_ - current_position_.load();
}

void PositionLimitManager::set_position_limits(double limit_plus, double limit_minus) {
    position_limit_plus_.store(limit_plus);
    position_limit_minus_.store(limit_minus);
}

void PositionLimitManager::export_pnl_report_csv(const std::string& filename) const {
    std::ofstream out(filename);
    if (!out.is_open()) return;
    out << "base_asset,quote_asset,xlm_position,usdc_position,mark_price,mm_valuation\n"
        << base_asset_ << "," << quote_asset_ << ","
        << std::fixed << std::setprecision(6)
        << current_position_.load() << ","
        << valuation_asset_position_.load() << ","
        << current_price_.load() << ","
        << calculate_mm_valuation() << "\n";
}