#pragma once
#include <mutex>
#include <string>

class Auth {
public:
    void load();
    bool save(const std::string& pin);
    bool clear();
    bool pinEnabled() const;
    bool deleteEnabled() const { return pinEnabled(); }
    bool checkPin(const std::string& pin) const;

private:
    mutable std::mutex m_mutex;
    std::string m_pin;
};
