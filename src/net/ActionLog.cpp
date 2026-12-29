#include "ActionLog.h"

#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <sstream>

namespace net {

JsonObject &JsonObject::add(const std::string &key, const std::string &value)
{
    m_fields.emplace_back(key, "\"" + escape(value) + "\"");
    return *this;
}

JsonObject &JsonObject::add(const std::string &key, const int64_t value)
{
    m_fields.emplace_back(key, std::to_string(value));
    return *this;
}

JsonObject &JsonObject::add(const std::string &key, const double value)
{
    if (!std::isfinite(value)) {
        return addNull(key);
    }
    std::ostringstream s;
    s << std::setprecision(6) << value;
    m_fields.emplace_back(key, s.str());
    return *this;
}

JsonObject &JsonObject::add(const std::string &key, const bool value)
{
    m_fields.emplace_back(key, value ? "true" : "false");
    return *this;
}

JsonObject &JsonObject::add(const std::string &key, const std::vector<uint32_t> &values)
{
    std::string array = "[";
    for (size_t i = 0; i < values.size(); i++) {
        if (i > 0) {
            array += ",";
        }
        array += std::to_string(values[i]);
    }
    array += "]";
    m_fields.emplace_back(key, array);
    return *this;
}

JsonObject &JsonObject::add(const std::string &key, const JsonObject &object)
{
    m_fields.emplace_back(key, object.str());
    return *this;
}

JsonObject &JsonObject::addNull(const std::string &key)
{
    m_fields.emplace_back(key, "null");
    return *this;
}

std::string JsonObject::str() const
{
    std::string out = "{";
    for (size_t i = 0; i < m_fields.size(); i++) {
        if (i > 0) {
            out += ",";
        }
        out += "\"" + escape(m_fields[i].first) + "\":" + m_fields[i].second;
    }
    out += "}";
    return out;
}

std::string JsonObject::escape(const std::string &s)
{
    std::string out;
    out.reserve(s.size());
    for (const char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char buffer[8];
                std::snprintf(buffer, sizeof buffer, "\\u%04x", c);
                out += buffer;
            } else {
                out += c;
            }
        }
    }
    return out;
}

////////////////////////////////////////////////////////////////////////////////

std::string ActionLog::timestamp()
{
    using namespace std::chrono;
    const system_clock::time_point now = system_clock::now();
    const std::time_t seconds = system_clock::to_time_t(now);
    const int millis = int(duration_cast<milliseconds>(now.time_since_epoch()).count() % 1000);

    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &seconds);
#else
    localtime_r(&seconds, &local);
#endif

    char date[32];
    std::strftime(date, sizeof date, "%Y-%m-%dT%H:%M:%S", &local);

    char offset[8];
    std::strftime(offset, sizeof offset, "%z", &local); // +hhmm
    std::string zone(offset);
    if (zone.size() == 5) {
        zone = zone.substr(0, 3) + ":" + zone.substr(3);
    }

    char out[64];
    std::snprintf(out, sizeof out, "%s.%03d%s", date, millis, zone.c_str());
    return out;
}

bool ActionLog::open(const std::string &directory)
{
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error) {
        std::cerr << "Failed to create log directory " << directory << ": " << error.message() << std::endl;
        return false;
    }

    const std::time_t now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char name[64];
    std::strftime(name, sizeof name, "match-%Y%m%d-%H%M%S.jsonl", &local);

    m_path = (std::filesystem::path(directory) / name).string();
    m_file.open(m_path, std::ios::out | std::ios::app);
    if (!m_file.is_open()) {
        std::cerr << "Failed to open log file " << m_path << std::endl;
        return false;
    }
    return true;
}

void ActionLog::write(JsonObject line, const uint32_t tick)
{
    JsonObject full;
    full.add("ts", timestamp());
    full.add("tick", tick);
    const std::string body = line.str();
    std::string text = full.str();
    if (body.size() > 2) {
        // merge: drop closing brace of the first and the opening of the second
        text = text.substr(0, text.size() - 1) + "," + body.substr(1);
    }

    if (m_file.is_open()) {
        m_file << text << '\n';
        m_file.flush();
    }
}

} // namespace net
