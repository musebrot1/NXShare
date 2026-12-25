#include "auth.hpp"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static const char* PIN_DIR = "sdmc:/switch/NXShare";
static const char* PIN_PATH = "sdmc:/switch/NXShare/pin.txt";
static const char* PIN_PATH_ALT = "sdmc:/config/NXShare/pin.txt";

static std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t'))
        s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) i++;
    return s.substr(i);
}

static bool readPinFile(const char* path, std::string& out) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    char buf[128] = {};
    if (!fgets(buf, sizeof(buf), f)) {
        fclose(f);
        return false;
    }
    fclose(f);
    out = trim(buf);
    return !out.empty();
}

void Auth::load() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_pin.clear();
    if (readPinFile(PIN_PATH, m_pin)) return;
    readPinFile(PIN_PATH_ALT, m_pin);
}

bool Auth::save(const std::string& pin) {
    std::string cleaned = trim(pin);
    if (cleaned.size() < 4 || cleaned.size() > 32) return false;

    mkdir(PIN_DIR, 0777);
    FILE* f = fopen(PIN_PATH, "wb");
    if (!f) return false;
    size_t written = fwrite(cleaned.c_str(), 1, cleaned.size(), f);
    fputc('\n', f);
    fclose(f);
    if (written != cleaned.size()) return false;

    std::lock_guard<std::mutex> lock(m_mutex);
    m_pin = cleaned;
    return true;
}

bool Auth::clear() {
    remove(PIN_PATH);
    remove(PIN_PATH_ALT);
    std::lock_guard<std::mutex> lock(m_mutex);
    m_pin.clear();
    return true;
}

bool Auth::pinEnabled() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return !m_pin.empty();
}

bool Auth::checkPin(const std::string& pin) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_pin.empty()) return false;
    return pin == m_pin;
}
