// The base of the tests that judge RS's own log lines only, and the rule it judges them by: for a test
// that runs where another plugin's code logs too (a second game world, a PIE session).
// Test of the rule: RealisticSensors.LandscapeGrass.JudgesRsLinesOnly.
#pragma once

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Templates/UniquePtr.h"

namespace RealisticSensorsTests
{
    /** A log line that is RS's own although its category is not one of RS's.
     *  - An ensure is reported under LogOutputDevice whoever failed it. Its own line —
     *    `Ensure condition failed: <expr> [File:<path>] [Line: N]` — names the source file, and
     *    RS's are under Source/RealisticSensors/ or Source/RealisticSensorsTests/ (the modules of
     *    this plugin; a module merely named RealisticSensors<Something> is another plugin's) —
     *    whether the path is absolute or starts at the plugin's Source folder. The
     *    call stack under it is NOT judged: a foreign ensure failed while an RS test or an RS
     *    subsystem is on the stack lists RS frames too.
     *  - RS logs one Warning under LogTemp (UBandedClimateProfile's degenerate band); it is
     *    known by its first word. */
    enum class ERsLineOutsideRsCategories { NotRs, Ensure, LogTemp };

    inline ERsLineOutsideRsCategories ClassifyOutsideRsCategories(const FName& Category, const TCHAR* Text)
    {
        static const FName LogOutputDeviceName(TEXT("LogOutputDevice"));
        static const FName LogTempName(TEXT("LogTemp"));
        const FString Line(Text);
        if (Category == LogOutputDeviceName && Line.Contains(TEXT("Ensure condition failed:")))
        {
            // "[File:" is followed by the path as the compiler was given it: absolute, or relative
            // to the plugin ("Source/RealisticSensors/..."). So the module folder counts where it
            // starts the path or follows a separator.
            const FString Path = Line.Replace(TEXT("\\"), TEXT("/"));
            for (const TCHAR* Module : { TEXT("Source/RealisticSensors/"), TEXT("Source/RealisticSensorsTests/") })
            {
                for (int32 At = Path.Find(Module); At != INDEX_NONE; At = Path.Find(Module, ESearchCase::IgnoreCase, ESearchDir::FromStart, At + 1))
                {
                    if (At == 0 || Path[At - 1] == TEXT('/') || Path[At - 1] == TEXT(':'))
                    {
                        return ERsLineOutsideRsCategories::Ensure;
                    }
                }
            }
            return ERsLineOutsideRsCategories::NotRs;
        }
        if (Category == LogTempName && Line.StartsWith(TEXT("UBandedClimateProfile ")))
        {
            return ERsLineOutsideRsCategories::LogTemp;
        }
        return ERsLineOutsideRsCategories::NotRs;
    }

    /** Base of the tests that run where code that is not RS's logs: two game worlds alive at once
     *  (LandscapeGrass.OneHolderPerProcess and RefusedHandoverKeepsHold; the ActorNames.SharedNotHeld
     *  tests that index a second world's level; Thermal.ColdStartScope.GoneWorldScopeDoesNothing) and a
     *  real PIE session on the project's startup map
     *  (LandscapeGrass.PieStopRestores). A project's other plugins may log an Error, or fail an
     *  ensure, when a second world or a PIE session is created (Tempo's UTempoActorLabeler fails
     *  one, "Handle delegate was already bound to another object", for the second world's service
     *  handlers); that is not these tests' finding, and the framework fails a test on any Error line
     *  it captures. What these tests judge, exactly:
     *   - every line in one of RS's own log categories, through the framework
     *     (ShouldCaptureLogCategory): an RS Error fails the test, an expected one is matched;
     *   - an ensure failed in RS's own source, and RS's two LogTemp Warnings
     *     (ClassifyOutsideRsCategories), through WatchRsLines: the ensure is a test Error;
     *   - the test's own assertions, as everywhere (they are not log lines).
     *  Not judged: any other line — an Error or an ensure of another plugin or of the engine.
     *  NOTE: categories by NAME, because most of them are file-static; a new RS category is not
     *  judged by these tests until it is listed.
     *  Test of the rule itself: RealisticSensors.LandscapeGrass.JudgesRsLinesOnly. */
    class FRSJudgesOwnLogLinesTest : public FAutomationTestBase
    {
    public:
        using FAutomationTestBase::FAutomationTestBase;
        virtual bool ShouldCaptureLogCategory(const FName& Category) const override
        {
            static const TSet<FName> Own = {
                TEXT("LogRealisticSensors"), TEXT("LogThermalWorld"), TEXT("LogRsApi"), TEXT("LogRsApiHandlers"),
                TEXT("LogRsSunDriver"), TEXT("LogRsMeshSun"), TEXT("LogRsMeshSunBake"), TEXT("LogRSSequencer") };
            return Own.Contains(Category);
        }

        /** From here until StopWatchingRsLines, RS's lines outside RS's categories reach this test.
         *  A latent test stops in its last command; one that never gets there leaves a watch that
         *  does nothing (it acts only while this test is the running one). */
        void WatchRsLines() { Watch = MakeUnique<FWatch>(*this); }
        void StopWatchingRsLines() { Watch.Reset(); }

    private:
        struct FWatch : public FOutputDevice
        {
            explicit FWatch(FAutomationTestBase& InTest) : Test(InTest) { GLog->AddOutputDevice(this); }
            virtual ~FWatch() override { GLog->RemoveOutputDevice(this); }
            // Serialized to inside the logging call, on the logging thread (not buffered to a later tick).
            virtual bool CanBeUsedOnMultipleThreads() const override { return true; }
            virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override
            {
                // Game thread only: RS's session path runs there, and AddError below logs again.
                if (bAdding || !IsInGameThread() || FAutomationTestFramework::Get().GetCurrentTest() != &Test)
                {
                    return;
                }
                const ERsLineOutsideRsCategories Kind = ClassifyOutsideRsCategories(Category, V);
                if (Kind == ERsLineOutsideRsCategories::NotRs)
                {
                    return;
                }
                TGuardValue<bool> Guard(bAdding, true);
                if (Kind == ERsLineOutsideRsCategories::Ensure)
                {
                    Test.AddError(FString::Printf(TEXT("an ensure failed in RS's own source: %s"), V));
                }
                else if (Verbosity == ELogVerbosity::Error)
                {
                    Test.AddError(FString::Printf(TEXT("%s: %s"), *Category.ToString(), V));
                }
                else if (Verbosity == ELogVerbosity::Warning)
                {
                    Test.AddWarning(FString::Printf(TEXT("%s: %s"), *Category.ToString(), V));
                }
            }
            FAutomationTestBase& Test;
            bool bAdding = false;
        };
        TUniquePtr<FWatch> Watch;
    };
}
