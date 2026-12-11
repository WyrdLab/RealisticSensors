// rs.MainViewport.Render: skip the main game viewport's world render (perf 3b). MainViewportSwitch.h says what it
// does and what it leaves alone.

#include "Core/MainViewportSwitch.h"
#include "Core/LogCategories.h"
#include "Core/SensorOutput.h"
#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"

static TAutoConsoleVariable<int32> CVarRsMainViewportRender(
    TEXT("rs.MainViewport.Render"),
    1,
    TEXT("1 (default): the game viewport renders the world as usual. 0: it does not (the engine's ")
    TEXT("UGameViewportClient::bDisableWorldRendering, on GEngine->GameViewport) -- the window shows nothing. ")
    TEXT("For off-screen runs: saves the main view's render-thread and GPU time. RS's sensors capture explicitly ")
    TEXT("and still run, but the flag also stops the world's DEFERRED scene captures (SceneCapture components with ")
    TEXT("Capture Every Frame or capture on movement: a host's own render-target cameras freeze) and lifts the ")
    TEXT("engine's in-match level-streaming limits. CAVEAT: the cube sensor's images change with it off (17-54% of ")
    TEXT("each face's pixels on a test map: the scene-texture size follows the main view); every other sensor ")
    TEXT("measured writes the same bytes. A sensor_config.json records main_viewport_rendered: false when its ")
    TEXT("world's game viewport skipped the world render as its session's config was built: set the switch before ")
    TEXT("a recording starts. Set at startup ([ConsoleVariables] rs.MainViewport.Render=0 in an engine ini, or ")
    TEXT("-ini:Engine:[ConsoleVariables]:rs.MainViewport.Render=0) or from the console."),
    ECVF_Default);

namespace
{
    FTSTicker::FDelegateHandle GTickerHandle;
    FRsMainViewportSwitch::FState GState;
    // The viewports a cube capture has warned about in their current off period (dropped when a cube capture
    // sees one render again, or when it is gone).
    TArray<TWeakObjectPtr<UGameViewportClient>> GCubeWarned;
}

bool FRsMainViewportSwitch::IsWorldRenderSkipped(const UWorld* World)
{
    const UGameViewportClient* Viewport = World ? World->GetGameViewport() : nullptr;
    return Viewport && Viewport->bDisableWorldRendering;
}

void FRsMainViewportSwitch::NoteCubeCapture(const UWorld* World)
{
    UGameViewportClient* Viewport = World ? World->GetGameViewport() : nullptr;
    GCubeWarned.RemoveAllSwap([](const TWeakObjectPtr<UGameViewportClient>& Warned) { return !Warned.IsValid(); });
    if (!Viewport)
    {
        return;
    }
    if (!Viewport->bDisableWorldRendering)
    {
        GCubeWarned.RemoveSwap(Viewport);
        return;
    }
    if (GCubeWarned.Contains(Viewport))
    {
        return;
    }
    GCubeWarned.Add(Viewport);
    UE_LOG(LogRealisticSensors, Warning,
        TEXT("A cube sensor is capturing while its world's game viewport skips the world render ")
        TEXT("(rs.MainViewport.Render 0, or bDisableWorldRendering set by other code): its images differ from ")
        TEXT("main-view-on images (17-54%% of each face's pixels on a test map: the scene-texture size follows the ")
        TEXT("main view). Do not compare cube captures across the two settings (RS README \"Off-screen runs\")."));
}

bool FRsMainViewportSwitch::Apply(UGameViewportClient* Viewport, bool bRender, FState& State)
{
    if (bRender)
    {
        UGameViewportClient* Disabled = State.DisabledByRs.Get();
        State.DisabledByRs.Reset();
        if (Disabled && Disabled->bDisableWorldRendering)
        {
            Disabled->bDisableWorldRendering = false;
            UE_LOG(LogRealisticSensors, Log, TEXT("rs.MainViewport.Render 1: the game viewport renders the world again"));
            return true;
        }
        return false;
    }
    // Only a viewport that renders now is RS's to turn off (and to turn back on later).
    if (!Viewport || Viewport->bDisableWorldRendering)
    {
        return false;
    }
    Viewport->bDisableWorldRendering = true;
    State.DisabledByRs = Viewport;
    UE_LOG(LogRealisticSensors, Log,
        TEXT("rs.MainViewport.Render 0: the game viewport does not render the world (sensor captures still do)"));
    return true;
}

bool FRsMainViewportSwitch::NoteSwitchValue(bool bRender, bool bRecordingActive, FState& State)
{
    const bool bChanged = State.LastRender.IsSet() && State.LastRender.GetValue() != bRender;
    State.LastRender = bRender;
    if (!bChanged || !bRecordingActive)
    {
        return false;
    }
    // NOTE: the configs of a running session keep the viewport state of their first config (FSensorOutput::
    // AddProvenance pins it per session), so a change now reaches none of them.
    UE_LOG(LogRealisticSensors, Warning,
        TEXT("rs.MainViewport.Render changed to %d during a recording: the sensor_config.json files of the running ")
        TEXT("session(s) record the main view's state at their start (main_viewport_rendered), not this change. Set ")
        TEXT("the switch before a recording starts."), bRender ? 1 : 0);
    return true;
}

void FRsMainViewportSwitch::Startup()
{
    if (GTickerHandle.IsValid())
    {
        return;
    }
    // Every frame, so a viewport made later (a PIE session, a map's) is covered; the step is a cvar read and a few
    // compares unless something changes.
    GTickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([](float)
    {
        const bool bRender = CVarRsMainViewportRender.GetValueOnGameThread() != 0;
        NoteSwitchValue(bRender, FSensorOutput::HasRunningSessionConfigs(), GState);
        Apply(GEngine ? GEngine->GameViewport.Get() : nullptr, bRender, GState);
        return true;
    }), 0.0f);
}

void FRsMainViewportSwitch::Shutdown()
{
    if (GTickerHandle.IsValid())
    {
        FTSTicker::GetCoreTicker().RemoveTicker(GTickerHandle);
        GTickerHandle.Reset();
    }
}
