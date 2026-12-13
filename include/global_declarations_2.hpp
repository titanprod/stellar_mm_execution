#ifndef GLOBAL_DECLARATIONS_2_HPP
#define GLOBAL_DECLARATIONS_2_HPP

#include "position_limit_manager.hpp"
#include "ordertimer.hpp"
#include <atomic>
#include <string>
#include <memory>
#include <iostream>
#include <iomanip>
#include <sstream>
#include <chrono>

extern std::atomic<bool> g_shutdown_requested;
extern std::string g_trading_symbol;
extern std::string g_valuation_symbol;

inline void export_csv_reports(OrderTimer& timer, std::shared_ptr<PositionLimitManager> position_manager) {
    std::cout << "Exporting reports to CSV...\n";

    auto now = std::chrono::system_clock::now();
    auto now_time_t = std::chrono::system_clock::to_time_t(now);
    std::tm now_tm = *std::localtime(&now_time_t);

    std::ostringstream timestamp_ss;
    timestamp_ss << std::put_time(&now_tm, "%Y%m%d_%H%M%S");
    std::string timestamp = timestamp_ss.str();

    timer.export_individual_times_csv("individual_order_times_" + timestamp + ".csv");
    timer.export_statistics_csv("order_execution_statistics_" + timestamp + ".csv");
    timer.export_operations_analysis_csv("operations_analysis_" + timestamp + ".csv");

    if (position_manager) {
        position_manager->export_pnl_report_csv("pnl_report_" + timestamp + ".csv");
    }

    std::cout << "CSV export completed with timestamp: " << timestamp << "\n";
}

#endif // GLOBAL_DECLARATIONS_2_HPP