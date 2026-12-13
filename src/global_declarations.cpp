#include "global_declarations_2.hpp"
#include <atomic>
#include <string>

std::atomic<bool> g_shutdown_requested{false};
std::string g_trading_symbol = "BNBUSDC";
std::string g_valuation_symbol = "USDC";