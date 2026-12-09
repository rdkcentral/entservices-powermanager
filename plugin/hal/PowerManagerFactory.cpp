/*
 * If not stated otherwise in this file or this component's LICENSE file the
 * following copyright and licenses apply:
 *
 * Copyright 2026 RDK Management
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

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <memory>
#include <string>
#include <unordered_map>

#include <linux/android/binder.h>
#include <binder/IServiceManager.h>
#include <com/rdk/hal/deepsleep/IDeepSleep.h>
#include <com/rdk/hal/boot/IBoot.h>

#include "Module.h"
#include <core/Portability.h>

#include "PowerManagerFactory.h"
#include "ServiceManagerCheck.h"

#include "UtilsLogging.h"

#include "DeepSleepImpl.h"
#include "PowerImpl.h"

#include "DeepSleepAidlImpl.h"
#include "PowerAidlImpl.h"

using namespace com::rdk::hal::boot;
using namespace com::rdk::hal::deepsleep;

std::unordered_map<std::string, PowerManagerFactory::BackendType> PowerManagerFactory::mBackendType;
bool PowerManagerFactory::mServiceManagerAvailable = false;

bool PowerManagerFactory::isAidlServiceAvailable(const android::String16 &expectedServiceName)
{
    const std::string serviceName = android::String8(expectedServiceName).string();
    auto backendTypeIt = mBackendType.find(serviceName);
    if (backendTypeIt != mBackendType.end()) {
        return backendTypeIt->second == BackendType::AIDL;
    }

    bool statusSDB =  isServiceRunningSDB("servicemanager.service");
    bool statusShell =  isServiceRunningShell("servicemanager.service");

    if (!mServiceManagerAvailable) {
        mServiceManagerAvailable = statusSDB || statusShell;
    }

    LOGINFO("ServiceManagerCheck : statusSDB: %s, statusShell: %s, mServiceManagerAvailable: %s",
        statusSDB ? "true" : "false",
        statusShell ? "true" : "false",
        mServiceManagerAvailable ? "true" : "false");

    if (mServiceManagerAvailable) {
        backendTypeIt = mBackendType.emplace(serviceName, BackendType::UNKNOWN).first;
        const android::sp<android::IServiceManager> serviceManager = android::defaultServiceManager();
        const bool available = serviceManager != nullptr && serviceManager->checkService(expectedServiceName) != nullptr;
        backendTypeIt->second = available ? BackendType::AIDL : BackendType::LEGACY;
        return available;
    }
    return false;
}

std::shared_ptr<hal::deepsleep::IPlatform> PowerManagerFactory::CreateDeepSleepPlatform()
{
    // Use AIDL backend if both DeepSleep and Boot AIDL services are available,
    // otherwise fallback to RDKV backend
    if (PowerManagerFactory::isAidlServiceAvailable(android::String16(IDeepSleep::serviceName().c_str()))
        && PowerManagerFactory::isAidlServiceAvailable(android::String16(IBoot::serviceName().c_str()))) {
        LOGINFO("Using AIDL backend for DeepSleep HAL");
        return std::make_shared<DeepSleepAidlImpl>();
    }

    LOGINFO("Using RDKV backend for DeepSleep HAL");
    return std::make_shared<DeepSleepImpl>();
}

std::unique_ptr<hal::power::IPlatform> PowerManagerFactory::CreatePowerPlatform()
{
    if (PowerManagerFactory::isAidlServiceAvailable(android::String16(IDeepSleep::serviceName().c_str()))
        && PowerManagerFactory::isAidlServiceAvailable(android::String16(IBoot::serviceName().c_str()))) {
        LOGINFO("Using AIDL backend for Power HAL");
        return std::unique_ptr<PowerAidlImpl>(new PowerAidlImpl());
    }
    LOGINFO("Using RDKV backend for Power HAL");
    return std::unique_ptr<hal::power::IPlatform>(new PowerImpl());
}

