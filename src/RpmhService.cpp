// RpmhService.cpp — V1 AIDL service for vendor.oplus.hardware.rpmh (IRpmh),
// adapted for the Samsung Galaxy A52s 5G (a52sxq).
//
// The donor registered IRpmh/default from its combined power-stats daemon
// (ace-6: odm/bin/hw/android.hardware.power.stats-impl.oplus). All gate and
// return-value semantics mirror the donor (see RpmhBackend.h):
//   - getPowerStateSubsystemSleepState{,List}: UID >= 1001 =>
//     PERMISSION_DENIED (-2, OK binder status); vendor.oplus.rpmh.support
//     != "true" (default "true") => UN_SUPPORTED (-1, OK binder status).
//   - triggerDumpType: UID != 1000 => return -1 + binder exception -1;
//     either gate prop != "true" (sys.oplus.rpmh.trigger_dump and
//     persist.version.confidential, both default "false") => return -1 +
//     exception -7; unknown type => return -1 + exception -3; node
//     open/write failure => return -1 with an OK binder status; success =>
//     return 0. The gate props stay unset on the A52s, so the dump paths
//     are unreachable in practice.

#define LOG_TAG "RpmhService"

#include <aidl/vendor/oplus/hardware/rpmh/BnRpmh.h>

#include <android/binder_ibinder.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/binder_stability.h>
#include <log/log.h>
#include <sys/system_properties.h>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "RpmhBackend.h"

namespace vendor::oplus::hardware::rpmh {
namespace {

using ::aidl::vendor::oplus::hardware::rpmh::BnRpmh;
using ::aidl::vendor::oplus::hardware::rpmh::PowerStateSubsystemSleepState;
using ::aidl::vendor::oplus::hardware::rpmh::Result;

std::string getProp(const char* name, const char* defaultValue) {
    char buf[PROP_VALUE_MAX] = {};
    const int len = ::__system_property_get(name, buf);
    if (len <= 0) {
        return defaultValue;
    }
    return std::string(buf, static_cast<size_t>(len));
}

bool rpmSupported() {
    return getProp("vendor.oplus.rpmh.support", "true") == "true";
}

bool triggerDumpEnabled() {
    return getProp("sys.oplus.rpmh.trigger_dump", "false") == "true" &&
           getProp("persist.version.confidential", "false") == "true";
}

void fillState(const RpmhBackend::State& in, PowerStateSubsystemSleepState* out) {
    out->name = in.name;
    out->version = in.version;
    out->residencyInMsecSinceBoot = in.residencyInMsecSinceBoot;
    out->totalTransitions = in.totalTransitions;
    out->lastEntryTimestampMs = in.lastEntryTimestampMs;
    out->supportedOnlyInSuspend = in.supportedOnlyInSuspend;
}

class RpmhService : public BnRpmh {
  public:
    ::ndk::ScopedAStatus getPowerStateSubsystemSleepState(
            const std::string& in_name, PowerStateSubsystemSleepState* out_subsystem,
            Result* _aidl_return) override {
        const uint32_t uid = static_cast<uint32_t>(::AIBinder_getCallingUid());
        if (uid >= 1001) {
            ALOGI("The user id %d is not allowed, return!", static_cast<int>(uid));
            *_aidl_return = Result::PERMISSION_DENIED;
            return ::ndk::ScopedAStatus::ok();
        }
        if (!rpmSupported()) {
            ALOGI("not support rpm service.");
            *_aidl_return = Result::UN_SUPPORTED;
            return ::ndk::ScopedAStatus::ok();
        }
        RpmhBackend::State state;
        const auto status = mBackend.getSingle(in_name, true, &state);
        if (status == RpmhBackend::Status::kUnsupported) {
            *_aidl_return = Result::UN_SUPPORTED;
            return ::ndk::ScopedAStatus::ok();
        }
        fillState(state, out_subsystem);
        *_aidl_return = Result::OK;
        return ::ndk::ScopedAStatus::ok();
    }

    ::ndk::ScopedAStatus getPowerStateSubsystemSleepStateList(
            std::vector<PowerStateSubsystemSleepState>* out_subsystemList,
            Result* _aidl_return) override {
        const uint32_t uid = static_cast<uint32_t>(::AIBinder_getCallingUid());
        if (uid >= 1001) {
            ALOGI("The user id %d is not allowed, return!", static_cast<int>(uid));
            *_aidl_return = Result::PERMISSION_DENIED;
            return ::ndk::ScopedAStatus::ok();
        }
        if (!rpmSupported()) {
            ALOGI("not support rpm service.");
            *_aidl_return = Result::UN_SUPPORTED;
            return ::ndk::ScopedAStatus::ok();
        }
        std::vector<RpmhBackend::State> states;
        mBackend.getList(true, &states);
        out_subsystemList->clear();
        out_subsystemList->reserve(states.size());
        for (const auto& state : states) {
            PowerStateSubsystemSleepState entry;
            fillState(state, &entry);
            out_subsystemList->push_back(std::move(entry));
        }
        *_aidl_return = Result::OK;
        return ::ndk::ScopedAStatus::ok();
    }

    ::ndk::ScopedAStatus triggerDumpType(int32_t in_type, int32_t* _aidl_return) override {
        const uint32_t uid = static_cast<uint32_t>(::AIBinder_getCallingUid());
        const bool propsEnabled = triggerDumpEnabled();
        if (uid == 1000 && !propsEnabled) {
            ALOGI("triggerDumpType feature not supported");
        }
        const auto outcome = mBackend.triggerDumpType(in_type, uid, propsEnabled);
        *_aidl_return = outcome.result;
        if (outcome.exceptionCode != 0) {
            if (outcome.exceptionCode == -3) {
                ALOGI("triggerDumpType type not supported");
            }
            return ::ndk::ScopedAStatus(
                    AStatus_fromExceptionCode(static_cast<binder_exception_t>(outcome.exceptionCode)));
        }
        if (outcome.result == 0) {
            ALOGI("write successfully");
        }
        return ::ndk::ScopedAStatus::ok();
    }

  private:
    RpmhBackend mBackend;
};

constexpr const char* kInstance = "vendor.oplus.hardware.rpmh.IRpmh/default";

}  // namespace
}  // namespace vendor::oplus::hardware::rpmh

int main() {
    using namespace vendor::oplus::hardware::rpmh;

    std::shared_ptr<RpmhService> service = ::ndk::SharedRefBase::make<RpmhService>();

    // BnRpmh::createBinder() marks the binder VINTF-stable when built with
    // -DBINDER_STABILITY_SUPPORT. Marking again is harmless and keeps the
    // requirement explicit at the registration site.
    AIBinder_markVintfStability(service->asBinder().get());

    const binder_status_t status = AServiceManager_addService(service->asBinder().get(), kInstance);
    if (status != STATUS_OK) {
        ALOGE("Failed to register %s (status %d)", kInstance, status);
        return 1;
    }
    ALOGI("Registered %s", kInstance);

    ABinderProcess_startThreadPool();
    ABinderProcess_joinThreadPool();
    return 0;
}
