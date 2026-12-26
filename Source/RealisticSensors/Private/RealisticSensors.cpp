#include "RealisticSensors.h"
#include "Misc/Paths.h"
#include "ShaderCore.h"
#include "Interfaces/IPluginManager.h"
#include "Control/ThermalEnvRunFile.h"
#include "Control/ThermalWorldSubsystem.h"   // UseRecipePaths
#include "Core/LogCategories.h"
#include "Core/MainViewportSwitch.h"
#include "Core/SensorCoreTypes.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorFileSink.h"
#include "Core/SensorFrameWorker.h"
#include "Core/RecycledArrays.h"
#include "Utilities/RsActorNames.h"
#if WITH_EDITOR
#include "UObject/ICookInfo.h"

namespace
{
    FDelegateHandle GCookRecipesHandle;

    /** Every cook takes the recipes for objects in use along (RS ADR-0062): they are named by a path, and what is only named by
     *  one no cook finds. */
    void CookUseRecipes(UE::Cook::ICookInfo&, TArray<UE::Cook::FPackageCookRule>& Rules)
    {
        for (const FSoftObjectPath& Path : UThermalWorldSubsystem::UseRecipePaths())
        {
            Rules.Add(UE::Cook::FPackageCookRule{ Path.GetLongPackageFName(), FName(TEXT("RealisticSensors")), UE::Cook::EPackageCookRule::AddToCook });
        }
    }
}
#endif

void FRealisticSensorsModule::StartupModule()
{
    // A queued export may create the export pool: re-armed here in case this module was shut
    // down and started again in one process (ShutdownModule leaves it unavailable).
    FSensorExportUtils::StartupExportPool();
    // Likewise the frame worker pool (perf 3d): a submitted frame may create it.
    FSensorFrameWorker::StartupPool();
    // And the recycler of whole-picture arrays (testbed perf 4 step 2): a Give keeps again.
    RS::RecycledArrays::Startup();

    // Register shader directory for compute shaders
    // Try multiple approaches to find the shader directory
    FString ShaderDir;

    // First try: Plugin manager (for installed plugins)
    TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("RealisticSensors"));
    if (Plugin.IsValid())
    {
        ShaderDir = FPaths::Combine(Plugin->GetBaseDir(), TEXT("Shaders"));
    }

    // Fallback: Project plugins directory
    if (ShaderDir.IsEmpty() || !FPaths::DirectoryExists(ShaderDir))
    {
        ShaderDir = FPaths::Combine(FPaths::ProjectPluginsDir(), TEXT("RealisticSensors"), TEXT("Shaders"));
    }

    if (FPaths::DirectoryExists(ShaderDir))
    {
        AddShaderSourceDirectoryMapping(TEXT("/RealisticSensors"), ShaderDir);
        UE_LOG(LogRealisticSensors, Log, TEXT("RealisticSensors: Registered shader directory: %s"), *ShaderDir);
    }
    else
    {
        UE_LOG(LogRealisticSensors, Warning, TEXT("RealisticSensors: Could not find shader directory"));
    }

    IConsoleVariable* CustomDepthCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.CustomDepth"));
    if (CustomDepthCVar && CustomDepthCVar->GetInt() < 3)
    {
        CustomDepthCVar->Set(3);
        UE_LOG(LogRealisticSensors, Log, TEXT("RealisticSensors: Enabled CustomDepth with Stencil (r.CustomDepth=3)"));
    }

    // The file sink: every sink list defaults to it. Other modules register their own sinks
    // at their own startup.
    FSensorSinkRegistry::Get().Register(FName(RS::FileSinkName),
        []() -> FSensorSinkRef { return MakeShared<FFileSink, ESPMode::ThreadSafe>(); });

    // Actor names (ADR-0024), editor builds: a level's dropped sublevels are looked for as its
    // world is initialized, before the editor's map load collects the only trace of them.
    FRsActorNames::StartupEditorHooks();
#if WITH_EDITOR
    GCookRecipesHandle = UE::Cook::FDelegates::ModifyCook.AddStatic(&CookUseRecipes);
#endif

    // The run file `-RSEnvironment=<path>` (RS ADR-0048 decision 8), read once per process, here: a
    // missing file or bad JSON is known before any world exists, and quits the engine with a failure code.
    RS::Thermal::EnvRunFile::ReadCommandLine();

    // rs.MainViewport.Render (perf 3b): applied every frame from here on; at its default it writes nothing.
    FRsMainViewportSwitch::Startup();
}

void FRealisticSensorsModule::ShutdownModule()
{
    FRsMainViewportSwitch::Shutdown();
    FRsActorNames::ShutdownEditorHooks();
#if WITH_EDITOR
    UE::Cook::FDelegates::ModifyCook.Remove(GCookRecipesHandle);
#endif

    // The frame worker pool's threads are this module's too: the frames they had not started are
    // computed first, then they are taken down (before the export pool: nothing is lost either way,
    // a frame's function never exports).
    FSensorFrameWorker::ShutdownPool();

    // The export pool's threads are this module's: write what is queued, then take them down
    // before the module's code can go away under them (RS ADR-0041).
    FSensorExportUtils::ShutdownExportPool();

    // The recycler's idle arrays are this module's memory: freed once the frames and exports above have let theirs
    // go; a Give after this frees.
    RS::RecycledArrays::Shutdown();
    FSensorSinkRegistry::Get().Unregister(FName(RS::FileSinkName));
}

IMPLEMENT_MODULE(FRealisticSensorsModule, RealisticSensors)
