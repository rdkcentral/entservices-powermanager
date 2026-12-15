# entservices-powermanager Specification

## Overview

The PowerManager Thunder (WPEFramework) plugin is the single authority for device power on RDK entertainment-services platforms. It owns power state transitions, deep sleep, wakeup sources, network standby, thermal protection and reboot requests. Clients reach it through JSON-RPC, COM-RPC (`Exchange::IPowerManager`) or the C client library `libPowerController`. Platform specifics are delegated to HAL contracts.

## Description

This spec records the behaviour **as implemented**. Build flags and RFC values that alter behaviour are called out in the relevant requirements.

## Requirements

### Requirement: Plugin lifecycle and process model

The plugin SHALL run its implementation out-of-process under the class name `PowerManagerImplementation` and expose it as `Exchange::IPowerManager`. It SHALL be configured with callsign `org.rdk.PowerManager` and precondition `Platform`. It SHALL NOT auto-start unless `PLUGIN_POWERMANAGER_AUTOSTART` is set to true, and its startup order SHALL default to 30.

#### Scenario: Successful initialization
- **WHEN** Thunder calls `Initialize`
- **THEN** the plugin SHALL instantiate the implementation with a 5000 ms root timeout
- **AND** it SHALL register notification sinks for reboot, mode pre-change, mode changed, deep sleep timeout, network standby mode changed and thermal mode changed
- **AND** it SHALL register the JSON-RPC methods and return an empty string

#### Scenario: Implementation cannot be created
- **WHEN** the implementation cannot be instantiated
- **THEN** `Initialize` SHALL return "PowerManager plugin could not be initialised"
- **AND** it SHALL call `Deinitialize` to clean up

#### Scenario: Deinitialize
- **WHEN** Thunder calls `Deinitialize`
- **THEN** the plugin SHALL unregister all notification sinks and the JSON-RPC methods
- **AND** it SHALL release the implementation
- **AND** it SHALL terminate the remote connection if one exists

#### Scenario: Remote process dies
- **WHEN** the out-of-process connection with the plugin's connection id is deactivated
- **THEN** the plugin SHALL submit a job that deactivates itself with reason FAILURE

#### Scenario: Remote callback revoked or dangling
- **WHEN** a registered client callback of any of the six notification interfaces is revoked or becomes dangling
- **THEN** the plugin SHALL unregister that callback from the implementation

### Requirement: Power states and querying

The plugin SHALL model the power states UNKNOWN, OFF, STANDBY, ON, LIGHT_SLEEP and DEEP_SLEEP. It SHALL report the current state and the previous state through `GetPowerState`.

#### Scenario: Query state
- **WHEN** a client calls `GetPowerState`
- **THEN** the plugin SHALL return `ERROR_NONE` with the current state from persisted settings and the last known previous state

#### Scenario: State after start-up
- **WHEN** the plugin starts
- **THEN** the previous state SHALL initially equal the persisted state
- **AND** when no valid settings file exists the persisted state SHALL default to ON

#### Scenario: Power state before reboot
- **WHEN** a client calls `GetPowerStateBeforeReboot`
- **THEN** the plugin SHALL return the persisted state at plugin start-up, or the state kept in the RAM settings file if the plugin restarted without a device reboot

### Requirement: Setting the power state with pre-change acknowledgement

`SetPowerState(keyCode, powerState, reason)` SHALL return `ERROR_NONE` once the request is accepted. The state change itself SHALL be performed after clients acknowledge or the acknowledgement timeout elapses. Requests SHALL be serialized by an internal lock so concurrent callers cannot interleave transitions.

#### Scenario: Request equals current state
- **WHEN** the requested state equals the current persisted state
- **THEN** the plugin SHALL return `ERROR_NONE`
- **AND** it SHALL perform no HAL call, send no pre-change notification and send no mode-changed event

#### Scenario: Normal transition with registered pre-change clients
- **WHEN** the requested state differs from the current state
- **THEN** the plugin SHALL create a transaction with a unique, monotonically increasing transaction id
- **AND** it SHALL add every registered pre-change client to the await list
- **AND** it SHALL send `OnPowerModePreChange(current, new, transactionId, timeoutSeconds)` to every registered pre-change notification sink on the worker pool
- **AND** the timeout SHALL be `POWER_MODE_PRECHANGE_TIMEOUT_SEC` (default 1 second)
- **AND** the power state SHALL change when all clients acknowledge or the timeout elapses, whichever occurs first

#### Scenario: No clients to wait for
- **WHEN** there are no registered pre-change clients
- **THEN** the completion handler SHALL run immediately in the caller thread

#### Scenario: DEEP_SLEEP to LIGHT_SLEEP is synchronous
- **WHEN** the current state is DEEP_SLEEP and the requested state is LIGHT_SLEEP
- **THEN** the pre-change timeout SHALL be 0
- **AND** the transition SHALL run synchronously
- **AND** nested requests SHALL block until it completes

#### Scenario: Repeated request for the in-flight target
- **WHEN** a transition to state X is in flight and another request for X arrives
- **THEN** the new request SHALL be ignored with `ERROR_NONE`
- **AND** the in-flight request SHALL NOT be cancelled

#### Scenario: Different request while one is in flight
- **WHEN** a transition to state X is in flight and a request for a different state Y arrives
- **THEN** the in-flight transaction SHALL be cancelled and its completion handler SHALL be invoked as aborted, performing no state change
- **AND** the new transaction SHALL start

#### Scenario: Successful state change
- **WHEN** the completion handler runs
- **THEN** the plugin SHALL ask the platform to set the state
- **AND** on success it SHALL persist the new state and record the old state as the previous state
- **AND** it SHALL dispatch `OnPowerModeChanged(previous, new)` to all subscribers in the same thread, without a thread switch
- **AND** if the new state is DEEP_SLEEP it SHALL then activate deep sleep

#### Scenario: Platform rejects the state change
- **WHEN** the platform HAL returns an error
- **THEN** the persisted state SHALL NOT change
- **AND** no mode-changed event SHALL be sent

#### Scenario: Deep sleep disabled by override file
- **WHEN** the file `/tmp/ignoredeepsleep` exists and the requested state is DEEP_SLEEP
- **THEN** the controller SHALL return `ERROR_ILLEGAL_STATE` without calling the platform

#### Scenario: Current state cannot be determined
- **WHEN** the current power state cannot be read
- **THEN** the plugin SHALL return that error code and not start a transition

#### Scenario: Wake out of DEEP_SLEEP
- **WHEN** the current state is DEEP_SLEEP and a different state is requested
- **THEN** if deep sleep has been in progress for at least 5 seconds, or is not in progress, the plugin SHALL deactivate deep sleep (abort pending entry, cancel the delay job, call the platform wakeup) before continuing
- **AND** if deep sleep has been in progress for less than 5 seconds, the request SHALL be ignored, telemetry `SYST_ERR_SetPwrStateFail` SHALL be recorded and `ERROR_NONE` returned

#### Scenario: Telemetry
- **WHEN** a state change is accepted
- **THEN** the plugin SHALL emit telemetry event `SYST_INFO_POWER_CHANGE_split` with text "Power Mode Change from <old> to <new>"

#### Scenario: Boot-time synchronisation
- **WHEN** the plugin starts
- **THEN** the persisted state SHALL be compared to the HAL state
- **AND** if they differ, the controller SHALL apply the persisted state with reason "Initialization"
- **AND** if that fails, the persisted state SHALL be overwritten with the HAL state

#### Scenario: Boot to standby platforms
- **WHEN** the build defines `PLATCO_BOOTTO_STANDBY` and `/tmp/pwrmgr_restarted` does not exist
- **THEN** the loaded power state SHALL default to STANDBY
- **AND** deep sleep failure and user-wakeup recovery SHALL target LIGHT_SLEEP instead of ON

### Requirement: Pre-change client registration and acknowledgement

Clients that must prepare for a power transition SHALL register by name and acknowledge or delay each transition.

#### Scenario: Register a client
- **WHEN** `AddPowerModePreChangeClient(name)` is called with a non-empty name not yet registered
- **THEN** the plugin SHALL assign a new unique client id and return `ERROR_NONE`

#### Scenario: Register the same name again
- **WHEN** the name is already registered
- **THEN** the plugin SHALL return the existing client id with `ERROR_NONE`

#### Scenario: Empty client name
- **WHEN** the client name is empty
- **THEN** the plugin SHALL return `ERROR_INVALID_PARAMETER`

#### Scenario: Acknowledge a transition
- **WHEN** `PowerModePreChangeComplete(clientId, transactionId)` is called with the current transaction id and a pending client id
- **THEN** the client SHALL be removed from the pending set
- **AND** when the pending set becomes empty the transition SHALL proceed immediately, cancelling the timer

#### Scenario: Invalid acknowledgement
- **WHEN** there is no transition in flight, or the transaction id or client id does not match a pending entry
- **THEN** the plugin SHALL return `ERROR_INVALID_PARAMETER`

#### Scenario: Delay a transition
- **WHEN** `DelayPowerModeChangeBy(clientId, transactionId, delaySeconds)` is called for a valid pending client and transaction
- **THEN** the pre-change timeout SHALL be extended to `now + delay`
- **AND** a delay that would shorten the current deadline SHALL be ignored without error

#### Scenario: Invalid delay request
- **WHEN** there is no transition in flight, or the client or transaction id is invalid
- **THEN** the plugin SHALL return `ERROR_INVALID_PARAMETER`

#### Scenario: Unregister a client
- **WHEN** `RemovePowerModePreChangeClient(clientId)` is called with a known id
- **THEN** the client SHALL be removed
- **AND** it SHALL be implicitly acknowledged for any in-flight transition
- **AND** an unknown id SHALL return `ERROR_INVALID_PARAMETER`

### Requirement: Notification subscription

The plugin SHALL support six notification interfaces: `IRebootNotification`, `IModePreChangeNotification`, `IModeChangedNotification`, `IDeepSleepTimeoutNotification`, `INetworkStandbyModeChangedNotification` and `IThermalModeChangedNotification`. The same sink SHALL NOT be registered twice for the same interface.

#### Scenario: Register a new sink
- **WHEN** a sink not already in the list is registered
- **THEN** the plugin SHALL take a reference on it and return `ERROR_NONE`

#### Scenario: Duplicate register or unknown unregister
- **WHEN** an already-registered sink is registered again, or an unknown sink is unregistered
- **THEN** the plugin SHALL return `ERROR_GENERAL`

#### Scenario: Event dispatch
- **WHEN** an event is dispatched
- **THEN** the plugin SHALL notify each registered sink under the callback lock
- **AND** it SHALL log the time each sink took to process the event

#### Scenario: JSON-RPC event mapping
- **WHEN** the plugin receives a notification from the implementation
- **THEN** it SHALL emit the JSON-RPC events `onPowerModeChanged`, `onPowerModePreChange`, `onDeepSleepTimeout`, `onNetworkStandbyModeChanged`, `onThermalModeChanged` and `onRebootBegin`, carrying the same arguments

### Requirement: Deep sleep control

Entering DEEP_SLEEP SHALL activate the deep sleep controller asynchronously on the worker pool, using the configured wakeup timeout and the network standby mode.

#### Scenario: Wakeup timeout selection
- **WHEN** deep sleep is activated
- **THEN** the wakeup timeout SHALL be the value set through `SetDeepSleepTimer` if one was set during this process lifetime
- **AND** otherwise it SHALL be computed as the time to a random point between 02:00 and 03:00 local time, adjusted by the sysmgr time zone offset (default 6 hours, CST06)

#### Scenario: Deep sleep timer API
- **WHEN** `SetDeepSleepTimer(timeOut)` is called
- **THEN** a timeout greater than 86400 SHALL be replaced by 0
- **AND** the value SHALL be persisted and `ERROR_NONE` returned

#### Scenario: Override files
- **WHEN** `/tmp/deepSleepDelayTimer` contains a positive integer
- **THEN** entry into deep sleep SHALL be delayed by that many seconds using a cancellable scheduled job
- **AND** when `/tmp/deepSleepWakeupTimer` contains a positive integer, it SHALL override the wakeup timeout in seconds at activation
- **AND** the wakeup-time computation interprets the same file in minutes, capped at 6 days

#### Scenario: Entry sequence
- **WHEN** deep sleep entry begins
- **THEN** the controller SHALL wait 1 second (abortable)
- **AND** it SHALL call the HAL `SetDeepSleep(timeout, &isGPIOWakeup, networkStandby)`

#### Scenario: Retry
- **WHEN** the HAL returns `ERROR_ABORTED`
- **THEN** entry SHALL be retried after 5 seconds, for at most 5 attempts in total
- **AND** any other error SHALL NOT be retried

#### Scenario: Entry failure
- **WHEN** entry fails permanently
- **THEN** the plugin SHALL record telemetry `SYST_ERR_DSModeFail`
- **AND** it SHALL set the power state to ON with reason "DeepSleep failed"

#### Scenario: Wakeup by user action
- **WHEN** the HAL returns with `isGPIOWakeup` true
- **THEN** the plugin SHALL record telemetry `SYST_INFO_DS_WakeUp`
- **AND** it SHALL set the state to ON with reason "DeepSleep userwakeup"

#### Scenario: Wakeup by timer
- **WHEN** the HAL returns without a GPIO wakeup
- **THEN** the plugin SHALL dispatch `OnDeepSleepTimeout(timeout)` to all subscribers
- **AND** it SHALL set the state to LIGHT_SLEEP with reason "DeepSleep timedout"
- **AND** if the wakeup occurred before the timeout elapsed, the actual wakeup reason SHALL be logged as an error

#### Scenario: Activation while already in progress
- **WHEN** deep sleep activation is requested while a previous one is in progress
- **THEN** the second activation SHALL be logged as an error and ignored

#### Scenario: Wakeup information
- **WHEN** `GetLastWakeupReason` or `GetLastWakeupKeyCode` is called
- **THEN** the plugin SHALL return the value from the deep sleep HAL and the HAL's error code

### Requirement: Wakeup source configuration

The plugin SHALL let clients enable and query wakeup sources, and SHALL keep network standby mode consistent with the WiFi and LAN wakeup sources.

#### Scenario: Set wakeup sources
- **WHEN** `SetWakeupSourceConfig` is called with a list of (source, enabled) entries
- **THEN** each entry SHALL be applied through the power HAL
- **AND** a failure SHALL be reported only for sources the HAL reports as supported

#### Scenario: Unknown wakeup source
- **WHEN** any entry has source UNKNOWN
- **THEN** the plugin SHALL return `ERROR_INVALID_PARAMETER`
- **AND** none of the entries SHALL be applied

#### Scenario: Get wakeup sources
- **WHEN** `GetWakeupSourceConfig` is called
- **THEN** the plugin SHALL iterate the sources from VOICE to RF4CE and return only those the HAL supports, with their enabled flag

#### Scenario: Derive network standby from sources
- **WHEN** after applying a configuration WiFi and LAN are both enabled or both disabled and that differs from the stored network standby mode
- **THEN** the plugin SHALL update network standby mode accordingly
- **AND** it SHALL dispatch the network standby event
- **AND** if WiFi and LAN differ, network standby mode SHALL NOT change

### Requirement: Network standby mode

Network standby mode SHALL be persisted and SHALL map to the WiFi and LAN wakeup sources.

#### Scenario: Set network standby mode
- **WHEN** `SetNetworkStandbyMode(enabled)` is called
- **THEN** WiFi and LAN wakeup sources SHALL be set to `enabled` through the HAL
- **AND** the mode SHALL be saved to settings
- **AND** the plugin SHALL emit telemetry `SYS_INFO_STANDBYMODE_split`

#### Scenario: Notification on every successful set
- **WHEN** the call succeeds
- **THEN** `OnNetworkStandbyModeChanged(enabled)` SHALL be dispatched, even if the value did not change

#### Scenario: Persistence failure
- **WHEN** saving settings fails
- **THEN** the plugin SHALL return `ERROR_GENERAL`
- **AND** it SHALL NOT dispatch the event

#### Scenario: Startup application
- **WHEN** the plugin starts
- **THEN** the persisted network standby mode SHALL be applied to the WiFi and LAN wakeup sources

#### Scenario: Get mode
- **WHEN** `GetNetworkStandbyMode` is called
- **THEN** the plugin SHALL return the persisted flag with `ERROR_NONE`

### Requirement: Time since wakeup

The plugin SHALL report how long the device has been in the ON state.

#### Scenario: Device is ON
- **WHEN** the power state is ON
- **THEN** `GetTimeSinceWakeup` SHALL return the whole seconds elapsed since the last transition into ON from a non-ON state, or since boot if it started in ON
- **AND** the value SHALL be saturated at `UINT32_MAX`

#### Scenario: Device is not ON
- **WHEN** the power state is not ON
- **THEN** it SHALL return 0 with `ERROR_NONE`

### Requirement: Reboot request

`Reboot(requestor, reasonCustom, reasonOther)` SHALL start a device reboot through the platform reboot script.

#### Scenario: Reboot begin event
- **WHEN** `Reboot` is called
- **THEN** the plugin SHALL dispatch `OnRebootBegin` with each empty argument replaced by "Unknown"
- **AND** it SHALL do so before the arguments are validated and before the reboot runs

#### Scenario: Unsafe arguments
- **WHEN** any argument contains characters other than letters, digits, space, `-`, `_` or `.`
- **THEN** the plugin SHALL return `ERROR_INVALID_PARAMETER`
- **AND** it SHALL NOT reboot

#### Scenario: Reboot execution
- **WHEN** the arguments are safe
- **THEN** the plugin SHALL submit a worker-pool job that writes `0` to `/opt/.rebootFlag`
- **AND** it SHALL run `/rebootNow.sh` if present, otherwise `/lib/rdk/rebootNow.sh`, with `-s <requestor> -r <reasonCustom> -o <reasonOther>`
- **AND** it SHALL return `ERROR_NONE` immediately

#### Scenario: Empty arguments reach the script unchanged
- **WHEN** an argument is empty
- **THEN** the empty value SHALL pass the safety check
- **AND** the script SHALL receive the original empty string, not "Unknown"

### Requirement: Forced maintenance reboot (OFFLINE_MAINT_REBOOT)

When built with `OFFLINE_MAINT_REBOOT`, the plugin SHALL force a reboot if uptime exceeds a threshold.

#### Scenario: Heartbeat
- **WHEN** the plugin starts
- **THEN** a heartbeat SHALL be scheduled every 300 seconds on the worker pool

#### Scenario: Threshold
- **WHEN** the first heartbeat runs
- **THEN** the threshold SHALL be 518400 seconds (6 days) unless the RFC `Device.DeviceInfo.X_RDKCENTRAL-COM_RFC.Feature.StandbyReboot.ForceAutoReboot` provides a positive value

#### Scenario: Uptime exceeded
- **WHEN** system uptime is greater than or equal to the threshold at a heartbeat
- **THEN** the plugin SHALL run `/rebootNow.sh -s PwrMgr -r 'MAINTENANCE_REBOOT' -o 'Forced Maintenance reboot'`

### Requirement: Thermal protection

When thermal protection is enabled, the plugin SHALL poll the temperature, classify the level, notify clients and apply protective actions: deep sleep, reboot and CPU declocking.

#### Scenario: Enablement
- **WHEN** the plugin starts
- **THEN** thermal monitoring SHALL start unless the RFC `RFC_ENABLE_ThermalProtection` in group `Thermal_Config` is "false" (case-insensitive)
- **AND** if the RFC is not configured, monitoring SHALL be enabled with compile-time defaults
- **AND** when monitoring is enabled, the HAL thresholds SHALL be initialised to the declock concern and critical values

#### Scenario: RFC overrides
- **WHEN** the RFC is configured
- **THEN** the controller SHALL read the REBOOT, DEEPSLEEP and DECLOCK critical, concern and safe thresholds and grace intervals from RFC parameters named `RFC_DATA_ThermalProtection_<ACTION>_<FIELD>`
- **AND** it SHALL read `POLL_INTERVAL` and `PLAT_CPU_SPEED_NORMAL`, `PLAT_CPU_SPEED_SCALED` and `PLAT_CPU_SPEED_MINIMAL`
- **AND** values SHALL be limited to 15 characters and surrounding quotes SHALL be stripped

#### Scenario: Default thresholds
- **WHEN** no RFC values are provided
- **THEN** the poll interval SHALL be 30 seconds
- **AND** the grace intervals for reboot and deep sleep SHALL be 600 seconds, and for declock 60 seconds
- **AND** default thresholds (critical / concern / safe, °C) SHALL be as follows

  | Action | Default build | `MFR_TEMP_CLOCK_READ` build |
  |--------|---------------|-----------------------------|
  | Reboot | 120 / 120 / 110 | 110 / 102 / 100 |
  | Deep sleep | 115 / 110 / 100 | 105 / 100 / 90 |
  | Declock | 110 / 100 / 90 | 100 / 90 / 80 |

#### Scenario: Level change notification
- **WHEN** the HAL reports a thermal level different from the last known level
- **THEN** the plugin SHALL dispatch `OnThermalModeChanged(previousLevel, newLevel, temperature)`
- **AND** the initial level SHALL be NORMAL

#### Scenario: Polling suspended in deep sleep
- **WHEN** the power state is DEEP_SLEEP
- **THEN** the poll cycle SHALL be skipped

#### Scenario: Deep sleep protection
- **WHEN** the temperature is at or above the deep sleep critical threshold
- **THEN** the plugin SHALL write `THERMAL_SHUTDOWN` to `/opt/standbyReason.txt`
- **AND** it SHALL set the state to DEEP_SLEEP with reason "DeepSleep on Thermal change"
- **AND** when the temperature has been at or above the concern threshold for at least the grace interval, the same action SHALL occur
- **AND** the zone SHALL be exited only when the temperature drops below the safe threshold

#### Scenario: Reboot protection
- **WHEN** the temperature is at or above the reboot critical threshold
- **THEN** the plugin SHALL run `/rebootNow.sh -s Power_Thermmgr` on every poll
- **AND** when the temperature has been at or above the concern threshold for at least the grace interval, it SHALL also reboot
- **AND** the zone SHALL be exited below the safe threshold

#### Scenario: Declocking
- **WHEN** declocking is enabled and the temperature reaches the declock critical threshold
- **THEN** the CPU SHALL be set to the minimal clock speed
- **AND** at or above concern while at normal speed, it SHALL be set to the scaled speed
- **AND** while at minimal speed and between the safe and concern thresholds, the CPU SHALL return to scaled speed after the declock grace interval
- **AND** while at or below the safe threshold, the CPU SHALL return to normal speed after the declock grace interval

#### Scenario: Disabled checks
- **WHEN** a grace interval is 0 for reboot, deep sleep or declock
- **THEN** that check SHALL be disabled
- **AND** declocking SHALL be disabled if `DISABLE_DECLOCKING_LOGIC` is defined, or if any of the three clock speeds is 0

#### Scenario: Read current temperature
- **WHEN** `GetThermalState` is called and the build defines `ENABLE_THERMAL_PROTECTION`
- **THEN** the plugin SHALL return the last polled temperature with `ERROR_NONE`
- **AND** without that define it SHALL return -1 with `ERROR_GENERAL`

#### Scenario: Temperature thresholds API
- **WHEN** `GetTemperatureThresholds` or `SetTemperatureThresholds(high, critical)` is called
- **THEN** the call SHALL be passed directly to the thermal HAL and its result returned
- **AND** no validation SHALL be performed by the plugin

#### Scenario: Over-temperature grace interval API
- **WHEN** `SetOvertempGraceInterval(n)` is called with `n >= 0`
- **THEN** the reboot and deep sleep grace intervals SHALL both be set to `n`
- **AND** the declock interval SHALL NOT change
- **AND** a negative `n` SHALL return `ERROR_INVALID_PARAMETER`
- **AND** `GetOvertempGraceInterval` SHALL return the reboot grace interval

#### Scenario: Shutdown
- **WHEN** the plugin is destroyed
- **THEN** the polling thread SHALL be signalled and joined without waiting for the poll interval to elapse

### Requirement: Persistent settings

Power state, deep sleep timeout and network standby mode SHALL be persisted in a binary settings file.

#### Scenario: File format
- **WHEN** settings are saved
- **THEN** they SHALL go to `/opt/uimgr_settings.bin`
- **AND** the file SHALL be versioned (V1) with magic `0xFEBEEFAC`
- **AND** it SHALL contain a header, power state, deep sleep timeout and network standby flag
- **AND** the LED fields and padding SHALL be kept only for backward compatibility and written as zero

#### Scenario: Missing or invalid file
- **WHEN** the file is missing, empty, of an unknown version or of the wrong length
- **THEN** the plugin SHALL fall back to defaults (state ON, deep sleep timeout 8 hours, network standby off) and rewrite the file

#### Scenario: RAM persistence for power state before reboot
- **WHEN** settings are loaded and `/tmp/uimgr_settings.bin` does not exist
- **THEN** the plugin SHALL create it from the current persisted state
- **AND** when it exists, its power state SHALL be used as the power state before reboot

#### Scenario: Durability
- **WHEN** settings are written
- **THEN** the plugin SHALL `fsync` the file before closing it

### Requirement: Locking and threading model

The implementation SHALL serialize API calls with an API lock. It SHALL guard notification lists with a separate callback lock so a client may call back into the plugin from within a notification.

#### Scenario: Client re-enters from a pre-change notification
- **WHEN** a pre-change notification is delivered
- **THEN** it SHALL be delivered on worker-pool threads without holding the API lock
- **AND** the client SHALL be able to call `PowerModePreChangeComplete` or `DelayPowerModeChangeBy` from within the callback

### Requirement: C client library (libPowerController)

The C library `libPowerController` SHALL wrap the plugin's COM-RPC interface for native clients using callsign `org.rdk.PowerManager`.

#### Scenario: Lifecycle
- **WHEN** a client calls `PowerController_Init`
- **THEN** the library SHALL create a shared client instance, reference-counted per Init call
- **AND** `PowerController_Term` SHALL release one reference
- **AND** the library SHALL attempt a connection and watch the Thunder PID file `/tmp/wpeframework.pid` to reconnect after a Thunder restart

#### Scenario: Connect
- **WHEN** `PowerController_Connect` is called
- **THEN** it SHALL return `POWER_CONTROLLER_ERROR_NONE` on success
- **AND** `POWER_CONTROLLER_ERROR_UNAVAILABLE` if the Thunder RPC server cannot be reached
- **AND** `POWER_CONTROLLER_ERROR_NOT_EXIST` if the plugin is not activated

#### Scenario: Operational check
- **WHEN** `PowerController_IsOperational` is called
- **THEN** it SHALL return true only when the plugin is active and connected

#### Scenario: Requests while not connected
- **WHEN** any request API is called while there is no plugin connection
- **THEN** it SHALL return `POWER_CONTROLLER_ERROR_UNAVAILABLE`
- **AND** callback register and unregister calls SHALL still be accepted

#### Scenario: Exposed operations
- **WHEN** the library is used
- **THEN** it SHALL expose get/set power state, get thermal state, get/set temperature thresholds, get/set over-temperature grace interval, set deep sleep timer, get last wakeup reason and key code, reboot, get/set network standby mode, get power state before reboot, and pre-change client add, remove, complete and delay
- **AND** enums and error codes SHALL map one-to-one to those of the plugin interface

#### Scenario: Callbacks
- **WHEN** a client registers a callback for operational state, power mode changed, power mode pre-change, deep sleep timeout, network standby mode changed, thermal mode changed or reboot begin
- **THEN** the library SHALL subscribe to the plugin notification lazily on the first callback for that type
- **AND** it SHALL unsubscribe when the last callback is removed
- **AND** registering the same callback function twice SHALL fail with `ERROR_ALREADY_CONNECTED` and unregistering an unknown one SHALL fail with `ERROR_ALREADY_RELEASED`
- **AND** subscriptions SHALL be re-established after the plugin or Thunder restarts

### Requirement: Hardware abstraction layer contracts

The plugin SHALL access hardware only through three HAL interfaces. A default implementation SHALL wrap the vendor HAL, and alternative implementations SHALL be injectable at construction time for tests.

#### Scenario: Power HAL (`hal::power::IPlatform`)
- **WHEN** the plugin needs hardware power access
- **THEN** it SHALL use `SetPowerState`, `GetPowerState`, `SetWakeupSrc(source, enabled, &supported)` and `GetWakeupSrc(source, &enabled, &supported)`
- **AND** `supported` SHALL distinguish an unsupported source from a failure
- **AND** the default implementation SHALL initialise the vendor platform with up to 35 retries 100 ms apart
- **AND** it SHALL map vendor return codes to Thunder error codes

#### Scenario: Deep sleep HAL (`hal::deepsleep::IPlatform`)
- **WHEN** the plugin needs hardware deep sleep access
- **THEN** it SHALL use `SetDeepSleep(timeSeconds, &isGPIOWakeup, networkStandby)`, `DeepSleepWakeup`, `GetLastWakeupReason` and `GetLastWakeupKeyCode`
- **AND** unknown vendor wakeup reasons SHALL map to UNKNOWN

#### Scenario: Thermal HAL (`hal::Thermal::IPlatform`)
- **WHEN** the plugin needs hardware thermal access
- **THEN** it SHALL use `GetTemperature(&level, &temperature, &wifiTemperature)`, `Get/SetTemperatureThresholds(high, critical)`, `Get/SetClockSpeed` and `DetemineClockSpeeds(&normal, &scaled, &minimal)`
- **AND** the `MFR_TEMP_CLOCK_READ` build SHALL use the MFR-based implementation

### Requirement: Test coverage

The repository SHALL provide L1 unit tests and L2 integration tests for the plugin, enabled through `TESTBINARIES`.

#### Scenario: Test suites
- **WHEN** the tests are built
- **THEN** L1 tests SHALL cover the PowerManager API, settings, thermal controller and file utilities
- **AND** L2 tests SHALL exercise the plugin through Thunder
- **AND** the test builds SHALL define `PLATCO_BOOTTO_STANDBY`, `ENABLE_THERMAL_PROTECTION` and `OFFLINE_MAINT_REBOOT`

## Architecture / Design (if applicable)

- `PowerManager` is the in-process plugin shell (`PluginHost::IPlugin` and `JSONRPC`).
- `PowerManagerImplementation` is the out-of-process `IPowerManager` implementation.
- `PowerController` handles power state, wakeup sources, reboot and deep sleep timer.
- `DeepSleepController` handles deep sleep entry and wakeup.
- `ThermalController` handles temperature polling and protective actions.
- `AckController` handles pre-change acknowledgement.
- `RebootController` is enabled by `OFFLINE_MAINT_REBOOT`.
- `Settings` handles persistence.
- Platform-specific hardware access is delegated through power, deep sleep and thermal HAL contracts.

Component layers and the files that implement them:

```
  Clients (JSON-RPC, COM-RPC, libPowerController)
        |
  +--------------------------------------------------------------------+
  | PowerManager                              plugin/PowerManager.cpp  |  in-process plugin shell
  +--------------------------------------------------------------------+
        |  COM-RPC (out-of-process)
  +--------------------------------------------------------------------+
  | PowerManagerImplementation   plugin/PowerManagerImplementation.cpp |
  +--------------------------------------------------------------------+
        |                |                  |                |
  PowerController  DeepSleepController  ThermalController  AckController
  (PowerController (DeepSleepController (ThermalController (AckController.h)
   .cpp)            .cpp)                .cpp)
        |   |             |                  |
  Settings  RebootController                 |
  (Settings.cpp) (RebootController.cpp)      |
        |                 |                  |
  +--------------------------------------------------------------------+
  | HAL layer   plugin/hal/PowerImpl.h   plugin/hal/DeepSleepImpl.h    |
  |             plugin/hal/ThermalImpl.h (or hal/ThermalMfrImpl.h)     |
  +--------------------------------------------------------------------+
```

Documented relationships between components:

- `PowerManager` (`plugin/PowerManager.cpp`) creates `PowerManagerImplementation` out-of-process, calls it through COM-RPC and forwards its notifications as JSON-RPC events.
- `PowerManagerImplementation` (`plugin/PowerManagerImplementation.cpp`) owns `PowerController`, `DeepSleepController` and `ThermalController`, and uses `AckController` (`plugin/AckController.h`) to collect pre-change acknowledgements.
- `PowerController` (`plugin/PowerController.cpp`) uses `Settings` (`plugin/Settings.cpp`) for persistence, calls `DeepSleepController` to enter deep sleep, and uses the power HAL (`plugin/hal/PowerImpl.h`); it owns `RebootController` (`plugin/RebootController.cpp`) when `OFFLINE_MAINT_REBOOT` is defined.
- `DeepSleepController` (`plugin/DeepSleepController.cpp`) and `ThermalController` (`plugin/ThermalController.cpp`) notify `PowerManagerImplementation` through their `INotification` interfaces; they use `plugin/hal/DeepSleepImpl.h` and `plugin/hal/ThermalImpl.h` (or `plugin/hal/ThermalMfrImpl.h`) respectively.
- The C library `libPowerController` (`powercontroller/power_controller.cpp`) wraps the COM-RPC interface of `PowerManager` for native clients.

## External Interfaces (if applicable)

- Thunder plugin callsign: `org.rdk.PowerManager`, with JSON-RPC and COM-RPC (`Exchange::IPowerManager`) interfaces.
- Native clients use the C client library `libPowerController` to wrap the COM-RPC interface.
- Notifications are exposed through the six interfaces listed under Notification subscription; corresponding JSON-RPC event names and behavior are specified there.

Operations (COM-RPC signatures in `plugin/PowerManagerImplementation.h`; every operation returns a `Core::hresult` error code, and JSON-RPC method names are the `@text` names declared for the same operations, for example `getPowerState`, `setPowerState` and `reboot`):

```
GetPowerState(PowerState& currentState, PowerState& prevState)
SetPowerState(int keyCode, PowerState powerState, string standbyReason)
GetThermalState(float& temperature)
GetTemperatureThresholds(float& high, float& critical)
SetTemperatureThresholds(float high, float critical)
GetOvertempGraceInterval(int& graceInterval)
SetOvertempGraceInterval(int graceInterval)
SetDeepSleepTimer(int timeOut)
GetLastWakeupReason(WakeupReason& wakeupReason)
GetLastWakeupKeyCode(int& keycode)
GetTimeSinceWakeup(TimeSinceWakeup& timeSinceWakeup)
Reboot(string rebootRequestor, string rebootReasonCustom, string rebootReasonOther)
SetNetworkStandbyMode(bool standbyMode)
GetNetworkStandbyMode(bool& standbyMode)
SetWakeupSourceConfig(IWakeupSourceConfigIterator* wakeupSources)
GetWakeupSourceConfig(IWakeupSourceConfigIterator*& wakeupSources)
GetPowerStateBeforeReboot(PowerState& powerStateBeforeReboot)
PowerModePreChangeComplete(uint32_t clientId, int transactionId)
DelayPowerModeChangeBy(uint32_t clientId, int transactionId, int delayPeriod)
AddPowerModePreChangeClient(string clientName, uint32_t& clientId)
RemovePowerModePreChangeClient(uint32_t clientId)
```

The C client library exposes the same operations as `PowerController_*` functions that take output pointers and return a `uint32_t` error code (`POWER_CONTROLLER_ERROR_NONE`, `POWER_CONTROLLER_ERROR_GENERAL`, `POWER_CONTROLLER_ERROR_UNAVAILABLE`, `POWER_CONTROLLER_ERROR_NOT_EXIST`), declared in `powercontroller/power_controller.h`.

Usage examples:

```
JSON-RPC request used by the L2 tests (Tests/L2Tests/tests/PowerManager_L2Test.cpp):
  method: org.rdk.PowerManager.1.setWakeupSourceConfig
  params: { "wakeupSources": [ { "wakeupSource": "WIFI", "enabled": true },
                               { "wakeupSource": "LAN",  "enabled": true } ] }

C client library:
  PowerController_Init();
  PowerController_SetPowerState(0, POWER_STATE_STANDBY, "user request");
  PowerController_Term();
```

## Performance (if applicable)

- The spec defines timing behavior but no separate latency or throughput targets.
- The default pre-change acknowledgement timeout is 1 second; DEEP_SLEEP to LIGHT_SLEEP uses a synchronous transition with timeout 0.
- Deep sleep entry waits 1 second before invoking the HAL and retries `ERROR_ABORTED` after 5 seconds, up to 5 attempts.
- Thermal monitoring polls every 30 seconds by default, and the optional maintenance reboot heartbeat runs every 300 seconds.
- Timing behavior is exercised by tests: L1 `PowerModePreChangeAckTimeout`, `DeepSleepDelayedTimerWakeup` and `DeepSleepEarlyWakeup` (`Tests/L1Tests/tests/test_PowerManager.cpp`), and L2 `PowerModePreChangeAckTimeout` (`Tests/L2Tests/tests/PowerManager_L2Test.cpp`). There are no benchmarks or latency measurements in the repository.

## Security (if applicable)

- Reboot arguments are restricted to letters, digits, spaces, `-`, `_` and `.` before they are passed to the reboot script; empty arguments are allowed.
- Threat addressed: shell command injection through the reboot requestor and reason arguments, which are passed to `rebootNow.sh`.
- Requirement: `PowerController::Reboot` SHALL return `ERROR_INVALID_PARAMETER` and SHALL NOT start a reboot when any argument contains a character outside that set.
- Validation: the L1 tests in `Tests/L1Tests/tests/test_PowerManager.cpp` verify `isSafeRebootArgument` accepts alphanumerics, spaces, `-`, `_`, `.` and the empty string, and rejects `;`, `'`, `$(command)` and `|`.
- No broader security requirements or threat model are specified here.

## Versioning & Compatibility (if applicable)

- The persistent settings format is V1 with magic `0xFEBEEFAC`; legacy LED fields and padding are retained for backward compatibility and written as zero.
- The plugin API version is major 1, minor 0, patch 0 (`API_VERSION_NUMBER_MAJOR`, `API_VERSION_NUMBER_MINOR` and `API_VERSION_NUMBER_PATCH` in `plugin/PowerManager.cpp`); JSON-RPC clients address it as `org.rdk.PowerManager.1`.
- Changes are recorded in `CHANGELOG.md` and `plugin/CHANGELOG.md`; for pull requests into `main` or `release/**` that change files outside `docs/`, `Tests/`, `Tools/` and `.github/`, the `update-changelog-and-api-version.yml` workflow fails when `CHANGELOG.md` is not modified.
- The C client library maps enums and error codes one-to-one to the plugin interface.
- Build-dependent behavior, including `PLATCO_BOOTTO_STANDBY`, `OFFLINE_MAINT_REBOOT`, `ENABLE_THERMAL_PROTECTION` and `MFR_TEMP_CLOCK_READ`, is specified in the relevant requirements.

## Conformance Testing & Validation (if applicable)

- L1 unit tests cover the PowerManager API, settings, thermal controller and file utilities.
- L2 integration tests exercise the plugin through Thunder.
- The test build defines `PLATCO_BOOTTO_STANDBY`, `ENABLE_THERMAL_PROTECTION` and `OFFLINE_MAINT_REBOOT`.
- How to run: the L1, L2 and L2-OOP suites run in GitHub Actions (`.github/workflows/L1-tests.yml`, `L2-tests.yml` and `L2-tests-oop.yml`, started by `tests-trigger.yml`) and can be run locally with `act`, as described in `Tests/README.md`.
- Results: the L1 workflow runs `RdkServicesL1Test` with and without valgrind; with coverage enabled it collects results with `lcov`, renders an HTML report with `genhtml` and uploads it as the `artifacts-L1-powermanager` artifact.

## Covered Code

- `plugin/AckController.h`:
  - `Ack`
  - `AckAwait`
  - `AckController`
  - `IsRunning`
  - `Pending`
  - `Reschedule`
  - `Schedule`
  - `TransactionId`
  - `powerState`
  - `revoke`
  - `runHandler`
  - `~AckController`
- `plugin/DeepSleepController.cpp`:
  - `DeepSleepController::Activate`
  - `DeepSleepController::Deactivate`
  - `DeepSleepController::DeepSleepController`
  - `DeepSleepController::GetLastWakeupKeyCode`
  - `DeepSleepController::GetLastWakeupReason`
  - `DeepSleepController::clearAbortDeepSleep`
  - `DeepSleepController::deepSleepTimerWakeup`
  - `DeepSleepController::enterDeepSleepDelayed`
  - `DeepSleepController::enterDeepSleepNow`
  - `DeepSleepController::isAbortDeepSleepRequested`
  - `DeepSleepController::performActivate`
  - `DeepSleepController::read_integer_conf`
  - `DeepSleepController::requestAbortDeepSleep`
  - `DeepSleepController::waitForAbortableDelay`
  - `DeepSleepController::~DeepSleepController`
  - `DeepSleepWakeupSettings::getTZDiffInSec`
  - `DeepSleepWakeupSettings::getWakeupTime`
  - `DeepSleepWakeupSettings::initializeTimeZone`
  - `DeepSleepWakeupSettings::secure_random`
- `plugin/DeepSleepController.h`:
  - `AbortState`
  - `Create`
  - `DeepSleepWakeupSettings`
  - `Elapsed`
  - `IsDeepSleepInProgress`
  - `SetTimeout`
  - `platform`
  - `timeout`
- `plugin/LambdaJob.h`:
  - `Create`
  - `Dispatch`
  - `LambdaJob`
- `plugin/PowerController.cpp`:
  - `PowerController::ActivateDeepSleep`
  - `PowerController::GetNetworkStandbyMode`
  - `PowerController::GetTimeSinceWakeup`
  - `PowerController::GetWakeupSourceConfig`
  - `PowerController::PowerController`
  - `PowerController::Reboot`
  - `PowerController::SetDeepSleepTimer`
  - `PowerController::SetNetworkStandbyMode`
  - `PowerController::SetPowerState`
  - `PowerController::SetWakeupSourceConfig`
  - `PowerController::init`
  - `isSafeRebootArgument`
- `plugin/PowerController.h`:
  - `Create`
  - `GetPowerState`
  - `GetPowerStateBeforeReboot`
  - `platform`
- `plugin/PowerManager.cpp`:
  - `PowerManager::CallbackRevoked`
  - `PowerManager::Deactivated`
  - `PowerManager::Deinitialize`
  - `PowerManager::Information`
  - `PowerManager::Initialize`
  - `PowerManager::PowerManager`
  - `PowerManager::~PowerManager`
- `plugin/PowerManager.h`:
  - `Activated`
  - `Dangling`
  - `Deactivated`
  - `Notification`
  - `OnDeepSleepTimeout`
  - `OnNetworkStandbyModeChanged`
  - `OnPowerModeChanged`
  - `OnPowerModePreChange`
  - `OnRebootBegin`
  - `OnThermalModeChanged`
  - `Revoked`
  - `baseInterface`
  - `~Notification`
- `plugin/PowerManagerImplementation.cpp`:
  - `PowerManagerImplementation::AddPowerModePreChangeClient`
  - `PowerManagerImplementation::DelayPowerModeChangeBy`
  - `PowerManagerImplementation::GetLastWakeupKeyCode`
  - `PowerManagerImplementation::GetLastWakeupReason`
  - `PowerManagerImplementation::GetNetworkStandbyMode`
  - `PowerManagerImplementation::GetOvertempGraceInterval`
  - `PowerManagerImplementation::GetPowerState`
  - `PowerManagerImplementation::GetPowerStateBeforeReboot`
  - `PowerManagerImplementation::GetTemperatureThresholds`
  - `PowerManagerImplementation::GetThermalState`
  - `PowerManagerImplementation::GetTimeSinceWakeup`
  - `PowerManagerImplementation::GetWakeupSourceConfig`
  - `PowerManagerImplementation::PowerManagerImplementation`
  - `PowerManagerImplementation::PowerModePreChangeComplete`
  - `PowerManagerImplementation::Reboot`
  - `PowerManagerImplementation::Register`
  - `PowerManagerImplementation::RemovePowerModePreChangeClient`
  - `PowerManagerImplementation::SetDeepSleepTimer`
  - `PowerManagerImplementation::SetNetworkStandbyMode`
  - `PowerManagerImplementation::SetOvertempGraceInterval`
  - `PowerManagerImplementation::SetPowerState`
  - `PowerManagerImplementation::SetTemperatureThresholds`
  - `PowerManagerImplementation::SetWakeupSourceConfig`
  - `PowerManagerImplementation::Unregister`
  - `PowerManagerImplementation::dispatchDeepSleepTimeoutEvent`
  - `PowerManagerImplementation::dispatchNetworkStandbyModeChangedEvent`
  - `PowerManagerImplementation::dispatchPowerModeChangedEvent`
  - `PowerManagerImplementation::dispatchRebootBeginEvent`
  - `PowerManagerImplementation::dispatchThermalModeChangedEvent`
  - `PowerManagerImplementation::getPowerState`
  - `PowerManagerImplementation::getWakeupSourceConfig`
  - `PowerManagerImplementation::isSyncStateChange`
  - `PowerManagerImplementation::isWakeupSrcEnabled`
  - `PowerManagerImplementation::onDeepSleepFailed`
  - `PowerManagerImplementation::onDeepSleepForThermalChange`
  - `PowerManagerImplementation::onDeepSleepTimerWakeup`
  - `PowerManagerImplementation::onDeepSleepUserWakeup`
  - `PowerManagerImplementation::onThermalTemperatureChanged`
  - `PowerManagerImplementation::powerModePreChangeCompletionHandler`
  - `PowerManagerImplementation::setDevicePowerState`
  - `PowerManagerImplementation::setWakeupSourceConfig`
  - `PowerManagerImplementation::submitPowerModePreChangeEvent`
  - `PowerManagerImplementation::~PowerManagerImplementation`
- `plugin/PowerManagerImplementation.h`:
  - `Create`
  - `Dispatch`
  - `LambdaJob`
  - `~LambdaJob`
- `plugin/PowerUtils.cpp`:
  - `PowerUtils::conv`
  - `PowerUtils::str`
- `plugin/RebootController.cpp`:
  - `RebootController::RebootController`
  - `RebootController::fetchRFCValueInt`
  - `RebootController::heartbeatMsg`
  - `RebootController::scheduleHeartbeat`
  - `RebootController::~RebootController`
- `plugin/RebootController.h`:
  - `IsGraceIntervalExceeded`
  - `IsThresholdExceeded`
  - `SetGraceInterval`
  - `SetThreshold`
  - `Threshold`
  - `graceInterval`
  - `now`
  - `threshold`
- `plugin/Settings.cpp`:
  - `Load`
  - `Save`
  - `Settings::Load`
  - `Settings::Save`
  - `Settings::initDefaults`
  - `Settings::printDetails`
  - `Settings::save`
  - `Size`
  - `conv`
  - `initDefaults`
- `plugin/Settings.h`:
  - `InactiveDuration`
  - `SetDeepSleepTimeout`
  - `SetNwStandbyMode`
  - `SetPowerState`
  - `Settings`
  - `deepSleepTimeout`
  - `magic`
  - `nwStandbyMode`
  - `powerState`
  - `powerStateBeforeReboot`
  - `setMagic`
  - `setVersion`
  - `version`
- `plugin/ThermalController.cpp`:
  - `ThermalController::GetOvertempGraceInterval`
  - `ThermalController::GetTemperatureThresholds`
  - `ThermalController::GetThermalState`
  - `ThermalController::SetOvertempGraceInterval`
  - `ThermalController::SetTemperatureThresholds`
  - `ThermalController::ThermalController`
  - `ThermalController::declockIfNeeded`
  - `ThermalController::deepSleepIfNeeded`
  - `ThermalController::initializeThermalProtection`
  - `ThermalController::isThermalProtectionEnabled`
  - `ThermalController::logThermalShutdownReason`
  - `ThermalController::pollThermalLevels`
  - `ThermalController::read_ConfigProperty`
  - `ThermalController::read_ConfigProps`
  - `ThermalController::rebootIfNeeded`
  - `ThermalController::str`
  - `ThermalController::updateRFCStatus`
  - `ThermalController::~ThermalController`
- `plugin/ThermalController.h`:
  - `Create`
  - `getPowerState`
  - `platform`
- `plugin/hal/DeepSleep.h`:
  - `~IPlatform`
- `plugin/hal/DeepSleepImpl.h`:
  - `DeepSleepImpl`
  - `DeepSleepWakeup`
  - `GetLastWakeupKeyCode`
  - `GetLastWakeupReason`
  - `SetDeepSleep`
  - `conv`
  - `str`
  - `~DeepSleepImpl`
- `plugin/hal/Power.h`:
  - `~IPlatform`
- `plugin/hal/PowerImpl.h`:
  - `GetPowerState`
  - `GetWakeupSrc`
  - `PowerImpl`
  - `SetPowerState`
  - `SetWakeupSrc`
  - `conv`
  - `str`
  - `~PowerImpl`
- `plugin/hal/Thermal.h`:
  - `~IPlatform`
- `plugin/hal/ThermalImpl.h`:
  - `DetemineClockSpeeds`
  - `GetClockSpeed`
  - `GetTemperature`
  - `GetTemperatureThresholds`
  - `SetClockSpeed`
  - `SetTemperatureThresholds`
  - `conv`
  - `uint32_compare`
- `plugin/hal/ThermalMfrImpl.h`:
  - `DetemineClockSpeeds`
  - `GetClockSpeed`
  - `GetTemperature`
  - `GetTemperatureThresholds`
  - `SetClockSpeed`
  - `SetTemperatureThresholds`
  - `conv`
- `powercontroller/power_controller.cpp`:
  - `AddCallbackLocked`
  - `AddPowerModePreChangeClient`
  - `CallbackList`
  - `Connect`
  - `Count`
  - `DeepSleepTimeoutCb`
  - `DelayPowerModeChangeBy`
  - `Disconnect`
  - `GetLastWakeupKeyCode`
  - `GetLastWakeupReason`
  - `GetNetworkStandbyMode`
  - `GetOvertempGraceInterval`
  - `GetPowerState`
  - `GetPowerStateBeforeReboot`
  - `GetTemperatureThresholds`
  - `GetThermalState`
  - `Init`
  - `Instance`
  - `IsActivatedLocked`
  - `NetworkStandbyModeChangedCb`
  - `Notification`
  - `NotifyDeepSleepTimeout`
  - `NotifyNetworkStandbyModeChanged`
  - `NotifyPowerModeChanged`
  - `NotifyPowerModePreChange`
  - `NotifyRebootBegin`
  - `NotifyThermalModeChanged`
  - `OnDeepSleepTimeout`
  - `OnNetworkStandbyModeChanged`
  - `OnPowerModeChanged`
  - `OnPowerModePreChange`
  - `OnRebootBegin`
  - `OnThermalModeChanged`
  - `Operational`
  - `OperationalStateChangeCb`
  - `PIDFileMonitor`
  - `PowerController`
  - `PowerController_AddPowerModePreChangeClient`
  - `PowerController_Connect`
  - `PowerController_DelayPowerModeChangeBy`
  - `PowerController_Disconnect`
  - `PowerController_GetLastWakeupKeyCode`
  - `PowerController_GetLastWakeupReason`
  - `PowerController_GetNetworkStandbyMode`
  - `PowerController_GetOvertempGraceInterval`
  - `PowerController_GetPowerState`
  - `PowerController_GetPowerStateBeforeReboot`
  - `PowerController_GetTemperatureThresholds`
  - `PowerController_GetThermalState`
  - `PowerController_Init`
  - `PowerController_IsOperational`
  - `PowerController_PowerModePreChangeComplete`
  - `PowerController_Reboot`
  - `PowerController_RegisterDeepSleepTimeoutCallback`
  - `PowerController_RegisterNetworkStandbyModeChangedCallback`
  - `PowerController_RegisterOperationalStateChangeCallback`
  - `PowerController_RegisterPowerModeChangedCallback`
  - `PowerController_RegisterPowerModePreChangeCallback`
  - `PowerController_RegisterRebootBeginCallback`
  - `PowerController_RegisterThermalModeChangedCallback`
  - `PowerController_RemovePowerModePreChangeClient`
  - `PowerController_SetDeepSleepTimer`
  - `PowerController_SetNetworkStandbyMode`
  - `PowerController_SetOvertempGraceInterval`
  - `PowerController_SetPowerState`
  - `PowerController_SetTemperatureThresholds`
  - `PowerController_Term`
  - `PowerController_UnRegisterDeepSleepTimeoutCallback`
  - `PowerController_UnRegisterNetworkStandbyModeChangedCallback`
  - `PowerController_UnRegisterOperationalStateChangeCallback`
  - `PowerController_UnRegisterPowerModeChangedCallback`
  - `PowerController_UnRegisterPowerModePreChangeCallback`
  - `PowerController_UnRegisterRebootBeginCallback`
  - `PowerController_UnRegisterThermalModeChangedCallback`
  - `PowerModeChangedCb`
  - `PowerModePreChangeComplete`
  - `PowerModePreChangedCb`
  - `Reboot`
  - `RebootBeginCb`
  - `RegisterCallbackInternal`
  - `RegisterDeepSleepTimeoutCallback`
  - `RegisterNetworkStandbyModeChangedCallback`
  - `RegisterNotificationInternalLocked`
  - `RegisterOperationalStateChangedCallback`
  - `RegisterPowerModeChangedCallback`
  - `RegisterPowerModePreChangeCallback`
  - `RegisterRebootBeginCallback`
  - `RegisterThermalModeChangedCallback`
  - `RegisterThunderNotificationLocked`
  - `RemoveCallbackLocked`
  - `RemovePowerModePreChangeClient`
  - `Run`
  - `Running`
  - `SetDeepSleepTimer`
  - `SetNetworkStandbyMode`
  - `SetOvertempGraceInterval`
  - `SetPowerState`
  - `SetTemperatureThresholds`
  - `Stop`
  - `SubscribeAllNotificationsLocked`
  - `Term`
  - `ThermalModeChangedCb`
  - `UnRegisterCallback`
  - `UnRegisterDeepSleepTimeoutCallback`
  - `UnRegisterNetworkStandbyModeChangedCallback`
  - `UnRegisterOperationalStateChangedCallback`
  - `UnRegisterPowerModeChangedCallback`
  - `UnRegisterPowerModePreChangeCallback`
  - `UnRegisterRebootBeginCallback`
  - `UnRegisterThermalModeChangedCallback`
  - `UnregisterNotificationInternalLocked`
  - `UnregisterThunderNotificationLocked`
  - `UnsubscribeAllNotificationsLocked`
  - `baseInterface`
  - `convert`
  - `handle_inotify_event`
  - `isConnected`
  - `monitorThread`
  - `parsePID`
  - `parseProcessName`
  - `pidChangedCb`
  - `powerStateMap`
  - `readPID`
  - `systemModeMap`
  - `thermalTemperatureMap`
  - `trim`
  - `wakeupReasonMap`
  - `~PIDFileMonitor`
  - `~PowerController`
- `Tests/L1Tests/tests/test_PowerManager.cpp`
- `Tests/L1Tests/tests/test_PowerManagerSettings.cpp`
- `Tests/L1Tests/tests/test_PowerManagerThermalController.cpp`
- `Tests/L1Tests/tests/test_UtilsFile.cpp`
- `Tests/L2Tests/tests/PowerManager_L2Test.cpp`

## Open Queries

- `/tmp/deepSleepWakeupTimer` is described as seconds for activation but minutes when used in wakeup-time computation. Should these usages intentionally interpret the same file differently?
- Are security requirements beyond reboot-argument validation needed for this specification?

## References

- [Project README](../../../README.md)
- [Architecture documentation](../../../ARCHITECTURE.md)
- [Test documentation](../../../Tests/README.md)

## Change History

- [2026-12-06] - openspec-templater - Restructured to match spec template.
- [2026-12-13] - copilot - Replaced Covered Code with every method defined in `plugin/` and `powercontroller/`; added architecture diagram and relationships, operation signatures and examples, security requirement and validation, versioning details, and test and CI documentation.
