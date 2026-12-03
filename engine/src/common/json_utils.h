#pragma once

#include <json.h>
#include <memory>
#include <string>

namespace vision_common
{
struct JsonDeleter
{
    void operator()(cJSON *node) const
    {
        cJSON_Delete(node);
    }
};

using JsonPtr = std::unique_ptr<cJSON, JsonDeleter>;

inline std::string json_stringify(const cJSON *node, bool formatted = false)
{
    if (!node)
        return {};
    char *raw = formatted ? cJSON_Print(node) : cJSON_PrintUnformatted(node);
    if (!raw)
        return {};
    std::string text(raw);
    cJSON_free(raw);
    return text;
}
} // namespace vision_common
