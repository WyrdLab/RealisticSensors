// RAII: hold a test world's owner-physics clock (UThermalWorldSubsystem::SetOwnerPhysicsClock) at
// one mode for the duration of a test.
#pragma once

#include "CoreMinimal.h"
#include "Control/ThermalWorldSubsystem.h"

namespace RealisticSensorsTests
{
    /** Sets `Mode` on construction and puts back the value it found on destruction.
     *  The option's START value is `Config`: a project may set it in its DefaultGame.ini
     *  ([/Script/RealisticSensors.ThermalWorldSubsystem] OwnerPhysicsClock=WorldSeconds), and every
     *  test world then starts in that mode. A test whose assertions depend on a mode sets it here
     *  instead of assuming the class default.
     *  Declare it after the world fixture, so it goes first; and keep both ends outside a recording
     *  session — a CHANGE while one is active logs a Warning (the setter's). */
    struct FScopedOwnerPhysicsClock
    {
        FScopedOwnerPhysicsClock(UThermalWorldSubsystem& InSubsys, EThermalOwnerPhysicsClock Mode)
            : Subsys(&InSubsys), Saved(InSubsys.GetOwnerPhysicsClock())
        {
            InSubsys.SetOwnerPhysicsClock(Mode);
        }
        ~FScopedOwnerPhysicsClock()
        {
            if (UThermalWorldSubsystem* S = Subsys.Get()) { S->SetOwnerPhysicsClock(Saved); }
        }
        FScopedOwnerPhysicsClock(const FScopedOwnerPhysicsClock&) = delete;
        FScopedOwnerPhysicsClock& operator=(const FScopedOwnerPhysicsClock&) = delete;

    private:
        TWeakObjectPtr<UThermalWorldSubsystem> Subsys;
        EThermalOwnerPhysicsClock Saved;
    };
}
