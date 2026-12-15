/*
 * If not stated otherwise in this file or this component's LICENSE file the
 * following copyright and licenses apply:
 *
 * Copyright 2025 RDK Management
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
#ifndef MODULE_NAME
#define MODULE_NAME Plugin_PowerManager
#endif

#include <chrono>
#include <condition_variable>
#include <thread>
#include <future>
#include <bitset>
#include <atomic>
#include <vector>
#include <fstream>
#include <iterator>
#include <unistd.h>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include <core/Portability.h>
#include <core/Proxy.h>
#include <core/Services.h>
#include <gmock/gmock.h>

#include <interfaces/IPowerManager.h>
#include <interfaces/json/JsonData_PowerManager.h>

#include "PowerManagerHalMock.h"
#define private public
#define protected public
#include "PowerManagerImplementation.h"
#include "PowerManager.h"
#include "LambdaJob.h"
#include "PowerUtils.h"
#undef private
#undef protected
#include "WorkerPoolImplementation.h"

#include "IarmBusMock.h"
#include "MfrMock.h"
#include "RfcApiMock.h"
#include "TelemetryMock.h"
#include "WrapsMock.h"

// utils
#include "WaitGroup.h"

using namespace WPEFramework;
using ::testing::NiceMock;

using WakeupReason  = WPEFramework::Exchange::IPowerManager::WakeupReason;
using WakeupSrcType = WPEFramework::Exchange::IPowerManager::WakeupSrcType;
using PowerState = WPEFramework::Exchange::IPowerManager::PowerState;

namespace {
PWRMgr_PowerState_t expectedTimerWakeupHalState()
{
#ifdef CUSTOM_LGI
    return PWRMGR_POWERSTATE_STANDBY;
#else
    return PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP;
#endif
}

PowerState expectedTimerWakeupState()
{
#ifdef CUSTOM_LGI
    return PowerState::POWER_STATE_STANDBY;
#else
    return PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP;
#endif
}

// Intercept notification submission before Arm installs the round's handler.
// All jobs and timers continue to use the fixture's real worker pool.
class PreChangeSubmitGate : public Core::IWorkerPool {
public:
    PreChangeSubmitGate()
        : delegate(Core::IWorkerPool::Instance())
    {
        Core::IWorkerPool::Assign(nullptr);
        Core::IWorkerPool::Assign(this);
    }
    ~PreChangeSubmitGate() override
    {
        Core::IWorkerPool::Assign(nullptr);
        Core::IWorkerPool::Assign(&delegate);
    }
    ::ThreadId Id(const uint8_t index) const override { return delegate.Id(index); }
    void Submit(const Core::ProxyType<Core::IDispatch>& job) override
    {
        if (beforeSubmit) {
            auto callback = std::move(beforeSubmit);
            callback();
        }
        delegate.Submit(job);
    }
    void Schedule(const Core::Time& time, const Core::ProxyType<Core::IDispatch>& job) override { delegate.Schedule(time, job); }
    bool Reschedule(const Core::Time& time, const Core::ProxyType<Core::IDispatch>& job) override { return delegate.Reschedule(time, job); }
    uint32_t Revoke(const Core::ProxyType<Core::IDispatch>& job, const uint32_t waitTime) override { return delegate.Revoke(job, waitTime); }
    void Join() override { delegate.Join(); }
    const Metadata& Snapshot() const override { return delegate.Snapshot(); }

    std::function<void()> beforeSubmit;
private:
    Core::IWorkerPool& delegate;
};
}

#define TEST_LOG(x, ...) fprintf(stderr, "\033[1;32m[%s:%d](%s)<PID:%d><TID:%d>" x "\n\033[0m", __FILE__, __LINE__, __FUNCTION__, getpid(), gettid(), ##__VA_ARGS__); fflush(stderr);

template <typename Enum, int N = ((sizeof(int) * 8)-1)>
class EnumSet {
public:
    EnumSet() : bits(0) {}
    EnumSet(int val) : bits(val) {}

    void set(Enum e) {
        bits.set(static_cast<int>(e));
    }

    void set(Enum e, bool value) {
        if (value) {
            set(e);
        } else {
            reset(e);
        }
    }

    void reset(Enum e) {
        bits.reset(static_cast<int>(e));
    }


    bool test(Enum e) const {
        return bits.test(static_cast<int>(e));
    }

    std::string str() const {
        std::string result;
        std::stringstream ss;
        for (int i = N; i >= 0; --i) {
            if (bits.test(i)) {
                ss << "1";
            } else {
                ss << "0";
            }
            if (i % 8 == 0  && i != N && i != 0) {
                ss << "_";
            }
        }
        return ss.str();
    }

private:
    std::bitset<N+1> bits;
};

class TestPowerManager : public ::testing::Test {

protected:
    WrapsImplMock* p_wrapsImplMock     = nullptr;
    RfcApiImplMock* p_rfcApiImplMock   = nullptr;
    PowerManagerHalMock* p_powerManagerHalMock = nullptr;
    mfrMock *p_mfrMock = nullptr;
    IarmBusImplMock* p_iarmBusMock = nullptr;
    TelemetryApiImplMock* p_telemetryMock = nullptr;

public:
    bool wait_call = true;
    std::mutex m_mutex;
    Core::ProxyType<Plugin::PowerManagerImplementation> powerManagerImpl;
    EnumSet<PWRMGR_WakeupSrcType_t, PWRMGR_WAKEUPSRC_MAX> _wakeupSources;
    WaitGroup setupWg; // wait group created specifically for setup / init (SetUpMocks)

    struct PowerModePreChangeEvent : public WPEFramework::Exchange::IPowerManager::IModePreChangeNotification {
        MOCK_METHOD(void, OnPowerModePreChange, (const PowerState currentState, const PowerState newState, const int transactionId, const int stateChangeAfter), (override));

        BEGIN_INTERFACE_MAP(PowerModePreChangeEvent)
        INTERFACE_ENTRY(Exchange::IPowerManager::IModePreChangeNotification)
        END_INTERFACE_MAP
    };

    struct PowerModeChangeAcknowledgementEvent : public WPEFramework::Exchange::IPowerManager::IPowerModeChangeAcknowledgementRequested {
        MOCK_METHOD(void, OnPowerModeChangeAcknowledgementRequested, (const PowerState currentState, const PowerState newState, const int transactionId, const string& reason), (override));

        BEGIN_INTERFACE_MAP(PowerModeChangeAcknowledgementEvent)
        INTERFACE_ENTRY(Exchange::IPowerManager::IPowerModeChangeAcknowledgementRequested)
        END_INTERFACE_MAP
    };

    struct PowerModeChangedEvent : public WPEFramework::Exchange::IPowerManager::IModeChangedNotification {
        // Legacy 2-parameter overload; mocked here for interface completeness only. The
        // implementation always dispatches the 4-parameter overload below directly to sinks
        // that override it, so this one is never invoked on this mock.
        MOCK_METHOD(void, OnPowerModeChanged, (const PowerState, const PowerState), (override));
        // Dispatched unconditionally by the implementation (both CUSTOM_LGI and non-CUSTOM_LGI builds).
        MOCK_METHOD(void, OnPowerModeChanged, (const PowerState, const PowerState, const string &, const string &), (override));

        BEGIN_INTERFACE_MAP(PowerModeChangedEvent)
        INTERFACE_ENTRY(Exchange::IPowerManager::IModeChangedNotification)
        END_INTERFACE_MAP
    };

    // Models a legacy notification sink that only overrides the original 2-parameter
    // OnPowerModeChanged overload (as pre-existing out-of-tree clients do). Relies entirely on
    // IModeChangedNotification's default 4-parameter body to forward the call down to this
    // override, proving backward compatibility after the implementation moved to always
    // invoking the 4-parameter overload.
    struct LegacyPowerModeChangedEvent : public WPEFramework::Exchange::IPowerManager::IModeChangedNotification {
        MOCK_METHOD(void, OnPowerModeChanged, (const PowerState, const PowerState), (override));

        BEGIN_INTERFACE_MAP(LegacyPowerModeChangedEvent)
        INTERFACE_ENTRY(Exchange::IPowerManager::IModeChangedNotification)
        END_INTERFACE_MAP
    };

    struct DeepSleepWakeupEvent : public WPEFramework::Exchange::IPowerManager::IDeepSleepTimeoutNotification {
        MOCK_METHOD(void, OnDeepSleepTimeout, (const int), (override));

        BEGIN_INTERFACE_MAP(DeepSleepWakeupEvent)
        INTERFACE_ENTRY(Exchange::IPowerManager::IDeepSleepTimeoutNotification)
        END_INTERFACE_MAP
    };

    struct RebootEvent : public WPEFramework::Exchange::IPowerManager::IRebootNotification {
        MOCK_METHOD(void, OnRebootBegin, (const string&, const string&, const string&), (override));

        BEGIN_INTERFACE_MAP(RebootEvent)
        INTERFACE_ENTRY(Exchange::IPowerManager::IRebootNotification)
        END_INTERFACE_MAP
    };

    struct NetworkStandbyChangedEvent : public WPEFramework::Exchange::IPowerManager::INetworkStandbyModeChangedNotification {
        MOCK_METHOD(void, OnNetworkStandbyModeChanged, (const bool), (override));

        BEGIN_INTERFACE_MAP(NetworkStandbyChangedEvent)
        INTERFACE_ENTRY(Exchange::IPowerManager::INetworkStandbyModeChangedNotification)
        END_INTERFACE_MAP
    };

    TestPowerManager()
        : _wakeupSources(0xFF)
    {
        SetUpMocks();

        if (system("mkdir -p /mnt/secure_storage/pwrmgr && rm -f /mnt/secure_storage/pwrmgr/schedules.stg") != 0) {
            ADD_FAILURE() << "failed to prepare wakeup schedule storage";
        }

        setupWg.Add(1);
        powerManagerImpl = Core::ProxyType<Plugin::PowerManagerImplementation>::Create();

#ifndef CUSTOM_LGI
        // Exercise the upstream build's no-schedule configuration even when CI
        // passes a schedules-file path to the shared build.
        powerManagerImpl->_powerController._deepSleepWakeupSettings._wakeupScheduleRegister = nullptr;
        powerManagerImpl->_wakeupScheduleRegister.reset();
#endif

        TEST_LOG("MIL: Await mfrGetTemperature to start testCase");
        setupWg.Wait();

        // Default Wake-On-LAN is disabled
        EXPECT_FALSE(_wakeupSources.test(PWRMGR_WAKEUPSRC_WIFI));
        EXPECT_FALSE(_wakeupSources.test(PWRMGR_WAKEUPSRC_LAN));

        TEST_LOG("MIL: >> Exec test now testCase");
    }

    void SetUpMocks()
    {
        p_wrapsImplMock = new NiceMock<WrapsImplMock>;
        Wraps::setImpl(p_wrapsImplMock);

        p_rfcApiImplMock = new NiceMock<RfcApiImplMock>;
        RfcApi::setImpl(p_rfcApiImplMock);

        p_iarmBusMock = new testing::NiceMock<IarmBusImplMock>;
        IarmBus::setImpl(p_iarmBusMock);

        p_powerManagerHalMock = new NiceMock<PowerManagerHalMock>;
        PowerManagerAPI::setImpl(p_powerManagerHalMock);

        p_mfrMock = new NiceMock<mfrMock>;
        mfr::setImpl(p_mfrMock);

        p_telemetryMock = new NiceMock<TelemetryApiImplMock>;
        TelemetryApi::setImpl(p_telemetryMock);
        ON_CALL(*p_telemetryMock, t2_event_s(::testing::_, ::testing::_))
            .WillByDefault(::testing::Return(T2ERROR_SUCCESS));
        ON_CALL(*p_telemetryMock, t2_event_d(::testing::_, ::testing::_))
            .WillByDefault(::testing::Return(T2ERROR_SUCCESS));

        EXPECT_CALL( *p_powerManagerHalMock, PLAT_INIT())
            .WillOnce(::testing::Return(PWRMGR_SUCCESS));

        EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_INIT())
            .WillOnce(::testing::Return(DEEPSLEEPMGR_SUCCESS));

        ON_CALL(*p_rfcApiImplMock, getRFCParameter(::testing::_, ::testing::_, ::testing::_))
            .WillByDefault(::testing::Invoke(
                [](char* pcCallerID, const char* pcParameterName, RFC_ParamData_t* pstParamData) {
                    if (strcmp("RFC_DATA_ThermalProtection_POLL_INTERVAL", pcParameterName) == 0) {
                        strcpy(pstParamData->value, "1");
                        return WDMP_SUCCESS;
                    } else if (strcmp("RFC_ENABLE_ThermalProtection", pcParameterName) == 0) {
                        strcpy(pstParamData->value, "true");
                        return WDMP_SUCCESS;
                    } else if (strcmp("RFC_DATA_ThermalProtection_DEEPSLEEP_GRACE_INTERVAL", pcParameterName) == 0) {
                        strcpy(pstParamData->value, "6");
                        return WDMP_SUCCESS;
                    } else {
                        /* The default threshold values will assign, if RFC call failed */
                        return WDMP_FAILURE;
                    }
                }));

        // called from ThermalController constructor in initializeThermalProtection
        EXPECT_CALL(*p_mfrMock, mfrSetTempThresholds(::testing::_, ::testing::_))
            .WillOnce(::testing::Invoke(
                [](int high, int critical) {
                    EXPECT_EQ(high, 100);
                    EXPECT_EQ(critical, 110);
                    return mfrERR_NONE;
                }));

        // called from pollThermalLevels
        EXPECT_CALL(*p_mfrMock, mfrGetTemperature(::testing::_, ::testing::_, ::testing::_))
            .WillRepeatedly(::testing::Invoke(
                [this](mfrTemperatureState_t* state, int* temperatureValue, int* wifiTemp) {
                    *state            = mfrTEMPERATURE_NORMAL;
                    *temperatureValue = 40;
                    *wifiTemp         = 35;
                    TEST_LOG("signal mfrGetTemperature from testCase");
                    setupWg.Done();
                    return mfrERR_NONE;
                }));

        // called from PowerController::init (constructor)
        EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_GetPowerState(::testing::_))
            .WillRepeatedly(::testing::Invoke(
                [](PWRMgr_PowerState_t* powerState) {
                    *powerState = PWRMGR_POWERSTATE_OFF; // by default over boot up, return PowerState OFF
                    return PWRMGR_SUCCESS;
                }));

        // called from PowerController::init (constructor)
        EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
            .WillRepeatedly(::testing::Invoke(
                [](PWRMgr_PowerState_t powerState) {
                    // All tests are run without settings file
#ifdef PLATCO_BOOTTO_STANDBY
                    // If BOOTTO_STANDBY is enabled, device boots in STANDBY by default.
                    EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY);
#else
                    // default expected power state is ON
                    EXPECT_EQ(powerState, PWRMGR_POWERSTATE_ON);
#endif
                    return PWRMGR_SUCCESS;
                }));

        EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetWakeupSrc(::testing::_, ::testing::_))
            .WillRepeatedly(::testing::Invoke(
                [this](PWRMGR_WakeupSrcType_t wakeupSrc, bool enabled) {
                    _wakeupSources.set(wakeupSrc, enabled);
                    return PWRMGR_SUCCESS;
                }));

        EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_GetWakeupSrc(::testing::_, ::testing::_))
            .WillRepeatedly(::testing::Invoke(
                [this](PWRMGR_WakeupSrcType_t wakeupSrc, bool *enabled) {
                    EXPECT_TRUE(nullptr != enabled);
                    *enabled = _wakeupSources.test(wakeupSrc);
                    return PWRMGR_SUCCESS;
                }));
    }

    void TearDownMocks()
    {
    }

    ~TestPowerManager() override
    {
        TEST_LOG("MIL: << Done Exec testCase cleanup now");
        TEST_LOG("DTOR is called, %p", this);
        WaitGroup wg;
        wg.Add();

        EXPECT_CALL(*p_powerManagerHalMock, PLAT_TERM())
            .WillOnce(::testing::Invoke([]() {
                return PWRMGR_SUCCESS;
            }));

        EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_TERM())
            .WillOnce(::testing::Invoke([&]() {
                wg.Done();
                return DEEPSLEEPMGR_SUCCESS;
            }));

        if (powerManagerImpl.IsValid()) {
            EXPECT_EQ(powerManagerImpl.IsValid(), true);
            TEST_LOG(">> Release powerManagerImpl %p", &(*powerManagerImpl));
            powerManagerImpl.Release();
            EXPECT_EQ(powerManagerImpl.IsValid(), false);
            TEST_LOG("<< Released powerManagerImpl");
        }

        wg.Wait();

        Wraps::setImpl(nullptr);
        if (p_wrapsImplMock != nullptr) {
            delete p_wrapsImplMock;
            p_wrapsImplMock = nullptr;
        }

        RfcApi::setImpl(nullptr);
        if (p_rfcApiImplMock != nullptr) {
            delete p_rfcApiImplMock;
            p_rfcApiImplMock = nullptr;
        }

        IarmBus::setImpl(nullptr);
        if (p_iarmBusMock != nullptr) {
            delete p_iarmBusMock;
            p_iarmBusMock = nullptr;
        }

        PowerManagerAPI::setImpl(nullptr);
        if (p_powerManagerHalMock != nullptr) {
            delete p_powerManagerHalMock;
            p_powerManagerHalMock = nullptr;
        }

        mfr::setImpl(nullptr);
        if (p_mfrMock != nullptr) {
            delete p_mfrMock;
            p_mfrMock = nullptr;
        }

        TelemetryApi::setImpl(nullptr);
        if (p_telemetryMock != nullptr) {
            delete p_telemetryMock;
            p_telemetryMock = nullptr;
        }

        TearDownMocks();

        if (0 != system("rm /opt/uimgr_settings.bin")) { /* do nothing */
        }

        // Although this file is not created always
        // delete to avoid dependency among test cases
        if (0 != system("rm -f /tmp/deepSleepDelayTimer")) { /* do nothing */
        }
        if (0 != system("rm -f /tmp/deepSleepWakeupTimer")) { /* do nothing */
        }
        if (0 != system("rm -f /tmp/ignoredeepsleep")) { /* do nothing */
        }
        if (0 != system("rm -f /mnt/secure_storage/pwrmgr/schedules.stg")) { /* do nothing */
        }

        // in some rare cases we saw settings file being reused from
        // old testcase, fs sync would resolve such issues
        if (0 != system("sync")) {
            // do nothing
        }
    }

    static void SetUpTestSuite()
    {
        // static WorkerPoolImplementation workerPool(4, WPEFramework::Core::Thread::DefaultStackSize(), 16);
        static WorkerPoolImplementation workerPool(4, 64 * 1024, 16);
        WPEFramework::Core::WorkerPool::Assign(&workerPool);
        workerPool.Run();
    }

    PowerState initialPowerState()
    {
#ifdef PLATCO_BOOTTO_STANDBY
        // If BOOTTO_STANDBY is enabled, device boots in STANDBY by default.
        return PowerState::POWER_STATE_STANDBY;
#else
        // default expected power state is ON
        return PowerState::POWER_STATE_ON;
#endif
    }
};

TEST_F(TestPowerManager, GetLastWakeupReason)
{
    WakeupReason wakeupReason = WakeupReason::WAKEUP_REASON_UNKNOWN;

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_GetLastWakeupReason(::testing::_))
        .WillOnce(::testing::Invoke(
            [](DeepSleep_WakeupReason_t* wakeupReason) {
                *wakeupReason = DEEPSLEEP_WAKEUPREASON_IR;
                return DEEPSLEEPMGR_SUCCESS;
            }));

    uint32_t status = powerManagerImpl->GetLastWakeupReason(wakeupReason);

    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(wakeupReason, WakeupReason::WAKEUP_REASON_IR);
}

TEST_F(TestPowerManager, GetLastWakeupKeyCode)
{
    int wakeupKeyCode = 0;

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_GetLastWakeupKeyCode(::testing::_))
        .WillOnce(::testing::Invoke(
            [](DeepSleepMgr_WakeupKeyCode_Param_t* param) {
                // ASSERT_TRUE(param != nullptr);
                EXPECT_TRUE(param != nullptr);
                param->keyCode = 1234;
                return DEEPSLEEPMGR_SUCCESS;
            }));

    uint32_t status = powerManagerImpl->GetLastWakeupKeyCode(wakeupKeyCode);

    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(wakeupKeyCode, 1234);
}

TEST_F(TestPowerManager, GetTimeSinceWakeup_NoWakeupOccurred)
{
    // Test case: Device has not woken up yet (in standby or initial state)
    // Expected: secondsSinceWakeup should be 0

    WPEFramework::Exchange::IPowerManager::TimeSinceWakeup timeSinceWakeup;
    timeSinceWakeup.secondsSinceWakeup = 999; // Initialize with non-zero value

    uint32_t status = powerManagerImpl->GetTimeSinceWakeup(timeSinceWakeup);

    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(timeSinceWakeup.secondsSinceWakeup, 0);
}

TEST_F(TestPowerManager, GetTimeSinceWakeup_AfterWakeup)
{
    // Test case: Transition to ON state to trigger wakeup timestamp, then measure elapsed time

    // Set up mock expectations for state transitions
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_ON);
                return PWRMGR_SUCCESS;
            }));

    // Now transition back to ON - this will trigger UpdateWakeupTime()
    uint32_t status = powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_ON, "test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    // Sleep for a short duration to allow time to elapse since wakeup
    std::this_thread::sleep_for(std::chrono::seconds(2));

    // Now get the time since wakeup
    WPEFramework::Exchange::IPowerManager::TimeSinceWakeup timeSinceWakeup;
    status = powerManagerImpl->GetTimeSinceWakeup(timeSinceWakeup);

    EXPECT_EQ(status, Core::ERROR_NONE);
    // The elapsed time should be at least 2 seconds
    EXPECT_GE(timeSinceWakeup.secondsSinceWakeup, 2);
    EXPECT_LE(timeSinceWakeup.secondsSinceWakeup, 5);
}

using WakeupSourceConfigIteratorImpl = WPEFramework::Core::Service<WPEFramework::RPC::IteratorType<WPEFramework::Exchange::IPowerManager::IWakeupSourceConfigIterator>>;

TEST_F(TestPowerManager, SetWakeupSourceConfig)
{
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetWakeupSrc(::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMGR_WakeupSrcType_t wakeupSrc, bool enabled) {
                EXPECT_EQ(wakeupSrc, PWRMGR_WAKEUPSRC_WIFI);
                EXPECT_EQ(enabled, true);
                return PWRMGR_SUCCESS;
            }));

    std::list<WPEFramework::Exchange::IPowerManager::WakeupSourceConfig> configs = {{WakeupSrcType::WAKEUP_SRC_WIFI, true}};
    auto iterator = WakeupSourceConfigIteratorImpl::Create<WPEFramework::Exchange::IPowerManager::IWakeupSourceConfigIterator>(configs);

    uint32_t status = powerManagerImpl->SetWakeupSourceConfig(iterator);

    EXPECT_EQ(status, Core::ERROR_NONE);
}

TEST_F(TestPowerManager, GetWakeupSourceConfig)
{
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_GetWakeupSrc(::testing::_, ::testing::_))
        .Times(10)
        .WillRepeatedly(::testing::Invoke(
            [](PWRMGR_WakeupSrcType_t wakeupSrc, bool* enabled) {
                EXPECT_TRUE(enabled != nullptr);

                if (PWRMGR_WAKEUPSRC_WIFI == wakeupSrc) {
                    *enabled = true;
                } else {
                    *enabled = false;
                }
                return PWRMGR_SUCCESS;
            }));

    WPEFramework::RPC::IIteratorType<WPEFramework::Exchange::IPowerManager::WakeupSourceConfig, WPEFramework::Exchange::IDS::ID_POWER_MANAGER_WAKEUP_SRC_ITERATOR>* _wakeupSources{};

    uint32_t status = powerManagerImpl->GetWakeupSourceConfig(_wakeupSources);
    EXPECT_EQ(status, Core::ERROR_NONE);

    WPEFramework::Exchange::IPowerManager::WakeupSourceConfig config{WakeupSrcType::WAKEUP_SRC_UNKNOWN, false};

    EXPECT_EQ(_wakeupSources->Count(), 10U);

    while (_wakeupSources->Next(config)) {
        if (WakeupSrcType::WAKEUP_SRC_WIFI == config.wakeupSource) {
            EXPECT_EQ(config.enabled, true);
        } else {
            EXPECT_EQ(config.enabled, false);
        }
    }
}

TEST_F(TestPowerManager, GetPowerStateBeforeReboot)
{
    PowerState powerState = PowerState::POWER_STATE_UNKNOWN;
    auto status           = powerManagerImpl->GetPowerStateBeforeReboot(powerState);
    EXPECT_EQ(status, Core::ERROR_NONE);
}

TEST_F(TestPowerManager, GetCoreTemperature)
{
    float temp  = 0;
    auto status = powerManagerImpl->GetThermalState(temp);
    EXPECT_EQ(temp, 40.0); // 40 is set in SetUpMocks
    EXPECT_EQ(status, Core::ERROR_NONE);
}

// Regression test: the implementation always invokes the 4-parameter OnPowerModeChanged
// overload on every registered sink (regardless of CUSTOM_LGI). A sink that only overrides
// the legacy 2-parameter overload must still receive the event, via
// IModeChangedNotification's default 4-parameter body forwarding down to it.
TEST_F(TestPowerManager, LegacyTwoParamNotificationStillReceivesEvent)
{
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    WaitGroup wg;
    wg.Add();
    Core::ProxyType<LegacyPowerModeChangedEvent> legacyModeChanged = Core::ProxyType<LegacyPowerModeChangedEvent>::Create();
    EXPECT_CALL(*legacyModeChanged, OnPowerModeChanged(::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                wg.Done();
            }));

    auto status = powerManagerImpl->Register(&(*legacyModeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    int keyCode = 0;
    status      = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    wg.Wait();

    status = powerManagerImpl->Unregister(&(*legacyModeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

TEST_F(TestPowerManager, PowerModePreChangeAck)
{
    Exchange::IPowerManager* legacy = &(*powerManagerImpl);
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    int keyCode = 0;

    uint32_t clientId  = 0;
    int transaction_id = 0;
    uint32_t status    = powerManagerImpl->AddPowerModePreChangeClient("l1-test-client", clientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();

    status = powerManagerImpl->Register(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);

    WaitGroup wg;
    wg.Add();
    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int transactionId, const int stateChangeAfter) {
                transaction_id = transactionId;
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                EXPECT_EQ(stateChangeAfter, 1);
                // Test invalid parameters FIRST before modifying state
                // Acknowledge - Change Complete with invalid transactionId
                auto status = powerManagerImpl->PowerModePreChangeComplete(clientId, transactionId + 10);
                EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);
                // Acknowledge - Change Complete with invalid clientId
                status = powerManagerImpl->PowerModePreChangeComplete(clientId + 10, transactionId);
                EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

                // Now set valid delays
                // Delay power mode change by 10 seconds
                status = legacy->DelayPowerModeChangeBy(clientId, transactionId, 10);
                EXPECT_EQ(status, Core::ERROR_NONE);

                // delay by larger value (extends the timeout)
                status = legacy->DelayPowerModeChangeBy(clientId, transactionId, 30);
                EXPECT_EQ(status, Core::ERROR_NONE);

                // valid PowerModePreChangeComplete
                status = powerManagerImpl->PowerModePreChangeComplete(clientId, transaction_id);
                EXPECT_EQ(status, Core::ERROR_NONE);

                wg.Done();
            }));

    // Even though same state is set multiple times only one pre change notification is invoked
    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    wg.Wait();

    // some delay to destroy AckController after IModeChanged notification
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState    = PowerState::POWER_STATE_UNKNOWN;

    status = powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
    EXPECT_EQ(prevState, initialPowerState());

    status = powerManagerImpl->RemovePowerModePreChangeClient(clientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Unregister(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

TEST_F(TestPowerManager, DelayPowerModeChangeByRenegotiatesUnlimitedWithNewTransactions)
{
    std::atomic<uint32_t> halCalls(0);
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(1)
        .WillOnce(::testing::Invoke([&](PWRMgr_PowerState_t) {
            ++halCalls;
            return PWRMGR_SUCCESS;
        }));

    uint32_t clientId1 = 0;
    uint32_t clientId2 = 0;
    uint32_t ackClientId = 0;
    ASSERT_EQ(powerManagerImpl->AddPowerModePreChangeClient("renegotiate-client-1", clientId1), Core::ERROR_NONE);
    ASSERT_EQ(powerManagerImpl->AddPowerModePreChangeClient("renegotiate-client-2", clientId2), Core::ERROR_NONE);
    ASSERT_EQ(powerManagerImpl->AddPowerModeChangeAcknowledgementClient("renegotiate-ack-client", ackClientId), Core::ERROR_NONE);

    auto preChangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    auto ackEvent = Core::ProxyType<PowerModeChangeAcknowledgementEvent>::Create();
    auto modeChangedEvent = Core::ProxyType<PowerModeChangedEvent>::Create();
    ASSERT_EQ(powerManagerImpl->Register(&(*preChangeEvent)), Core::ERROR_NONE);
    ASSERT_EQ(powerManagerImpl->Register(&(*ackEvent)), Core::ERROR_NONE);
    ASSERT_EQ(powerManagerImpl->Register(&(*modeChangedEvent)), Core::ERROR_NONE);

    WaitGroup rounds;
    rounds.Add(3);
    WaitGroup firstDelay;
    firstDelay.Add();
    WaitGroup ackCompleted;
    ackCompleted.Add();
    WaitGroup stateChanged;
    stateChanged.Add();

    std::atomic<int> eventCount(0);
    int transactionId = -1;
    EXPECT_CALL(*preChangeEvent, OnPowerModePreChange(::testing::_, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, ::testing::_, ::testing::_))
        .Times(3)
        .WillRepeatedly(::testing::Invoke(
            [&](const PowerState, const PowerState, const int notifiedTransactionId, const int) {
                const int round = ++eventCount;
                if (round == 1) {
                    transactionId = notifiedTransactionId;
                    EXPECT_EQ(powerManagerImpl->PowerModePreChangeComplete(clientId2, notifiedTransactionId), Core::ERROR_NONE);
                    EXPECT_EQ(powerManagerImpl->DelayPowerModeChangeAndRenegotiate(clientId1, notifiedTransactionId, 1), Core::ERROR_NONE);
                    EXPECT_EQ(powerManagerImpl->PowerModePreChangeComplete(clientId2, notifiedTransactionId), Core::ERROR_INVALID_PARAMETER);
                    EXPECT_EQ(powerManagerImpl->DelayPowerModeChangeBy(clientId2, notifiedTransactionId, 30), Core::ERROR_INVALID_PARAMETER);
                    EXPECT_EQ(powerManagerImpl->DelayPowerModeChangeAndRenegotiate(clientId2, notifiedTransactionId, 30), Core::ERROR_INVALID_PARAMETER);
                    EXPECT_TRUE(powerManagerImpl->_modeChangeController->RenegotiationRequested());
                    firstDelay.Done();
                } else if (round == 2) {
                    EXPECT_NE(notifiedTransactionId, transactionId);
                    EXPECT_EQ(powerManagerImpl->PowerModePreChangeComplete(clientId2, transactionId), Core::ERROR_INVALID_PARAMETER);
                    EXPECT_EQ(powerManagerImpl->DelayPowerModeChangeBy(clientId2, transactionId, 30), Core::ERROR_INVALID_PARAMETER);
                    EXPECT_EQ(powerManagerImpl->DelayPowerModeChangeAndRenegotiate(clientId2, transactionId, 30), Core::ERROR_INVALID_PARAMETER);
                    transactionId = notifiedTransactionId;
                    EXPECT_EQ(powerManagerImpl->DelayPowerModeChangeAndRenegotiate(clientId1, notifiedTransactionId, 1), Core::ERROR_NONE);
                } else {
                    EXPECT_NE(notifiedTransactionId, transactionId);
                    EXPECT_EQ(powerManagerImpl->PowerModePreChangeComplete(clientId2, transactionId), Core::ERROR_INVALID_PARAMETER);
                    transactionId = notifiedTransactionId;
                    EXPECT_EQ(powerManagerImpl->PowerModePreChangeComplete(clientId1, notifiedTransactionId), Core::ERROR_NONE);
                }
                rounds.Done();
            }));

    EXPECT_CALL(*ackEvent, OnPowerModeChangeAcknowledgementRequested(::testing::_, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState, const PowerState, const int ackTransactionId, const string& reason) {
                EXPECT_EQ(reason, "original-renegotiation-reason");
                EXPECT_EQ(powerManagerImpl->PowerModeChangeAcknowledgement(ackClientId, ackTransactionId), Core::ERROR_NONE);
                ackCompleted.Done();
            }));
    EXPECT_CALL(*modeChangedEvent, OnPowerModeChanged(
        ::testing::_, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState, const PowerState, const string&, const string&) { stateChanged.Done(); }));

    ASSERT_EQ(powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, "original-renegotiation-reason"),
        Core::ERROR_NONE);
    firstDelay.Wait();

    // A repeated request for the active target remains a no-op and does not replace its reason.
    EXPECT_EQ(powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, "replacement-reason"),
        Core::ERROR_NONE);

    rounds.Wait();
    EXPECT_EQ(eventCount.load(), 3);
    EXPECT_EQ(halCalls.load(), 0U);

    // Client 2 acknowledged before the first restart, but must acknowledge again in the final round.
    EXPECT_EQ(powerManagerImpl->PowerModePreChangeComplete(clientId2, transactionId), Core::ERROR_NONE);
    ackCompleted.Wait();
    stateChanged.Wait();
    EXPECT_EQ(halCalls.load(), 1U);

    EXPECT_EQ(powerManagerImpl->RemovePowerModePreChangeClient(clientId1), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->RemovePowerModePreChangeClient(clientId2), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->RemovePowerModeChangeAcknowledgementClient(ackClientId), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->Unregister(&(*preChangeEvent)), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->Unregister(&(*ackEvent)), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->Unregister(&(*modeChangedEvent)), Core::ERROR_NONE);
}

TEST_F(TestPowerManager, LegacyDelayAndRenegotiationUseMainInterface)
{
    Exchange::IPowerManager* service = &(*powerManagerImpl);
    auto legacy = service->QueryInterface<Exchange::IPowerManager>();
    ASSERT_NE(legacy, nullptr);
    EXPECT_EQ(legacy->DelayPowerModeChangeBy(0, 0, 1), Core::ERROR_INVALID_PARAMETER);
    EXPECT_EQ(legacy->DelayPowerModeChangeAndRenegotiate(0, 0, 1), Core::ERROR_INVALID_PARAMETER);
    legacy->Release();
}

TEST_F(TestPowerManager, RenegotiationJsonUsesDistinctThreeArgumentMethod)
{
    JsonData::PowerManager::DelayPowerModeChangeByParamsInfo legacy;
    ASSERT_TRUE(legacy.FromString(R"({"clientId":1,"transactionId":2,"delayPeriod":3})"));
    EXPECT_TRUE(legacy.IsDataValid());
    JsonData::PowerManager::DelayPowerModeChangeByParamsInfo restart;
    ASSERT_TRUE(restart.FromString(R"({"clientId":1,"transactionId":2,"delayPeriod":3})"));
    EXPECT_TRUE(restart.IsDataValid());
    EXPECT_EQ(restart.ClientId.Value(), 1U);
    EXPECT_EQ(restart.TransactionId.Value(), 2);
    EXPECT_EQ(restart.DelayPeriod.Value(), 3);
}

TEST_F(TestPowerManager, RenegotiationKeepsLongestDeadlineAndAcceptsSubsequentDelays)
{
    auto controller = std::make_shared<Plugin::PowerManagerImplementation::PreModeChangeController>(
        PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
    controller->AckAwait(1);
    controller->AckAwait(2);
    const int transaction = controller->TransactionId();
    EXPECT_EQ(controller->Reschedule(1, transaction + 1, 100), Core::ERROR_INVALID_PARAMETER);
    EXPECT_EQ(controller->Reschedule(3, transaction, 100), Core::ERROR_INVALID_PARAMETER);
    ASSERT_EQ(controller->Reschedule(1, transaction, 300), Core::ERROR_NONE);
    const auto longest = controller->_timeout;
    ASSERT_EQ(controller->Reschedule(2, transaction, 100, true), Core::ERROR_NONE);
    EXPECT_TRUE(controller->_timeout == longest);

    std::promise<void> expired;
    auto expiration = expired.get_future();
    auto inlineCompletion = controller->Arm(10, [&](bool timedOut, bool aborted) {
        EXPECT_TRUE(timedOut);
        EXPECT_FALSE(aborted);
        EXPECT_TRUE(controller->RenegotiationRequested());
        expired.set_value();
    });
    EXPECT_FALSE(inlineCompletion);
    EXPECT_TRUE(controller->_timeout == longest);
    ASSERT_EQ(controller->Reschedule(1, transaction, 600), Core::ERROR_NONE);
    const auto extended = controller->_timeout;
    EXPECT_TRUE(extended > longest);
    ASSERT_EQ(controller->Reschedule(2, transaction, 100, true), Core::ERROR_NONE);
    EXPECT_TRUE(controller->_timeout == extended);
    // Model an old timeout already dispatched before the deadline was extended.
    controller->_timerJob->Dispatch();
    ASSERT_EQ(controller->Ack(1, transaction), Core::ERROR_NONE);
    ASSERT_EQ(controller->Ack(2, transaction), Core::ERROR_NONE);
    EXPECT_TRUE(controller->Pending().empty());
    EXPECT_EQ(expiration.wait_for(std::chrono::milliseconds(400)), std::future_status::timeout);
    EXPECT_EQ(expiration.wait_for(std::chrono::seconds(2)), std::future_status::ready);
}

TEST_F(TestPowerManager, AcknowledgementRetainsControllerDuringReentrantReplacement)
{
    auto controller = std::make_shared<Plugin::PowerManagerImplementation::PreModeChangeController>(
        PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
    controller->AckAwait(1);
    const int transaction = controller->TransactionId();
    const std::weak_ptr<Plugin::PowerManagerImplementation::PreModeChangeController> weakController(controller);
    bool completed = false;
    auto completion = controller->Arm(60000, [&, retained = controller](bool timedOut, bool aborted) {
        EXPECT_FALSE(timedOut);
        EXPECT_FALSE(aborted);
        EXPECT_EQ(retained.get(), controller.get());
        controller.reset();
        EXPECT_FALSE(weakController.expired());
        completed = true;
    });
    ASSERT_FALSE(completion);
    auto* rawController = controller.get();
    EXPECT_EQ(rawController->Ack(1, transaction), Core::ERROR_NONE);
    EXPECT_TRUE(completed);
    EXPECT_TRUE(weakController.expired());
}

TEST_F(TestPowerManager, RenegotiationCannotReviveCompletedRound)
{
    auto controller = std::make_shared<Plugin::PowerManagerImplementation::PreModeChangeController>(
        PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
    controller->AckAwait(1);
    const int transaction = controller->TransactionId();
    std::promise<void> expired;
    auto expiration = expired.get_future();
    controller->Schedule(10, [&](bool, bool) { expired.set_value(); });
    ASSERT_EQ(expiration.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(controller->Reschedule(1, transaction, 10, true), Core::ERROR_ILLEGAL_STATE);
    EXPECT_EQ(controller->Reschedule(1, transaction, 10), Core::ERROR_ILLEGAL_STATE);
    EXPECT_FALSE(controller->RenegotiationRequested());
}

TEST_F(TestPowerManager, SynchronousRenegotiationTransfersCompletionUntilFinalRound)
{
#ifdef CUSTOM_LGI
    const auto target = PowerState::POWER_STATE_STANDBY;
#else
    const auto target = PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP;
#endif
    uint32_t clientId = 0;
    ASSERT_EQ(powerManagerImpl->AddPowerModePreChangeClient("sync-retry", clientId), Core::ERROR_NONE);
    auto event = Core::ProxyType<PowerModePreChangeEvent>::Create();
    std::atomic<int> rounds(0);
    std::atomic<int> finishes(0);
    std::promise<void> finished;
    auto done = finished.get_future();
    WaitGroup notified;
    notified.Add(2);
    int oldId = 0;
    EXPECT_CALL(*event, OnPowerModePreChange(PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, target, ::testing::_, 0))
        .Times(2).WillRepeatedly(::testing::Invoke([&](PowerState, PowerState, int id, int) {
            if (++rounds == 1) {
                EXPECT_EQ(id, oldId);
            } else {
                EXPECT_NE(id, oldId);
            }
            notified.Done();
        }));
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Return(PWRMGR_SUCCESS));
    ASSERT_EQ(powerManagerImpl->Register(&(*event)), Core::ERROR_NONE);
    powerManagerImpl->_apiLock.Lock();
    auto start = powerManagerImpl->preparePowerModePreChange(0,
        PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, target, "sync-retry", [&]() {
            ++finishes;
            finished.set_value();
        });
    oldId = powerManagerImpl->_modeChangeController->TransactionId();
    EXPECT_EQ(powerManagerImpl->_modeChangeController->Reschedule(clientId, oldId, 100, true), Core::ERROR_NONE);
    powerManagerImpl->_apiLock.Unlock();
    start();
    EXPECT_EQ(finishes.load(), 0);
    EXPECT_EQ(done.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    notified.Wait();
    EXPECT_EQ(rounds.load(), 2);
    EXPECT_EQ(finishes.load(), 1);
    EXPECT_EQ(powerManagerImpl->Unregister(&(*event)), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->RemovePowerModePreChangeClient(clientId), Core::ERROR_NONE);
}

TEST_F(TestPowerManager, NegotiationArmingDefersImmediateCompletions)
{
    for (int scenario = 0; scenario < 3; ++scenario) {
        auto controller = std::make_shared<Plugin::PowerManagerImplementation::PreModeChangeController>(
            PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
        if (scenario != 0) {
            controller->AckAwait(1);
        }
        if (scenario == 2) {
            controller->revoke(0);
        }
        bool called = false;
        std::future<uint32_t> query;
        powerManagerImpl->_apiLock.Lock();
        auto completion = controller->Arm(scenario == 1 ? 0 : 1000,
            [&](bool timedOut, bool aborted) {
                called = true;
                EXPECT_FALSE(timedOut);
                EXPECT_EQ(aborted, scenario == 2);
                query = std::async(std::launch::async, [&]() {
                    PowerState current, previous;
                    return powerManagerImpl->GetPowerState(current, previous);
                });
                EXPECT_EQ(query.wait_for(std::chrono::seconds(1)), std::future_status::ready);
            });
        EXPECT_FALSE(called);
        powerManagerImpl->_apiLock.Unlock();
        ASSERT_TRUE(completion);
        completion();
        EXPECT_TRUE(called);
        EXPECT_EQ(query.get(), Core::ERROR_NONE);
        EXPECT_FALSE(controller->_timerJob.IsValid());
    }
}

TEST_F(TestPowerManager, TPSPrearmCancellationCompletesSynchronousRenegotiationExactlyOnce)
{
#ifndef OVERRIDE_NEGOTIATION_ON_TPS
    GTEST_SKIP() << "TPS override disabled";
#else
    uint32_t clientId = 0;
    ASSERT_EQ(powerManagerImpl->AddPowerModePreChangeClient("tps-prearm", clientId), Core::ERROR_NONE);
    std::atomic<int> finishes(0);
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(PWRMGR_POWERSTATE_OFF))
        .WillOnce(::testing::Return(PWRMGR_SUCCESS));
    powerManagerImpl->_apiLock.Lock();
    auto start = powerManagerImpl->preparePowerModePreChange(0,
        PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, expectedTimerWakeupState(), "old-sync",
        [&]() { ++finishes; });
    const auto old = powerManagerImpl->_modeChangeController;
    EXPECT_EQ(old->Reschedule(clientId, old->TransactionId(), 60000, true), Core::ERROR_NONE);
    powerManagerImpl->_apiLock.Unlock();

    EXPECT_EQ(powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_OFF, "TPS"), Core::ERROR_NONE);
    EXPECT_EQ(finishes.load(), 0); // No handler exists until the retained start runs.
    EXPECT_TRUE(old->_cancelled);
    EXPECT_FALSE(powerManagerImpl->_modeChangeController);
    start();
    EXPECT_EQ(finishes.load(), 1);
    EXPECT_FALSE(old->IsRunning());
    EXPECT_FALSE(old->_timerJob.IsValid());
    old->revoke(0);
    EXPECT_EQ(finishes.load(), 1);

    // Model stale callbacks at each handoff, including an already-claimed
    // completion which passed its first identity check before TPS cancellation.
    EXPECT_FALSE(powerManagerImpl->powerModePreChangeCompletionHandler(0,
        PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, expectedTimerWakeupState(), "old-sync", old, {}));
    powerManagerImpl->startPowerModeChangeAcknowledgement(0,
        PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, expectedTimerWakeupState(), "old-sync", old);
    EXPECT_FALSE(powerManagerImpl->_modeChangeAckController);
    EXPECT_EQ(powerManagerImpl->setDevicePowerState(0, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP,
        expectedTimerWakeupState(), "old-sync", old), Core::ERROR_NONE);
    powerManagerImpl->powerModeChangeAcknowledgementCompletionHandler(0,
        PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, expectedTimerWakeupState(), "old-ack", old);
    EXPECT_EQ(finishes.load(), 1);
    EXPECT_EQ(powerManagerImpl->RemovePowerModePreChangeClient(clientId), Core::ERROR_NONE);
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(PWRMGR_POWERSTATE_ON))
        .WillOnce(::testing::Return(PWRMGR_SUCCESS));
    EXPECT_EQ(powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_ON, "after-tps"), Core::ERROR_NONE);
#endif
}

TEST_F(TestPowerManager, TPSWaitsForCancelledSyncRoundToArmButNotRenegotiationDeadline)
{
    PreChangeSubmitGate pool;
    uint32_t clientId = 0;
    ASSERT_EQ(powerManagerImpl->AddPowerModePreChangeClient("tps-sync", clientId), Core::ERROR_NONE);
    auto event = Core::ProxyType<PowerModePreChangeEvent>::Create();
    ASSERT_EQ(powerManagerImpl->Register(&(*event)), Core::ERROR_NONE);
    std::promise<void> notified, tpsNotified;
    auto notification = notified.get_future();
    auto tpsNotification = tpsNotified.get_future();
    std::atomic<int> notifications(0);
    EXPECT_CALL(*event, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
#ifdef OVERRIDE_NEGOTIATION_ON_TPS
        .Times(1)
#else
        .Times(2)
#endif
        .WillRepeatedly(::testing::Invoke([&](PowerState, PowerState, int transaction, int) {
            if (++notifications == 1) {
                notified.set_value();
            } else {
                EXPECT_EQ(powerManagerImpl->PowerModePreChangeComplete(clientId, transaction), Core::ERROR_NONE);
                tpsNotified.set_value();
            }
        }));
    powerManagerImpl->_powerController._settings.SetPowerState(PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    std::promise<void> prearmed, allowArm;
    auto prepared = prearmed.get_future();
    auto proceed = allowArm.get_future();
    std::shared_ptr<Plugin::PowerManagerImplementation::PreModeChangeController> old;
    pool.beforeSubmit = [&]() {
        powerManagerImpl->_apiLock.Lock();
        old = powerManagerImpl->_modeChangeController;
        EXPECT_EQ(old->Reschedule(clientId, old->TransactionId(), 60000, true), Core::ERROR_NONE);
        EXPECT_FALSE(old->_scheduled);
        powerManagerImpl->_apiLock.Unlock();
        prearmed.set_value();
        proceed.wait();
    };
    std::atomic<int> halCalls(0);
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(PWRMGR_POWERSTATE_OFF))
        .WillOnce(::testing::Invoke([&](PWRMgr_PowerState_t) { ++halCalls; return PWRMGR_SUCCESS; }));
    auto sync = std::async(std::launch::async, [&]() {
        return powerManagerImpl->SetPowerState(0, expectedTimerWakeupState(), "sync-owner");
    });
    EXPECT_EQ(prepared.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    auto tps = std::async(std::launch::async, [&]() {
        return powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_OFF, "TPS");
    });

    bool cancelled = false;
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    do {
        powerManagerImpl->_apiLock.Lock();
        cancelled = old && old->_cancelled;
        powerManagerImpl->_apiLock.Unlock();
        if (cancelled) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < limit);
#ifdef OVERRIDE_NEGOTIATION_ON_TPS
    EXPECT_TRUE(cancelled);
#else
    EXPECT_FALSE(cancelled);
#endif
    EXPECT_EQ(halCalls.load(), 0);
    EXPECT_EQ(tps.wait_for(std::chrono::milliseconds(0)), std::future_status::timeout);
    allowArm.set_value();
    EXPECT_EQ(sync.get(), Core::ERROR_NONE);
    EXPECT_EQ(notification.wait_for(std::chrono::seconds(2)), std::future_status::ready);

    const auto tpsStatus = tps.wait_for(std::chrono::seconds(2));
#ifdef OVERRIDE_NEGOTIATION_ON_TPS
    EXPECT_EQ(tpsStatus, std::future_status::ready);
#else
    EXPECT_EQ(tpsStatus, std::future_status::timeout);
#endif
    // Also recover cleanly on the unfixed implementation, without waiting 60s.
    if (tpsStatus != std::future_status::ready) {
        powerManagerImpl->_apiLock.Lock();
        powerManagerImpl->_modeChangeController.reset();
        old->revoke(0);
        powerManagerImpl->_apiLock.Unlock();
    }
    EXPECT_EQ(tps.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(tps.get(), Core::ERROR_NONE);
#ifndef OVERRIDE_NEGOTIATION_ON_TPS
    // With the override disabled TPS is an ordinary asynchronous negotiation.
    EXPECT_EQ(tpsNotification.wait_for(std::chrono::seconds(2)), std::future_status::ready);
#endif
    EXPECT_EQ(halCalls.load(), 1);
    EXPECT_FALSE(old->IsRunning());
    EXPECT_EQ(powerManagerImpl->Unregister(&(*event)), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->RemovePowerModePreChangeClient(clientId), Core::ERROR_NONE);
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(PWRMGR_POWERSTATE_ON))
        .WillOnce(::testing::Return(PWRMGR_SUCCESS));
    EXPECT_EQ(powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_ON, "after-sync-tps"), Core::ERROR_NONE);
    powerManagerImpl->_modeChangeController.reset(); // Controllers retain their pool by reference.
}

TEST_F(TestPowerManager, TPSClaimedTimeoutCannotRestartSynchronousRenegotiation)
{
#ifndef OVERRIDE_NEGOTIATION_ON_TPS
    GTEST_SKIP() << "TPS override disabled";
#else
    uint32_t clientId = 0;
    ASSERT_EQ(powerManagerImpl->AddPowerModePreChangeClient("tps-claimed-timeout", clientId), Core::ERROR_NONE);
    int finishes = 0;
    powerManagerImpl->_apiLock.Lock();
    auto start = powerManagerImpl->preparePowerModePreChange(0,
        PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, expectedTimerWakeupState(), "claimed-timeout",
        [&]() { ++finishes; });
    const auto old = powerManagerImpl->_modeChangeController;
    EXPECT_EQ(old->Reschedule(clientId, old->TransactionId(), 60000, true), Core::ERROR_NONE);
    powerManagerImpl->_apiLock.Unlock();
    start();

    // Match the timer's handler-claim step exactly, then let TPS win _apiLock
    // before the claimed callback checks the active round's identity.
    std::function<void(bool, bool)> claimed;
    auto job = old->_timerJob;
    {
        std::lock_guard<std::mutex> lock(old->_timerLock);
        old->_running = false;
        claimed = std::move(old->_handler);
    }
    Core::IWorkerPool::Instance().Revoke(job, 0);
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(PWRMGR_POWERSTATE_OFF))
        .WillOnce(::testing::Return(PWRMGR_SUCCESS));
    EXPECT_EQ(powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_OFF, "TPS"), Core::ERROR_NONE);
    EXPECT_EQ(finishes, 0);
    ASSERT_TRUE(claimed);
    claimed(true, false);
    EXPECT_EQ(finishes, 1);
    job->Dispatch();
    old->revoke(0);
    EXPECT_EQ(finishes, 1);
    EXPECT_FALSE(powerManagerImpl->_modeChangeController);
    EXPECT_FALSE(powerManagerImpl->_modeChangeAckController);
    EXPECT_EQ(powerManagerImpl->RemovePowerModePreChangeClient(clientId), Core::ERROR_NONE);
#endif
}

TEST_F(TestPowerManager, TPSCancelsArmedSyncRenegotiationAndPreservesSubsequentSerialization)
{
#ifndef OVERRIDE_NEGOTIATION_ON_TPS
    GTEST_SKIP() << "TPS override disabled";
#else
    PreChangeSubmitGate pool;
    uint32_t clientId = 0;
    ASSERT_EQ(powerManagerImpl->AddPowerModePreChangeClient("tps-armed-sync", clientId), Core::ERROR_NONE);
    auto event = Core::ProxyType<PowerModePreChangeEvent>::Create();
    ASSERT_EQ(powerManagerImpl->Register(&(*event)), Core::ERROR_NONE);
    std::promise<void> firstNotified, secondNotified, normalNotified;
    auto firstNotification = firstNotified.get_future();
    auto secondNotification = secondNotified.get_future();
    auto normalNotification = normalNotified.get_future();
    int syncNotifications = 0;
    EXPECT_CALL(*event, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .Times(3).WillRepeatedly(::testing::Invoke([&](PowerState, PowerState target, int transaction, int) {
            EXPECT_EQ(powerManagerImpl->PowerModePreChangeComplete(clientId, transaction), Core::ERROR_NONE);
            if (target == PowerState::POWER_STATE_ON) {
                normalNotified.set_value();
            } else if (++syncNotifications == 1) {
                firstNotified.set_value();
            } else {
                secondNotified.set_value();
            }
        }));
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(PWRMGR_POWERSTATE_OFF))
        .WillOnce(::testing::Return(PWRMGR_SUCCESS));
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(PWRMGR_POWERSTATE_ON))
        .WillOnce(::testing::Return(PWRMGR_SUCCESS));

    const auto deferSync = [&]() {
        powerManagerImpl->_powerController._settings.SetPowerState(PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
        pool.beforeSubmit = [&]() {
            const auto controller = powerManagerImpl->_modeChangeController;
            EXPECT_EQ(powerManagerImpl->DelayPowerModeChangeAndRenegotiate(
                clientId, controller->TransactionId(), 60), Core::ERROR_NONE);
        };
        EXPECT_EQ(powerManagerImpl->SetPowerState(0, expectedTimerWakeupState(), "sync-delay"), Core::ERROR_NONE);
    };
    deferSync();
    EXPECT_EQ(firstNotification.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    const auto first = powerManagerImpl->_modeChangeController;
    EXPECT_TRUE(first->IsRunning());
    auto tps = std::async(std::launch::async, [&]() {
        return powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_OFF, "TPS");
    });
    const auto status = tps.wait_for(std::chrono::seconds(2));
    EXPECT_EQ(status, std::future_status::ready);
    if (status != std::future_status::ready) {
        powerManagerImpl->_apiLock.Lock();
        powerManagerImpl->_modeChangeController.reset();
        first->revoke(0);
        powerManagerImpl->_apiLock.Unlock();
    }
    EXPECT_EQ(tps.get(), Core::ERROR_NONE);
    EXPECT_FALSE(first->IsRunning());
    EXPECT_FALSE(first->_timerJob.IsValid());

    deferSync();
    EXPECT_EQ(secondNotification.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    const auto second = powerManagerImpl->_modeChangeController;
    EXPECT_TRUE(second->IsRunning());
    auto normal = std::async(std::launch::async, [&]() {
        return powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_ON, "normal-after-tps");
    });
    // A duplicate semaphore release by TPS would allow this request through.
    EXPECT_EQ(normal.wait_for(std::chrono::milliseconds(100)), std::future_status::timeout);
    powerManagerImpl->_apiLock.Lock();
    if (powerManagerImpl->_modeChangeController == second) {
        powerManagerImpl->_modeChangeController.reset();
    }
    second->revoke(0);
    powerManagerImpl->_apiLock.Unlock();
    EXPECT_EQ(normal.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(normal.get(), Core::ERROR_NONE);
    EXPECT_EQ(normalNotification.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(powerManagerImpl->Unregister(&(*event)), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->RemovePowerModePreChangeClient(clientId), Core::ERROR_NONE);
    powerManagerImpl->_modeChangeController.reset();
#endif
}

TEST_F(TestPowerManager, TPSKeepsSerializationThroughWriteButNotNotification)
{
#ifndef OVERRIDE_NEGOTIATION_ON_TPS
    GTEST_SKIP() << "TPS override disabled";
#else
    auto event = Core::ProxyType<PowerModeChangedEvent>::Create();
    ASSERT_EQ(powerManagerImpl->Register(&(*event)), Core::ERROR_NONE);
    std::promise<void> writing, allowWrite, changed, allowReturn, setterStarted;
    auto writeStarted = writing.get_future();
    auto writeAllowed = allowWrite.get_future();
    auto changing = changed.get_future();
    auto proceed = allowReturn.get_future();
    auto started = setterStarted.get_future();
    EXPECT_CALL(*event, OnPowerModeChanged(
        ::testing::_, PowerState::POWER_STATE_OFF, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke([&](PowerState, PowerState, const string&, const string&) {
            changed.set_value();
            proceed.wait();
        }));
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(PWRMGR_POWERSTATE_OFF))
        .WillOnce(::testing::Invoke([&](PWRMgr_PowerState_t) {
            writing.set_value();
            writeAllowed.wait();
            return PWRMGR_SUCCESS;
        }));
    auto tps = std::async(std::launch::async, [&]() {
        return powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_OFF, "TPS");
    });
    EXPECT_EQ(writeStarted.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    auto normal = std::async(std::launch::async, [&]() {
        setterStarted.set_value();
        return powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_OFF, "during-tps");
    });
    EXPECT_EQ(started.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(normal.wait_for(std::chrono::milliseconds(100)), std::future_status::timeout);
    allowWrite.set_value();
    EXPECT_EQ(changing.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(normal.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_EQ(tps.wait_for(std::chrono::milliseconds(0)), std::future_status::timeout);
    // Queries must remain available while an observer is still handling TPS.
    auto query = std::async(std::launch::async, [&]() {
        PowerState current, previous;
        return powerManagerImpl->GetPowerState(current, previous);
    });
    EXPECT_EQ(query.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    allowReturn.set_value();
    EXPECT_EQ(query.get(), Core::ERROR_NONE);
    EXPECT_EQ(tps.get(), Core::ERROR_NONE);
    EXPECT_EQ(normal.get(), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->Unregister(&(*event)), Core::ERROR_NONE);
#endif
}

TEST_F(TestPowerManager, TPSInlinePowerModeChangedAllowsReentrantSetters)
{
#ifndef OVERRIDE_NEGOTIATION_ON_TPS
    GTEST_SKIP() << "TPS override disabled";
#else
    struct DeathTestStyleGuard {
        std::string original = GTEST_FLAG_GET(death_test_style);
        ~DeathTestStyleGuard() { GTEST_FLAG_SET(death_test_style, original); }
    } deathTestStyleGuard;
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    ASSERT_EXIT(
        {
            // Bound a same-thread semaphore deadlock without forking the live fixture's worker threads.
            alarm(5);
            auto event = Core::ProxyType<PowerModeChangedEvent>::Create();
            EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(PWRMGR_POWERSTATE_OFF))
                .WillOnce(::testing::Return(PWRMGR_SUCCESS));
            EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(PWRMGR_POWERSTATE_ON))
                .WillOnce(::testing::Return(PWRMGR_SUCCESS));
            EXPECT_CALL(*event, OnPowerModeChanged(
                ::testing::_, PowerState::POWER_STATE_OFF, ::testing::_, ::testing::_))
                .WillOnce(::testing::Invoke([&](PowerState, PowerState, const string&, const string&) {
                    EXPECT_EQ(powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_OFF, "inline-same-state"),
                        Core::ERROR_NONE);
                    EXPECT_EQ(powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_ON, "inline-other-state"),
                        Core::ERROR_NONE);
                }));
            EXPECT_CALL(*event, OnPowerModeChanged(
                PowerState::POWER_STATE_OFF, PowerState::POWER_STATE_ON, ::testing::_, ::testing::_)).Times(1);
            EXPECT_EQ(powerManagerImpl->Register(&(*event)), Core::ERROR_NONE);
            EXPECT_EQ(powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_OFF, "TPS"), Core::ERROR_NONE);
            PowerState current;
            PowerState previous;
            EXPECT_EQ(powerManagerImpl->GetPowerState(current, previous), Core::ERROR_NONE);
            EXPECT_EQ(current, PowerState::POWER_STATE_ON);
            EXPECT_EQ(powerManagerImpl->Unregister(&(*event)), Core::ERROR_NONE);
            ::testing::Mock::VerifyAndClearExpectations(&(*event));
            ::testing::Mock::VerifyAndClearExpectations(p_powerManagerHalMock);
            _exit(::testing::Test::HasFailure() ? 1 : 0);
        },
        ::testing::ExitedWithCode(0), "");
#endif
}

TEST_F(TestPowerManager, TPSPowerModeChangedAllowsCrossThreadSetter)
{
#ifndef OVERRIDE_NEGOTIATION_ON_TPS
    GTEST_SKIP() << "TPS override disabled";
#else
    auto event = Core::ProxyType<PowerModeChangedEvent>::Create();
    std::future<uint32_t> setter;
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(PWRMGR_POWERSTATE_OFF))
        .WillOnce(::testing::Return(PWRMGR_SUCCESS));
    EXPECT_CALL(*event, OnPowerModeChanged(
        ::testing::_, PowerState::POWER_STATE_OFF, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke([&](PowerState, PowerState, const string&, const string&) {
            setter = std::async(std::launch::async, [&]() {
                return powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_OFF, "observer-same-state");
            });
            // Return on timeout so an unfixed TPS caller can release its lock.
            EXPECT_EQ(setter.wait_for(std::chrono::seconds(1)), std::future_status::ready);
        }));
    ASSERT_EQ(powerManagerImpl->Register(&(*event)), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_OFF, "TPS"), Core::ERROR_NONE);
    ASSERT_TRUE(setter.valid());
    EXPECT_EQ(setter.get(), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->Unregister(&(*event)), Core::ERROR_NONE);
#endif
}

TEST_F(TestPowerManager, TPSFailedWriteReleasesSerializationWithoutNotification)
{
#ifndef OVERRIDE_NEGOTIATION_ON_TPS
    GTEST_SKIP() << "TPS override disabled";
#else
    auto event = Core::ProxyType<PowerModeChangedEvent>::Create();
    EXPECT_CALL(*event, OnPowerModeChanged(::testing::_, ::testing::_, ::testing::_, ::testing::_)).Times(0);
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(PWRMGR_POWERSTATE_OFF))
        .WillOnce(::testing::Return(PWRMGR_SET_FAILURE));
    ASSERT_EQ(powerManagerImpl->Register(&(*event)), Core::ERROR_NONE);
    EXPECT_NE(powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_OFF, "TPS"), Core::ERROR_NONE);
    auto setter = std::async(std::launch::async, [&]() {
        return powerManagerImpl->SetPowerState(0, initialPowerState(), "after-failed-tps");
    });
    EXPECT_EQ(setter.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_EQ(setter.get(), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->Unregister(&(*event)), Core::ERROR_NONE);
#endif
}

TEST_F(TestPowerManager, InlinePowerModeChangedAllowsCrossThreadApiCall)
{
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(2).WillRepeatedly(::testing::Return(PWRMGR_SUCCESS));
    auto event = Core::ProxyType<PowerModeChangedEvent>::Create();
    std::future<uint32_t> query;
    EXPECT_CALL(*event, OnPowerModeChanged(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .Times(2).WillRepeatedly(::testing::Invoke([&](PowerState, PowerState, const string&, const string&) {
            query = std::async(std::launch::async, [&]() {
                PowerState current, previous;
                return powerManagerImpl->GetPowerState(current, previous);
            });
            // Model a remote observer awaiting a reentrant API call. A timeout
            // returns from the observer so the regression fails without hanging.
            EXPECT_EQ(query.wait_for(std::chrono::seconds(1)), std::future_status::ready);
        }));
    ASSERT_EQ(powerManagerImpl->Register(&(*event)), Core::ERROR_NONE);
    ASSERT_EQ(powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, "inline-reentry"),
        Core::ERROR_NONE);
    ASSERT_TRUE(query.valid());
    EXPECT_EQ(query.get(), Core::ERROR_NONE);

    // Exercise the shared round-start path with no clients after a retry.
    powerManagerImpl->_apiLock.Lock();
    auto start = powerManagerImpl->preparePowerModePreChange(0,
        PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, initialPowerState(), "inline-retry-reentry", {});
    powerManagerImpl->_apiLock.Unlock();
    start();
    ASSERT_TRUE(query.valid());
    EXPECT_EQ(query.get(), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->Unregister(&(*event)), Core::ERROR_NONE);
}

TEST_F(TestPowerManager, RenegotiationReplacementCancelsPendingRetry)
{
    uint32_t clientId = 0;
    ASSERT_EQ(powerManagerImpl->AddPowerModePreChangeClient("replacement-client", clientId), Core::ERROR_NONE);
    auto preChangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    auto changedEvent = Core::ProxyType<PowerModeChangedEvent>::Create();
    ASSERT_EQ(powerManagerImpl->Register(&(*preChangeEvent)), Core::ERROR_NONE);
    ASSERT_EQ(powerManagerImpl->Register(&(*changedEvent)), Core::ERROR_NONE);

    WaitGroup deferred;
    deferred.Add();
    WaitGroup changed;
    changed.Add();
    int originalTransactionId = -1;
    std::shared_ptr<Plugin::PowerManagerImplementation::PreModeChangeController> originalController;
    EXPECT_CALL(*preChangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke([&](const PowerState, const PowerState target, const int transactionId, const int) {
            EXPECT_EQ(target, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
            originalTransactionId = transactionId;
            EXPECT_EQ(powerManagerImpl->DelayPowerModeChangeAndRenegotiate(clientId, transactionId, 30), Core::ERROR_NONE);
            originalController = powerManagerImpl->_modeChangeController;
            deferred.Done();
        }))
        .WillOnce(::testing::Invoke([&](const PowerState, const PowerState target, const int transactionId, const int) {
            EXPECT_EQ(target, PowerState::POWER_STATE_OFF);
            EXPECT_NE(transactionId, originalTransactionId);
            EXPECT_EQ(powerManagerImpl->PowerModePreChangeComplete(clientId, transactionId), Core::ERROR_NONE);
        }));
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(PWRMGR_POWERSTATE_OFF))
        .WillOnce(::testing::Return(PWRMGR_SUCCESS));
    EXPECT_CALL(*changedEvent, OnPowerModeChanged(
        ::testing::_, PowerState::POWER_STATE_OFF, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke([&](const PowerState, const PowerState, const string&, const string&) { changed.Done(); }));

    ASSERT_EQ(powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, "original"), Core::ERROR_NONE);
    deferred.Wait();
    ASSERT_EQ(powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_OFF, "replacement"), Core::ERROR_NONE);
    changed.Wait();
    EXPECT_FALSE(powerManagerImpl->_modeChangeController->RenegotiationRequested());

    // Even an already-dispatched old job cannot restart the replaced transaction.
    EXPECT_FALSE(powerManagerImpl->powerModePreChangeCompletionHandler(0, initialPowerState(),
        PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, "original", originalController, {}));
    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState previousState = PowerState::POWER_STATE_UNKNOWN;
    EXPECT_EQ(powerManagerImpl->GetPowerState(currentState, previousState), Core::ERROR_NONE);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_OFF);

    EXPECT_EQ(powerManagerImpl->RemovePowerModePreChangeClient(clientId), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->Unregister(&(*preChangeEvent)), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->Unregister(&(*changedEvent)), Core::ERROR_NONE);
}

TEST_F(TestPowerManager, RenegotiationRejectsInvalidRequestsAndSupportsZeroDelay)
{
    uint32_t clientId = 0;
    ASSERT_EQ(powerManagerImpl->AddPowerModePreChangeClient("zero-delay-client", clientId), Core::ERROR_NONE);
    auto preChangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    auto changedEvent = Core::ProxyType<PowerModeChangedEvent>::Create();
    ASSERT_EQ(powerManagerImpl->Register(&(*preChangeEvent)), Core::ERROR_NONE);
    ASSERT_EQ(powerManagerImpl->Register(&(*changedEvent)), Core::ERROR_NONE);
    WaitGroup changed;
    changed.Add();
    int originalTransactionId = -1;
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP))
        .WillOnce(::testing::Return(PWRMGR_SUCCESS));
    EXPECT_CALL(*preChangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke([&](const PowerState, const PowerState, const int transactionId, const int) {
            originalTransactionId = transactionId;
            EXPECT_EQ(powerManagerImpl->DelayPowerModeChangeAndRenegotiate(clientId + 1, transactionId, 0), Core::ERROR_INVALID_PARAMETER);
            EXPECT_EQ(powerManagerImpl->DelayPowerModeChangeAndRenegotiate(clientId, transactionId + 1, 0), Core::ERROR_INVALID_PARAMETER);
            EXPECT_EQ(powerManagerImpl->DelayPowerModeChangeAndRenegotiate(clientId, transactionId, -1), Core::ERROR_INVALID_PARAMETER);
            EXPECT_EQ(powerManagerImpl->DelayPowerModeChangeAndRenegotiate(clientId, transactionId, 0), Core::ERROR_NONE);
        }))
        .WillOnce(::testing::Invoke([&](const PowerState, const PowerState, const int transactionId, const int) {
            EXPECT_NE(transactionId, originalTransactionId);
            EXPECT_EQ(powerManagerImpl->PowerModePreChangeComplete(clientId, transactionId), Core::ERROR_NONE);
        }));
    EXPECT_CALL(*changedEvent, OnPowerModeChanged(
        ::testing::_, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState, const PowerState, const string&, const string&) { changed.Done(); }));
    ASSERT_EQ(powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, "zero-delay"), Core::ERROR_NONE);
    changed.Wait();
    EXPECT_EQ(powerManagerImpl->DelayPowerModeChangeAndRenegotiate(clientId, originalTransactionId, 0), Core::ERROR_INVALID_PARAMETER);
    EXPECT_EQ(powerManagerImpl->RemovePowerModePreChangeClient(clientId), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->Unregister(&(*preChangeEvent)), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->Unregister(&(*changedEvent)), Core::ERROR_NONE);
}

TEST_F(TestPowerManager, RenegotiationUsesCurrentClientsAfterRemoval)
{
    uint32_t clientId = 0;
    ASSERT_EQ(powerManagerImpl->AddPowerModePreChangeClient("removed-client", clientId), Core::ERROR_NONE);
    auto preChangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    auto changedEvent = Core::ProxyType<PowerModeChangedEvent>::Create();
    ASSERT_EQ(powerManagerImpl->Register(&(*preChangeEvent)), Core::ERROR_NONE);
    ASSERT_EQ(powerManagerImpl->Register(&(*changedEvent)), Core::ERROR_NONE);
    WaitGroup deferred;
    deferred.Add();
    WaitGroup changed;
    changed.Add();
    int originalTransactionId = -1;
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP))
        .WillOnce(::testing::Return(PWRMGR_SUCCESS));
    EXPECT_CALL(*preChangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke([&](const PowerState, const PowerState, const int transactionId, const int) {
            originalTransactionId = transactionId;
            EXPECT_EQ(powerManagerImpl->DelayPowerModeChangeAndRenegotiate(clientId, transactionId, 1), Core::ERROR_NONE);
            EXPECT_EQ(powerManagerImpl->RemovePowerModePreChangeClient(clientId), Core::ERROR_NONE);
            EXPECT_EQ(powerManagerImpl->DelayPowerModeChangeAndRenegotiate(clientId, transactionId, 1), Core::ERROR_INVALID_PARAMETER);
        }))
        .WillOnce(::testing::Invoke([&](const PowerState, const PowerState, const int transactionId, const int) {
            EXPECT_NE(transactionId, originalTransactionId);
            deferred.Done();
        }));
    EXPECT_CALL(*changedEvent, OnPowerModeChanged(
        ::testing::_, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState, const PowerState, const string&, const string&) { changed.Done(); }));
    ASSERT_EQ(powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, "removed-client"), Core::ERROR_NONE);
    deferred.Wait();
    changed.Wait();
    EXPECT_EQ(powerManagerImpl->Unregister(&(*preChangeEvent)), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->Unregister(&(*changedEvent)), Core::ERROR_NONE);
}

TEST_F(TestPowerManager, PowerModePreChangeAckTimeout)
{
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    int keyCode = 0;

    uint32_t clientId = 0;
    uint32_t status   = powerManagerImpl->AddPowerModePreChangeClient("l1-test-client", clientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    Core::ProxyType<PowerModeChangedEvent> modeChangedEvent = Core::ProxyType<PowerModeChangedEvent>::Create();

    EXPECT_EQ(status, powerManagerImpl->Register(&(*prechangeEvent)));
    EXPECT_EQ(status, powerManagerImpl->Register(&(*modeChangedEvent)));

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int transactionId, const int stateChangeAfter) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                EXPECT_EQ(stateChangeAfter, 1);
            }));

    WaitGroup wg;
    wg.Add(1);
    EXPECT_CALL(*modeChangedEvent, OnPowerModeChanged(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(reason, "l1-test");
                EXPECT_TRUE(requestors.empty());
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                wg.Done();
            }));


    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    wg.Wait();
    // some delay to destroy AckController after IModeChanged notification
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState    = PowerState::POWER_STATE_UNKNOWN;

    status = powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
    EXPECT_EQ(prevState, initialPowerState());

    status = powerManagerImpl->Unregister(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Unregister(&(*modeChangedEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

TEST_F(TestPowerManager, PowerModePreChangeUnregisterBeforeAck)
{
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    int keyCode = 0;

    uint32_t clientId = 0;
    uint32_t status   = powerManagerImpl->AddPowerModePreChangeClient("l1-test-client", clientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    Core::ProxyType<PowerModeChangedEvent> modeChangedEvent = Core::ProxyType<PowerModeChangedEvent>::Create();

    EXPECT_EQ(status, powerManagerImpl->Register(&(*prechangeEvent)));
    EXPECT_EQ(status, powerManagerImpl->Register(&(*modeChangedEvent)));

    WaitGroup wg;
    wg.Add();
    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int transactionId, const int stateChangeAfter) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                EXPECT_EQ(stateChangeAfter, 1);

                // Delay power mode change by 1 seconds
                auto status = powerManagerImpl->DelayPowerModeChangeBy(clientId, transactionId, 1);
                EXPECT_EQ(status, Core::ERROR_NONE);

                // Extend delay power mode change by 10 seconds
                status = powerManagerImpl->DelayPowerModeChangeBy(clientId, transactionId, 10);
                EXPECT_EQ(status, Core::ERROR_NONE);

                // acknowledge after a short delay
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
                wg.Done();
            }));

    // Even though same state is set multiple times only one pre change notification is invoked
    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    wg.Wait();

    wg.Add();
    EXPECT_CALL(*modeChangedEvent, OnPowerModeChanged(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                wg.Done();
            }));


    status = powerManagerImpl->RemovePowerModePreChangeClient(clientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    wg.Wait();

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState    = PowerState::POWER_STATE_UNKNOWN;

    status = powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
    EXPECT_EQ(prevState, initialPowerState());

    status = powerManagerImpl->Unregister(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Unregister(&(*modeChangedEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

TEST_F(TestPowerManager, PowerModeChangeAcknowledgement)
{
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    int keyCode = 0;

    // engage in phase 1 (pre-change) so we can complete it immediately and reach phase 2 (ack)
    uint32_t preChangeClientId = 0;
    uint32_t status = powerManagerImpl->AddPowerModePreChangeClient("l1-test-prechange-client", preChangeClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    uint32_t ackClientId = 0;
    status = powerManagerImpl->AddPowerModeChangeAcknowledgementClient("l1-test-ack-client", ackClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent               = Core::ProxyType<PowerModePreChangeEvent>::Create();
    Core::ProxyType<PowerModeChangeAcknowledgementEvent> ackEvent         = Core::ProxyType<PowerModeChangeAcknowledgementEvent>::Create();
    Core::ProxyType<PowerModeChangedEvent> modeChangedEvent               = Core::ProxyType<PowerModeChangedEvent>::Create();

    status = powerManagerImpl->Register(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Register(&(*ackEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Register(&(*modeChangedEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int transactionId, const int stateChangeAfter) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                // complete phase 1 immediately so we move into phase 2 (acknowledgement)
                auto status = powerManagerImpl->PowerModePreChangeComplete(preChangeClientId, transactionId);
                EXPECT_EQ(status, Core::ERROR_NONE);
            }));

    WaitGroup wg;
    wg.Add(1);
    EXPECT_CALL(*ackEvent, OnPowerModeChangeAcknowledgementRequested(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int transactionId, const string& reason) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                // invalid transactionId - rejected, should not complete the round
                auto status = powerManagerImpl->PowerModeChangeAcknowledgement(ackClientId, transactionId + 10);
                EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

                // invalid acknowledgeClientId - rejected, should not complete the round
                status = powerManagerImpl->PowerModeChangeAcknowledgement(ackClientId + 10, transactionId);
                EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

                // valid acknowledgement - completes the round (only client registered)
                status = powerManagerImpl->PowerModeChangeAcknowledgement(ackClientId, transactionId);
                EXPECT_EQ(status, Core::ERROR_NONE);

                wg.Done();
            }));

    EXPECT_CALL(*modeChangedEvent, OnPowerModeChanged(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
            }));


    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    wg.Wait();

    // some delay to destroy AckController after IModeChanged notification
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState    = PowerState::POWER_STATE_UNKNOWN;

    status = powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
    EXPECT_EQ(prevState, initialPowerState());

    status = powerManagerImpl->RemovePowerModePreChangeClient(preChangeClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->RemovePowerModeChangeAcknowledgementClient(ackClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Unregister(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Unregister(&(*ackEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Unregister(&(*modeChangedEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

TEST_F(TestPowerManager, PowerModeChangeAcknowledgementTimeout)
{
    // Architect decision: on timeout, PowerManager logs the unresponsive clients and still
    // proceeds with the power state change (resilient-but-bounded behavior).
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    int keyCode = 0;

    uint32_t preChangeClientId = 0;
    uint32_t status = powerManagerImpl->AddPowerModePreChangeClient("l1-test-prechange-client", preChangeClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    uint32_t ackClientId = 0;
    status = powerManagerImpl->AddPowerModeChangeAcknowledgementClient("l1-test-ack-client", ackClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent       = Core::ProxyType<PowerModePreChangeEvent>::Create();
    Core::ProxyType<PowerModeChangeAcknowledgementEvent> ackEvent = Core::ProxyType<PowerModeChangeAcknowledgementEvent>::Create();
    Core::ProxyType<PowerModeChangedEvent> modeChangedEvent       = Core::ProxyType<PowerModeChangedEvent>::Create();

    status = powerManagerImpl->Register(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Register(&(*ackEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Register(&(*modeChangedEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int transactionId, const int stateChangeAfter) {
                auto status = powerManagerImpl->PowerModePreChangeComplete(preChangeClientId, transactionId);
                EXPECT_EQ(status, Core::ERROR_NONE);
            }));

    // registered ack client never acknowledges - expect the round to time out (hardcoded 10s)
    // and PowerManager to proceed with the power state change anyway.
    EXPECT_CALL(*ackEvent, OnPowerModeChangeAcknowledgementRequested(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int transactionId, const string& reason) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                // intentionally do not acknowledge
            }));

    WaitGroup wg;
    wg.Add(1);
    EXPECT_CALL(*modeChangedEvent, OnPowerModeChanged(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                wg.Done();
            }));


    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    wg.Wait();

    // some delay to destroy AckController after IModeChanged notification
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState    = PowerState::POWER_STATE_UNKNOWN;

    status = powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
    EXPECT_EQ(prevState, initialPowerState());

    status = powerManagerImpl->RemovePowerModePreChangeClient(preChangeClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->RemovePowerModeChangeAcknowledgementClient(ackClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Unregister(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Unregister(&(*ackEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Unregister(&(*modeChangedEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

TEST_F(TestPowerManager, PowerModeChangeAcknowledgementUnregisterBeforeAck)
{
    // Removing an ack client while its acknowledgement round is in progress should
    // self-ack on its behalf (mirrors RemovePowerModePreChangeClient behavior for phase 1).
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    int keyCode = 0;

    uint32_t preChangeClientId = 0;
    uint32_t status = powerManagerImpl->AddPowerModePreChangeClient("l1-test-prechange-client", preChangeClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    uint32_t ackClientId = 0;
    status = powerManagerImpl->AddPowerModeChangeAcknowledgementClient("l1-test-ack-client", ackClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent       = Core::ProxyType<PowerModePreChangeEvent>::Create();
    Core::ProxyType<PowerModeChangeAcknowledgementEvent> ackEvent = Core::ProxyType<PowerModeChangeAcknowledgementEvent>::Create();
    Core::ProxyType<PowerModeChangedEvent> modeChangedEvent       = Core::ProxyType<PowerModeChangedEvent>::Create();

    status = powerManagerImpl->Register(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Register(&(*ackEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Register(&(*modeChangedEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int transactionId, const int stateChangeAfter) {
                auto status = powerManagerImpl->PowerModePreChangeComplete(preChangeClientId, transactionId);
                EXPECT_EQ(status, Core::ERROR_NONE);
            }));

    WaitGroup wg;
    wg.Add(1);
    EXPECT_CALL(*ackEvent, OnPowerModeChangeAcknowledgementRequested(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int transactionId, const string& reason) {
                // do not call PowerModeChangeAcknowledgement, instead disengage the client;
                // this must self-ack and allow the state change to proceed without waiting for timeout.
                auto status = powerManagerImpl->RemovePowerModeChangeAcknowledgementClient(ackClientId);
                EXPECT_EQ(status, Core::ERROR_NONE);
                wg.Done();
            }));

    EXPECT_CALL(*modeChangedEvent, OnPowerModeChanged(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
            }));


    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    wg.Wait();

    // some delay for state change (self-ack) and AckController destruction to complete
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState    = PowerState::POWER_STATE_UNKNOWN;

    status = powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
    EXPECT_EQ(prevState, initialPowerState());

    status = powerManagerImpl->RemovePowerModePreChangeClient(preChangeClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Unregister(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Unregister(&(*ackEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Unregister(&(*modeChangedEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

TEST_F(TestPowerManager, PowerModeChangeAcknowledgementOutOfStage)
{
    // Calling PowerModeChangeAcknowledgement while NOT in the acknowledgement negotiation
    // stage at all must be rejected (ERROR_INVALID_PARAMETER) and logged as a warning - it should
    // never happen and signifies a client-side issue.
    uint32_t ackClientId = 0;
    uint32_t status = powerManagerImpl->AddPowerModeChangeAcknowledgementClient("l1-test-ack-client", ackClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    // no power state change in progress - PowerModeChangeAcknowledgement should be rejected
    status = powerManagerImpl->PowerModeChangeAcknowledgement(ackClientId, 0);
    EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

    status = powerManagerImpl->RemovePowerModeChangeAcknowledgementClient(ackClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);
}

TEST_F(TestPowerManager, SetPowerStateRejectedDuringAcknowledgementNegotiation)
{
    // While the acknowledgement negotiation is in progress, any new SetPowerState
    // request must be rejected outright (ERROR_ILLEGAL_STATE) and must NOT restart / cancel the
    // 1st stage (pre-change) negotiation.
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    int keyCode = 0;

    uint32_t preChangeClientId = 0;
    uint32_t status = powerManagerImpl->AddPowerModePreChangeClient("l1-test-prechange-client", preChangeClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    uint32_t ackClientId = 0;
    status = powerManagerImpl->AddPowerModeChangeAcknowledgementClient("l1-test-ack-client", ackClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent       = Core::ProxyType<PowerModePreChangeEvent>::Create();
    Core::ProxyType<PowerModeChangeAcknowledgementEvent> ackEvent = Core::ProxyType<PowerModeChangeAcknowledgementEvent>::Create();
    Core::ProxyType<PowerModeChangedEvent> modeChangedEvent       = Core::ProxyType<PowerModeChangedEvent>::Create();

    status = powerManagerImpl->Register(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Register(&(*ackEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Register(&(*modeChangedEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int transactionId, const int stateChangeAfter) {
                auto status = powerManagerImpl->PowerModePreChangeComplete(preChangeClientId, transactionId);
                EXPECT_EQ(status, Core::ERROR_NONE);
            }));

    WaitGroup wg;
    wg.Add(1);
    EXPECT_CALL(*ackEvent, OnPowerModeChangeAcknowledgementRequested(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int transactionId, const string& reason) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);

                // While the ack round is in progress (client has not acked yet), attempt a new
                // SetPowerState request - it must be rejected without disturbing this round.
                auto status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_ON, "l1-test-concurrent");
                EXPECT_EQ(status, Core::ERROR_ILLEGAL_STATE);

                // now acknowledge to let the original round complete normally
                status = powerManagerImpl->PowerModeChangeAcknowledgement(ackClientId, transactionId);
                EXPECT_EQ(status, Core::ERROR_NONE);

                wg.Done();
            }));

    EXPECT_CALL(*modeChangedEvent, OnPowerModeChanged(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
            }));


    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    wg.Wait();

    // some delay to destroy AckController after IModeChanged notification
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState    = PowerState::POWER_STATE_UNKNOWN;

    status = powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    // original request (STANDBY_LIGHT_SLEEP) completed; the rejected concurrent request (ON) never applied
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
    EXPECT_EQ(prevState, initialPowerState());

    status = powerManagerImpl->RemovePowerModePreChangeClient(preChangeClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->RemovePowerModeChangeAcknowledgementClient(ackClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Unregister(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Unregister(&(*ackEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Unregister(&(*modeChangedEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

TEST_F(TestPowerManager, SetPowerStateWithTPSReasonBypassesNegotiation)
{
    // When reason is "TPS" (Thermal Protection Shutdown), the negotiation phases
    // (pre-change and acknowledgement) must be skipped entirely and the power state
    // must switch immediately, even though clients are registered for both phases.
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    int keyCode = 0;

    uint32_t preChangeClientId = 0;
    uint32_t status = powerManagerImpl->AddPowerModePreChangeClient("l1-test-prechange-client", preChangeClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    uint32_t ackClientId = 0;
    status = powerManagerImpl->AddPowerModeChangeAcknowledgementClient("l1-test-ack-client", ackClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent       = Core::ProxyType<PowerModePreChangeEvent>::Create();
    Core::ProxyType<PowerModeChangeAcknowledgementEvent> ackEvent = Core::ProxyType<PowerModeChangeAcknowledgementEvent>::Create();
    Core::ProxyType<PowerModeChangedEvent> modeChangedEvent       = Core::ProxyType<PowerModeChangedEvent>::Create();

    status = powerManagerImpl->Register(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Register(&(*ackEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Register(&(*modeChangedEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);

    // Neither the pre-change nor the acknowledgement negotiation must be triggered.
    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_)).Times(0);
    EXPECT_CALL(*ackEvent, OnPowerModeChangeAcknowledgementRequested(::testing::_, ::testing::_, ::testing::_, ::testing::_)).Times(0);

    WaitGroup wg;
    wg.Add(1);
    EXPECT_CALL(*modeChangedEvent, OnPowerModeChanged(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                wg.Done();
            }));


    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, "TPS");
    EXPECT_EQ(status, Core::ERROR_NONE);

    wg.Wait();
    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState    = PowerState::POWER_STATE_UNKNOWN;

    status = powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
    EXPECT_EQ(prevState, initialPowerState());

    status = powerManagerImpl->RemovePowerModePreChangeClient(preChangeClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->RemovePowerModeChangeAcknowledgementClient(ackClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Unregister(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Unregister(&(*ackEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Unregister(&(*modeChangedEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

TEST_F(TestPowerManager, SetPowerStateWithTPSReasonCancelsSecondStageNegotiationOfOtherClient)
{
    // Scenario (architect-provided):
    // - 2 clients register for stage-1 (pre-change) acknowledgements, but only client_1 registers
    //   for stage-2 (acknowledgement) as well.
    // - client_1 calls SetPowerState(STANDBY_DEEP_SLEEP) with a non-TPS reason (device boots in
    //   STANDBY, see `initialPowerState()`, so we must target a *different* state for the
    //   negotiation to actually kick off).
    // - Stage-1 is confirmed for client_1 (client_2 also acks stage-1 so we can reach stage-2).
    // - Once client_1 receives the stage-2 ack request, client_2 calls SetPowerState with a "TPS"
    //   reason and a different target power state (LIGHT_SLEEP).
    // - Expected: the device unconditionally enters LIGHT_SLEEP (TPS wins), the original
    //   negotiation (targeting DEEP_SLEEP) is cancelled, and after waiting twice the stage-2
    //   negotiation timeout there is no (delayed) switch to DEEP_SLEEP and no crash.
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    int keyCode = 0;

    // Both clients engage in stage-1 (pre-change).
    uint32_t preChangeClientId1 = 0;
    uint32_t status = powerManagerImpl->AddPowerModePreChangeClient("l1-test-prechange-client-1", preChangeClientId1);
    EXPECT_EQ(status, Core::ERROR_NONE);

    uint32_t preChangeClientId2 = 0;
    status = powerManagerImpl->AddPowerModePreChangeClient("l1-test-prechange-client-2", preChangeClientId2);
    EXPECT_EQ(status, Core::ERROR_NONE);

    // Only client_1 engages in stage-2 (acknowledgement).
    uint32_t ackClientId = 0;
    status = powerManagerImpl->AddPowerModeChangeAcknowledgementClient("l1-test-ack-client-1", ackClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent       = Core::ProxyType<PowerModePreChangeEvent>::Create();
    Core::ProxyType<PowerModeChangeAcknowledgementEvent> ackEvent = Core::ProxyType<PowerModeChangeAcknowledgementEvent>::Create();
    Core::ProxyType<PowerModeChangedEvent> modeChangedEvent       = Core::ProxyType<PowerModeChangedEvent>::Create();

    status = powerManagerImpl->Register(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Register(&(*ackEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Register(&(*modeChangedEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);

    // Both clients acknowledge stage-1 immediately (broadcast notification), so the
    // negotiation proceeds into stage-2 (acknowledgement), where only client_1 is registered.
    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int transactionId, const int stateChangeAfter) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                auto s1 = powerManagerImpl->PowerModePreChangeComplete(preChangeClientId1, transactionId);
                EXPECT_EQ(s1, Core::ERROR_NONE);
                auto s2 = powerManagerImpl->PowerModePreChangeComplete(preChangeClientId2, transactionId);
                EXPECT_EQ(s2, Core::ERROR_NONE);
            }));

    WaitGroup wg;
    wg.Add(1);
    EXPECT_CALL(*ackEvent, OnPowerModeChangeAcknowledgementRequested(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int transactionId, const string& reason) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

                // client_1 has now received the stage-2 ack request but deliberately does not
                // acknowledge it yet. client_2 steps in with a TPS request for a different state -
                // this must bypass/cancel the in-progress negotiation (both pre-change and
                // acknowledgement controllers) and switch state immediately.
                //
                // NOTE: `OnPowerModeChangeAcknowledgementRequested` is dispatched via the WorkerPool, and `SetPowerState`
                // releases its internal `selfLock` for async transitions, so calling `SetPowerState` directly here
                // should not deadlock and keeps the test deterministic.
                auto tpsStatus = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, "TPS");
                EXPECT_EQ(tpsStatus, Core::ERROR_NONE);
            }));

    EXPECT_CALL(*modeChangedEvent, OnPowerModeChanged(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                wg.Done();
            }));


    // client_1 initiates the negotiation towards DEEP_SLEEP with a non-TPS reason.
    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test-client-1");
    EXPECT_EQ(status, Core::ERROR_NONE);

    wg.Wait();

    // Wait twice the stage-2 (acknowledgement) negotiation timeout (hardcoded 10s in
    // PowerManagerImplementation.cpp, not exposed to this translation unit) to confirm the
    // cancelled round never resurfaces (i.e. no delayed/late switch to DEEP_SLEEP), and there is no crash.
    const uint32_t ackTimeoutSec = 10;
    std::this_thread::sleep_for(std::chrono::seconds(ackTimeoutSec + 2));

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState    = PowerState::POWER_STATE_UNKNOWN;

    status = powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    // The TPS request wins: final state is LIGHT_SLEEP, never the originally-requested DEEP_SLEEP.
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
    EXPECT_EQ(prevState, initialPowerState());

    status = powerManagerImpl->RemovePowerModePreChangeClient(preChangeClientId1);
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->RemovePowerModePreChangeClient(preChangeClientId2);
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->RemovePowerModeChangeAcknowledgementClient(ackClientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Unregister(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Unregister(&(*ackEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->Unregister(&(*modeChangedEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

TEST_F(TestPowerManager, DeepSleepIgnore)
{
    if (0 != system("touch /tmp/ignoredeepsleep")) {
        TEST_LOG("system() failed");
    }

    uint32_t clientId = 0;
    uint32_t status   = powerManagerImpl->AddPowerModePreChangeClient("l1-test-client", clientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();

    status = powerManagerImpl->Register(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);

    WaitGroup wg;
    wg.Add();
    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int transactionId, const int stateChangeAfter) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(stateChangeAfter, 1);

                auto status = powerManagerImpl->PowerModePreChangeComplete(clientId, transactionId);
                EXPECT_EQ(status, Core::ERROR_NONE);

                wg.Done();
            }));

    status = powerManagerImpl->SetDeepSleepTimer(10);
    EXPECT_EQ(status, Core::ERROR_NONE);

    int keyCode = 0;
    status      = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    wg.Wait();

    PowerState newState  = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;

    status = powerManagerImpl->GetPowerState(newState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_NE(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    status = powerManagerImpl->Unregister(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

TEST_F(TestPowerManager, DeepSleepUserWakeup)
{
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
                return PWRMGR_SUCCESS;
            }))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    WaitGroup wg;
    wg.Add();
    Core::ProxyType<PowerModeChangedEvent> modeChanged = Core::ProxyType<PowerModeChangedEvent>::Create();
    EXPECT_CALL(*modeChanged, OnPowerModeChanged(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                wg.Done();
            }));


    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_SetDeepSleep(::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](uint32_t deep_sleep_timeout, bool* isGPIOWakeup, bool networkStandby) {
                EXPECT_EQ(deep_sleep_timeout, 10U);
                EXPECT_TRUE(nullptr != isGPIOWakeup);
                EXPECT_EQ(networkStandby, false);
                // Simulate user triggered wakeup
                *isGPIOWakeup = true;
                std::this_thread::sleep_for(std::chrono::seconds(deep_sleep_timeout / 2));
                return DEEPSLEEPMGR_SUCCESS;
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_GetLastWakeupReason(::testing::_))
        .WillOnce(::testing::Invoke(
            [](DeepSleep_WakeupReason_t* wakeupReason) {
                *wakeupReason = DEEPSLEEP_WAKEUPREASON_GPIO;
                return DEEPSLEEPMGR_SUCCESS;
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_DeepSleepWakeup())
        .WillOnce(testing::Return(DEEPSLEEPMGR_SUCCESS));

    uint32_t status = powerManagerImpl->Register(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->SetDeepSleepTimer(10);
    EXPECT_EQ(status, Core::ERROR_NONE);

    int keyCode = 0;
    status      = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    PowerState newState  = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;

    status = powerManagerImpl->GetPowerState(newState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    wg.Wait();

    WakeupReason wakeupReason = WakeupReason::WAKEUP_REASON_UNKNOWN;
    status                    = powerManagerImpl->GetLastWakeupReason(wakeupReason);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(wakeupReason, WakeupReason::WAKEUP_REASON_GPIO);

    status = powerManagerImpl->Unregister(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

// Only difference from above test-case is a user trigger for SetPowerState ON
TEST_F(TestPowerManager, DeepSleepUserWakeupRaceCondition)
{
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
                return PWRMGR_SUCCESS;
            }))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP);
                return PWRMGR_SUCCESS;
            }))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_ON);
                return PWRMGR_SUCCESS;
            }));

    WaitGroup wg;
    wg.Add();
    Core::ProxyType<PowerModeChangedEvent> modeChanged = Core::ProxyType<PowerModeChangedEvent>::Create();
    EXPECT_CALL(*modeChanged, OnPowerModeChanged(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                EXPECT_EQ(newState, PowerState::POWER_STATE_ON);
                wg.Done();
            }));


    uint32_t clientId = 0;
    uint32_t status   = powerManagerImpl->AddPowerModePreChangeClient("l1-test-client", clientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int transactionId, const int stateChangeAfter) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(stateChangeAfter, 1);

                // valid PowerModePreChangeComplete
                auto status = powerManagerImpl->PowerModePreChangeComplete(clientId, transactionId);
                EXPECT_EQ(status, Core::ERROR_NONE);
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int transactionId, const int stateChangeAfter) {
                EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
#ifdef CUSTOM_LGI
                // Under CUSTOM_LGI, isSyncStateChange() only recognizes DEEP_SLEEP->STANDBY
                // (the timer-driven maintenance path) as sync; this DEEP_SLEEP->LIGHT_SLEEP
                // transition (user/GPIO wakeup path, unaffected by CUSTOM_LGI) is therefore
                // async here, unlike the legacy build.
                EXPECT_EQ(stateChangeAfter, 1);

                // Acknowledge immediately so the completion handler (and the actual state
                // transition to LIGHT_SLEEP) runs synchronously on this thread before we
                // unblock the main test thread below -- avoiding a race where the upcoming
                // SetPowerState(ON) call could still observe currState == DEEP_SLEEP.
                auto status = powerManagerImpl->PowerModePreChangeComplete(clientId, transactionId);
                EXPECT_EQ(status, Core::ERROR_NONE);

                // trigger new state change now
                wg.Done();
#else
                EXPECT_EQ(stateChangeAfter, 0);

                // trigger new state change now
                wg.Done();

                // simulate a small delay (for new state change i,e ON)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));

                // valid PowerModePreChangeComplete
                auto status = powerManagerImpl->PowerModePreChangeComplete(clientId, transactionId);
                EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);
#endif
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int transactionId, const int stateChangeAfter) {
                EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                EXPECT_EQ(newState, PowerState::POWER_STATE_ON);
                EXPECT_EQ(stateChangeAfter, 1);

                // valid PowerModePreChangeComplete
                auto status = powerManagerImpl->PowerModePreChangeComplete(clientId, transactionId);
                EXPECT_EQ(status, Core::ERROR_NONE);
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_SetDeepSleep(::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](uint32_t deep_sleep_timeout, bool* isGPIOWakeup, bool networkStandby) {
                EXPECT_EQ(deep_sleep_timeout, 10U);
                EXPECT_TRUE(nullptr != isGPIOWakeup);
                EXPECT_EQ(networkStandby, false);
                // Simulate user triggered wakeup
                *isGPIOWakeup = true;
                std::this_thread::sleep_for(std::chrono::seconds(deep_sleep_timeout / 2));
                return DEEPSLEEPMGR_SUCCESS;
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_GetLastWakeupReason(::testing::_))
        .WillOnce(::testing::Invoke(
            [](DeepSleep_WakeupReason_t* wakeupReason) {
                *wakeupReason = DEEPSLEEP_WAKEUPREASON_GPIO;
                return DEEPSLEEPMGR_SUCCESS;
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_DeepSleepWakeup())
        .WillOnce(testing::Return(DEEPSLEEPMGR_SUCCESS));

    status = powerManagerImpl->Register(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Register(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->SetDeepSleepTimer(10);
    EXPECT_EQ(status, Core::ERROR_NONE);

    int keyCode = 0;
    status      = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    wg.Wait();

    WakeupReason wakeupReason = WakeupReason::WAKEUP_REASON_UNKNOWN;
    status                    = powerManagerImpl->GetLastWakeupReason(wakeupReason);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(wakeupReason, WakeupReason::WAKEUP_REASON_GPIO);

    // ON
    wg.Add(1);
    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_ON, "IR-KeyPress-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    wg.Wait();

    PowerState newState  = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;

    status = powerManagerImpl->GetPowerState(newState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
    EXPECT_EQ(newState, PowerState::POWER_STATE_ON);

    // TODO: identify whu delay is required
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    status = powerManagerImpl->Unregister(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Unregister(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

#ifdef CUSTOM_LGI
TEST_F(TestPowerManager, DeepSleepTimerWakeup_CustomLgi_StaysInStandby)
{
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
                return PWRMGR_SUCCESS;
            }))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY);
                return PWRMGR_SUCCESS;
            }));

    WaitGroup wakeupComplete;
    wakeupComplete.Add();
    Core::ProxyType<PowerModeChangedEvent> modeChanged = Core::ProxyType<PowerModeChangedEvent>::Create();
    EXPECT_CALL(*modeChanged, OnPowerModeChanged(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](const PowerState, const PowerState newState, const string &, const string &) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState previousState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(previousState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY);
                wakeupComplete.Done();
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_SetDeepSleep(::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](uint32_t deepSleepTimeout, bool* isGPIOWakeup, bool) {
                EXPECT_EQ(deepSleepTimeout, 1U);
                *isGPIOWakeup = false;
                return DEEPSLEEPMGR_SUCCESS;
            }));
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_GetLastWakeupReason(::testing::_))
        .Times(2)
        .WillRepeatedly(::testing::Invoke(
            [](DeepSleep_WakeupReason_t* wakeupReason) {
                *wakeupReason = DEEPSLEEP_WAKEUPREASON_TIMER;
                return DEEPSLEEPMGR_SUCCESS;
            }));
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_DeepSleepWakeup())
        .WillOnce(testing::Return(DEEPSLEEPMGR_SUCCESS));

    ASSERT_EQ(powerManagerImpl->Register(&(*modeChanged)), Core::ERROR_NONE);
    // The fixture does not provide maintenance RFC values, so timeout() uses
    // the upstream path. Use the supported override to keep this test short
    // and deterministic while still exercising the timer wakeup transition.
    ASSERT_EQ(0, system("echo 1 > /tmp/deepSleepWakeupTimer"));

    int keyCode = 0;
    ASSERT_EQ(powerManagerImpl->SetPowerState(
                  keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test"),
              Core::ERROR_NONE);

    wakeupComplete.Wait();

    WakeupReason wakeupReason = WakeupReason::WAKEUP_REASON_UNKNOWN;
    ASSERT_EQ(powerManagerImpl->GetLastWakeupReason(wakeupReason), Core::ERROR_NONE);
    EXPECT_EQ(wakeupReason, WakeupReason::WAKEUP_REASON_TIMER);

    wakeupComplete.Wait();

    PowerState newState = PowerState::POWER_STATE_UNKNOWN;
    PowerState previousState = PowerState::POWER_STATE_UNKNOWN;
    ASSERT_EQ(powerManagerImpl->GetPowerState(newState, previousState), Core::ERROR_NONE);
    EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY);
    ASSERT_EQ(0, system("rm -f /tmp/deepSleepWakeupTimer"));
    ASSERT_EQ(powerManagerImpl->Unregister(&(*modeChanged)), Core::ERROR_NONE);
}

TEST_F(TestPowerManager, GetLastWakeupReason_MaintenanceScheduledPreservesNetworkWakeSource)
{
    powerManagerImpl->_deepSleepController._lastWakeupWasMaintenance->store(true);

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_GetLastWakeupReason(::testing::_))
        .WillOnce(::testing::Invoke(
            [](DeepSleep_WakeupReason_t* wakeupReason) {
                *wakeupReason = DEEPSLEEP_WAKEUPREASON_LAN;
                return DEEPSLEEPMGR_SUCCESS;
            }));

    WakeupReason wakeupReason = WakeupReason::WAKEUP_REASON_UNKNOWN;
    ASSERT_EQ(powerManagerImpl->GetLastWakeupReason(wakeupReason), Core::ERROR_NONE);
    EXPECT_EQ(wakeupReason, WakeupReason::WAKEUP_REASON_LAN);
}

#else
TEST_F(TestPowerManager, DeepSleepTimerWakeup)
{
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
                return PWRMGR_SUCCESS;
            }))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    WaitGroup wg;
    wg.Add();
    Core::ProxyType<PowerModeChangedEvent> modeChanged = Core::ProxyType<PowerModeChangedEvent>::Create();
    EXPECT_CALL(*modeChanged, OnPowerModeChanged(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                wg.Done();
            }));

    Core::ProxyType<DeepSleepWakeupEvent> deepSleepTimeout = Core::ProxyType<DeepSleepWakeupEvent>::Create();
    EXPECT_CALL(*deepSleepTimeout, OnDeepSleepTimeout(::testing::_))
        .WillOnce(::testing::Invoke(
            [](const int timeout) {
                EXPECT_EQ(timeout, 10);
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_SetDeepSleep(::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](uint32_t deep_sleep_timeout, bool* isGPIOWakeup, bool networkStandby) {
                EXPECT_EQ(deep_sleep_timeout, 10U);
                EXPECT_TRUE(nullptr != isGPIOWakeup);
                EXPECT_EQ(networkStandby, false);
                // Simulate timer wakeup
                *isGPIOWakeup = false;
                std::this_thread::sleep_for(std::chrono::seconds(deep_sleep_timeout));
                return DEEPSLEEPMGR_SUCCESS;
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_GetLastWakeupReason(::testing::_))
        .WillRepeatedly(::testing::Invoke(
            [](DeepSleep_WakeupReason_t* wakeupReason) {
                *wakeupReason = DEEPSLEEP_WAKEUPREASON_TIMER;
                return DEEPSLEEPMGR_SUCCESS;
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_DeepSleepWakeup())
        .WillOnce(testing::Return(DEEPSLEEPMGR_SUCCESS));

    uint32_t status = powerManagerImpl->Register(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Register(&(*deepSleepTimeout));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->SetDeepSleepTimer(10);
    EXPECT_EQ(status, Core::ERROR_NONE);

    int keyCode = 0;
    status      = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    PowerState newState  = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;

    status = powerManagerImpl->GetPowerState(newState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    wg.Wait();

    WakeupReason wakeupReason = WakeupReason::WAKEUP_REASON_UNKNOWN;
    status                    = powerManagerImpl->GetLastWakeupReason(wakeupReason);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(wakeupReason, WakeupReason::WAKEUP_REASON_TIMER);

    status = powerManagerImpl->Unregister(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Unregister(&(*deepSleepTimeout));
    EXPECT_EQ(status, Core::ERROR_NONE);
}
#endif // CUSTOM_LGI

TEST_F(TestPowerManager, DeepSleepDelayedTimerWakeup)
{
    if (0 != system("echo 1 > /tmp/deepSleepDelayTimer")) {
        TEST_LOG("system() failed");
    }
    if (0 != system("echo 2 > /tmp/deepSleepWakeupTimer")) {
        TEST_LOG("system() failed");
    }

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
                return PWRMGR_SUCCESS;
            }))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, expectedTimerWakeupHalState());
                return PWRMGR_SUCCESS;
            }));

    WaitGroup wg;
    wg.Add();
    Core::ProxyType<PowerModeChangedEvent> modeChanged = Core::ProxyType<PowerModeChangedEvent>::Create();
    EXPECT_CALL(*modeChanged, OnPowerModeChanged(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, expectedTimerWakeupState());
                wg.Done();
            }));


    Core::ProxyType<DeepSleepWakeupEvent> deepSleepTimeout = Core::ProxyType<DeepSleepWakeupEvent>::Create();
    EXPECT_CALL(*deepSleepTimeout, OnDeepSleepTimeout(::testing::_))
        .WillOnce(::testing::Invoke(
            [](const int timeout) {
                EXPECT_EQ(timeout, 2);
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_SetDeepSleep(::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](uint32_t deep_sleep_timeout, bool* isGPIOWakeup, bool networkStandby) {
                EXPECT_EQ(deep_sleep_timeout, 2U);
                EXPECT_TRUE(nullptr != isGPIOWakeup);
                EXPECT_EQ(networkStandby, false);
                // Simulate timer wakeup
                *isGPIOWakeup = false;
                std::this_thread::sleep_for(std::chrono::seconds(deep_sleep_timeout));
                return DEEPSLEEPMGR_SUCCESS;
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_GetLastWakeupReason(::testing::_))
        .WillRepeatedly(::testing::Invoke(
            [](DeepSleep_WakeupReason_t* wakeupReason) {
                *wakeupReason = DEEPSLEEP_WAKEUPREASON_TIMER;
                return DEEPSLEEPMGR_SUCCESS;
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_DeepSleepWakeup())
        .WillOnce(testing::Return(DEEPSLEEPMGR_SUCCESS));

    uint32_t status = powerManagerImpl->Register(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Register(&(*deepSleepTimeout));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->SetDeepSleepTimer(10);
    EXPECT_EQ(status, Core::ERROR_NONE);

    int keyCode = 0;
    status      = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    PowerState newState  = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;

    status = powerManagerImpl->GetPowerState(newState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    wg.Wait();

    WakeupReason wakeupReason = WakeupReason::WAKEUP_REASON_UNKNOWN;
    status                    = powerManagerImpl->GetLastWakeupReason(wakeupReason);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(wakeupReason, WakeupReason::WAKEUP_REASON_TIMER);

    status = powerManagerImpl->Unregister(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Unregister(&(*deepSleepTimeout));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

// Verify that _deepSleepDelaySec is reset across activations: a second activation without
// the delay override file must not inherit the delay value from a previous activation.
TEST_F(TestPowerManager, DeepSleepDelayNotPersistedAfterFileRemoved)
{
    if (0 != system("echo 1 > /tmp/deepSleepDelayTimer")) {
        TEST_LOG("system() failed");
    }
    if (0 != system("echo 1 > /tmp/deepSleepWakeupTimer")) {
        TEST_LOG("system() failed");
    }

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(4)
        .WillRepeatedly(::testing::Return(PWRMGR_SUCCESS));

    WaitGroup wg1, wg2;
    wg1.Add();
    wg2.Add();

    Core::ProxyType<PowerModeChangedEvent> modeChanged = Core::ProxyType<PowerModeChangedEvent>::Create();
    EXPECT_CALL(*modeChanged, OnPowerModeChanged(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [&wg1](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, expectedTimerWakeupState());
                wg1.Done();
            }))
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [&wg2](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, expectedTimerWakeupState());
                wg2.Done();
            }));


    Core::ProxyType<DeepSleepWakeupEvent> deepSleepTimeout = Core::ProxyType<DeepSleepWakeupEvent>::Create();
    EXPECT_CALL(*deepSleepTimeout, OnDeepSleepTimeout(::testing::_))
        .WillOnce(::testing::Invoke(
            [](const int timeout) {
                EXPECT_EQ(timeout, 1); // cycle 1: wakeup timer from file
            }))
        .WillOnce(::testing::Invoke(
            [](const int timeout) {
                EXPECT_EQ(timeout, 1); // cycle 2: wakeup timer from SetDeepSleepTimer
            }));

    {
        ::testing::InSequence seq;
        // Cycle 1: delay file present; PLAT_DS_SetDeepSleep called after 1s scheduling delay
        EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_SetDeepSleep(::testing::_, ::testing::_, ::testing::_))
            .WillOnce(::testing::Invoke(
                [](uint32_t deep_sleep_timeout, bool* isGPIOWakeup, bool networkStandby) {
                    EXPECT_EQ(deep_sleep_timeout, 1U);
                    EXPECT_TRUE(nullptr != isGPIOWakeup);
                    *isGPIOWakeup = false;
                    std::this_thread::sleep_for(std::chrono::seconds(deep_sleep_timeout));
                    return DEEPSLEEPMGR_SUCCESS;
                }));
        // Cycle 2: delay file absent; _deepSleepDelaySec must be reset to 0, so
        // PLAT_DS_SetDeepSleep is called immediately (no scheduling delay)
        EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_SetDeepSleep(::testing::_, ::testing::_, ::testing::_))
            .WillOnce(::testing::Invoke(
                [](uint32_t deep_sleep_timeout, bool* isGPIOWakeup, bool networkStandby) {
                    EXPECT_EQ(deep_sleep_timeout, 1U);
                    EXPECT_TRUE(nullptr != isGPIOWakeup);
                    *isGPIOWakeup = false;
                    std::this_thread::sleep_for(std::chrono::seconds(deep_sleep_timeout));
                    return DEEPSLEEPMGR_SUCCESS;
                }));
    }

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_GetLastWakeupReason(::testing::_))
        .WillRepeatedly(::testing::Invoke(
            [](DeepSleep_WakeupReason_t* wakeupReason) {
                *wakeupReason = DEEPSLEEP_WAKEUPREASON_TIMER;
                return DEEPSLEEPMGR_SUCCESS;
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_DeepSleepWakeup())
        .Times(2)
        .WillRepeatedly(testing::Return(DEEPSLEEPMGR_SUCCESS));

    uint32_t status = powerManagerImpl->Register(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Register(&(*deepSleepTimeout));
    EXPECT_EQ(status, Core::ERROR_NONE);

    // --- First activation: delay file present ---
    status = powerManagerImpl->SetDeepSleepTimer(1);
    EXPECT_EQ(status, Core::ERROR_NONE);

    int keyCode = 0;
    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    wg1.Wait(); // wait for first cycle to fully complete (power state back to light sleep)

    // Remove delay and wakeup override files before second activation
    if (0 != system("rm -f /tmp/deepSleepDelayTimer")) { /* do nothing */ }
    if (0 != system("rm -f /tmp/deepSleepWakeupTimer")) { /* do nothing */ }

    // --- Second activation: no delay file ---
    // Without the fix, _deepSleepDelaySec would still be 1 and deep sleep would be
    // scheduled with a 1s delay instead of running immediately.
    status = powerManagerImpl->SetDeepSleepTimer(1);
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    wg2.Wait(); // wait for second cycle to complete

    status = powerManagerImpl->Unregister(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Unregister(&(*deepSleepTimeout));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

// TODO: This testcase will need some rework
TEST_F(TestPowerManager, DeepSleepInvalidWakeup)
{
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
                return PWRMGR_SUCCESS;
            }))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, expectedTimerWakeupHalState());
                return PWRMGR_SUCCESS;
            }));

    Core::ProxyType<PowerModeChangedEvent> modeChanged = Core::ProxyType<PowerModeChangedEvent>::Create();
    EXPECT_CALL(*modeChanged, OnPowerModeChanged(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, expectedTimerWakeupState());
            }));


    Core::ProxyType<DeepSleepWakeupEvent> deepSleepTimeout = Core::ProxyType<DeepSleepWakeupEvent>::Create();
    EXPECT_CALL(*deepSleepTimeout, OnDeepSleepTimeout(::testing::_))
        .WillOnce(::testing::Invoke(
            [](const int timeout) {
                EXPECT_EQ(timeout, 10);
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_SetDeepSleep(::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](uint32_t deep_sleep_timeout, bool* isGPIOWakeup, bool networkStandby) {
                EXPECT_EQ(deep_sleep_timeout, 10U);
                EXPECT_TRUE(nullptr != isGPIOWakeup);
                EXPECT_EQ(networkStandby, false);
                // Simulate timer wakeup
                *isGPIOWakeup = false;
                std::this_thread::sleep_for(std::chrono::seconds(deep_sleep_timeout / 2));
                return DEEPSLEEPMGR_SUCCESS;
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_GetLastWakeupReason(::testing::_))
        .WillOnce(::testing::Invoke(
            [](DeepSleep_WakeupReason_t* wakeupReason) {
                // Invalid wakeup reason
                return DeepSleep_Return_Status_t(-1);
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_DeepSleepWakeup())
        .WillOnce(testing::Return(DEEPSLEEPMGR_SUCCESS));

    uint32_t status = powerManagerImpl->Register(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Register(&(*deepSleepTimeout));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->SetDeepSleepTimer(10);
    EXPECT_EQ(status, Core::ERROR_NONE);

    int keyCode = 0;
    status      = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    PowerState newState  = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;

    status = powerManagerImpl->GetPowerState(newState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    std::this_thread::sleep_for(std::chrono::seconds(20));

    status = powerManagerImpl->Unregister(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Unregister(&(*deepSleepTimeout));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

TEST_F(TestPowerManager, DeepSleepEarlyWakeup)
{
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
                return PWRMGR_SUCCESS;
            }))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, expectedTimerWakeupHalState());
                return PWRMGR_SUCCESS;
            }));

    WaitGroup wg;
    wg.Add();
    Core::ProxyType<PowerModeChangedEvent> modeChanged = Core::ProxyType<PowerModeChangedEvent>::Create();
    EXPECT_CALL(*modeChanged, OnPowerModeChanged(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, expectedTimerWakeupState());
                wg.Done();
            }));


    Core::ProxyType<DeepSleepWakeupEvent> deepSleepTimeout = Core::ProxyType<DeepSleepWakeupEvent>::Create();
    EXPECT_CALL(*deepSleepTimeout, OnDeepSleepTimeout(::testing::_))
        .WillOnce(::testing::Invoke(
            [](const int timeout) {
                EXPECT_EQ(timeout, 10);
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_SetDeepSleep(::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](uint32_t deep_sleep_timeout, bool* isGPIOWakeup, bool networkStandby) {
                EXPECT_EQ(deep_sleep_timeout, 10U);
                EXPECT_TRUE(nullptr != isGPIOWakeup);
                EXPECT_EQ(networkStandby, false);
                // Simulate timer wakeup
                *isGPIOWakeup = false;
                std::this_thread::sleep_for(std::chrono::seconds(deep_sleep_timeout / 2));
                return DEEPSLEEPMGR_SUCCESS;
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_GetLastWakeupReason(::testing::_))
        .WillOnce(::testing::Invoke(
            [](DeepSleep_WakeupReason_t* wakeupReason) {
                // Invalid wakeup reason
                return DeepSleep_Return_Status_t(-1);
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_DeepSleepWakeup())
        .WillOnce(testing::Return(DEEPSLEEPMGR_SUCCESS));

    uint32_t status = powerManagerImpl->Register(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Register(&(*deepSleepTimeout));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->SetDeepSleepTimer(10);
    EXPECT_EQ(status, Core::ERROR_NONE);

    int keyCode = 0;
    status      = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    PowerState newState  = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;

    status = powerManagerImpl->GetPowerState(newState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    wg.Wait();

    status = powerManagerImpl->Unregister(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Unregister(&(*deepSleepTimeout));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

#ifdef CUSTOM_LGI
// With CUSTOM_LGI, a deep-sleep entry failure forces STANDBY (not LIGHT_SLEEP).
TEST_F(TestPowerManager, DeepSleepFailure_CustomLgi_FallsBackToStandby)
{
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
                return PWRMGR_SUCCESS;
            }))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY);
                return PWRMGR_SUCCESS;
            }));

    WaitGroup wg;
    wg.Add();
    Core::ProxyType<PowerModeChangedEvent> modeChanged = Core::ProxyType<PowerModeChangedEvent>::Create();
    EXPECT_CALL(*modeChanged, OnPowerModeChanged(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY);
                wg.Done();
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_SetDeepSleep(::testing::_, ::testing::_, ::testing::_))
        .Times(5)
        .WillRepeatedly(::testing::Invoke(
            [](uint32_t deep_sleep_timeout, bool* isGPIOWakeup, bool networkStandby) {
                EXPECT_EQ(deep_sleep_timeout, 10U);
                EXPECT_TRUE(nullptr != isGPIOWakeup);
                EXPECT_EQ(networkStandby, false);
                *isGPIOWakeup = false;
                return DEEPSLEEPMGR_SET_FAILURE; // ERROR_ABORTED -> triggers retry loop
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_DeepSleepWakeup())
        .WillOnce(testing::Return(DEEPSLEEPMGR_SUCCESS));

    uint32_t status = powerManagerImpl->Register(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->SetDeepSleepTimer(10);
    EXPECT_EQ(status, Core::ERROR_NONE);

    int keyCode = 0;
    status      = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    PowerState newState  = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;

    status = powerManagerImpl->GetPowerState(newState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    wg.Wait();

    status = powerManagerImpl->Unregister(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);
}
#else
TEST_F(TestPowerManager, DeepSleepFailure)
{
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
                return PWRMGR_SUCCESS;
            }))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    WaitGroup wg;
    wg.Add();
    Core::ProxyType<PowerModeChangedEvent> modeChanged = Core::ProxyType<PowerModeChangedEvent>::Create();
    EXPECT_CALL(*modeChanged, OnPowerModeChanged(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                wg.Done();
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_SetDeepSleep(::testing::_, ::testing::_, ::testing::_))
        .Times(5)
        .WillRepeatedly(::testing::Invoke(
            [](uint32_t deep_sleep_timeout, bool* isGPIOWakeup, bool networkStandby) {
                EXPECT_EQ(deep_sleep_timeout, 10U);
                EXPECT_TRUE(nullptr != isGPIOWakeup);
                EXPECT_EQ(networkStandby, false);
                // Simulate timer wakeup
                *isGPIOWakeup = false;
                return DEEPSLEEPMGR_SET_FAILURE; // ERROR_ABORTED -> triggers retry loop
            }));

    // TODO: this is incorrect, ideally if SetDeepSleep fails, we should not call DeepSleepWakeup
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_DeepSleepWakeup())
        .WillOnce(testing::Return(DEEPSLEEPMGR_SUCCESS));

    uint32_t status = powerManagerImpl->Register(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->SetDeepSleepTimer(10);
    EXPECT_EQ(status, Core::ERROR_NONE);

    int keyCode = 0;
    status      = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    PowerState newState  = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;

    status = powerManagerImpl->GetPowerState(newState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    wg.Wait();

    status = powerManagerImpl->Unregister(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);
}
#endif // CUSTOM_LGI

TEST_F(TestPowerManager, DefaultPlatformSelection)
{
#ifdef CUSTOM_LGI
    EXPECT_EQ(typeid(*powerManagerImpl->_powerController._platform), typeid(PowerImplLgi));
#else
    EXPECT_EQ(typeid(*powerManagerImpl->_powerController._platform), typeid(PowerImpl));
#endif
}

TEST_F(TestPowerManager, DefaultPlatformRebootForwardsArguments)
{
    ::testing::InSequence sequence;
    EXPECT_CALL(*p_wrapsImplMock, v_secure_system(::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](const char* command, va_list) {
                EXPECT_STREQ(command, "echo 0 > /opt/.rebootFlag");
                return 0;
            }));
    EXPECT_CALL(*p_wrapsImplMock, v_secure_system(::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](const char* command, va_list args) {
                EXPECT_STREQ(command, "/lib/rdk/rebootNow.sh -s '%s' -r '%s' -o '%s'");
                EXPECT_STREQ(va_arg(args, const char*), "L1Test");
                EXPECT_STREQ(va_arg(args, const char*), "L1Test-custom");
                EXPECT_STREQ(va_arg(args, const char*), "L1Test-other");
                return 0;
            }));

    EXPECT_EQ(powerManagerImpl->_powerController._platform->Reboot("L1Test", "L1Test-custom", "L1Test-other"),
        Core::ERROR_NONE);
}

TEST_F(TestPowerManager, Reboot)
{
    Core::ProxyType<RebootEvent> rebootEvent = Core::ProxyType<RebootEvent>::Create();
    EXPECT_CALL(*rebootEvent, OnRebootBegin(::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const std::string& reasonCustom, const std::string& reasonOther, const std::string& requestor) {
                EXPECT_EQ("L1Test", requestor);
                EXPECT_EQ("L1Test-custom", reasonCustom);
                EXPECT_EQ("Unknown", reasonOther);
            }));

    WaitGroup wg;
    wg.Add(2);
    EXPECT_CALL(*p_wrapsImplMock, v_secure_system(::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const char* command, va_list args) {
                EXPECT_EQ(string(command), string("echo 0 > /opt/.rebootFlag"));
                wg.Done();
                return Core::ERROR_NONE;
            }))
        .WillOnce(::testing::Invoke(
            [&](const char* command, va_list args) {
                EXPECT_EQ(string(command), "/lib/rdk/rebootNow.sh -s '%s' -r '%s' -o '%s'");
                wg.Done();
                return Core::ERROR_NONE;
            }));

    uint32_t status = powerManagerImpl->Register(&(*rebootEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);

    powerManagerImpl->Reboot("L1Test", "L1Test-custom", "");

    wg.Wait();

    status = powerManagerImpl->Unregister(&(*rebootEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

TEST_F(TestPowerManager, GetRebootReason_ViaReboot)
{
    Core::ProxyType<RebootEvent> rebootEvent = Core::ProxyType<RebootEvent>::Create();
    EXPECT_CALL(*rebootEvent, OnRebootBegin(::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Return());

    WaitGroup wg;
    wg.Add(2);
    EXPECT_CALL(*p_wrapsImplMock, v_secure_system(::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const char* command, va_list args) {
                wg.Done();
                return Core::ERROR_NONE;
            }))
        .WillOnce(::testing::Invoke(
            [&](const char* command, va_list args) {
                wg.Done();
                return Core::ERROR_NONE;
            }));

    uint32_t status = powerManagerImpl->Register(&(*rebootEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);

    powerManagerImpl->Reboot("L1Test", "REBOOT_REASON_TEST", "");

    wg.Wait();

    string reason;
    status = powerManagerImpl->GetRebootReason(reason);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(reason, "REBOOT_REASON_TEST");

    status = powerManagerImpl->Unregister(&(*rebootEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

TEST_F(TestPowerManager, GetRebootReason_ViaSetPowerStateOff)
{
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_OFF);
                return PWRMGR_SUCCESS;
            }));

    uint32_t status = powerManagerImpl->SetPowerState(0, PowerState::POWER_STATE_OFF, "OVERHEATING_REBOOT");
    EXPECT_EQ(status, Core::ERROR_NONE);

    string reason;
    status = powerManagerImpl->GetRebootReason(reason);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(reason, "OVERHEATING_REBOOT");
}

#if defined(THERMAL_STATUS_EVENT)
TEST_F(TestPowerManager, DeepSleepThermalResetWakeup_SetsThermalRebootReason)
{
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(expectedTimerWakeupHalState()))
         .WillRepeatedly(::testing::Return(PWRMGR_SUCCESS));
    powerManagerImpl->onDeepSleepTimerWakeup(0, WakeupReason::WAKEUP_REASON_THERMALRESET);

    string reason;
    ASSERT_EQ(powerManagerImpl->GetRebootReason(reason), Core::ERROR_NONE);
    EXPECT_EQ(reason, std::string(PowerUtils::kThermalRebootReason));
}

TEST_F(TestPowerManager, DeepSleepNonThermalWakeup_DoesNotSetThermalRebootReason)
{
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(expectedTimerWakeupHalState()))
         .WillRepeatedly(::testing::Return(PWRMGR_SUCCESS));
    powerManagerImpl->onDeepSleepTimerWakeup(0, WakeupReason::WAKEUP_REASON_LAN);

    string reason;
    ASSERT_EQ(powerManagerImpl->GetRebootReason(reason), Core::ERROR_NONE);
    EXPECT_NE(reason, std::string(PowerUtils::kThermalRebootReason));
}
#endif

#if defined(CUSTOM_LGI) && defined(OFFLINE_MAINT_REBOOT)
TEST_F(TestPowerManager, PoweringOnClearsPendingMaintenanceReboot)
{
    powerManagerImpl->_powerController.HandleRebootOnMaintenance([](const auto&) {});

    ASSERT_TRUE(static_cast<bool>(powerManagerImpl->_powerController._rebootController->_maintenanceReboot));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(PWRMGR_POWERSTATE_ON))
        .WillOnce(::testing::Return(PWRMGR_SUCCESS));

    const uint32_t status = powerManagerImpl->setDevicePowerState(
        0, PowerState::POWER_STATE_STANDBY, PowerState::POWER_STATE_ON, "user wake");

    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_FALSE(static_cast<bool>(powerManagerImpl->_powerController._rebootController->_maintenanceReboot));
}

TEST_F(TestPowerManager, MaintenanceRebootRunsOnceWhenThresholdIsReached)
{
    auto& rebootController = *powerManagerImpl->_powerController._rebootController;
    rebootController._rfcUpdated = true;
    rebootController._rebootOnlyInMaintenanceWindow = true;
    rebootController._forcedRebootThreshold.SetThreshold(1);

    int rebootCount = 0;
    rebootController.rebootOnMaintenance([&rebootCount](const auto&) {
        ++rebootCount;
    });

    rebootController.heartbeatMsg();

    EXPECT_EQ(rebootCount, 1);
    EXPECT_FALSE(static_cast<bool>(rebootController._maintenanceReboot));
}

TEST_F(TestPowerManager, UserWakeCancelsClaimedMaintenanceReboot)
{
    auto& rebootController = *powerManagerImpl->_powerController._rebootController;
    rebootController._rfcUpdated = true;
    rebootController._rebootOnlyInMaintenanceWindow = true;
    rebootController._forcedRebootThreshold.SetThreshold(1);

    std::shared_ptr<RebootController::MaintenanceRebootGuard> claimedGuard;
    rebootController.rebootOnMaintenance([&claimedGuard](const auto& guard) {
        claimedGuard = guard;
    });

    rebootController.heartbeatMsg();
    ASSERT_NE(claimedGuard, nullptr);

    rebootController.clearMaintenanceReboot();
    EXPECT_FALSE(claimedGuard->TryCommit());
}

TEST_F(TestPowerManager, MaintenanceRebootWaitsForEnabledMaintenanceWindowRFC)
{
    auto& rebootController = *powerManagerImpl->_powerController._rebootController;
    rebootController._rfcUpdated = true;
    rebootController._rebootOnlyInMaintenanceWindow = false;
    rebootController._forcedRebootThreshold.SetThreshold(1);

    int rebootCount = 0;
    rebootController.rebootOnMaintenance([&rebootCount](const auto&) {
        ++rebootCount;
    });

    rebootController.heartbeatMsg();

    EXPECT_EQ(rebootCount, 0);
    EXPECT_TRUE(static_cast<bool>(rebootController._maintenanceReboot));
    rebootController.clearMaintenanceReboot();
}
#endif

TEST_F(TestPowerManager, NetworkStandby)
{
    WaitGroup wg;
    wg.Add(1);

    Core::ProxyType<NetworkStandbyChangedEvent> nwstandbyModeChangedEvent = Core::ProxyType<NetworkStandbyChangedEvent>::Create();
    EXPECT_CALL(*nwstandbyModeChangedEvent, OnNetworkStandbyModeChanged(::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const bool enabled) {
                EXPECT_EQ(enabled, true);
                wg.Done();
            }));

    auto status = powerManagerImpl->Register(&(*nwstandbyModeChangedEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetWakeupSrc(::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMGR_WakeupSrcType_t wakeupSrc, bool enabled) {
                EXPECT_EQ(wakeupSrc, PWRMGR_WAKEUPSRC_WIFI);
                EXPECT_EQ(enabled, true);
                return PWRMGR_SUCCESS;
            }))
        .WillOnce(::testing::Invoke(
            [](PWRMGR_WakeupSrcType_t wakeupSrc, bool enabled) {
                EXPECT_EQ(wakeupSrc, PWRMGR_WAKEUPSRC_LAN);
                EXPECT_EQ(enabled, true);
                return PWRMGR_SUCCESS;
            }));

    powerManagerImpl->SetNetworkStandbyMode(true);

    wg.Wait();

    bool standbyMode = false;

    status = powerManagerImpl->GetNetworkStandbyMode(standbyMode);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(standbyMode, true);

    status = powerManagerImpl->Unregister(&(*nwstandbyModeChangedEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
};

TEST_F(TestPowerManager, DisableWakeOnLAN)
{
    WaitGroup wg;
    wg.Add(1);

    Core::ProxyType<NetworkStandbyChangedEvent> nwstandbyModeChangedEvent = Core::ProxyType<NetworkStandbyChangedEvent>::Create();
    EXPECT_CALL(*nwstandbyModeChangedEvent, OnNetworkStandbyModeChanged(::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const bool enabled) {
                EXPECT_EQ(enabled, true);
                wg.Done();
            }))
        .WillOnce(::testing::Invoke(
            [&](const bool enabled) {
                EXPECT_EQ(enabled, false);
                wg.Done();
            }));

    auto status = powerManagerImpl->Register(&(*nwstandbyModeChangedEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);

    // Enable WakeOnLAN
    powerManagerImpl->SetNetworkStandbyMode(true);
    wg.Wait();

    wg.Add(1);

    {
        std::list<WPEFramework::Exchange::IPowerManager::WakeupSourceConfig> configs = {{WakeupSrcType::WAKEUP_SRC_WIFI, false}};
        auto iterator = WakeupSourceConfigIteratorImpl::Create<WPEFramework::Exchange::IPowerManager::IWakeupSourceConfigIterator>(configs);

        powerManagerImpl->SetWakeupSourceConfig(iterator);
        EXPECT_EQ(status, Core::ERROR_NONE);
    }

    bool standbyMode = false;

    status = powerManagerImpl->GetNetworkStandbyMode(standbyMode);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(standbyMode, true);

    {

        std::list<WPEFramework::Exchange::IPowerManager::WakeupSourceConfig> configs = {{WakeupSrcType::WAKEUP_SRC_LAN, false}};
        auto iterator = WakeupSourceConfigIteratorImpl::Create<WPEFramework::Exchange::IPowerManager::IWakeupSourceConfigIterator>(configs);

        // only after both WIFI and LAN wakeupSrc is enabled nwStandbyMode gets disabled
        powerManagerImpl->SetWakeupSourceConfig(iterator);
        EXPECT_EQ(status, Core::ERROR_NONE);
    }

    wg.Wait();

    status = powerManagerImpl->GetNetworkStandbyMode(standbyMode);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(standbyMode, false);

    status = powerManagerImpl->Unregister(&(*nwstandbyModeChangedEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
};

TEST_F(TestPowerManager, EnableWakeOnLAN)
{
    WaitGroup wg;
    wg.Add(1);

    Core::ProxyType<NetworkStandbyChangedEvent> nwstandbyModeChangedEvent = Core::ProxyType<NetworkStandbyChangedEvent>::Create();
    EXPECT_CALL(*nwstandbyModeChangedEvent, OnNetworkStandbyModeChanged(::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const bool enabled) {
                EXPECT_EQ(enabled, true);
                wg.Done();
            }));

    auto status = powerManagerImpl->Register(&(*nwstandbyModeChangedEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);

    {
        std::list<WPEFramework::Exchange::IPowerManager::WakeupSourceConfig> configs = {{WakeupSrcType::WAKEUP_SRC_WIFI, true}};
        auto iterator = WakeupSourceConfigIteratorImpl::Create<WPEFramework::Exchange::IPowerManager::IWakeupSourceConfigIterator>(configs);

        powerManagerImpl->SetWakeupSourceConfig(iterator);
        EXPECT_EQ(status, Core::ERROR_NONE);
    }

    bool standbyMode = false;

    status = powerManagerImpl->GetNetworkStandbyMode(standbyMode);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(standbyMode, false);

    {
        std::list<WPEFramework::Exchange::IPowerManager::WakeupSourceConfig> configs = {{WakeupSrcType::WAKEUP_SRC_LAN, true}};
        auto iterator = WakeupSourceConfigIteratorImpl::Create<WPEFramework::Exchange::IPowerManager::IWakeupSourceConfigIterator>(configs);

        // only after both WIFI and LAN wakeupSrc is enabled nwStandbyMode gets enabled
        powerManagerImpl->SetWakeupSourceConfig(iterator);
        EXPECT_EQ(status, Core::ERROR_NONE);
    }

    wg.Wait();

    status = powerManagerImpl->GetNetworkStandbyMode(standbyMode);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(standbyMode, true);

    status = powerManagerImpl->Unregister(&(*nwstandbyModeChangedEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
};

TEST_F(TestPowerManager, TemperatureThresholds)
{
    EXPECT_CALL(*p_mfrMock, mfrSetTempThresholds(::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](int high, int critical) {
                EXPECT_EQ(high, 90);
                EXPECT_EQ(critical, 95);
                return mfrERR_NONE;
            }));

    auto status = powerManagerImpl->SetTemperatureThresholds(90, 95);
    EXPECT_EQ(status, Core::ERROR_NONE);

    EXPECT_CALL(*p_mfrMock, mfrGetTempThresholds(::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](int* high, int* critical) {
                *high     = 90;
                *critical = 95;
                return mfrERR_NONE;
            }));

    float high = 0, critical = 0;

    status = powerManagerImpl->GetTemperatureThresholds(high, critical);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(high, 90.00);
    EXPECT_EQ(critical, 95.00);
}

TEST_F(TestPowerManager, OverTemperatureGraceInterval)
{
    auto status = powerManagerImpl->SetOvertempGraceInterval(60);
    EXPECT_EQ(status, Core::ERROR_NONE);

    int interval = 0;
    status       = powerManagerImpl->GetOvertempGraceInterval(interval);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(interval, 60);

    std::this_thread::sleep_for(std::chrono::milliseconds(250));
}

#ifndef CUSTOM_LGI
TEST_F(TestPowerManager, WakeupScheduleApisUnavailableWithoutCustomLgi)
{
    ASSERT_EQ(powerManagerImpl->_wakeupScheduleRegister, nullptr);

    const time_t futureTime = time(nullptr) + 300;
    EXPECT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(futureTime, "testApp"),
              Core::ERROR_UNAVAILABLE);
    EXPECT_EQ(powerManagerImpl->CancelScheduledDeepSleepWakeups(futureTime, "testApp"),
              Core::ERROR_UNAVAILABLE);

    EXPECT_EQ(powerManagerImpl->SetDeepSleepTimer(10), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->_powerController._deepSleepWakeupSettings.timeout(), 10u);
}
#else
TEST_F(TestPowerManager, ScheduleDeepSleepWakeupValid)
{
    TEST_LOG(">> Test: Schedule deep sleep wakeup with valid requestor");

    time_t futureTime = time(nullptr) + 300;  // 5 minutes in future

    uint32_t status = powerManagerImpl->ScheduleDeepSleepWakeup(futureTime, "testApp");

    EXPECT_EQ(status, Core::ERROR_NONE);
    TEST_LOG("<< Test passed");
}

TEST_F(TestPowerManager, ScheduleDeepSleepWakeupInvalidRequestorWithSpace)
{
    TEST_LOG(">> Test: Schedule deep sleep wakeup with invalid requestor (space)");

    time_t futureTime = time(nullptr) + 300;

    uint32_t status = powerManagerImpl->ScheduleDeepSleepWakeup(futureTime, "test app");

    EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);
    TEST_LOG("<< Test passed");
}

TEST_F(TestPowerManager, ScheduleDeepSleepWakeupRejectsReservedRequestorPrefix)
{
    const time_t futureTime = time(nullptr) + 300;

    EXPECT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(futureTime, "pwrmgr_internal"),
              Core::ERROR_INVALID_PARAMETER);
    EXPECT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(futureTime + 1, "pwrmgr_internal_timer"),
              Core::ERROR_INVALID_PARAMETER);
    EXPECT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(futureTime + 2, "pwrmgrInternal"),
              Core::ERROR_NONE);
}

TEST_F(TestPowerManager, ScheduleDeepSleepWakeupTreatsRequestorIdsAsNormal)
{
    const time_t futureTime = time(nullptr) + 300;
    const auto maintenanceTime = futureTime + 1;
    const auto timerNamedRequestorTime = futureTime + 2;
    ASSERT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(maintenanceTime, "maintenance"),
              Core::ERROR_NONE);
    ASSERT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(timerNamedRequestorTime, "deepsleeptimer"),
              Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->CancelScheduledDeepSleepWakeups(maintenanceTime, "maintenance"),
              Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->CancelScheduledDeepSleepWakeups(timerNamedRequestorTime, "deepsleeptimer"),
              Core::ERROR_NONE);
}

#ifdef CUSTOM_LGI
TEST_F(TestPowerManager, SetDeepSleepTimerAddsWakeupEntriesWithoutCancellingSchedules)
{
    if (!powerManagerImpl->_wakeupScheduleRegister) {
        GTEST_SKIP() << "Wakeup schedule registry is not configured";
    }

    const time_t normalScheduleTime = time(nullptr) + 300;
    ASSERT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(normalScheduleTime, "testApp"), Core::ERROR_NONE);

    const time_t beforeFirstTimer = time(nullptr);
    EXPECT_EQ(powerManagerImpl->SetDeepSleepTimer(60), Core::ERROR_NONE);
    const auto firstTimerSchedules =
        powerManagerImpl->_wakeupScheduleRegister->getPastAndFutureWakeupSchedules("deepsleeptimer").second;
    ASSERT_EQ(firstTimerSchedules.size(), 1u);
    const auto firstTimerTime = firstTimerSchedules.front().first;
    EXPECT_GE(firstTimerTime, static_cast<unsigned int>(beforeFirstTimer + 60));
    ASSERT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(firstTimerTime, "sameTimeApp"), Core::ERROR_NONE);
    const auto sameTimeSchedules =
        powerManagerImpl->_wakeupScheduleRegister->getPastAndFutureWakeupSchedules("sameTimeApp").second;
    ASSERT_EQ(sameTimeSchedules.size(), 1u);
    EXPECT_EQ(sameTimeSchedules.front().first, firstTimerTime);

    EXPECT_EQ(powerManagerImpl->SetDeepSleepTimer(90), Core::ERROR_NONE);
    EXPECT_FALSE(powerManagerImpl->_wakeupScheduleRegister
                     ->getPastAndFutureWakeupSchedules("deepsleeptimer").second.empty());

    EXPECT_EQ(powerManagerImpl->SetDeepSleepTimer(0), Core::ERROR_NONE);
    const auto remainingTimerSchedules =
        powerManagerImpl->_wakeupScheduleRegister->getPastAndFutureWakeupSchedules("deepsleeptimer").second;
    EXPECT_NE(std::find_if(remainingTimerSchedules.begin(), remainingTimerSchedules.end(),
                           [firstTimerTime](const auto& schedule) { return schedule.first == firstTimerTime; }),
              remainingTimerSchedules.end());
    const auto normalSchedules =
        powerManagerImpl->_wakeupScheduleRegister->getPastAndFutureWakeupSchedules("sameTimeApp").second;
    EXPECT_NE(std::find_if(normalSchedules.begin(), normalSchedules.end(),
                           [firstTimerTime](const auto& schedule) { return schedule.first == firstTimerTime; }),
              normalSchedules.end());
    const auto existingSchedules =
        powerManagerImpl->_wakeupScheduleRegister->getPastAndFutureWakeupSchedules("testApp").second;
    EXPECT_NE(std::find_if(existingSchedules.begin(), existingSchedules.end(),
                           [normalScheduleTime](const auto& schedule) {
                               return schedule.first == static_cast<unsigned int>(normalScheduleTime);
                           }),
              existingSchedules.end());
}
#endif

TEST_F(TestPowerManager, ScheduleDeepSleepWakeupEmptyRequestor)
{
    TEST_LOG(">> Test: Schedule deep sleep wakeup with empty requestor");

    time_t futureTime = time(nullptr) + 300;

    uint32_t status = powerManagerImpl->ScheduleDeepSleepWakeup(futureTime, "");

    EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);
    TEST_LOG("<< Test passed");
}

TEST_F(TestPowerManager, ScheduleDeepSleepWakeupPastTime)
{
    TEST_LOG(">> Test: Schedule deep sleep wakeup with past time");

    time_t pastTime = time(nullptr) - 300;  // 5 minutes ago

    uint32_t status = powerManagerImpl->ScheduleDeepSleepWakeup(pastTime, "testApp");

    EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);
    TEST_LOG("<< Test passed");
}

TEST_F(TestPowerManager, ScheduleDeepSleepWakeupMultipleSchedules)
{
    TEST_LOG(">> Test: Schedule multiple deep sleep wakeups");

    time_t futureTime1 = time(nullptr) + 300;
    time_t futureTime2 = time(nullptr) + 600;

    uint32_t status1 = powerManagerImpl->ScheduleDeepSleepWakeup(futureTime1, "netflix");
    uint32_t status2 = powerManagerImpl->ScheduleDeepSleepWakeup(futureTime2, "smartHome");

    EXPECT_EQ(status1, Core::ERROR_NONE);
    EXPECT_EQ(status2, Core::ERROR_NONE);
    TEST_LOG("<< Test passed");
}
#endif

#ifdef CUSTOM_LGI
// Verify that when the deep sleep timer expires because of a previously registered
// ScheduleDeepSleepWakeup() schedule, the device transitions to POWER_STATE_STANDBY,
// rather than the generic LIGHT_SLEEP fallback used when no schedule was consumed.
TEST_F(TestPowerManager, MaintenanceScheduleReportsMaintenanceWakeupReason)
{
    TEST_LOG(">> Test: Maintenance schedule transitions to STANDBY and reports its wakeup reason");

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
                return PWRMGR_SUCCESS;
            }))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY);
                return PWRMGR_SUCCESS;
            }));

    WaitGroup wg;
    wg.Add();
    Core::ProxyType<PowerModeChangedEvent> modeChanged = Core::ProxyType<PowerModeChangedEvent>::Create();
    EXPECT_CALL(*modeChanged, OnPowerModeChanged(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY);
                wg.Done();
            }));


    Core::ProxyType<DeepSleepWakeupEvent> deepSleepTimeout = Core::ProxyType<DeepSleepWakeupEvent>::Create();
    EXPECT_CALL(*deepSleepTimeout, OnDeepSleepTimeout(::testing::_))
        .WillOnce(::testing::Invoke(
            [](const int timeout) {
                EXPECT_GE(timeout, 1);
                EXPECT_LE(timeout, 2);
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_SetDeepSleep(::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](uint32_t deep_sleep_timeout, bool* isGPIOWakeup, bool networkStandby) {
                EXPECT_GE(deep_sleep_timeout, 1U);
                EXPECT_LE(deep_sleep_timeout, 2U);
                EXPECT_TRUE(nullptr != isGPIOWakeup);
                EXPECT_EQ(networkStandby, false);
                // Simulate timer wakeup
                *isGPIOWakeup = false;
                std::this_thread::sleep_for(std::chrono::seconds(deep_sleep_timeout));
                return DEEPSLEEPMGR_SUCCESS;
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_GetLastWakeupReason(::testing::_))
        .WillRepeatedly(::testing::Invoke(
            [](DeepSleep_WakeupReason_t* wakeupReason) {
                *wakeupReason = DEEPSLEEP_WAKEUPREASON_TIMER;
                return DEEPSLEEPMGR_SUCCESS;
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_DeepSleepWakeup())
        .WillOnce(testing::Return(DEEPSLEEPMGR_SUCCESS));

    uint32_t status = powerManagerImpl->Register(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Register(&(*deepSleepTimeout));
    EXPECT_EQ(status, Core::ERROR_NONE);

    // Schedule a maintenance wakeup 2 seconds in the future.
    time_t futureTime = time(nullptr) + 2;
    status = powerManagerImpl->ScheduleDeepSleepWakeup(futureTime, "maintenance");
    EXPECT_EQ(status, Core::ERROR_NONE);

#ifndef CUSTOM_LGI
    // The upstream timeout path uses the explicitly configured timer, not the
    // nearest STG schedule. Keep the simulated wake short in this build.
    status = powerManagerImpl->SetDeepSleepTimer(2);
    EXPECT_EQ(status, Core::ERROR_NONE);
#endif

    int keyCode = 0;
    status      = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    PowerState newState  = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;

    status = powerManagerImpl->GetPowerState(newState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    wg.Wait();

    status = powerManagerImpl->GetPowerState(newState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY);
    EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    WakeupReason wakeupReason = WakeupReason::WAKEUP_REASON_UNKNOWN;
    EXPECT_EQ(powerManagerImpl->GetLastWakeupReason(wakeupReason), Core::ERROR_NONE);
#ifdef CUSTOM_LGI
    EXPECT_EQ(wakeupReason, WakeupReason::WAKEUP_REASON_MAINTENANCE);
#ifdef OFFLINE_MAINT_REBOOT
    EXPECT_TRUE(static_cast<bool>(
        powerManagerImpl->_powerController._rebootController->_maintenanceReboot));
#endif
    wakeupReason = WakeupReason::WAKEUP_REASON_UNKNOWN;
    EXPECT_EQ(powerManagerImpl->_deepSleepController.GetLastWakeupReason(wakeupReason),
              Core::ERROR_NONE);
    EXPECT_EQ(wakeupReason, WakeupReason::WAKEUP_REASON_MAINTENANCE);
#else
    EXPECT_EQ(wakeupReason, WakeupReason::WAKEUP_REASON_TIMER);
#endif

    status = powerManagerImpl->Unregister(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Unregister(&(*deepSleepTimeout));
    EXPECT_EQ(status, Core::ERROR_NONE);

    TEST_LOG("<< Test passed");
}
#endif

#ifdef CUSTOM_LGI
// Verify that when multiple wakeup schedules are pending, the device wakes
// for each one in nearest-first order and consumes it (-> STANDBY), and once the last
// registered schedule has *already expired* without the device sleeping through it,
// that stale schedule is dropped (not "consumed") and the device falls back to the
// normal/default maintenance timeout, waking to LIGHT_SLEEP instead of STANDBY.
//
// Schedules are deliberately spaced by real wall-clock seconds (20/40/60) rather than
// mocked/faked time, per reviewer request, so this test has a real runtime of ~1 minute.
TEST_F(TestPowerManager, ScheduleDeepSleepWakeupSequentialConsumptionAcrossMultipleSchedules)
{
    TEST_LOG(">> Test: Sequential consumption across multiple deep sleep wakeup schedules");

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
                return PWRMGR_SUCCESS;
            }))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY);
                return PWRMGR_SUCCESS;
            }))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
                return PWRMGR_SUCCESS;
            }))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY);
                return PWRMGR_SUCCESS;
            }))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
                return PWRMGR_SUCCESS;
            }))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                // Step 4 wake fallback: under CUSTOM_LGI, onDeepSleepTimerWakeup() falls back
                // to STANDBY when no schedule was consumed; otherwise it falls back to
                // LIGHT_SLEEP.
                EXPECT_EQ(powerState, expectedTimerWakeupHalState());
                return PWRMGR_SUCCESS;
            }));

    WaitGroup wg;
    Core::ProxyType<PowerModeChangedEvent> modeChanged = Core::ProxyType<PowerModeChangedEvent>::Create();
    EXPECT_CALL(*modeChanged, OnPowerModeChanged(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        // Step 1: ON -> DEEP_SLEEP
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        // Step 1 wake: nearest schedule (schedule3, requestor3) consumed -> STANDBY
        .WillOnce(::testing::Invoke(
            [&](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY);
                EXPECT_EQ(reason, Plugin::PowerManagerImplementation::REASON_DEEP_SLEEP_TIMEDOUT);
                EXPECT_EQ(requestors, "requestor3");
                wg.Done();
            }))
        // Step 2: STANDBY -> DEEP_SLEEP
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        // Step 2 wake: next nearest schedule (schedule2, requestor2) consumed -> STANDBY
        .WillOnce(::testing::Invoke(
            [&](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY);
                EXPECT_EQ(reason, Plugin::PowerManagerImplementation::REASON_DEEP_SLEEP_TIMEDOUT);
                EXPECT_EQ(requestors, "requestor2");
                wg.Done();
            }))
        // Step 4: STANDBY -> DEEP_SLEEP (schedule1 has already expired by this point)
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        // Step 4 wake: schedule1 (requestor1) is stale/expired and was already dropped
        // from the pending set before we went to sleep, so nothing was "consumed" ->
        // falls back to the default maintenance timeout. Under CUSTOM_LGI this fallback
        // transitions to STANDBY; otherwise to LIGHT_SLEEP. No requestor is associated
        // with this fallback wakeup.
        .WillOnce(::testing::Invoke(
            [&](const PowerState prevState, const PowerState newState, const string &reason, const string &requestors) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, expectedTimerWakeupState());
                EXPECT_TRUE(requestors.empty());
                wg.Done();
            }));


    Core::ProxyType<DeepSleepWakeupEvent> deepSleepTimeout = Core::ProxyType<DeepSleepWakeupEvent>::Create();
    EXPECT_CALL(*deepSleepTimeout, OnDeepSleepTimeout(::testing::_))
        .WillOnce(::testing::Invoke(
            [](const int timeout) {
                // ~20s remaining until schedule3 (nearest of the 3).
                EXPECT_GE(timeout, 15);
                EXPECT_LE(timeout, 21);
            }))
        .WillOnce(::testing::Invoke(
            [](const int timeout) {
                // ~20s remaining until schedule2, measured from the time step 1 woke up.
                EXPECT_GE(timeout, 15);
                EXPECT_LE(timeout, 21);
            }))
        .WillOnce(::testing::Invoke(
            [](const int timeout) {
#ifdef CUSTOM_LGI
                EXPECT_EQ(timeout, 0);
#else
                EXPECT_EQ(timeout, 2);
#endif
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_SetDeepSleep(::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](uint32_t deep_sleep_timeout, bool* isGPIOWakeup, bool networkStandby) {
                EXPECT_GE(deep_sleep_timeout, 15U);
                EXPECT_LE(deep_sleep_timeout, 21U);
                EXPECT_TRUE(nullptr != isGPIOWakeup);
                EXPECT_EQ(networkStandby, false);
                *isGPIOWakeup = false;
                std::this_thread::sleep_for(std::chrono::seconds(deep_sleep_timeout));
                return DEEPSLEEPMGR_SUCCESS;
            }))
        .WillOnce(::testing::Invoke(
            [](uint32_t deep_sleep_timeout, bool* isGPIOWakeup, bool networkStandby) {
                EXPECT_GE(deep_sleep_timeout, 15U);
                EXPECT_LE(deep_sleep_timeout, 21U);
                EXPECT_TRUE(nullptr != isGPIOWakeup);
                EXPECT_EQ(networkStandby, false);
                *isGPIOWakeup = false;
                std::this_thread::sleep_for(std::chrono::seconds(deep_sleep_timeout));
                return DEEPSLEEPMGR_SUCCESS;
            }))
        .WillOnce(::testing::Invoke(
            [](uint32_t deep_sleep_timeout, bool* isGPIOWakeup, bool networkStandby) {
#ifdef CUSTOM_LGI
                EXPECT_EQ(deep_sleep_timeout, 0U);
#else
                EXPECT_EQ(deep_sleep_timeout, 2U);
#endif
                EXPECT_TRUE(nullptr != isGPIOWakeup);
                EXPECT_EQ(networkStandby, false);
                *isGPIOWakeup = false;

                return DEEPSLEEPMGR_SUCCESS;
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_GetLastWakeupReason(::testing::_))
        .WillRepeatedly(::testing::Invoke(
            [](DeepSleep_WakeupReason_t* wakeupReason) {
                *wakeupReason = DEEPSLEEP_WAKEUPREASON_TIMER;
                return DEEPSLEEPMGR_SUCCESS;
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_DeepSleepWakeup())
        .WillRepeatedly(testing::Return(DEEPSLEEPMGR_SUCCESS));

    uint32_t status = powerManagerImpl->Register(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Register(&(*deepSleepTimeout));
    EXPECT_EQ(status, Core::ERROR_NONE);

    const time_t timeA = time(nullptr);
    status = powerManagerImpl->ScheduleDeepSleepWakeup(timeA + 60, "requestor1");
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->ScheduleDeepSleepWakeup(timeA + 40, "requestor2");
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->ScheduleDeepSleepWakeup(timeA + 20, "requestor3");
    EXPECT_EQ(status, Core::ERROR_NONE);

    int keyCode = 0;
    PowerState newState  = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;

#ifndef CUSTOM_LGI
    // The upstream timeout path uses the explicit timer rather than the nearest
    // STG schedule, so arm it to expire just after the next scheduled wakeup.
    auto armTimerForSchedule = [&](const time_t scheduleTime) {
        int timeout = static_cast<int>(scheduleTime - time(nullptr) + 1);
        if (timeout < 1) {
            timeout = 1;
        }
        const uint32_t timerStatus = powerManagerImpl->SetDeepSleepTimer(timeout);
        EXPECT_EQ(timerStatus, Core::ERROR_NONE);
    };
    armTimerForSchedule(timeA + 20);
#endif

    // --- Step 1: enter deep sleep, expect wakeup for schedule3 (nearest, ~20s) ---
    wg.Add();
    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);
    wg.Wait();

    status = powerManagerImpl->GetPowerState(newState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY);
    EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    // --- Step 2: enter deep sleep again, expect wakeup for schedule2 (~20s remaining) ---
#ifndef CUSTOM_LGI
    armTimerForSchedule(timeA + 40);
#endif
    wg.Add();
    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);
    wg.Wait();

    status = powerManagerImpl->GetPowerState(newState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY);
    EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    // --- Step 3: stay awake (no deep sleep) until schedule1's time (timeA + 60) has
    // passed for real, without ever sleeping through it, so it goes stale/expired. ---
    const time_t remainingUntilSchedule1 = (timeA + 60) - time(nullptr);
    if (remainingUntilSchedule1 > 0) {
        std::this_thread::sleep_for(std::chrono::seconds(remainingUntilSchedule1));
    }
    // A couple of extra seconds' buffer so schedule1 is unambiguously in the past.
    std::this_thread::sleep_for(std::chrono::seconds(2));
    powerManagerImpl->_wakeupScheduleRegister->getNearestWakeupSchedule();

#ifndef CUSTOM_LGI
    // No future STG schedule remains; use a short explicit timer for the final
    // upstream deep-sleep wakeup.
    status = powerManagerImpl->SetDeepSleepTimer(2);
    EXPECT_EQ(status, Core::ERROR_NONE);
#endif

    // --- Step 4: enter deep sleep after the last future schedule expires. CUSTOM_LGI
    // uses zero when no schedule remains; the upstream build uses the explicit timer. ---
    wg.Add();
    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);
    wg.Wait();

    status = powerManagerImpl->GetPowerState(newState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(newState, expectedTimerWakeupState());
    EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    status = powerManagerImpl->Unregister(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Unregister(&(*deepSleepTimeout));
    EXPECT_EQ(status, Core::ERROR_NONE);

    TEST_LOG("<< Test passed");
}
#endif

// ---- CancelScheduledDeepSleepWakeups ----

#ifdef CUSTOM_LGI
TEST_F(TestPowerManager, CancelScheduledDeepSleepWakeupsRejectsInvalidJsonParameters)
{
    const uint64_t futureTime = time(nullptr) + 600;
    ASSERT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(futureTime, "appB"), Core::ERROR_NONE);
    ASSERT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(futureTime + 300, "appC"), Core::ERROR_NONE);
    auto readStore = []() {
        std::ifstream file("/mnt/secure_storage/pwrmgr/schedules.stg");
        return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    };
    const string before = readStore();
    ASSERT_FALSE(before.empty());

    auto wrapper = Core::ProxyType<Plugin::PowerManager>::Create();
    wrapper->_powerManager = powerManagerImpl.operator->();
    Exchange::JPowerManager::Register(*wrapper, wrapper->_powerManager);
    wrapper->RegisterCancellationHandler();
    auto* handler = wrapper->GetHandler(1);
    ASSERT_NE(handler, nullptr);
    string response;
    const char* invalid[] = {
        "{\"unixTime\":\"abc\",\"requestorId\":\"appB\"}",
        "{\"unixTime\":\"123\",\"requestorId\":\"appB\"}",
        "{\"unixTime\":null}", "{\"unixTime\":true}", "{\"unixTime\":[]}",
        "{\"unixTime\":{}}", "{\"unixTime\":1.5}", "{\"unixTime\":1e2}",
        "{\"unixTime\":-1}", "{\"unixTime\":4294967296}",
        "{\"unixTime\":18446744073709551616}",
        "{\"requestorId\":123}", "{\"requestorId\":null}",
        "{\"requestorId\":false}", "{\"requestorId\":[]}",
        "{\"unixTime\":", "[]", "null"
    };
    for (const auto* parameters : invalid) {
        SCOPED_TRACE(parameters);
        EXPECT_EQ(handler->Invoke(Core::JSONRPC::Context(), "cancelScheduledDeepSleepWakeups",
                      parameters, response),
            Core::ERROR_INVALID_PARAMETER);
        EXPECT_EQ(readStore(), before);
    }
    // Both entries must also remain in memory after all rejected requests.
    EXPECT_EQ(powerManagerImpl->CancelScheduledDeepSleepWakeups(futureTime, "appB"), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->CancelScheduledDeepSleepWakeups(futureTime + 300, "appC"), Core::ERROR_NONE);
    Exchange::JPowerManager::Unregister(*wrapper);
    wrapper->_powerManager = nullptr;
}

TEST_F(TestPowerManager, CancelScheduledDeepSleepWakeupsJsonPreservesOptionalFilters)
{
    const uint64_t futureTime = time(nullptr) + 600;
    auto wrapper = Core::ProxyType<Plugin::PowerManager>::Create();
    wrapper->_powerManager = powerManagerImpl.operator->();
    Exchange::JPowerManager::Register(*wrapper, wrapper->_powerManager);
    wrapper->RegisterCancellationHandler();
    auto* handler = wrapper->GetHandler(1);
    ASSERT_NE(handler, nullptr);
    const string timestamp = std::to_string(futureTime);
    const struct {
        string parameters;
        bool sameTimeOtherRequestorSurvives;
        bool otherTimeSameRequestorSurvives;
        bool otherTimeOtherRequestorSurvives;
    } valid[] = {
        {"{\"unixTime\":" + timestamp + ",\"requestorId\":\"appB\"}", true, true, true},
        {"{\"requestorId\":\"appB\"}", true, false, true},
        {"{\"unixTime\":" + timestamp + "}", false, true, true},
        {"{\"unixTime\":0,\"requestorId\":\"\"}", false, false, false},
        {"{}", false, false, false},
        {"", false, false, false}
    };
    string response;
    for (const auto& testCase : valid) {
        SCOPED_TRACE(testCase.parameters);
        ASSERT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(futureTime, "appB"), Core::ERROR_NONE);
        ASSERT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(futureTime, "appC"), Core::ERROR_NONE);
        ASSERT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(futureTime + 300, "appB"), Core::ERROR_NONE);
        ASSERT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(futureTime + 300, "appC"), Core::ERROR_NONE);
        EXPECT_EQ(handler->Invoke(Core::JSONRPC::Context(), "cancelScheduledDeepSleepWakeups",
                      testCase.parameters, response),
            Core::ERROR_NONE);
        EXPECT_EQ(powerManagerImpl->CancelScheduledDeepSleepWakeups(futureTime, "appB"),
            Core::ERROR_INVALID_PARAMETER);
        EXPECT_EQ(powerManagerImpl->CancelScheduledDeepSleepWakeups(futureTime, "appC"),
            testCase.sameTimeOtherRequestorSurvives ? Core::ERROR_NONE : Core::ERROR_INVALID_PARAMETER);
        EXPECT_EQ(powerManagerImpl->CancelScheduledDeepSleepWakeups(futureTime + 300, "appB"),
            testCase.otherTimeSameRequestorSurvives ? Core::ERROR_NONE : Core::ERROR_INVALID_PARAMETER);
        EXPECT_EQ(powerManagerImpl->CancelScheduledDeepSleepWakeups(futureTime + 300, "appC"),
            testCase.otherTimeOtherRequestorSurvives ? Core::ERROR_NONE : Core::ERROR_INVALID_PARAMETER);
    }
    Exchange::JPowerManager::Unregister(*wrapper);
    wrapper->_powerManager = nullptr;
}

TEST_F(TestPowerManager, CancelScheduledDeepSleepWakeupsExactMatch)
{
    TEST_LOG(">> Test: Cancel exact schedule (unixTime + requestorId both given)");

    time_t futureTime = time(nullptr) + 300;

    uint32_t status = powerManagerImpl->ScheduleDeepSleepWakeup(futureTime, "testApp");
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->CancelScheduledDeepSleepWakeups(futureTime, "testApp");
    EXPECT_EQ(status, Core::ERROR_NONE);

    // Cancelling again must now report "nothing matched"
    status = powerManagerImpl->CancelScheduledDeepSleepWakeups(futureTime, "testApp");
    EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

    TEST_LOG("<< Test passed");
}

TEST_F(TestPowerManager, CancelScheduledDeepSleepWakeupsByRequestorId)
{
    TEST_LOG(">> Test: Cancel all schedules for a requestor (unixTime = 0)");

    time_t futureTime1 = time(nullptr) + 300;
    time_t futureTime2 = time(nullptr) + 600;

    EXPECT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(futureTime1, "netflix"), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(futureTime2, "netflix"), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(futureTime1, "smartHome"), Core::ERROR_NONE);

    uint32_t status = powerManagerImpl->CancelScheduledDeepSleepWakeups(0, "netflix");
    EXPECT_EQ(status, Core::ERROR_NONE);

    // "smartHome" schedule at futureTime1 must still be cancellable (i.e. was untouched)
    status = powerManagerImpl->CancelScheduledDeepSleepWakeups(futureTime1, "smartHome");
    EXPECT_EQ(status, Core::ERROR_NONE);

    // Nothing left for "netflix"
    status = powerManagerImpl->CancelScheduledDeepSleepWakeups(0, "netflix");
    EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

    TEST_LOG("<< Test passed");
}

TEST_F(TestPowerManager, CancelScheduledDeepSleepWakeupsByUnixTime)
{
    TEST_LOG(">> Test: Cancel all schedules at a given time (requestorId empty)");

    time_t futureTime1 = time(nullptr) + 300;
    time_t futureTime2 = time(nullptr) + 600;

    EXPECT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(futureTime1, "netflix"), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(futureTime1, "smartHome"), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(futureTime2, "netflix"), Core::ERROR_NONE);

    uint32_t status = powerManagerImpl->CancelScheduledDeepSleepWakeups(futureTime1, "");
    EXPECT_EQ(status, Core::ERROR_NONE);

    // futureTime2 schedule must still exist (untouched)
    status = powerManagerImpl->CancelScheduledDeepSleepWakeups(futureTime2, "netflix");
    EXPECT_EQ(status, Core::ERROR_NONE);

    // Nothing left at futureTime1
    status = powerManagerImpl->CancelScheduledDeepSleepWakeups(futureTime1, "");
    EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

    TEST_LOG("<< Test passed");
}

TEST_F(TestPowerManager, CancelScheduledDeepSleepWakeupsAll)
{
    TEST_LOG(">> Test: Cancel every scheduled wakeup (both params default/empty)");

    time_t futureTime1 = time(nullptr) + 300;
    time_t futureTime2 = time(nullptr) + 600;

    EXPECT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(futureTime1, "netflix"), Core::ERROR_NONE);
    EXPECT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(futureTime2, "smartHome"), Core::ERROR_NONE);

    uint32_t status = powerManagerImpl->CancelScheduledDeepSleepWakeups(0, "");
    EXPECT_EQ(status, Core::ERROR_NONE);

    // Everything is gone now
    status = powerManagerImpl->CancelScheduledDeepSleepWakeups(0, "");
    EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

    TEST_LOG("<< Test passed");
}

TEST_F(TestPowerManager, CancelScheduledDeepSleepWakeupsNoMatch)
{
    TEST_LOG(">> Test: Cancel with no matching schedule at all returns ERROR_INVALID_PARAMETER");

    time_t futureTime = time(nullptr) + 300;

    uint32_t status = powerManagerImpl->CancelScheduledDeepSleepWakeups(futureTime, "neverScheduled");
    EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

    TEST_LOG("<< Test passed");
}

TEST_F(TestPowerManager, CancelScheduledDeepSleepWakeupsExpiredSchedule)
{
    TEST_LOG(">> Test: Cancel an expired schedule returns ERROR_INVALID_PARAMETER");

    time_t futureTime = time(nullptr) + 1;
    EXPECT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(futureTime, "expiredApp"), Core::ERROR_NONE);

    std::this_thread::sleep_for(std::chrono::seconds(2));

    uint32_t status = powerManagerImpl->CancelScheduledDeepSleepWakeups(futureTime, "expiredApp");
    EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

    TEST_LOG("<< Test passed");
}
#endif

TEST_F(TestPowerManager, RemoveAllWakeupSchedulesEmptyRegister)
{
    WakeupScheduleRegister schedules;
    EXPECT_EQ(schedules.removeAllWakeupSchedules(), WakeupScheduleRegister::Successful);
    EXPECT_EQ(schedules.removeAllWakeupSchedules(), WakeupScheduleRegister::Successful);
}

TEST_F(TestPowerManager, RemoveAllWakeupSchedulesClearsFutureAndPastSchedules)
{
    const WakeupScheduleRegister::UnixTime expiredTime =
        static_cast<WakeupScheduleRegister::UnixTime>(time(nullptr) - 1);
    const WakeupScheduleRegister::UnixTime futureTime =
        static_cast<WakeupScheduleRegister::UnixTime>(time(nullptr) + 300);

    WakeupScheduleRegister schedules;
    ASSERT_EQ(schedules.addWakeupSchedule(expiredTime, WakeupScheduleRegister::ActiveStandby, "expired"),
        WakeupScheduleRegister::Successful);
    ASSERT_EQ(schedules.addWakeupSchedule(futureTime, WakeupScheduleRegister::ActiveStandby, "future"),
        WakeupScheduleRegister::Successful);
    ASSERT_TRUE(schedules.getEarliestExpiredWakeupSchedule());
    ASSERT_TRUE(schedules.anyPastScheduleMatches(expiredTime, "expired"));

    EXPECT_EQ(schedules.removeAllWakeupSchedules(), WakeupScheduleRegister::Successful);
    EXPECT_FALSE(schedules.anyPastScheduleMatches(expiredTime, "expired"));
    EXPECT_EQ(schedules.removeWakeupSchedule(futureTime, WakeupScheduleRegister::ActiveStandby, "future"),
        WakeupScheduleRegister::Failed);
    EXPECT_EQ(schedules.removeAllWakeupSchedules(), WakeupScheduleRegister::Successful);
}

TEST_F(TestPowerManager, EarliestExpiredWakeupSchedulePreservesScheduleThatArmedWake)
{
    const auto now = static_cast<WakeupScheduleRegister::UnixTime>(time(nullptr));
    const auto maintenanceTime = now - 2;
    const auto appTime = now - 1;

    WakeupScheduleRegister schedules;
    ASSERT_EQ(schedules.addWakeupSchedule(
        maintenanceTime, WakeupScheduleRegister::ActiveStandby, "maintenance"),
        WakeupScheduleRegister::Successful);
    ASSERT_EQ(schedules.addWakeupSchedule(
        appTime, WakeupScheduleRegister::ActiveStandby, "app"),
        WakeupScheduleRegister::Successful);

    const auto expiredSchedule = schedules.getEarliestExpiredWakeupSchedule();
    ASSERT_TRUE(expiredSchedule);
    EXPECT_EQ(expiredSchedule->unixTime, maintenanceTime);
    ASSERT_EQ(expiredSchedule->requestorIds.size(), 1u);
    EXPECT_EQ(expiredSchedule->requestorIds.front(), "maintenance");
    EXPECT_TRUE(schedules.anyPastScheduleMatches(appTime, "app"));
}

TEST_F(TestPowerManager, CancelScheduledDeepSleepWakeupsPersistsAcrossReload)
{
    const std::string path = "/tmp/powermanager-cancel-persistence.stg";
    remove(path.c_str());
    remove((path + ".tmp").c_str());

    const WakeupScheduleRegister::UnixTime targetTime =
        static_cast<WakeupScheduleRegister::UnixTime>(time(nullptr) + 300);
    const WakeupScheduleRegister::UnixTime retainedTime = targetTime + 300;

    WakeupScheduleRegister schedules;
    ASSERT_EQ(schedules.addWakeupSchedule(targetTime, WakeupScheduleRegister::ActiveStandby, "target"),
        WakeupScheduleRegister::Successful);
    ASSERT_EQ(schedules.addWakeupSchedule(retainedTime, WakeupScheduleRegister::ActiveStandby, "retained"),
        WakeupScheduleRegister::Successful);
    ASSERT_EQ(schedules.storeWakeupSchedulesToFile(path.c_str()), WakeupScheduleRegister::Successful);

    ASSERT_EQ(schedules.cancelWakeupSchedules(targetTime, "target", path.c_str()),
        WakeupScheduleRegister::CancellationSuccessful);

    WakeupScheduleRegister reloadedSchedules;
    ASSERT_EQ(reloadedSchedules.loadWakeupSchedulesFromFile(path.c_str()), WakeupScheduleRegister::Successful);
    EXPECT_EQ(reloadedSchedules.removeWakeupSchedule(
        targetTime, WakeupScheduleRegister::ActiveStandby, "target"), WakeupScheduleRegister::Failed);
    EXPECT_EQ(reloadedSchedules.removeWakeupSchedule(
        retainedTime, WakeupScheduleRegister::ActiveStandby, "retained"), WakeupScheduleRegister::Successful);

    remove(path.c_str());
}

TEST_F(TestPowerManager, CancelScheduledDeepSleepWakeupsRestoresSnapshotOnPersistenceFailure)
{
    const std::string path = "/tmp/powermanager-cancel-rollback.stg";
    const std::string tmpPath = path + ".tmp";
    remove(path.c_str());
    rmdir(tmpPath.c_str());

    const WakeupScheduleRegister::UnixTime expiredTime =
        static_cast<WakeupScheduleRegister::UnixTime>(time(nullptr) - 1);
    const WakeupScheduleRegister::UnixTime futureTime =
        static_cast<WakeupScheduleRegister::UnixTime>(time(nullptr) + 300);

    WakeupScheduleRegister schedules;
    ASSERT_EQ(schedules.addWakeupSchedule(expiredTime, WakeupScheduleRegister::ActiveStandby, "expired"),
        WakeupScheduleRegister::Successful);
    ASSERT_EQ(schedules.addWakeupSchedule(futureTime, WakeupScheduleRegister::ActiveStandby, "future"),
        WakeupScheduleRegister::Successful);
    ASSERT_EQ(schedules.storeWakeupSchedulesToFile(path.c_str()), WakeupScheduleRegister::Successful);
    ASSERT_TRUE(schedules.anyPastScheduleMatches(expiredTime, "expired"));

    ASSERT_EQ(mkdir(tmpPath.c_str(), 0700), 0);
    EXPECT_EQ(schedules.cancelWakeupSchedules(futureTime, "future", path.c_str()),
        WakeupScheduleRegister::CancellationPersistenceFailed);
    EXPECT_TRUE(schedules.anyPastScheduleMatches(expiredTime, "expired"));

    ASSERT_EQ(rmdir(tmpPath.c_str()), 0);
    EXPECT_EQ(schedules.cancelWakeupSchedules(0, NULL, path.c_str()),
        WakeupScheduleRegister::CancellationSuccessful);
    EXPECT_TRUE(schedules.anyPastScheduleMatches(expiredTime, "expired"));

    remove(path.c_str());
}

TEST_F(TestPowerManager, CancelScheduledDeepSleepWakeupsNoMatchPreservesPastSchedules)
{
    const std::string path = "/tmp/powermanager-cancel-no-match.stg";
    remove(path.c_str());
    remove((path + ".tmp").c_str());

    const WakeupScheduleRegister::UnixTime expiredTime =
        static_cast<WakeupScheduleRegister::UnixTime>(time(nullptr) - 1);

    WakeupScheduleRegister schedules;
    ASSERT_EQ(schedules.addWakeupSchedule(expiredTime, WakeupScheduleRegister::ActiveStandby, "expired"),
        WakeupScheduleRegister::Successful);
    ASSERT_EQ(schedules.storeWakeupSchedulesToFile(path.c_str()), WakeupScheduleRegister::Successful);
    ASSERT_TRUE(schedules.anyPastScheduleMatches(expiredTime, "expired"));

    EXPECT_EQ(schedules.cancelWakeupSchedules(0, NULL, path.c_str()),
        WakeupScheduleRegister::CancellationNoMatch);
    EXPECT_TRUE(schedules.anyPastScheduleMatches(expiredTime, "expired"));

    remove(path.c_str());
}

#ifdef CUSTOM_LGI
TEST_F(TestPowerManager, CancelScheduledDeepSleepWakeupsInvalidRequestor)
{
    TEST_LOG(">> Test: Cancel with invalid (non-alphanumeric) requestorId returns ERROR_INVALID_PARAMETER");

    uint32_t status = powerManagerImpl->CancelScheduledDeepSleepWakeups(0, "bad app!");
    EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

    TEST_LOG("<< Test passed");
}

TEST_F(TestPowerManager, CancelScheduledDeepSleepWakeupsUnixTimeOutOfRange)
{
    TEST_LOG(">> Test: Cancel with unixTime beyond 32-bit range returns ERROR_INVALID_PARAMETER, not a silent wrap-match");

    time_t futureTime = time(nullptr) + 300;
    EXPECT_EQ(powerManagerImpl->ScheduleDeepSleepWakeup(futureTime, "testApp"), Core::ERROR_NONE);

    // Deliberately chosen so that a naive 32-bit truncation would collide with futureTime.
    uint64_t outOfRangeUnixTime = static_cast<uint64_t>(UINT32_MAX) + 1ULL + static_cast<uint64_t>(futureTime);

    uint32_t status = powerManagerImpl->CancelScheduledDeepSleepWakeups(outOfRangeUnixTime, "testApp");
    EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

    // The original schedule must still be intact/cancellable normally.
    status = powerManagerImpl->CancelScheduledDeepSleepWakeups(futureTime, "testApp");
    EXPECT_EQ(status, Core::ERROR_NONE);

    TEST_LOG("<< Test passed");
}
#endif

namespace {
// Runs PowerController::init() against a persisted power state / reboot reason and a
// simulated hardware state, returning the states the controller applied to the HAL.
std::vector<PWRMgr_PowerState_t> bootWith(PowerManagerHalMock& hal, Plugin::PowerManagerImplementation& impl,
    PowerState persistedState, const std::string& rebootReason, PWRMgr_PowerState_t hwState)
{
    std::vector<PWRMgr_PowerState_t> applied;

    EXPECT_CALL(hal, PLAT_API_GetPowerState(::testing::_))
        .WillRepeatedly(::testing::Invoke([hwState](PWRMgr_PowerState_t* powerState) {
            *powerState = hwState;
            return PWRMGR_SUCCESS;
        }));

    EXPECT_CALL(hal, PLAT_API_SetPowerState(::testing::_))
        .WillRepeatedly(::testing::Invoke([&applied](PWRMgr_PowerState_t powerState) {
            applied.push_back(powerState);
            return PWRMGR_SUCCESS;
        }));

    impl._powerController._settings.SetPowerState(persistedState);
    impl._powerController._settings.SetRebootReason(rebootReason);
    impl._powerController.init();

    return applied;
}
}

#ifdef CUSTOM_LGI
TEST_F(TestPowerManager, ThermalRebootBootsIntoStandby)
{
    auto applied = bootWith(*p_powerManagerHalMock, *powerManagerImpl, PowerState::POWER_STATE_ON,
        PowerUtils::kThermalRebootReason, PWRMGR_POWERSTATE_OFF);

    ASSERT_EQ(applied.size(), 1u);
    EXPECT_EQ(applied[0], PWRMGR_POWERSTATE_STANDBY);
    EXPECT_EQ(powerManagerImpl->_powerController._settings.powerState(), PowerState::POWER_STATE_STANDBY);
}

TEST_F(TestPowerManager, ThermalRebootAlreadyInStandbyPersistsStandby)
{
    auto applied = bootWith(*p_powerManagerHalMock, *powerManagerImpl, PowerState::POWER_STATE_ON,
        PowerUtils::kThermalRebootReason, PWRMGR_POWERSTATE_STANDBY);

    // Hardware already matches the thermal target, so no HAL call but the settings must follow it.
    EXPECT_TRUE(applied.empty());
    EXPECT_EQ(powerManagerImpl->_powerController._settings.powerState(), PowerState::POWER_STATE_STANDBY);
    EXPECT_EQ(Settings::Load().powerState(), PowerState::POWER_STATE_STANDBY);
}
#else
TEST_F(TestPowerManager, ThermalRebootReasonIgnoredWithoutCustomLgi)
{
    auto applied = bootWith(*p_powerManagerHalMock, *powerManagerImpl, PowerState::POWER_STATE_ON,
        PowerUtils::kThermalRebootReason, PWRMGR_POWERSTATE_OFF);

    ASSERT_EQ(applied.size(), 1u);
    EXPECT_EQ(applied[0], PWRMGR_POWERSTATE_ON);
}
#endif

TEST_F(TestPowerManager, NonThermalRebootBootsIntoPersistedState)
{
    auto applied = bootWith(*p_powerManagerHalMock, *powerManagerImpl, PowerState::POWER_STATE_ON,
        "MAINTENANCE_REBOOT", PWRMGR_POWERSTATE_OFF);

    ASSERT_EQ(applied.size(), 1u);
    EXPECT_EQ(applied[0], PWRMGR_POWERSTATE_ON);
    EXPECT_EQ(powerManagerImpl->_powerController._settings.powerState(), PowerState::POWER_STATE_ON);
}
