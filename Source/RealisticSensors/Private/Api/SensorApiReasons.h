// SensorApiReasons.h
//
// Every `error.data.reason` the RS JSON-RPC server sends, in one place (testbed 2.1d A1). A reason
// names what went wrong in words a client branches on; the code says which family it is in. The
// schema's definitions.error_data describes each one, the codes it comes with and any keys it
// carries beside `reason` and `field`. rs_client tests/test_schema_contract.py parses THIS file —
// one inline constexpr TCHAR* constant per line, in the shape below — and fails when this list and
// the schema's differ.
#pragma once

#include "CoreMinimal.h"

namespace RsReason
{
    // ---- the request itself: headers, envelope, dispatch (SensorApiSubsystem.cpp) ----
    inline constexpr const TCHAR* BrowserOrigin       = TEXT("browser_origin");
    inline constexpr const TCHAR* ContentType         = TEXT("content_type");
    inline constexpr const TCHAR* Unauthorized        = TEXT("unauthorized");
    inline constexpr const TCHAR* BodyTooLarge        = TEXT("body_too_large");
    inline constexpr const TCHAR* ParseError          = TEXT("parse_error");
    inline constexpr const TCHAR* BatchUnsupported    = TEXT("batch_unsupported");
    inline constexpr const TCHAR* InvalidEnvelope     = TEXT("invalid_envelope");
    inline constexpr const TCHAR* MethodNotFound      = TEXT("method_not_found");
    inline constexpr const TCHAR* UnknownParam        = TEXT("unknown_param");
    inline constexpr const TCHAR* ParamsNotObject     = TEXT("params_not_object");
    inline constexpr const TCHAR* NoResult            = TEXT("no_result");
    inline constexpr const TCHAR* SchemaUnavailable   = TEXT("schema_unavailable");

    // ---- params a handler refuses (-32602) ----
    inline constexpr const TCHAR* ParamMissing        = TEXT("param_missing");
    inline constexpr const TCHAR* ParamInvalid        = TEXT("param_invalid");
    inline constexpr const TCHAR* ParamCombination    = TEXT("param_combination");
    inline constexpr const TCHAR* ConfigKeyNotSettable = TEXT("config_key_not_settable");
    inline constexpr const TCHAR* HostAmbiguous       = TEXT("host_ambiguous");
    inline constexpr const TCHAR* NameLocked          = TEXT("name_locked");
    inline constexpr const TCHAR* StepCapExceeded     = TEXT("step_cap_exceeded");
    inline constexpr const TCHAR* OutputPathRefused   = TEXT("output_path_refused");
    inline constexpr const TCHAR* ContextRefused      = TEXT("context_refused");

    // ---- the world refuses (RS codes, and -32602 / -32603 where the schema says so) ----
    inline constexpr const TCHAR* ActorNotFound       = TEXT("actor_not_found");
    inline constexpr const TCHAR* SensorNotFound      = TEXT("sensor_not_found");
    inline constexpr const TCHAR* TypeNotRegistered   = TEXT("type_not_registered");
    inline constexpr const TCHAR* ConfigPathInvalid   = TEXT("config_path_invalid");
    inline constexpr const TCHAR* RecordingActive     = TEXT("recording_active");
    inline constexpr const TCHAR* SessionMismatch     = TEXT("session_mismatch");
    inline constexpr const TCHAR* CaptureRefused      = TEXT("capture_refused");
    inline constexpr const TCHAR* StartRefused        = TEXT("start_refused");
    inline constexpr const TCHAR* LandscapeGrassRefused = TEXT("landscape_grass_refused");
    inline constexpr const TCHAR* FreshRefused        = TEXT("fresh_refused");
    inline constexpr const TCHAR* SessionFolderInUse  = TEXT("session_folder_in_use");
    inline constexpr const TCHAR* NotASceneComponent  = TEXT("not_a_scene_component");
    inline constexpr const TCHAR* NameInUse           = TEXT("name_in_use");
    inline constexpr const TCHAR* ControllerSettingsDiffer = TEXT("controller_settings_differ");
    inline constexpr const TCHAR* NoRootComponent     = TEXT("no_root_component");
    inline constexpr const TCHAR* CreateFailed        = TEXT("create_failed");
    inline constexpr const TCHAR* RegistryEmpty       = TEXT("registry_empty");
    inline constexpr const TCHAR* LevelOwnedElsewhere = TEXT("level_owned_elsewhere");
    inline constexpr const TCHAR* ActorNotControllable = TEXT("actor_not_controllable");
    inline constexpr const TCHAR* ClockOwnedElsewhere = TEXT("clock_owned_elsewhere");
    inline constexpr const TCHAR* SessionFixed        = TEXT("session_fixed");
    inline constexpr const TCHAR* PresetOwned         = TEXT("preset_owned");
    inline constexpr const TCHAR* VolumeNotFound      = TEXT("volume_not_found");
    inline constexpr const TCHAR* NoClimateProfile    = TEXT("no_climate_profile");
    inline constexpr const TCHAR* ExecDisabled        = TEXT("exec_disabled");

    // ---- the server could not do it (-32603) ----
    inline constexpr const TCHAR* NoWorld             = TEXT("no_world");
    inline constexpr const TCHAR* SubsystemUnavailable = TEXT("subsystem_unavailable");
    inline constexpr const TCHAR* ExportDrainTimeout  = TEXT("export_drain_timeout");
    inline constexpr const TCHAR* TargetRefused       = TEXT("target_refused");
    inline constexpr const TCHAR* NoController        = TEXT("no_controller");
    inline constexpr const TCHAR* NotASensor          = TEXT("not_a_sensor");
    inline constexpr const TCHAR* CommandNotHandled   = TEXT("command_not_handled");
    inline constexpr const TCHAR* ReplySchema         = TEXT("reply_schema");
}
