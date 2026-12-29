// MeshSunTableBake.cpp — the editor-only BAKE of the mesh sun-exposure library (ADR-0038
// decisions 1, 2 and 4): collect the static meshes a set of maps uses, build each missing or
// stale LOCAL table with the one triangle walk (MeshSunTable.cpp), and SAVE the library asset.
// Entry points: the console command `rs.Thermal.BakeMeshSunTables` and the commandlet
// `-run=RsBakeMeshSunTables` (RsBakeMeshSunTablesCommandlet.h). The runtime never saves anything.
//
// A map names only the meshes PLACED in it. A mesh that only a runtime-SPAWNED actor uses (a
// vehicle Blueprint, a prop spawned by path) is in no map, so the bake also takes EXTRA ASSETS
// (ADR-0038, 2026-10-04; `CollectStaticMeshesFromAsset`), each one of:
//   - a static mesh asset            /Game/Props/SM_Tower
//   - a Blueprint asset              /Game/Drone/BP_Iris        (with or without _C)
//   - a content folder, ending in /  /Game/Vehicles/            (every static mesh under it)
// The Blueprint form reads component TEMPLATES (construction-script nodes and AddComponent
// templates up the Blueprint parent chain, inherited-component overrides, native default
// sub-objects, child actor classes). A mesh a construction script or runtime code ASSIGNS is NOT
// seen — name that mesh or its folder. An entry that names no mesh is an error.
//
// A COLLECTION error — a map that does not load, an extra asset that names no mesh — fails the
// bake BEFORE it touches the library: nothing is built, pruned or saved. (A pruning bake that went
// on would drop, and save without, every table only the failed entry accounted for.)
#include "Thermal/RsBakeMeshSunTablesCommandlet.h"
#include "Thermal/MeshSunTable.h"

#if WITH_EDITOR
#include "AssetRegistry/ARFilter.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Components/ChildActorComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/InheritableComponentHandler.h"
#include "Engine/Level.h"
#include "Engine/LevelStreaming.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "StaticMeshCompiler.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/UObjectHash.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogRsMeshSunBake, Log, All);

#if WITH_EDITOR
namespace RS::Thermal::MeshSun
{
    namespace
    {
        /** The engine shapes RS stage scripts spawn BY PATH at runtime (rs_client examples:
         *  Cube / Sphere / Plane / Cylinder), which no saved map references — so a reattach-mode
         *  stage in a packaged build would otherwise meet them with no table. Cone rides along. */
        const TCHAR* const AlwaysBakedMeshes[] = {
            TEXT("/Engine/BasicShapes/Cube.Cube"),
            TEXT("/Engine/BasicShapes/Sphere.Sphere"),
            TEXT("/Engine/BasicShapes/Plane.Plane"),
            TEXT("/Engine/BasicShapes/Cone.Cone"),
            TEXT("/Engine/BasicShapes/Cylinder.Cylinder"),
        };

        /** Every static-mesh component under a level — actors, their components, child-actor
         *  templates and anything else outered to it (an OFPA external actor is outered to its
         *  level too). Visibility is NOT filtered (see CollectStaticMeshesFromMap). */
        void CollectFromLevel(const ULevel* Level, TSet<UStaticMesh*>& Out)
        {
            if (!Level) { return; }
            ForEachObjectWithOuter(Level, [&Out](UObject* Obj)
            {
                if (const UStaticMeshComponent* SMC = Cast<UStaticMeshComponent>(Obj))
                {
                    if (UStaticMesh* Mesh = SMC->GetStaticMesh()) { Out.Add(Mesh); }
                }
            }, EGetObjectsFlags::IncludeNestedObjects);
        }

        void CollectFromMapRecursive(const FString& MapPackageName, TSet<FString>& Visited,
                                     TSet<UStaticMesh*>& OutMeshes, TArray<FString>& OutErrors)
        {
            if (Visited.Contains(MapPackageName)) { return; }
            Visited.Add(MapPackageName);

            UPackage* Pkg = LoadPackage(nullptr, *MapPackageName, LOAD_None);
            UWorld* World = Pkg ? UWorld::FindWorldInPackage(Pkg) : nullptr;
            if (!World || !World->PersistentLevel)
            {
                OutErrors.Add(FString::Printf(TEXT("%s: did not load as a map"), *MapPackageName));
                return;
            }
            int32 ActorPackagesLoaded = 0;
            if (World->PersistentLevel->bIsPartitioned)
            {
                // A PARTITIONED level loads none of its external actors with the level (ULevel::PostLoad
                // skips them; World Partition streams them by cell), so a walk of the bare level would
                // silently see almost nothing. Load every on-disk actor package: each actor is outered
                // to this level, so the level walk below then reaches its components.
                for (const FString& ActorPkg : World->PersistentLevel->GetOnDiskExternalActorPackages())
                {
                    if (LoadPackage(nullptr, *ActorPkg, LOAD_None)) { ++ActorPackagesLoaded; }
                    else { OutErrors.Add(FString::Printf(TEXT("%s: actor package %s did not load"),
                                                         *MapPackageName, *ActorPkg)); }
                }
            }
            const int32 Before = OutMeshes.Num();
            CollectFromLevel(World->PersistentLevel, OutMeshes);
            UE_LOG(LogRsMeshSunBake, Display, TEXT("[MeshSunBake] %s: %d new mesh(es)%s."),
                   *MapPackageName, OutMeshes.Num() - Before,
                   World->PersistentLevel->bIsPartitioned
                       ? *FString::Printf(TEXT(" (World Partition: %d actor packages loaded)"), ActorPackagesLoaded)
                       : TEXT(""));
            for (const ULevelStreaming* LS : World->GetStreamingLevels())
            {
                if (!LS) { continue; }
                const FString Sub = LS->GetWorldAssetPackageName();
                if (!Sub.IsEmpty()) { CollectFromMapRecursive(Sub, Visited, OutMeshes, OutErrors); }
            }
        }

        void CollectFromActorClass(UClass* Class, TSet<const UClass*>& Visited, TSet<UStaticMesh*>& Out);

        /** One component TEMPLATE (or a class default object) and everything outered to it: every
         *  static-mesh component's mesh, and — through a child actor component — the child actor's
         *  class. The nested walk reaches a child actor component's own actor template too. */
        void CollectFromTemplate(const UObject* Template, TSet<const UClass*>& Visited, TSet<UStaticMesh*>& Out)
        {
            if (!Template) { return; }
            // NOTE: child actor classes are only NOTED inside the object-hash iteration and walked
            // after it. Walking one creates objects (GetDefaultObject on a class that has none yet),
            // which the engine forbids while the hash is being iterated.
            TArray<UClass*> ChildClasses;
            auto Visit = [&ChildClasses, &Out](const UObject* Obj)
            {
                if (const UStaticMeshComponent* SMC = Cast<UStaticMeshComponent>(Obj))
                {
                    if (UStaticMesh* Mesh = SMC->GetStaticMesh()) { Out.Add(Mesh); }
                }
                else if (const UChildActorComponent* CAC = Cast<UChildActorComponent>(Obj))
                {
                    if (UClass* ChildClass = CAC->GetChildActorClass()) { ChildClasses.AddUnique(ChildClass); }
                }
            };
            Visit(Template);
            ForEachObjectWithOuter(Template, [&Visit](UObject* Obj) { Visit(Obj); },
                                   EGetObjectsFlags::IncludeNestedObjects);
            for (UClass* ChildClass : ChildClasses) { CollectFromActorClass(ChildClass, Visited, Out); }
        }

        /** The Blueprint walk (see CollectStaticMeshesFromAsset): for `Class` and every Blueprint
         *  class above it, each construction-script node's template, each template of a component
         *  a construction script ADDS (an AddComponent node's) and each inherited-component
         *  override; then `Class`'s default object, which carries the native default sub-objects
         *  with this class's values. `Visited` stops a child-actor cycle (A's child is B, B's is A). */
        void CollectFromActorClass(UClass* Class, TSet<const UClass*>& Visited, TSet<UStaticMesh*>& Out)
        {
            if (!Class || Visited.Contains(Class)) { return; }
            Visited.Add(Class);
            for (UClass* C = Class; C; C = C->GetSuperClass())
            {
                UBlueprintGeneratedClass* Bpgc = Cast<UBlueprintGeneratedClass>(C);
                if (!Bpgc) { continue; }
                if (const USimpleConstructionScript* Scs = Bpgc->SimpleConstructionScript)
                {
                    for (const USCS_Node* Node : Scs->GetAllNodes())
                    {
                        if (Node) { CollectFromTemplate(Node->ComponentTemplate, Visited, Out); }
                    }
                }
                for (const UActorComponent* Added : Bpgc->ComponentTemplates) { CollectFromTemplate(Added, Visited, Out); }
                if (const UInheritableComponentHandler* Ich = Bpgc->GetInheritableComponentHandler())
                {
                    TArray<UActorComponent*> Overrides;
                    Ich->GetAllTemplates(Overrides);
                    for (const UActorComponent* Override : Overrides) { CollectFromTemplate(Override, Visited, Out); }
                }
            }
            CollectFromTemplate(Class->GetDefaultObject(), Visited, Out);
        }

        /** The object an asset entry names: already in memory, or loaded from its package. An entry
         *  without an object name means the package's main asset (`/Game/A/SM_X` -> `SM_X`). Quiet:
         *  a package that does not exist is not asked for, so a bogus entry is reported once, by
         *  the caller, and not as loader warnings as well. */
        UObject* FindOrLoadAssetObject(const FString& PackageName, const FString& ObjectNameOrEmpty)
        {
            if (!FPackageName::IsValidLongPackageName(PackageName, /*bIncludeReadOnlyRoots*/ true)) { return nullptr; }
            const FString Path = PackageName + TEXT(".")
                + (ObjectNameOrEmpty.IsEmpty() ? FPackageName::GetShortName(PackageName) : ObjectNameOrEmpty);
            if (UObject* InMemory = StaticFindObject(UObject::StaticClass(), nullptr, *Path)) { return InMemory; }
            if (!FPackageName::DoesPackageExist(PackageName)) { return nullptr; }
            return StaticLoadObject(UObject::StaticClass(), nullptr, *Path, nullptr, LOAD_NoWarn | LOAD_Quiet);
        }

        /** Every UStaticMesh asset under a content folder, recursively. One line in `OutProblems`
         *  for each thing wrong: no such folder, no static mesh under it, or a mesh the registry
         *  lists that does not load (the others are still collected). */
        void CollectFromFolder(const FString& Folder, TSet<UStaticMesh*>& Out, TArray<FString>& OutProblems)
        {
            FString Dir;
            if (!FPackageName::TryConvertLongPackageNameToFilename(Folder, Dir) || !IFileManager::Get().DirectoryExists(*Dir))
            {
                OutProblems.Add(TEXT("no such content folder"));
                return;
            }
            IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
            // A commandlet starts with an empty registry, and an editor may still be scanning.
            Registry.ScanPathsSynchronous({ Folder }, /*bForceRescan*/ false);
            FARFilter Filter;
            Filter.PackagePaths.Add(FName(*Folder));
            Filter.bRecursivePaths = true;
            Filter.ClassPaths.Add(UStaticMesh::StaticClass()->GetClassPathName());
            Filter.bRecursiveClasses = true;
            TArray<FAssetData> Assets;
            Registry.GetAssets(Filter, Assets);
            if (Assets.Num() == 0) { OutProblems.Add(TEXT("no static mesh asset under this folder")); }
            for (const FAssetData& Asset : Assets)
            {
                if (UStaticMesh* Mesh = Cast<UStaticMesh>(Asset.GetAsset())) { Out.Add(Mesh); }
                else { OutProblems.Add(FString::Printf(TEXT("%s did not load"), *Asset.GetObjectPathString())); }
            }
        }

        URsMeshSunTableLibrary* LoadOrCreateLibrary(const FSoftObjectPath& PathIn, bool& bOutCreated, FString& OutError)
        {
            bOutCreated = false;
            const FSoftObjectPath Path = PathIn.IsNull() ? GetConfiguredLibraryPath() : PathIn;
            if (Path.IsNull() || Path.GetAssetName().IsEmpty())
            {
                OutError = TEXT("UThermalWorldSubsystem::MeshSunTableLibrary is not set");
                return nullptr;
            }
            const FString PkgName = Path.GetLongPackageName();
            UObject* Existing = Path.ResolveObject();
            if (!Existing && FPackageName::DoesPackageExist(PkgName))
            {
                Existing = Path.TryLoad();
                if (!Existing)
                {
                    // REFUSED, not replaced: a package that exists but does not load (a corrupt
                    // file, or no asset of this name in it) is not an absent library. Creating one
                    // here would save over the file and lose every table of a mesh this bake does
                    // not collect.
                    OutError = FString::Printf(
                        TEXT("the library package %s exists but %s did not load (a corrupt file, or no asset "
                             "of that name in it) — refusing to create a new library over it; nothing is "
                             "built or saved"), *PkgName, *Path.ToString());
                    return nullptr;
                }
            }
            if (Existing)
            {
                URsMeshSunTableLibrary* Lib = Cast<URsMeshSunTableLibrary>(Existing);
                if (!Lib)
                {
                    OutError = FString::Printf(TEXT("%s exists but is a %s, not a RsMeshSunTableLibrary"),
                                               *Path.ToString(), *Existing->GetClass()->GetName());
                }
                return Lib;
            }
            UPackage* Pkg = CreatePackage(*PkgName);
            Pkg->FullyLoad();
            URsMeshSunTableLibrary* Lib = NewObject<URsMeshSunTableLibrary>(
                Pkg, *Path.GetAssetName(), RF_Public | RF_Standalone);
            FAssetRegistryModule::AssetCreated(Lib);
            bOutCreated = true;
            return Lib;
        }

        bool SaveLibrary(URsMeshSunTableLibrary* Lib, FString& OutFile, FString& OutError)
        {
            UPackage* Pkg = Lib->GetPackage();
            Pkg->MarkPackageDirty();
            OutFile = FPackageName::LongPackageNameToFilename(Pkg->GetName(),
                                                              FPackageName::GetAssetPackageExtension());
            IFileManager::Get().MakeDirectory(*FPaths::GetPath(OutFile), /*Tree*/ true);
            FSavePackageArgs Args;
            Args.TopLevelFlags = RF_Public | RF_Standalone;
            Args.SaveFlags = SAVE_NoError;
            if (!UPackage::SavePackage(Pkg, Lib, *OutFile, Args))
            {
                OutError = FString::Printf(TEXT("SavePackage failed for %s"), *OutFile);
                return false;
            }
            return true;
        }
    }

    void CollectStaticMeshesFromMap(const FString& MapPackageName, TSet<UStaticMesh*>& OutMeshes,
                                    TArray<FString>& OutErrors)
    {
        TSet<FString> Visited;
        CollectFromMapRecursive(MapPackageName, Visited, OutMeshes, OutErrors);
    }

    void CollectStaticMeshesFromWorld(const UWorld* World, TSet<UStaticMesh*>& OutMeshes)
    {
        if (!World) { return; }
        for (const ULevel* Level : World->GetLevels()) { CollectFromLevel(Level, OutMeshes); }
    }

    void CollectStaticMeshesFromAsset(const FString& AssetPath, TSet<UStaticMesh*>& OutMeshes,
                                      TArray<FString>& OutErrors)
    {
        const FString Entry = AssetPath.TrimStartAndEnd();
        auto Fail = [&Entry, &OutErrors](const FString& Why)
        {
            OutErrors.Add(FString::Printf(TEXT("extra asset '%s': %s"), *Entry, *Why));
        };
        if (!Entry.StartsWith(TEXT("/")))
        {
            Fail(TEXT("not a content path (/Game/..., /<Plugin>/...)"));
            return;
        }

        // A FOLDER: every static mesh under it.
        if (Entry.EndsWith(TEXT("/")))
        {
            TArray<FString> Problems;
            CollectFromFolder(Entry.LeftChop(1), OutMeshes, Problems);
            for (const FString& Problem : Problems) { Fail(Problem); }
            return;
        }

        // An ASSET: "/Pkg/Name" or "/Pkg/Name.Object". A Blueprint may be named by its class
        // ("..._C") in either spelling; "/Pkg/Name_C" is tried as written first, then as "/Pkg/Name"
        // — and that second reading is taken ONLY for a Blueprint: with "/Pkg/SM_Rock_C" missing and
        // "/Pkg/SM_Rock" present, the entry is a typo, not a request for the other mesh.
        FString PackageName, ObjectName;
        if (!Entry.Split(TEXT("."), &PackageName, &ObjectName)) { PackageName = Entry; }
        UObject* Asset = FindOrLoadAssetObject(PackageName, ObjectName);
        if (!Asset && ObjectName.IsEmpty() && PackageName.EndsWith(TEXT("_C")))
        {
            Asset = Cast<UBlueprint>(FindOrLoadAssetObject(PackageName.LeftChop(2), FString()));
        }
        if (!Asset)
        {
            Fail(TEXT("no such asset (a folder must end in '/')"));
            return;
        }
        if (UStaticMesh* Mesh = Cast<UStaticMesh>(Asset))
        {
            OutMeshes.Add(Mesh);
            return;
        }
        UClass* Class = nullptr;
        if (const UBlueprint* Blueprint = Cast<UBlueprint>(Asset))
        {
            Class = Blueprint->GeneratedClass;
            if (!Class)
            {
                Fail(TEXT("the Blueprint has no compiled class — compile and save it"));
                return;
            }
        }
        else { Class = Cast<UBlueprintGeneratedClass>(Asset); }
        if (!Class)
        {
            Fail(FString::Printf(TEXT("is a %s — not a static mesh, a Blueprint or a folder"), *Asset->GetClass()->GetName()));
            return;
        }
        TSet<const UClass*> Visited;
        TSet<UStaticMesh*> Found;
        CollectFromActorClass(Class, Visited, Found);
        if (Found.Num() == 0)
        {
            Fail(TEXT("the Blueprint's component templates reference no static mesh (a mesh assigned by a "
                      "construction script or at runtime is not seen: name the mesh or its folder instead)"));
            return;
        }
        OutMeshes.Append(Found);
    }

    void BakeInto(URsMeshSunTableLibrary& Library, const TArray<UStaticMesh*>& Meshes, bool bPrune,
                  FBakeReport& Report)
    {
        // Async static-mesh builds must land before LOD0 and the derived-data key are read.
        FStaticMeshCompilingManager::Get().FinishAllCompilation();

        TMap<FSoftObjectPath, int32> Index;
        for (int32 i = 0; i < Library.Tables.Num(); ++i)
        {
            Index.Add(Library.Tables[i].Mesh.ToSoftObjectPath(), i);
        }
        TSet<FSoftObjectPath> Keep;     // entries this bake vouches for (fresh or rebuilt)
        TSet<FSoftObjectPath> Drop;     // entries that must go whatever bPrune says
        for (const UStaticMesh* Mesh : Meshes)
        {
            if (!Mesh) { continue; }
            const FSoftObjectPath Path(Mesh);
            if (IsGeneratedSubObjectMesh(Mesh)) { Drop.Add(Path); continue; }   // never baked (A5)
            ++Report.MeshesSeen;
            const int32* Existing = Index.Find(Path);
            // A table of an older bake has no boxes (Mirror::FitBoxes): it is baked again.
            if (Existing && Library.Tables[*Existing].Boxes.Num() > 0 && IsTableFreshForMesh(Library.Tables[*Existing], Mesh))
            {
                ++Report.Fresh;
                Keep.Add(Path);
                continue;
            }
            FRsMeshSunTable Table;
            FString WhyNot;
            if (!BuildFromTriangles(Mesh, FTransform::Identity, Table, &WhyNot) || !BuildBoxes(Mesh, Table.Boxes, &WhyNot))
            {
                // Never keep the OLD table of a mesh the builder can no longer read: a packaged
                // build would fold it as if fresh. Dropped; the bake already fails (review A6).
                Report.Failed.Add(FString::Printf(TEXT("%s: %s"), *Mesh->GetPathName(), *WhyNot));
                Drop.Add(Path);
                continue;
            }
            if (Existing) { Library.Tables[*Existing] = MoveTemp(Table); }
            else          { Index.Add(Path, Library.Tables.Add(MoveTemp(Table))); }
            Keep.Add(Path);
            ++Report.Built;
        }
        // Remove: failed rebuilds and generated sub-objects always; a SUB-OBJECT PATH (an entry baked
        // before sub-objects were excluded, whose mesh may not even be loaded) always; everything not
        // vouched for by this bake under -Prune.
        Report.Pruned += Library.Tables.RemoveAll([&](const FRsMeshSunTable& T)
        {
            const FSoftObjectPath P = T.Mesh.ToSoftObjectPath();
            if (Drop.Contains(P) || !P.GetSubPathString().IsEmpty()) { return true; }
            if (const UStaticMesh* Loaded = T.Mesh.Get(); Loaded && IsGeneratedSubObjectMesh(Loaded)) { return true; }
            return bPrune && !Keep.Contains(P);
        });
        // Sorted by mesh path so a rebake's diff is the meshes that changed, not a reshuffle.
        Library.Tables.Sort([](const FRsMeshSunTable& A, const FRsMeshSunTable& B)
        {
            return A.Mesh.ToSoftObjectPath().ToString() < B.Mesh.ToSoftObjectPath().ToString();
        });
    }

    bool BakeMapsAndSave(const TArray<FString>& MapPackageNames, const UWorld* World,
                         const FBakeOptions& Options, FBakeReport& Report, FString& OutSummary)
    {
        TSet<UStaticMesh*> MeshSet;
        for (const FString& Map : MapPackageNames)
        {
            CollectStaticMeshesFromMap(Map, MeshSet, Report.Errors);
        }
        CollectStaticMeshesFromWorld(World, MeshSet);
        // Extra assets: what a runtime-spawned actor uses. Into the SAME set, so -Prune keeps them.
        TSet<UStaticMesh*> ExtraSet;
        for (const FString& Asset : Options.ExtraAssets)
        {
            CollectStaticMeshesFromAsset(Asset, ExtraSet, Report.Errors);
        }
        for (UStaticMesh* Mesh : ExtraSet)
        {
            if (IsGeneratedSubObjectMesh(Mesh)) { continue; }
            ++Report.ExtraAssetMeshes;
            if (!MeshSet.Contains(Mesh)) { ++Report.ExtraAssetMeshesUnplaced; }
        }
        MeshSet.Append(ExtraSet);
        for (const TCHAR* Path : AlwaysBakedMeshes)
        {
            if (UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, Path)) { MeshSet.Add(Mesh); }
            else { Report.Errors.Add(FString::Printf(TEXT("%s: did not load"), Path)); }
        }

        // A COLLECTION error stops the bake here, with the library as it was — in memory and on disk.
        // Going on would build and SAVE a library without the tables only the failed map or entry
        // accounted for (pruned under -Prune), and a packaging script that stops on the exit code
        // would leave that rewritten asset behind. (A mesh the BUILDER cannot read is a different
        // case and still drops that mesh's old table: see BakeInto.)
        if (Report.Errors.Num() > 0)
        {
            OutSummary = FString::Printf(
                TEXT("mesh sun-table bake FAILED: %d collection error(s) (above) — nothing built, nothing pruned, "
                     "the library is NOT saved and is as it was"), Report.Errors.Num());
            return false;
        }

        // Generated sub-objects are collected (a component carries them) but never baked (A5).
        TArray<UStaticMesh*> Meshes;
        for (UStaticMesh* Mesh : MeshSet)
        {
            if (IsGeneratedSubObjectMesh(Mesh)) { ++Report.ExcludedGenerated; continue; }
            Meshes.Add(Mesh);
        }
        Meshes.Sort([](const UStaticMesh& A, const UStaticMesh& B) { return A.GetPathName() < B.GetPathName(); });
        for (UStaticMesh* Mesh : Meshes) { Report.Meshes.Add(Mesh); }

        bool bCreated = false;
        FString LibError;
        URsMeshSunTableLibrary* Lib = LoadOrCreateLibrary(Options.LibraryPath, bCreated, LibError);
        if (!Lib)
        {
            Report.Errors.Add(LibError);
            OutSummary = FString::Printf(TEXT("mesh sun-table bake FAILED: %s"), *LibError);
            return false;
        }
        BakeInto(*Lib, Meshes, Options.bPrune, Report);

        FString File, SaveError;
        bool bSaved = true;
        const bool bNeedSave = bCreated || Report.Built > 0 || Report.Pruned > 0;
        if (bNeedSave) { bSaved = SaveLibrary(Lib, File, SaveError); }
        if (!bSaved) { Report.Errors.Add(SaveError); }
        // Every later Resolve (this process) must read the library just written, not a copy of
        // the one before it.
        ResetResolveCache();

        const int64 Bytes = bNeedSave && bSaved ? IFileManager::Get().FileSize(*File) : -1;
        OutSummary = FString::Printf(
            TEXT("mesh sun-table bake: %d map(s), %d extra asset(s) named %d mesh(es) (%d placed in no map), "
                 "%d mesh(es) — %d fresh, %d built, %d FAILED; %d generated "
                 "sub-object(s) excluded; %d entr(ies) pruned%s; library %s holds %d table(s)%s"),
            MapPackageNames.Num(), Options.ExtraAssets.Num(), Report.ExtraAssetMeshes, Report.ExtraAssetMeshesUnplaced,
            Report.MeshesSeen, Report.Fresh, Report.Built, Report.Failed.Num(),
            Report.ExcludedGenerated, Report.Pruned, Options.bPrune ? TEXT(" (-Prune)") : TEXT(""),
            *Lib->GetPathName(), Lib->Tables.Num(),
            bNeedSave ? *FString::Printf(TEXT(", saved %s (%lld bytes)"), *File, Bytes)
                      : TEXT(", unchanged (not saved)"));
        return Report.Errors.Num() == 0 && Report.Failed.Num() == 0 && bSaved;
    }
}

namespace RS::Thermal::MeshSun
{
    namespace
    {
        /** "A+B+" -> {A, B}: a `+`-joined list, surrounding quotes and empty items dropped. */
        void SplitPlusList(const FString& Value, TArray<FString>& Out)
        {
            TArray<FString> Items;
            Value.TrimQuotes().ParseIntoArray(Items, TEXT("+"), /*CullEmpty*/ true);
            for (FString& Item : Items)
            {
                Item.TrimStartAndEndInline();
                if (!Item.IsEmpty()) { Out.Add(MoveTemp(Item)); }
            }
        }
    }

    bool ParseBakeCommandletParams(const FString& Params, FBakeArguments& Out, FString& OutError)
    {
        Out = FBakeArguments();
        int32 NumMapsSwitches = 0, NumAssetsSwitches = 0;
        const TCHAR* Stream = *Params;
        FString Token;
        while (FParse::Token(Stream, Token, /*bUseEscape*/ false))
        {
            if (Token.StartsWith(TEXT("/"))) { Out.Maps.Add(Token); continue; }   // a bare map package name
            if (!Token.StartsWith(TEXT("-"))) { continue; }
            FString Key, Value;
            if (!Token.RightChop(1).Split(TEXT("="), &Key, &Value)) { Key = Token.RightChop(1); }
            if (Key.Equals(TEXT("Maps"), ESearchCase::IgnoreCase))        { ++NumMapsSwitches;   SplitPlusList(Value, Out.Maps); }
            else if (Key.Equals(TEXT("Assets"), ESearchCase::IgnoreCase)) { ++NumAssetsSwitches; SplitPlusList(Value, Out.ExtraAssets); }
            else if (Key.Equals(TEXT("Prune"), ESearchCase::IgnoreCase))  { Out.bPrune = true; }
            else if (Key.Equals(TEXT("Parity"), ESearchCase::IgnoreCase)) { Out.bParity = true; }
        }
        // The engine's own switch parser keeps ONE value per key, so the lists of a second -Maps= or
        // -Assets= would be dropped — and their tables pruned. Refused rather than merged: one
        // spelling, joined with '+'.
        if (NumMapsSwitches > 1 || NumAssetsSwitches > 1)
        {
            OutError = FString::Printf(TEXT("-%s= is given %d times: give it once, its entries joined with '+'"),
                                       NumMapsSwitches > 1 ? TEXT("Maps") : TEXT("Assets"),
                                       FMath::Max(NumMapsSwitches, NumAssetsSwitches));
            return false;
        }
        if (Out.Maps.Num() == 0 && Out.ExtraAssets.Num() == 0)
        {
            OutError = TEXT("no maps and no assets given. Usage: -run=RsBakeMeshSunTables "
                            "[-Maps=/Game/A+/Game/B] [-Assets=/Game/Props/SM_Mesh+/Game/Drone/BP_Drone+/Game/Vehicles/] "
                            "(at least one of the two)");
            return false;
        }
        return true;
    }

    bool ParseBakeConsoleArgs(const TArray<FString>& Args, FBakeArguments& Out, FString& OutError)
    {
        Out = FBakeArguments();
        int32 NumAssetsArgs = 0;
        for (const FString& Arg : Args)
        {
            if (Arg.StartsWith(TEXT("Assets="), ESearchCase::IgnoreCase))
            {
                ++NumAssetsArgs;
                SplitPlusList(Arg.RightChop(7), Out.ExtraAssets);
            }
            else if (!Arg.TrimQuotes().IsEmpty()) { Out.Maps.Add(Arg.TrimQuotes()); }
        }
        if (NumAssetsArgs > 1)
        {
            OutError = FString::Printf(TEXT("Assets= is given %d times: give it once, its entries joined with '+'"),
                                       NumAssetsArgs);
            return false;
        }
        return true;
    }

    TArray<FString> MeasureFoldParity(const TArray<TWeakObjectPtr<UStaticMesh>>& Meshes)
    {
        struct FXf { int32 Class; FRotator Rot; FVector Scale; };
        static const TCHAR* const ClassNames[] = { TEXT("rotation/uniform"), TEXT("NON-UNIFORM") };
        const FXf Xfs[] = {
            { 0, FRotator(23.7, 41.3, -67.9),  FVector(1.0) },
            { 0, FRotator(0, 0, 90),           FVector(1.7) },
            { 1, FRotator(23.7, 41.3, -67.9),  FVector(1.3, 0.8, 1.1) },   // foliage-style jitter
            { 1, FRotator(-61.2, 117.5, 33.3), FVector(2.0, 1.0, 0.5) },
            { 1, FRotator(0, 0, 90),           FVector(1.0, 1.0, 3.0) },
        };
        auto Sun = [](double E, double A)
        {
            E = FMath::DegreesToRadians(E); A = FMath::DegreesToRadians(A);
            return FVector(FMath::Cos(E) * FMath::Cos(A), FMath::Cos(E) * FMath::Sin(A), FMath::Sin(E));
        };
        const FVector Suns[] = { Sun(30, 0), Sun(60, 200), Sun(10, 130) };

        double Worst[2] = { 0.0, 0.0 };
        FString WorstMesh[2];
        int32 Over[2] = { 0, 0 };
        int32 Measured = 0;
        for (const TWeakObjectPtr<UStaticMesh>& Weak : Meshes)
        {
            const UStaticMesh* Mesh = Weak.Get();
            FRsMeshSunTable Local;
            if (!Mesh || !BuildFromTriangles(Mesh, FTransform::Identity, Local)) { continue; }
            ++Measured;
            double MeshWorst[2] = { 0.0, 0.0 };
            for (const FXf& X : Xfs)
            {
                const FTransform Xf(X.Rot.Quaternion(), FVector::ZeroVector, X.Scale);
                FRsMeshSunTable Direct;
                if (!BuildFromTriangles(Mesh, Xf, Direct)) { continue; }
                FBinAccumulator Acc;
                FoldTransformed(Local, Xf, Acc);
                TArray<FVector3f> N; TArray<float> A; float Total = 0.0f;
                Acc.Compact(N, A, Total);
                for (const FVector& S : Suns)
                {
                    const double Err = FMath::Abs(MeanOver(N, A, Total, S)
                        - MeanOver(Direct.BinNormals, Direct.BinAreas, Direct.TotalArea, S));
                    MeshWorst[X.Class] = FMath::Max(MeshWorst[X.Class], Err);
                }
            }
            for (int32 c = 0; c < 2; ++c)
            {
                if (MeshWorst[c] > 1e-3) { ++Over[c]; }
                if (MeshWorst[c] > Worst[c]) { Worst[c] = MeshWorst[c]; WorstMesh[c] = Mesh->GetPathName(); }
            }
        }
        TArray<FString> Out;
        for (int32 c = 0; c < 2; ++c)
        {
            Out.Add(FString::Printf(TEXT("parity %s over %d meshes: worst |mean err| %.2e (%s); %d mesh(es) > 1e-3"),
                                    ClassNames[c], Measured, Worst[c], *WorstMesh[c], Over[c]));
        }
        return Out;
    }
}

namespace
{
    void LogBakeResult(const RS::Thermal::MeshSun::FBakeReport& R, const FString& Summary, bool bOk,
                       FOutputDevice& Ar)
    {
        for (const FString& E : R.Errors) { Ar.Logf(ELogVerbosity::Error, TEXT("[MeshSunBake] %s"), *E); }
        for (const FString& F : R.Failed)
        {
            Ar.Logf(ELogVerbosity::Error, TEXT("[MeshSunBake] could not bake %s"), *F);
        }
        Ar.Logf(bOk ? ELogVerbosity::Display : ELogVerbosity::Error, TEXT("[MeshSunBake] %s"), *Summary);
    }

    // `rs.Thermal.BakeMeshSunTables [map ...] [Assets=<path>+<path>...]` — with map package names,
    // bake the meshes those maps (and their streaming sublevels) use; with none, the meshes of
    // every level loaded in THIS world. ONE argument `Assets=` is a `+`-joined list of EXTRA ASSETS
    // (a static mesh, a Blueprint, or a folder ending in `/` — the commandlet's `-Assets=` form;
    // see CollectStaticMeshesFromAsset) baked besides them; every other argument is a map name
    // (ParseBakeConsoleArgs).
    // Either way the engine basic shapes are included and the library asset is SAVED.
    static FAutoConsoleCommandWithWorldArgsAndOutputDevice CCmdBakeMeshSunTables(
        TEXT("rs.Thermal.BakeMeshSunTables"),
        TEXT("ADR-0038: bake the per-mesh sun-exposure tables into the project's RsMeshSunTableLibrary "
             "(UThermalWorldSubsystem::MeshSunTableLibrary) and SAVE it. Args: map package names "
             "(/Game/Maps/MyMap ...); none = the levels loaded in this world. "
             "Assets=<path>+<path>... adds the meshes of assets no map places (what spawned actors use): "
             "a static mesh (/Game/Props/SM_Tower), a Blueprint (/Game/Drone/BP_Iris — its component "
             "templates only, not meshes a construction script assigns) or a folder ending in / "
             "(/Game/Vehicles/). Editor builds only."),
        FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateLambda(
            [](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
            {
                RS::Thermal::MeshSun::FBakeArguments Parsed;
                FString ParseError;
                if (!RS::Thermal::MeshSun::ParseBakeConsoleArgs(Args, Parsed, ParseError))
                {
                    Ar.Logf(ELogVerbosity::Error, TEXT("[MeshSunBake] %s"), *ParseError);
                    return;
                }
                const TArray<FString>& Maps = Parsed.Maps;
                RS::Thermal::MeshSun::FBakeOptions Options;
                Options.ExtraAssets = Parsed.ExtraAssets;
                // A PIE world's levels are DUPLICATES under UEDPIE_<n>_ package paths: baking them
                // would key tables on paths no other build ever looks up (review A11).
                if (Maps.Num() == 0 && World && World->WorldType == EWorldType::PIE)
                {
                    Ar.Logf(ELogVerbosity::Error,
                        TEXT("[MeshSunBake] refused: no maps given and this is a PIE world (its levels are "
                             "PIE duplicates). Stop PIE, or pass map package names."));
                    return;
                }
                RS::Thermal::MeshSun::FBakeReport Report;
                FString Summary;
                const bool bOk = RS::Thermal::MeshSun::BakeMapsAndSave(
                    Maps, Maps.Num() == 0 ? World : nullptr, Options, Report, Summary);
                LogBakeResult(Report, Summary, bOk, Ar);
            }));
}
#endif // WITH_EDITOR

URsBakeMeshSunTablesCommandlet::URsBakeMeshSunTablesCommandlet()
{
    IsClient = false;
    IsEditor = true;
    IsServer = false;
    LogToConsole = true;
}

int32 URsBakeMeshSunTablesCommandlet::Main(const FString& Params)
{
#if WITH_EDITOR
    RS::Thermal::MeshSun::FBakeArguments Parsed;
    FString ParseError;
    if (!RS::Thermal::MeshSun::ParseBakeCommandletParams(Params, Parsed, ParseError))
    {
        UE_LOG(LogRsMeshSunBake, Error, TEXT("[MeshSunBake] %s"), *ParseError);
        return 1;
    }
    const TArray<FString>& Maps = Parsed.Maps;
    RS::Thermal::MeshSun::FBakeOptions Options;
    Options.ExtraAssets = Parsed.ExtraAssets;
    Options.bPrune = Parsed.bPrune;
    RS::Thermal::MeshSun::FBakeReport Report;
    FString Summary;
    const bool bOk = RS::Thermal::MeshSun::BakeMapsAndSave(Maps, nullptr, Options, Report, Summary);
    LogBakeResult(Report, Summary, bOk, *GLog);
    // -Parity: the ADR-0038 fold-vs-direct measurement over the real meshes just baked (slow: a
    // direct triangle build per mesh per transform). Measurement only; it never fails the bake.
    if (Parsed.bParity)
    {
        for (const FString& Line : RS::Thermal::MeshSun::MeasureFoldParity(Report.Meshes))
        {
            UE_LOG(LogRsMeshSunBake, Display, TEXT("[MeshSunBake] %s"), *Line);
        }
    }
    return bOk ? 0 : 1;
#else
    UE_LOG(LogRsMeshSunBake, Error, TEXT("[MeshSunBake] the bake needs an editor build (ADR-0038)."));
    return 1;
#endif
}
