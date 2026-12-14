// ThermalBranchPins.cpp — see Thermal/ThermalBranchPins.h.
#include "Thermal/ThermalBranchPins.h"

#include "Materials/Material.h"

namespace RS::Thermal::Branch
{
#if WITH_EDITORONLY_DATA
    namespace
    {
        /** Call Visit with the editor-only input of one switched pin (an FColorMaterialInput or FScalarMaterialInput).
         *  @return false for a pin that is not a switched pin. */
        template <class FData, class FVisit>
        bool VisitSwitchedPin(FData& Data, EMaterialProperty Pin, FVisit&& Visit)
        {
            switch (Pin)
            {
            case MP_BaseColor:     Visit(Data.BaseColor);     return true;
            case MP_Metallic:      Visit(Data.Metallic);      return true;
            case MP_Specular:      Visit(Data.Specular);      return true;
            case MP_Roughness:     Visit(Data.Roughness);     return true;
            case MP_EmissiveColor: Visit(Data.EmissiveColor); return true;
            default:               return false;
            }
        }
    }

    TConstArrayView<EMaterialProperty> SwitchedPins()
    {
        static const EMaterialProperty Pins[] = { MP_BaseColor, MP_Metallic, MP_Specular, MP_Roughness, MP_EmissiveColor };
        return MakeArrayView(Pins);
    }

    TArray<EMaterialProperty> SwitchedPinsDrawingTheirConstant(const UMaterial& Material)
    {
        TArray<EMaterialProperty> Out;
        const UMaterialEditorOnlyData* Data = Material.GetEditorOnlyData();
        if (!Data || Material.bUseMaterialAttributes) { return Out; }
        for (const EMaterialProperty Pin : SwitchedPins())
        {
            VisitSwitchedPin(*Data, Pin, [&Out, Pin](const auto& Input)
            {
                if (Input.Expression && Input.UseConstant) { Out.Add(Pin); }
            });
        }
        return Out;
    }

    TArray<EMaterialProperty> ClearConstantOnSwitchedPins(UMaterial& Material)
    {
        TArray<EMaterialProperty> Out;
        UMaterialEditorOnlyData* Data = Material.GetEditorOnlyData();
        if (!Data || Material.bUseMaterialAttributes) { return Out; }
        for (const EMaterialProperty Pin : SwitchedPins())
        {
            VisitSwitchedPin(*Data, Pin, [&Out, Pin](auto& Input)
            {
                if (Input.Expression && Input.UseConstant)
                {
                    Input.UseConstant = 0;
                    Out.Add(Pin);
                }
            });
        }
        return Out;
    }

    FString PinName(EMaterialProperty Pin)
    {
        switch (Pin)
        {
        case MP_BaseColor:     return TEXT("BaseColor");
        case MP_Metallic:      return TEXT("Metallic");
        case MP_Specular:      return TEXT("Specular");
        case MP_Roughness:     return TEXT("Roughness");
        case MP_EmissiveColor: return TEXT("EmissiveColor");
        default:               return FString::Printf(TEXT("pin %d"), static_cast<int32>(Pin));
        }
    }
#endif
}

#if WITH_EDITOR
namespace
{
    TArray<FString> Names(const TArray<EMaterialProperty>& Pins)
    {
        TArray<FString> Out;
        for (const EMaterialProperty Pin : Pins) { Out.Add(RS::Thermal::Branch::PinName(Pin)); }
        return Out;
    }
}

TArray<FString> URsThermalBranchPinLibrary::SwitchedPinsDrawingTheirConstant(UMaterial* Material)
{
    return Material ? Names(RS::Thermal::Branch::SwitchedPinsDrawingTheirConstant(*Material)) : TArray<FString>();
}

TArray<FString> URsThermalBranchPinLibrary::ClearConstantOnSwitchedPins(UMaterial* Material)
{
    if (!Material) { return {}; }
    Material->Modify();
    return Names(RS::Thermal::Branch::ClearConstantOnSwitchedPins(*Material));
}
#endif
