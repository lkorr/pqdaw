#pragma once

#include <nlohmann/json.hpp>

#include "pq/plugins/descriptor.h"

namespace pq::plugins::detail {

nlohmann::json toJsonValue(const PluginDescriptor& d);
bool fromJsonValue(const nlohmann::json& j, PluginDescriptor& d);

}  // namespace pq::plugins::detail
