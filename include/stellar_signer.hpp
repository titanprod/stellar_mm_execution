#ifndef STELLAR_SIGNER_HPP
#define STELLAR_SIGNER_HPP

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <curl/curl.h>
#include <iostream>
#include <nlohmann/json.hpp>
#include <numeric>
#include <openssl/bio.h>
#include <openssl/buffer.h>
#include <openssl/evp.h>
#include <sodium.h>
#include <string>
#include <vector>

namespace stellar_crypto {

inline bool ensure_sodium_init() {
    static const bool ok = (sodium_init() >= 0);
    return ok;
}

inline std::vector<uint8_t> sha256_bytes(const uint8_t* data, size_t len) {
    std::vector<uint8_t> out(EVP_MAX_MD_SIZE);
    unsigned int out_len = 0;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (!ctx) return {};
    if (EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) != 1 ||
        EVP_DigestUpdate(ctx, data, len) != 1 ||
        EVP_DigestFinal_ex(ctx, out.data(), &out_len) != 1) {
        EVP_MD_CTX_free(ctx);
        return {};
    }
    EVP_MD_CTX_free(ctx);
    out.resize(out_len);
    return out;
}

inline std::vector<uint8_t> sha256_string(const std::string& s) {
    return sha256_bytes(reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

inline std::string base64_encode(const uint8_t* data, size_t len) {
    BIO* b64 = BIO_new(BIO_f_base64());
    BIO_set_flags(b64, BIO_FLAGS_BASE64_NO_NL);
    BIO* mem = BIO_new(BIO_s_mem());
    b64 = BIO_push(b64, mem);
    BIO_write(b64, data, static_cast<int>(len));
    BIO_flush(b64);

    BUF_MEM* bptr = nullptr;
    BIO_get_mem_ptr(b64, &bptr);
    std::string out(bptr ? bptr->data : "", bptr ? bptr->length : 0);
    BIO_free_all(b64);
    return out;
}

inline std::vector<uint8_t> base64_decode(const std::string& b64_str) {
    if (b64_str.empty()) return {};
    BIO* b64 = BIO_new(BIO_f_base64());
    BIO_set_flags(b64, BIO_FLAGS_BASE64_NO_NL);
    BIO* mem = BIO_new_mem_buf(b64_str.data(), static_cast<int>(b64_str.size()));
    b64 = BIO_push(b64, mem);

    std::vector<uint8_t> out(b64_str.size());
    int decoded_len = BIO_read(b64, out.data(), static_cast<int>(out.size()));
    BIO_free_all(b64);
    if (decoded_len <= 0) return {};
    out.resize(static_cast<size_t>(decoded_len));
    return out;
}

// Stellar StrKey CRC16-XModem (poly 0x1021, init 0x0000), returned as 2 little-endian bytes
inline std::array<uint8_t, 2> crc16_xmodem_le(const uint8_t* data, size_t len) {
    uint16_t crc = 0x0000;
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint16_t>(data[i]) << 8;
        for (int bit = 0; bit < 8; ++bit) {
            if (crc & 0x8000) {
                crc = static_cast<uint16_t>((crc << 1) ^ 0x1021);
            } else {
                crc = static_cast<uint16_t>(crc << 1);
            }
        }
    }
    return {
        static_cast<uint8_t>(crc & 0xFF),
        static_cast<uint8_t>((crc >> 8) & 0xFF)
    };
}

inline bool base32_decode_rfc4648(const std::string& input, std::vector<uint8_t>& out) {
    static constexpr const char* ALPHABET = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
    int8_t map[256];
    std::memset(map, -1, sizeof(map));
    for (int i = 0; i < 32; ++i) {
        map[static_cast<uint8_t>(ALPHABET[i])] = static_cast<int8_t>(i);
    }

    out.clear();
    uint32_t buffer = 0;
    int bits_left = 0;

    for (char ch : input) {
        if (ch == '=') break;
        int8_t val = map[static_cast<uint8_t>(ch)];
        if (val < 0) return false;
        buffer = (buffer << 5) | static_cast<uint32_t>(val);
        bits_left += 5;
        if (bits_left >= 8) {
            bits_left -= 8;
            out.push_back(static_cast<uint8_t>((buffer >> bits_left) & 0xFF));
        }
    }
    return true;
}

// Decodes a 56-char Stellar StrKey public key ("G...", version byte 6 << 3 = 48) into 32 raw bytes
inline bool pubkey_from_strkey_account(
    const std::string& strkey_account,
    std::array<uint8_t, 32>& out_raw_pk)
{
    std::vector<uint8_t> raw;
    if (!base32_decode_rfc4648(strkey_account, raw) || raw.size() != 35) {
        return false;
    }

    constexpr uint8_t VERSION_ACCOUNT_ID = (6 << 3); // 48 ('G')
    if (raw[0] != VERSION_ACCOUNT_ID) return false;

    auto expected_crc = crc16_xmodem_le(raw.data(), 33);
    if (raw[33] != expected_crc[0] || raw[34] != expected_crc[1]) {
        return false;
    }

    std::memcpy(out_raw_pk.data(), raw.data() + 1, 32);
    return true;
}

// Decodes a 56-char Stellar StrKey seed ("S...", version byte 18 << 3 = 144)
// and derives the libsodium Ed25519 32-byte public key + 64-byte secret key.
inline bool keypair_from_strkey_seed(
    const std::string& strkey_seed,
    std::array<uint8_t, crypto_sign_PUBLICKEYBYTES>& out_pk,
    std::array<uint8_t, crypto_sign_SECRETKEYBYTES>& out_sk)
{
    if (!ensure_sodium_init()) return false;

    std::vector<uint8_t> raw;
    if (!base32_decode_rfc4648(strkey_seed, raw) || raw.size() != 35) {
        return false;
    }

    constexpr uint8_t VERSION_SEED = (18 << 3); // 144 ('S')
    if (raw[0] != VERSION_SEED) return false;

    auto expected_crc = crc16_xmodem_le(raw.data(), 33);
    if (raw[33] != expected_crc[0] || raw[34] != expected_crc[1]) {
        return false;
    }

    crypto_sign_seed_keypair(out_pk.data(), out_sk.data(), raw.data() + 1);
    sodium_memzero(raw.data(), raw.size());
    return true;
}

// Big-endian XDR primitive helpers
inline void xdr_write_u32(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    buf.push_back(static_cast<uint8_t>(v & 0xFF));
}

inline void xdr_write_i32(std::vector<uint8_t>& buf, int32_t v) {
    xdr_write_u32(buf, static_cast<uint32_t>(v));
}

inline void xdr_write_i64(std::vector<uint8_t>& buf, int64_t v) {
    uint64_t u = static_cast<uint64_t>(v);
    for (int i = 7; i >= 0; --i) {
        buf.push_back(static_cast<uint8_t>((u >> (i * 8)) & 0xFF));
    }
}

inline void xdr_write_bytes(std::vector<uint8_t>& buf, const uint8_t* data, size_t len) {
    buf.insert(buf.end(), data, data + len);
}

inline bool xdr_read_i32(const std::vector<uint8_t>& buf, size_t& pos, int32_t& out) {
    if (pos + 4 > buf.size()) return false;
    uint32_t u = (static_cast<uint32_t>(buf[pos]) << 24) |
                 (static_cast<uint32_t>(buf[pos + 1]) << 16) |
                 (static_cast<uint32_t>(buf[pos + 2]) << 8) |
                 (static_cast<uint32_t>(buf[pos + 3]));
    pos += 4;
    out = static_cast<int32_t>(u);
    return true;
}

inline bool xdr_read_u32(const std::vector<uint8_t>& buf, size_t& pos, uint32_t& out) {
    int32_t s = 0;
    if (!xdr_read_i32(buf, pos, s)) return false;
    out = static_cast<uint32_t>(s);
    return true;
}

inline bool xdr_read_i64(const std::vector<uint8_t>& buf, size_t& pos, int64_t& out) {
    if (pos + 8 > buf.size()) return false;
    uint64_t u = 0;
    for (int i = 0; i < 8; ++i) {
        u = (u << 8) | static_cast<uint64_t>(buf[pos + i]);
    }
    pos += 8;
    out = static_cast<int64_t>(u);
    return true;
}

inline bool xdr_skip_asset(const std::vector<uint8_t>& buf, size_t& pos) {
    int32_t asset_type = 0;
    if (!xdr_read_i32(buf, pos, asset_type)) return false;
    if (asset_type == 0) {
        return true; // ASSET_TYPE_NATIVE
    }
    if (asset_type == 1) {
        if (pos + 40 > buf.size()) return false;
        pos += 40;
        return true;
    }
    if (asset_type == 2) {
        if (pos + 48 > buf.size()) return false;
        pos += 48;
        return true;
    }
    return false;
}

inline bool xdr_skip_claim_atom(const std::vector<uint8_t>& buf, size_t& pos) {
    int32_t atom_type = 0;
    if (!xdr_read_i32(buf, pos, atom_type)) return false;
    if (atom_type == 0) {
        if (pos + 40 > buf.size()) return false;
        pos += 40;
        int64_t amt = 0;
        if (!xdr_skip_asset(buf, pos) || !xdr_read_i64(buf, pos, amt)) return false;
        if (!xdr_skip_asset(buf, pos) || !xdr_read_i64(buf, pos, amt)) return false;
        return true;
    }
    if (atom_type == 1 || atom_type == 2) {
        if (pos + 44 > buf.size()) return false;
        pos += 44;
        int64_t amt = 0;
        if (!xdr_skip_asset(buf, pos) || !xdr_read_i64(buf, pos, amt)) return false;
        if (!xdr_skip_asset(buf, pos) || !xdr_read_i64(buf, pos, amt)) return false;
        return true;
    }
    if (atom_type == 3) {
        if (pos + 32 > buf.size()) return false;
        pos += 32;
        int64_t amt = 0;
        if (!xdr_skip_asset(buf, pos) || !xdr_read_i64(buf, pos, amt)) return false;
        if (!xdr_skip_asset(buf, pos) || !xdr_read_i64(buf, pos, amt)) return false;
        return true;
    }
    return false;
}

inline int64_t extract_offer_id_from_result_xdr(const std::string& result_xdr_b64) {
    auto raw = base64_decode(result_xdr_b64);
    if (raw.size() < 28) return 0;

    size_t pos = 0;
    int64_t fee_charged = 0;
    int32_t tx_result_code = 0;
    if (!xdr_read_i64(raw, pos, fee_charged) || !xdr_read_i32(raw, pos, tx_result_code)) {
        return 0;
    }
    (void)fee_charged;
    if (tx_result_code != 0) return 0;

    uint32_t op_count = 0;
    if (!xdr_read_u32(raw, pos, op_count) || op_count == 0) return 0;

    int32_t op_result_code = 0;
    if (!xdr_read_i32(raw, pos, op_result_code) || op_result_code != 0) {
        return 0;
    }

    int32_t inner_op_type = 0;
    int32_t manage_offer_code = 0;
    if (!xdr_read_i32(raw, pos, inner_op_type) || !xdr_read_i32(raw, pos, manage_offer_code)) {
        return 0;
    }
    if ((inner_op_type != 3 && inner_op_type != 12) || manage_offer_code != 0) {
        return 0;
    }

    uint32_t n_claimed = 0;
    if (!xdr_read_u32(raw, pos, n_claimed)) return 0;
    for (uint32_t i = 0; i < n_claimed; ++i) {
        if (!xdr_skip_claim_atom(raw, pos)) return 0;
    }

    int32_t effect_type = 0;
    if (!xdr_read_i32(raw, pos, effect_type)) return 0;

    if (effect_type != 0 && effect_type != 1) {
        return 0;
    }

    if (pos + 44 > raw.size()) return 0;
    pos += 36;
    int64_t offer_id = 0;
    if (!xdr_read_i64(raw, pos, offer_id)) return 0;
    return offer_id;
}

inline void xdr_write_ed25519_key(std::vector<uint8_t>& buf, const std::array<uint8_t, 32>& pk) {
    xdr_write_u32(buf, 0);
    xdr_write_bytes(buf, pk.data(), pk.size());
}

inline void xdr_write_native_asset(std::vector<uint8_t>& buf) {
    xdr_write_u32(buf, 0);
}

inline bool xdr_write_alphanum4_asset(
    std::vector<uint8_t>& buf,
    const std::string& code4,
    const std::string& issuer_strkey)
{
    if (code4.empty() || code4.size() > 4) return false;
    std::array<uint8_t, 32> issuer_pk{};
    if (!pubkey_from_strkey_account(issuer_strkey, issuer_pk)) return false;

    xdr_write_u32(buf, 1);
    uint8_t code_buf[4] = {0, 0, 0, 0};
    std::memcpy(code_buf, code4.data(), code4.size());
    xdr_write_bytes(buf, code_buf, 4);
    xdr_write_ed25519_key(buf, issuer_pk);
    return true;
}

inline void price_to_fraction(double price, int32_t& out_n, int32_t& out_d) {
    constexpr int32_t scale = 10000;
    int32_t n = std::max<int32_t>(1, static_cast<int32_t>(std::llround(price * scale)));
    int32_t d = scale;
    int32_t g = std::gcd(n, d);
    out_n = n / g;
    out_d = d / g;
}

inline int64_t amount_to_stroops(double amount, bool allow_zero = false) {
    int64_t s = static_cast<int64_t>(std::llround(amount * 10000000.0));
    if (allow_zero) {
        return std::max<int64_t>(0, s);
    }
    return std::max<int64_t>(1, s);
}

inline bool build_offer_tx_body_xdr(
    const std::array<uint8_t, 32>& source_pk,
    int64_t seq_num,
    const std::string& side,
    double price,
    double amount,
    const std::string& usdc_issuer,
    int64_t offer_id,
    bool allow_zero_amount,
    std::vector<uint8_t>& out_tx_body_xdr)
{
    out_tx_body_xdr.clear();

    int32_t price_n = 1, price_d = 1;
    price_to_fraction(price, price_n, price_d);
    int64_t stroops_amt = amount_to_stroops(amount, allow_zero_amount);

    xdr_write_ed25519_key(out_tx_body_xdr, source_pk);
    xdr_write_u32(out_tx_body_xdr, 100);
    xdr_write_i64(out_tx_body_xdr, seq_num);
    xdr_write_u32(out_tx_body_xdr, 0);
    xdr_write_u32(out_tx_body_xdr, 0);
    xdr_write_u32(out_tx_body_xdr, 1);
    xdr_write_u32(out_tx_body_xdr, 0);

    if (side == "BUY") {
        xdr_write_u32(out_tx_body_xdr, 12);
        if (!xdr_write_alphanum4_asset(out_tx_body_xdr, "USDC", usdc_issuer)) {
            return false;
        }
        xdr_write_native_asset(out_tx_body_xdr);
        xdr_write_i64(out_tx_body_xdr, stroops_amt);
        xdr_write_i32(out_tx_body_xdr, price_n);
        xdr_write_i32(out_tx_body_xdr, price_d);
        xdr_write_i64(out_tx_body_xdr, offer_id);
    } else {
        xdr_write_u32(out_tx_body_xdr, 3);
        xdr_write_native_asset(out_tx_body_xdr);
        if (!xdr_write_alphanum4_asset(out_tx_body_xdr, "USDC", usdc_issuer)) {
            return false;
        }
        xdr_write_i64(out_tx_body_xdr, stroops_amt);
        xdr_write_i32(out_tx_body_xdr, price_n);
        xdr_write_i32(out_tx_body_xdr, price_d);
        xdr_write_i64(out_tx_body_xdr, offer_id);
    }

    xdr_write_u32(out_tx_body_xdr, 0);
    return true;
}

inline std::vector<uint8_t> compute_tx_hash(
    const std::string& network_passphrase,
    const std::vector<uint8_t>& tx_body_xdr)
{
    auto net_id = sha256_string(network_passphrase);
    if (net_id.size() != 32) return {};

    const uint8_t env_type_tx[4] = {0x00, 0x00, 0x00, 0x02};

    std::vector<uint8_t> preimage;
    preimage.reserve(32 + 4 + tx_body_xdr.size());
    preimage.insert(preimage.end(), net_id.begin(), net_id.end());
    preimage.insert(preimage.end(), env_type_tx, env_type_tx + 4);
    preimage.insert(preimage.end(), tx_body_xdr.begin(), tx_body_xdr.end());

    return sha256_bytes(preimage.data(), preimage.size());
}

inline bool sign_tx_hash_ed25519(
    const std::vector<uint8_t>& tx_hash,
    const std::array<uint8_t, crypto_sign_PUBLICKEYBYTES>& pk,
    const std::array<uint8_t, crypto_sign_SECRETKEYBYTES>& sk,
    std::array<uint8_t, 4>& out_hint,
    std::array<uint8_t, crypto_sign_BYTES>& out_sig)
{
    if (!ensure_sodium_init() || tx_hash.size() != 32) return false;

    std::memcpy(out_hint.data(), pk.data() + (crypto_sign_PUBLICKEYBYTES - 4), 4);
    unsigned long long sig_len = 0;
    int rc = crypto_sign_detached(
        out_sig.data(), &sig_len,
        tx_hash.data(), tx_hash.size(),
        sk.data());
    return (rc == 0 && sig_len == crypto_sign_BYTES);
}

inline bool fetch_next_horizon_sequence(
    const std::string& horizon_url,
    const std::string& account_id,
    int64_t& out_next_seq)
{
    auto write_cb = [](void* contents, size_t size, size_t nmemb, std::string* resp) -> size_t {
        size_t total = size * nmemb;
        resp->append(static_cast<char*>(contents), total);
        return total;
    };

    CURL* curl = curl_easy_init();
    if (!curl) return false;

    std::string url = horizon_url + "/accounts/" + account_id;
    std::string body;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "libcurl/1.0");
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 5L);

    CURLcode res = curl_easy_perform(curl);
    curl_easy_cleanup(curl);
    if (res != CURLE_OK) return false;

    try {
        auto j = nlohmann::json::parse(body);
        if (!j.contains("sequence")) return false;
        std::string seq_str = j["sequence"].is_string()
            ? j["sequence"].get<std::string>()
            : std::to_string(j["sequence"].get<int64_t>());
        out_next_seq = std::stoll(seq_str) + 1;
        return true;
    } catch (...) {
        return false;
    }
}

// Queries Horizon GET /offers/{offer_id} directly and logs HTTP status for visibility.
inline bool is_offer_still_open(
    const std::string& horizon_url,
    const std::string& /*account_id*/,
    int64_t offer_id)
{
    if (offer_id <= 0) return false;

    auto write_cb = [](void* contents, size_t size, size_t nmemb, std::string* resp) -> size_t {
        size_t total = size * nmemb;
        resp->append(static_cast<char*>(contents), total);
        return total;
    };

    CURL* curl = curl_easy_init();
    if (!curl) return false;

    std::string url = horizon_url + "/offers/" + std::to_string(offer_id);
    std::string body;
    long http_code = 0;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "libcurl/1.0");
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 5L);

    CURLcode res = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        std::cout << "[STELLAR OFFER CHECK] offer_id=" << offer_id
                  << " curl_err=" << curl_easy_strerror(res) << "\n";
        return false;
    }

    if (http_code == 200 && !body.empty()) {
        std::cout << "[STELLAR OFFER CHECK] offer_id=" << offer_id
                  << " http=200 (OPEN)\n";
        return true;
    }

    std::cout << "[STELLAR OFFER CHECK] offer_id=" << offer_id
              << " http=" << http_code << " body=" << body << "\n";
    return false;
}

} // namespace stellar_crypto

#endif // STELLAR_SIGNER_HPP