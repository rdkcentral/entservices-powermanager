# Tasks

## 1. Build and lifecycle integration

- [x] 1.1 Add the OpenTelemetry helper package and link target to the PowerManager implementation; enable OpenTelemetry support when building `entservices-helpers`.
- [x] 1.2 Include `UtilsOpenTelemetry.h` and initialize/uninitialize the helper with the deep-sleep controller lifecycle.

## 2. User-wakeup span and trace context

- [x] 2.1 Start `PowerManager DeepSleep Wakeup` span only in the existing callback reached for a user interaction.
- [x] 2.2 Keep the span active through existing wakeup event and power-state handling.
- [x] 2.3 Log `TraceParent()` and `TraceState()` from the current `TraceContextW3C` after starting the span; leave timer-wakeup behavior unchanged.
- [x] 2.4 Log a reported `SetPowerState` error in the existing callback without adding functions or changing its return behavior.

## 3. Unit tests and validation

- [ ] 3.1 Verify the existing L1 user-wakeup and timer-wakeup cases preserve their respective state behavior with the integration enabled.
- [x] 3.2 Verify trace-context logging is in the existing user-only callback.
- [ ] 3.3 Build and run the focused PowerManager L1 tests with OpenTelemetry support enabled.
