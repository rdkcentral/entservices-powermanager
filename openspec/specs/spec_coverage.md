# Openspec Coverage Report

**Total Score: 97.07 / 100**

---

## Code to Spec Coverage: 37.07 / 40
  - Reference Coverage:  17.66 / 20
    - Covered via spec 'Covered Code' sections: 347 method(s)
    - Additionally covered via '// Spec:' comments: 0 method(s)
  - Spec Existence:      10.00 / 10
  - Spec Completeness:   5.00 / 5  (1/1 specs have all required sections)
  - No Orphaned Code:    4.41 / 5

### Spec Completeness Detail
  - ✓ `openspec/specs/entservices-powermanager/spec.md`: all required sections present

## Architecture HLA Specification: 10 / 10
  - Presence of HLA Spec:             3 / 3
  - Clarity of Architecture Diagrams: 3 / 3
  - Component/Module Mapping:         2 / 2
  - Traceability to Code:             2 / 2

## Performance Specification: 10 / 10
  - Presence of Performance Spec:  3 / 3
  - Defined Performance Metrics:   3 / 3
  - Test Coverage for Performance: 2 / 2
  - Results & Validation:          2 / 2

## External Interface Specification: 10 / 10
  - Presence of Interface Spec:  3 / 3
  - Defined Inputs/Outputs:      3 / 3
  - Documentation Completeness:  2 / 2
  - Validation/Examples:         2 / 2

## Security Specification: 10 / 10
  - Presence of Security Spec: 3 / 3
  - Threat Model/Analysis:     3 / 3
  - Security Requirements:     2 / 2
  - Validation/Testing:        2 / 2

## Versioning & Compatibility: 10 / 10
  - Presence of Versioning Spec:    3 / 3
  - Versioning Scheme Defined:      3 / 3
  - Backward/Forward Compatibility: 2 / 2
  - Migration/Upgrade Path:         2 / 2

## Conformance Testing Automation and Validation: 10 / 10
  - Presence of Conformance Tests: 3 / 3
  - Test Coverage:                 3 / 3
  - Test Documentation:            2 / 2
  - Validation Results:            2 / 2

---

## Orphaned Code Methods (not covered by any spec) — 46 total
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `PowerManager_L2Test::Test_PowerStateChange`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `PowerManager_L2Test::OnThermalModeChanged`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `OnDeepSleepTimeout`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `baseInterface`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `PowerManager_L2Test::OnPowerModeChanged`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `WaitForRequestStatus`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `OnPowerModeChanged`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `PowerManager_L2Test::OnRebootBegin`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `PowerManager_L2Test::PowerManager_L2Test`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `PowerManager_L2Test::OnNetworkStandbyModeChanged`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `OnPowerModePreChange`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `PowerManager_L2Test::OnDeepSleepTimeout`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `PowerManager_L2Test::Test_PerformReboot`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `OnThermalModeChanged`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `PowerManager_L2Test::OnPowerModePreChange`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `~PwrMgr_Notification`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `PowerManager_L2Test::Test_NetworkStandbyMode`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `PwrMgr_Notification`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `PowerManager_L2Test::Test_OvertempGraceInterval`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `OnRebootBegin`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `PowerManager_L2Test::WaitForRequestStatus`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `PowerManager_L2Test::Test_WakeupSrcConfig`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `OnNetworkStandbyModeChanged`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `PowerManager_L2Test::~PowerManager_L2Test`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`: `PowerManager_L2Test::Test_TemperatureThresholds`
- `Tests/L1Tests/tests/test_PowerManagerSettings.cpp`: `~TestPowerManagerSettings`
- `Tests/L1Tests/tests/test_PowerManagerSettings.cpp`: `TestPowerManagerSettings`
- `Tests/L1Tests/tests/test_PowerManagerSettings.cpp`: `populateSettingsV1`
- `Tests/L1Tests/tests/test_PowerManager.cpp`: `SetUpTestSuite`
- `Tests/L1Tests/tests/test_PowerManager.cpp`: `test`
- `Tests/L1Tests/tests/test_PowerManager.cpp`: `initialPowerState`
- `Tests/L1Tests/tests/test_PowerManager.cpp`: `EnumSet`
- `Tests/L1Tests/tests/test_PowerManager.cpp`: `TestPowerManager`
- `Tests/L1Tests/tests/test_PowerManager.cpp`: `~TestPowerManager`
- `Tests/L1Tests/tests/test_PowerManager.cpp`: `TearDownMocks`
- `Tests/L1Tests/tests/test_PowerManager.cpp`: `SetUpMocks`
- `Tests/L1Tests/tests/test_PowerManager.cpp`: `str`
- `Tests/L1Tests/tests/test_PowerManager.cpp`: `reset`
- `Tests/L1Tests/tests/test_PowerManager.cpp`: `set`
- `Tests/L1Tests/tests/test_PowerManagerThermalController.cpp`: `~TestThermalController`
- `Tests/L1Tests/tests/test_PowerManagerThermalController.cpp`: `setupDefaultMocks`
- `Tests/L1Tests/tests/test_PowerManagerThermalController.cpp`: `Add`
- `Tests/L1Tests/tests/test_PowerManagerThermalController.cpp`: `Wait`
- `Tests/L1Tests/tests/test_PowerManagerThermalController.cpp`: `TestThermalController`
- `Tests/L1Tests/tests/test_PowerManagerThermalController.cpp`: `Done`
- `Tests/L1Tests/tests/test_PowerManagerThermalController.cpp`: `WaitGroup`
