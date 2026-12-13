#ifndef STELLAR_TX_LOGGER_HPP
#define STELLAR_TX_LOGGER_HPP

#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

struct StellarTxRecord {
    std::string tx_hash;
    std::string timestamp_utc;
    std::string status;       // "SUCCESS" or "FAILED"
    std::string side;         // "BUY", "SELL", or "REBALANCE"
    std::string asset_pair;   // e.g. "XLM/USDC"
    std::string price;
    std::string amount;
    double mid_price{0.0};
    long long duration_ms{0};
    std::string detail;
};

class StellarTxLogger {
public:
    static std::string current_utc_timestamp() {
        auto now = std::chrono::system_clock::now();
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) % 1000;
        std::time_t tt = std::chrono::system_clock::to_time_t(now);
        std::tm tm_utc{};
        gmtime_r(&tt, &tm_utc);

        std::ostringstream oss;
        oss << std::put_time(&tm_utc, "%Y-%m-%dT%H:%M:%S")
            << '.' << std::setfill('0') << std::setw(3) << ms.count() << 'Z';
        return oss.str();
    }

    static std::string file_timestamp() {
        auto now = std::chrono::system_clock::now();
        std::time_t tt = std::chrono::system_clock::to_time_t(now);
        std::tm tm_utc{};
        gmtime_r(&tt, &tm_utc);

        std::ostringstream oss;
        oss << std::put_time(&tm_utc, "%Y%m%d_%H%M%S");
        return oss.str();
    }

    void record(const StellarTxRecord& rec) {
        std::lock_guard<std::mutex> lock(mutex_);
        records_.push_back(rec);
    }

    size_t size() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return records_.size();
    }

    std::string export_single_csv() {
        std::lock_guard<std::mutex> lock(mutex_);
        std::string filename = "stellar_transactions_" + file_timestamp() + ".csv";
        std::ofstream out(filename);
        if (!out.is_open()) {
            std::cerr << "[TX CSV] Failed to open " << filename << " for writing\n";
            return "";
        }

        out << "tx_hash,timestamp_utc,status,side,asset_pair,price,amount,mid_price,duration_ms,detail\n";
        for (const auto& r : records_) {
            out << escape(r.tx_hash) << ','
                << escape(r.timestamp_utc) << ','
                << escape(r.status) << ','
                << escape(r.side) << ','
                << escape(r.asset_pair) << ','
                << escape(r.price) << ','
                << escape(r.amount) << ','
                << std::fixed << std::setprecision(6) << r.mid_price << ','
                << r.duration_ms << ','
                << escape(r.detail) << '\n';
        }
        out.flush();
        std::cout << "[TX CSV] Exported " << records_.size() << " records to " << filename << "\n";
        return filename;
    }

private:
    static std::string escape(const std::string& val) {
        bool needs_quotes = val.find_first_of(",\"\n\r") != std::string::npos;
        if (!needs_quotes) return val;
        std::string quoted = "\"";
        for (char c : val) {
            if (c == '"') quoted += "\"\"";
            else quoted += c;
        }
        quoted += "\"";
        return quoted;
    }

    mutable std::mutex mutex_;
    std::vector<StellarTxRecord> records_;
};

#endif // STELLAR_TX_LOGGER_HPP