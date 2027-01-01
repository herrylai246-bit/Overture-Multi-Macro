#pragma once

#include <string>

#include "../accounts/AccountStore.hpp"
#include "Config.hpp"

namespace settings_transfer {

bool exportFile(const std::string& path, const Config& config,
                const AccountStore& accounts, bool includeSecrets,
                std::string& error);

bool importFile(const std::string& path, Config& config,
                AccountStore& accounts, std::string& error);

}  // namespace settings_transfer
