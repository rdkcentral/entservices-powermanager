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
#include <chrono>
#include <thread>
#include <bitset>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include <core/Portability.h>
#include <core/Proxy.h>
#include <core/Services.h>
#include <gmock/gmock.h>

#include <interfaces/IPowerManager.h>

#include "PowerManagerHalMock.h"
#include "PowerManagerImplementation.h"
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

    struct PowerModeChangedEvent : public WPEFramework::Exchange::IPowerManager::IModeChangedNotification {
        MOCK_METHOD(void, OnPowerModeChanged, (const PowerState, const PowerState), (override));

        BEGIN_INTERFACE_MAP(PowerModeChangedEvent)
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

        setupWg.Add(1);
        powerManagerImpl = Core::ProxyType<Plugin::PowerManagerImplementation>::Create();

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

        EXPECT_EQ(powerManagerImpl.IsValid(), true);
        TEST_LOG(">> Release powerManagerImpl %p", &(*powerManagerImpl));
        powerManagerImpl.Release();
        EXPECT_EQ(powerManagerImpl.IsValid(), false);
        TEST_LOG("<< Released powerManagerImpl");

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

TEST_F(TestPowerManager, SetDeepSleepTimerAcceptsTwoDays)
{
    constexpr int twoDaysInSeconds = 2 * 24 * 60 * 60;

    EXPECT_EQ(powerManagerImpl->SetDeepSleepTimer(twoDaysInSeconds), Core::ERROR_NONE);
    EXPECT_EQ(Settings::Load().deepSleepTimeout(), static_cast<uint32_t>(twoDaysInSeconds));

    EXPECT_EQ(powerManagerImpl->SetDeepSleepTimer(twoDaysInSeconds + 1), Core::ERROR_NONE);
    EXPECT_EQ(Settings::Load().deepSleepTimeout(), 0U);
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

TEST_F(TestPowerManager, PowerModePreChangeAck)
{
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(1)
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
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
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(stateChangeAfter, 1);
                // Test invalid parameters FIRST before modifying state
                // Acknowledge - Change Complete with invalid transactionId
                auto status = powerManagerImpl->PowerModePreChangeComplete(clientId, transactionId + 10);
                EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);
                // Acknowledge - Change Complete with invalid clientId
                status = powerManagerImpl->PowerModePreChangeComplete(clientId + 10, transactionId);
                EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

                // Now set valid delays (DEEP_SLEEP only)
                // Delay power mode change by 10 seconds
                status = powerManagerImpl->DelayPowerModeChangeBy(clientId, transactionId, 10);
                EXPECT_EQ(status, Core::ERROR_NONE);

                // delay by larger value (extends the timeout)
                status = powerManagerImpl->DelayPowerModeChangeBy(clientId, transactionId, 30);
                EXPECT_EQ(status, Core::ERROR_NONE);

                // valid PowerModePreChangeComplete
                status = powerManagerImpl->PowerModePreChangeComplete(clientId, transaction_id);
                EXPECT_EQ(status, Core::ERROR_NONE);

                wg.Done();
            }));

    // Even though same state is set multiple times only one pre change notification is invoked
    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    wg.Wait();

    // some delay to destroy AckController after IModeChanged notification
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState    = PowerState::POWER_STATE_UNKNOWN;

    status = powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
    EXPECT_EQ(prevState, initialPowerState());

    status = powerManagerImpl->RemovePowerModePreChangeClient(clientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Unregister(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

TEST_F(TestPowerManager, PowerModePreChangeAckTimeout)
{
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(1)
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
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
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(stateChangeAfter, 1);
            }));

    WaitGroup wg;
    wg.Add(1);
    EXPECT_CALL(*modeChangedEvent, OnPowerModeChanged(::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currState, const PowerState newState) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                wg.Done();
            }));

    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    wg.Wait();

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState    = PowerState::POWER_STATE_UNKNOWN;

    status = powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
    EXPECT_EQ(prevState, initialPowerState());

    status = powerManagerImpl->Unregister(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Unregister(&(*modeChangedEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

TEST_F(TestPowerManager, PowerModePreChangeUnregisterBeforeAck)
{
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(2)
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
        .Times(2)
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int transactionId, const int stateChangeAfter) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(stateChangeAfter, 1);

                // Delay power mode change by 1 seconds (DEEP_SLEEP only)
                auto status = powerManagerImpl->DelayPowerModeChangeBy(clientId, transactionId, 1);
                EXPECT_EQ(status, Core::ERROR_NONE);

                // Extend delay power mode change by 10 seconds
                status = powerManagerImpl->DelayPowerModeChangeBy(clientId, transactionId, 10);
                EXPECT_EQ(status, Core::ERROR_NONE);

                // acknowledge after a short delay
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
                wg.Done();
            }))
        .WillOnce(::testing::Return());  // LIGHT_SLEEP wakeup - no action needed

    // Even though same state is set multiple times only one pre change notification is invoked
    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    wg.Wait();

    // Wait for both DEEP_SLEEP and LIGHT_SLEEP wakeup callbacks
    wg.Add(2);
    EXPECT_CALL(*modeChangedEvent, OnPowerModeChanged(::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currState, const PowerState newState) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                wg.Done();
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currState, const PowerState newState) {
                EXPECT_EQ(currState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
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
    EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    status = powerManagerImpl->Unregister(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Unregister(&(*modeChangedEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

TEST_F(TestPowerManager, DelayPowerModeChangeByRestriction)
{
    // Test that DelayPowerModeChangeBy only works for DEEP_SLEEP transitions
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
    status = powerManagerImpl->Register(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);

    WaitGroup wg;
    wg.Add();
    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int transactionId, const int stateChangeAfter) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);

                // DelayPowerModeChangeBy should FAIL for LIGHT_SLEEP transition
                auto status = powerManagerImpl->DelayPowerModeChangeBy(clientId, transactionId, 5);
                EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

                // PowerModePreChangeComplete will return ERROR_INVALID_PARAMETER
                // because client was not added to pending list for non-DEEP_SLEEP
                status = powerManagerImpl->PowerModePreChangeComplete(clientId, transactionId);
                EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

                wg.Done();
            }));

    // Trigger LIGHT_SLEEP transition
    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    wg.Wait();

    // Verify state changed immediately (not delayed)
    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState    = PowerState::POWER_STATE_UNKNOWN;
    status = powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);

    status = powerManagerImpl->RemovePowerModePreChangeClient(clientId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Unregister(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

TEST_F(TestPowerManager, DelayRecalculation_LongestDelayAcksFirst)
{
    // Scenario: Client with longest delay ACKs first, timeout should reduce
    // Client1: 5s delay, Client2: 2s delay, Client3: 1s delay
    // Client1 ACKs at 500ms → timeout should reduce from 5s to 2s
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(1)
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    int keyCode = 0;
    uint32_t clientId1 = 0, clientId2 = 0, clientId3 = 0;
    
    auto status = powerManagerImpl->AddPowerModePreChangeClient("client1", clientId1);
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->AddPowerModePreChangeClient("client2", clientId2);
    EXPECT_EQ(status, Core::ERROR_NONE);
    status = powerManagerImpl->AddPowerModePreChangeClient("client3", clientId3);
    EXPECT_EQ(status, Core::ERROR_NONE);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    status = powerManagerImpl->Register(&(*prechangeEvent));
    EXPECT_EQ(status, Core::ERROR_NONE);

    WaitGroup wg;
    wg.Add(1);
    int transactionId = 0;
    auto startTime = std::chrono::steady_clock::now();

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                transactionId = txnId;
                wg.Done();
            }));

    status = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    wg.Wait();

    // Client1 requests 5s delay
    status = powerManagerImpl->DelayPowerModeChangeBy(clientId1, transactionId, 5);
    EXPECT_EQ(status, Core::ERROR_NONE);

    // Client2 requests 2s delay
    status = powerManagerImpl->DelayPowerModeChangeBy(clientId2, transactionId, 2);
    EXPECT_EQ(status, Core::ERROR_NONE);

    // Client3 requests 3s delay
    status = powerManagerImpl->DelayPowerModeChangeBy(clientId3, transactionId, 3);
    EXPECT_EQ(status, Core::ERROR_NONE);

    // Client1 (5s) ACKs first after 500ms
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    status = powerManagerImpl->PowerModePreChangeComplete(clientId1, transactionId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    // Client2 (2s) ACKs after another 500ms
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    status = powerManagerImpl->PowerModePreChangeComplete(clientId2, transactionId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    // Client3 (3s) ACKs after another 500ms
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    status = powerManagerImpl->PowerModePreChangeComplete(clientId3, transactionId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    // Wait for state change to complete
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    auto endTime = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();

    // Should complete in ~2s (not 5s) since Client1 ACKed early
    EXPECT_LT(duration, 3000);  // Less than 3 seconds
    EXPECT_GT(duration, 1500);  // More than 1.5 seconds

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;
    status = powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    powerManagerImpl->RemovePowerModePreChangeClient(clientId1);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId2);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId3);
    powerManagerImpl->Unregister(&(*prechangeEvent));
}

TEST_F(TestPowerManager, DelayRecalculation_MultipleClientsTimeout)
{
    // Scenario: Multiple clients with different delays, one never ACKs
    // Client1: 3s, Client2: 2s, Client3: 1s, Client4: no delay
    // Client1 and Client2 ACK, Client3 and Client4 timeout
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(1)
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    int keyCode = 0;
    uint32_t clientId1 = 0, clientId2 = 0, clientId3 = 0, clientId4 = 0;
    
    powerManagerImpl->AddPowerModePreChangeClient("client1", clientId1);
    powerManagerImpl->AddPowerModePreChangeClient("client2", clientId2);
    powerManagerImpl->AddPowerModePreChangeClient("client3", clientId3);
    powerManagerImpl->AddPowerModePreChangeClient("client4", clientId4);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    Core::ProxyType<PowerModeChangedEvent> modeChangedEvent = Core::ProxyType<PowerModeChangedEvent>::Create();
    powerManagerImpl->Register(&(*prechangeEvent));
    powerManagerImpl->Register(&(*modeChangedEvent));

    WaitGroup wg;
    wg.Add(1);
    WaitGroup stateChangeWg;
    stateChangeWg.Add();
    int transactionId = 0;

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                transactionId = txnId;
                wg.Done();
            }));
    EXPECT_CALL(*modeChangedEvent, OnPowerModeChanged(::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                stateChangeWg.Done();
            }));

    powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    wg.Wait();

    // Set delays
    powerManagerImpl->DelayPowerModeChangeBy(clientId1, transactionId, 3);
    powerManagerImpl->DelayPowerModeChangeBy(clientId2, transactionId, 2);
    powerManagerImpl->DelayPowerModeChangeBy(clientId3, transactionId, 1);
    // Client4 doesn't set delay (uses default)

    auto startTime = std::chrono::steady_clock::now();

    // Client1 ACKs after 500ms
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    powerManagerImpl->PowerModePreChangeComplete(clientId1, transactionId);

    // Client2 ACKs after another 500ms
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    powerManagerImpl->PowerModePreChangeComplete(clientId2, transactionId);

    // Client3 and Client4 never ACK - wait for their 1s deadline.
    stateChangeWg.Wait();

    auto endTime = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();

    // The remaining clients expire at approximately the 1s deadline.
    EXPECT_LT(duration, 3000);  // Less than 3 seconds
    EXPECT_GE(duration, 800);   // Allow scheduling variance around 1 second

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;
    powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    powerManagerImpl->RemovePowerModePreChangeClient(clientId1);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId2);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId3);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId4);
    powerManagerImpl->Unregister(&(*prechangeEvent));
    powerManagerImpl->Unregister(&(*modeChangedEvent));
}

TEST_F(TestPowerManager, DelayRecalculation_AllClientsAckImmediately)
{
    // Scenario: All clients set delays but ACK immediately
    // Should complete immediately without waiting for delays
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(1)
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    int keyCode = 0;
    uint32_t clientId1 = 0, clientId2 = 0;
    
    powerManagerImpl->AddPowerModePreChangeClient("client1", clientId1);
    powerManagerImpl->AddPowerModePreChangeClient("client2", clientId2);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    powerManagerImpl->Register(&(*prechangeEvent));

    WaitGroup wg;
    wg.Add(1);
    int transactionId = 0;

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                transactionId = txnId;
                wg.Done();
            }));

    auto startTime = std::chrono::steady_clock::now();
    powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    wg.Wait();

    // Both clients request long delays
    powerManagerImpl->DelayPowerModeChangeBy(clientId1, transactionId, 10);
    powerManagerImpl->DelayPowerModeChangeBy(clientId2, transactionId, 8);

    // But both ACK immediately
    powerManagerImpl->PowerModePreChangeComplete(clientId1, transactionId);
    powerManagerImpl->PowerModePreChangeComplete(clientId2, transactionId);

    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    auto endTime = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();

    // Should complete in <1s (not 10s)
    EXPECT_LT(duration, 1000);

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;
    powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    powerManagerImpl->RemovePowerModePreChangeClient(clientId1);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId2);
    powerManagerImpl->Unregister(&(*prechangeEvent));
}

TEST_F(TestPowerManager, DelayRecalculation_SingleClientWithDelay)
{
    // Scenario: Single client with delay, ACKs early
    // Should complete when client ACKs, not wait for full delay
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(1)
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    int keyCode = 0;
    uint32_t clientId = 0;
    
    powerManagerImpl->AddPowerModePreChangeClient("client1", clientId);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    powerManagerImpl->Register(&(*prechangeEvent));

    WaitGroup wg;
    wg.Add();
    int transactionId = 0;

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                transactionId = txnId;
                wg.Done();
            }));

    auto startTime = std::chrono::steady_clock::now();
    powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    wg.Wait();

    // Client requests 5s delay
    powerManagerImpl->DelayPowerModeChangeBy(clientId, transactionId, 5);

    // But ACKs after 1s
    std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    powerManagerImpl->PowerModePreChangeComplete(clientId, transactionId);

    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    auto endTime = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();

    // Should complete in ~1.5s (not 5s)
    EXPECT_LT(duration, 2500);
    EXPECT_GT(duration, 1000);

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;
    powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    powerManagerImpl->RemovePowerModePreChangeClient(clientId);
    powerManagerImpl->Unregister(&(*prechangeEvent));
}

TEST_F(TestPowerManager, DelayRecalculation_FiveClientsRandomDelays)
{
    // Scenario: 5 clients with random delays and ACK patterns
    // Client1: 6s, Client2: 4s, Client3: 3s, Client4: 2s, Client5: 1s
    // ACK order: Client1, Client3, Client5, Client2, Client4 never ACKs
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(2)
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

    int keyCode = 0;
    uint32_t clientId1 = 0, clientId2 = 0, clientId3 = 0, clientId4 = 0, clientId5 = 0;
    
    powerManagerImpl->AddPowerModePreChangeClient("client1", clientId1);
    powerManagerImpl->AddPowerModePreChangeClient("client2", clientId2);
    powerManagerImpl->AddPowerModePreChangeClient("client3", clientId3);
    powerManagerImpl->AddPowerModePreChangeClient("client4", clientId4);
    powerManagerImpl->AddPowerModePreChangeClient("client5", clientId5);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    powerManagerImpl->Register(&(*prechangeEvent));

    WaitGroup wg;
    wg.Add(2);  // Wait for both DEEP_SLEEP and LIGHT_SLEEP callbacks
    int transactionId = 0;

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .Times(2)
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                transactionId = txnId;
                wg.Done();
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                // LIGHT_SLEEP wakeup
                wg.Done();
            }));

    auto startTime = std::chrono::steady_clock::now();
    powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    
    // Wait only for first callback (DEEP_SLEEP) to get transactionId
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    // Set delays
    powerManagerImpl->DelayPowerModeChangeBy(clientId1, transactionId, 6);  // 6s
    powerManagerImpl->DelayPowerModeChangeBy(clientId2, transactionId, 4);  // 4s
    powerManagerImpl->DelayPowerModeChangeBy(clientId3, transactionId, 3);  // 3s
    powerManagerImpl->DelayPowerModeChangeBy(clientId4, transactionId, 2);  // 2s
    powerManagerImpl->DelayPowerModeChangeBy(clientId5, transactionId, 1);  // 1s

    // Client1 (6s) ACKs after 500ms → timeout reduces to 4s (Client2)
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    powerManagerImpl->PowerModePreChangeComplete(clientId1, transactionId);

    // Client3 (3s) ACKs after another 500ms → timeout reduces to 4s (Client2 still max)
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    powerManagerImpl->PowerModePreChangeComplete(clientId3, transactionId);

    // Client5 (1s) ACKs after another 500ms → timeout reduces to 4s (Client2 still max)
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    powerManagerImpl->PowerModePreChangeComplete(clientId5, transactionId);

    // Client2 (4s) ACKs after another 500ms → timeout reduces to 2s (Client4)
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    powerManagerImpl->PowerModePreChangeComplete(clientId2, transactionId);

    // Client4 never ACKs - should timeout at 2s from last ACK
    std::this_thread::sleep_for(std::chrono::milliseconds(2500));

    auto endTime = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();

    // Should timeout at ~4.5s (not 6s)
    EXPECT_LT(duration, 5500);
    EXPECT_GT(duration, 3500);

    // Wait for both callbacks (DEEP_SLEEP already done, waiting for LIGHT_SLEEP)
    wg.Wait();

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;
    powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);

    powerManagerImpl->RemovePowerModePreChangeClient(clientId1);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId2);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId3);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId4);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId5);
    powerManagerImpl->Unregister(&(*prechangeEvent));
}

TEST_F(TestPowerManager, DelayRecalculation_NoDelaySet)
{
    // Scenario: No clients set delays, should use default timeout
    // All clients in pending list but no custom delays
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(1)
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    int keyCode = 0;
    uint32_t clientId1 = 0, clientId2 = 0;
    
    powerManagerImpl->AddPowerModePreChangeClient("client1", clientId1);
    powerManagerImpl->AddPowerModePreChangeClient("client2", clientId2);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    Core::ProxyType<PowerModeChangedEvent> modeChangedEvent = Core::ProxyType<PowerModeChangedEvent>::Create();
    powerManagerImpl->Register(&(*prechangeEvent));
    powerManagerImpl->Register(&(*modeChangedEvent));

    WaitGroup wg;
    wg.Add(1);
    WaitGroup stateChangeWg;
    stateChangeWg.Add();
    int transactionId = 0;

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                transactionId = txnId;
                wg.Done();
            }));
    EXPECT_CALL(*modeChangedEvent, OnPowerModeChanged(::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                stateChangeWg.Done();
            }));

    auto startTime = std::chrono::steady_clock::now();
    powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    wg.Wait();

    // Don't set any delays - both clients should timeout at default (1s)
    // Client1 ACKs after 500ms
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    powerManagerImpl->PowerModePreChangeComplete(clientId1, transactionId);

    // Client2 never ACKs - wait for the default deadline.
    stateChangeWg.Wait();

    auto endTime = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();

    // The remaining client expires at approximately the 1s default deadline.
    EXPECT_LT(duration, 2500);
    EXPECT_GE(duration, 800);

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;
    powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    powerManagerImpl->RemovePowerModePreChangeClient(clientId1);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId2);
    powerManagerImpl->Unregister(&(*prechangeEvent));
    powerManagerImpl->Unregister(&(*modeChangedEvent));
}

TEST_F(TestPowerManager, DelayRecalculation_MiddleDelayAcksFirst)
{
    // Scenario: Client with middle delay ACKs first
    // Client1: 1s, Client2: 5s, Client3: 3s
    // Client3 (3s) ACKs first → timeout should reduce to 5s (Client2)
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(2)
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

    int keyCode = 0;
    uint32_t clientId1 = 0, clientId2 = 0, clientId3 = 0;
    
    powerManagerImpl->AddPowerModePreChangeClient("client1", clientId1);
    powerManagerImpl->AddPowerModePreChangeClient("client2", clientId2);
    powerManagerImpl->AddPowerModePreChangeClient("client3", clientId3);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    Core::ProxyType<PowerModeChangedEvent> modeChangedEvent = Core::ProxyType<PowerModeChangedEvent>::Create();
    powerManagerImpl->Register(&(*prechangeEvent));
    powerManagerImpl->Register(&(*modeChangedEvent));

    WaitGroup wg;
    wg.Add(2);  // Wait for both DEEP_SLEEP and LIGHT_SLEEP callbacks
    WaitGroup preChangeWg;
    preChangeWg.Add();
    WaitGroup stateChangeWg;
    stateChangeWg.Add();
    int transactionId = 0;

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .Times(2)
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                transactionId = txnId;
                preChangeWg.Done();
                wg.Done();
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                // LIGHT_SLEEP wakeup
                wg.Done();
            }));

    EXPECT_CALL(*modeChangedEvent, OnPowerModeChanged(::testing::_, ::testing::_))
        .Times(2)
        .WillOnce(::testing::Invoke(
            [](const PowerState, const PowerState newState) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState prevState, const PowerState newState) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                stateChangeWg.Done();
            }));

    auto startTime = std::chrono::steady_clock::now();
    powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    
    preChangeWg.Wait();

    // Set delays
    powerManagerImpl->DelayPowerModeChangeBy(clientId1, transactionId, 1);
    powerManagerImpl->DelayPowerModeChangeBy(clientId2, transactionId, 5);
    powerManagerImpl->DelayPowerModeChangeBy(clientId3, transactionId, 3);

    // Client3 (3s middle delay) ACKs first after 500ms
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    powerManagerImpl->PowerModePreChangeComplete(clientId3, transactionId);

    // Client2 (5s) ACKs after another 500ms
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    powerManagerImpl->PowerModePreChangeComplete(clientId2, transactionId);

    // Client1 (1s) ACKs after another 500ms
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    powerManagerImpl->PowerModePreChangeComplete(clientId1, transactionId);

    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    auto endTime = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();

    // Should complete in ~2.5s (not 5s)
    EXPECT_LT(duration, 3500);
    EXPECT_GT(duration, 1500);

    // Wait for both callbacks (DEEP_SLEEP already done, waiting for LIGHT_SLEEP)
    wg.Wait();
    stateChangeWg.Wait();

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;
    powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);

    powerManagerImpl->RemovePowerModePreChangeClient(clientId1);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId2);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId3);
    powerManagerImpl->Unregister(&(*prechangeEvent));
    powerManagerImpl->Unregister(&(*modeChangedEvent));
}

TEST_F(TestPowerManager, DelayRecalculation_MultipleReschedules)
{
    // Scenario: Client calls DelayPowerModeChangeBy multiple times
    // Should use the latest delay value
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(::testing::AtLeast(1))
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

    int keyCode = 0;
    uint32_t clientId1 = 0, clientId2 = 0;
    
    powerManagerImpl->AddPowerModePreChangeClient("client1", clientId1);
    powerManagerImpl->AddPowerModePreChangeClient("client2", clientId2);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    powerManagerImpl->Register(&(*prechangeEvent));

    WaitGroup wg;
    wg.Add(1);
    int transactionId = 0;

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                transactionId = txnId;
                wg.Done();
            }));

    auto startTime = std::chrono::steady_clock::now();
    powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    wg.Wait();

    // Client1 requests 2s initially
    powerManagerImpl->DelayPowerModeChangeBy(clientId1, transactionId, 2);
    
    // Client1 reschedules to 4s
    powerManagerImpl->DelayPowerModeChangeBy(clientId1, transactionId, 4);
    
    // Client2 requests 1s
    powerManagerImpl->DelayPowerModeChangeBy(clientId2, transactionId, 1);

    // Client1 ACKs after 500ms
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    powerManagerImpl->PowerModePreChangeComplete(clientId1, transactionId);

    // Client2 ACKs after another 500ms
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    powerManagerImpl->PowerModePreChangeComplete(clientId2, transactionId);

    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    auto endTime = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();

    // Should complete in ~1.5s (not 4s)
    EXPECT_LT(duration, 2500);
    EXPECT_GT(duration, 1000);

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;
    powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    powerManagerImpl->RemovePowerModePreChangeClient(clientId1);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId2);
    powerManagerImpl->Unregister(&(*prechangeEvent));
}

TEST_F(TestPowerManager, DelayRecalculation_AllTimeout)
{
    // Scenario: All clients set delays but none ACK
    // Should timeout at the longest delay
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(::testing::AtLeast(1))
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

    int keyCode = 0;
    uint32_t clientId1 = 0, clientId2 = 0, clientId3 = 0;
    
    powerManagerImpl->AddPowerModePreChangeClient("client1", clientId1);
    powerManagerImpl->AddPowerModePreChangeClient("client2", clientId2);
    powerManagerImpl->AddPowerModePreChangeClient("client3", clientId3);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    powerManagerImpl->Register(&(*prechangeEvent));

    WaitGroup wg;
    wg.Add(1);
    int transactionId = 0;

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                transactionId = txnId;
                wg.Done();
            }));

    auto startTime = std::chrono::steady_clock::now();
    powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    wg.Wait();

    // Set delays
    powerManagerImpl->DelayPowerModeChangeBy(clientId1, transactionId, 1);
    powerManagerImpl->DelayPowerModeChangeBy(clientId2, transactionId, 2);
    powerManagerImpl->DelayPowerModeChangeBy(clientId3, transactionId, 3);

    // No clients ACK - wait for timeout
    std::this_thread::sleep_for(std::chrono::milliseconds(3500));

    auto endTime = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();

    // Should timeout at ~3s (longest delay)
    EXPECT_LT(duration, 4000);
    EXPECT_GT(duration, 2500);

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;
    powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    powerManagerImpl->RemovePowerModePreChangeClient(clientId1);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId2);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId3);
    powerManagerImpl->Unregister(&(*prechangeEvent));
}

TEST_F(TestPowerManager, DelayRecalculation_ShortestDelayAcksLast)
{
    // Scenario: Client with shortest delay ACKs last
    // Client1: 5s, Client2: 3s, Client3: 2s
    // Client1 and Client2 ACK first, Client3 (2s) ACKs last
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(::testing::AtLeast(1))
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

    int keyCode = 0;
    uint32_t clientId1 = 0, clientId2 = 0, clientId3 = 0;
    
    powerManagerImpl->AddPowerModePreChangeClient("client1", clientId1);
    powerManagerImpl->AddPowerModePreChangeClient("client2", clientId2);
    powerManagerImpl->AddPowerModePreChangeClient("client3", clientId3);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    powerManagerImpl->Register(&(*prechangeEvent));

    WaitGroup prechangeWg;
    WaitGroup wakeupWg;
    prechangeWg.Add(1);
    wakeupWg.Add(1);
    int transactionId = 0;

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .Times(2)
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                transactionId = txnId;
                prechangeWg.Done();
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                wakeupWg.Done();
            }));

    auto startTime = std::chrono::steady_clock::now();
    powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    prechangeWg.Wait();

    // Set delays
    powerManagerImpl->DelayPowerModeChangeBy(clientId1, transactionId, 5);
    powerManagerImpl->DelayPowerModeChangeBy(clientId2, transactionId, 3);
    powerManagerImpl->DelayPowerModeChangeBy(clientId3, transactionId, 2);

    // Client1 (5s) ACKs after 500ms
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    powerManagerImpl->PowerModePreChangeComplete(clientId1, transactionId);

    // Client2 (3s) ACKs after another 500ms
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    powerManagerImpl->PowerModePreChangeComplete(clientId2, transactionId);

    // Client3 (2s shortest) ACKs last after another 500ms
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    powerManagerImpl->PowerModePreChangeComplete(clientId3, transactionId);

    wakeupWg.Wait();

    auto endTime = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();

    // Should complete in ~2.5s (not 5s)
    EXPECT_LT(duration, 3500);
    EXPECT_GT(duration, 1500);

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;
    powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);

    powerManagerImpl->RemovePowerModePreChangeClient(clientId1);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId2);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId3);
    powerManagerImpl->Unregister(&(*prechangeEvent));
}

TEST_F(TestPowerManager, DelayRecalculation_RescheduleBeforeSchedule)
{
    auto controller = std::make_shared<AckController>(PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
    const int controllerTransactionId = controller->TransactionId();
    controller->AckAwait(1);

    EXPECT_EQ(controller->Reschedule(1, controllerTransactionId, 200), Core::ERROR_NONE);

    WaitGroup timeoutWg;
    timeoutWg.Add();
    const auto startTime = std::chrono::steady_clock::now();
    controller->Schedule(50, [&](const bool isTimedout, const bool isRevoked) {
        EXPECT_TRUE(isTimedout);
        EXPECT_FALSE(isRevoked);
        timeoutWg.Done();
    });
    timeoutWg.Wait();

    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - startTime).count();
    EXPECT_GE(elapsed, 100);

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(::testing::AtLeast(1))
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

    int keyCode = 0;
    uint32_t clientId1 = 0, clientId2 = 0;
    
    powerManagerImpl->AddPowerModePreChangeClient("client1", clientId1);
    powerManagerImpl->AddPowerModePreChangeClient("client2", clientId2);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    powerManagerImpl->Register(&(*prechangeEvent));

    WaitGroup wg;
    wg.Add(1);
    int transactionId = 0;

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                transactionId = txnId;
                wg.Done();
            }));

    auto powerManagerStartTime = std::chrono::steady_clock::now();
    powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    wg.Wait();

    // Validate the RPC path after the asynchronous pre-change notification.
    powerManagerImpl->DelayPowerModeChangeBy(clientId1, transactionId, 3);
    
    // Both clients ACK immediately
    powerManagerImpl->PowerModePreChangeComplete(clientId1, transactionId);
    powerManagerImpl->PowerModePreChangeComplete(clientId2, transactionId);

    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    auto endTime = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - powerManagerStartTime).count();

    // Should complete quickly since both ACKed
    EXPECT_LT(duration, 1500);

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;
    powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    powerManagerImpl->RemovePowerModePreChangeClient(clientId1);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId2);
    powerManagerImpl->Unregister(&(*prechangeEvent));
}

TEST_F(TestPowerManager, DelayRecalculation_TimerAlreadyExpired)
{
    // Scenario: Client tries to reschedule after timer has expired
    // Should return ERROR_ILLEGAL_STATE
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(::testing::AtLeast(1))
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

    int keyCode = 0;
    uint32_t clientId1 = 0;
    
    powerManagerImpl->AddPowerModePreChangeClient("client1", clientId1);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    powerManagerImpl->Register(&(*prechangeEvent));

    WaitGroup wg;
    wg.Add(1);
    int transactionId = 0;

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .Times(1)
        .WillRepeatedly(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                transactionId = txnId;
                wg.Done();
            }));

    auto startTime = std::chrono::steady_clock::now();
    powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    wg.Wait();

    // Wait for timer to expire (default 1s)
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));

    // Try to reschedule after timer expired - should fail
    auto status = powerManagerImpl->DelayPowerModeChangeBy(clientId1, transactionId, 5);
    EXPECT_EQ(status, Core::ERROR_ILLEGAL_STATE);

    auto endTime = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();

    // Should have timed out at ~1s
    EXPECT_LT(duration, 2000);
    EXPECT_GT(duration, 1000);

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;
    powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    powerManagerImpl->RemovePowerModePreChangeClient(clientId1);
    powerManagerImpl->Unregister(&(*prechangeEvent));
}

TEST_F(TestPowerManager, DelayRecalculation_ExpiredClientsRemoved)
{
    // Scenario: Some clients' expiry times pass, they should be removed automatically
    // Client1: 1s, Client2: 3s, Client3: 5s
    // After 2s, Client1 expires and should be removed during recalculation
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(::testing::AtLeast(1))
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

    int keyCode = 0;
    uint32_t clientId1 = 0, clientId2 = 0, clientId3 = 0;
    
    powerManagerImpl->AddPowerModePreChangeClient("client1", clientId1);
    powerManagerImpl->AddPowerModePreChangeClient("client2", clientId2);
    powerManagerImpl->AddPowerModePreChangeClient("client3", clientId3);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    powerManagerImpl->Register(&(*prechangeEvent));

    WaitGroup wg;
    wg.Add(1);
    int transactionId = 0;

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                transactionId = txnId;
                wg.Done();
            }));

    auto startTime = std::chrono::steady_clock::now();
    powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    wg.Wait();

    // Set delays
    powerManagerImpl->DelayPowerModeChangeBy(clientId1, transactionId, 1);
    powerManagerImpl->DelayPowerModeChangeBy(clientId2, transactionId, 3);
    powerManagerImpl->DelayPowerModeChangeBy(clientId3, transactionId, 5);

    // Wait 1.5s - Client1 should expire
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));

    // Client3 ACKs - this triggers recalculation which should remove expired Client1
    powerManagerImpl->PowerModePreChangeComplete(clientId3, transactionId);

    // Wait for Client2's timeout
    std::this_thread::sleep_for(std::chrono::milliseconds(2000));

    auto endTime = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();

    // Should timeout at ~3.5s (Client2's expiry)
    EXPECT_LT(duration, 4500);
    EXPECT_GT(duration, 3000);

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;
    powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    powerManagerImpl->RemovePowerModePreChangeClient(clientId1);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId2);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId3);
    powerManagerImpl->Unregister(&(*prechangeEvent));
}

TEST_F(TestPowerManager, DelayRecalculation_RescheduleWithinRemainingTimeout)
{
    // Scenario: Client reschedules to a time within current remaining timeout
    // Initial: 5s timeout, after 1s client reschedules to 2s (which is < 4s remaining)
    // Should not extend timeout
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(::testing::AtLeast(1))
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

    int keyCode = 0;
    uint32_t clientId1 = 0, clientId2 = 0;
    
    powerManagerImpl->AddPowerModePreChangeClient("client1", clientId1);
    powerManagerImpl->AddPowerModePreChangeClient("client2", clientId2);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    powerManagerImpl->Register(&(*prechangeEvent));

    WaitGroup wg;
    wg.Add(1);
    int transactionId = 0;

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                transactionId = txnId;
                wg.Done();
            }));

    auto startTime = std::chrono::steady_clock::now();
    powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    wg.Wait();

    // Client1 requests 5s delay
    powerManagerImpl->DelayPowerModeChangeBy(clientId1, transactionId, 5);

    // Wait 1s
    std::this_thread::sleep_for(std::chrono::milliseconds(1000));

    // Client2 reschedules to 2s (which is < 4s remaining) - should not extend
    powerManagerImpl->DelayPowerModeChangeBy(clientId2, transactionId, 2);

    // Both clients ACK
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    powerManagerImpl->PowerModePreChangeComplete(clientId1, transactionId);
    powerManagerImpl->PowerModePreChangeComplete(clientId2, transactionId);

    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    auto endTime = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();

    // Should complete at ~2s (not 5s)
    EXPECT_LT(duration, 3000);
    EXPECT_GT(duration, 1500);

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;
    powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    powerManagerImpl->RemovePowerModePreChangeClient(clientId1);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId2);
    powerManagerImpl->Unregister(&(*prechangeEvent));
}

TEST_F(TestPowerManager, DelayRecalculation_ConcurrentReschedules)
{
    // Scenario: Multiple clients reschedule concurrently (thread safety test)
    // All reschedules should be handled correctly with mutex protection
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(::testing::AtLeast(1))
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

    int keyCode = 0;
    uint32_t clientId1 = 0, clientId2 = 0, clientId3 = 0;
    
    powerManagerImpl->AddPowerModePreChangeClient("client1", clientId1);
    powerManagerImpl->AddPowerModePreChangeClient("client2", clientId2);
    powerManagerImpl->AddPowerModePreChangeClient("client3", clientId3);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    powerManagerImpl->Register(&(*prechangeEvent));

    WaitGroup wg;
    wg.Add(1);
    int transactionId = 0;

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                transactionId = txnId;
                wg.Done();
            }));

    auto startTime = std::chrono::steady_clock::now();
    powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    wg.Wait();

    // Simulate concurrent reschedules from different threads
    std::thread t1([&]() {
        powerManagerImpl->DelayPowerModeChangeBy(clientId1, transactionId, 2);
    });
    std::thread t2([&]() {
        powerManagerImpl->DelayPowerModeChangeBy(clientId2, transactionId, 3);
    });
    std::thread t3([&]() {
        powerManagerImpl->DelayPowerModeChangeBy(clientId3, transactionId, 4);
    });

    t1.join();
    t2.join();
    t3.join();

    // All clients ACK
    powerManagerImpl->PowerModePreChangeComplete(clientId1, transactionId);
    powerManagerImpl->PowerModePreChangeComplete(clientId2, transactionId);
    powerManagerImpl->PowerModePreChangeComplete(clientId3, transactionId);

    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    auto endTime = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();

    // Should complete quickly since all ACKed
    EXPECT_LT(duration, 2000);

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;
    powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    powerManagerImpl->RemovePowerModePreChangeClient(clientId1);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId2);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId3);
    powerManagerImpl->Unregister(&(*prechangeEvent));
}

TEST_F(TestPowerManager, DelayRecalculation_DoubleAck)
{
    // Scenario: Client ACKs twice - second ACK should return ERROR_INVALID_PARAMETER
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(::testing::AtLeast(1))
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

    int keyCode = 0;
    uint32_t clientId1 = 0, clientId2 = 0;
    
    powerManagerImpl->AddPowerModePreChangeClient("client1", clientId1);
    powerManagerImpl->AddPowerModePreChangeClient("client2", clientId2);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    powerManagerImpl->Register(&(*prechangeEvent));

    WaitGroup wg;
    wg.Add(1);
    int transactionId = 0;

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                transactionId = txnId;
                wg.Done();
            }));

    powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    wg.Wait();

    // Client1 ACKs
    auto status = powerManagerImpl->PowerModePreChangeComplete(clientId1, transactionId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    // Client1 tries to ACK again - should fail
    status = powerManagerImpl->PowerModePreChangeComplete(clientId1, transactionId);
    EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

    // Client2 ACKs normally
    status = powerManagerImpl->PowerModePreChangeComplete(clientId2, transactionId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;
    powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    powerManagerImpl->RemovePowerModePreChangeClient(clientId1);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId2);
    powerManagerImpl->Unregister(&(*prechangeEvent));
}

TEST_F(TestPowerManager, DelayRecalculation_InvalidTransactionId)
{
    // Scenario: Client uses wrong transaction ID - should return ERROR_INVALID_PARAMETER
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(::testing::AtLeast(1))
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

    int keyCode = 0;
    uint32_t clientId = 0;
    
    powerManagerImpl->AddPowerModePreChangeClient("client1", clientId);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    powerManagerImpl->Register(&(*prechangeEvent));

    WaitGroup wg;
    wg.Add(1);
    int transactionId = 0;

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .Times(1)
        .WillRepeatedly(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                transactionId = txnId;
                wg.Done();
            }));

    powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    wg.Wait();

    // Try to reschedule with wrong transaction ID
    auto status = powerManagerImpl->DelayPowerModeChangeBy(clientId, transactionId + 999, 5);
    EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

    // Try to ACK with wrong transaction ID
    status = powerManagerImpl->PowerModePreChangeComplete(clientId, transactionId + 999);
    EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

    // ACK with correct transaction ID
    status = powerManagerImpl->PowerModePreChangeComplete(clientId, transactionId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;
    powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    powerManagerImpl->RemovePowerModePreChangeClient(clientId);
    powerManagerImpl->Unregister(&(*prechangeEvent));
}

TEST_F(TestPowerManager, DelayRecalculation_InvalidClientId)
{
    // Scenario: Use non-existent client ID - should return ERROR_INVALID_PARAMETER
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(::testing::AtLeast(1))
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

    int keyCode = 0;
    uint32_t clientId = 0;
    
    powerManagerImpl->AddPowerModePreChangeClient("client1", clientId);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    powerManagerImpl->Register(&(*prechangeEvent));

    WaitGroup wg;
    wg.Add(1);
    int transactionId = 0;

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .Times(1)
        .WillRepeatedly(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                transactionId = txnId;
                wg.Done();
            }));

    powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    wg.Wait();

    // Try to reschedule with invalid client ID
    auto status = powerManagerImpl->DelayPowerModeChangeBy(clientId + 999, transactionId, 5);
    EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

    // Try to ACK with invalid client ID
    status = powerManagerImpl->PowerModePreChangeComplete(clientId + 999, transactionId);
    EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

    // ACK with correct client ID
    status = powerManagerImpl->PowerModePreChangeComplete(clientId, transactionId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;
    powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    powerManagerImpl->RemovePowerModePreChangeClient(clientId);
    powerManagerImpl->Unregister(&(*prechangeEvent));
}

TEST_F(TestPowerManager, DelayRecalculation_ZeroOrNegativeDelay)
{
    // Scenario: Client requests 0 or negative delay - should be rejected with ERROR_INVALID_PARAMETER
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(::testing::AtLeast(1))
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

    int keyCode = 0;
    uint32_t clientId = 0;
    
    powerManagerImpl->AddPowerModePreChangeClient("client1", clientId);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    powerManagerImpl->Register(&(*prechangeEvent));

    WaitGroup wg;
    wg.Add(1);
    int transactionId = 0;

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .Times(1)
        .WillRepeatedly(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                transactionId = txnId;
                wg.Done();
            }));

    powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    wg.Wait();

    // Request 0 second delay - should be rejected
    auto status = powerManagerImpl->DelayPowerModeChangeBy(clientId, transactionId, 0);
    EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

    // Request negative delay - should be rejected
    status = powerManagerImpl->DelayPowerModeChangeBy(clientId, transactionId, -5);
    EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

    // Request valid delay - should be accepted
    status = powerManagerImpl->DelayPowerModeChangeBy(clientId, transactionId, 1);
    EXPECT_EQ(status, Core::ERROR_NONE);

    // ACK normally
    status = powerManagerImpl->PowerModePreChangeComplete(clientId, transactionId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;
    powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    powerManagerImpl->RemovePowerModePreChangeClient(clientId);
    powerManagerImpl->Unregister(&(*prechangeEvent));
}

TEST_F(TestPowerManager, DelayRecalculation_VeryLargeDelay)
{
    // Scenario: Client requests very large delay (100s) but ACKs early
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(::testing::AtLeast(1))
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

    int keyCode = 0;
    uint32_t clientId = 0;
    
    powerManagerImpl->AddPowerModePreChangeClient("client1", clientId);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    powerManagerImpl->Register(&(*prechangeEvent));

    WaitGroup wg;
    wg.Add(1);
    int transactionId = 0;

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .Times(1)
        .WillRepeatedly(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                transactionId = txnId;
                wg.Done();
            }));

    auto startTime = std::chrono::steady_clock::now();
    powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    wg.Wait();

    // Request very large delay (100s)
    auto status = powerManagerImpl->DelayPowerModeChangeBy(clientId, transactionId, 100);
    EXPECT_EQ(status, Core::ERROR_NONE);

    // ACK after 1 second
    std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    status = powerManagerImpl->PowerModePreChangeComplete(clientId, transactionId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    auto endTime = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();

    // Should complete in ~1.5s, not 100s
    EXPECT_LT(duration, 3000);
    EXPECT_GT(duration, 1000);

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;
    powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    powerManagerImpl->RemovePowerModePreChangeClient(clientId);
    powerManagerImpl->Unregister(&(*prechangeEvent));
}

TEST_F(TestPowerManager, DelayRecalculation_AckWithoutDelay)
{
    // Scenario: Client ACKs without calling DelayPowerModeChangeBy
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(::testing::AtLeast(1))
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

    int keyCode = 0;
    uint32_t clientId1 = 0, clientId2 = 0;
    
    powerManagerImpl->AddPowerModePreChangeClient("client1", clientId1);
    powerManagerImpl->AddPowerModePreChangeClient("client2", clientId2);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    powerManagerImpl->Register(&(*prechangeEvent));

    WaitGroup wg;
    wg.Add(1);
    int transactionId = 0;

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                transactionId = txnId;
                wg.Done();
            }));

    auto startTime = std::chrono::steady_clock::now();
    powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    wg.Wait();

    // Client1 sets delay
    powerManagerImpl->DelayPowerModeChangeBy(clientId1, transactionId, 3);

    // Client2 ACKs immediately without setting delay
    auto status = powerManagerImpl->PowerModePreChangeComplete(clientId2, transactionId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    // Client1 ACKs
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    status = powerManagerImpl->PowerModePreChangeComplete(clientId1, transactionId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    auto endTime = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();

    // Should complete in ~1s, not 3s
    EXPECT_LT(duration, 2000);

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;
    powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    powerManagerImpl->RemovePowerModePreChangeClient(clientId1);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId2);
    powerManagerImpl->Unregister(&(*prechangeEvent));
}

TEST_F(TestPowerManager, DelayRecalculation_RescheduleAfterAck)
{
    // Scenario: Client tries to reschedule after ACK - should return ERROR_INVALID_PARAMETER
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .Times(::testing::AtLeast(1))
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

    int keyCode = 0;
    uint32_t clientId1 = 0, clientId2 = 0;
    
    powerManagerImpl->AddPowerModePreChangeClient("client1", clientId1);
    powerManagerImpl->AddPowerModePreChangeClient("client2", clientId2);

    Core::ProxyType<PowerModePreChangeEvent> prechangeEvent = Core::ProxyType<PowerModePreChangeEvent>::Create();
    powerManagerImpl->Register(&(*prechangeEvent));

    WaitGroup wg;
    wg.Add(1);
    int transactionId = 0;

    EXPECT_CALL(*prechangeEvent, OnPowerModePreChange(::testing::_, ::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int txnId, const int stateChangeAfter) {
                transactionId = txnId;
                wg.Done();
            }));

    powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    wg.Wait();

    // Client1 sets delay and ACKs
    powerManagerImpl->DelayPowerModeChangeBy(clientId1, transactionId, 5);
    auto status = powerManagerImpl->PowerModePreChangeComplete(clientId1, transactionId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    // Client1 tries to reschedule after ACK - should fail
    status = powerManagerImpl->DelayPowerModeChangeBy(clientId1, transactionId, 10);
    EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);

    // Client2 ACKs normally
    status = powerManagerImpl->PowerModePreChangeComplete(clientId2, transactionId);
    EXPECT_EQ(status, Core::ERROR_NONE);

    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;
    powerManagerImpl->GetPowerState(currentState, prevState);
    EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);

    powerManagerImpl->RemovePowerModePreChangeClient(clientId1);
    powerManagerImpl->RemovePowerModePreChangeClient(clientId2);
    powerManagerImpl->Unregister(&(*prechangeEvent));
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
    printf("[TEST] DeepSleepUserWakeup: Test started\n");
    
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                printf("[TEST] PLAT_API_SetPowerState called with state: DEEP_SLEEP\n");
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
                return PWRMGR_SUCCESS;
            }))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                printf("[TEST] PLAT_API_SetPowerState called with state: LIGHT_SLEEP\n");
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    WaitGroup wg;
    wg.Add();
    Core::ProxyType<PowerModeChangedEvent> modeChanged = Core::ProxyType<PowerModeChangedEvent>::Create();
    EXPECT_CALL(*modeChanged, OnPowerModeChanged(::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState) {
                printf("[TEST] OnPowerModeChanged #1: prevState=%d, newState=%d (DEEP_SLEEP)\n", (int)prevState, (int)newState);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState prevState, const PowerState newState) {
                printf("[TEST] OnPowerModeChanged #2: prevState=%d, newState=%d (LIGHT_SLEEP) - calling wg.Done()\n", (int)prevState, (int)newState);
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                wg.Done();
                printf("[TEST] wg.Done() completed\n");
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_SetDeepSleep(::testing::_, ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](uint32_t deep_sleep_timeout, bool* isGPIOWakeup, bool networkStandby) {
                printf("[TEST] PLAT_DS_SetDeepSleep called: timeout=%u, networkStandby=%d\n", deep_sleep_timeout, networkStandby);
                EXPECT_EQ(deep_sleep_timeout, 10U);
                EXPECT_TRUE(nullptr != isGPIOWakeup);
                EXPECT_EQ(networkStandby, false);
                // Simulate user triggered wakeup
                *isGPIOWakeup = true;
                printf("[TEST] PLAT_DS_SetDeepSleep: Sleeping for %u seconds to simulate deep sleep...\n", deep_sleep_timeout / 2);
                std::this_thread::sleep_for(std::chrono::seconds(deep_sleep_timeout / 2));
                printf("[TEST] PLAT_DS_SetDeepSleep: Sleep completed, returning with isGPIOWakeup=true\n");
                return DEEPSLEEPMGR_SUCCESS;
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_GetLastWakeupReason(::testing::_))
        .WillOnce(::testing::Invoke(
            [](DeepSleep_WakeupReason_t* wakeupReason) {
                printf("[TEST] PLAT_DS_GetLastWakeupReason called\n");
                *wakeupReason = DEEPSLEEP_WAKEUPREASON_GPIO;
                return DEEPSLEEPMGR_SUCCESS;
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_DeepSleepWakeup())
        .WillOnce(testing::Return(DEEPSLEEPMGR_SUCCESS));

    printf("[TEST] Registering mode changed notification\n");
    uint32_t status = powerManagerImpl->Register(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    printf("[TEST] Setting deep sleep timer to 10 seconds\n");
    status = powerManagerImpl->SetDeepSleepTimer(10);
    EXPECT_EQ(status, Core::ERROR_NONE);

    printf("[TEST] Calling SetPowerState(DEEP_SLEEP)\n");
    int keyCode = 0;
    status      = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);
    printf("[TEST] SetPowerState returned successfully\n");

    PowerState newState  = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;

    printf("[TEST] Getting current power state\n");
    status = powerManagerImpl->GetPowerState(newState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
    printf("[TEST] Current state confirmed as DEEP_SLEEP\n");

    printf("[TEST] Waiting for wakeup event (wg.Wait())...\n");
    wg.Wait();
    printf("[TEST] wg.Wait() completed - wakeup event received!\n");

    printf("[TEST] Getting last wakeup reason\n");
    WakeupReason wakeupReason = WakeupReason::WAKEUP_REASON_UNKNOWN;
    status                    = powerManagerImpl->GetLastWakeupReason(wakeupReason);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(wakeupReason, WakeupReason::WAKEUP_REASON_GPIO);
    printf("[TEST] Wakeup reason confirmed as GPIO\n");

    printf("[TEST] Unregistering mode changed notification\n");
    status = powerManagerImpl->Unregister(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);
    
    printf("[TEST] DeepSleepUserWakeup: Test completed successfully\n");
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
    EXPECT_CALL(*modeChanged, OnPowerModeChanged(::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState prevState, const PowerState newState) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState prevState, const PowerState newState) {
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
                EXPECT_EQ(stateChangeAfter, 0);

                // trigger new state change now
                wg.Done();

                // simulate a small delay (for new state change i,e ON)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));

                // valid PowerModePreChangeComplete
                auto status = powerManagerImpl->PowerModePreChangeComplete(clientId, transactionId);
                EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState currentState, const PowerState newState, const int transactionId, const int stateChangeAfter) {
                EXPECT_EQ(currentState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                EXPECT_EQ(newState, PowerState::POWER_STATE_ON);
                EXPECT_EQ(stateChangeAfter, 1);

                // ON transitions skip ack await list, so PowerModePreChangeComplete returns ERROR_INVALID_PARAMETER
                auto status = powerManagerImpl->PowerModePreChangeComplete(clientId, transactionId);
                EXPECT_EQ(status, Core::ERROR_INVALID_PARAMETER);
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

TEST_F(TestPowerManager, DeepSleepTimerWakeup)
{
    printf("[TEST] DeepSleepTimerWakeup: Test started\n");
    
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                printf("[TEST] PLAT_API_SetPowerState #1: DEEP_SLEEP\n");
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
                return PWRMGR_SUCCESS;
            }))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                printf("[TEST] PLAT_API_SetPowerState #2: LIGHT_SLEEP\n");
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    WaitGroup wg;
    wg.Add();
    Core::ProxyType<PowerModeChangedEvent> modeChanged = Core::ProxyType<PowerModeChangedEvent>::Create();
    EXPECT_CALL(*modeChanged, OnPowerModeChanged(::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState) {
                printf("[TEST] OnPowerModeChanged #1: newState=DEEP_SLEEP\n");
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState prevState, const PowerState newState) {
                printf("[TEST] OnPowerModeChanged #2: DEEP_SLEEP->LIGHT_SLEEP, calling wg.Done()\n");
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                wg.Done();
                printf("[TEST] wg.Done() completed\n");
            }));

    Core::ProxyType<DeepSleepWakeupEvent> deepSleepTimeout = Core::ProxyType<DeepSleepWakeupEvent>::Create();
    EXPECT_CALL(*deepSleepTimeout, OnDeepSleepTimeout(::testing::_))
        .WillOnce(::testing::Invoke(
            [](const int timeout) {
                printf("[TEST] OnDeepSleepTimeout called with timeout=%d\n", timeout);
                EXPECT_EQ(timeout, 10);
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_SetDeepSleep(::testing::_,  ::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](uint32_t deep_sleep_timeout, bool* isGPIOWakeup, bool networkStandby) {
                printf("[TEST] PLAT_DS_SetDeepSleep: Sleeping for %u seconds...\n", deep_sleep_timeout);
                EXPECT_EQ(deep_sleep_timeout, 10U);
                EXPECT_TRUE(nullptr != isGPIOWakeup);
                EXPECT_EQ(networkStandby, false);
                // Simulate timer wakeup
                *isGPIOWakeup = false;
                std::this_thread::sleep_for(std::chrono::seconds(deep_sleep_timeout));
                printf("[TEST] PLAT_DS_SetDeepSleep: Sleep completed, returning\n");
                return DEEPSLEEPMGR_SUCCESS;
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_GetLastWakeupReason(::testing::_))
        .WillRepeatedly(::testing::Invoke(
            [](DeepSleep_WakeupReason_t* wakeupReason) {
                printf("[TEST] PLAT_DS_GetLastWakeupReason called\n");
                *wakeupReason = DEEPSLEEP_WAKEUPREASON_TIMER;
                return DEEPSLEEPMGR_SUCCESS;
            }));

    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_DeepSleepWakeup())
        .WillOnce(testing::Return(DEEPSLEEPMGR_SUCCESS));

    printf("[TEST] Registering notifications\n");
    uint32_t status = powerManagerImpl->Register(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Register(&(*deepSleepTimeout));
    EXPECT_EQ(status, Core::ERROR_NONE);

    printf("[TEST] Setting deep sleep timer to 10 seconds\n");
    status = powerManagerImpl->SetDeepSleepTimer(10);
    EXPECT_EQ(status, Core::ERROR_NONE);

    printf("[TEST] Calling SetPowerState(DEEP_SLEEP)\n");
    int keyCode = 0;
    status      = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);

    PowerState newState  = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;

    printf("[TEST] Getting current power state\n");
    status = powerManagerImpl->GetPowerState(newState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
    printf("[TEST] Current state confirmed as DEEP_SLEEP\n");

    printf("[TEST] Waiting for timer wakeup event (wg.Wait())... This will take ~10 seconds\n");
    wg.Wait();
    printf("[TEST] wg.Wait() completed - timer wakeup event received!\n");

    WakeupReason wakeupReason = WakeupReason::WAKEUP_REASON_UNKNOWN;
    status                    = powerManagerImpl->GetLastWakeupReason(wakeupReason);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(wakeupReason, WakeupReason::WAKEUP_REASON_TIMER);

    status = powerManagerImpl->Unregister(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    status = powerManagerImpl->Unregister(&(*deepSleepTimeout));
    EXPECT_EQ(status, Core::ERROR_NONE);
}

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
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    WaitGroup wg;
    wg.Add();
    Core::ProxyType<PowerModeChangedEvent> modeChanged = Core::ProxyType<PowerModeChangedEvent>::Create();
    EXPECT_CALL(*modeChanged, OnPowerModeChanged(::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState prevState, const PowerState newState) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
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
    EXPECT_CALL(*modeChanged, OnPowerModeChanged(::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [&wg1](const PowerState prevState, const PowerState newState) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                wg1.Done();
            }))
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [&wg2](const PowerState prevState, const PowerState newState) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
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
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    Core::ProxyType<PowerModeChangedEvent> modeChanged = Core::ProxyType<PowerModeChangedEvent>::Create();
    EXPECT_CALL(*modeChanged, OnPowerModeChanged(::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState) {
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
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
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    WaitGroup wg;
    wg.Add();
    Core::ProxyType<PowerModeChangedEvent> modeChanged = Core::ProxyType<PowerModeChangedEvent>::Create();
    EXPECT_CALL(*modeChanged, OnPowerModeChanged(::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState) {
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState prevState, const PowerState newState) {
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

TEST_F(TestPowerManager, DeepSleepFailure)
{
    printf("[TEST] DeepSleepFailure: Test started\n");
    
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_API_SetPowerState(::testing::_))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                printf("[TEST] PLAT_API_SetPowerState called with state: DEEP_SLEEP\n");
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_DEEP_SLEEP);
                return PWRMGR_SUCCESS;
            }))
        .WillOnce(::testing::Invoke(
            [](PWRMgr_PowerState_t powerState) {
                printf("[TEST] PLAT_API_SetPowerState called with state: LIGHT_SLEEP\n");
                EXPECT_EQ(powerState, PWRMGR_POWERSTATE_STANDBY_LIGHT_SLEEP);
                return PWRMGR_SUCCESS;
            }));

    WaitGroup wg;
    wg.Add();
    Core::ProxyType<PowerModeChangedEvent> modeChanged = Core::ProxyType<PowerModeChangedEvent>::Create();
    EXPECT_CALL(*modeChanged, OnPowerModeChanged(::testing::_, ::testing::_))
        .WillOnce(::testing::Invoke(
            [](const PowerState prevState, const PowerState newState) {
                printf("[TEST] OnPowerModeChanged #1: prevState=%d, newState=%d (DEEP_SLEEP)\n", (int)prevState, (int)newState);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
            }))
        .WillOnce(::testing::Invoke(
            [&](const PowerState prevState, const PowerState newState) {
                printf("[TEST] OnPowerModeChanged #2: prevState=%d, newState=%d (LIGHT_SLEEP) - calling wg.Done()\n", (int)prevState, (int)newState);
                EXPECT_EQ(prevState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
                EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_LIGHT_SLEEP);
                wg.Done();
                printf("[TEST] wg.Done() completed\n");
            }));

    int callCount = 0;
    EXPECT_CALL(*p_powerManagerHalMock, PLAT_DS_SetDeepSleep(::testing::_, ::testing::_, ::testing::_))
        .Times(5)
        .WillRepeatedly(::testing::Invoke(
            [&callCount](uint32_t deep_sleep_timeout, bool* isGPIOWakeup, bool networkStandby) {
                callCount++;
                printf("[TEST] PLAT_DS_SetDeepSleep call #%d: timeout=%u, returning FAILURE\n", callCount, deep_sleep_timeout);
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

    printf("[TEST] Registering mode changed notification\n");
    uint32_t status = powerManagerImpl->Register(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);

    printf("[TEST] Setting deep sleep timer to 10 seconds\n");
    status = powerManagerImpl->SetDeepSleepTimer(10);
    EXPECT_EQ(status, Core::ERROR_NONE);

    printf("[TEST] Calling SetPowerState(DEEP_SLEEP)\n");
    int keyCode = 0;
    status      = powerManagerImpl->SetPowerState(keyCode, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP, "l1-test");
    EXPECT_EQ(status, Core::ERROR_NONE);
    printf("[TEST] SetPowerState returned successfully\n");

    PowerState newState  = PowerState::POWER_STATE_UNKNOWN;
    PowerState prevState = PowerState::POWER_STATE_UNKNOWN;

    printf("[TEST] Getting current power state\n");
    status = powerManagerImpl->GetPowerState(newState, prevState);
    EXPECT_EQ(status, Core::ERROR_NONE);
    EXPECT_EQ(newState, PowerState::POWER_STATE_STANDBY_DEEP_SLEEP);
    printf("[TEST] Current state confirmed as DEEP_SLEEP\n");

    printf("[TEST] Waiting for failure recovery event (wg.Wait())... This will take ~25 seconds due to retries\n");
    wg.Wait();
    printf("[TEST] wg.Wait() completed - failure recovery event received!\n");

    printf("[TEST] Unregistering mode changed notification\n");
    status = powerManagerImpl->Unregister(&(*modeChanged));
    EXPECT_EQ(status, Core::ERROR_NONE);
    
    printf("[TEST] DeepSleepFailure: Test completed successfully\n");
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

bool isSafeRebootArgument(const std::string& input);

// RDKEMW-24497: Reboot argument sanitization tests
TEST(PowerManagerSecurityTest, SanitizesRebootRequestor)
{
    // Test that requestor argument is sanitized
    // Valid characters: alphanumeric, space, hyphen, underscore, period
    EXPECT_TRUE(isSafeRebootArgument("Power Manager_1.0"));
}

TEST(PowerManagerSecurityTest, SanitizesRebootReasonCustom)
{
    // Test that reasonCustom argument is sanitized
    EXPECT_FALSE(isSafeRebootArgument("reason; reboot"));
}

TEST(PowerManagerSecurityTest, SanitizesRebootReasonOther)
{
    // Test that reasonOther argument is sanitized
    EXPECT_FALSE(isSafeRebootArgument("reason'quoted"));
}

TEST(PowerManagerSecurityTest, RejectsShellMetacharacters)
{
    // Test that shell metacharacters are rejected
    // Single quotes, semicolons, pipes, etc.
    EXPECT_FALSE(isSafeRebootArgument("$(command)"));
    EXPECT_FALSE(isSafeRebootArgument("reason|other"));
}

TEST(PowerManagerSecurityTest, AcceptsValidArguments)
{
    // Test that valid alphanumeric arguments are accepted
    EXPECT_TRUE(isSafeRebootArgument("requestor-1_reason.other"));
    EXPECT_TRUE(isSafeRebootArgument(""));
}
