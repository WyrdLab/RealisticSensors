// RealisticSensors.Build.cs
using UnrealBuildTool;
using System.IO;

public class RealisticSensors : ModuleRules
{
    public RealisticSensors(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

        // No extra include paths: UBT adds Public/ and Private/, and every include of an RS header names
        // its path from there ("Core/SensorInterface.h"), in this module, its tests and its consumers.

        PublicDependencyModuleNames.AddRange(
            new string[]
            {
                "Core",
                "CoreUObject",
                "Engine",
                "RenderCore",
                "RHI",
                "DeveloperSettings", // URsThermalBranchSettings (Public/Thermal/ThermalBranchSettings.h)
                "MovieScene",       // RSWiredSpawnableBinding: custom spawnable bindings
                "MovieSceneTracks", // UMovieSceneSpawnableActorBinding base class
                // PUBLIC, deliberately: USensorApiSubsystem's public API (Public/Api/SensorApiSubsystem.h)
                // is spelled in their types: RegisterMethod / InvokeMethod take FJsonObject, and
                // HandleRpcRequest / IsAuthorized take FHttpServerRequest and FHttpResultCallback (a
                // typedef, so the header must include it). Every module that includes the header needs
                // both, so they are declared here once rather than by each includer.
                "Json",
                "HTTPServer",
            }
        );

        PrivateDependencyModuleNames.AddRange(
            new string[]
            {
                "ImageWrapper",
                "Renderer",
                "Projects",        // IPluginManager: Private/RealisticSensors.cpp, Private/Api/RsJsonSchema
                "Niagara",         // LiDAR scan preview; Public/LiDARSensors/LiDARSensor.h only forward-declares
                "JsonUtilities",   // no public header includes it
                "AssetRegistry",   // ADR-0020: editor Scan & Assign utility (WITH_EDITOR)
                "Landscape",       // ADR-0036: deterministic landscape grass (ALandscapeProxy::UpdateGrass)
            }
        );

        // Rays for the mirrors (Private/CameraSensors/Segmentation/Thermal/ThermalMirrorRays.cpp, the one file that needs it):
        // the delegate by which a plugin says that it needs the ray tracing scene is in a private header of the renderer.
        PrivateIncludePaths.Add(Path.Combine(GetModuleDirectory("Renderer"), "Private"));
        PrivateIncludePaths.Add(Path.Combine(GetModuleDirectory("Renderer"), "Internal"));

        // The scene tool's measure of a material's mean colour (Private/Thermal/ThermalColourMeasure.cpp, MeanOwnColour):
        // the baking is an editor-only module, loaded when first asked for, so nothing is linked to it; the mesh it draws on
        // is made of the other two.
        if (Target.bBuildEditor)
        {
            PrivateDependencyModuleNames.AddRange(new string[] { "MeshDescription", "StaticMeshDescription" });
            PrivateIncludePathModuleNames.Add("MaterialBaking");
            DynamicallyLoadedModuleNames.Add("MaterialBaking");
        }

        // The RPC server loads its schema at start and checks every call against it; without the
        // file it does not start (USensorApiSubsystem::LoadSchema, testbed 2.1d D1). Staged for a
        // packaged build at the same place under the plugin's base dir as in the editor, which is
        // where FRsJsonSchema::DefaultPath() looks.
        RuntimeDependencies.Add(Path.Combine("$(PluginDir)", "Schema", "rs_api.schema.json"));
    }
}
