// ThermalMirrorRays.cpp — see ThermalMirrorRays.h.
#include "CameraSensors/Segmentation/Thermal/ThermalMirrorRays.h"

#include "Components/SceneCaptureComponent2D.h"
#include "Components/SkinnedMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Core/LogCategories.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "Engine/SkinnedAsset.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "FXRenderingUtils.h"
#include "GlobalShader.h"
#include "HAL/IConsoleManager.h"
#include "ProfilingDebugging/RealtimeGPUProfiler.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "Rendering/NaniteInterface.h"
#include "Rendering/SkeletalMeshLODRenderData.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "RHIResourceCollection.h"
#include "SceneRendererInterface.h"
#include "SceneTexturesConfig.h"
#include "SceneUniformBuffer.h"
#include "SceneView.h"
#include "SceneViewExtension.h"
#include "ShaderParameterStruct.h"
#include "SkeletalRenderPublic.h"
#include "StaticMeshResources.h"
#include "TextureResource.h"
#include "Thermal/ThermalBranchSettings.h"
// NOTE: the one private header of the engine: the delegate that says a plugin needs the ray tracing scene has no public door.
#include "DeferredShadingRenderer.h"

#include <atomic>

DECLARE_GPU_STAT_NAMED(RsThermalMirrorSurface, TEXT("RsThermalMirrorSurface"));
DECLARE_GPU_STAT_NAMED(RsThermalMirrorRays, TEXT("RsThermalMirrorRays"));
DECLARE_GPU_STAT_NAMED(RsThermalMirrorFilter, TEXT("RsThermalMirrorFilter"));
DECLARE_GPU_STAT_NAMED(RsThermalMirrorPicture, TEXT("RsThermalMirrorPicture"));

namespace RS::Thermal::Mirror
{
    namespace
    {
        constexpr int32 GroupX = 8, GroupY = 4;
        /** The picture and the camera's own ray see the same surface when they are no further apart than this, cm, and this share of
         *  the distance. A mesh may be coarser for rays than in the picture. */
        constexpr float Near_cm = 2.0f, NearShare = 0.002f;

        /** In how many ways of a mirror's lobe the sky and the ground are looked up for their mean. */
        constexpr int32 SkyWays = 32;
        /** The filter of the grain: how many pixels it reaches to each side; how wide its bell is, pixels; and how far a neighbour may be
         *  out of a pixel's plane, as a share of the distance. In a parallel view, how far what is mirrored is taken to stand from the
         *  mirror, cm: what is nearer is softened a little, what is farther keeps a little more grain. */
        constexpr int32 FilterReach = 3;
        constexpr float FilterSigma = 2.0f, FilterPlane = 0.01f, FilterPath_cm = 200.0f;

        TAutoConsoleVariable<int32> CVarFilter(
            TEXT("rs.Debug.MirrorFilter"),
            1,
            TEXT("TEST INSTRUMENT. 0 leaves the grain of Config.bMirrorRays in the picture: the mean of each pixel's own rays, which the "
                 "filter is measured against; mirrors_from in sensor_config.json says rays_no_filter then. 1 (default): the filter of RS "
                 "ADR-0067."),
            // NOTE: not ECVF_Cheat, as rs.Debug.PoisonRecycledArrays: the engine refuses a cheat variable from the command line.
            ECVF_Default);

        uint32 BucketOf(const uint32 Component) { return (Component * 2654435761u) >> 7; }   // ThermalMirrorRays.usf, ObjectOf

        /** NOTE: Direct3D 12 alone. Every project with r.RayTracing compiles the shaders, whether a sensor asks for rays or not, and one
         *  that fails stops it. On Vulkan they fail: the engine gives a ray in a compute shader no triangle numbers there
         *  (TraceRayInlineVulkan.ush), nor bindless buffers unless the project switches them on. On Metal nobody has tried. */
        bool ProjectTraces(const EShaderPlatform Platform)
        {
            return IsRayTracingEnabledForProject(Platform) && RHISupportsInlineRayTracing(Platform)
                && IsFeatureLevelSupported(Platform, ERHIFeatureLevel::SM6) && IsD3DPlatform(Platform);
        }

        BEGIN_SHADER_PARAMETER_STRUCT(FPictureParameters, )
            SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
            SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneTextureUniformParameters, SceneTexturesStruct)
            SHADER_PARAMETER(FIntPoint, PictureMin)
            SHADER_PARAMETER(FIntPoint, PictureSize)
            SHADER_PARAMETER(FVector3f, ToWorld)
            SHADER_PARAMETER_TEXTURE(Texture2D, ValuesTex)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, Picture)
        END_SHADER_PARAMETER_STRUCT()

        BEGIN_SHADER_PARAMETER_STRUCT(FSceneParameters, )
            SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneUniformParameters, Scene)
            SHADER_PARAMETER_RDG_BUFFER_SRV(RaytracingAccelerationStructure, TLAS)
            SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FRayTracingSceneMetadataRecord>, RayTracingSceneMetadata)
            SHADER_PARAMETER(uint32, RowSlot)
            SHADER_PARAMETER(uint32, BucketMask)
            SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, Buckets)
            SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FRayObject>, Objects)
            SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float>, Columns)
            SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FRayLod>, Lods)
            SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, Sections)
            SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, SkinnedLods)
            SHADER_PARAMETER_RESOURCE_COLLECTION(FResourceCollection, MeshBuffers)
        END_SHADER_PARAMETER_STRUCT()
        static_assert(sizeof(FRayTable::FObject) == 28 && sizeof(FRayTable::FLod) == 16, "the shader's FRayObject and FRayLod");

        class FSceneDim : SHADER_PERMUTATION_BOOL("SCENE");

        void SetEnvironment(FShaderCompilerEnvironment& Env, const bool bScene, const TCHAR* Pass)
        {
            Env.SetDefine(Pass, 1);
            Env.SetDefine(TEXT("GROUP_X"), GroupX);
            Env.SetDefine(TEXT("GROUP_Y"), GroupY);
            if (!bScene) { return; }
            Env.CompilerFlags.Add(CFLAG_Wave32);
            Env.CompilerFlags.Add(CFLAG_InlineRayTracing);
            Env.SetDefine(TEXT("VF_SUPPORTS_PRIMITIVE_SCENE_DATA"), 1);
        }

        class FSurfaceCS : public FGlobalShader
        {
        public:
            DECLARE_GLOBAL_SHADER(FSurfaceCS);
            SHADER_USE_PARAMETER_STRUCT(FSurfaceCS, FGlobalShader);
            using FPermutationDomain = TShaderPermutationDomain<FSceneDim>;
            BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
                SHADER_PARAMETER_STRUCT_INCLUDE(FPictureParameters, Of)
                SHADER_PARAMETER_STRUCT_INCLUDE(FSceneParameters, In)
                SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutNormal)
                SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutFlat)
            END_SHADER_PARAMETER_STRUCT()
            static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters) { return ProjectTraces(Parameters.Platform); }
            static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& Env)
            {
                FGlobalShader::ModifyCompilationEnvironment(Parameters, Env);
                SetEnvironment(Env, FPermutationDomain(Parameters.PermutationId).Get<FSceneDim>(), TEXT("PASS_SURFACE"));
                Env.SetDefine(TEXT("NEAR_CM"), Near_cm);
                Env.SetDefine(TEXT("NEAR_SHARE"), NearShare);
            }
        };

        class FRaysCS : public FGlobalShader
        {
        public:
            DECLARE_GLOBAL_SHADER(FRaysCS);
            SHADER_USE_PARAMETER_STRUCT(FRaysCS, FGlobalShader);
            using FPermutationDomain = TShaderPermutationDomain<FSceneDim>;
            BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
                SHADER_PARAMETER_STRUCT_INCLUDE(FPictureParameters, Of)
                SHADER_PARAMETER_STRUCT_INCLUDE(FSceneParameters, In)
                SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, NormalTex)
                SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, FlatTex)
                SHADER_PARAMETER_TEXTURE(Texture2D, ShadowTex)
                SHADER_PARAMETER_SAMPLER(SamplerState, ShadowTexSampler)
                SHADER_PARAMETER_TEXTURE(Texture2D, PictureTex)
                SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float>, PlaceOfT)
                SHADER_PARAMETER(uint32, RaysPerPixel)
                SHADER_PARAMETER(uint32, Frame)
                SHADER_PARAMETER(FVector2f, Ends)
                SHADER_PARAMETER(uint32, Filter)
                SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float>, OutPlain)
                SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float2>, OutRays)
            END_SHADER_PARAMETER_STRUCT()
            static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters) { return ProjectTraces(Parameters.Platform); }
            static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& Env)
            {
                FGlobalShader::ModifyCompilationEnvironment(Parameters, Env);
                SetEnvironment(Env, FPermutationDomain(Parameters.PermutationId).Get<FSceneDim>(), TEXT("PASS_RAYS"));
                Env.SetDefine(TEXT("SKY_WAYS"), SkyWays);
                Env.SetDefine(TEXT("PLACE_FIRST_C"), FMirrorRays::PlaceFirst_C);
                Env.SetDefine(TEXT("PLACE_ENTRIES"), FMirrorRays::PlaceEntries);
            }
        };

        class FFilterCS : public FGlobalShader
        {
        public:
            DECLARE_GLOBAL_SHADER(FFilterCS);
            SHADER_USE_PARAMETER_STRUCT(FFilterCS, FGlobalShader);
            BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
                SHADER_PARAMETER_STRUCT_INCLUDE(FPictureParameters, Of)
                SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, NormalTex)
                SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, PlainTex)
                SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float2>, RaysTex)
                SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float>, OutPlace)
            END_SHADER_PARAMETER_STRUCT()
            static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters) { return ProjectTraces(Parameters.Platform); }
            static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& Env)
            {
                FGlobalShader::ModifyCompilationEnvironment(Parameters, Env);
                SetEnvironment(Env, false, TEXT("PASS_FILTER"));
                Env.SetDefine(TEXT("SCENE"), 0);
                Env.SetDefine(TEXT("FILTER_REACH"), FilterReach);
                Env.SetDefine(TEXT("FILTER_SIGMA"), FilterSigma);
                Env.SetDefine(TEXT("FILTER_PLANE"), FilterPlane);
                Env.SetDefine(TEXT("FILTER_PATH_CM"), FilterPath_cm);
            }
        };

        class FPictureCS : public FGlobalShader
        {
        public:
            DECLARE_GLOBAL_SHADER(FPictureCS);
            SHADER_USE_PARAMETER_STRUCT(FPictureCS, FGlobalShader);
            BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
                SHADER_PARAMETER_STRUCT_INCLUDE(FPictureParameters, Of)
                SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, NormalTex)
                SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, FlatTex)
                SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, PlaceTex)
                SHADER_PARAMETER(float, Knee)
                SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutPicture)
            END_SHADER_PARAMETER_STRUCT()
            static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters) { return ProjectTraces(Parameters.Platform); }
            static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& Env)
            {
                FGlobalShader::ModifyCompilationEnvironment(Parameters, Env);
                SetEnvironment(Env, false, TEXT("PASS_PICTURE"));
                Env.SetDefine(TEXT("SCENE"), 0);
            }
        };

        IMPLEMENT_GLOBAL_SHADER(FSurfaceCS, "/RealisticSensors/Private/ThermalMirrorRays.usf", "SurfaceCS", SF_Compute);
        IMPLEMENT_GLOBAL_SHADER(FRaysCS, "/RealisticSensors/Private/ThermalMirrorRays.usf", "RaysCS", SF_Compute);
        IMPLEMENT_GLOBAL_SHADER(FFilterCS, "/RealisticSensors/Private/ThermalMirrorRays.usf", "FilterCS", SF_Compute);
        IMPLEMENT_GLOBAL_SHADER(FPictureCS, "/RealisticSensors/Private/ThermalMirrorRays.usf", "PictureCS", SF_Compute);

        /** True while the render thread draws a picture that wants rays: what the engine's question is answered with. */
        std::atomic<bool> GDrawing{ false };
        /** The answer, on the render thread, while any sensor has rays. */
        FDelegateHandle GAnswer;
        int32 GAnswerUsers = 0;

        /** An array as a buffer the shader reads, kept over the pictures; the engine makes none of nothing. */
        template <typename T>
        TRefCountPtr<FRDGPooledBuffer> Keep(FRDGBuilder& GraphBuilder, const TCHAR* Name, const TArray<T>& Data)
        {
            static const T Nothing{};
            const int32 Num = FMath::Max(Data.Num(), 1);
            return GraphBuilder.ConvertToExternalBuffer(
                CreateStructuredBuffer(GraphBuilder, Name, sizeof(T), Num, Data.Num() > 0 ? Data.GetData() : &Nothing, Num * sizeof(T)));
        }
    }

    bool CanTraceRays()
    {
        if (!GIsRHIInitialized || GUsingNullRHI) { return false; }
        const EShaderPlatform Platform = GMaxRHIShaderPlatform;
        if (!ProjectTraces(Platform) || !CanUseInlineRayTracing(Platform) || !IsRayTracingEnabled(Platform)) { return false; }
        // What the engine asks before it makes the rays' scene for a view that a plugin lights (ShouldRenderPluginRayTracingGlobalIllumination
        // and ShouldRenderRayTracingEffect), and for a capture's view. NOTE: it asks for ray tracing pipelines, though the rays here need none.
        auto IsOff = [](const TCHAR* const Name)
        {
            const IConsoleVariable* const Switch = IConsoleManager::Get().FindConsoleVariable(Name);
            return Switch && Switch->GetInt() == 0;
        };
        if (!CanUseRayTracingShaders(Platform) || IsOff(TEXT("r.RayTracing.AllowPipeline"))
            || IsOff(TEXT("r.RayTracing.ForceAllRayTracingEffects")) || IsOff(TEXT("r.RayTracing.SceneCaptures"))) { return false; }
        // Otherwise a Nanite mesh's triangles are in buffers of Nanite's own, without the sections and vertices of the mesh.
        return Nanite::GetRayTracingMode() == Nanite::ERayTracingMode::Fallback;
    }

    bool FiltersGrain() { return CVarFilter.GetValueOnGameThread() != 0; }

    const FRayTable::FObject* FRayTable::Find(const uint32 Component) const
    {
        const uint32 Mask = Buckets.Num() - 1;
        for (int32 i = 0; i < Buckets.Num(); ++i)
        {
            const uint32 Object = Buckets[(BucketOf(Component) + i) & Mask];
            if (Object == 0) { return nullptr; }
            if (Objects[Object - 1].Component == Component) { return &Objects[Object - 1]; }
        }
        return nullptr;
    }

    /** The table, with where the vertex buffers of its levels of detail are. Never changed once the render thread has it. */
    struct FMirrorRays::FMeshes
    {
        FRayTable Table;
        /** Of each level of detail. NOTE: read on the render thread, in the picture they were checked for (IsStale) alone. */
        TArray<const FStaticMeshVertexBuffers*> Buffers;
        /** The animated ones, by FObject::Skinned. */
        TArray<TWeakObjectPtr<USkinnedMeshComponent>> Skinned;
        /** Each mesh and the render data the table has of it. */
        TArray<TPair<TWeakObjectPtr<UObject>, const void*>> Made;

        static const void* DataOf(const UObject* Asset)
        {
            if (const UStaticMesh* const Static = Cast<UStaticMesh>(Asset)) { return Static->GetRenderData(); }
            if (const USkinnedAsset* const Skinned = Cast<USkinnedAsset>(Asset)) { return Skinned->GetResourceForRendering(); }
            return nullptr;
        }
    };

    /** The view extension that asks for the ray tracing scene and queues the passes. Render thread, but for SetupView. */
    class FMirrorRays::FPasses final : public ISceneViewExtension
    {
    public:
        virtual ~FPasses() = default;

        struct FNext
        {
            FPicture Picture;
            TSharedPtr<const FMeshes, ESPMode::ThreadSafe> Meshes;
            TArray<const FSkeletalMeshObject*> Skinned;
            uint32 RowSlot = 0;
            FString Sensor;
        };

        void Begin(FNext&& InNext)
        {
            Next = MoveTemp(InNext);
            bQueued = false;
            GDrawing = true;
        }

        void End()
        {
            GDrawing = false;
            if (!bQueued) { UE_LOG(LogRealisticSensors, Error, TEXT("ThermalSensor[material] %s: the rays of a picture were not traced; its mirrors read wrong."), *Next.Sensor); }
            Next.Picture = FPicture();
            Next.Skinned.Reset();
        }

        // The engine keeps the buffers of the triangles at hand for a ray in a compute shader only when it is asked.
        virtual ESceneViewExtensionFlags GetFlags() const override { return ESceneViewExtensionFlags::RequiresHardwareInlineRayTracing; }

        virtual void SetupView(FSceneViewFamily& InViewFamily, FSceneView& InView) override
        {
            // The engine asks the delegate only for a view with this method. The thermal pass has its lighting off, so nothing
            // else reads it.
            InView.FinalPostProcessSettings.DynamicGlobalIlluminationMethod = EDynamicGlobalIlluminationMethod::Plugin;
        }

        // After the picture is in the sensor's target: the see-through surfaces are drawn, and what the sensor reads back is queued later.
        virtual void PostRenderView_RenderThread(FRDGBuilder& GraphBuilder, FSceneView& View) override
        {
            const FRDGTextureRef Target = View.Family && View.Family->RenderTarget ? View.Family->RenderTarget->GetRenderTargetTexture(GraphBuilder) : nullptr;
            auto TextureOf = [](const FTextureRenderTargetResource* Resource) { return Resource ? Resource->TextureRHI.GetReference() : nullptr; };
            FRHITexture* const Values = TextureOf(Next.Picture.Values);
            FRHITexture* const Shadow = TextureOf(Next.Picture.Shadow);
            FRHITexture* const Pictures = TextureOf(Next.Picture.Pictures);
            if (!Target || !Values || !Shadow || !Pictures || !Next.Meshes) { return; }   // End says it

            const FIntRect Rect = UE::FXRenderingUtils::GetRawViewRectUnsafe(View);
            const FIntVector Groups = FComputeShaderUtils::GetGroupCount(Rect.Size(), FIntPoint(GroupX, GroupY));
            FPictureParameters Of;
            Of.View = View.ViewUniformBuffer;
            Of.SceneTexturesStruct = UE::FXRenderingUtils::GetOrCreateSceneTextureUniformBuffer(GraphBuilder,
                MakeConstStridedView(sizeof(FSceneView), &View, 1), View.GetFeatureLevel());
            Of.PictureMin = Rect.Min;
            Of.PictureSize = Rect.Size();
            Of.ToWorld = FVector3f(-View.ViewMatrices.GetPreViewTranslation());
            Of.ValuesTex = Values;
            Of.Picture = Target;

            FSceneParameters In;
            const bool bScene = FillScene(GraphBuilder, View, In);
            FSurfaceCS::FPermutationDomain Permutation;
            Permutation.Set<FSceneDim>(bScene);
            FGlobalShaderMap* const Shaders = GetGlobalShaderMap(View.GetFeatureLevel());
            auto Make = [&](const EPixelFormat Format, const TCHAR* Name)
            {
                return GraphBuilder.CreateTexture(FRDGTextureDesc::Create2D(Rect.Size(), Format, FClearValueBinding::None,
                    TexCreate_UAV | TexCreate_ShaderResource), Name);
            };
            const FRDGTextureRef Normal = Make(PF_A32B32G32R32F, TEXT("RsThermal.Mirror.Normal"));
            const FRDGTextureRef Flat = Make(PF_FloatRGBA, TEXT("RsThermal.Mirror.Flat"));
            const FRDGTextureRef Plain = Make(PF_R32_FLOAT, TEXT("RsThermal.Mirror.Plain"));
            const FRDGTextureRef Rays = Make(PF_G32R32F, TEXT("RsThermal.Mirror.Rays"));
            const FRDGTextureRef Place = Make(PF_R32_FLOAT, TEXT("RsThermal.Mirror.Place"));
            {
                RDG_EVENT_SCOPE_STAT(GraphBuilder, RsThermalMirrorSurface, "RsThermalMirrorSurface");
                FSurfaceCS::FParameters* const P = GraphBuilder.AllocParameters<FSurfaceCS::FParameters>();
                P->Of = Of;
                P->In = In;
                P->OutNormal = GraphBuilder.CreateUAV(Normal);
                P->OutFlat = GraphBuilder.CreateUAV(Flat);
                FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("RsThermalMirrorSurface"), TShaderMapRef<FSurfaceCS>(Shaders, Permutation), P, Groups);
            }
            {
                RDG_EVENT_SCOPE_STAT(GraphBuilder, RsThermalMirrorRays, "RsThermalMirrorRays");
                FRaysCS::FParameters* const P = GraphBuilder.AllocParameters<FRaysCS::FParameters>();
                P->Of = Of;
                P->In = In;
                P->NormalTex = Normal;
                P->FlatTex = Flat;
                P->ShadowTex = Shadow;
                P->ShadowTexSampler = Next.Picture.Shadow->SamplerStateRHI;
                P->PictureTex = Pictures;
                P->PlaceOfT = GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder, TEXT("RsThermal.Mirror.PlaceOfT"), Next.Picture.PlaceOfT));
                P->RaysPerPixel = Next.Picture.RaysPerPixel;
                P->Frame = static_cast<uint32>(Next.Picture.Frame);
                P->Ends = Next.Picture.Ends;
                P->Filter = Next.Picture.bFilter ? 1 : 0;
                P->OutPlain = GraphBuilder.CreateUAV(Plain);
                P->OutRays = GraphBuilder.CreateUAV(Rays);
                FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("RsThermalMirrorRays %d", Next.Picture.RaysPerPixel), TShaderMapRef<FRaysCS>(Shaders, Permutation), P, Groups);
            }
            {
                RDG_EVENT_SCOPE_STAT(GraphBuilder, RsThermalMirrorFilter, "RsThermalMirrorFilter");
                FFilterCS::FParameters* const P = GraphBuilder.AllocParameters<FFilterCS::FParameters>();
                P->Of = Of;
                P->NormalTex = Normal;
                P->PlainTex = Plain;
                P->RaysTex = Rays;
                P->OutPlace = GraphBuilder.CreateUAV(Place);
                FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("RsThermalMirrorFilter"), TShaderMapRef<FFilterCS>(Shaders), P, Groups);
            }
            {
                RDG_EVENT_SCOPE_STAT(GraphBuilder, RsThermalMirrorPicture, "RsThermalMirrorPicture");
                const FRDGTextureRef Out = GraphBuilder.CreateTexture(FRDGTextureDesc::Create2D(Target->Desc.Extent, Target->Desc.Format,
                    FClearValueBinding::None, TexCreate_UAV | TexCreate_ShaderResource), TEXT("RsThermal.Mirror.Picture"));
                FPictureCS::FParameters* const P = GraphBuilder.AllocParameters<FPictureCS::FParameters>();
                P->Of = Of;
                P->NormalTex = Normal;
                P->FlatTex = Flat;
                P->PlaceTex = Place;
                P->Knee = Next.Picture.Knee;
                P->OutPicture = GraphBuilder.CreateUAV(Out);
                FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("RsThermalMirrorPicture"), TShaderMapRef<FPictureCS>(Shaders), P, Groups);
                FRHICopyTextureInfo Copy;
                Copy.Size = FIntVector(Rect.Width(), Rect.Height(), 1);
                Copy.SourcePosition = Copy.DestPosition = FIntVector(Rect.Min.X, Rect.Min.Y, 0);
                AddCopyTexturePass(GraphBuilder, Out, Target, Copy);
            }
            bQueued = true;
        }

    private:
        /** The ray tracing scene of the view and the table; false, said once, where the engine made none. */
        bool FillScene(FRDGBuilder& GraphBuilder, FSceneView& View, FSceneParameters& Out)
        {
            const FSceneInterface* const Scene = View.Family->Scene;
            const FRDGBufferRef Bindings = View.GetInlineRayTracingBindingDataBuffer();
            Out.TLAS = Scene && UE::FXRenderingUtils::RayTracing::HasRayTracingScene(*Scene)
                ? UE::FXRenderingUtils::RayTracing::GetRayTracingSceneViewRDG(*Scene, View) : nullptr;
            if (!Out.TLAS || !Bindings)
            {
                if (!bSaidNoScene)
                {
                    bSaidNoScene = true;
                    UE_LOG(LogRealisticSensors, Error, TEXT("ThermalSensor[material] %s: the engine made no ray tracing scene for this picture; its mirrors show sky and ground alone (said once)."), *Next.Sensor);
                }
                return false;
            }
            Out.Scene = GetSceneUniformBufferRef(GraphBuilder, View);
            Out.RayTracingSceneMetadata = GraphBuilder.CreateSRV(Bindings);
            Out.RowSlot = Next.RowSlot;

            const FRayTable& Table = Next.Meshes->Table;
            if (Kept != Next.Meshes)
            {
                Kept = Next.Meshes;
                Buckets = Keep(GraphBuilder, TEXT("RsThermal.Mirror.Buckets"), Table.Buckets);
                Objects = Keep(GraphBuilder, TEXT("RsThermal.Mirror.Objects"), Table.Objects);
                Columns = Keep(GraphBuilder, TEXT("RsThermal.Mirror.Columns"), Table.Columns);
                Sections = Keep(GraphBuilder, TEXT("RsThermal.Mirror.Sections"), Table.Sections);
                Lods.SafeRelease();
            }
            KeepMeshBuffers(GraphBuilder, Table);
            TArray<uint32> SkinnedLods;   // read now: the engine chose the level of detail for this picture
            for (const FSkeletalMeshObject* const Object : Next.Skinned) { SkinnedLods.Add(Object ? static_cast<uint32>(FMath::Max(Object->GetRayTracingLOD(), 0)) : MAX_uint32); }
            if (SkinnedLods.Num() == 0) { SkinnedLods.Add(MAX_uint32); }

            auto Read = [&GraphBuilder](const TRefCountPtr<FRDGPooledBuffer>& Buffer) { return GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(Buffer)); };
            Out.BucketMask = FMath::Max(Table.Buckets.Num(), 1) - 1;
            Out.Buckets = Read(Buckets);
            Out.Objects = Read(Objects);
            Out.Columns = Read(Columns);
            Out.Sections = Read(Sections);
            Out.Lods = Read(Lods);
            Out.SkinnedLods = GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder, TEXT("RsThermal.Mirror.SkinnedLods"), SkinnedLods));
            Out.MeshBuffers = Collection;
            return true;
        }

        /** The meshes' vertex buffers, as the engine has them loaded now: a level of detail comes and goes with streaming. */
        void KeepMeshBuffers(FRDGBuilder& GraphBuilder, const FRayTable& Table)
        {
            TArray<FRHIShaderResourceView*> Views;
            Views.Reserve(3 * Table.Lods.Num() + 3);
            for (const FStaticMeshVertexBuffers* const Buffers : Next.Meshes->Buffers)
            {
                Views.Add(Buffers->StaticMeshVertexBuffer.GetTangentsSRV());
                Views.Add(Buffers->StaticMeshVertexBuffer.GetTexCoordsSRV());
                Views.Add(Buffers->PositionVertexBuffer.GetSRV());
            }
            if (Lods && Views == LastViews) { return; }
            LastViews = Views;
            TArray<FRayTable::FLod> Loaded = Table.Lods;
            TArray<FRHIResourceCollectionMember> Members;
            for (int32 i = 0; i < Views.Num(); ++i)
            {
                // One that is not loaded has no vertices, and the shader reads none of it.
                if (!Views[i]) { Loaded[i / 3].NumVertices = 0; }
                Members.Emplace(Views[i] ? Views[i] : GWhiteVertexBufferWithSRV->ShaderResourceViewRHI.GetReference());
            }
            if (Members.Num() == 0) { Members.Emplace(GWhiteVertexBufferWithSRV->ShaderResourceViewRHI.GetReference()); }
            Collection = GraphBuilder.RHICmdList.CreateResourceCollection(Members);   // holds the views, so none of LastViews is another one at the same address
            Lods = Keep(GraphBuilder, TEXT("RsThermal.Mirror.Lods"), Loaded);
        }

        FNext Next;
        bool bQueued = false;
        bool bSaidNoScene = false;
        TSharedPtr<const FMeshes, ESPMode::ThreadSafe> Kept;   // what the buffers below hold
        TRefCountPtr<FRDGPooledBuffer> Buckets, Objects, Columns, Sections, Lods;
        TArray<FRHIShaderResourceView*> LastViews;
        FRHIResourceCollectionRef Collection;
    };

    FMirrorRays::FMirrorRays() : Meshes(MakeShared<FMeshes, ESPMode::ThreadSafe>()), Passes(MakeShared<FPasses, ESPMode::ThreadSafe>())
    {
        // On the render thread, which asks: the delegate has no lock.
        ENQUEUE_RENDER_COMMAND(RsThermalMirrorAnswer)([](FRHICommandListImmediate&)
        {
            if (GAnswerUsers++ > 0) { return; }
            GAnswer = FGlobalIlluminationPluginDelegates::AnyRayTracingPassEnabled().AddLambda([](bool& bAny) { bAny |= GDrawing.load(); });
        });
    }

    FMirrorRays::~FMirrorRays()
    {
        ENQUEUE_RENDER_COMMAND(RsThermalMirrorNoAnswer)([Last = MoveTemp(Passes)](FRHICommandListImmediate&)
        {
            if (--GAnswerUsers > 0) { return; }
            FGlobalIlluminationPluginDelegates::AnyRayTracingPassEnabled().Remove(GAnswer);
            GAnswer.Reset();
        });
    }

    const FRayTable& FMirrorRays::GetTable() const { return Meshes->Table; }

    void FMirrorRays::Gather(TConstArrayView<FSource> Sources)
    {
        Drawn = TArray<FSource>(Sources);
        Rebuild();
    }

    bool FMirrorRays::IsStale() const
    {
        for (const TPair<TWeakObjectPtr<UObject>, const void*>& Mesh : Meshes->Made)
        {
            if (FMeshes::DataOf(Mesh.Key.Get()) != Mesh.Value) { return true; }
        }
        return false;
    }

    void FMirrorRays::Rebuild()
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(Thermal_MirrorRays_Table);
        const TSharedRef<FMeshes, ESPMode::ThreadSafe> New = MakeShared<FMeshes, ESPMode::ThreadSafe>();
        FRayTable& Table = New->Table;
        TMap<const void*, FIntPoint> LodsOf;   // the first level of detail of a mesh's render data, and how many
        auto AddLod = [&](const FStaticMeshVertexBuffers& Buffers, const TArray<uint32, TInlineAllocator<16>>& Slots)
        {
            FRayTable::FLod& Lod = Table.Lods.AddDefaulted_GetRef();
            Lod.FirstSection = Table.Sections.Num();
            Lod.NumSections = Slots.Num();
            Lod.NumUVs = Buffers.StaticMeshVertexBuffer.GetNumTexCoords();
            Lod.NumVertices = Buffers.PositionVertexBuffer.GetNumVertices();
            Table.Sections.Append(Slots);
            New->Buffers.Add(&Buffers);
        };
        for (const FSource& Source : Drawn)
        {
            UMeshComponent* const Mesh = Source.Mesh.Get();
            if (!Mesh || Source.SlotLines.Num() == 0) { continue; }
            FRayTable::FObject& Object = Table.Objects.AddDefaulted_GetRef();
            Object.Component = Mesh->GetPrimitiveSceneId().PrimIDValue;
            Object.FirstSlot = Table.Columns.Num();
            Object.FirstColumn = static_cast<float>(Source.SlotLines[0].Value.Column);
            for (const TPair<int32, Branch::FCell>& Slot : Source.SlotLines)
            {
                if (Slot.Key < 0) { continue; }
                const uint32 At = Object.FirstSlot + Slot.Key;
                while (static_cast<uint32>(Table.Columns.Num()) <= At) { Table.Columns.Add(-1.0f); }
                Table.Columns[At] = static_cast<float>(Slot.Value.Column);
            }
            Object.NumSlots = Table.Columns.Num() - Object.FirstSlot;

            UStaticMeshComponent* const Static = Cast<UStaticMeshComponent>(Mesh);
            USkinnedMeshComponent* const Skinned = Static ? nullptr : Cast<USkinnedMeshComponent>(Mesh);
            UObject* const Asset = Static ? static_cast<UObject*>(Static->GetStaticMesh()) : Skinned ? static_cast<UObject*>(Skinned->GetSkinnedAsset()) : nullptr;
            const void* const Data = FMeshes::DataOf(Asset);
            if (Skinned)
            {
                Object.Skinned = New->Skinned.Num();
                New->Skinned.Add(Skinned);
            }
            if (!Data) { continue; }
            const FIntPoint* Found = LodsOf.Find(Data);
            if (!Found)
            {
                const int32 First = Table.Lods.Num();
                // The engine makes one part of the ray tracing mesh of each section, in their order.
                if (Static)
                {
                    const FStaticMeshRayTracingProxy* const Proxy = static_cast<const FStaticMeshRenderData*>(Data)->RayTracingProxy;
                    for (int32 i = 0; Proxy && i < Proxy->LODs.Num(); ++i)
                    {
                        const FStaticMeshRayTracingProxyLOD& Lod = Proxy->LODs[i];
                        TArray<uint32, TInlineAllocator<16>> Slots;
                        for (const FStaticMeshSection& Section : *Lod.Sections) { Slots.Add(Section.MaterialIndex); }
                        AddLod(*Lod.VertexBuffers, Slots);
                    }
                }
                else
                {
                    const USkinnedAsset& Animated = *CastChecked<USkinnedAsset>(Asset);
                    const FSkeletalMeshRenderData& Render = *static_cast<const FSkeletalMeshRenderData*>(Data);
                    for (int32 i = 0; i < Render.LODRenderData.Num(); ++i)
                    {
                        const FSkeletalMeshLODInfo* const Info = Animated.GetLODInfo(i);
                        TArray<uint32, TInlineAllocator<16>> Slots;
                        for (const FSkelMeshRenderSection& Section : Render.LODRenderData[i].RenderSections)
                        {
                            const int32 Mapped = Info && Info->LODMaterialMap.IsValidIndex(Slots.Num()) ? Info->LODMaterialMap[Slots.Num()] : INDEX_NONE;
                            Slots.Add(Animated.IsValidMaterialIndex(Mapped) ? Mapped : Section.MaterialIndex);
                        }
                        AddLod(Render.LODRenderData[i].StaticVertexBuffers, Slots);
                    }
                }
                New->Made.Emplace(Asset, Data);
                Found = &LodsOf.Add(Data, FIntPoint(First, Table.Lods.Num() - First));
            }
            Object.FirstLod = Found->X;
            Object.NumLods = Found->Y;
        }

        Table.Buckets.SetNumZeroed(FMath::RoundUpToPowerOfTwo(FMath::Max(2 * Table.Objects.Num(), 2)));
        const uint32 Mask = Table.Buckets.Num() - 1;
        for (int32 i = 0; i < Table.Objects.Num(); ++i)
        {
            uint32 At = BucketOf(Table.Objects[i].Component) & Mask;
            while (Table.Buckets[At] != 0) { At = (At + 1) & Mask; }
            Table.Buckets[At] = i + 1;
        }
        Meshes = New;
    }

    void FMirrorRays::Draw(USceneCaptureComponent2D& Capture, TFunctionRef<void()> Render)
    {
        // The capture sends what changed since the last frame to the render thread itself, first thing. Done here already, so that an
        // animated mesh that is made anew by it is the one that is asked for its level of detail.
        if (UWorld* const World = Capture.GetWorld()) { World->SendAllEndOfFrameUpdates(); }
        if (IsStale()) { Rebuild(); }

        FPasses::FNext Now;
        Now.Picture = MoveTemp(Next);
        Now.Meshes = Meshes;
        for (const TWeakObjectPtr<USkinnedMeshComponent>& Skinned : Meshes->Skinned)
        {
            const USkinnedMeshComponent* const Mesh = Skinned.Get();
            Now.Skinned.Add(Mesh ? Mesh->MeshObject : nullptr);
        }
        Now.RowSlot = GetDefault<URsThermalBranchSettings>()->RowSlot;
        Now.Sensor = Capture.GetName();

        const bool bWasTracing = Capture.bUseRayTracingIfEnabled;
        Capture.bUseRayTracingIfEnabled = true;
        Capture.SceneViewExtensions.Add(Passes);
        ENQUEUE_RENDER_COMMAND(RsThermalMirrorBegin)([Passes = Passes, Now = MoveTemp(Now)](FRHICommandListImmediate&) mutable { Passes->Begin(MoveTemp(Now)); });
        Render();
        ENQUEUE_RENDER_COMMAND(RsThermalMirrorEnd)([Passes = Passes](FRHICommandListImmediate&) { Passes->End(); });
        Capture.SceneViewExtensions.RemoveAll([this](const TWeakPtr<ISceneViewExtension, ESPMode::ThreadSafe>& One) { return One == Passes; });
        Capture.bUseRayTracingIfEnabled = bWasTracing;
    }
}
