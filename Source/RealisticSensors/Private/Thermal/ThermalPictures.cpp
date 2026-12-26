// ThermalPictures.cpp — see Thermal/ThermalPictures.h.
#include "Thermal/ThermalPictures.h"

#include "AssetCompilingManager.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureRenderTarget2D.h"
#include "GlobalShader.h"
#include "Misc/App.h"
#include "PixelShaderUtils.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderResource.h"
#include "RenderingThread.h"
#include "RHIStaticStates.h"
#include "ShaderParameterStruct.h"
#include "TextureResource.h"

namespace RS::Thermal::Pictures
{
    /** Draws a texture's red channel into one tile. */
    class FThermalPictureTilePS : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FThermalPictureTilePS);
        SHADER_USE_PARAMETER_STRUCT(FThermalPictureTilePS, FGlobalShader);
        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_TEXTURE(Texture2D, Source)
            SHADER_PARAMETER_SAMPLER(SamplerState, SourceSampler)
            SHADER_PARAMETER(FVector2f, TileCorner)
            SHADER_PARAMETER(float, TileSize)
            SHADER_PARAMETER(int32, Taps)
            SHADER_PARAMETER(float, SourceMip)
            RENDER_TARGET_BINDING_SLOTS()
        END_SHADER_PARAMETER_STRUCT()
    };
    IMPLEMENT_GLOBAL_SHADER(FThermalPictureTilePS, "/RealisticSensors/Private/ThermalPictures.usf", "TilePS", SF_Pixel);

    /** Makes one mip of the sheet from the one above it, 2 x 2 texels a box. */
    class FThermalPictureMipPS : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FThermalPictureMipPS);
        SHADER_USE_PARAMETER_STRUCT(FThermalPictureMipPS, FGlobalShader);
        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2D, Above)
            RENDER_TARGET_BINDING_SLOTS()
        END_SHADER_PARAMETER_STRUCT()
    };
    IMPLEMENT_GLOBAL_SHADER(FThermalPictureMipPS, "/RealisticSensors/Private/ThermalPictures.usf", "MipPS", SF_Pixel);

    namespace
    {
        /** What the sheet holds, on the render thread. The textures are held, not only pointed to: a new one could else come to
         *  lie at the address of the one that was drawn, and pass for it. */
        class FSheetContents : public FRenderResource
        {
        public:
            FTextureRHIRef Sheet;
            FTextureRHIRef Drawn[NumTiles];

            void Forget()
            {
                Sheet.SafeRelease();
                for (FTextureRHIRef& T : Drawn) { T.SafeRelease(); }
            }
            virtual void ReleaseRHI() override { Forget(); }
        };
        TGlobalResource<FSheetContents> GSheet;

        void DrawTiles(FRHICommandListImmediate& RHICmdList, FTextureRenderTargetResource& Resource, TConstArrayView<FTileDraw> Draws, uint64 InUse)
        {
            // NOTE: a new render target is cleared by the first scene render after it is made, which can be the one these
            // tiles are drawn for: it would wipe them. So that clear is done now. Test: RealisticSensors.Thermal.Use.Sheet.
            Resource.FlushDeferredResourceUpdate(RHICmdList);
            FRHITexture* const SheetRHI = Resource.GetTextureRHI();
            if (!SheetRHI) { return; }
            if (GSheet.Sheet != SheetRHI)   // the first time, or its resource was made again: it holds nothing
            {
                GSheet.Forget();
                GSheet.Sheet = SheetRHI;
            }
            for (int32 Tile = 0; Tile < NumTiles; ++Tile)
            {
                if (!(InUse >> Tile & 1)) { GSheet.Drawn[Tile].SafeRelease(); }
            }

            auto SourceOf = [](const FTileDraw& Draw) { return Draw.Source ? Draw.Source->TextureRHI.GetReference() : nullptr; };
            // One without a texture is drawn black, at every capture, and never held as drawn.
            auto IsNew = [&SourceOf](const FTileDraw& Draw)
            {
                FRHITexture* const Source = SourceOf(Draw);
                return !Source || Draw.bLive || GSheet.Drawn[Draw.Tile] != Source;
            };
            if (!Draws.ContainsByPredicate(IsNew)) { return; }

            FRDGBuilder GraphBuilder(RHICmdList, RDG_EVENT_NAME("RsThermalPictures"));
            const FGlobalShaderMap* const Shaders = GetGlobalShaderMap(GMaxRHIFeatureLevel);
            const FRDGTextureRef Sheet = RegisterExternalTexture(GraphBuilder, SheetRHI, TEXT("RsThermalPictures"));
            FIntRect Drawn;
            for (const FTileDraw& Draw : Draws)
            {
                if (!IsNew(Draw)) { continue; }
                GSheet.Drawn[Draw.Tile] = SourceOf(Draw);
                FRHITexture* const Source = SourceOf(Draw) ? SourceOf(Draw) : GBlackTexture->TextureRHI.GetReference();
                const FIntPoint Corner(Draw.Tile % TilesX * TileTexels, Draw.Tile / TilesX * TileTexels);
                const FIntRect Rect(Corner, Corner + TileTexels);
                // A larger picture is averaged down: a few taps at the source's own mip that is near, or, where it has no
                // mips, as many as cover it, 16 a side at most. A live one is read at its full size only: what fills a render
                // target need not fill its mips. One of 256 x 256 is copied texel by texel.
                const bool bOwnMips = !Draw.bLive && Source->GetNumMips() > 1;
                const FIntVector Size = Source->GetSizeXYZ();
                const float Ratio = FMath::Max(static_cast<float>(FMath::Max(Size.X, Size.Y)) / TileTexels, 1.0f);
                const int32 Taps = FMath::Clamp(FMath::CeilToInt(Ratio), 1, bOwnMips ? 4 : 16);
                FThermalPictureTilePS::FParameters* const P = GraphBuilder.AllocParameters<FThermalPictureTilePS::FParameters>();
                P->Source = Source;
                P->SourceSampler = TStaticSamplerState<SF_Trilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
                P->TileCorner = FVector2f(Corner);
                P->TileSize = TileTexels;
                P->Taps = Taps;
                P->SourceMip = bOwnMips ? FMath::Max(FMath::Log2(Ratio / Taps), 0.0f) : 0.0f;
                P->RenderTargets[0] = FRenderTargetBinding(Sheet, ERenderTargetLoadAction::ELoad);
                FPixelShaderUtils::AddFullscreenPass(GraphBuilder, Shaders, RDG_EVENT_NAME("Tile %d", Draw.Tile),
                    TShaderMapRef<FThermalPictureTilePS>(Shaders), P, Rect);
                if (Drawn.IsEmpty()) { Drawn = Rect; } else { Drawn.Union(Rect); }
            }
            for (int32 Mip = 1; Mip < NumMips; ++Mip)
            {
                FThermalPictureMipPS::FParameters* const P = GraphBuilder.AllocParameters<FThermalPictureMipPS::FParameters>();
                P->Above = GraphBuilder.CreateSRV(FRDGTextureSRVDesc::CreateForMipLevel(Sheet, Mip - 1));
                P->RenderTargets[0] = FRenderTargetBinding(Sheet, ERenderTargetLoadAction::ELoad, static_cast<uint8>(Mip));
                FPixelShaderUtils::AddFullscreenPass(GraphBuilder, Shaders, RDG_EVENT_NAME("Mip %d", Mip),
                    TShaderMapRef<FThermalPictureMipPS>(Shaders), P,
                    FIntRect(Drawn.Min.X >> Mip, Drawn.Min.Y >> Mip, Drawn.Max.X >> Mip, Drawn.Max.Y >> Mip));
            }
            GraphBuilder.Execute();
        }
    }

    int32 FTileBook::TileFor(const UTexture& Texture)
    {
        int32 Take = INDEX_NONE;
        for (int32 Tile = 0; Tile < NumTiles; ++Tile)
        {
            const UTexture* const Has = Tiles[Tile].Texture.Get();
            if (Has == &Texture)
            {
                Tiles[Tile].AskedIn = Capture;
                return Tile;
            }
            const uint64 Asked = Has ? Tiles[Tile].AskedIn : 0;   // its texture has gone: free
            if (Has && Asked == Capture) { continue; }
            const uint64 Best = Take != INDEX_NONE && Tiles[Take].Texture.IsValid() ? Tiles[Take].AskedIn : 0;
            if (Take == INDEX_NONE || Asked < Best) { Take = Tile; }
        }
        if (Take != INDEX_NONE) { Tiles[Take] = FTile{ &Texture, Capture, 0, Capture }; }
        return Take;
    }

    FTileBook& Book()
    {
        check(IsInGameThread());
        static FTileBook TheBook;
        return TheBook;
    }

    namespace
    {
        bool IsPicture(UTexture* Texture)
        {
            const UTexture2D* const Still = Cast<UTexture2D>(Texture);
            return Texture && Texture->GetMaterialType() == MCT_Texture2D && !(Still && Still->IsCurrentlyVirtualTextured());
        }

        /** False while the editor is still building it, and a stand-in is drawn in its place. */
        bool IsBuilt(const UTexture& Texture)
        {
#if WITH_EDITOR
            return !Texture.IsDefaultTexture();
#else
            return true;
#endif
        }

        /** Built, all there and on the card. A still picture is asked for in full. */
        bool IsReady(UTexture& Texture)
        {
            constexpr float KeepInFull_s = 30.0f;
            UTexture2D* const Still = Cast<UTexture2D>(&Texture);
            if (Still) { Still->SetForceMipLevelsToBeResident(KeepInFull_s); }
            // The texture on the card is looked at too: one that the render thread has not made yet is not drawn, only waited for.
            const bool bReady = IsBuilt(Texture) && Texture.GetResource() && Texture.GetResource()->TextureRHI.IsValid()
                && !(Still && (Still->HasPendingInitOrStreaming() || !Still->IsFullyStreamedIn()));
            if (bReady && Book().GivenUp.Num() > 0) { Book().GivenUp.Remove(&Texture); }   // the next recording waits for it again
            return bReady;
        }
    }

    TArray<UTexture*> WaitFor(TConstArrayView<UTexture*> Textures, const double Deadline_s)
    {
        check(IsInGameThread());
        if (!FApp::CanEverRender()) { return {}; }   // no texture ever comes to a card, and no picture is drawn
        TArray<UTexture*> Missing(Textures), Late;
        Missing.RemoveAll([&Late](UTexture* T)
        {
            if (!IsPicture(T)) { return true; }
            const bool bLate = !IsReady(*T) && Book().GivenUp.Contains(T);
            if (bLate) { Late.AddUnique(T); }
            return bLate;
        });
        const double End_s = FPlatformTime::Seconds() + Deadline_s;
        while (true)
        {
            Missing.RemoveAll([](UTexture* T) { return IsReady(*T); });
            if (Missing.Num() == 0 || FPlatformTime::Seconds() > End_s) { break; }
#if WITH_EDITOR
            FAssetCompilingManager::Get().ProcessAsyncTasks();   // a built texture is put in the stand-in's place here
#endif
            for (UTexture* T : Missing)
            {
                // NOTE: this waits for what is on its way without looking at the clock: a read from the disk that has begun.
                UTexture2D* const Still = Cast<UTexture2D>(T);
                if (Still && IsBuilt(*T)) { Still->WaitForStreaming(); }
            }
            FlushRenderingCommands();
            FPlatformProcess::Sleep(0.002f);
        }
        for (const UTexture* T : Missing) { Book().GivenUp.Add(T); }
        Missing.Append(Late);
        return Missing;
    }

    int32 TileToDraw(UTexture* Texture, const UTexture* Sheet, TArray<FTileDraw>& Draws, ENoTile& OutWhy)
    {
        if (Texture == Sheet || !IsPicture(Texture))
        {
            OutWhy = ENoTile::NotAPicture;
            return INDEX_NONE;
        }
        FTileBook& Tiles = Book();
        const int32 Tile = Tiles.TileFor(*Texture);
        if (Tile == INDEX_NONE)
        {
            OutWhy = ENoTile::SheetFull;
            return INDEX_NONE;
        }
        FTileBook::FTile& Mine = Tiles.Tiles[Tile];
        if (Mine.QueuedIn == Tiles.Capture) { return Tile; }   // another spot of this capture asked
        if (IsReady(*Texture))
        {
            Mine.QueuedIn = Tiles.Capture;
            Draws.Add(FTileDraw{ Tile, Texture->GetResource(), !Texture->IsA<UTexture2D>() });
        }
        if (Mine.QueuedIn == 0)
        {
            OutWhy = Tiles.Capture - Mine.GivenIn < MaxWaits ? ENoTile::NotReady : ENoTile::StillNotReady;
            return INDEX_NONE;
        }
        return Tile;   // of one that is on its way again, the tile keeps what was drawn
    }

    void EnqueueDraws(UTextureRenderTarget2D& Sheet, TArray<FTileDraw>&& Draws)
    {
        FTextureRenderTargetResource* const Resource = Sheet.GameThread_GetRenderTargetResource();
        if (Draws.Num() == 0 || !Resource) { return; }
        static_assert(NumTiles == 64, "one bit a tile");
        uint64 InUse = 0;
        for (int32 Tile = 0; Tile < NumTiles; ++Tile) { InUse |= static_cast<uint64>(Book().Tiles[Tile].Texture.IsValid()) << Tile; }
        ENQUEUE_RENDER_COMMAND(RsThermalPictures)([Resource, Draws = MoveTemp(Draws), InUse](FRHICommandListImmediate& RHICmdList)
        {
            DrawTiles(RHICmdList, *Resource, Draws, InUse);
        });
    }

    void SetUsesPictures(const UObject& Sensor, const bool bUses)
    {
        FTileBook& Tiles = Book();
        if (bUses)
        {
            Tiles.Users.Add(&Sensor);
            return;
        }
        if (Tiles.Users.Num() == 0) { return; }
        Tiles.Users.Remove(&Sensor);
        for (auto It = Tiles.Users.CreateIterator(); It; ++It) { if (!It->IsValid()) { It.RemoveCurrent(); } }
        if (Tiles.Users.Num() > 0) { return; }
        for (FTileBook::FTile& Tile : Tiles.Tiles) { Tile = FTileBook::FTile(); }
        ENQUEUE_RENDER_COMMAND(RsThermalPicturesForget)([](FRHICommandListImmediate&) { GSheet.Forget(); });
    }
}
