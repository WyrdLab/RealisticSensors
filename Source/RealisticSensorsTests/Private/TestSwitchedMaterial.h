// A material that carries the thermal switch as the scene tool adds it (RS ADR-0057), for the tests whose objects must
// be drawn by material-mode thermal: an object whose material has no switch is left out of its picture.
#pragma once

#include "CoreMinimal.h"

#if WITH_EDITOR

#include "Materials/Material.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialFunction.h"
#include "Thermal/ThermalBranchTable.h"
#include "UObject/Package.h"

namespace RealisticSensorsTests
{
    /** The output of an expression by its name.
     *  @param Expression  The expression.
     *  @param Name        The output's name.
     *  @return Its index; 0 when it has none of that name. */
    inline int32 OutputIndexNamed(const UMaterialExpression& Expression, const TCHAR* Name)
    {
        for (int32 i = 0; i < Expression.Outputs.Num(); ++i)
        {
            if (Expression.Outputs[i].OutputName.ToString() == Name) { return i; }
        }
        return 0;
    }

    /** A material that carries the column parameter the scene tool adds and, unless bFeedPins is false, an
     *  MF_SensorSwitch call whose outputs feed the six switched pins, each from its output of the pin's name, as the
     *  scene tool wires them. Without the call it is a material the walk judges by its column alone in a cooked build.
     *  @param Name       The material's name (transient package).
     *  @param Blend      Its blend mode.
     *  @param bFeedPins  Whether the switch call is added and wired.
     *  @return The material. */
    inline UMaterial* MakeSwitchedMaterial(const TCHAR* Name, EBlendMode Blend = BLEND_Opaque, const bool bFeedPins = true)
    {
        UMaterial* Mat = NewObject<UMaterial>(GetTransientPackage(), Name, RF_Transient);
        Mat->BlendMode = Blend;
        UMaterialExpressionScalarParameter* Column = NewObject<UMaterialExpressionScalarParameter>(Mat);
        Column->ParameterName = RS::Thermal::Branch::ColumnParameterName();
        Column->DefaultValue = 0.0f;
        Mat->GetExpressionCollection().AddExpression(Column);
        UMaterialFunction* SwitchFn = bFeedPins ? LoadObject<UMaterialFunction>(nullptr,
            TEXT("/RealisticSensors/Materials/MaterialFunctions/MF_SensorSwitch.MF_SensorSwitch")) : nullptr;
        if (SwitchFn)
        {
            UMaterialExpressionMaterialFunctionCall* Call = NewObject<UMaterialExpressionMaterialFunctionCall>(Mat);
            Mat->GetExpressionCollection().AddExpression(Call);
            Call->SetMaterialFunction(SwitchFn);
            UMaterialEditorOnlyData* Data = Mat->GetEditorOnlyData();
            Data->BaseColor.Connect(OutputIndexNamed(*Call, TEXT("BaseColor")), Call);
            Data->Metallic.Connect(OutputIndexNamed(*Call, TEXT("Metallic")), Call);
            Data->Specular.Connect(OutputIndexNamed(*Call, TEXT("Specular")), Call);
            Data->Roughness.Connect(OutputIndexNamed(*Call, TEXT("Roughness")), Call);
            Data->EmissiveColor.Connect(OutputIndexNamed(*Call, TEXT("Emissive")), Call);
            Data->Opacity.Connect(OutputIndexNamed(*Call, TEXT("Opacity")), Call);
        }
        Mat->UpdateCachedExpressionData();
        return Mat;
    }
}

#endif // WITH_EDITOR
