// RealisticSensorsTests.Build.cs
// Test-only module containing UE Automation tests for the RealisticSensors plugin.
// Editor type (RealisticSensors.uplugin) — only loaded in editor builds; never ships.
using UnrealBuildTool;
using System.IO;

public class RealisticSensorsTests : ModuleRules
{
    public RealisticSensorsTests(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

        // Disable unity builds for this test module so each test source file compiles
        // independently — better diagnostics on test-side errors and forces tests not
        // to rely on incidental include ordering from neighbors.
        bUseUnity = false;

        // The RADIANCE MODEL lives in RealisticSensors/Private (it is a CPU stage of the
        // sensor, not an API), and ADR-0031's consumer test has to run the SAME model the
        // sensor runs — asserting a reflected-term change against a reimplementation of the
        // balance would be a test of the reimplementation (a fixture copied
        // from the code's own belief cannot fail). One include path, no new module edge.
        PrivateIncludePaths.Add(Path.Combine(ModuleDirectory, "..", "RealisticSensors", "Private"));

        PublicDependencyModuleNames.AddRange(
            new string[]
            {
                "Core",
                "CoreUObject",
                "Engine",
                "RealisticSensors",
            }
        );

        PrivateDependencyModuleNames.AddRange(
            new string[]
            {
                "AutomationController",
                "AutomationTest",
                "UnrealEd",
                // NOT duplicates of RealisticSensors' Public edges: these tests call both modules
                // themselves (FJsonValue, FJsonSerializer; FHttpServerRequest, FHttpPath), and a module
                // links only its own dependencies: without these two this module failed to link, 65
                // unresolved externals (testbed 2.1g, measured).
                "HTTPServer",
                "Json",
                // LandscapeGrassTests builds a grassy landscape by hand (RS ADR-0036).
                "Landscape",
                // DVS.GpuReadback.EachSensorItsOwnFrame.AsyncCapture flushes the render commands between
                // frames, as a frame end does (FlushRenderingCommands).
                "RenderCore",
                // DVS.GpuReadback.OutputPin writes its stimulus into the sensor's render target
                // (FRHICommandListImmediate::UpdateTexture2D).
                "RHI",
                // The actor-name guard tests read the plugin's own source and ADR-0024 from its
                // base directory (IPluginManager).
                "Projects",
                // Api.Bind.EngineReadsTheOverride probes where the engine's HTTP listener really
                // bound, with a TCP connect (ISocketSubsystem).
                "Sockets",
                // Api.StartRecording.PlacedBlueprintAsksForFresh reads the call node of StartRecording in the
                // placed BP_SensorWorldSubsystem (UK2Node_CallFunction).
                "BlueprintGraph",
                // BranchMode.DrawnSlotsOnly and .SceneHashCost build meshes of several slots, some drawn by no section,
                // one with Nanite data (UStaticMeshDescription, FPolygonGroupID).
                "MeshDescription",
                "StaticMeshDescription",
                // Thermal.Labelled.Sequence drives a car by a Level Sequence it makes.
                "LevelSequence",
                "MovieScene",
                "MovieSceneTracks",
                "Niagara",
            }
        );
    }
}
