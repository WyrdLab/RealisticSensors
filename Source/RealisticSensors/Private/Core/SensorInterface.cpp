#include "Core/SensorInterface.h"
#include "Core/SensorInterfaceUtils.h"

void ISensorInterface::ShutdownSensor()
{
    // NOTE: the session is left BEFORE any teardown, here at the one entry — not from a base
    // class's TeardownSensor: every override releases its own state first and calls Super last,
    // and some of that state is what the session-end drain exports from (thermal's
    // CaptureViewByFrame; DVS's event generator, which its teardown flushes, discarding, and
    // resets — its drain returns at once without one). A drain run from the base would come too late.
    // EndPlay unregisters before it shuts down, so there the unregister has already closed the
    // session and step 1 finds nothing to do.
    // Tests: RealisticSensors.Lifecycle.DrainRunsBeforeTeardown, .ShutdownMidSessionDrainsTail.Controller,
    // .ShutdownMidSessionDrainsTail.World, .ActorEndPlayMidSessionDrainsTail,
    // .ShutdownInsideSessionEndDoesNotRecurse (a ShutdownSensor called from inside the close only
    // tears down: FSensorCaptureDriver::LeaveSession).
    FSensorInterfaceUtils::LeaveRunningSession(Cast<UObject>(this));
    TeardownSensor();
}
