// RsBakeMeshSunTablesCommandlet.h — the headless entry to the mesh sun-exposure bake (ADR-0038
// decision 4). tools/package/package.sh runs it before every cook, over the cook's map list:
//
//   UnrealEditor-Cmd.exe <Project.uproject> -run=RsBakeMeshSunTables -Maps=/Game/A+/Game/B
//       [-Assets=/Game/Props/SM_Tower+/Game/Drone/BP_Iris+/Game/Vehicles/] [-unattended -nullrhi]
//
// `-Maps` covers the meshes PLACED in those maps. `-Assets` (a `+`-joined list) adds the meshes of
// assets no map places — what runtime-SPAWNED actors use. Each entry is a static mesh asset, a
// Blueprint asset (with or without `_C`: every static mesh its component templates reference, up
// the Blueprint parent chain and through child actor components) or a content folder ending in `/`
// (every static mesh under it). The Blueprint walk does not see a mesh assigned by a construction
// script or at runtime: name that mesh or its folder. An entry that names no mesh fails the bake.
// At least one of `-Maps` / `-Assets` is required; `-Assets` alone is a valid bake. Each is given
// ONCE (a second `-Maps=` or `-Assets=` is an error: join the entries with `+`).
//
// A map that does not load or an entry that names no mesh fails the bake BEFORE the library is
// touched: nothing is built, pruned or saved, so the asset on disk is as it was.
//
// `-Prune` removes every library entry this bake did not collect (the 5 basic shapes are always
// collected) — tools/package/package.sh passes it, so the cooked library is exactly the cooked maps'
// meshes plus the extra assets' meshes.
// Generated sub-object meshes (landscape Nanite, HLOD instancing) are never baked (ADR-0038).
//
// `-Parity` additionally measures, over every collected mesh, the baked-then-folded mean against a
// direct triangle build under rotations and non-uniform scales (ADR-0038 Consequences) and logs
// the worst error per class. Measurement only — it never changes the exit code.
//
// Exit code 0 only when every map loaded, every extra asset named at least one mesh, every
// collected mesh has a fresh table, and the library asset saved (or needed no change). The
// in-editor twin is the console command `rs.Thermal.BakeMeshSunTables [map ...] [Assets=...]`
// (MeshSunTableBake.cpp). Editor builds only: the game
// build compiles this class but its Main refuses.
#pragma once

#include "CoreMinimal.h"
#include "Commandlets/Commandlet.h"
#include "RsBakeMeshSunTablesCommandlet.generated.h"

UCLASS()
class URsBakeMeshSunTablesCommandlet : public UCommandlet
{
    GENERATED_BODY()

public:
    URsBakeMeshSunTablesCommandlet();
    virtual int32 Main(const FString& Params) override;
};
