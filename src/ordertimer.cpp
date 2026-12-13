#include "ordertimer.hpp"
#include <iostream>
#include <iomanip>
#include <numeric>
#include <cmath>
#include <mutex>
#include <fstream>
#include <unordered_map>
#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <openssl/hmac.h>
#include <openssl/evp.h>
#include "global_declarations.hpp"
#include "global_declarations_2.hpp"
#include <string>
#include <set>


// Callback function for CURL
static size_t WriteCallback(void* contents, size_t size, size_t nmemb, std::string* response) {
    size_t totalSize = size * nmemb;
    response->append((char*)contents, totalSize);
    return totalSize;
}


OrderTimer::OrderTimer() : batch_start_() {}

OrderTimer::~OrderTimer() {
    stop_order_info_sender();

    
    if (info_sender_thread_.joinable()) {
        info_sender_thread_.join();
    }
}

void OrderTimer::start_batch() {
    batch_start_ = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(mutex_);
    order_records_.clear();
    
    {
        std::lock_guard<std::mutex> info_lock(info_mutex_);
        order_info_records_.clear();
    }
}

void OrderTimer::start_order() {}

void OrderTimer::end_order(Duration duration, 
                         TimePoint created_at,
                         std::chrono::system_clock::time_point created_at_sys,
                         const std::string& side, 
                         const std::string& price,
                         const std::string& orderId,
                         const std::string& customOrderId,
                         const std::string& original_id,
                         const std::string& orderIdToCancel,
                         const std::string& execQty,
                         const std::string& totalQty,
                         bool success,
                         bool is_retry,
                         const std::string& fail_reason,
                         const std::string& timeInForce,
                         const std::string& binance_status,
                        const std::string& quoteId,
                    double mid_price)
{
    
  
    std::lock_guard<std::mutex> lock(mutex_);

      // Convert price string to double for calculation . Binance only accept string "price" and internally we deal with double mid
    double price_value = price.empty() ? 0.0 : std::stod(price);
    double spread = 0.0;
    
    if (mid_price > 0.0 && price_value > 0.0) {
        spread = std::abs(mid_price - price_value);
        std::cout<<" formated price"<<price_value<<std::endl;
    }
    
    // ORIGINAL FUNCTIONALITY - UNCHANGED ; FOR EXECUTION PROGRAM REPORTING
    order_records_.push_back({
        duration, 
        created_at,
        created_at_sys,
        side, price, orderId, customOrderId, 
        original_id,
        orderIdToCancel, execQty, totalQty,
        success, is_retry, fail_reason, timeInForce,
        binance_status,
        quoteId,mid_price,spread  
    });
    
    //Create and store OrderInfo for Program B; SENT TO MODEL PROGRAM
    OrderInfo info;
    info.orderId = orderId; // Stoull convert string to unsigned long
    info.customOrderId = customOrderId;
    info.quoteId = quoteId;  
    info.price = price.empty() ? 0.0 : std::stod(price);
    info.midPrice = mid_price; 
    info.createdAt = created_at;         // steady_clock
    info.createdAtSys = created_at_sys;  // system_clock
    info.is_ask_side = (side == "SELL" || side == "ASK");
    info.spread = spread;
    
    {
        std::lock_guard<std::mutex> info_lock(info_mutex_);
        order_info_records_.push_back(info);
        
        // Keep only last 100 orders
        if (order_info_records_.size() > 100) {
            order_info_records_.pop_front();
        }
    }
}

void OrderTimer::print_statistics() const {
    std::vector<Duration> filtered_times;
    int initial_success_count = 0;
    int initial_fail_count = 0;
    int retry_success_count = 0;
    int retry_fail_count = 0;
    
    {
        std::lock_guard<std::mutex> lock(mutex_);
        
        if (order_records_.empty()) {
            std::cout << "No orders completed\n";
            return;
        }

        for (const auto& record : order_records_) {
            filtered_times.push_back(record.duration);
            
            if (record.is_retry) {
                record.success ? retry_success_count++ : retry_fail_count++;
            } else {
                record.success ? initial_success_count++ : initial_fail_count++;
            }
        }
    }

    if (filtered_times.empty()) {
        std::cout << "No valid order times recorded\n";
        return;
    }

    double sum = std::accumulate(filtered_times.begin(), filtered_times.end(), 0.0,
        [](double acc, const Duration& d) { return acc + d.count(); });
    
    auto min = *std::min_element(filtered_times.begin(), filtered_times.end());
    auto max = *std::max_element(filtered_times.begin(), filtered_times.end());
    double avg = sum / filtered_times.size();
    
    double variance = 0;
    for (const auto& t : filtered_times) {
        variance += std::pow(t.count() - avg, 2);
    }
    double stddev = std::sqrt(variance / filtered_times.size());


    
    auto total_duration = std::chrono::duration_cast<Duration>(
        std::chrono::steady_clock::now() - batch_start_);

    std::cout << "\n=== Order Execution Statistics ===\n"
              << "Total orders: " << order_records_.size() << "\n"
              << "Initial successes: " << initial_success_count << "\n"
              << "Initial failures: " << initial_fail_count << "\n"
              << "Retry successes: " << retry_success_count << "\n"
              << "Retry failures: " << retry_fail_count << "\n"
              << "Total successes: " << (initial_success_count + retry_success_count) << "\n"
              << "Total failures: " << (initial_fail_count + retry_fail_count) << "\n"
              << "Total duration: " << total_duration.count() << "ms\n"
              << "Average time: " << std::fixed << std::setprecision(2) 
              << avg << "ms\n"
              << "Min time: " << min.count() << "ms\n"
              << "Max time: " << max.count() << "ms\n"
              << "Std deviation: " << stddev << "ms\n"
              << "=================================\n";
}

void OrderTimer::print_individual_times() const {
    std::lock_guard<std::mutex> lock(mutex_);

        auto truncate = [](std::string s, size_t width) {
    if (s.size() > width) return s.substr(0, width - 3) + "...";
    return s;
};
    
    std::cout << "\n=== Individual Order Execution Times ===\n";
    std::cout << std::left 
              << std::setw(8) << "Order" 
              << std::setw(15) << "Created At(ms)"
              << std::setw(8) << "Side" 
              << std::setw(12) << "Price" 
              << std::setw(20) << "Order ID"
              << std::setw(20) << "Custom Order ID"
              << std::setw(20) << "Original ID"
              << std::setw(20) << "Order ID to Cancel"
              << std::setw(12) << "Exec Qty"
              << std::setw(12) << "Total Qty"
              << std::setw(8) << "TIF"
              << std::setw(12) << "Status" 
              << std::setw(15) << "Binance Status"
            << std::setw(15) << "Quote ID" 
            << std::setw(12) << "Mid_Price" 
            << std::setw(12) << "Spread" 
              << std::setw(10) << "Time(ms)" 
              << std::setw(26) << "Order create time(ms)" 
              << std::setw(4) << "Retry"
              << std::setw(20) << "Fail Reason"
              << "\n";
    
    for (size_t i = 0; i < order_records_.size(); ++i) {
        const auto& record = order_records_[i];
        auto created_time = std::chrono::system_clock::to_time_t(record.created_at_sys);
        auto created_ms = std::chrono::duration_cast<Duration>(
            record.created_at - batch_start_).count();
        
        std::cout << std::left 
                  << std::setw(8) << i+1
                  << std::setw(15) << created_ms
                  << std::setw(8) << record.side
                  << std::setw(12) << record.price
                  << std::setw(20) << record.orderId
                  << std::setw(20) << record.customOrderId
                  << std::setw(20) << record.original_id
                  << std::setw(20) << record.orderIdToCancel
                  << std::setw(12) << record.execQty
                  << std::setw(12) << record.totalQty
                  << std::setw(8) << record.timeInForce
                  << std::setw(12) << (record.success ? "SUCCESS" : "FAILED")
                  << std::setw(15) << record.binance_status
                 << std::setw(15) << record.quoteId  
                 << std::setw(12) << record.mid_price 
                 << std::setw(12) << record.spread
                  << std::setw(10) << record.duration.count()
                  << std::setw(26) << ctime(&created_time)
                  << std::setw(4) << (record.is_retry ? "YES" : "NO")
                  << std::setw(20) << (record.success ? "" : record.fail_reason)
                  << "\n";
    }
    std::cout << "=======================================\n";
}

void OrderTimer::set_trading_data(std::shared_ptr<AtomicTradingData> trading_data) {
    trading_data_ = trading_data;
}

void OrderTimer::start_order_info_sender() {
    if (info_sender_running_) return;
    
    info_sender_running_ = true;
    info_sender_thread_ = std::thread([this]() {
        while (info_sender_running_) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            
            if (trading_data_) {
                auto snapshot = get_order_info_snapshot();
           
                
                if (!snapshot.empty()) {
                    AtomicTradingDataManager::write_order_log_debug(
                        trading_data_.get(), snapshot);
                  
                }
            }
        }
    });
}

void OrderTimer::stop_order_info_sender() {
    info_sender_running_ = false;  // This should break the while loop
    
    if (info_sender_thread_.joinable()) {
        // Wait a reasonable time for the thread to exit
        for (int i = 0; i < 10 && info_sender_thread_.joinable(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        
        // If still not stopped, detach it (last resort)
        if (info_sender_thread_.joinable()) {
            info_sender_thread_.detach();
        }
    }
}

std::vector<OrderInfo> OrderTimer::get_order_info_snapshot() const {
    std::lock_guard<std::mutex> lock(info_mutex_);
    return std::vector<OrderInfo>(order_info_records_.begin(), order_info_records_.end());
}



void OrderTimer::set_websocket_manager(std::shared_ptr<WebSocketManager> websocket_manager) {
    websocket_manager_ = websocket_manager;

    if (websocket_manager_) {
        websocket_manager_->subscribe_to_order_updates([this](const std::string& order_id, const std::string& status, const std::string& executed_qty) {
            update_order_status(order_id, status, executed_qty);
            
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto& record : order_records_) {
                if (record.orderId == order_id) {
                    record.binance_status = status;
                    std::cout << "[WebSocket] Updated order " << order_id << " status to: " << status << "\n";
                    break;
                }
            }
        });
    }
}


void OrderTimer::update_order_status(const std::string& order_id, const std::string& status, const std::string& executed_qty) {
    std::lock_guard<std::mutex> lock(mutex_);
    order_status_cache_[order_id] = status;
    
    for (auto& record : order_records_) {
        if (record.orderId == order_id) {
            record.binance_status = status;
            
            if (status == "FILLED" || status == "PARTIALLY_FILLED") {
                if (!executed_qty.empty()) {
                    record.execQty = executed_qty;
                }
                record.fill_time = std::chrono::steady_clock::now();
            }
            break;
        }
    }
}

std::vector<OrderTimer::OrderRecord> OrderTimer::get_updated_order_records() {
    std::lock_guard<std::mutex> lock(mutex_);

    if (g_shutdown_requested.load()) {
        std::cout << "[CSV] Shutdown detected - using cached statuses only\n";
        // Don't return early — still merge cached websocket updates below
    }

    // Apply WebSocket cache updates to the live order records
    for (auto& record : order_records_) {
        if (!record.orderId.empty() &&
            record.binance_status != "FILLED" &&
            record.binance_status != "CANCELED" &&
            record.binance_status != "EXPIRED") {

            auto it = order_status_cache_.find(record.orderId);
            if (it != order_status_cache_.end()) {
                const std::string& current_status = it->second;
                if (current_status != record.binance_status) {
                    std::cout << "[CSV UPDATE] Order " << record.orderId
                              << " status: " << record.binance_status
                              << " -> " << current_status << "\n";
                    record.binance_status = current_status;
                }
            }
        }
    }

    return order_records_; // return updated records
}





void OrderTimer::export_individual_times_csv(const std::string& filename)  {
    //std::lock_guard<std::mutex> lock(mutex_);
    
    std::cout<<"test 1"<<std::endl;
    // Use WebSocket-powered updated records
    auto updated_records = get_updated_order_records();
        std::cout<<"test 2"<<std::endl;
    std::ofstream file(filename);
    file << "\xEF\xBB\xBF"; // UTF-8 BOM
     std::cout<<"test 3"<<std::endl;
    // Header
    file << "Order,Created At(ms),Side,Price,Order ID,Custom Order ID,Original ID,"
         << "Order ID to Cancel,Exec Qty,Total Qty,TIF,Status,Binance Status,"
         << "Quote ID,Mid Price,Spread,Time(ms),Order Create Time,Retry,Fail Reason,"
         << "Fill Time,Fill Duration(ms)\n"; 
    
    for (size_t i = 0; i < updated_records.size(); ++i) {
        const auto& record = updated_records[i];
        auto created_time = std::chrono::system_clock::to_time_t(record.created_at_sys);
        auto created_ms = std::chrono::duration_cast<Duration>(
            record.created_at - batch_start_).count();
        
        // Format the time string
        char time_buf[26];
        ctime_r(&created_time, time_buf);
        std::string time_str(time_buf);
        if (!time_str.empty() && time_str.back() == '\n') {
            time_str.pop_back();
        }


      // Add fill time formatting
std::string fill_time_str = "";
if (record.fill_time != std::chrono::steady_clock::time_point()) {
    auto fill_time_sys = std::chrono::system_clock::now() + 
                        (record.fill_time - std::chrono::steady_clock::now());
    std::time_t fill_time_t = std::chrono::system_clock::to_time_t(fill_time_sys);
    char fill_buf[26];
    ctime_r(&fill_time_t, fill_buf);
    fill_time_str = std::string(fill_buf);
    if (!fill_time_str.empty() && fill_time_str.back() == '\n') {
        fill_time_str.pop_back();
    }
}



        
file << (i+1) << ","
     << created_ms << ","
     << record.side << ","
     << record.price << ","
     << record.orderId << ","
     << record.customOrderId << ","
     << record.original_id << ","
     << record.orderIdToCancel << ","
     << record.execQty << ","
     << record.totalQty << ","
     << record.timeInForce << ","
     << (record.success ? "SUCCESS" : "FAILED") << ","
     << record.binance_status << ","
     << record.quoteId << ","
     << record.mid_price << ","
     << record.spread << ","
     << record.duration.count() << ","
     << "\"" << time_str << "\","
     << (record.is_retry ? "YES" : "NO") << ","
     << "\"" << (record.success ? "" : record.fail_reason) << "\","
     << "\"" << fill_time_str << "\","  // ← Fill Time as readable timestamp
     << (record.fill_time != std::chrono::steady_clock::time_point() ? 
         std::chrono::duration_cast<Duration>(record.fill_time - record.created_at).count() : 0) << "\n";


                
    }
    
    file.close();
    std::cout << "Individual order times exported to: " << filename << "\n";
}


/*
// Add the fetch_executed_quantity function to ordertimer.cpp
std::string OrderTimer::fetch_executed_quantity(const std::string& order_id, const std::string& symbol) const {
    if (order_id.empty() || symbol.empty()) {
        return "";
    }
    
    std::cout << "[QTY FETCH] Fetching executed quantity for order " << order_id << "\n";
    
    const std::string API_KEY = "hyDGVZTKh3BYzLBrW7rwLbBJJD8kSck2BYnZ0lol9id1PPwLA5oqquF4UUqYHPmS";
    const std::string SECRET_KEY = "3FK38LZuhT8j2wBBLZTMQx4VXiBz1M3iiVTXBSaX4zUkwAi1uEFkaglsFlan3wyJ";
    
    CURL* curl;
    CURLcode res;
    std::string response;

    curl = curl_easy_init();
    if (!curl) {
        return "";
    }

    try {
        // Create timestamp and query
        auto timestamp = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        
        std::string query_string = "symbol=" + symbol + 
                                  "&orderId=" + order_id + 
                                  "&timestamp=" + std::to_string(timestamp) + 
                                  "&recvWindow=5000";
        
        std::string signature = generate_signature(SECRET_KEY, query_string);
        std::string full_query = query_string + "&signature=" + signature;
        
        std::string url = "https://testnet.binance.vision/api/v3/order?" + full_query;
        
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
        
        struct curl_slist* headers = NULL;
        headers = curl_slist_append(headers, ("X-MBX-APIKEY: " + API_KEY).c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "libcurl/1.0");
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 5L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
        
        res = curl_easy_perform(curl);
        
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);

        if (res != CURLE_OK) {
            std::cerr << "[QTY FETCH] CURL error: " << curl_easy_strerror(res) << "\n";
            return "";
        }

        // Parse response
        nlohmann::json response_json = nlohmann::json::parse(response);
        
        if (response_json.contains("executedQty")) {
            std::string executedQty = response_json["executedQty"];
            std::cout << "[QTY FETCH] Order " << order_id << " executed quantity: " << executedQty << "\n";
            return executedQty;
        } else if (response_json.contains("code")) {
            std::cerr << "[QTY FETCH] API error: " << response_json["msg"] << "\n";
        }
        
    } catch (const std::exception& e) {
        std::cerr << "[QTY FETCH] Exception: " << e.what() << "\n";
    }
    
    return "";
}
    */

void OrderTimer::export_statistics_csv(const std::string& filename)  {
    std::vector<Duration> filtered_times;
    int initial_success_count = 0;
    int initial_fail_count = 0;
    int retry_success_count = 0;
    int retry_fail_count = 0;
    
    {
        //std::lock_guard<std::mutex> lock(mutex_);
        
        if (order_records_.empty()) {
            std::cout << "No orders to export\n";
            return;
        }

         auto updated_records = get_updated_order_records();

        for (const auto& record : updated_records) {
            filtered_times.push_back(record.duration);
            
            if (record.is_retry) {
                record.success ? retry_success_count++ : retry_fail_count++;
            } else {
                record.success ? initial_success_count++ : initial_fail_count++;
            }
        }
    }

    if (filtered_times.empty()) {
        std::cout << "No valid order times to export\n";
        return;
    }

    double sum = std::accumulate(filtered_times.begin(), filtered_times.end(), 0.0,
        [](double acc, const Duration& d) { return acc + d.count(); });
    
    auto min = *std::min_element(filtered_times.begin(), filtered_times.end());
    auto max = *std::max_element(filtered_times.begin(), filtered_times.end());
    double avg = sum / filtered_times.size();
    
    double variance = 0;
    for (const auto& t : filtered_times) {
        variance += std::pow(t.count() - avg, 2);
    }
    double stddev = std::sqrt(variance / filtered_times.size());

    auto total_duration = std::chrono::duration_cast<Duration>(
        std::chrono::steady_clock::now() - batch_start_);

    std::ofstream file(filename);
    file << "\xEF\xBB\xBF"; // UTF-8 BOM
    
    // Header
    file << "Metric,Value\n";
    
    // Statistics
    file << "Total orders," << order_records_.size() << "\n";
    file << "Initial successes," << initial_success_count << "\n";
    file << "Initial failures," << initial_fail_count << "\n";
    file << "Retry successes," << retry_success_count << "\n";
    file << "Retry failures," << retry_fail_count << "\n";
    file << "Total successes," << (initial_success_count + retry_success_count) << "\n";
    file << "Total failures," << (initial_fail_count + retry_fail_count) << "\n";
    file << "Total duration (ms)," << total_duration.count() << "\n";
    file << "Average time (ms)," << std::fixed << std::setprecision(2) << avg << "\n";
    file << "Min time (ms)," << min.count() << "\n";
    file << "Max time (ms)," << max.count() << "\n";
    file << "Std deviation (ms)," << stddev << "\n";
    
    file.close();
    std::cout << "Order execution statistics exported to: " << filename << "\n";
}

void OrderTimer::export_operations_analysis_csv(const std::string& filename)  {
  //  std::lock_guard<std::mutex> lock(mutex_);
   auto updated_records = get_updated_order_records();
    
    std::ofstream file(filename);
    file << "\xEF\xBB\xBF"; // UTF-8 BOM
    
    // Header
    file << "Metric,Value\n";
    
    // Initialize counters
    int total_orders = 0;
    int orders_filled = 0;
    int orders_canceled = 0;
    int orders_partially_filled = 0;
    int orders_unfilled = 0;
    int buy_filled = 0;
    int sell_filled = 0;
    
    // Track quote IDs for filled orders
    std::unordered_map<std::string, int> quote_id_filled_count;
    
    // Analyze each order record
    for (const auto& record : updated_records) {
        total_orders++;
        
        // Check order status
        bool is_filled = (record.binance_status == "FILLED");
        bool is_partially_filled = (record.binance_status == "PARTIALLY_FILLED");
        bool is_canceled = (record.binance_status == "CANCELED" || 
                           record.binance_status == "EXPIRED" || 
                           record.binance_status.find("CANCEL") != std::string::npos);
        bool is_new = (record.binance_status == "NEW");
        
        if (is_filled) {
            orders_filled++;
            
            // Count by side
            if (record.side == "BUY" || record.side == "BID") {
                buy_filled++;
            } else if (record.side == "SELL" || record.side == "ASK") {
                sell_filled++;
            }
            
            // Track quote ID for filled orders
            if (!record.quoteId.empty()) {
                quote_id_filled_count[record.quoteId]++;
            }
        } else if (is_partially_filled) {
            orders_partially_filled++;
        } else if (is_canceled) {
            orders_canceled++;
        } else if (is_new) {
            orders_unfilled++;
        }
        
        // Also check execution quantity for additional status detection
        if (!is_filled && !is_partially_filled && !is_canceled && !is_new) {
            try {
                double exec_qty = std::stod(record.execQty);
                double total_qty = std::stod(record.totalQty);
                
                if (exec_qty > 0 && exec_qty < total_qty) {
                    orders_partially_filled++;
                } else if (exec_qty == total_qty && total_qty > 0) {
                    orders_filled++;
                    
                    // Count by side
                    if (record.side == "BUY" || record.side == "BID") {
                        buy_filled++;
                    } else if (record.side == "SELL" || record.side == "ASK") {
                        sell_filled++;
                    }
                    
                    // Track quote ID for filled orders
                    if (!record.quoteId.empty()) {
                        quote_id_filled_count[record.quoteId]++;
                    }
                } else if (exec_qty == 0 && total_qty > 0) {
                    orders_unfilled++;
                }
            } catch (...) {
                // If parsing fails, count as unfilled
                orders_unfilled++;
            }
        }
    }
    
// Calculate complete filled pairs
// Calculate complete filled pairs
int complete_filled_pairs = 0;
std::set<std::string> processed_pairs;

for (const auto& record : updated_records) {
    if (record.binance_status == "FILLED" && !record.quoteId.empty() && 
        !processed_pairs.count(record.quoteId)) {
        
        // Check if the other order with same quote ID also filled
        for (const auto& other_record : updated_records) {
            if (&record != &other_record && 
                other_record.quoteId == record.quoteId && 
                other_record.binance_status == "FILLED") {
                complete_filled_pairs++;
                processed_pairs.insert(record.quoteId);
                break;
            }
        }
    }
}
    
    // Calculate rates
    double fill_rate = total_orders > 0 ? (static_cast<double>(orders_filled) / total_orders * 100.0) : 0.0;
    double cancel_rate = total_orders > 0 ? (static_cast<double>(orders_canceled) / total_orders * 100.0) : 0.0;
    double unfilled_rate = total_orders > 0 ? (static_cast<double>(orders_unfilled) / total_orders * 100.0) : 0.0;
    double partial_fill_rate = total_orders > 0 ? (static_cast<double>(orders_partially_filled) / total_orders * 100.0) : 0.0;
    
    // Write statistics to CSV
    file << "Total number of orders," << total_orders << "\n";
    file << "Orders filled," << orders_filled << "\n";
    file << "Orders canceled," << orders_canceled << "\n";
    file << "Orders partially filled," << orders_partially_filled << "\n";
    file << "Orders unfilled," << orders_unfilled << "\n";
    file << "Number of buy filled," << buy_filled << "\n";
    file << "Number of sell filled," << sell_filled << "\n";
    file << "Number of complete filled pairs," << complete_filled_pairs << "\n";;
    
    // Rate metrics
    file << "Fill rate," << std::fixed << std::setprecision(4) << fill_rate << "%\n";
    file << "Cancel rate," << std::fixed << std::setprecision(4) << cancel_rate << "%\n";
    file << "Unfilled rate," << std::fixed << std::setprecision(4) << unfilled_rate << "%\n";
    file << "Partial fill rate," << std::fixed << std::setprecision(4) << partial_fill_rate << "%\n";
    
    // Additional calculated metrics
    file << "Buy/Sell ratio," << (sell_filled > 0 ? static_cast<double>(buy_filled) / sell_filled : 0.0) << "\n";
 
    
    file.close();
    std::cout << "Operations analysis exported to: " << filename << "\n";
    
    // Optional: Print summary to console
    std::cout << "\n=== Operations Analysis Summary ===\n";
    std::cout << "Total orders: " << total_orders << "\n";
    std::cout << "Filled: " << orders_filled << " (" << fill_rate << "%)\n";
    std::cout << "Canceled: " << orders_canceled << " (" << cancel_rate << "%)\n";
    std::cout << "Partially filled: " << orders_partially_filled << " (" << partial_fill_rate << "%)\n";
    std::cout << "Unfilled: " << orders_unfilled << " (" << unfilled_rate << "%)\n";
    std::cout << "Buy filled: " << buy_filled << "\n";
    std::cout << "Sell filled: " << sell_filled << "\n";
    std::cout <<  "Number of complete filled pairs," << complete_filled_pairs << "\n";;
    std::cout << "===================================\n";
}







/*
std::string OrderTimer::fetch_order_status(const std::string& order_id, const std::string& symbol) const {
    if (order_id.empty() || symbol.empty()) {
        return "";
    }
    
    const std::string API_KEY = "hyDGVZTKh3BYzLBrW7rwLbBJJD8kSck2BYnZ0lol9id1PPwLA5oqquF4UUqYHPmS";
    const std::string SECRET_KEY = "3FK38LZuhT8j2wBBLZTMQx4VXiBz1M3iiVTXBSaX4zUkwAi1uEFkaglsFlan3wyJ";
    
    CURL* curl;
    CURLcode res;
    std::string response;

    curl = curl_easy_init();
    if (!curl) {
        return "";
    }

    try {
        // Create timestamp and query
        auto timestamp = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        
        std::string query_string = "symbol=" + symbol + 
                                  "&orderId=" + order_id + 
                                  "&timestamp=" + std::to_string(timestamp) + 
                                  "&recvWindow=5000";
        
        // Generate signature (you'll need to implement this similar to your existing code)
        std::string signature = generate_signature(SECRET_KEY, query_string);
        std::string full_query = query_string + "&signature=" + signature;
        
        std::string url = "https://testnet.binance.vision/api/v3/order?" + full_query;
        
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
        
        // Add API key header
        struct curl_slist* headers = NULL;
        headers = curl_slist_append(headers, ("X-MBX-APIKEY: " + API_KEY).c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "libcurl/1.0");
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 5L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
        
        res = curl_easy_perform(curl);
        
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);

        if (res != CURLE_OK) {
            std::cerr << "CURL error fetching order status: " << curl_easy_strerror(res) << "\n";
            return "";
        }

        // Parse response
        nlohmann::json response_json = nlohmann::json::parse(response);
        
        if (response_json.contains("status")) {
            std::string status = response_json["status"];
           // std::cout << "[STATUS UPDATE] Order " << order_id << " current status: " << status << "\n";
            return status;
        } else if (response_json.contains("code")) {
            std::cerr << "API error fetching order status: " << response_json["msg"] << "\n";
        }
        
    } catch (const std::exception& e) {
        std::cerr << "Error fetching order status: " << e.what() << "\n";
    }
    
    return "";
}

std::string OrderTimer::generate_signature(const std::string& secret_key, const std::string& query_string) const {
    unsigned char* digest = HMAC(EVP_sha256(), 
                                secret_key.c_str(), static_cast<int>(secret_key.length()),
                                reinterpret_cast<const unsigned char*>(query_string.c_str()), 
                                static_cast<int>(query_string.length()),
                                NULL, NULL);
    
    if (!digest) {
        std::cerr << "HMAC failed\n";
        return "";
    }
    
    char mdString[65];
    for (int i = 0; i < 32; ++i) {
        sprintf(&mdString[i*2], "%02x", digest[i]);
    }
    mdString[64] = '\0';
    return std::string(mdString);
}*/