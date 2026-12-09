#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

// Backend for vendor.oplus.hardware.rpmh.IRpmh (V1).
//
// Clean-room reimplementation of the donor service
// (ace-6: odm/bin/hw/android.hardware.power.stats-impl.oplus, which registers
// IRpmh/default). Semantics mirror the donor (recovered by RE, see
// patches/Decompilation/oplus-rpmh/oplus-rpmh_V1/RE_SUMMARY.md):
//
//   - getPowerStateSubsystemSleepState: the name is upper-cased; a 5 s cache
//     is served first; on refresh the subsystem is parsed from the stats
//     node. Parse failure / unknown subsystem => Result UN_SUPPORTED (-1).
//     success => OK (0) with name, totalTransitions (Sleep Count, hex) and
//     residencyInMsecSinceBoot (Sleep Accumulated Duration, hex, RAW — the
//     donor performs no unit conversion) filled; version /
//     lastEntryTimestampMs / supportedOnlyInSuspend are never set by the
//     donor parser and stay 0 / 0 / false.
//   - getPowerStateSubsystemSleepStateList: iterates the subsystem map in
//     std::map (alphabetical) order, skipping subsystems whose node cannot
//     be opened/parsed. The Result is ALWAYS OK after the loop, even for an
//     empty/partial list.
//   - Both getters are gated by the caller UID policy and the
//     "vendor.oplus.rpmh.support" property (default "true"); those gates
//     live in RpmhService (binder/property access), this class only takes
//     the resulting `supported` flag.
//   - triggerDumpType: donor semantics are (uid, props) gated and reported
//     through the binder exception code together with a -1/0 return value
//     (see TriggerResult). Type map: 1 => /proc/sysrq-trigger "c",
//     2 => /sys/kernel/boot_adsp/ssr "1", 4 => /sys/class/misc/scp/wdt_reset
//     "666".
//
// A52s adaptation: the donor's matching node is the OPlus-custom
// oplus_rpmh_master_stats (3-token "name: count: duration" lines), which does
// not exist on the A52s. The A52s kernel exposes the same counters in block
// form at /sys/power/rpmh_stats/master_stats (6 subsystems: APSS, MPSS, WPSS,
// ADSP, ADSP_ISLAND, CDSP). This backend parses that block format into the
// exact donor fields, raw hex values preserved.
//
// This class is AIDL-free so it can be unit-tested on the host.
namespace vendor::oplus::hardware::rpmh {

class RpmhBackend {
public:
    struct State {
        std::string name;
        int64_t version = 0;
        int64_t residencyInMsecSinceBoot = 0;
        int64_t totalTransitions = 0;
        int64_t lastEntryTimestampMs = 0;
        bool supportedOnlyInSuspend = false;
    };

    enum class Status {
        kOk,
        kUnsupported,  // donor Result::UN_SUPPORTED (-1)
    };

    // triggerDumpType outcome: `result` is the AIDL return value and
    // `exceptionCode` is the binder exception to raise (0 = OK status).
    // Donor: uid != 1000 => {-1, -1}; trigger props off => {-1, -7};
    // unknown type => {-1, -3}; open/write failure => {-1, 0}; success
    // => {0, 0}.
    struct TriggerResult {
        int32_t result = -1;
        int32_t exceptionCode = 0;
    };

    static constexpr const char* kDefaultMasterStatsPath =
            "/sys/power/rpmh_stats/master_stats";

    explicit RpmhBackend(
            std::string masterStatsPath = kDefaultMasterStatsPath,
            std::map<int32_t, std::string> dumpPaths = {
                    {1, "/proc/sysrq-trigger"},
                    {2, "/sys/kernel/boot_adsp/ssr"},
                    {4, "/sys/class/misc/scp/wdt_reset"},
            });

    Status getSingle(const std::string& name, bool supported, State* out);
    Status getList(bool supported, std::vector<State>* out);
    TriggerResult triggerDumpType(int32_t type, uint32_t callerUid, bool triggerPropsEnabled);

private:
    // Reads and parses the master_stats node. Returns false when the node
    // cannot be read at all. Blocks without a valid Sleep Count and Sleep
    // Accumulated Duration are omitted (donor: parse failure for that
    // subsystem).
    bool parseAll(std::map<std::string, State>* out) const;

    std::string mMasterStatsPath;
    std::map<int32_t, std::string> mDumpPaths;

    std::mutex mMutex;
    std::map<std::string, State> mCache;  // std::map: alphabetical, like donor
    int64_t mLastRefreshMs = 0;           // 0 = never refreshed
};

}  // namespace vendor::oplus::hardware::rpmh
