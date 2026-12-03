#include "pool/stratum_protocol.hpp"

#include <cctype>
#include <limits>
#include <set>

namespace q512::stratum {
namespace {

class Parser {
public:
    explicit Parser(const std::string& text) : text_(text) {}

    bool Parse(JsonObject& object)
    {
        if (text_.empty() || text_.size() > MAX_MESSAGE_SIZE) return false;
        Skip();
        if (!Object(object, 0)) return false;
        Skip();
        return position_ == text_.size();
    }

private:
    static constexpr std::size_t MAX_DEPTH = 32;

    void Skip()
    {
        while (position_ < text_.size() &&
               std::isspace(static_cast<unsigned char>(text_[position_]))) ++position_;
    }

    bool Consume(char c)
    {
        if (position_ == text_.size() || text_[position_] != c) return false;
        ++position_;
        return true;
    }

    bool String(std::string& out)
    {
        if (!Consume('"')) return false;
        out.clear();
        while (position_ < text_.size()) {
            const unsigned char c = static_cast<unsigned char>(text_[position_++]);
            if (c == '"') return true;
            if (c < 0x20 || out.size() == MAX_MESSAGE_SIZE) return false;
            if (c != '\\') { out.push_back(static_cast<char>(c)); continue; }
            if (position_ == text_.size()) return false;
            const char escaped = text_[position_++];
            switch (escaped) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                unsigned int code = 0;
                for (unsigned int i = 0; i < 4; ++i) {
                    if (position_ == text_.size()) return false;
                    const char digit = text_[position_++];
                    const int value = digit >= '0' && digit <= '9' ? digit - '0' :
                        digit >= 'a' && digit <= 'f' ? digit - 'a' + 10 :
                        digit >= 'A' && digit <= 'F' ? digit - 'A' + 10 : -1;
                    if (value < 0) return false;
                    code = (code << 4) | static_cast<unsigned int>(value);
                }
                if (code > 0x7f || code == 0) return false;
                out.push_back(static_cast<char>(code));
                break;
            }
            default: return false;
            }
        }
        return false;
    }

    bool Number(JsonValue& value)
    {
        if (position_ == text_.size() || text_[position_] < '0' || text_[position_] > '9')
            return false;
        if (text_[position_] == '0' && position_ + 1 < text_.size() &&
            std::isdigit(static_cast<unsigned char>(text_[position_ + 1]))) return false;
        std::uint64_t number = 0;
        while (position_ < text_.size() &&
               std::isdigit(static_cast<unsigned char>(text_[position_]))) {
            const unsigned int digit = static_cast<unsigned int>(text_[position_++] - '0');
            if (number > (std::numeric_limits<std::uint64_t>::max() - digit) / 10) return false;
            number = number * 10 + digit;
        }
        if (position_ < text_.size() && (text_[position_] == '.' ||
            text_[position_] == 'e' || text_[position_] == 'E')) return false;
        value.type = JsonType::Unsigned;
        value.unsigned_value = number;
        return true;
    }

    bool Literal(const char* word)
    {
        const std::string value(word);
        if (text_.compare(position_, value.size(), value) != 0) return false;
        position_ += value.size();
        return true;
    }

    bool Array(std::size_t depth)
    {
        if (depth > MAX_DEPTH || !Consume('[')) return false;
        Skip();
        if (Consume(']')) return true;
        while (true) {
            JsonValue ignored;
            if (!Value(ignored, depth + 1)) return false;
            Skip();
            if (Consume(']')) return true;
            if (!Consume(',')) return false;
            Skip();
        }
    }

    bool Object(JsonObject& object, std::size_t depth)
    {
        if (depth > MAX_DEPTH || !Consume('{')) return false;
        Skip();
        if (Consume('}')) return true;
        while (true) {
            std::string key;
            if (!String(key) || object.contains(key)) return false;
            Skip();
            if (!Consume(':')) return false;
            Skip();
            JsonValue value;
            if (!Value(value, depth + 1)) return false;
            object.emplace(std::move(key), std::move(value));
            Skip();
            if (Consume('}')) return true;
            if (!Consume(',')) return false;
            Skip();
        }
    }

    bool Value(JsonValue& value, std::size_t depth)
    {
        if (depth > MAX_DEPTH || position_ == text_.size()) return false;
        if (text_[position_] == '"') {
            value.type = JsonType::String;
            return String(value.string);
        }
        if (text_[position_] == '{') {
            JsonObject ignored;
            value.type = JsonType::Object;
            return Object(ignored, depth);
        }
        if (text_[position_] == '[') {
            value.type = JsonType::Array;
            return Array(depth);
        }
        if (Literal("true")) { value.type = JsonType::Boolean; value.boolean_value = true; return true; }
        if (Literal("false")) { value.type = JsonType::Boolean; value.boolean_value = false; return true; }
        if (Literal("null")) { value.type = JsonType::Null; return true; }
        return Number(value);
    }

    const std::string& text_;
    std::size_t position_{0};
};

} // namespace

bool ParseStrictTopLevelObject(const std::string& text, JsonObject& object)
{
    JsonObject parsed;
    if (!Parser(text).Parse(parsed)) return false;
    object = std::move(parsed);
    return true;
}

bool ExactFields(const JsonObject& object,
                 std::initializer_list<const char*> required,
                 std::initializer_list<const char*> optional)
{
    std::set<std::string> allowed;
    for (const char* key : required) {
        if (!object.contains(key)) return false;
        allowed.emplace(key);
    }
    for (const char* key : optional) allowed.emplace(key);
    for (const auto& [key, value] : object) {
        (void)value;
        if (!allowed.contains(key)) return false;
    }
    return true;
}

bool StringField(const JsonObject& object, const std::string& key,
                 std::size_t maximum, std::string& value)
{
    const auto it = object.find(key);
    if (it == object.end() || it->second.type != JsonType::String ||
        it->second.string.size() > maximum) return false;
    value = it->second.string;
    return true;
}

bool UnsignedField(const JsonObject& object, const std::string& key,
                   std::uint64_t& value)
{
    const auto it = object.find(key);
    if (it == object.end() || it->second.type != JsonType::Unsigned) return false;
    value = it->second.unsigned_value;
    return true;
}

bool BooleanField(const JsonObject& object, const std::string& key, bool& value)
{
    const auto it = object.find(key);
    if (it == object.end() || it->second.type != JsonType::Boolean) return false;
    value = it->second.boolean_value;
    return true;
}

bool ValidWorkerName(const std::string& worker)
{
    if (worker.empty() || worker.size() > MAX_WORKER_NAME) return false;
    for (const unsigned char c : worker)
        if (c < 0x21 || c > 0x7e || c == '"' || c == '\\') return false;
    return true;
}

bool ValidJobId(const std::string& job_id)
{
    if (job_id.size() != JOB_ID_HEX_SIZE) return false;
    for (const unsigned char c : job_id)
        if (!std::isxdigit(c) || (c >= 'A' && c <= 'F')) return false;
    return true;
}

std::string Escape(const std::string& value)
{
    std::string out;
    for (const char c : value) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

} // namespace q512::stratum
