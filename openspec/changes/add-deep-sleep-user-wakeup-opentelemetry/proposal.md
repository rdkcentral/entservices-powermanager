# Add OpenTelemetry Span for DeepSleep User Wakeup

## Why

PowerManager currently records a telemetry event when a user interaction wakes the device from DEEP_SLEEP, but the wakeup path is not represented as an OpenTelemetry span. Recording a span will make the user-triggered wakeup and the resulting power-state transition visible to the OpenTelemetry endpoint.

## What Changes

- Initialize and uninitialize OpenTelemetry through `Utils::OpenTelemetry` from `entservices-helpers`.
- Start a named span when the deep-sleep HAL reports a user-interaction wakeup.
- Keep the span active while PowerManager reports the wakeup and requests the corresponding power-state transition.
- Log the current `TraceContextW3C` trace parent and trace state on the user-wakeup span path.
- Link the OpenTelemetry dependency to the PowerManager implementation.
- Do not add functions or change the return types or return behavior of existing methods.
- Retain existing user/timer wakeup regression coverage.
- Keep the public JSON-RPC and COM-RPC interfaces unchanged.

## Capabilities

### New Capabilities
- `deep-sleep-user-wakeup-telemetry`: Reports user-interaction wakeups from DEEP_SLEEP through OpenTelemetry.

### Modified Capabilities
- `entservices-powermanager`: Extends the existing deep-sleep user-wakeup behavior with OpenTelemetry reporting.

## Impact

- Affected implementation: `plugin/PowerManagerImplementation.cpp` and `plugin/DeepSleepController.cpp`.
- Affected build integration: `plugin/CMakeLists.txt`; the OpenTelemetry helper target must be available from `entservices-helpers`.
- Affected validation: existing L1 PowerManager user-wakeup and timer-wakeup tests.
- No new functions, existing method return-type changes, public RPC changes, or C client-library interface changes are intended.
- `Utils::OpenTelemetry::init()` and `uninit()` return `void`, and the span API exposes no Core error status. The existing callback remains `void`; detectable `SetPowerState` errors are logged.
