// Module entry for the RealisticSensorsTests automation-test module.
// Tests live under Private/Tests/ and self-register via UE's automation framework
// (`IMPLEMENT_SIMPLE_AUTOMATION_TEST` macros). The module itself does one thing: it clears the
// tests' output root before each test session.
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"

DEFINE_LOG_CATEGORY_STATIC(LogRealisticSensorsTests, Log, All);

namespace
{
    /** Saved/RealisticSensorsTests: the one folder tests write to (relative "RealisticSensorsTests" output
     *  paths resolve here, FSensorInterfaceUtils::ResolveOutputPath). Never Saved/RealisticSensors, the real
     *  output root that stage runs and rsviewer read. */
    FString TestOutputRoot()
    {
        return FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("RealisticSensorsTests")));
    }
}

class FRealisticSensorsTestsModule : public IModuleInterface
{
public:
    virtual void StartupModule() override
    {
        // NOTE: cleared at the START of a session, not the end, so a failed run's output stays to be read.
        // Without this the folder only grows, and a stale file can be read as this run's output.
        BeforeAllTests = FAutomationTestFramework::Get().OnBeforeAllTestsEvent.AddLambda([]()
        {
            const FString Root = TestOutputRoot();
            if (!IFileManager::Get().DirectoryExists(*Root))
            {
                return;
            }
            if (IFileManager::Get().DeleteDirectory(*Root, /*RequireExists*/ false, /*Tree*/ true))
            {
                UE_LOG(LogRealisticSensorsTests, Display, TEXT("Cleared the test output root %s"), *Root);
            }
            else
            {
                UE_LOG(LogRealisticSensorsTests, Warning, TEXT("Could not clear the test output root %s"), *Root);
            }
        });
    }

    virtual void ShutdownModule() override
    {
        FAutomationTestFramework::Get().OnBeforeAllTestsEvent.Remove(BeforeAllTests);
    }

private:
    FDelegateHandle BeforeAllTests;
};

IMPLEMENT_MODULE(FRealisticSensorsTestsModule, RealisticSensorsTests);
