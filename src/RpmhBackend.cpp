// RpmhBackend.cpp — see RpmhBackend.h for the donor semantics contract.

#include "RpmhBackend.h"

#include <fcntl.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <utility>

namespace vendor::oplus::hardware::rpmh {
namespace {

constexpr int64_t kCacheTtlMs = 5000;  // donor: refresh when now-last > 4999

int64_t nowMs() {
    struct timespec ts {};
    // CLOCK_BOOTTIME includes suspend time, matching the donor's
    // elapsedRealtime-based cache timestamp.
#ifdef CLOCK_BOOTTIME
    const clockid_t clk = CLOCK_BOOTTIME;
#else
    const clockid_t clk = CLOCK_MONOTONIC;
#endif
    if (::clock_gettime(clk, &ts) != 0) {
        return 0;
    }
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

std::string toUpper(std::string s) {
    for (char& c : s) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return s;
}

std::string trim(const std::string& s) {
    size_t begin = 0;
    while (begin < s.size() &&
           (s[begin] == ' ' || s[begin] == '\t' || s[begin] == '\r' || s[begin] == '\n')) {
        ++begin;
    }
    size_t end = s.size();
    while (end > begin &&
           (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return s.substr(begin, end - begin);
}

// Donor numeric validation: strtoll base 16, errno must be 0, at least one
// digit consumed, and the remainder must be all whitespace.
bool parseHexRaw(const std::string& s, int64_t* out) {
    const std::string t = trim(s);
    if (t.empty()) {
        return false;
    }
    errno = 0;
    char* end = nullptr;
    const long long v = std::strtoll(t.c_str(), &end, 16);
    if (errno != 0 || end == t.c_str()) {
        return false;
    }
    for (const char* p = end; *p != '\0'; ++p) {
        const char c = *p;
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r' && c != '\v' && c != '\f') {
            return false;
        }
    }
    *out = static_cast<int64_t>(v);
    return true;
}

bool writeAll(int fd, const char* data, size_t len) {
    size_t written = 0;
    while (written < len) {
        const ssize_t n = ::write(fd, data + written, len - written);
        if (n <= 0) {
            return false;
        }
        written += static_cast<size_t>(n);
    }
    return true;
}

}  // namespace

RpmhBackend::RpmhBackend(std::string masterStatsPath,
                         std::map<int32_t, std::string> dumpPaths)
    : mMasterStatsPath(std::move(masterStatsPath)), mDumpPaths(std::move(dumpPaths)) {}

bool RpmhBackend::parseAll(std::map<std::string, State>* out) const {
    std::ifstream in(mMasterStatsPath);
    if (!in) {
        return false;
    }

    std::map<std::string, State> result;
    State current;
    bool haveHeader = false;
    bool haveCount = false;
    bool haveDuration = false;
    bool valid = true;

    auto finishBlock = [&]() {
        if (haveHeader && valid && haveCount && haveDuration) {
            result[toUpper(current.name)] = current;
        }
        current = State{};
        haveHeader = false;
        haveCount = false;
        haveDuration = false;
        valid = true;
    };

    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) {
            finishBlock();
            continue;
        }
        if (line[0] != ' ' && line[0] != '\t') {
            // Subsystem header line (e.g. "APSS").
            finishBlock();
            current.name = trim(line);
            haveHeader = !current.name.empty();
            continue;
        }
        if (!haveHeader) {
            continue;
        }
        const size_t colon = line.find(':');
        if (colon == std::string::npos) {
            continue;
        }
        const std::string key = trim(line.substr(0, colon));
        const std::string value = line.substr(colon + 1);
        if (key == "Sleep Count") {
            int64_t v = 0;
            if (parseHexRaw(value, &v)) {
                current.totalTransitions = v;
                haveCount = true;
            } else {
                valid = false;
            }
        } else if (key == "Sleep Accumulated Duration") {
            int64_t v = 0;
            if (parseHexRaw(value, &v)) {
                current.residencyInMsecSinceBoot = v;
                haveDuration = true;
            } else {
                valid = false;
            }
        }
        // Version / Sleep Last Entered At / Sleep Last Exited At are parsed
        // by nobody: the donor parser never fills version or
        // lastEntryTimestampMs, so they stay 0 here too.
    }
    finishBlock();

    *out = std::move(result);
    return true;
}

RpmhBackend::Status RpmhBackend::getSingle(const std::string& name, bool supported, State* out) {
    if (!supported) {
        return Status::kUnsupported;
    }
    const std::string key = toUpper(name);

    std::lock_guard<std::mutex> lock(mMutex);
    const int64_t now = nowMs();
    if (mLastRefreshMs != 0 && now - mLastRefreshMs <= kCacheTtlMs - 1) {
        const auto cached = mCache.find(key);
        if (cached != mCache.end()) {
            *out = cached->second;
            return Status::kOk;
        }
        // Cache miss inside the TTL window: donor falls through to a refresh.
    }

    std::map<std::string, State> fresh;
    if (!parseAll(&fresh)) {
        return Status::kUnsupported;
    }
    const auto it = fresh.find(key);
    if (it == fresh.end()) {
        return Status::kUnsupported;
    }
    mCache = std::move(fresh);
    mLastRefreshMs = now;
    *out = it->second;
    return Status::kOk;
}

RpmhBackend::Status RpmhBackend::getList(bool supported, std::vector<State>* out) {
    if (!supported) {
        return Status::kUnsupported;
    }

    std::lock_guard<std::mutex> lock(mMutex);
    const int64_t now = nowMs();
    if (mLastRefreshMs != 0 && now - mLastRefreshMs <= kCacheTtlMs - 1 && !mCache.empty()) {
        out->clear();
        out->reserve(mCache.size());
        for (const auto& entry : mCache) {
            out->push_back(entry.second);
        }
        return Status::kOk;
    }

    std::map<std::string, State> fresh;
    out->clear();
    if (!parseAll(&fresh)) {
        // Donor: every subsystem probe fails, the loop still ends with OK.
        return Status::kOk;
    }
    mCache = fresh;
    if (!fresh.empty()) {
        mLastRefreshMs = now;
    }
    out->reserve(fresh.size());
    for (const auto& entry : fresh) {
        out->push_back(entry.second);
    }
    return Status::kOk;
}

RpmhBackend::TriggerResult RpmhBackend::triggerDumpType(int32_t type, uint32_t callerUid,
                                                        bool triggerPropsEnabled) {
    if (callerUid != 1000) {
        return TriggerResult{-1, -1};
    }
    if (!triggerPropsEnabled) {
        return TriggerResult{-1, -7};
    }
    const auto it = mDumpPaths.find(type);
    if (it == mDumpPaths.end()) {
        return TriggerResult{-1, -3};
    }

    const char* payload = nullptr;
    size_t payloadLen = 0;
    switch (type) {
        case 1:
            payload = "c";
            payloadLen = 1;
            break;
        case 2:
            payload = "1";
            payloadLen = 1;
            break;
        case 4:
            payload = "666";
            payloadLen = 3;
            break;
        default:
            return TriggerResult{-1, -3};
    }

    const int fd = ::open(it->second.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        return TriggerResult{-1, 0};
    }
    const bool ok = writeAll(fd, payload, payloadLen);
    ::close(fd);
    return TriggerResult{ok ? 0 : -1, 0};
}

}  // namespace vendor::oplus::hardware::rpmh
