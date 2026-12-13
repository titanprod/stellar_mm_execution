#include "Strategy.hpp"
#include "atomic_trading_data.hpp"
#include "global_declarations_2.hpp"
#include "position_limit_manager.hpp"
#include "stellar_signer.hpp"
#include "stellar_tx_logger.hpp"
#include <chrono>
#include <cmath>
#include <ctime>
#include <curl/curl.h>
#include <future>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <nlohmann/json.hpp>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

extern std::shared_ptr<StellarTxLogger> g_shared_tx_logger;

namespace {
    constexpr const char* HORIZON_TESTNET_URL = "https://horizon-testnet.stellar.org";
    constexpr const char* STELLAR_PUBLIC_KEY = "GCCZV7T3DPRNW3HTTM6OCVTAUMJ4BASKQWSXECRRTZKJDFTJJVEZTFU3";
    constexpr const char* STELLAR_SECRET_KEY = "SDOJQXQRC4DQAFYRJY6JGTQYR2EL434HN3K3H2V5DPUSUFGRID22N7PE";
    constexpr const char* USDC_TESTNET_ISSUER = "GBBD47IF6LWK7P7MDEVSCWR7DPUWV3NY3DTQEVFL4NAT4AQH3ZLLFLA5";
    constexpr const char* STELLAR_TESTNET_PASSPHRASE = "Test SDF Network ; September 2015";

    struct OrderMeta {
        std::string side;
        double price = 0.0;
        int64_t offer_id = 0;
    };

    double lgn_pnl_adjustment = 0.0;
    std::mutex g_offer_meta_mutex;
    std::unordered_map<std::string, OrderMeta> g_tx_hash_to_meta;
    std::unordered_set<int64_t> g_canceled_offer_ids;

    size_t CurlWriteToString(void* contents, size_t size, size_t nmemb, std::string* response) {
        size_t totalSize = size * nmemb;
        response->append(static_cast<char*>(contents), totalSize);
        return totalSize;
    }

    // Builds and signs a base64 TransactionEnvelope XDR (ENVELOPE_TYPE_TX = 2)
    // using libsodium Ed25519 + OpenSSL SHA-256.
    bool build_signed_stellar_order_xdr(
        const std::string& side,
        double price,
        const std::string& amount_str,
        int64_t offer_id,
        bool allow_zero_amount,
        std::string& out_signed_xdr_b64,
        std::string& out_detail)
    {
        out_signed_xdr_b64.clear();
        out_detail.clear();

        std::array<uint8_t, crypto_sign_PUBLICKEYBYTES> pk{};
        std::array<uint8_t, crypto_sign_SECRETKEYBYTES> sk{};
        if (!stellar_crypto::keypair_from_strkey_seed(STELLAR_SECRET_KEY, pk, sk)) {
            out_detail = "invalid_strkey_seed";
            return false;
        }

        int64_t next_seq = 0;
        if (!stellar_crypto::fetch_next_horizon_sequence(
                HORIZON_TESTNET_URL, STELLAR_PUBLIC_KEY, next_seq)) {
            sodium_memzero(sk.data(), sk.size());
            out_detail = "horizon_seq_fetch_failed";
            return false;
        }

        double amount_val = allow_zero_amount ? 0.0 : 1.0;
        if (!allow_zero_amount) {
            try {
                amount_val = std::stod(amount_str);
            } catch (...) {
                amount_val = 1.0;
            }
        }

        std::vector<uint8_t> tx_body_xdr;
        if (!stellar_crypto::build_offer_tx_body_xdr(
                pk, next_seq, side, price, amount_val, USDC_TESTNET_ISSUER,
                offer_id, allow_zero_amount, tx_body_xdr)) {
            sodium_memzero(sk.data(), sk.size());
            out_detail = "xdr_tx_body_encode_failed";
            return false;
        }

        auto tx_hash = stellar_crypto::compute_tx_hash(STELLAR_TESTNET_PASSPHRASE, tx_body_xdr);
        std::array<uint8_t, 4> hint{};
        std::array<uint8_t, crypto_sign_BYTES> sig{};
        if (!stellar_crypto::sign_tx_hash_ed25519(tx_hash, pk, sk, hint, sig)) {
            sodium_memzero(sk.data(), sk.size());
            out_detail = "ed25519_sign_failed";
            return false;
        }

        sodium_memzero(sk.data(), sk.size());

        // TransactionEnvelope union discriminant: ENVELOPE_TYPE_TX = 2
        // Followed by TransactionV1Envelope: [tx_body_xdr][signatures_len=1][hint(4)][sig_len=64][sig(64)]
        std::vector<uint8_t> envelope_xdr;
        envelope_xdr.reserve(4 + tx_body_xdr.size() + 4 + 4 + 4 + sig.size());
        stellar_crypto::xdr_write_u32(envelope_xdr, 2);
        stellar_crypto::xdr_write_bytes(envelope_xdr, tx_body_xdr.data(), tx_body_xdr.size());
        stellar_crypto::xdr_write_u32(envelope_xdr, 1);
        stellar_crypto::xdr_write_bytes(envelope_xdr, hint.data(), hint.size());
        stellar_crypto::xdr_write_u32(envelope_xdr, static_cast<uint32_t>(sig.size()));
        stellar_crypto::xdr_write_bytes(envelope_xdr, sig.data(), sig.size());

        out_signed_xdr_b64 = stellar_crypto::base64_encode(envelope_xdr.data(), envelope_xdr.size());
        return !out_signed_xdr_b64.empty();
    }

    // Submits a base64-encoded, signed Stellar TransactionEnvelope XDR to Horizon.
    // Returns true only when HTTP 2xx is returned, `successful == true`, and `hash` is non-empty.
    bool post_signed_xdr_to_horizon(
        const std::string& horizon_url,
        const std::string& signed_tx_base64_xdr,
        std::string& out_tx_hash,
        int64_t& out_offer_id,
        std::string& out_detail)
    {
        out_tx_hash.clear();
        out_offer_id = 0;
        out_detail.clear();

        if (signed_tx_base64_xdr.empty()) {
            out_detail = "missing_signed_xdr_tx";
            return false;
        }

        CURL* curl = curl_easy_init();
        if (!curl) {
            out_detail = "curl_init_failed";
            return false;
        }

        char* escaped_tx = curl_easy_escape(
            curl, signed_tx_base64_xdr.c_str(), static_cast<int>(signed_tx_base64_xdr.size()));
        if (!escaped_tx) {
            curl_easy_cleanup(curl);
            out_detail = "curl_escape_failed";
            return false;
        }

        std::string post_fields = std::string("tx=") + escaped_tx;
        curl_free(escaped_tx);

        std::string endpoint = horizon_url + "/transactions";
        std::string response_body;
        long http_code = 0;

        curl_easy_setopt(curl, CURLOPT_URL, endpoint.c_str());
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, post_fields.c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, CurlWriteToString);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response_body);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "libcurl/1.0");
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);

        CURLcode res = curl_easy_perform(curl);
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
        curl_easy_cleanup(curl);

        if (res != CURLE_OK) {
            out_detail = std::string("curl_error:") + curl_easy_strerror(res);
            return false;
        }

        if (response_body.empty()) {
            out_detail = "empty_horizon_response(http=" + std::to_string(http_code) + ")";
            return false;
        }

        try {
            auto j = nlohmann::json::parse(response_body);
            bool successful = j.value("successful", false);
            out_tx_hash = j.value("hash", "");

            if (j.contains("ledger") && !j["ledger"].is_null()) {
                out_detail = "ledger=" + std::to_string(j["ledger"].get<long long>());
            }

            if (http_code < 200 || http_code >= 300 || !successful) {
                if (j.contains("extras") && j["extras"].contains("result_codes")) {
                    out_detail += (out_detail.empty() ? "" : ";") +
                                  j["extras"]["result_codes"].dump();
                } else if (out_detail.empty()) {
                    out_detail = "http=" + std::to_string(http_code) + ";successful=false";
                }
                return false;
            }

            if (out_tx_hash.empty()) {
                out_detail = "missing_tx_hash";
                return false;
            }

            if (j.contains("result_xdr") && j["result_xdr"].is_string()) {
                out_offer_id = stellar_crypto::extract_offer_id_from_result_xdr(
                    j["result_xdr"].get<std::string>());
            }

            return true;
        } catch (const std::exception& e) {
            out_detail = std::string("json_parse_error:") + e.what();
            return false;
        }
    }
}

std::shared_ptr<Strategy> Strategy::create(
    std::vector<std::shared_ptr<BinanceSession>> sessions,
    OrderTimer& timer,
    const std::string& api_key,
    const std::string& secret_key,
    const std::string& symbol,
    CompletionCallback on_complete,
    std::shared_ptr<BinanceSession> retry_session,
    std::shared_ptr<AtomicTradingData> trading_data,
    std::shared_ptr<PositionLimitManager> position_manager)
{
    return std::shared_ptr<Strategy>(new Strategy(
        std::move(sessions),
        timer,
        api_key,
        secret_key,
        symbol,
        std::move(on_complete),
        std::move(retry_session),
        std::move(trading_data),
        std::move(position_manager)
    ));
}

Strategy::Strategy(
    std::vector<std::shared_ptr<BinanceSession>> sessions,
    OrderTimer& timer,
    const std::string& api_key,
    const std::string& secret_key,
    const std::string& symbol,
    CompletionCallback on_complete,
    std::shared_ptr<BinanceSession> retry_session,
    std::shared_ptr<AtomicTradingData> trading_data,
    std::shared_ptr<PositionLimitManager> position_manager)
    : sessions_(std::move(sessions)),
      timer_(timer),
      api_key_(api_key),
      secret_key_(secret_key),
      symbol_(symbol),
      on_complete_(std::move(on_complete)),
      retry_creation_session_(retry_session),
      retry_cancellation_session_(retry_session),
      trading_data_(std::move(trading_data)),
      position_manager_(std::move(position_manager))
{
    order_sequencer_.start();
    std::cout << "[STRATEGY] Sequencer started (Stellar XLM/USDC Target 1)\n";
}

void Strategy::set_on_complete(CompletionCallback cb) {
    on_complete_ = std::move(cb);
}

void Strategy::stop_sequencer() {
    order_sequencer_.stop();
}

double Strategy::format_price(double price) const {
    double rounded = std::round(price * 10000.0) / 10000.0;
    std::stringstream ss;
    ss << std::fixed << std::setprecision(4) << rounded;
    return std::stod(ss.str());
}

std::string Strategy::generate_hmac_signature(const std::string& /*key*/, const std::string& /*data*/) const {
    return "";
}

void Strategy::execute_lgn() {
    // Rebalance disabled per user request: only standard BUY/SELL orders are placed.
    (void)lgn_pnl_adjustment;

    {
        std::lock_guard<std::mutex> lock(lgn_mutex_);
        lgn_order1_filled_ = false;
        lgn_order2_filled_ = false;
        lgn_cancellation_scheduled_ = false;
        lgn_current_order1_id_.clear();
        lgn_current_order2_id_.clear();
    }

    double current_bid = 0.0, current_ask = 0.0, current_mid = 0.0;
    std::string current_quote_id;

    if (trading_data_) {
        double bid = 0.0, mid = 0.0, ask = 0.0;
        uint64_t bid_ts = 0, ask_ts = 0;
        if (AtomicTradingDataManager::read_bid_data(trading_data_.get(), bid, mid, bid_ts)) {
            current_bid = bid;
            current_mid = mid;
        }
        if (AtomicTradingDataManager::read_ask_data(trading_data_.get(), ask, mid, ask_ts)) {
            current_ask = ask;
            if (current_mid == 0.0) current_mid = mid;
        }
        current_quote_id = trading_data_->current_quote_id;
    }

    if (current_bid <= 0.0 || current_ask <= 0.0) {
        std::cout << "[LGN SKIP] Invalid spread in shared memory: bid="
                  << current_bid << ", ask=" << current_ask << "\n";
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        return;
    }

    lgn_running_ = true;

    double adjusted_bid = format_price(current_bid);
    double adjusted_ask = format_price(current_ask);

    auto start_time_sys = std::chrono::system_clock::now();
    std::time_t start_time_t = std::chrono::system_clock::to_time_t(start_time_sys);
    std::cout << "[LGN] Creating Stellar orders at: " << std::ctime(&start_time_t)
              << "BID: " << adjusted_bid << " | ASK: " << adjusted_ask << "\n";

    create_order_lgn(0, "BUY", adjusted_bid, current_mid, TimeInForce::GTC, current_quote_id);
    create_order_lgn(1, "SELL", adjusted_ask, current_mid, TimeInForce::GTC, current_quote_id);
    std::this_thread::sleep_for(std::chrono::milliseconds(800));

    auto start_time = std::chrono::steady_clock::now();
    const std::chrono::seconds timeout_duration(60);

    bool cycle_done = false;
    while (!g_shutdown_requested.load() && !cycle_done) {
        auto now = std::chrono::steady_clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - start_time);

        if (lgn_order1_filled_ && lgn_order2_filled_) {
            cycle_done = true;
            break;
        }

        if ((lgn_order1_filled_ || lgn_order2_filled_) && !lgn_cancellation_scheduled_) {
            std::vector<std::string> order_to_cancel;
            {
                std::lock_guard<std::mutex> lock(lgn_mutex_);
                if (!lgn_order1_filled_ && !lgn_current_order1_id_.empty()) {
                    order_to_cancel.push_back(lgn_current_order1_id_);
                }
                if (!lgn_order2_filled_ && !lgn_current_order2_id_.empty()) {
                    order_to_cancel.push_back(lgn_current_order2_id_);
                }
            }
            if (!order_to_cancel.empty()) {
                cancel_orders_async(order_to_cancel);
            }
            lgn_cancellation_scheduled_ = true;
            cycle_done = true;
            break;
        }

        if (!lgn_order1_filled_ && !lgn_order2_filled_ && elapsed >= timeout_duration) {
            std::vector<std::string> orders_to_cancel;
            {
                std::lock_guard<std::mutex> lock(lgn_mutex_);
                if (!lgn_current_order1_id_.empty()) orders_to_cancel.push_back(lgn_current_order1_id_);
                if (!lgn_current_order2_id_.empty()) orders_to_cancel.push_back(lgn_current_order2_id_);
            }
            if (!orders_to_cancel.empty()) {
                cancel_orders_async(orders_to_cancel);
            }
            cycle_done = true;
            break;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
}

void Strategy::create_order_lgn(int /*index*/, const std::string& side, double price,
                                double mid_price, const std::string& /*tif*/,
                                const std::string& /*quoteId*/) {
    try {
        if (order_sequencer_.is_congested()) {
            order_sequencer_.reset();
            return;
        }

        auto self = shared_from_this();
        order_sequencer_.enqueue([self, side, price, mid_price]() {
            auto t0 = std::chrono::steady_clock::now();
            std::ostringstream price_ss;
            price_ss << std::fixed << std::setprecision(4) << price;
            std::string price_str = price_ss.str();
            std::string amount_str = "1.0";

            std::string signed_xdr_tx;
            std::string build_detail;
            bool built = build_signed_stellar_order_xdr(
                side, price, amount_str, 0 /*offer_id*/, false /*allow_zero_amount*/,
                signed_xdr_tx, build_detail);

            std::string tx_hash;
            int64_t created_offer_id = 0;
            std::string detail = build_detail;
            bool ok = false;
            if (built) {
                ok = post_signed_xdr_to_horizon(
                    HORIZON_TESTNET_URL, signed_xdr_tx, tx_hash, created_offer_id, detail);
            }

            auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count();

            StellarTxRecord rec;
            rec.tx_hash = tx_hash;
            rec.timestamp_utc = StellarTxLogger::current_utc_timestamp();
            rec.status = ok ? "SUCCESS" : "FAILED";
            rec.side = side;
            rec.asset_pair = "XLM/USDC";
            rec.price = price_str;
            rec.amount = amount_str;
            rec.mid_price = mid_price;
            rec.duration_ms = elapsed_ms;
            rec.detail = detail + (created_offer_id > 0 ? (";offer_id=" + std::to_string(created_offer_id)) : "");
            if (g_shared_tx_logger) {
                g_shared_tx_logger->record(rec);
            }

            std::cout << "[STELLAR TX] Side=" << side
                      << " | Status=" << rec.status
                      << " | Hash=" << (rec.tx_hash.empty() ? "NONE" : rec.tx_hash)
                      << " | OfferId=" << created_offer_id
                      << " | Time=" << rec.timestamp_utc
                      << " | Price=" << rec.price
                      << " | Detail=" << rec.detail << "\n";

            if (ok && !tx_hash.empty()) {
                {
                    std::lock_guard<std::mutex> meta_lock(g_offer_meta_mutex);
                    g_tx_hash_to_meta[tx_hash] = OrderMeta{side, price, created_offer_id};
                }
                if (created_offer_id > 0) {
                    std::lock_guard<std::mutex> lock(self->lgn_mutex_);
                    if (side == "BUY") self->lgn_current_order1_id_ = tx_hash;
                    else if (side == "SELL") self->lgn_current_order2_id_ = tx_hash;
                }
            }
        });
    } catch (...) {
        std::cerr << "[LGN STRATEGY] Failed to enqueue Stellar order\n";
    }
}

void Strategy::cancel_orders_async(const std::vector<std::string>& order_ids) {
    auto self = shared_from_this();
    auto order_ids_copy = std::make_shared<std::vector<std::string>>(order_ids);
    double current_mid = 0.0;
    if (trading_data_) {
        current_mid = trading_data_->mid_price.load(std::memory_order_acquire);
    }

    for (const auto& ref_tx_hash : *order_ids_copy) {
        auto t0 = std::chrono::steady_clock::now();
        OrderMeta meta{"SELL", 0.01, 0};
        {
            std::lock_guard<std::mutex> meta_lock(g_offer_meta_mutex);
            auto it = g_tx_hash_to_meta.find(ref_tx_hash);
            if (it != g_tx_hash_to_meta.end()) {
                meta = it->second;
            }
        }

        int64_t offer_id = meta.offer_id;
        bool already_canceled = false;
        if (offer_id > 0) {
            std::lock_guard<std::mutex> meta_lock(g_offer_meta_mutex);
            already_canceled = (g_canceled_offer_ids.find(offer_id) != g_canceled_offer_ids.end());
        }

        bool still_open = (offer_id > 0 && !already_canceled)
            ? stellar_crypto::is_offer_still_open(HORIZON_TESTNET_URL, STELLAR_PUBLIC_KEY, offer_id)
            : false;

        if (offer_id <= 0 || already_canceled || !still_open) {
            auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count();
            StellarTxRecord rec;
            rec.tx_hash = ref_tx_hash;
            rec.timestamp_utc = StellarTxLogger::current_utc_timestamp();
            rec.status = "SKIPPED";
            rec.side = "CANCEL";
            rec.asset_pair = "XLM/USDC";
            rec.price = "0.0000";
            rec.amount = "0.0";
            rec.mid_price = current_mid;
            rec.duration_ms = elapsed_ms;
            rec.detail = "no_live_offer_on_book;offer_id=" + std::to_string(offer_id) +
                         ";ref_tx=" + ref_tx_hash;

            std::cout << "[STELLAR CANCEL] Status=" << rec.status
                      << " | RefTx=" << ref_tx_hash
                      << " | OfferId=" << offer_id
                      << " | Detail=" << rec.detail << "\n";
            if (g_shared_tx_logger) {
                g_shared_tx_logger->record(rec);
            }
            continue;
        }

        {
            std::lock_guard<std::mutex> meta_lock(g_offer_meta_mutex);
            g_canceled_offer_ids.insert(offer_id);
        }

        auto c0 = std::chrono::steady_clock::now();
        std::cout << "[STELLAR CANCEL] Submitting cancel for ref_tx=" << ref_tx_hash
                  << " side=" << meta.side << " offer_id=" << offer_id << "\n";

        std::string signed_xdr_tx;
        std::string build_detail;
        bool built = build_signed_stellar_order_xdr(
            meta.side, meta.price, "0.0", offer_id, true /*allow_zero_amount*/,
            signed_xdr_tx, build_detail);

        std::string cancel_tx_hash;
        int64_t unused_offer_id = 0;
        std::string detail = build_detail;
        bool ok = false;
        if (built) {
            ok = post_signed_xdr_to_horizon(
                HORIZON_TESTNET_URL, signed_xdr_tx, cancel_tx_hash, unused_offer_id, detail);
        }

        auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - c0).count();

        StellarTxRecord rec;
        rec.tx_hash = cancel_tx_hash;
        rec.timestamp_utc = StellarTxLogger::current_utc_timestamp();
        rec.status = ok ? "SUCCESS" : "FAILED";
        rec.side = "CANCEL";
        rec.asset_pair = "XLM/USDC";
        rec.price = "0.0000";
        rec.amount = "0.0";
        rec.mid_price = current_mid;
        rec.duration_ms = elapsed_ms;
        rec.detail = (detail.empty() ? "cancel_tx" : detail) +
                     ";offer_id=" + std::to_string(offer_id) +
                     ";ref_tx=" + ref_tx_hash;

        std::cout << "[STELLAR CANCEL] Status=" << rec.status
                  << " | Hash=" << (rec.tx_hash.empty() ? "NONE" : rec.tx_hash)
                  << " | Time=" << rec.timestamp_utc
                  << " | DurationMs=" << rec.duration_ms
                  << " | Detail=" << rec.detail << "\n";

        if (g_shared_tx_logger) {
            g_shared_tx_logger->record(rec);
        }
    }
}

void Strategy::start_cleanup_cancellation() {
    cleanup_cancellation_thread_ = std::thread([this]() {
        order_sequencer_.stop();
        cancel_all_pending_orders();
        cleaning_cancel_complete_ = true;
    });
}

void Strategy::cancel_all_pending_orders() {
    std::vector<std::string> orders_to_cancel;
    {
        std::lock_guard<std::mutex> lock(order_mutex_);
        orders_to_cancel.assign(recent_order_ids_.begin(), recent_order_ids_.end());
        recent_order_ids_.clear();
    }
    for (const auto& id : orders_to_cancel) {
        cancel_order_immediately(id);
    }
}

void Strategy::cancel_order_immediately(const std::string& order_id) {
    std::cout << "[STELLAR CLEANUP] Tx hash ref: " << order_id << "\n";
}

void Strategy::on_websocket_order_update(const std::string& order_id, const std::string& status) {
    std::lock_guard<std::mutex> lock(lgn_mutex_);
    if (order_id == lgn_current_order1_id_ && (status == "FILLED" || status == "SUCCESS")) {
        lgn_order1_filled_ = true;
        lgn_order1_fill_time_ = std::chrono::steady_clock::now();
    } else if (order_id == lgn_current_order2_id_ && (status == "FILLED" || status == "SUCCESS")) {
        lgn_order2_filled_ = true;
        lgn_order2_fill_time_ = std::chrono::steady_clock::now();
    }
}

void Strategy::on_sessions_disconnected() {
    std::lock_guard<std::mutex> lock(session_state_mutex_);
    sessions_connected_ = false;
}

void Strategy::on_sessions_reconnected() {
    {
        std::lock_guard<std::mutex> lock(session_state_mutex_);
        sessions_connected_ = true;
    }
    session_state_cv_.notify_all();
}

void Strategy::wait_for_sessions() {
    std::unique_lock<std::mutex> lock(session_state_mutex_);
    session_state_cv_.wait(lock, [this]() {
        return sessions_connected_ || shutdown_.load();
    });
}

void Strategy::execute_alpha_rebalance(double /*quantity*/) {
    // Rebalance disabled per user request; no rebalance transactions submitted or logged.
}