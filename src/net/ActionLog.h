#pragma once

#include <cstdint>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace net {

/// A tiny JSON object builder, enough for log lines
class JsonObject
{
public:
    JsonObject &add(const std::string &key, const std::string &value);
    JsonObject &add(const std::string &key, const char *value) { return add(key, std::string(value)); }
    JsonObject &add(const std::string &key, const int64_t value);
    JsonObject &add(const std::string &key, const int value) { return add(key, int64_t(value)); }
    JsonObject &add(const std::string &key, const uint32_t value) { return add(key, int64_t(value)); }
    JsonObject &add(const std::string &key, const double value);
    JsonObject &add(const std::string &key, const bool value);
    JsonObject &add(const std::string &key, const std::vector<uint32_t> &values);
    JsonObject &add(const std::string &key, const JsonObject &object);
    JsonObject &addNull(const std::string &key);

    std::string str() const;
    bool empty() const { return m_fields.empty(); }

    static std::string escape(const std::string &s);

private:
    std::vector<std::pair<std::string, std::string>> m_fields; // key, raw json value
};

/// Writes one JSON object per line to logs/match-YYYYMMDD-HHMMSS.jsonl,
/// flushed after every line so nothing is lost if the server dies
class ActionLog
{
public:
    bool open(const std::string &directory);
    const std::string &path() const { return m_path; }

    /// Adds "ts" (local time with milliseconds and UTC offset) and "tick", then writes the line
    void write(JsonObject line, const uint32_t tick);

    static std::string timestamp();

private:
    std::ofstream m_file;
    std::string m_path;
};

} // namespace net
