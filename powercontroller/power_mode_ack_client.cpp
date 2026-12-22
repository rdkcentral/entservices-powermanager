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

#include "power_controller.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

namespace {

std::atomic<bool> g_stop(false);

struct Request {
    PowerController_PowerState_t currentState;
    PowerController_PowerState_t newState;
    int transactionId;
    int stateChangeAfter;
};

struct ClientContext {
    std::string name;
    int delaySeconds;
    int ackDelayMilliseconds;
    uint32_t clientId = 0;

    std::mutex mutex;
    std::condition_variable condition;
    std::deque<Request> requests;
    std::atomic<bool> stop{ false };
    std::thread worker;
};

const char* stateName(const PowerController_PowerState_t state)
{
    switch (state) {
    case POWER_STATE_OFF:
        return "OFF";
    case POWER_STATE_STANDBY:
        return "STANDBY";
    case POWER_STATE_ON:
        return "ON";
    case POWER_STATE_STANDBY_LIGHT_SLEEP:
        return "LIGHT_SLEEP";
    case POWER_STATE_STANDBY_DEEP_SLEEP:
        return "DEEP_SLEEP";
    default:
        return "UNKNOWN";
    }
}

void signalHandler(int)
{
    g_stop.store(true);
}

void onPowerModePreChange(const PowerController_PowerState_t currentState,
    const PowerController_PowerState_t newState,
    const int transactionId,
    const int stateChangeAfter,
    void* userdata)
{
    auto* context = static_cast<ClientContext*>(userdata);
    std::cout << "[" << context->name << "] PRE_CHANGE current=" << stateName(currentState)
              << " new=" << stateName(newState) << " transactionId=" << transactionId
              << " stateChangeAfter=" << stateChangeAfter << std::endl;

    {
        std::lock_guard<std::mutex> lock(context->mutex);
        context->requests.push_back({ currentState, newState, transactionId, stateChangeAfter });
    }
    context->condition.notify_one();
}

void workerMain(ClientContext* context)
{
    while (!context->stop.load()) {
        Request request;
        {
            std::unique_lock<std::mutex> lock(context->mutex);
            context->condition.wait(lock, [context]() {
                return context->stop.load() || !context->requests.empty();
            });

            if (context->stop.load() && context->requests.empty()) {
                break;
            }

            request = context->requests.front();
            context->requests.pop_front();
        }

        const uint32_t delayResult = PowerController_DelayPowerModeChangeBy(
            context->clientId, request.transactionId, context->delaySeconds);
        std::cout << "[" << context->name << "] DELAY clientId=" << context->clientId
                  << " transactionId=" << request.transactionId
                  << " delay=" << context->delaySeconds
                  << "s result=" << delayResult << std::endl;

        if (context->ackDelayMilliseconds > 0) {
            std::cout << "[" << context->name << "] Waiting " << context->ackDelayMilliseconds
                      << "ms before ACK" << std::endl;
            std::this_thread::sleep_for(std::chrono::milliseconds(context->ackDelayMilliseconds));
        }

        const uint32_t ackResult = PowerController_PowerModePreChangeComplete(
            context->clientId, request.transactionId);
        std::cout << "[" << context->name << "] ACK clientId=" << context->clientId
                  << " transactionId=" << request.transactionId
                  << " result=" << ackResult << std::endl;
    }
}

int parseInteger(const char* value, const char* name, const int minimum)
{
    char* end = nullptr;
    const long parsed = std::strtol(value, &end, 10);
    if ((end == value) || (*end != '\0') || (parsed < minimum)) {
        throw std::invalid_argument(std::string("invalid ") + name);
    }
    return static_cast<int>(parsed);
}

void printUsage(const char* executable)
{
    std::cerr << "Usage: " << executable
              << " <client-name> <delay-seconds> [ack-delay-ms]\n"
              << "Example: " << executable << " Client1 5 500\n";
}

} // namespace

int main(int argc, char* argv[])
{
    if (argc < 3 || argc > 4) {
        printUsage(argv[0]);
        return 2;
    }

    ClientContext context;
    try {
        context.name = argv[1];
        context.delaySeconds = parseInteger(argv[2], "delay-seconds", 1);
        context.ackDelayMilliseconds = (argc == 4) ? parseInteger(argv[3], "ack-delay-ms", 0) : 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << std::endl;
        printUsage(argv[0]);
        return 2;
    }

    std::signal(SIGINT, signalHandler);
    std::signal(SIGTERM, signalHandler);

    PowerController_Init();
    const uint32_t connectResult = PowerController_Connect();
    std::cout << "[" << context.name << "] CONNECT result=" << connectResult << std::endl;

    for (int attempt = 0; attempt < 50 && !PowerController_IsOperational(); ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    if (!PowerController_IsOperational()) {
        std::cerr << "PowerManager is not operational" << std::endl;
        PowerController_Term();
        return 1;
    }

    const uint32_t callbackResult = PowerController_RegisterPowerModePreChangeCallback(
        onPowerModePreChange, &context);
    std::cout << "[" << context.name << "] REGISTER_CALLBACK result=" << callbackResult << std::endl;
    if (callbackResult != POWER_CONTROLLER_ERROR_NONE) {
        PowerController_Term();
        return 1;
    }

    const uint32_t clientResult = PowerController_AddPowerModePreChangeClient(
        context.name.c_str(), &context.clientId);
    std::cout << "[" << context.name << "] REGISTER_CLIENT clientId=" << context.clientId
              << " result=" << clientResult << std::endl;
    if (clientResult != POWER_CONTROLLER_ERROR_NONE) {
        PowerController_UnRegisterPowerModePreChangeCallback(onPowerModePreChange);
        PowerController_Term();
        return 1;
    }

    context.worker = std::thread(workerMain, &context);
    std::cout << "[" << context.name << "] Ready. Trigger a PowerManager transition from another terminal."
              << " Press Ctrl+C to stop." << std::endl;

    while (!g_stop.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }

    context.stop.store(true);
    context.condition.notify_all();
    if (context.worker.joinable()) {
        context.worker.join();
    }

    const uint32_t removeResult = PowerController_RemovePowerModePreChangeClient(context.clientId);
    std::cout << "[" << context.name << "] REMOVE_CLIENT clientId=" << context.clientId
              << " result=" << removeResult << std::endl;
    const uint32_t unregisterResult = PowerController_UnRegisterPowerModePreChangeCallback(onPowerModePreChange);
    std::cout << "[" << context.name << "] UNREGISTER_CALLBACK result=" << unregisterResult << std::endl;
    PowerController_Disconnect();
    PowerController_Term();

    return 0;
}
