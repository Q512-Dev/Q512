#pragma once

#include <cstdint>
#include <map>
#include <string>

namespace q512::stratum {

inline constexpr std::size_t MAX_MESSAGE_SIZE = 64 * 1024;
inline constexpr std::size_t MAX_WORKER_NAME = 64;
inline constexpr std::size_t JOB_ID_BYTES = 16;
inline constexpr std::size_t JOB_ID_HEX_SIZE = 2 * JOB_ID_BYTES;

enum class JsonType { String, Unsigned, Boolean, Null, Object, Array };

struct JsonValue {
    JsonType type{JsonType::Null};
    std::string string{};
    std::uint64_t unsigned_value{0};
    bool boolean_value{false};
};

using JsonObject = std::map<std::string, JsonValue>;

bool ParseStrictTopLevelObject(const std::string& text, JsonObject& object);
bool ExactFields(
    const JsonObject& object,
    std::initializer_list<const char*> required,
    std::initializer_list<const char*> optional = {});
bool StringField(
    const JsonObject& object,
    const std::string& key,
    std::size_t maximum,
    std::string& value);
bool UnsignedField(
    const JsonObject& object,
    const std::string& key,
    std::uint64_t& value);
bool BooleanField(
    const JsonObject& object,
    const std::string& key,
    bool& value);
bool ValidWorkerName(const std::string& worker);
bool ValidJobId(const std::string& job_id);
std::string Escape(const std::string& value);

} // namespace q512::stratum
