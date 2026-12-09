// Host tests for RpmhBackend (donor semantics, tmpdir only — never touches
// real device paths). Mirrors the donor behaviour recovered by RE:
//   getSingle: 5 s cache, name upper-cased, hex values raw, unknown
//              subsystem / unreadable node / unsupported => kUnsupported,
//              version/lastEntry/supportedOnly always 0/false.
//   getList:   alphabetical (std::map) order, only blocks with a valid
//              Sleep Count + Sleep Accumulated Duration, always kOk.
//   triggerDumpType: uid!=1000 => {-1,-1}; props off => {-1,-7}; bad type
//              => {-1,-3}; open/write fail => {-1,0}; success => {0,0}
//              with payloads "c" (1), "1" (2), "666" (4).

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "../src/RpmhBackend.h"

using vendor::oplus::hardware::rpmh::RpmhBackend;

static int gFailures = 0;

#define CHECK(cond, msg)                                       \
    do {                                                       \
        if (!(cond)) {                                         \
            std::printf("FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
            ++gFailures;                                       \
        }                                                      \
    } while (0)

static bool writeFile(const std::string& path, const std::string& content) {
    std::ofstream out(path, std::ios::trunc);
    out << content;
    return static_cast<bool>(out);
}

static std::string readFile(const std::string& path) {
    std::ifstream in(path);
    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return data;
}

static const char* kSampleStats =
        "APSS\n"
        "\tVersion:0x1\n"
        "\tSleep Count:0x3042f\n"
        "\tSleep Last Entered At:0x355816ed45\n"
        "\tSleep Last Exited At:0x35581bcfbc\n"
        "\tSleep Accumulated Duration:0x2bc56fe15b\n"
        "\n"
        "MPSS\n"
        "\tVersion:0x1\n"
        "\tSleep Count:0x1368\n"
        "\tSleep Last Entered At:0x3558244e02\n"
        "\tSleep Last Exited At:0x355820653c\n"
        "\tSleep Accumulated Duration:0x34a866a4dc\n"
        "\n"
        "BROKEN\n"
        "\tVersion:0x1\n"
        "\tSleep Count:0xZZZ\n"
        "\tSleep Accumulated Duration:0x10\n"
        "\n"
        "WPSS\n"
        "\tVersion:0x1\n"
        "\tSleep Count:0x71c\n"
        "\tSleep Accumulated Duration:0x2f5ff033c3\n";

int main() {
    char tmpl[] = "/tmp/opencode/rpmhtest_XXXXXX";
    if (::mkdtemp(tmpl) == nullptr) {
        std::printf("FAIL: mkdtemp\n");
        return 1;
    }
    const std::string dir = tmpl;
    const std::string stats = dir + "/master_stats";
    CHECK(writeFile(stats, kSampleStats), "write sample stats");

    RpmhBackend backend(stats, {{1, dir + "/sysrq"}, {2, dir + "/ssr"}, {4, dir + "/wdt"}});

    RpmhBackend::State state;
    // getSingle: exact values, raw hex, donor-zero fields.
    CHECK(backend.getSingle("APSS", true, &state) == RpmhBackend::Status::kOk, "getSingle APSS ok");
    CHECK(state.name == "APSS", "APSS name");
    CHECK(state.totalTransitions == 0x3042f, "APSS transitions raw hex");
    CHECK(state.residencyInMsecSinceBoot == 0x2bc56fe15bLL, "APSS residency raw hex");
    CHECK(state.version == 0 && state.lastEntryTimestampMs == 0 && !state.supportedOnlyInSuspend,
          "APSS version/lastEntry/supportedOnly stay donor-zero");

    // Lowercase input is upper-cased by the donor.
    CHECK(backend.getSingle("mpss", true, &state) == RpmhBackend::Status::kOk, "lowercase mpss ok");
    CHECK(state.totalTransitions == 0x1368, "MPSS transitions");

    // Cache: rewrite the node, immediate re-read still serves the cache.
    CHECK(writeFile(stats,
                    "APSS\n\tSleep Count:0x1\n\tSleep Accumulated Duration:0x2\n"),
          "rewrite stats");
    CHECK(backend.getSingle("APSS", true, &state) == RpmhBackend::Status::kOk, "cached APSS ok");
    CHECK(state.totalTransitions == 0x3042f, "cached APSS value unchanged within TTL");

    // Unknown / invalid / unsupported.
    CHECK(backend.getSingle("SLPI", true, &state) == RpmhBackend::Status::kUnsupported,
          "unknown subsystem unsupported");
    CHECK(backend.getSingle("BROKEN", true, &state) == RpmhBackend::Status::kUnsupported,
          "invalid hex block unsupported (after TTL-less fresh parse path)");
    CHECK(backend.getSingle("APSS", false, &state) == RpmhBackend::Status::kUnsupported,
          "support prop off unsupported");

    // getList on a fresh backend (cold cache): alphabetical, valid only.
    RpmhBackend cold(stats);
    std::vector<RpmhBackend::State> list;
    CHECK(cold.getList(true, &list) == RpmhBackend::Status::kOk, "getList ok");
    CHECK(list.size() == 1 && list[0].name == "APSS", "getList over rewritten node");

    CHECK(writeFile(stats, kSampleStats), "restore sample stats");
    RpmhBackend cold2(stats);
    CHECK(cold2.getList(true, &list) == RpmhBackend::Status::kOk, "getList sample ok");
    CHECK(list.size() == 3, "getList skips BROKEN block");
    if (list.size() == 3) {
        CHECK(list[0].name == "APSS" && list[1].name == "MPSS" && list[2].name == "WPSS",
              "getList alphabetical order");
    }
    // Unreadable node: getList still OK + empty (donor), getSingle unsupported.
    RpmhBackend missing(dir + "/does-not-exist");
    CHECK(missing.getList(true, &list) == RpmhBackend::Status::kOk && list.empty(),
          "getList unreadable node ok+empty");
    CHECK(missing.getSingle("APSS", true, &state) == RpmhBackend::Status::kUnsupported,
          "getSingle unreadable node unsupported");
    CHECK(missing.getList(false, &list) == RpmhBackend::Status::kUnsupported,
          "getList support prop off unsupported");

    // triggerDumpType donor matrix.
    auto tr = backend.triggerDumpType(1, 1001, true);
    CHECK(tr.result == -1 && tr.exceptionCode == -1, "trigger uid!=1000 => -1/-1");
    tr = backend.triggerDumpType(1, 1000, false);
    CHECK(tr.result == -1 && tr.exceptionCode == -7, "trigger props off => -1/-7");
    tr = backend.triggerDumpType(3, 1000, true);
    CHECK(tr.result == -1 && tr.exceptionCode == -3, "trigger bad type => -1/-3");
    tr = backend.triggerDumpType(0, 1000, true);
    CHECK(tr.result == -1 && tr.exceptionCode == -3, "trigger type 0 => -1/-3");

    // Kernel nodes exist on device; pre-create the tmp stand-ins (the
    // backend opens O_WRONLY without O_CREAT, exactly like the donor).
    CHECK(writeFile(dir + "/sysrq", ""), "pre-create sysrq stand-in");
    CHECK(writeFile(dir + "/ssr", ""), "pre-create ssr stand-in");
    CHECK(writeFile(dir + "/wdt", ""), "pre-create wdt stand-in");

    tr = backend.triggerDumpType(1, 1000, true);
    CHECK(tr.result == 0 && tr.exceptionCode == 0, "trigger type1 success");
    CHECK(readFile(dir + "/sysrq") == "c", "trigger type1 payload c");
    tr = backend.triggerDumpType(2, 1000, true);
    CHECK(tr.result == 0 && readFile(dir + "/ssr") == "1", "trigger type2 payload 1");
    tr = backend.triggerDumpType(4, 1000, true);
    CHECK(tr.result == 0 && readFile(dir + "/wdt") == "666", "trigger type4 payload 666");

    RpmhBackend badPath(stats, {{1, dir + "/no-such-dir/sysrq"}});
    tr = badPath.triggerDumpType(1, 1000, true);
    CHECK(tr.result == -1 && tr.exceptionCode == 0, "trigger open fail => -1/OK status");

    if (gFailures == 0) {
        std::printf("ALL RPMH BACKEND TESTS PASSED\n");
        return 0;
    }
    std::printf("%d TEST(S) FAILED\n", gFailures);
    return 1;
}
