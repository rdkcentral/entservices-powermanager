# Design: Deep Sleep User Wakeup OpenTelemetry

## Context

`DeepSleepController::enterDeepSleepNow()` calls the deep-sleep HAL. When the HAL sets `userWakeup` to true, it notifies the existing `PowerManagerImplementation::onDeepSleepUserWakeup()` callback. That callback emits `SYST_INFO_DS_WakeUp` and requests ON, or LIGHT_SLEEP for `PLATCO_BOOTTO_STANDBY` builds.

`entservices-helpers/helpers/UtilsOpenTelemetry.h` exposes `Utils::OpenTelemetry::init()` and `uninit()`. Both are `void`; the helper initializes the Thunder OpenTelemetry singleton and logs configuration errors.

## Goals / Non-Goals

### Goals

- Add a span for user-interaction wakeups from DEEP_SLEEP.
- Log the active W3C trace parent and trace state.
- Initialize and uninitialize OpenTelemetry through the shared helper.
- Preserve existing wakeup event and power-state behavior.
- Preserve all existing methods, function count, callback signatures, and return behavior.
- Log detectable errors from the existing `SetPowerState` call.
- Keep public RPC and C client interfaces unchanged.

### Non-Goals

- Add spans for timer wakeups or unrelated PowerManager operations.
- Add new functions or change any existing method's return type or return behavior.
- Change the OpenTelemetry helper's public API.
- Add user-identifying span attributes.
- Change the existing wakeup telemetry event or target power-state policy.

## Decisions

### Span boundary

Call `StartSpan("PowerManager DeepSleep Wakeup")` inside the existing `onDeepSleepUserWakeup()` callback, before the existing wakeup event and `SetPowerState` request. Keep the span object in scope through the end of the callback. The existing controller calls this callback only for user-interaction wakeups, so the timer path does not start a span.

### Trace context logging

After starting the user-wakeup span, read `Core::JobContext::Instance().TraceContextW3C()` and log its `TraceParent()` and `TraceState()` values. Keep this log inside the existing user-wakeup callback; timer wakeups do not emit it.

### Lifecycle

Use the `DeepSleepController` construction and destruction lifecycle to call `Utils::OpenTelemetry::init()` and `Utils::OpenTelemetry::uninit()`. OpenTelemetry must be initialized before the user-wakeup callback can occur.

### Build integration

Link the OpenTelemetry helper package/target to the PowerManager implementation and build `entservices-helpers` with its OpenTelemetry support enabled so the header and imported target are available.

### Error contract and existing signatures

Do not add functions or change the existing `void` return type of `onDeepSleepUserWakeup()` or the notification interface. Keep the existing `SetPowerState` result in the callback and log an error when it is not `Core::ERROR_NONE`. Do not claim Core status for `Utils::OpenTelemetry::init()`, `uninit()`, or `StartSpan()`, which do not expose one.

## Risks / Trade-offs

- The helper's `init()` and `uninit()` operate on the shared OpenTelemetry singleton. Lifecycle ownership must avoid deinitializing telemetry while another user in the process still needs it.
- The helper removes `UtilsOpenTelemetry.h` from its public headers when OpenTelemetry support is disabled. Build configuration must enable and link the corresponding target consistently.
- Helper configuration failures that are only logged cannot be returned as `Core::ERROR_GENERAL`; this is a limitation of the helper's current API.

## Validation Strategy

- Run the existing L1 user-wakeup and timer-wakeup cases to verify their respective paths and power-state behavior.
- Verify the trace-context log is performed only on the user-wakeup path.
- Verify a reported `SetPowerState` error is logged without changing the existing callback signature or return behavior.
- Build the PowerManager implementation and focused L1 test target with the helper's OpenTelemetry support enabled.
