# Deep Sleep User Wakeup OpenTelemetry Specification

## Overview

This specification defines OpenTelemetry reporting for a user-interaction wakeup from DEEP_SLEEP in the PowerManager plugin.

## Description

The deep-sleep HAL indicates a user-interaction wakeup through its `userWakeup` result. PowerManager handles that result in the existing `PowerManagerImplementation::onDeepSleepUserWakeup` callback, emits the existing wakeup telemetry event, and requests the appropriate power state. The change adds an OpenTelemetry span to this path, logs the active W3C trace context, and uses `Utils::OpenTelemetry` from `entservices-helpers` for OpenTelemetry lifecycle management.

## Requirements

### Requirement: Report a user-interaction wakeup with an OpenTelemetry span

When the deep-sleep HAL reports a user-interaction wakeup, PowerManager SHALL start a named OpenTelemetry span and keep it active while processing the wakeup and requesting the resulting power-state transition. It SHALL preserve the existing `SYST_INFO_DS_WakeUp` event and power-state behavior.

#### Scenario: HAL reports a user-interaction wakeup
- **WHEN** the deep-sleep HAL returns successfully with `userWakeup` set to true
- **THEN** PowerManager SHALL call the OpenTelemetry `StartSpan()` API for a span named `PowerManager DeepSleep Wakeup`
- **AND** the span SHALL cover the existing user-wakeup handling and its `SetPowerState` request
- **AND** the existing `SYST_INFO_DS_WakeUp` telemetry event SHALL still be emitted
- **AND** the target state SHALL remain ON, or LIGHT_SLEEP when `PLATCO_BOOTTO_STANDBY` is defined

#### Scenario: Wakeup is not user initiated
- **WHEN** the deep-sleep HAL reports a timer wakeup rather than a user interaction
- **THEN** PowerManager SHALL NOT start the user-wakeup span
- **AND** it SHALL preserve the existing timer-wakeup handling

### Requirement: Log W3C trace context for user wakeup

After starting the user-wakeup span, PowerManager SHALL log the current `TraceContextW3C` trace parent and trace state. This logging SHALL occur only on the user-interaction wakeup path.

#### Scenario: User wakeup trace context
- **WHEN** PowerManager starts the span for a user-interaction wakeup
- **THEN** it SHALL log the current `TraceContextW3C` `TraceParent()` and `TraceState()` values
- **AND** it SHALL NOT add unrelated user-identifying data to the log

#### Scenario: Timer wakeup trace context
- **WHEN** the deep-sleep HAL reports a timer wakeup
- **THEN** PowerManager SHALL NOT log the user-wakeup `TraceContextW3C` values

### Requirement: Manage OpenTelemetry lifecycle through entservices-helpers

PowerManager SHALL use `Utils::OpenTelemetry` from `entservices-helpers` to initialize OpenTelemetry before the user-wakeup span can be started and to uninitialize it during teardown. Existing callback signatures and return behavior SHALL remain unchanged.

#### Scenario: Telemetry lifecycle
- **WHEN** the PowerManager implementation is initialized and later destroyed
- **THEN** it SHALL invoke `Utils::OpenTelemetry::init()` before attempting to start a span
- **AND** it SHALL invoke `Utils::OpenTelemetry::uninit()` during teardown
- **AND** it SHALL NOT claim a Core status for helper lifecycle operations because those methods return `void`

### Requirement: Preserve existing wakeup callback behavior

The integration SHALL NOT add functions or change the return types or return behavior of existing methods. When the existing `SetPowerState` call reports an error, the existing user-wakeup callback SHALL log that error.

#### Scenario: State transition reports an error
- **WHEN** `SetPowerState` reports an error while handling a user wakeup
- **THEN** the callback SHALL log the detectable error
- **AND** the existing `SYST_INFO_DS_WakeUp` event SHALL already have been emitted
- **AND** the callback SHALL retain its existing `void` return type

### Requirement: Validate user-wakeup telemetry

The existing L1 test suite SHALL retain regression coverage for user and timer wakeup behavior and their resulting power states.

#### Scenario: Unit validation
- **WHEN** the PowerManager L1 tests exercise user and timer wakeups
- **THEN** the user-wakeup path SHALL start the named span and preserve existing state handling
- **AND** the timer-wakeup path SHALL not start the user-wakeup span and SHALL preserve timer handling

## Architecture / Design (if applicable)

- `DeepSleepController` owns the lifecycle boundary for deep-sleep operations and invokes the shared OpenTelemetry helper during creation and teardown.
- The existing `PowerManagerImplementation::onDeepSleepUserWakeup` callback starts the span, logs W3C trace context, emits the existing wakeup event, requests the existing power-state transition, and logs detectable state-request errors.
- `plugin/CMakeLists.txt` links the OpenTelemetry helper target from `entservices-helpers`.

## External Interfaces (if applicable)

- Uses the internal `Utils::OpenTelemetry` helper and Thunder OpenTelemetry `StartSpan()` API.
- No public JSON-RPC, COM-RPC, callback, or C client-library return-type changes.

## Performance (if applicable)

- The span is created only on the user-interaction wakeup path.
- No latency or resource-use target is defined by this change.

## Security (if applicable)

- The span SHALL NOT add user-identifying attributes; only the wakeup operation is named.
- Trace-context logging SHALL include only the `TraceParent` and `TraceState` fields required for diagnostics.
- No additional security requirements are defined by this change.

## Versioning & Compatibility (if applicable)

- No public interface or persistent-settings format changes are introduced.
- Existing method signatures and return behavior remain unchanged.
- OpenTelemetry helper availability becomes a build dependency for the PowerManager implementation.

## Conformance Testing & Validation (if applicable)

- Existing L1 tests in `Tests/L1Tests/tests/test_PowerManager.cpp` exercise user wakeup versus timer wakeup and verify state handling.
- Verify the trace-context log is in the existing user-wakeup callback, while the existing L1 cases exercise user and timer wakeup paths.
- Validate the plugin implementation builds and links with the OpenTelemetry helper target enabled.
- The helper lifecycle methods and span API expose no Core status; errors reported by `SetPowerState` are logged by the existing callback.

## Covered Code

- `plugin/DeepSleepController.cpp`:
  - `DeepSleepController::DeepSleepController`
  - `DeepSleepController::~DeepSleepController`
  - `DeepSleepController::enterDeepSleepNow`
- `plugin/PowerManagerImplementation.cpp`:
  - `PowerManagerImplementation::onDeepSleepUserWakeup`
- `plugin/DeepSleepController.h`
- `plugin/PowerManagerImplementation.h`
- `plugin/CMakeLists.txt`
- `build_dependencies.sh`
- `Tests/L1Tests/tests/test_PowerManager.cpp`:
  - `TestPowerManager.DeepSleepUserWakeup`
  - `TestPowerManager.DeepSleepTimerWakeup`

## Open Queries

_No open queries._

## References

- `plugin/DeepSleepController.cpp`
- `plugin/PowerManagerImplementation.cpp`
- `entservices-helpers/helpers/UtilsOpenTelemetry.h`
- `Tests/L1Tests/tests/test_PowerManager.cpp`

## Change History

- [2026-12-08] - opsx-propose - Proposed user-wakeup OpenTelemetry reporting, W3C trace-context logging, and unchanged existing method behavior.
