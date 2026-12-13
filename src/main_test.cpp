#include "Strategy.hpp"
#include "BinanceSession.hpp"
#include "BinanceOrder.hpp"
#include "ordertimer.hpp"
#include "atomic_trading_data.hpp"
#include "CVaRMonitor.hpp"
#include <iostream>
#include <fstream>
#include <vector>
#include <iomanip>
#include <nlohmann/json.hpp>
#include <curl/curl.h>
#include <string>
#include <map>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <chrono>


struct CVaRMetrics {
    double current_mm_valuation = 0.0;
    double var_95_absolute = 0.0;
    double cvar_95_absolute = 0.0;
    double worst_loss_absolute = 0.0;
    double average_loss_absolute = 0.0;
    double sharpe_ratio = 0.0;
    double max_drawdown_absolute = 0.0;
    double standard_deviation = 0.0;
    double total_return = 0.0;
    double average_daily_return = 0.0;
    int sample_size = 0;
    std::string filename;
};

struct ConsolidatedCVaRMetrics {
    double current_mm_valuation = 0.0;
    double best_var_95 = 0.0;
    double best_cvar_95 = 0.0;
    double best_worst_loss = 0.0;
    double best_avg_loss = 0.0;
    double best_sharpe_ratio = 0.0;
    double best_max_drawdown = 0.0;
    double lowest_std_dev = 0.0;
    double highest_total_return = 0.0;
    double highest_avg_daily_return = 0.0;
    int largest_sample_size = 0;
};

void consolidate_cvar_analysis() {
    std::cout << "=== CONSOLIDATING CVaR ANALYSIS REPORTS ===\n";
    
    const std::string build_folder = ".";
    const std::string file_prefix = "cvar_final_report_";
    
    std::vector<CVaRMetrics> all_metrics;
    int files_processed = 0;
    int total_sample_size = 0;
    
    // Track latest MM valuation
    double latest_mm_valuation = 0.0;
    std::string latest_filename = "";
    
    try {
        if (!std::filesystem::exists(build_folder)) {
            std::cout << "Build folder not found: " << build_folder << "\n";
            return;
        }
        
        for (const auto& entry : std::filesystem::directory_iterator(build_folder)) {
            if (entry.is_regular_file()) {
                std::string filename = entry.path().filename().string();
                
                if (filename.find(file_prefix) == 0 && filename.find(".csv") != std::string::npos) {
                    std::ifstream file(entry.path());
                    if (!file.is_open()) {
                        std::cout << "Warning: Could not open file: " << filename << "\n";
                        continue;
                    }
                    
                    CVaRMetrics metrics;
                    metrics.filename = filename;
                    
                    std::string line;
                    bool in_metrics_section = false;
                    
                    while (std::getline(file, line)) {
                        if (line.empty() || line.find("CVaR_Report_Generated_At") == 0) {
                            continue;
                        }
                        
                        if (line.find("CVaR_Metrics") == 0) {
                            in_metrics_section = true;
                            continue;
                        }
                        
                        if (in_metrics_section) {
                            std::istringstream iss(line);
                            std::string metric, value_str, timestamp;
                            
                            if (std::getline(iss, metric, ',') && 
                                std::getline(iss, value_str, ',') && 
                                std::getline(iss, timestamp)) {
                                
                                metric.erase(0, metric.find_first_not_of(" \t"));
                                metric.erase(metric.find_last_not_of(" \t") + 1);
                                value_str.erase(0, value_str.find_first_not_of(" \t"));
                                value_str.erase(value_str.find_last_not_of(" \t") + 1);
                                
                                try {
                                    if (metric == "Current_MM_Valuation") {
                                        metrics.current_mm_valuation = std::stod(value_str);
                                        if (filename > latest_filename || latest_filename.empty()) {
                                            latest_mm_valuation = metrics.current_mm_valuation;
                                            latest_filename = filename;
                                        }
                                    } else if (metric == "VaR_95_Absolute") {
                                        metrics.var_95_absolute = std::stod(value_str);
                                    } else if (metric == "CVaR_95_Absolute") {
                                        metrics.cvar_95_absolute = std::stod(value_str);
                                    } else if (metric == "Worst_Loss_Absolute") {
                                        metrics.worst_loss_absolute = std::stod(value_str);
                                    } else if (metric == "Average_Loss_Absolute") {
                                        metrics.average_loss_absolute = std::stod(value_str);
                                    } else if (metric == "Max_Drawdown_Absolute") {
                                        metrics.max_drawdown_absolute = std::stod(value_str);
                                    } else if (metric == "Sample_Size") {
                                        metrics.sample_size = std::stoi(value_str);
                                    }
                                    // Skip Sharpe_Ratio, Standard_Deviation, Total_Return, Average_Daily_Return
                                } catch (const std::exception& e) {
                                    std::cout << "Warning: Error parsing value in " << filename 
                                              << " for metric: " << metric << " - " << e.what() << "\n";
                                }
                            }
                        }
                    }
                    
                    file.close();

                    if (metrics.sample_size > 100 && 
                        (std::abs(metrics.var_95_absolute) > 1e-10 || 
                         std::abs(metrics.cvar_95_absolute) > 1e-10)) {
                        all_metrics.push_back(metrics);
                        total_sample_size += metrics.sample_size;
                        files_processed++;
                        std::cout << "Processed: " << filename << " (Sample: " << metrics.sample_size << ")\n";
                    } else {
                        std::cout << "Skipped (insufficient data): " << filename << " (Sample: " << metrics.sample_size << ")\n";
                    }
                }
            }
        }
        
        if (files_processed == 0) {
            std::cout << "No CVaR analysis files found in " << build_folder << "\n";
            return;
        }
        
        ConsolidatedCVaRMetrics consolidated;

        // Initialize with first file's values
        if (!all_metrics.empty()) {
            consolidated.best_var_95 = all_metrics[0].var_95_absolute;
            consolidated.best_cvar_95 = all_metrics[0].cvar_95_absolute;
            consolidated.best_worst_loss = all_metrics[0].worst_loss_absolute;
            consolidated.best_avg_loss = all_metrics[0].average_loss_absolute;
            consolidated.best_max_drawdown = all_metrics[0].max_drawdown_absolute;
        }
        
        for (const auto& metrics : all_metrics) {
            if (metrics.var_95_absolute < consolidated.best_var_95) {
                consolidated.best_var_95 = metrics.var_95_absolute;
            }
            if (metrics.cvar_95_absolute < consolidated.best_cvar_95) {
                consolidated.best_cvar_95 = metrics.cvar_95_absolute;
            }
            if (metrics.worst_loss_absolute < consolidated.best_worst_loss) {
                consolidated.best_worst_loss = metrics.worst_loss_absolute;
            }
            if (metrics.average_loss_absolute < consolidated.best_avg_loss) {
                consolidated.best_avg_loss = metrics.average_loss_absolute;
            }
            if (metrics.max_drawdown_absolute < consolidated.best_max_drawdown) {
                consolidated.best_max_drawdown = metrics.max_drawdown_absolute;
            }
        }

        consolidated.largest_sample_size = total_sample_size;
        consolidated.current_mm_valuation = latest_mm_valuation;
        
        auto now = std::chrono::system_clock::now();
        auto now_time_t = std::chrono::system_clock::to_time_t(now);
        std::tm now_tm = *std::localtime(&now_time_t);
        
        std::ostringstream timestamp_ss;
        timestamp_ss << std::put_time(&now_tm, "%Y%m%d_%H%M%S");
        std::string timestamp = timestamp_ss.str();
        
        std::string output_filename = build_folder + "/cvar_analysis_consolidated_" + timestamp + ".csv";
        
        std::ofstream output_file(output_filename);
        output_file << "\xEF\xBB\xBF";
        
        output_file << "Metric,Value,Notes\n";
        output_file << "Current_MM_Valuation," << std::fixed << std::setprecision(6) 
                   << consolidated.current_mm_valuation << ",Latest value from " << latest_filename << "\n";
        output_file << "VaR_95_Absolute," << std::fixed << std::setprecision(6) 
                   << consolidated.best_var_95 << ",Worst (most negative)\n";
        output_file << "CVaR_95_Absolute," << std::fixed << std::setprecision(6) 
                   << consolidated.best_cvar_95 << ",Worst (most negative)\n";
        output_file << "Worst_Loss_Absolute," << std::fixed << std::setprecision(6) 
                   << consolidated.best_worst_loss << ",Worst (most negative)\n";
        output_file << "Average_Loss_Absolute," << std::fixed << std::setprecision(6) 
                   << consolidated.best_avg_loss << ",Worst (most negative)\n";
        output_file << "Max_Drawdown_Absolute," << std::fixed << std::setprecision(6) 
                   << consolidated.best_max_drawdown << ",Worst (most negative)\n";
        output_file << "Sample_Size," << consolidated.largest_sample_size 
                   << ",Total of all files\n";
        
        output_file.close();
        
        std::cout << "\nConsolidated CVaR report saved to: " << output_filename << "\n";
        std::cout << "Files processed: " << files_processed << "\n";
        std::cout << "Total sample size: " << consolidated.largest_sample_size << "\n";
        std::cout << "Latest MM Valuation from: " << latest_filename << " = " << latest_mm_valuation << "\n";
        
    } catch (const std::exception& e) {
        std::cerr << "Error during CVaR consolidation: " << e.what() << "\n";
    }
    
    std::cout << "=== CVaR CONSOLIDATION COMPLETE ===\n";
}

void consolidate_operations_analysis() {
    std::cout << "=== CONSOLIDATING OPERATIONS ANALYSIS REPORTS ===\n";
    
    const std::string build_folder = ".";
    const std::string file_prefix = "operations_analysis_";
    
    struct ConsolidatedMetrics {
        long total_orders = 0;
        long orders_filled = 0;
        long orders_canceled = 0;
        long orders_partially_filled = 0;
        long orders_unfilled = 0;
        long buy_filled = 0;
        long sell_filled = 0;
        long complete_filled_pairs = 0;
    };
    
    ConsolidatedMetrics consolidated;
    int files_processed = 0;
    
    try {
        for (const auto& entry : std::filesystem::directory_iterator(build_folder)) {
            if (entry.is_regular_file()) {
                std::string filename = entry.path().filename().string();
                
                if (filename.find(file_prefix) == 0 && filename.find(".csv") != std::string::npos) {
                    std::ifstream file(entry.path());
                    if (!file.is_open()) {
                        continue;
                    }
                    
                    std::string line;
                    bool header_skipped = false;
                    
                    while (std::getline(file, line)) {
                        if (line.empty() || line.find("Metric") != std::string::npos) {
                            header_skipped = true;
                            continue;
                        }
                        
                        if (!header_skipped) continue;
                        
                        std::istringstream iss(line);
                        std::string metric, value_str;
                        
                        if (std::getline(iss, metric, ',') && std::getline(iss, value_str)) {
                            metric.erase(0, metric.find_first_not_of(" \t\""));
                            metric.erase(metric.find_last_not_of(" \t\"") + 1);
                            value_str.erase(0, value_str.find_first_not_of(" \t\""));
                            value_str.erase(value_str.find_last_not_of(" \t\"") + 1);
                            
                            try {
                                if (metric == "Total number of orders") {
                                    consolidated.total_orders += std::stol(value_str);
                                } else if (metric == "Orders filled") {
                                    consolidated.orders_filled += std::stol(value_str);
                                } else if (metric == "Orders canceled") {
                                    consolidated.orders_canceled += std::stol(value_str);
                                } else if (metric == "Orders partially filled") {
                                    consolidated.orders_partially_filled += std::stol(value_str);
                                } else if (metric == "Orders unfilled") {
                                    consolidated.orders_unfilled += std::stol(value_str);
                                } else if (metric == "Number of buy filled") {
                                    consolidated.buy_filled += std::stol(value_str);
                                } else if (metric == "Number of sell filled") {
                                    consolidated.sell_filled += std::stol(value_str);
                                } else if (metric == "Number of complete filled pairs") {
                                    consolidated.complete_filled_pairs += std::stol(value_str);
                                }
                            } catch (const std::exception& e) {
                                // Skip parsing errors
                            }
                        }
                    }
                    
                    file.close();
                    files_processed++;
                }
            }
        }
        
        if (files_processed == 0) {
            std::cout << "No operations analysis files found.\n";
            return;
        }
        
        // Calculate weighted rates
        double fill_rate = 0.0, cancel_rate = 0.0, unfilled_rate = 0.0, partial_fill_rate = 0.0, buy_sell_ratio = 0.0;
        
        if (consolidated.total_orders > 0) {
            fill_rate = (static_cast<double>(consolidated.orders_filled) / consolidated.total_orders) * 100.0;
            cancel_rate = (static_cast<double>(consolidated.orders_canceled) / consolidated.total_orders) * 100.0;
            unfilled_rate = (static_cast<double>(consolidated.orders_unfilled) / consolidated.total_orders) * 100.0;
            partial_fill_rate = (static_cast<double>(consolidated.orders_partially_filled) / consolidated.total_orders) * 100.0;
        }
        
        if (consolidated.sell_filled > 0) {
            buy_sell_ratio = static_cast<double>(consolidated.buy_filled) / consolidated.sell_filled;
        }
        
        // Create consolidated CSV file
        auto now = std::chrono::system_clock::now();
        auto now_time_t = std::chrono::system_clock::to_time_t(now);
        std::tm now_tm = *std::localtime(&now_time_t);
        
        std::ostringstream timestamp_ss;
        timestamp_ss << std::put_time(&now_tm, "%Y%m%d_%H%M%S");
        std::string timestamp = timestamp_ss.str();
        
        std::string output_filename = build_folder + "/operations_analysis_consolidated_" + timestamp + ".csv";
        
        std::ofstream output_file(output_filename);
        output_file << "\xEF\xBB\xBF"; // UTF-8 BOM
        
        output_file << "Metric,Value\n";
        output_file << "Total number of orders," << consolidated.total_orders << "\n";
        output_file << "Orders filled," << consolidated.orders_filled << "\n";
        output_file << "Orders canceled," << consolidated.orders_canceled << "\n";
        output_file << "Orders partially filled," << consolidated.orders_partially_filled << "\n";
        output_file << "Orders unfilled," << consolidated.orders_unfilled << "\n";
        output_file << "Number of buy filled," << consolidated.buy_filled << "\n";
        output_file << "Number of sell filled," << consolidated.sell_filled << "\n";
        output_file << "Number of complete filled pairs," << consolidated.complete_filled_pairs << "\n";
        output_file << "Fill rate," << std::fixed << std::setprecision(4) << fill_rate << "%\n";
        output_file << "Cancel rate," << std::fixed << std::setprecision(4) << cancel_rate << "%\n";
        output_file << "Unfilled rate," << std::fixed << std::setprecision(4) << unfilled_rate << "%\n";
        output_file << "Partial fill rate," << std::fixed << std::setprecision(4) << partial_fill_rate << "%\n";
        output_file << "Buy/Sell ratio," << std::fixed << std::setprecision(4) << buy_sell_ratio << "\n";
        
        output_file.close();
        
        std::cout << "Consolidated report saved to: " << output_filename << "\n";
        std::cout << "Files processed: " << files_processed << "\n";
        
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
    }
    
    std::cout << "=== CONSOLIDATION COMPLETE ===\n";
}

// Add this struct definition at the top of the file
struct OpenOrder {
    std::string orderId;
    std::string symbol;
    std::string side;
    double price;
    double origQty;
    double executedQty;
    std::string status;
};

void export_reports() {
    std::cout << "=== EXPORTING CSV REPORTS ===\n";
    
    // Create OrderTimer instance for export
    OrderTimer timer;

    
    // Get current time for filename
    auto now = std::chrono::system_clock::now();
    auto now_time_t = std::chrono::system_clock::to_time_t(now);
    std::tm now_tm = *std::localtime(&now_time_t);
    
    // Format timestamp as YYYYMMDD_HHMMSS
    std::ostringstream timestamp_ss;
    timestamp_ss << std::put_time(&now_tm, "%Y%m%d_%H%M%S");
    std::string timestamp = timestamp_ss.str();

    // Export with timestamped filenames
    timer.export_individual_times_csv("individual_order_times_" + timestamp + ".csv");
    timer.export_statistics_csv("order_execution_statistics_" + timestamp + ".csv");
    timer.export_operations_analysis_csv("operations_analysis_" + timestamp + ".csv");
    
    std::cout << "CSV export completed with timestamp: " << timestamp << "\n";
    std::cout << "=== EXPORT COMPLETE ===\n";
}

void export_emergency_cancellation_report(const std::vector<OpenOrder>& cancelled_orders, 
                                        const std::vector<OpenOrder>& remaining_orders) {
    std::cout << "Exporting emergency cancellation report...\n";
    
    // Get current time for filename
    auto now = std::chrono::system_clock::now();
    auto now_time_t = std::chrono::system_clock::to_time_t(now);
    std::tm now_tm = *std::localtime(&now_time_t);
    
    // Format timestamp as YYYYMMDD_HHMMSS
    std::ostringstream timestamp_ss;
    timestamp_ss << std::put_time(&now_tm, "%Y%m%d_%H%M%S");
    std::string timestamp = timestamp_ss.str();
    
    std::string filename = "EMERGENCY_individual_order_times_" + timestamp + ".csv";
    std::ofstream file(filename);
    file << "\xEF\xBB\xBF"; // UTF-8 BOM
    
    // Header - added quantity columns
    file << "Order ID to Cancel,Symbol,Original Quantity,Executed Quantity,Cancelled Quantity,Status,Binance Status,Order Create Time\n";
    
    // Add cancelled orders
    for (const auto& order : cancelled_orders) {
        auto create_time = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        char time_buf[26];
        ctime_r(&create_time, time_buf);
        std::string time_str(time_buf);
        if (!time_str.empty() && time_str.back() == '\n') {
            time_str.pop_back();
        }
        
        double cancelled_qty = order.origQty - order.executedQty;
        
        file << order.orderId << ","
             << order.symbol << ","
             << order.origQty << ","
             << order.executedQty << ","
             << cancelled_qty << ","
             << "CANCELLED" << ","
             << "CANCELLED" << ","
             << "\"" << time_str << "\"\n";
    }
    
    // Add remaining orders (if any couldn't be cancelled)
    for (const auto& order : remaining_orders) {
        auto create_time = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        char time_buf[26];
        ctime_r(&create_time, time_buf);
        std::string time_str(time_buf);
        if (!time_str.empty() && time_str.back() == '\n') {
            time_str.pop_back();
        }
        
        file << order.orderId << ","
             << order.symbol << ","
             << order.origQty << ","
             << order.executedQty << ","
             << "0" << ","  // No quantity cancelled since cancellation failed
             << "FAILED_TO_CANCEL" << ","
             << "STILL_ACTIVE" << ","
             << "\"" << time_str << "\"\n";
    }
    
    file.close();
    std::cout << "Emergency cancellation report exported to: " << filename << "\n";
}



// Helper function to get open orders for ANY symbol
std::vector<OpenOrder> get_open_orders(std::shared_ptr<BinanceSession> session, 
                                      const std::string& api_key, 
                                      const std::string& secret_key,
                                      const std::string& symbol) {  // symbol is parameter now
    std::vector<OpenOrder> open_orders;
    
    // Create a temporary BinanceOrder for API utilities
    OrderTimer timer;
    auto order = std::make_shared<BinanceOrder>(session, api_key, secret_key, symbol, "", "", "", timer, nullptr, nullptr);
    
    // Prepare open orders request - USE THE SYMBOL PARAMETER
    std::string timestamp = BinanceOrder::get_timestamp();
    std::string query = "symbol=" + symbol + "&timestamp=" + timestamp;  // ← Uses parameter
    std::string signature = order->generate_signature(query);
    query += "&signature=" + signature;
    
    http::request<http::string_body> req{http::verb::get, "/api/v3/openOrders?" + query, 11};
    req.set(http::field::host, "testnet.binance.vision");
    req.set(http::field::user_agent, BOOST_BEAST_VERSION_STRING);
    req.set("X-MBX-APIKEY", api_key);
    
    // Execute synchronously
    std::promise<void> completion_promise;
    session->send_request(
        std::move(req),
        [&completion_promise, &open_orders](http::response<http::string_body> res) {
            try {
                if (res.result() == http::status::ok) {
                    nlohmann::json response_json = nlohmann::json::parse(res.body());
                    for (const auto& order : response_json) {
                        OpenOrder info;
                        info.orderId = std::to_string(order["orderId"].get<long>());
                        info.symbol = order["symbol"];
                        info.side = order["side"];
                        info.price = std::stod(order["price"].get<std::string>());
                        info.origQty = std::stod(order["origQty"].get<std::string>());
                        info.status = order["status"];
                        open_orders.push_back(info);
                    }
                }
            } catch (const std::exception& e) {
                std::cerr << "Error fetching open orders: " << e.what() << "\n";
            }
            completion_promise.set_value();
        },
        [&completion_promise](auto ec) {
            std::cerr << "Network error fetching open orders: " << ec.message() << "\n";
            completion_promise.set_value();
        }
    );
    
    completion_promise.get_future().wait();
    return open_orders;
}


// Signature generation (similar to your existing one)
std::string generate_signature(const std::string& secret_key, const std::string& query_string) {
    unsigned char* digest = HMAC(EVP_sha256(), 
                                secret_key.c_str(), secret_key.length(),
                                (unsigned char*)query_string.c_str(), query_string.length(),
                                NULL, NULL);
    
    char mdString[65];
    for (int i = 0; i < 32; i++) {
        sprintf(&mdString[i*2], "%02x", digest[i]);
    }
    mdString[64] = '\0';
    return std::string(mdString);
}

uint64_t get_current_timestamp() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}


// Callback function for CURL
static size_t WriteCallback(void* contents, size_t size, size_t nmemb, std::string* response) {
    size_t totalSize = size * nmemb;
    response->append((char*)contents, totalSize);
    return totalSize;
}




// Updated function to return orders with their symbols
std::vector<OpenOrder> get_open_orders_with_symbols_curl(const std::string& api_key, 
                                                        const std::string& secret_key,
                                                        const std::string& symbol = "") {
    std::vector<OpenOrder> orders;
    
    CURL* curl;
    CURLcode res;
    std::string response;

    curl = curl_easy_init();
    if (curl) {
        // Create timestamp and query
        uint64_t timestamp = get_current_timestamp();
        std::string query_string = "timestamp=" + std::to_string(timestamp) + "&recvWindow=5000";
        
        // Add symbol if provided
        if (!symbol.empty()) {
            query_string = "symbol=" + symbol + "&" + query_string;
        }
        
        // Generate signature
        std::string signature = generate_signature(secret_key, query_string);
        std::string full_query = query_string + "&signature=" + signature;
        
        std::string url = "https://testnet.binance.vision/api/v3/openOrders?" + full_query;
        
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
        
        // Add API key header
        struct curl_slist* headers = NULL;
        headers = curl_slist_append(headers, ("X-MBX-APIKEY: " + api_key).c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "libcurl/1.0");
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
        
        std::cout << "[DEBUG] Fetching open orders from: " << url << "\n";
        res = curl_easy_perform(curl);
        
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);

        if (res != CURLE_OK) {
            std::cerr << "CURL error: " << curl_easy_strerror(res) << std::endl;
            return orders;
        }

        std::cout << "[DEBUG] Open orders response: " << response << "\n";
        
        try {
            nlohmann::json response_json = nlohmann::json::parse(response);
            
            if (response_json.is_array()) {
                for (const auto& order : response_json) {
                    if (order.contains("orderId") && order.contains("symbol")) {
                        OpenOrder open_order;
                        open_order.orderId = std::to_string(order["orderId"].get<long>());
                        open_order.symbol = order["symbol"];
                        
                        // Add side and price if available
                        if (order.contains("side")) {
                            open_order.side = order["side"];
                        }
                        if (order.contains("price")) {
                            open_order.price = std::stod(order["price"].get<std::string>());
                        }
                        
                        // Add quantity information
                        if (order.contains("origQty")) {
                            open_order.origQty = std::stod(order["origQty"].get<std::string>());
                        } else {
                            open_order.origQty = 0.0;
                        }
                        
                        if (order.contains("executedQty")) {
                            open_order.executedQty = std::stod(order["executedQty"].get<std::string>());
                        } else {
                            open_order.executedQty = 0.0;  // Default to 0 if not provided
                        }
                        
                        // Add status if available
                        if (order.contains("status")) {
                            open_order.status = order["status"];
                        }
                        
                        orders.push_back(open_order);
                        
                        std::cout << "[DEBUG] Found order: " << open_order.orderId 
                                  << " | Symbol: " << open_order.symbol
                                  << " | OrigQty: " << open_order.origQty
                                  << " | ExecutedQty: " << open_order.executedQty << "\n";
                    }
                }
            } else if (response_json.contains("code")) {
                std::cerr << "API error: " << response_json["msg"] << " (code: " << response_json["code"] << ")\n";
            }
        } catch (const std::exception& e) {
            std::cerr << "JSON parse error: " << e.what() << "\n";
        }
    }
    
    return orders;
}

// Updated cancellation function to accept orders with symbols
void cancel_orders_with_symbols_curl(const std::string& api_key,
                                   const std::string& secret_key,
                                   const std::vector<OpenOrder>& orders) {
    for (const auto& order : orders) {
        CURL* curl;
        CURLcode res;
        std::string response;

        curl = curl_easy_init();
        if (curl) {
            // Create timestamp and query - use the symbol from the order
            uint64_t timestamp = get_current_timestamp();
            std::string query_string = "symbol=" + order.symbol + 
                                     "&orderId=" + order.orderId + 
                                     "&timestamp=" + std::to_string(timestamp) + 
                                     "&recvWindow=5000";
            
            // Generate signature
            std::string signature = generate_signature(secret_key, query_string);
            std::string full_query = query_string + "&signature=" + signature;
            
            std::string url = "https://testnet.binance.vision/api/v3/order?" + full_query;
            
            curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
            curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "DELETE");
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
            
            // Add API key header
            struct curl_slist* headers = NULL;
            headers = curl_slist_append(headers, ("X-MBX-APIKEY: " + api_key).c_str());
            curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
            
            curl_easy_setopt(curl, CURLOPT_USERAGENT, "libcurl/1.0");
            curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
            curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
            
            std::cout << "[DEBUG] Cancelling order: " << order.orderId << " for symbol: " << order.symbol << "\n";
            res = curl_easy_perform(curl);
            
            curl_slist_free_all(headers);
            curl_easy_cleanup(curl);

            if (res != CURLE_OK) {
                std::cerr << "CURL error cancelling order " << order.orderId << ": " << curl_easy_strerror(res) << "\n";
                continue;
            }

            try {
                nlohmann::json response_json = nlohmann::json::parse(response);
                if (response_json.contains("orderId")) {
                    std::cout << "✅ Successfully cancelled order: " << order.orderId << " for symbol: " << order.symbol << "\n";
                } else if (response_json.contains("code")) {
                    std::cout << "❌ Failed to cancel order " << order.orderId << " for symbol " << order.symbol << ": " 
                              << response_json["msg"] << " (code: " << response_json["code"] << ")\n";
                    
                    // Handle "unknown order" case - order might already be filled or cancelled
                    if (response_json.contains("msg") && 
                        response_json["msg"].get<std::string>().find("Unknown order") != std::string::npos) {
                        std::cout << "💡 Order " << order.orderId << " may already be filled or cancelled\n";
                    }
                }
            } catch (const std::exception& e) {
                std::cerr << "JSON parse error for order " << order.orderId << ": " << e.what() << "\n";
            }
        }
    }
}

// Updated emergency_cancel_all_orders function
void emergency_cancel_all_orders(const std::string& symbol = "") {
    std::cout << "=== EMERGENCY ORDER CANCELLATION ===\n";
    if (symbol.empty()) {
        std::cout << "Cancelling ALL open orders for ALL symbols\n";
    } else {
        std::cout << "Cancelling orders for symbol: " << symbol << "\n";
    }
    
    const std::string API_KEY = "hyDGVZTKh3BYzLBrW7rwLbBJJD8kSck2BYnZ0lol9id1PPwLA5oqquF4UUqYHPmS";
    const std::string SECRET_KEY = "3FK38LZuhT8j2wBBLZTMQx4VXiBz1M3iiVTXBSaX4zUkwAi1uEFkaglsFlan3wyJ";
    
    // 1. GET OPEN ORDERS (BEFORE)
    std::cout << "\n--- OPEN ORDERS (BEFORE CANCELLATION) ---\n";
    auto open_orders_before = get_open_orders_with_symbols_curl(API_KEY, SECRET_KEY, symbol);
    std::cout << "Found " << open_orders_before.size() << " open orders\n";
    for (const auto& order : open_orders_before) {
        std::cout << " - OrderID: " << order.orderId << " | Symbol: " << order.symbol << "\n";
    }
    
    if (!open_orders_before.empty()) {
        // 2. EXECUTE CANCELLATION
        std::cout << "\n--- EXECUTING CANCELLATION ---\n";
        cancel_orders_with_symbols_curl(API_KEY, SECRET_KEY, open_orders_before);
        
        // 3. WAIT AND VERIFY
        std::this_thread::sleep_for(std::chrono::seconds(2));
        
        // 4. GET OPEN ORDERS (AFTER)
        std::cout << "\n--- OPEN ORDERS (AFTER CANCELLATION) ---\n";
        auto open_orders_after = get_open_orders_with_symbols_curl(API_KEY, SECRET_KEY, symbol);
        std::cout << "Found " << open_orders_after.size() << " open orders remaining\n";
        
        // 5. SUMMARY
        int cancelled_count = open_orders_before.size() - open_orders_after.size();
        std::cout << "\n--- CANCELLATION SUMMARY ---\n";
        std::cout << "Orders before: " << open_orders_before.size() << "\n";
        std::cout << "Orders after: " << open_orders_after.size() << "\n";
        std::cout << "Successfully cancelled: " << cancelled_count << "/" << open_orders_before.size() << "\n";
        
        // Show remaining orders if any
        if (!open_orders_after.empty()) {
            std::cout << "\nRemaining orders:\n";
            for (const auto& order : open_orders_after) {
                std::cout << " - OrderID: " << order.orderId << " | Symbol: " << order.symbol << "\n";
            }
        }
    } else {
        std::cout << "No open orders to cancel.\n";
    }
    
    std::cout << "\n=== EMERGENCY CANCELLATION COMPLETE ===\n";
}


void convert_asset(const std::string& from_asset, const std::string& to_asset, double amount) {
    std::cout << "=== ASSET CONVERSION ===\n";
    std::cout << "Converting " << amount << " " << from_asset << " to " << to_asset << "\n";
    
    CURL* curl;
    CURLcode res;
    std::string response;

    curl = curl_easy_init();
    if (curl) {
        const std::string API_KEY = "hyDGVZTKh3BYzLBrW7rwLbBJJD8kSck2BYnZ0lol9id1PPwLA5oqquF4UUqYHPmS";
        const std::string SECRET_KEY = "3FK38LZuhT8j2wBBLZTMQx4VXiBz1M3iiVTXBSaX4zUkwAi1uEFkaglsFlan3wyJ";
        
        // GENERAL LOGIC: Determine symbol and side automatically
        std::string symbol =  to_asset + from_asset; // Try BNBUSDC format
        std::string side = "SELL"; // TO UPDATE DEPENDING of the SENS
        std::string quantity = std::to_string(amount);
        
        // First, try the direct pair (BNBUSDC)
        // If that doesn't exist, we'll detect it from Binance's error response
        std::cout << "[DEBUG] Trying symbol: " << symbol << "\n";
        
        // Create order - MARKET order
        uint64_t timestamp = get_current_timestamp();
        std::string query_string = "symbol=" + symbol + 
                                  "&side=" + side + 
                                  "&type=MARKET" +
                                  "&quantity=" + quantity + 
                                  "&timestamp=" + std::to_string(timestamp) + 
                                  "&recvWindow=5000";
        
        // Generate signature
        std::string signature = generate_signature(SECRET_KEY, query_string);
        std::string full_query = query_string + "&signature=" + signature;
        
        std::string url = "https://testnet.binance.vision/api/v3/order";
        
        std::cout << "[DEBUG] Sending " << side << " order for " << quantity << " " << symbol << "\n";
        
        // Prepare POST request
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, full_query.c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
        
        // Add headers
        struct curl_slist* headers = NULL;
        headers = curl_slist_append(headers, ("X-MBX-APIKEY: " + API_KEY).c_str());
        headers = curl_slist_append(headers, "Content-Type: application/x-www-form-urlencoded");
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "libcurl/1.0");
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
        
        std::cout << "Executing trade...\n";
        res = curl_easy_perform(curl);
        
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);

        if (res != CURLE_OK) {
            std::cerr << "Network error: " << curl_easy_strerror(res) << std::endl;
            return;
        }

        std::cout << "[DEBUG] Order response: " << response << "\n";
        
        try {
            nlohmann::json order_response = nlohmann::json::parse(response);
            
            if (order_response.contains("orderId")) {
                std::cout << "✅ Order executed successfully!\n";
                std::cout << "Order ID: " << order_response["orderId"] << "\n";
                std::cout << "Symbol: " << symbol << "\n";
                std::cout << "Side: " << side << "\n";
                if (order_response.contains("executedQty")) {
                    std::cout << "Executed Quantity: " << order_response["executedQty"] << "\n";
                }
                if (order_response.contains("cummulativeQuoteQty")) {
                    std::cout << "Total Cost: " << order_response["cummulativeQuoteQty"] << "\n";
                }
            } 
            else if (order_response.contains("code") && order_response.contains("msg")) {
                std::string error_msg = order_response["msg"];
                int error_code = order_response["code"];
                
                std::cerr << "❌ Order failed: " << error_msg << " (code: " << error_code << ")\n";
                
                // Handle specific errors
                if (error_msg.find("Invalid symbol") != std::string::npos) {
                    std::cout << "💡 Tip: Symbol " << symbol << " might not exist.\n";
                    std::cout << "💡 Try the reverse pair: " << from_asset << to_asset << "\n";
                }
            } 
            else {
                std::cerr << "❌ Order failed with unknown response\n";
            }
            
        } catch (const std::exception& e) {
            std::cerr << "Error parsing order response: " << e.what() << std::endl;
            std::cerr << "Response: " << response << std::endl;
        }
    } else {
        std::cerr << "Failed to initialize CURL\n";
    }
    
    std::cout << "=== CONVERSION COMPLETE ===\n";
}



void get_account_balance(const std::string& asset) {
    std::cout << "=== ACCOUNT BALANCE ===\n";
    std::cout << "Checking balance for: " << asset << "\n";
    
    CURL* curl;
    CURLcode res;
    std::string response;

    curl = curl_easy_init();
    if (curl) {
        const std::string API_KEY = "hyDGVZTKh3BYzLBrW7rwLbBJJD8kSck2BYnZ0lol9id1PPwLA5oqquF4UUqYHPmS";
        const std::string SECRET_KEY = "3FK38LZuhT8j2wBBLZTMQx4VXiBz1M3iiVTXBSaX4zUkwAi1uEFkaglsFlan3wyJ";
        
        // Create query string with timestamp
        uint64_t timestamp = get_current_timestamp();
        std::string query_string = "timestamp=" + std::to_string(timestamp) + "&recvWindow=5000";
        
        // Generate signature
        std::string signature = generate_signature(SECRET_KEY, query_string);
        
        std::string url = "https://testnet.binance.vision/api/v3/account?" + query_string + "&signature=" + signature;
        
        std::cout << "[DEBUG] URL: " << url << "\n";
        
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
        
        // Add API key header
        struct curl_slist* headers = NULL;
        headers = curl_slist_append(headers, ("X-MBX-APIKEY: " + API_KEY).c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "libcurl/1.0");
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L); // For testnet
        
        std::cout << "Sending request to Binance...\n";
        res = curl_easy_perform(curl);
        
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);

        if (res != CURLE_OK) {
            std::cerr << "Failed to fetch account data: " << curl_easy_strerror(res) << std::endl;
            return;
        }

        std::cout << "[DEBUG] Raw response: " << response << "\n";
        
        try {
            nlohmann::json account_data = nlohmann::json::parse(response);
            
            std::cout << "\n--- ACCOUNT BALANCES ---\n";
            
            if (account_data.contains("balances")) {
                bool asset_found = false;
                
                for (const auto& balance : account_data["balances"]) {
                    std::string asset_name = balance["asset"];
                    double free_balance = std::stod(balance["free"].get<std::string>());
                    double locked_balance = std::stod(balance["locked"].get<std::string>());
                    double total_balance = free_balance + locked_balance;
                    
                    if (asset != "ALL" && asset_name != asset) {
                        continue;
                    }
                    
                    if (total_balance > 0 || asset != "ALL") {
                        std::cout << std::left << std::setw(8) << asset_name 
                                  << " Free: " << std::setw(12) << free_balance
                                  << " Locked: " << std::setw(12) << locked_balance
                                  << " Total: " << std::setw(12) << total_balance << "\n";
                        asset_found = true;
                    }
                }
                
                if (!asset_found) {
                    if (asset == "ALL") {
                        std::cout << "No balances found (all zero)\n";
                    } else {
                        std::cout << "Asset '" << asset << "' not found or has zero balance\n";
                    }
                }
            } else {
                std::cerr << "No 'balances' field in response\n";
                if (account_data.contains("msg")) {
                    std::cerr << "Error message: " << account_data["msg"] << "\n";
                }
            }
            
        } catch (const std::exception& e) {
            std::cerr << "Error parsing account data: " << e.what() << std::endl;
            std::cerr << "Response: " << response << std::endl;
            return;
        }
    } else {
        std::cerr << "Failed to initialize CURL\n";
        return;
    }
    
    std::cout << "=== BALANCE CHECK COMPLETE ===\n";
}

void show_usage() {
    std::cout << "Usage:\n";
    std::cout << "  ./main_test cancel_all          - Cancel all pending orders\n";
    std::cout << "  ./main_test convert USDC BNB 100 - Convert 100 USDC to BNB\n"; // SELL 100 USD to BNB
    std::cout << "  ./main_test convert BNB USDC 5   - Convert 5 BNB to USDC\n";  //SELL 5 BNB to USDC
    std::cout << "  ./main_test balance BNB          - Show BNB balance only\n";
    std::cout << "  ./main_test balance ALL          - Show all non-zero balances\n";
    std::cout << "  ./main_test balance USDC         - Show USDC balance only\n";
    std::cout << "  ./main_test ops_analyse          - Consolidate all operations analysis reports\n";
    std::cout << "  ./main_test var_analyse          - Consolidate all CVaR risk analysis reports\n"; 
}

int main(int argc, char* argv[]) {
    try {
        if (argc < 2) {
            show_usage();
            return 1;
        }
        
        std::string command = argv[1];
        
       if (command == "cancel_all") {
        std::string symbol = (argc >= 3) ? argv[2] : ""; // Empty = all symbols
        emergency_cancel_all_orders(symbol);

        } else if (command == "convert" && argc == 5) {
            std::string from_asset = argv[2];
            std::string to_asset = argv[3];
            double amount = std::stod(argv[4]);
            convert_asset(from_asset, to_asset, amount);
        }
        else if (command == "balance" && argc == 3) {
            std::string asset = argv[2];
            get_account_balance(asset);
        }
        else if (command == "export_reports") {
       export_reports();
      }
       else if (command == "ops_analyse") {  // Add this new command
            consolidate_operations_analysis();
        }
        else if (command == "var_analyse") {
    consolidate_cvar_analysis();
      }
        else {
            show_usage();
            return 1;
        }
        
    } catch (const std::exception& e) {
        std::cerr << "ERROR: " << e.what() << "\n";
        return 1;
    }
    
    return 0;
}