// The switch that skips the main game viewport's world render (perf 3b): rs.MainViewport.Render.

#pragma once

#include "CoreMinimal.h"
#include "Misc/Optional.h"
#include "UObject/WeakObjectPtrTemplates.h"

class UGameViewportClient;
class UWorld;

/**
 * rs.MainViewport.Render (default 1). At 0 the game viewport's world is not rendered: the engine's
 * own UGameViewportClient::bDisableWorldRendering, which skips BeginRenderingViewFamily for the
 * player views (GameViewportClient.cpp, UGameViewportClient::Draw) and clears the window instead.
 * RS's sensors capture explicitly (CaptureScene) and still run. Opt-in, for off-screen runs where
 * nobody watches the window: a live or debug view is unchanged at the default.
 *
 * NOTE: the flag skips more than the main view (UE 5.8 engine source):
 * - the world's DEFERRED scene captures stop: a SceneCapture2D or SceneCaptureCube component with
 *   Capture Every Frame or capture-on-movement is updated from the main view's render
 *   (SceneRendering.cpp, SceneCaptureUpdateDeferredCapturesInternal before the view's scene
 *   renderers), so with the flag set a host's own render-target captures freeze (a Tempo host's
 *   cameras and brightness meter, for one). RS's sensors are not deferred captures.
 * - level streaming loads as if the game were not playing yet: UWorld::AllowLevelLoadRequests
 *   counts the world as playing only while its game viewport renders (World.cpp), so the in-match
 *   request limits are lifted.
 *
 * NOTE: the cube sensor's images change with the main view off (17-54% of each face's pixels on the
 * testbed's S09, frame 0 identical, each mode repeatable). Every other sensor measured wrote the
 * same bytes (README "Off-screen runs"). MEASURED (testbed perf 3b part 2, 2026-11-13): the faces
 * render into the shared scene textures, whose size is the largest view of recent frames (engine
 * SceneTextures.cpp, FSceneTextureExtentState), the main view's included; anti-aliasing and the
 * tonemapper's 8-bit dither account for most of the difference (with both off, 171 of 270 face
 * images still differed, by at most one level). Pinned with
 * r.SceneRenderTargetResizeMethodForceOverride 1 + r.SceneRenderTargetResizeMethod 1, the cube is the
 * same with the switch on or off, but differs from today's default, so RS does not set it. Hence the
 * Warning (NoteCubeCapture) and the record in sensor_config.json (FSensorOutput::AddProvenance).
 *
 * What is recorded is the sensor world's OWN viewport flag (IsWorldRenderSkipped), not this
 * switch: the switch sets only GEngine->GameViewport (the last world context's, so one PIE client
 * of several), and a Blueprint's SetEnableWorldRendering or a loading screen sets the same flag.
 *
 * RS writes the flag only on its own account: at 0 it sets it on the viewport it finds and
 * remembers that viewport; back at 1 it clears it on THAT viewport only. A viewport some other
 * code disabled is never re-enabled by RS, and at the default RS never writes the flag at all.
 */
class REALISTICSENSORS_API FRsMainViewportSwitch
{
public:
    /** Start applying the console variable every engine frame (the module's startup). */
    static void Startup();
    /** Stop applying it (the module's shutdown). A viewport RS disabled is left as it is: the
     *  engine has purged every UObject by then (FEngineLoop::Exit runs AppPreExit's StaticExit
     *  before UnloadModulesAtShutdown). */
    static void Shutdown();

    /** What the switch remembers between frames. */
    struct FState
    {
        /** The viewport whose world RS turned off. */
        TWeakObjectPtr<UGameViewportClient> DisabledByRs;
        /** The console variable's value at the last step; unset before the first. */
        TOptional<bool> LastRender;
    };

    /** Whether World's own game viewport skips its world render now (its bDisableWorldRendering),
     *  whoever set it. What sensor_config.json records (`main_viewport_rendered`: false then, true
     *  otherwise) and what the cube's Warning reads.
     *  @param World  The sensor's world; null, or a world with no game viewport (a test world, a
     *                commandlet, an editor world), reads as not skipped.
     *  @return true while World's game viewport skips the world render. */
    static bool IsWorldRenderSkipped(const UWorld* World);

    /** A cube sensor of World is capturing: while World's game viewport skips its world render,
     *  logs a Warning that the cube's images differ from main-view-on images, once per viewport
     *  until a cube capture sees that viewport render again. Game thread.
     *  @param World  The cube sensor's world. */
    static void NoteCubeCapture(const UWorld* World);

    /** One step of the switch, the per-frame ticker's body (public for the tests).
     *  @param Viewport  The game viewport now (GEngine->GameViewport), or null (an editor with no PIE).
     *  @param bRender   The console variable's value: false skips the world render.
     *  @param State     What RS turned off before; updated.
     *  @return true when this step changed a viewport's flag. */
    static bool Apply(UGameViewportClient* Viewport, bool bRender, FState& State);

    /** The console variable's value at this step: when it differs from the last step's while a
     *  recording's configs are written, logs a Warning, once per change, that those configs keep
     *  the state their session started with (the ticker's body, public for the tests).
     *  @param bRender          The console variable's value now.
     *  @param bRecordingActive A running session has written its sensor_config.json
     *                          (FSensorOutput::HasRunningSessionConfigs).
     *  @param State            The last step's value; updated.
     *  @return true when it logged the Warning. */
    static bool NoteSwitchValue(bool bRender, bool bRecordingActive, FState& State);
};
