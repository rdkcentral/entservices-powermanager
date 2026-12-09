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
#pragma once

#include <memory>
#include <string>
#include <unordered_map>
#include <utils/String16.h>

#include "DeepSleep.h"
#include "Power.h"

class PowerManagerFactory {
public:
    static std::shared_ptr<hal::deepsleep::IPlatform> CreateDeepSleepPlatform();
    static std::unique_ptr<hal::power::IPlatform> CreatePowerPlatform();

private:
    enum class BackendType {
        UNKNOWN,
        LEGACY,
        AIDL
    };

    static std::unordered_map<std::string, BackendType> mBackendType;
    static bool mServiceManagerAvailable;
    static bool isAidlServiceAvailable(const android::String16 &expectedServiceName);
};
