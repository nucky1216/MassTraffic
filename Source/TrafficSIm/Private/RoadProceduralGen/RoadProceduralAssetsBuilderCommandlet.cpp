#include "RoadProceduralGen/RoadProceduralAssetsBuilderCommandlet.h"

URoadProceduralAssetsBuilderCommandlet::URoadProceduralAssetsBuilderCommandlet()
{
	IsClient = false;
	IsServer = false;
	IsEditor = true;
	LogToConsole = true;
}

#if WITH_EDITOR

#include "AssetRegistry/AssetRegistryModule.h"
#include "Engine/Blueprint.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "Factories/MaterialFactoryNew.h"
#include "Factories/MaterialInstanceConstantFactoryNew.h"
#include "HAL/FileManager.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionAppendVector.h"
#include "Materials/MaterialExpressionComponentMask.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionCustom.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureCoordinate.h"
#include "Materials/MaterialExpressionTextureSampleParameter2D.h"
#include "Materials/MaterialExpressionTime.h"
#include "Materials/MaterialExpressionTransformPosition.h"
#include "Materials/MaterialExpressionWorldPosition.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Misc/CommandLine.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "RoadProceduralGen/RoadMarkingCPDDriver.h"
#include "RoadProceduralGen/RoadProceduralGenTypes.h"
#include "RoadProceduralGen/RoadProceduralGeneratorActor.h"
#include "RoadProceduralGen/RoadProceduralStyleDataAsset.h"
#include "ShaderCompiler.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"

namespace
{
	constexpr const TCHAR* RoadProceduralBasePath = TEXT("/Game/Blender2UE/RoadProcedural");
	constexpr const TCHAR* RoadProceduralMatPath = TEXT("/Game/Blender2UE/RoadProcedural/Materials");

	template <typename TAsset>
	TAsset* LoadRequiredAsset(const TCHAR* AssetObjectPath, TArray<FString>& OutErrors)
	{
		TAsset* Loaded = LoadObject<TAsset>(nullptr, AssetObjectPath);
		if (!Loaded)
		{
			OutErrors.Add(FString::Printf(TEXT("缺少已入库资产: %s"), AssetObjectPath));
		}
		return Loaded;
	}

	bool SaveGeneratedPackage(UObject* Asset, FString& OutError)
	{
		if (!Asset)
		{
			OutError = TEXT("SaveGeneratedPackage: Asset 为空");
			return false;
		}
		UPackage* Pkg = Asset->GetOutermost();
		if (!Pkg)
		{
			OutError = FString::Printf(TEXT("SaveGeneratedPackage: 无法找到 Package (%s)"), *Asset->GetName());
			return false;
		}

		FString PackageFilename;
		if (!FPackageName::TryConvertLongPackageNameToFilename(
			Pkg->GetName(),
			PackageFilename,
			FPackageName::GetAssetPackageExtension()))
		{
			OutError = FString::Printf(TEXT("无法转换包名至磁盘路径: %s"), *Pkg->GetName());
			return false;
		}

		IFileManager::Get().MakeDirectory(*FPaths::GetPath(PackageFilename), true);

		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		SaveArgs.SaveFlags = SAVE_NoError;
		SaveArgs.bWarnOfLongFilename = false;
		SaveArgs.bSlowTask = false;

		if (!UPackage::SavePackage(Pkg, Asset, *PackageFilename, SaveArgs))
		{
			OutError = FString::Printf(TEXT("SavePackage 失败: %s -> %s"), *Pkg->GetName(), *PackageFilename);
			return false;
		}

		UE_LOG(LogRoadProceduralGen, Log, TEXT("[SAVED] %s -> %s"), *Pkg->GetName(), *PackageFilename);
		return true;
	}

	template <typename TExpr>
	TExpr* AddMatExpr(UMaterial* Material, int32 PosX, int32 PosY)
	{
		TExpr* Expr = NewObject<TExpr>(Material);
		Expr->MaterialExpressionEditorX = PosX;
		Expr->MaterialExpressionEditorY = PosY;
		Material->GetExpressionCollection().AddExpression(Expr);
		return Expr;
	}

	UMaterialExpressionScalarParameter* AddCPDScalar(
		UMaterial* Material,
		const TCHAR* ParamName,
		uint8 PrimitiveIndex,
		float DefaultVal,
		int32 PosX,
		int32 PosY)
	{
		UMaterialExpressionScalarParameter* Param = AddMatExpr<UMaterialExpressionScalarParameter>(Material, PosX, PosY);
		Param->ParameterName = ParamName;
		Param->Group = TEXT("CPD_RoadSlots");
		Param->DefaultValue = DefaultVal;
		Param->bUseCustomPrimitiveData = true;
		Param->PrimitiveDataIndex = PrimitiveIndex;
		return Param;
	}

	UMaterialExpressionAppendVector* PackFourScalars(
		UMaterial* Material,
		UMaterialExpression* S0,
		UMaterialExpression* S1,
		UMaterialExpression* S2,
		UMaterialExpression* S3,
		int32 PosX,
		int32 PosY)
	{
		UMaterialExpressionAppendVector* App01 = AddMatExpr<UMaterialExpressionAppendVector>(Material, PosX, PosY);
		App01->A.Connect(0, S0);
		App01->B.Connect(0, S1);

		UMaterialExpressionAppendVector* App23 = AddMatExpr<UMaterialExpressionAppendVector>(Material, PosX, PosY + 80);
		App23->A.Connect(0, S2);
		App23->B.Connect(0, S3);

		UMaterialExpressionAppendVector* App0123 = AddMatExpr<UMaterialExpressionAppendVector>(Material, PosX + 180, PosY + 40);
		App0123->A.Connect(0, App01);
		App0123->B.Connect(0, App23);
		return App0123;
	}

	void RebuildCustomOutputsLocal(UMaterialExpressionCustom* CustomNode)
	{
		CustomNode->Outputs.Reset(CustomNode->AdditionalOutputs.Num() + 1);
		if (CustomNode->AdditionalOutputs.Num() == 0)
		{
			CustomNode->bShowOutputNameOnPin = false;
			CustomNode->Outputs.Add(FExpressionOutput(TEXT("")));
		}
		else
		{
			CustomNode->bShowOutputNameOnPin = true;
			CustomNode->Outputs.Add(FExpressionOutput(TEXT("return")));
			for (const FCustomOutput& CustomOutput : CustomNode->AdditionalOutputs)
			{
				if (!CustomOutput.OutputName.IsNone())
				{
					CustomNode->Outputs.Add(FExpressionOutput(CustomOutput.OutputName));
				}
			}
		}
	}

	UMaterial* CreateOrResetMaterialAsset(const FString& PackageDir, const FString& AssetName)
	{
		const FString PackagePath = FString::Printf(TEXT("%s/%s"), *PackageDir, *AssetName);
		UPackage* Pkg = CreatePackage(*PackagePath);
		Pkg->FullyLoad();

		UMaterialFactoryNew* Factory = NewObject<UMaterialFactoryNew>();
		UMaterial* Mat = Cast<UMaterial>(Factory->FactoryCreateNew(
			UMaterial::StaticClass(),
			Pkg,
			FName(*AssetName),
			RF_Public | RF_Standalone,
			nullptr,
			GWarn));

		UMaterialEditorOnlyData* EditorData = Mat->GetEditorOnlyData();
		EditorData->ExpressionCollection.Expressions.Empty();
		EditorData->BaseColor.Expression = nullptr;
		EditorData->Metallic.Expression = nullptr;
		EditorData->Specular.Expression = nullptr;
		EditorData->Roughness.Expression = nullptr;
		EditorData->Normal.Expression = nullptr;
		EditorData->EmissiveColor.Expression = nullptr;
		EditorData->OpacityMask.Expression = nullptr;

		Mat->MaterialDomain = MD_Surface;
		Mat->BlendMode = BLEND_Opaque;
		Mat->SetShadingModel(MSM_DefaultLit);
		Mat->bTangentSpaceNormal = true;
		return Mat;
	}

	void ResetExistingMaterialGraph(UMaterial* Mat)
	{
		UMaterialEditorOnlyData* EditorData = Mat->GetEditorOnlyData();
		EditorData->ExpressionCollection.Expressions.Empty();
		EditorData->BaseColor.Expression = nullptr;
		EditorData->Metallic.Expression = nullptr;
		EditorData->Specular.Expression = nullptr;
		EditorData->Roughness.Expression = nullptr;
		EditorData->Normal.Expression = nullptr;
		EditorData->EmissiveColor.Expression = nullptr;
		EditorData->OpacityMask.Expression = nullptr;
		Mat->MaterialDomain = MD_Surface;
		Mat->BlendMode = BLEND_Opaque;
		Mat->SetShadingModel(MSM_DefaultLit);
		Mat->bTangentSpaceNormal = true;
	}

	bool CompileAndSaveMaterial(UMaterial* Mat, FString& OutError)
	{
		Mat->PreEditChange(nullptr);
		Mat->PostEditChange();

		if (FMaterialResource* MatRes = Mat->GetMaterialResource(GMaxRHIFeatureLevel))
		{
			const TArray<FString>& CompileErrors = MatRes->GetCompileErrors();
			if (CompileErrors.Num() > 0)
			{
				OutError = FString::Printf(TEXT("材质 %s 编译失败: %s"), *Mat->GetName(), *FString::Join(CompileErrors, TEXT(" | ")));
				return false;
			}
		}

		Mat->MarkPackageDirty();
		FAssetRegistryModule::AssetCreated(Mat);
		return SaveGeneratedPackage(Mat, OutError);
	}

	UMaterial* BuildAsphaltSDFMasterMaterial(UTexture2D* MicroDetailTex, const bool bInvertV, FString& OutError)
	{
		UMaterial* Mat = CreateOrResetMaterialAsset(RoadProceduralMatPath, TEXT("M_Road_Asphalt_Param"));
		Mat->bUsedWithSplineMeshes = true;
		Mat->bUsedWithStaticLighting = true;

		// CPD[0..15]
		auto* S0 = AddCPDScalar(Mat, TEXT("CPD0_TotalWidthCm"), 0, 1400.0f, -1200, -500);
		auto* S1 = AddCPDScalar(Mat, TEXT("CPD1_SlotCount"), 1, 4.0f, -1200, -420);
		auto* S2 = AddCPDScalar(Mat, TEXT("CPD2_DividerVMin"), 2, 0.5f, -1200, -340);
		auto* S3 = AddCPDScalar(Mat, TEXT("CPD3_DividerVMax"), 3, 0.5f, -1200, -260);
		auto* CPD0_3 = PackFourScalars(Mat, S0, S1, S2, S3, -950, -450);

		auto* S4 = AddCPDScalar(Mat, TEXT("CPD4_StartStopVMin"), 4, -1.0f, -1200, -140);
		auto* S5 = AddCPDScalar(Mat, TEXT("CPD5_StartStopVMax"), 5, -1.0f, -1200, -60);
		auto* S6 = AddCPDScalar(Mat, TEXT("CPD6_EndStopVMin"), 6, -1.0f, -1200, 20);
		auto* S7 = AddCPDScalar(Mat, TEXT("CPD7_EndStopVMax"), 7, -1.0f, -1200, 100);
		auto* CPD4_7 = PackFourScalars(Mat, S4, S5, S6, S7, -950, -90);

		auto* S8 = AddCPDScalar(Mat, TEXT("CPD8_SegmentLengthM"), 8, 40.0f, -1200, 220);
		auto* S9 = AddCPDScalar(Mat, TEXT("CPD9_SolidLaneBits"), 9, 0.0f, -1200, 300);
		auto* S10 = AddCPDScalar(Mat, TEXT("CPD10_BusLaneBits"), 10, 0.0f, -1200, 380);
		auto* S11 = AddCPDScalar(Mat, TEXT("CPD11_DraftHighlightAlpha"), 11, 0.0f, -1200, 460);
		auto* CPD8_11 = PackFourScalars(Mat, S8, S9, S10, S11, -950, 270);

		auto* S12 = AddCPDScalar(Mat, TEXT("CPD12_WaitHeatmap"), 12, 0.0f, -1200, 580);
		auto* S13 = AddCPDScalar(Mat, TEXT("CPD13_VariableLaneBits"), 13, 0.0f, -1200, 660);
		auto* S14 = AddCPDScalar(Mat, TEXT("CPD14_ChunkStartArcM"), 14, 0.0f, -1200, 740);
		auto* S15 = AddCPDScalar(Mat, TEXT("CPD15_ChunkLengthM"), 15, 4.0f, -1200, 820);
		auto* CPD12_15 = PackFourScalars(Mat, S12, S13, S14, S15, -950, 630);

		auto* InvertVParam = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -950, 920);
		InvertVParam->ParameterName = TEXT("InvertV");
		InvertVParam->Group = TEXT("RoadLayout");
		InvertVParam->DefaultValue = bInvertV ? 1.0f : 0.0f;

		auto* ApproachLenParam = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -950, 1000);
		ApproachLenParam->ParameterName = TEXT("SolidApproachLengthM");
		ApproachLenParam->Group = TEXT("RoadLayout");
		ApproachLenParam->DefaultValue = 20.0f;

		auto* SetbackParam = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -950, 1080);
		SetbackParam->ParameterName = TEXT("StopLineSetbackM");
		SetbackParam->Group = TEXT("RoadLayout");
		SetbackParam->DefaultValue = 3.5f;

		auto* SurfaceTypeParam = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -950, 1160);
		SurfaceTypeParam->ParameterName = TEXT("SurfaceType");
		SurfaceTypeParam->Group = TEXT("RoadSurface");
		SurfaceTypeParam->DefaultValue = 0.0f; // 0=写实沥青, 1=写实水泥混凝土

		auto* RoadLayoutVec = PackFourScalars(Mat, InvertVParam, ApproachLenParam, SetbackParam, SurfaceTypeParam, -720, 960);

		auto* TexCoord = AddMatExpr<UMaterialExpressionTextureCoordinate>(Mat, -950, -640);
		TexCoord->CoordinateIndex = 0;

		auto* WorldPos = AddMatExpr<UMaterialExpressionWorldPosition>(Mat, -1350, -840);
		auto* WorldPosXY = AddMatExpr<UMaterialExpressionComponentMask>(Mat, -1180, -840);
		WorldPosXY->R = true;
		WorldPosXY->G = true;
		WorldPosXY->B = false;
		WorldPosXY->A = false;
		WorldPosXY->Input.Connect(0, WorldPos);

		auto* TileScale = AddMatExpr<UMaterialExpressionConstant>(Mat, -1180, -760);
		TileScale->R = 0.0025f;
		auto* MicroUVMul = AddMatExpr<UMaterialExpressionMultiply>(Mat, -980, -800);
		MicroUVMul->A.Connect(0, WorldPosXY);
		MicroUVMul->B.Connect(0, TileScale);

		auto* MicroSample = AddMatExpr<UMaterialExpressionTextureSampleParameter2D>(Mat, -720, -820);
		MicroSample->ParameterName = TEXT("AsphaltMicroDetail");
		MicroSample->Group = TEXT("Textures");
		MicroSample->Texture = MicroDetailTex;
		MicroSample->SamplerType = UMaterialExpressionTextureBase::GetSamplerTypeForTexture(MicroDetailTex);
		MicroSample->Coordinates.Connect(0, MicroUVMul);

		auto* TimeNode = AddMatExpr<UMaterialExpressionTime>(Mat, -720, 1200);

		UMaterialExpressionCustom* CustomNode = AddMatExpr<UMaterialExpressionCustom>(Mat, -320, -40);
		CustomNode->Description = TEXT("RoadSDF_RealisticSurface_WithAA");
		CustomNode->OutputType = CMOT_Float3;

		FCustomOutput& RoughOut = CustomNode->AdditionalOutputs.AddDefaulted_GetRef();
		RoughOut.OutputName = TEXT("OutRoughness");
		RoughOut.OutputType = CMOT_Float1;

		FCustomOutput& NormalOut = CustomNode->AdditionalOutputs.AddDefaulted_GetRef();
		NormalOut.OutputName = TEXT("OutNormal");
		NormalOut.OutputType = CMOT_Float3;

		FCustomOutput& EmissiveOut = CustomNode->AdditionalOutputs.AddDefaulted_GetRef();
		EmissiveOut.OutputName = TEXT("OutEmissive");
		EmissiveOut.OutputType = CMOT_Float3;
		RebuildCustomOutputsLocal(CustomNode);

		auto AddCustomInput = [CustomNode](const TCHAR* Name, UMaterialExpression* SrcExpr, int32 OutIdx = 0)
		{
			FCustomInput& In = CustomNode->Inputs.AddDefaulted_GetRef();
			In.InputName = Name;
			In.Input.Connect(OutIdx, SrcExpr);
		};

		AddCustomInput(TEXT("UV"), TexCoord);
		AddCustomInput(TEXT("CPD0_3"), CPD0_3);
		AddCustomInput(TEXT("CPD4_7"), CPD4_7);
		AddCustomInput(TEXT("CPD8_11"), CPD8_11);
		AddCustomInput(TEXT("CPD12_15"), CPD12_15);
		AddCustomInput(TEXT("LayoutCfg"), RoadLayoutVec);
		AddCustomInput(TEXT("MicroSample"), MicroSample);
		AddCustomInput(TEXT("WorldXY"), WorldPosXY);
		AddCustomInput(TEXT("TimeSec"), TimeNode);

		CustomNode->Code = TEXT(
			"float totalWidthCm = max(CPD0_3.x, 100.0);\n"
			"int slotCount = max(1, (int)round(CPD0_3.y));\n"
			"float divVMin = CPD0_3.z;\n"
			"float divVMax = CPD0_3.w;\n"
			"float startStopVMin = CPD4_7.x;\n"
			"float startStopVMax = CPD4_7.y;\n"
			"float endStopVMin = CPD4_7.z;\n"
			"float endStopVMax = CPD4_7.w;\n"
			"float segLenM = max(CPD8_11.x, 1.0);\n"
			"int busBits = (int)round(CPD8_11.z);\n"
			"float highlightMode = max(CPD8_11.w, 0.0);\n"
			"float heatmap = saturate(CPD12_15.x);\n"
			"float chunkStartArcM = CPD12_15.z;\n"
			"float chunkLenM = max(CPD12_15.w, 0.01);\n"
			"float invertV = LayoutCfg.x;\n"
			"float approachLenM = max(LayoutCfg.y, 1.0);\n"
			"float stopSetbackM = max(LayoutCfg.z, 0.5);\n"
			"float surfaceType = LayoutCfg.w;\n"
			"\n"
			"float v = lerp(UV.y, 1.0 - UV.y, invertV);\n"
			"float yCm = v * totalWidthCm;\n"
			"float arcM = chunkStartArcM + UV.x * chunkLenM;\n"
			"float arcCm = arcM * 100.0;\n"
			"float fwY = max(fwidth(yCm), 0.25);\n"
			"float fwArc = max(fwidth(arcM), 0.01);\n"
			"\n"
			"// 多频程序化骨料 / 老化斑驳 / 细粒度微高度场\n"
			"float microTex = dot(MicroSample.rgb, float3(0.333, 0.333, 0.334));\n"
			"float2 pFine = WorldXY * 0.22;\n"
			"float2 iFine = floor(pFine); float2 fFine = frac(pFine); float2 uFine = fFine * fFine * (3.0 - 2.0 * fFine);\n"
			"float nFine = lerp(lerp(frac(sin(dot(iFine + float2(0,0), float2(127.1, 311.7))) * 43758.5453), frac(sin(dot(iFine + float2(1,0), float2(127.1, 311.7))) * 43758.5453), uFine.x),\n"
			"                   lerp(frac(sin(dot(iFine + float2(0,1), float2(127.1, 311.7))) * 43758.5453), frac(sin(dot(iFine + float2(1,1), float2(127.1, 311.7))) * 43758.5453), uFine.x), uFine.y);\n"
			"float2 pMid = WorldXY * 0.028;\n"
			"float2 iMid = floor(pMid); float2 fMid = frac(pMid); float2 uMid = fMid * fMid * (3.0 - 2.0 * fMid);\n"
			"float nMid = lerp(lerp(frac(sin(dot(iMid + float2(0,0), float2(269.5, 183.3))) * 43758.5453), frac(sin(dot(iMid + float2(1,0), float2(269.5, 183.3))) * 43758.5453), uMid.x),\n"
			"                  lerp(frac(sin(dot(iMid + float2(0,1), float2(269.5, 183.3))) * 43758.5453), frac(sin(dot(iMid + float2(1,1), float2(269.5, 183.3))) * 43758.5453), uMid.x), uMid.y);\n"
			"float2 pMacro = WorldXY * 0.0022;\n"
			"float2 iMacro = floor(pMacro); float2 fMacro = frac(pMacro); float2 uMacro = fMacro * fMacro * (3.0 - 2.0 * fMacro);\n"
			"float nMacro = lerp(lerp(frac(sin(dot(iMacro + float2(0,0), float2(419.2, 371.9))) * 43758.5453), frac(sin(dot(iMacro + float2(1,0), float2(419.2, 371.9))) * 43758.5453), uMacro.x),\n"
			"                    lerp(frac(sin(dot(iMacro + float2(0,1), float2(419.2, 371.9))) * 43758.5453), frac(sin(dot(iMacro + float2(1,1), float2(419.2, 371.9))) * 43758.5453), uMacro.x), uMacro.y);\n"
			"// 碎石高频闪点与修补深浅色差\n"
			"float speckle = step(0.78, frac(sin(dot(floor(WorldXY * 0.65), float2(12.9898, 78.233))) * 43758.5453));\n"
			"float detailCombo = saturate(microTex * 0.45 + nFine * 0.35 + nMid * 0.20);\n"
			"\n"
			"// 车道内车辙压光轨迹（每条车道 0.25 与 0.75 宽度位置）\n"
			"float laneLocalV = frac(v * (float)slotCount);\n"
			"float rutL = exp(-pow((laneLocalV - 0.27) / 0.11, 2.0));\n"
			"float rutR = exp(-pow((laneLocalV - 0.73) / 0.11, 2.0));\n"
			"float tireWear = saturate(max(rutL, rutR));\n"
			"\n"
			"// 写实沥青基底（含细颗粒色相微变与轮胎磨光低粗糙度）\n"
			"float3 asphaltDark = float3(0.036, 0.039, 0.045);\n"
			"float3 asphaltLight = float3(0.088, 0.092, 0.102);\n"
			"float3 asphaltCol = lerp(asphaltDark, asphaltLight, detailCombo) * lerp(0.84, 1.15, nMacro);\n"
			"asphaltCol += float3(0.022, 0.021, 0.020) * speckle * (1.0 - tireWear * 0.6);\n"
			"asphaltCol = lerp(asphaltCol, asphaltCol * float3(0.76, 0.78, 0.82), tireWear * 0.55);\n"
			"float asphaltRough = lerp(0.92, 0.76, detailCombo) - tireWear * 0.18;\n"
			"\n"
			"// 写实水泥混凝土基底（4m x 车道宽 伸缩缝板块 + 拉毛肌理 + 车辙油痕）\n"
			"float jointX = abs(fmod(abs(arcCm), 400.0) - 200.0);\n"
			"float jointXDist = 200.0 - jointX;\n"
			"float jointYDist = min(laneLocalV, 1.0 - laneLocalV) * (totalWidthCm / (float)slotCount);\n"
			"float slabJointMask = max(1.0 - smoothstep(0.4, 1.8, jointXDist), 1.0 - smoothstep(0.4, 1.8, jointYDist));\n"
			"float brushStripe = sin(yCm * 1.4 + nFine * 2.5) * 0.5 + 0.5;\n"
			"float3 concreteBase = lerp(float3(0.32, 0.315, 0.30), float3(0.47, 0.46, 0.435), detailCombo * 0.7 + brushStripe * 0.3);\n"
			"concreteBase *= lerp(0.88, 1.08, nMacro);\n"
			"concreteBase = lerp(concreteBase, concreteBase * float3(0.82, 0.80, 0.76), tireWear * 0.42);\n"
			"concreteBase = lerp(concreteBase, float3(0.11, 0.11, 0.115), slabJointMask * 0.85);\n"
			"float concreteRough = lerp(0.88, 0.74, detailCombo) - tireWear * 0.12 + slabJointMask * 0.1;\n"
			"\n"
			"float useConcrete = saturate(surfaceType);\n"
			"float3 baseSurface = lerp(asphaltCol, concreteBase, useConcrete);\n"
			"float roughness = clamp(lerp(asphaltRough, concreteRough, useConcrete), 0.45, 0.96);\n"
			"float wearMask = lerp(0.78, 1.0, detailCombo) * (1.0 - tireWear * 0.14);\n"
			"\n"
			"// 路面切线空间微法线（石子凹凸与混凝土伸缩缝凹槽）\n"
			"float heightVal = detailCombo * 0.65 + speckle * 0.35 - slabJointMask * useConcrete * 1.4;\n"
			"float2 dH = float2(ddx(heightVal), ddy(heightVal));\n"
			"float3 surfNormal = normalize(float3(-dH.x * 0.45, -dH.y * 0.45, 1.0));\n"
			"\n"
			"// 公交专用道砖红微染色\n"
			"int laneIdx = clamp((int)floor(v * slotCount), 0, 15);\n"
			"if (((busBits >> laneIdx) & 1) != 0)\n"
			"{\n"
			"    baseSurface = lerp(baseSurface, float3(0.28, 0.068, 0.055), 0.68);\n"
			"}\n"
			"\n"
			"// 白色路缘边线（距道路边缘 15cm，线宽 12cm）\n"
			"float edgeLeftD = abs(yCm - 15.0) - 6.0;\n"
			"float edgeRightD = abs(yCm - (totalWidthCm - 15.0)) - 6.0;\n"
			"float edgeMask = max(1.0 - smoothstep(-fwY, fwY, edgeLeftD), 1.0 - smoothstep(-fwY, fwY, edgeRightD));\n"
			"\n"
			"// 中央双黄线（单行道 divVMin < 0 自动隐藏）\n"
			"float yellowMask = 0.0;\n"
			"if (divVMin >= 0.0)\n"
			"{\n"
			"    float divCenterCm = 0.5 * (divVMin + divVMax) * totalWidthCm;\n"
			"    float divHalfSpanCm = max(11.0, 0.5 * (divVMax - divVMin) * totalWidthCm);\n"
			"    float yLineA = abs(yCm - (divCenterCm - divHalfSpanCm)) - 5.0;\n"
			"    float yLineB = abs(yCm - (divCenterCm + divHalfSpanCm)) - 5.0;\n"
			"    yellowMask = max(1.0 - smoothstep(-fwY, fwY, yLineA), 1.0 - smoothstep(-fwY, fwY, yLineB));\n"
			"}\n"
			"\n"
			"// 停止线（仅在对应路口进口半幅且存在路口接入时显示）\n"
			"float stopMask = 0.0;\n"
			"if (startStopVMin >= 0.0)\n"
			"{\n"
			"    float inV = smoothstep(startStopVMin - 0.002, startStopVMin + 0.002, v) * (1.0 - smoothstep(startStopVMax - 0.002, startStopVMax + 0.002, v));\n"
			"    float stopD = abs(arcM - stopSetbackM) - 0.20;\n"
			"    stopMask = max(stopMask, inV * (1.0 - smoothstep(-fwArc, fwArc, stopD)));\n"
			"}\n"
			"if (endStopVMin >= 0.0)\n"
			"{\n"
			"    float inV = smoothstep(endStopVMin - 0.002, endStopVMin + 0.002, v) * (1.0 - smoothstep(endStopVMax - 0.002, endStopVMax + 0.002, v));\n"
			"    float stopD = abs(arcM - (segLenM - stopSetbackM)) - 0.20;\n"
			"    stopMask = max(stopMask, inV * (1.0 - smoothstep(-fwArc, fwArc, stopD)));\n"
			"}\n"
			"\n"
			"// 同向车道分隔线（进口停止线前 approachLenM 为实线，其余为 4m 实 / 6m 空虚线）\n"
			"float dashPeriod = fmod(max(arcM, 0.0), 10.0);\n"
			"float dashPattern = (1.0 - smoothstep(-fwArc, fwArc, dashPeriod - 4.0)) * smoothstep(-fwArc, fwArc, dashPeriod);\n"
			"float nearStartSolid = (startStopVMin >= 0.0 && arcM >= stopSetbackM && arcM <= stopSetbackM + approachLenM) ? 1.0 : 0.0;\n"
			"float nearEndSolid = (endStopVMin >= 0.0 && arcM <= (segLenM - stopSetbackM) && arcM >= (segLenM - stopSetbackM - approachLenM)) ? 1.0 : 0.0;\n"
			"float laneDividerMask = 0.0;\n"
			"float divCenterNorm = 0.5 * (divVMin + divVMax);\n"
			"for (int k = 1; k < 12; ++k)\n"
			"{\n"
			"    if (k >= slotCount) break;\n"
			"    float boundaryNorm = (float)k / (float)slotCount;\n"
			"    if (divVMin >= 0.0 && abs(boundaryNorm - divCenterNorm) < 0.03) continue;\n"
			"    float isSolid = ((boundaryNorm >= startStopVMin && boundaryNorm <= startStopVMax && nearStartSolid > 0.5) || (boundaryNorm >= endStopVMin && boundaryNorm <= endStopVMax && nearEndSolid > 0.5)) ? 1.0 : 0.0;\n"
			"    float lineLong = max(isSolid, dashPattern);\n"
			"    float ld = abs(yCm - boundaryNorm * totalWidthCm) - 5.5;\n"
			"    laneDividerMask = max(laneDividerMask, lineLong * (1.0 - smoothstep(-fwY, fwY, ld)));\n"
			"}\n"
			"if (arcM < stopSetbackM && startStopVMin >= 0.0) { laneDividerMask *= (v >= endStopVMin ? 1.0 : 0.0); }\n"
			"\n"
			"float whiteMask = saturate(max(edgeMask, max(stopMask, laneDividerMask))) * wearMask;\n"
			"float yellowAlpha = saturate(yellowMask) * wearMask;\n"
			"float3 whitePaint = float3(0.86, 0.85, 0.81);\n"
			"float3 yellowPaint = float3(0.90, 0.63, 0.07);\n"
			"float3 color = lerp(baseSurface, whitePaint, whiteMask);\n"
			"color = lerp(color, yellowPaint, yellowAlpha);\n"
			"\n"
			"// 观察态等待热力图渐染 (绿 -> 琥珀 -> 红)\n"
			"if (heatmap > 0.01)\n"
			"{\n"
			"    float3 heatCol = heatmap < 0.5 ? lerp(float3(0.15, 0.72, 0.28), float3(0.95, 0.68, 0.10), heatmap * 2.0) : lerp(float3(0.95, 0.68, 0.10), float3(0.92, 0.14, 0.10), (heatmap - 0.5) * 2.0);\n"
			"    color = lerp(color, heatCol, 0.42 * heatmap);\n"
			"}\n"
			"\n"
			"float totalPaint = saturate(max(whiteMask, yellowAlpha));\n"
			"OutRoughness = lerp(roughness, 0.48, totalPaint);\n"
			"OutNormal = lerp(surfNormal, float3(0.0, 0.0, 1.0), totalPaint * 0.55);\n"
			"float pulse = 0.55 + 0.45 * sin(TimeSec * 4.0);\n"
			"float3 highlightEmissive = float3(0.0, 0.0, 0.0);\n"
			"if (highlightMode > 0.01 && highlightMode <= 1.5)\n"
			"{\n"
			"    highlightEmissive = float3(0.08, 0.62, 0.95) * (saturate(highlightMode) * 0.45 * pulse);\n"
			"}\n"
			"else if (highlightMode > 1.5)\n"
			"{\n"
			"    float isStartSide = (highlightMode < 2.5) ? 1.0 : 0.0;\n"
			"    float inVMin = lerp(endStopVMin, startStopVMin, isStartSide);\n"
			"    float inVMax = lerp(endStopVMax, startStopVMax, isStartSide);\n"
			"    if (inVMin >= 0.0 && inVMax > inVMin + 0.005)\n"
			"    {\n"
			"        float distFromStopM = lerp((segLenM - stopSetbackM) - arcM, arcM - stopSetbackM, isStartSide);\n"
			"        float inVBand = smoothstep(inVMin - 0.002, inVMin + 0.002, v) * (1.0 - smoothstep(inVMax - 0.002, inVMax + 0.002, v));\n"
			"        float behindStop = smoothstep(-0.04, 0.06, distFromStopM);\n"
			"        float inApproach = saturate(inVBand * behindStop);\n"
			"        if (inApproach > 0.001)\n"
			"        {\n"
			"            float approachWidthM = max((inVMax - inVMin) * totalWidthCm * 0.01, 1.0);\n"
			"            float acrossM = (v - inVMin) * totalWidthCm * 0.01;\n"
			"            float laneWidthM = max((totalWidthCm / (float)slotCount) * 0.01, 1.0);\n"
			"            float laneCoord = v * (float)slotCount;\n"
			"            float laneId = floor(laneCoord);\n"
			"            float laneLocalV = frac(laneCoord);\n"
			"            float distToLaneEdgeM = min(laneLocalV, 1.0 - laneLocalV) * laneWidthM;\n"
			"\n"
			"            // 逐车道规整矩形分块：横向严格 1 格 = 1 车道，纵向约 0.75 倍车道宽\n"
			"            float cellLenM = max(laneWidthM * 0.75, 2.4);\n"
			"            float rowCoord = distFromStopM / cellLenM;\n"
			"            float rowId = floor(rowCoord);\n"
			"            float rowFrac = frac(rowCoord);\n"
			"            float distToRowEdgeM = min(rowFrac, 1.0 - rowFrac) * cellLenM;\n"
			"\n"
			"            float fwAcrossM = max(fwY * 0.01, 0.008);\n"
			"            float fwRowM = max(fwArc, 0.01);\n"
			"            float laneRailLine = 1.0 - smoothstep(0.03, 0.03 + fwAcrossM * 1.6, distToLaneEdgeM);\n"
			"            float rowGridLine = 1.0 - smoothstep(0.025, 0.025 + fwRowM * 1.6, distToRowEdgeM);\n"
			"            float outerBorder = saturate((1.0 - smoothstep(0.0, 0.12, acrossM)) + (1.0 - smoothstep(0.0, 0.12, approachWidthM - acrossM)));\n"
			"            float laneInnerRim = exp(-distToLaneEdgeM * 3.8) * 0.30;\n"
			"            float cornerNode = saturate(max(laneRailLine, outerBorder) * rowGridLine);\n"
			"\n"
			"            // 逐车道独立分块错落亮斑 + 停止线导光框 + 沿车流向前推扫光波\n"
			"            float cellRand = frac(sin(dot(float2(laneId, rowId), float2(127.1, 311.7))) * 43758.5453);\n"
			"            float cellPatch = smoothstep(0.45, 0.92, cellRand) * 0.24;\n"
			"            float stopBarGlow = 1.0 - smoothstep(0.0, 0.20, distFromStopM);\n"
			"            float wavePosM = frac(1.0 - TimeSec * 0.32) * max(segLenM - stopSetbackM, 12.0);\n"
			"            float scanWave = exp(-abs(distFromStopM - wavePosM) * 0.38);\n"
			"            float pulseG = 0.72 + 0.28 * sin(TimeSec * 3.6);\n"
			"\n"
			"            // 保护既有白色车道线/停止线与双黄线不被绿膜糊脏\n"
			"            float paintPreserve = 1.0 - totalPaint * 0.78;\n"
			"            float washMask = saturate(0.18 + cellPatch + laneInnerRim + 0.22 * scanWave) * inApproach * paintPreserve * pulseG;\n"
			"            float wireMask = saturate(\n"
			"                rowGridLine * (0.58 + 0.32 * scanWave) * paintPreserve\n"
			"                + max(laneRailLine, outerBorder) * (0.40 + 0.25 * scanWave) * (1.0 - totalPaint * 0.45)\n"
			"                + cornerNode * 0.65\n"
			"                + stopBarGlow * 0.85) * inApproach;\n"
			"\n"
			"            float3 baseGreen = float3(0.02, 0.68, 0.36);\n"
			"            float3 brightMint = float3(0.24, 1.00, 0.68);\n"
			"            float3 gridColor = lerp(baseGreen, brightMint, saturate(wireMask * 0.72 + scanWave * 0.40 + cornerNode * 0.45));\n"
			"\n"
			"            color = lerp(color, gridColor, saturate(max(washMask * 0.56, wireMask * 0.78)));\n"
			"            highlightEmissive = gridColor * ((washMask * 0.36 + wireMask * 0.92) * pulseG);\n"
			"        }\n"
			"    }\n"
			"}\n"
			"OutEmissive = highlightEmissive;\n"
			"return color;"
		);

		UMaterialEditorOnlyData* EditorData = Mat->GetEditorOnlyData();
		EditorData->BaseColor.Connect(0, CustomNode);
		EditorData->Roughness.Connect(1, CustomNode);
		EditorData->Normal.Connect(2, CustomNode);
		EditorData->EmissiveColor.Connect(3, CustomNode);

		return CompileAndSaveMaterial(Mat, OutError) ? Mat : nullptr;
	}

	UMaterial* BuildIntersectionAsphaltMaterial(UTexture2D* MicroDetailTex, FString& OutError)
	{
		UMaterial* Mat = CreateOrResetMaterialAsset(RoadProceduralMatPath, TEXT("M_Road_Intersection_Asphalt"));
		Mat->bUsedWithStaticLighting = true;

		auto* WorldPos = AddMatExpr<UMaterialExpressionWorldPosition>(Mat, -1100, -100);
		auto* WorldPosXY = AddMatExpr<UMaterialExpressionComponentMask>(Mat, -900, -100);
		WorldPosXY->R = true;
		WorldPosXY->G = true;
		WorldPosXY->B = false;
		WorldPosXY->A = false;
		WorldPosXY->Input.Connect(0, WorldPos);

		auto* TileScale = AddMatExpr<UMaterialExpressionConstant>(Mat, -900, 0);
		TileScale->R = 0.0025f;
		auto* MulUV = AddMatExpr<UMaterialExpressionMultiply>(Mat, -700, -60);
		MulUV->A.Connect(0, WorldPosXY);
		MulUV->B.Connect(0, TileScale);

		auto* MicroSample = AddMatExpr<UMaterialExpressionTextureSampleParameter2D>(Mat, -480, -80);
		MicroSample->ParameterName = TEXT("AsphaltMicroDetail");
		MicroSample->Group = TEXT("Textures");
		MicroSample->Texture = MicroDetailTex;
		MicroSample->SamplerType = UMaterialExpressionTextureBase::GetSamplerTypeForTexture(MicroDetailTex);
		MicroSample->Coordinates.Connect(0, MulUV);

		auto* SurfaceTypeParam = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -480, 120);
		SurfaceTypeParam->ParameterName = TEXT("SurfaceType");
		SurfaceTypeParam->Group = TEXT("RoadSurface");
		SurfaceTypeParam->DefaultValue = 0.0f;

		auto* CustomShade = AddMatExpr<UMaterialExpressionCustom>(Mat, -220, -40);
		CustomShade->Description = TEXT("IntersectionRealisticSurface");
		CustomShade->OutputType = CMOT_Float3;
		FCustomOutput& RoughOut = CustomShade->AdditionalOutputs.AddDefaulted_GetRef();
		RoughOut.OutputName = TEXT("OutRoughness");
		RoughOut.OutputType = CMOT_Float1;
		FCustomOutput& NormalOut = CustomShade->AdditionalOutputs.AddDefaulted_GetRef();
		NormalOut.OutputName = TEXT("OutNormal");
		NormalOut.OutputType = CMOT_Float3;
		RebuildCustomOutputsLocal(CustomShade);

		auto AddIn = [CustomShade](const TCHAR* Name, UMaterialExpression* Expr)
		{
			FCustomInput& In = CustomShade->Inputs.AddDefaulted_GetRef();
			In.InputName = Name;
			In.Input.Connect(0, Expr);
		};
		AddIn(TEXT("MicroSample"), MicroSample);
		AddIn(TEXT("WorldXY"), WorldPosXY);
		AddIn(TEXT("SurfaceType"), SurfaceTypeParam);

		CustomShade->Code = TEXT(
			"float microTex = dot(MicroSample.rgb, float3(0.333, 0.333, 0.334));\n"
			"float2 pFine = WorldXY * 0.22;\n"
			"float2 iFine = floor(pFine); float2 fFine = frac(pFine); float2 uFine = fFine * fFine * (3.0 - 2.0 * fFine);\n"
			"float nFine = lerp(lerp(frac(sin(dot(iFine + float2(0,0), float2(127.1, 311.7))) * 43758.5453), frac(sin(dot(iFine + float2(1,0), float2(127.1, 311.7))) * 43758.5453), uFine.x),\n"
			"                   lerp(frac(sin(dot(iFine + float2(0,1), float2(127.1, 311.7))) * 43758.5453), frac(sin(dot(iFine + float2(1,1), float2(127.1, 311.7))) * 43758.5453), uFine.x), uFine.y);\n"
			"float2 pMid = WorldXY * 0.028;\n"
			"float2 iMid = floor(pMid); float2 fMid = frac(pMid); float2 uMid = fMid * fMid * (3.0 - 2.0 * fMid);\n"
			"float nMid = lerp(lerp(frac(sin(dot(iMid + float2(0,0), float2(269.5, 183.3))) * 43758.5453), frac(sin(dot(iMid + float2(1,0), float2(269.5, 183.3))) * 43758.5453), uMid.x),\n"
			"                  lerp(frac(sin(dot(iMid + float2(0,1), float2(269.5, 183.3))) * 43758.5453), frac(sin(dot(iMid + float2(1,1), float2(269.5, 183.3))) * 43758.5453), uMid.x), uMid.y);\n"
			"float2 pMacro = WorldXY * 0.0022;\n"
			"float2 iMacro = floor(pMacro); float2 fMacro = frac(pMacro); float2 uMacro = fMacro * fMacro * (3.0 - 2.0 * fMacro);\n"
			"float nMacro = lerp(lerp(frac(sin(dot(iMacro + float2(0,0), float2(419.2, 371.9))) * 43758.5453), frac(sin(dot(iMacro + float2(1,0), float2(419.2, 371.9))) * 43758.5453), uMacro.x),\n"
			"                    lerp(frac(sin(dot(iMacro + float2(0,1), float2(419.2, 371.9))) * 43758.5453), frac(sin(dot(iMacro + float2(1,1), float2(419.2, 371.9))) * 43758.5453), uMacro.x), uMacro.y);\n"
			"float speckle = step(0.78, frac(sin(dot(floor(WorldXY * 0.65), float2(12.9898, 78.233))) * 43758.5453));\n"
			"float detailCombo = saturate(microTex * 0.45 + nFine * 0.35 + nMid * 0.20);\n"
			"\n"
			"float3 asphaltCol = lerp(float3(0.036, 0.039, 0.045), float3(0.088, 0.092, 0.102), detailCombo) * lerp(0.84, 1.15, nMacro);\n"
			"asphaltCol += float3(0.022, 0.021, 0.020) * speckle;\n"
			"float3 concreteCol = lerp(float3(0.32, 0.315, 0.30), float3(0.47, 0.46, 0.435), detailCombo) * lerp(0.88, 1.08, nMacro);\n"
			"\n"
			"float useConcrete = saturate(SurfaceType);\n"
			"float heightVal = detailCombo * 0.65 + speckle * 0.35;\n"
			"float2 dH = float2(ddx(heightVal), ddy(heightVal));\n"
			"OutRoughness = clamp(lerp(lerp(0.92, 0.76, detailCombo), lerp(0.88, 0.74, detailCombo), useConcrete), 0.5, 0.96);\n"
			"OutNormal = normalize(float3(-dH.x * 0.45, -dH.y * 0.45, 1.0));\n"
			"return lerp(asphaltCol, concreteCol, useConcrete);"
		);

		UMaterialEditorOnlyData* EditorData = Mat->GetEditorOnlyData();
		EditorData->BaseColor.Connect(0, CustomShade);
		EditorData->Roughness.Connect(1, CustomShade);
		EditorData->Normal.Connect(2, CustomShade);

		return CompileAndSaveMaterial(Mat, OutError) ? Mat : nullptr;
	}

	UMaterialInstanceConstant* CreateSurfaceModeMIC(
		UMaterial* ParentMat,
		const FString& InstanceName,
		const float SurfaceTypeVal,
		FString& OutError)
	{
		if (!ParentMat)
		{
			OutError = FString::Printf(TEXT("CreateSurfaceModeMIC ParentMat 为空: %s"), *InstanceName);
			return nullptr;
		}
		const FString PackagePath = FString::Printf(TEXT("%s/%s"), RoadProceduralMatPath, *InstanceName);
		UPackage* Pkg = CreatePackage(*PackagePath);
		Pkg->FullyLoad();

		UMaterialInstanceConstantFactoryNew* Factory = NewObject<UMaterialInstanceConstantFactoryNew>();
		Factory->InitialParent = ParentMat;

		UMaterialInstanceConstant* MIC = Cast<UMaterialInstanceConstant>(Factory->FactoryCreateNew(
			UMaterialInstanceConstant::StaticClass(),
			Pkg,
			FName(*InstanceName),
			RF_Public | RF_Standalone,
			nullptr,
			GWarn));

		MIC->SetParentEditorOnly(ParentMat);
		MIC->SetScalarParameterValueEditorOnly(FMaterialParameterInfo(TEXT("SurfaceType")), SurfaceTypeVal);
		MIC->PostEditChange();
		MIC->MarkPackageDirty();
		FAssetRegistryModule::AssetCreated(MIC);
		return SaveGeneratedPackage(MIC, OutError) ? MIC : nullptr;
	}

	bool UpgradeConcreteMaterialAsset(
		const TCHAR* AssetObjectPath,
		UTexture2D* MicroDetailTex,
		const FLinearColor& DarkTone,
		const FLinearColor& LightTone,
		const float SlabPitchCm,
		FString& OutError)
	{
		UMaterial* Mat = LoadObject<UMaterial>(nullptr, AssetObjectPath);
		if (!Mat)
		{
			return true; // 可选资产不存在则跳过
		}

		ResetExistingMaterialGraph(Mat);
		Mat->bUsedWithSplineMeshes = true;
		Mat->bUsedWithInstancedStaticMeshes = true;
		Mat->bUsedWithStaticLighting = true;

		auto* WorldPos = AddMatExpr<UMaterialExpressionWorldPosition>(Mat, -900, -100);
		auto* WorldPosXY = AddMatExpr<UMaterialExpressionComponentMask>(Mat, -720, -100);
		WorldPosXY->R = true;
		WorldPosXY->G = true;
		WorldPosXY->B = false;
		WorldPosXY->A = false;
		WorldPosXY->Input.Connect(0, WorldPos);

		auto* TileScale = AddMatExpr<UMaterialExpressionConstant>(Mat, -720, 0);
		TileScale->R = 0.004f;
		auto* MulUV = AddMatExpr<UMaterialExpressionMultiply>(Mat, -540, -60);
		MulUV->A.Connect(0, WorldPosXY);
		MulUV->B.Connect(0, TileScale);

		auto* MicroSample = AddMatExpr<UMaterialExpressionTextureSampleParameter2D>(Mat, -360, -80);
		MicroSample->ParameterName = TEXT("ConcreteDetail");
		MicroSample->Texture = MicroDetailTex;
		MicroSample->SamplerType = UMaterialExpressionTextureBase::GetSamplerTypeForTexture(MicroDetailTex);
		MicroSample->Coordinates.Connect(0, MulUV);

		auto* TexCoord = AddMatExpr<UMaterialExpressionTextureCoordinate>(Mat, -540, 120);
		auto* Custom = AddMatExpr<UMaterialExpressionCustom>(Mat, -140, -40);
		Custom->Description = TEXT("RealisticConcreteSurface");
		Custom->OutputType = CMOT_Float3;
		FCustomOutput& RoughOut = Custom->AdditionalOutputs.AddDefaulted_GetRef();
		RoughOut.OutputName = TEXT("OutRoughness");
		RoughOut.OutputType = CMOT_Float1;
		FCustomOutput& NormOut = Custom->AdditionalOutputs.AddDefaulted_GetRef();
		NormOut.OutputName = TEXT("OutNormal");
		NormOut.OutputType = CMOT_Float3;
		RebuildCustomOutputsLocal(Custom);

		auto AddCIn = [Custom](const TCHAR* Name, UMaterialExpression* Expr)
		{
			FCustomInput& In = Custom->Inputs.AddDefaulted_GetRef();
			In.InputName = Name;
			In.Input.Connect(0, Expr);
		};
		AddCIn(TEXT("MicroSample"), MicroSample);
		AddCIn(TEXT("WorldXY"), WorldPosXY);
		AddCIn(TEXT("UV"), TexCoord);

		Custom->Code = FString::Printf(
			TEXT("float micro = dot(MicroSample.rgb, float3(0.333, 0.333, 0.334));\n"
			"float2 p = WorldXY * 0.14;\n"
			"float2 ip = floor(p); float2 fp = frac(p); float2 up = fp * fp * (3.0 - 2.0 * fp);\n"
			"float nFine = lerp(lerp(frac(sin(dot(ip + float2(0,0), float2(127.1, 311.7))) * 43758.5453), frac(sin(dot(ip + float2(1,0), float2(127.1, 311.7))) * 43758.5453), up.x),\n"
			"                   lerp(frac(sin(dot(ip + float2(0,1), float2(127.1, 311.7))) * 43758.5453), frac(sin(dot(ip + float2(1,1), float2(127.1, 311.7))) * 43758.5453), up.x), up.y);\n"
			"float detail = saturate(micro * 0.55 + nFine * 0.45);\n"
			"float jointPitch = %.2f;\n"
			"float jointMask = 0.0;\n"
			"if (jointPitch > 5.0)\n"
			"{\n"
			"    float2 modUV = abs(fmod(abs(WorldXY), jointPitch) - jointPitch * 0.5);\n"
			"    float dEdge = min(jointPitch * 0.5 - modUV.x, jointPitch * 0.5 - modUV.y);\n"
			"    jointMask = 1.0 - smoothstep(0.3, 1.4, dEdge);\n"
			"}\n"
			"float3 colDark = float3(%.4f, %.4f, %.4f);\n"
			"float3 colLight = float3(%.4f, %.4f, %.4f);\n"
			"float3 col = lerp(colDark, colLight, detail);\n"
			"col = lerp(col, colDark * 0.48, jointMask * 0.85);\n"
			"float h = detail - jointMask * 1.2;\n"
			"float2 dH = float2(ddx(h), ddy(h));\n"
			"OutRoughness = clamp(lerp(0.90, 0.76, detail) + jointMask * 0.08, 0.5, 0.96);\n"
			"OutNormal = normalize(float3(-dH.x * 0.4, -dH.y * 0.4, 1.0));\n"
			"return col;"),
			SlabPitchCm,
			DarkTone.R, DarkTone.G, DarkTone.B,
			LightTone.R, LightTone.G, LightTone.B);

		UMaterialEditorOnlyData* EditorData = Mat->GetEditorOnlyData();
		EditorData->BaseColor.Connect(0, Custom);
		EditorData->Roughness.Connect(1, Custom);
		EditorData->Normal.Connect(2, Custom);

		return CompileAndSaveMaterial(Mat, OutError);
	}

	bool UpgradeTrafficSignalLensMaterial(
		const TCHAR* AssetObjectPath,
		const FLinearColor& LensColor,
		const float EmissiveMult,
		const int32 CustomDataChannelIndex,
		const float DefaultActiveValue,
		const bool bSupportDirectionSymbols,
		FString& OutError)
	{
		UMaterial* Mat = LoadObject<UMaterial>(nullptr, AssetObjectPath);
		if (!Mat)
		{
			OutError = FString::Printf(TEXT("未找到信号灯灯盘材质: %s"), AssetObjectPath);
			return false;
		}

		UClass* PerInstScalarClass = StaticLoadClass(UMaterialExpression::StaticClass(), nullptr, TEXT("/Script/Engine.MaterialExpressionPerInstanceCustomData"));
		if (!PerInstScalarClass)
		{
			OutError = TEXT("无法加载 UMaterialExpressionPerInstanceCustomData");
			return false;
		}

		ResetExistingMaterialGraph(Mat);
		Mat->bUsedWithInstancedStaticMeshes = true;
		Mat->bUsedWithSplineMeshes = true;
		Mat->bUsedWithStaticLighting = true;

		auto* TexCoord = AddMatExpr<UMaterialExpressionTextureCoordinate>(Mat, -520, -40);
		UMaterialExpression* ActiveMaskExpr = NewObject<UMaterialExpression>(Mat, PerInstScalarClass);
		ActiveMaskExpr->MaterialExpressionEditorX = -520;
		ActiveMaskExpr->MaterialExpressionEditorY = 120;
		if (FProperty* Prop = PerInstScalarClass->FindPropertyByName(TEXT("DataIndex")))
		{
			CastFieldChecked<FNumericProperty>(Prop)->SetIntPropertyValue(
				Prop->ContainerPtrToValuePtr<void>(ActiveMaskExpr),
				static_cast<uint64>(CustomDataChannelIndex));
		}
		if (FProperty* Prop = PerInstScalarClass->FindPropertyByName(TEXT("ConstDefaultValue")))
		{
			CastFieldChecked<FFloatProperty>(Prop)->SetFloatingPointPropertyValue(
				Prop->ContainerPtrToValuePtr<void>(ActiveMaskExpr),
				static_cast<double>(DefaultActiveValue));
		}
		Mat->GetExpressionCollection().AddExpression(ActiveMaskExpr);

		auto* Custom = AddMatExpr<UMaterialExpressionCustom>(Mat, -220, -40);
		Custom->Description = TEXT("CNTrafficSignalLEDLens");
		Custom->OutputType = CMOT_Float3;
		FCustomOutput& RoughOut = Custom->AdditionalOutputs.AddDefaulted_GetRef();
		RoughOut.OutputName = TEXT("OutRoughness");
		RoughOut.OutputType = CMOT_Float1;
		FCustomOutput& EmissiveOut = Custom->AdditionalOutputs.AddDefaulted_GetRef();
		EmissiveOut.OutputName = TEXT("OutEmissive");
		EmissiveOut.OutputType = CMOT_Float3;
		RebuildCustomOutputsLocal(Custom);

		FCustomInput& UVIn = Custom->Inputs.AddDefaulted_GetRef();
		UVIn.InputName = TEXT("UV");
		UVIn.Input.Connect(0, TexCoord);

		FCustomInput& ActiveIn = Custom->Inputs.AddDefaulted_GetRef();
		ActiveIn.InputName = TEXT("ActiveMask");
		ActiveIn.Input.Connect(0, ActiveMaskExpr);

		if (bSupportDirectionSymbols)
		{
			UMaterialExpression* SymbolModeExpr = NewObject<UMaterialExpression>(Mat, PerInstScalarClass);
			SymbolModeExpr->MaterialExpressionEditorX = -520;
			SymbolModeExpr->MaterialExpressionEditorY = 260;
			if (FProperty* Prop = PerInstScalarClass->FindPropertyByName(TEXT("DataIndex")))
			{
				CastFieldChecked<FNumericProperty>(Prop)->SetIntPropertyValue(
					Prop->ContainerPtrToValuePtr<void>(SymbolModeExpr),
					static_cast<uint64>(3));
			}
			if (FProperty* Prop = PerInstScalarClass->FindPropertyByName(TEXT("ConstDefaultValue")))
			{
				CastFieldChecked<FFloatProperty>(Prop)->SetFloatingPointPropertyValue(
					Prop->ContainerPtrToValuePtr<void>(SymbolModeExpr),
					0.0);
			}
			Mat->GetExpressionCollection().AddExpression(SymbolModeExpr);

			auto* WorldPos = AddMatExpr<UMaterialExpressionWorldPosition>(Mat, -760, 400);
			auto* ToInstPos = AddMatExpr<UMaterialExpressionTransformPosition>(Mat, -520, 400);
			ToInstPos->TransformSourceType = TRANSFORMPOSSOURCE_World;
			ToInstPos->TransformType = TRANSFORMPOSSOURCE_Instance;
			ToInstPos->Input.Connect(0, WorldPos);

			FCustomInput& SymbolIn = Custom->Inputs.AddDefaulted_GetRef();
			SymbolIn.InputName = TEXT("SymbolMode");
			SymbolIn.Input.Connect(0, SymbolModeExpr);

			FCustomInput& LocalPosIn = Custom->Inputs.AddDefaulted_GetRef();
			LocalPosIn.InputName = TEXT("LocalPos");
			LocalPosIn.Input.Connect(0, ToInstPos);

			Custom->Code = FString::Printf(
				TEXT("float3 c = float3(%.4f, %.4f, %.4f);\n"
				"float active = saturate(ActiveMask);\n"
				"float cy = round(LocalPos.y / 38.0) * 38.0;\n"
				"float cz = round(LocalPos.z / 38.0) * 38.0;\n"
				"float2 p = float2(LocalPos.y - cy, LocalPos.z - cz) / 14.0;\n"
				"float r = length(p);\n"
				"float discMask = 1.0 - smoothstep(0.84, 0.94, r);\n"
				"int sym = (int)floor(SymbolMode + 0.5);\n"
				"float shapeMask = discMask;\n"
				"if (sym > 0)\n"
				"{\n"
				"    float2 q = p;\n"
				"    if (sym == 2) { q = float2(p.y, -p.x); }\n"
				"    else if (sym == 3) { q = float2(-p.y, p.x); }\n"
				"    float2 ds = abs(q - float2(0.0, -0.14)) - float2(0.145, 0.48);\n"
				"    float dShaft = length(max(ds, 0.0)) + min(max(ds.x, ds.y), 0.0);\n"
				"    float2 pa = float2(abs(q.x), q.y) - float2(0.0, 0.64);\n"
				"    float2 ba = float2(0.50, -0.50);\n"
				"    float h = saturate(dot(pa, ba) / dot(ba, ba));\n"
				"    float dHead = length(pa - ba * h) - 0.135;\n"
				"    float dArrow = min(dShaft, dHead);\n"
				"    shapeMask = (1.0 - smoothstep(-0.04, 0.04, dArrow)) * discMask;\n"
				"}\n"
				"float2 g = frac(p * 7.5) - 0.5;\n"
				"float dotMask = 1.0 - smoothstep(0.18, 0.46, length(g));\n"
				"float ledBoost = lerp(0.60, 1.35, dotMask);\n"
				"float litMask = active * shapeMask;\n"
				"float arrowGain = (sym > 0) ? 1.35 : 1.0;\n"
				"float3 offBase = c * 0.025 + float3(0.015, 0.015, 0.018);\n"
				"float3 onBase = c * 0.24;\n"
				"OutRoughness = lerp(0.28, 0.12, litMask);\n"
				"OutEmissive = c * (%.2f * arrowGain * ledBoost * litMask);\n"
				"return lerp(offBase, onBase, litMask);"),
				LensColor.R, LensColor.G, LensColor.B,
				EmissiveMult);
		}
		else
		{
			Custom->Code = FString::Printf(
				TEXT("float3 c = float3(%.4f, %.4f, %.4f);\n"
				"float active = saturate(ActiveMask);\n"
				"float2 g = frac(UV * 16.0) - 0.5;\n"
				"float dotMask = 1.0 - smoothstep(0.18, 0.46, length(g));\n"
				"float ledBoost = lerp(0.55, 1.35, dotMask);\n"
				"float3 offBase = c * 0.03 + float3(0.015, 0.015, 0.018);\n"
				"float3 onBase = c * 0.22;\n"
				"OutRoughness = lerp(0.28, 0.12, active);\n"
				"OutEmissive = c * (%.2f * ledBoost * active);\n"
				"return lerp(offBase, onBase, active);"),
				LensColor.R, LensColor.G, LensColor.B,
				EmissiveMult);
		}

		UMaterialEditorOnlyData* EditorData = Mat->GetEditorOnlyData();
		EditorData->BaseColor.Connect(0, Custom);
		EditorData->Roughness.Connect(1, Custom);
		EditorData->EmissiveColor.Connect(2, Custom);

		return CompileAndSaveMaterial(Mat, OutError);
	}

	bool UpgradeTrafficSignalCountdownMaterial(const TCHAR* AssetObjectPath, FString& OutError)
	{
		UMaterial* Mat = LoadObject<UMaterial>(nullptr, AssetObjectPath);
		if (!Mat)
		{
			OutError = FString::Printf(TEXT("未找到信号灯倒计时材质: %s"), AssetObjectPath);
			return false;
		}

		UClass* PerInstScalarClass = StaticLoadClass(UMaterialExpression::StaticClass(), nullptr, TEXT("/Script/Engine.MaterialExpressionPerInstanceCustomData"));
		if (!PerInstScalarClass)
		{
			OutError = TEXT("无法加载 UMaterialExpressionPerInstanceCustomData");
			return false;
		}

		ResetExistingMaterialGraph(Mat);
		Mat->bUsedWithInstancedStaticMeshes = true;
		Mat->bUsedWithSplineMeshes = true;
		Mat->bUsedWithStaticLighting = true;

		auto AddCustomDataNode = [&](const uint64 DataIdx, const float DefaultVal, const int32 PosY) -> UMaterialExpression*
		{
			UMaterialExpression* Node = NewObject<UMaterialExpression>(Mat, PerInstScalarClass);
			Node->MaterialExpressionEditorX = -520;
			Node->MaterialExpressionEditorY = PosY;
			if (FProperty* Prop = PerInstScalarClass->FindPropertyByName(TEXT("DataIndex")))
			{
				CastFieldChecked<FNumericProperty>(Prop)->SetIntPropertyValue(Prop->ContainerPtrToValuePtr<void>(Node), DataIdx);
			}
			if (FProperty* Prop = PerInstScalarClass->FindPropertyByName(TEXT("ConstDefaultValue")))
			{
				CastFieldChecked<FFloatProperty>(Prop)->SetFloatingPointPropertyValue(Prop->ContainerPtrToValuePtr<void>(Node), static_cast<double>(DefaultVal));
			}
			Mat->GetExpressionCollection().AddExpression(Node);
			return Node;
		};

		UMaterialExpression* TensExpr = AddCustomDataNode(0, 2.0f, -60);
		UMaterialExpression* OnesExpr = AddCustomDataNode(1, 5.0f, 40);
		UMaterialExpression* ColorExpr = AddCustomDataNode(2, 2.0f, 140);
		UMaterialExpression* ActiveExpr = AddCustomDataNode(3, 1.0f, 240);

		auto* WorldPos = AddMatExpr<UMaterialExpressionWorldPosition>(Mat, -760, 360);
		auto* ToInstPos = AddMatExpr<UMaterialExpressionTransformPosition>(Mat, -520, 360);
		ToInstPos->TransformSourceType = TRANSFORMPOSSOURCE_World;
		ToInstPos->TransformType = TRANSFORMPOSSOURCE_Instance;
		ToInstPos->Input.Connect(0, WorldPos);

		auto* Custom = AddMatExpr<UMaterialExpressionCustom>(Mat, -200, 40);
		Custom->Description = TEXT("CNTrafficSignalCountdown7Seg");
		Custom->OutputType = CMOT_Float3;
		FCustomOutput& RoughOut = Custom->AdditionalOutputs.AddDefaulted_GetRef();
		RoughOut.OutputName = TEXT("OutRoughness");
		RoughOut.OutputType = CMOT_Float1;
		FCustomOutput& EmissiveOut = Custom->AdditionalOutputs.AddDefaulted_GetRef();
		EmissiveOut.OutputName = TEXT("OutEmissive");
		EmissiveOut.OutputType = CMOT_Float3;
		RebuildCustomOutputsLocal(Custom);

		auto AddCustomIn = [Custom](const TCHAR* Name, UMaterialExpression* Src)
		{
			FCustomInput& In = Custom->Inputs.AddDefaulted_GetRef();
			In.InputName = Name;
			In.Input.Connect(0, Src);
		};
		AddCustomIn(TEXT("TensDigit"), TensExpr);
		AddCustomIn(TEXT("OnesDigit"), OnesExpr);
		AddCustomIn(TEXT("ColorMode"), ColorExpr);
		AddCustomIn(TEXT("ActiveMask"), ActiveExpr);
		AddCustomIn(TEXT("LocalPos"), ToInstPos);

		Custom->Code = TEXT(
			"float active = saturate(ActiveMask);\n"
			"float3 ledColor = (ColorMode < 0.5) ? float3(1.0, 0.14, 0.08) : ((ColorMode < 1.5) ? float3(1.0, 0.68, 0.05) : float3(0.08, 0.95, 0.42));\n"
			"float u = LocalPos.y / 23.0;\n"
			"float v = LocalPos.z / 30.0;\n"
			"bool bLeft = (u < 0.0);\n"
			"int digitVal = bLeft ? (int)floor(TensDigit + 0.5) : (int)floor(OnesDigit + 0.5);\n"
			"float dx = bLeft ? ((u + 0.42) / 0.36) : ((u - 0.42) / 0.36);\n"
			"float dy = v / 0.72;\n"
			"float lit = 0.0;\n"
			"if (active > 0.5 && LocalPos.x < -23.5 && digitVal >= 0 && digitVal <= 9 && abs(dx) <= 1.15 && abs(dy) <= 1.15)\n"
			"{\n"
			"    int segMask = 0;\n"
			"    if (digitVal == 0) segMask = 63;\n"
			"    else if (digitVal == 1) segMask = 6;\n"
			"    else if (digitVal == 2) segMask = 91;\n"
			"    else if (digitVal == 3) segMask = 79;\n"
			"    else if (digitVal == 4) segMask = 102;\n"
			"    else if (digitVal == 5) segMask = 109;\n"
			"    else if (digitVal == 6) segMask = 125;\n"
			"    else if (digitVal == 7) segMask = 7;\n"
			"    else if (digitVal == 8) segMask = 127;\n"
			"    else segMask = 111;\n"
			"    float t = 0.145;\n"
			"    float dMin = 10.0;\n"
			"    if ((segMask & 1) != 0)  dMin = min(dMin, length(float2(max(abs(dx) - 0.42, 0.0), dy - 0.80)) - t);\n"
			"    if ((segMask & 2) != 0)  dMin = min(dMin, length(float2(dx - 0.56, max(abs(dy - 0.40) - 0.24, 0.0))) - t);\n"
			"    if ((segMask & 4) != 0)  dMin = min(dMin, length(float2(dx - 0.56, max(abs(dy + 0.40) - 0.24, 0.0))) - t);\n"
			"    if ((segMask & 8) != 0)  dMin = min(dMin, length(float2(max(abs(dx) - 0.42, 0.0), dy + 0.80)) - t);\n"
			"    if ((segMask & 16) != 0) dMin = min(dMin, length(float2(dx + 0.56, max(abs(dy + 0.40) - 0.24, 0.0))) - t);\n"
			"    if ((segMask & 32) != 0) dMin = min(dMin, length(float2(dx + 0.56, max(abs(dy - 0.40) - 0.24, 0.0))) - t);\n"
			"    if ((segMask & 64) != 0) dMin = min(dMin, length(float2(max(abs(dx) - 0.42, 0.0), dy)) - t);\n"
			"    float2 g = frac(float2(dx, dy) * 7.0) - 0.5;\n"
			"    float dotBoost = lerp(0.70, 1.35, 1.0 - smoothstep(0.18, 0.46, length(g)));\n"
			"    lit = (1.0 - smoothstep(-0.04, 0.04, dMin)) * dotBoost;\n"
			"}\n"
			"float3 offBase = float3(0.012, 0.014, 0.016);\n"
			"OutRoughness = lerp(0.32, 0.14, saturate(lit));\n"
			"OutEmissive = ledColor * (6.0 * lit);\n"
			"return lerp(offBase, ledColor * 0.25, saturate(lit));"
		);

		UMaterialEditorOnlyData* EditorData = Mat->GetEditorOnlyData();
		EditorData->BaseColor.Connect(0, Custom);
		EditorData->Roughness.Connect(1, Custom);
		EditorData->EmissiveColor.Connect(2, Custom);

		return CompileAndSaveMaterial(Mat, OutError);
	}

	bool UpgradeAllTrafficSignalLensMaterials(FString& OutError)
	{
		return UpgradeTrafficSignalLensMaterial(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/M_TL_Lens_Red.M_TL_Lens_Red"), FLinearColor(1.0f, 0.12f, 0.08f), 5.0f, 0, 1.0f, true, OutError)
			&& UpgradeTrafficSignalLensMaterial(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/M_TL_Lens_Yellow.M_TL_Lens_Yellow"), FLinearColor(1.0f, 0.68f, 0.04f), 4.2f, 1, 0.0f, true, OutError)
			&& UpgradeTrafficSignalLensMaterial(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/M_TL_Lens_Green.M_TL_Lens_Green"), FLinearColor(0.08f, 0.94f, 0.38f), 5.0f, 2, 0.0f, true, OutError)
			&& UpgradeTrafficSignalLensMaterial(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/M_TL_Ped_Red.M_TL_Ped_Red"), FLinearColor(1.0f, 0.12f, 0.08f), 3.5f, 0, 1.0f, false, OutError)
			&& UpgradeTrafficSignalLensMaterial(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/M_TL_Ped_Green.M_TL_Ped_Green"), FLinearColor(0.08f, 0.94f, 0.38f), 3.5f, 2, 0.0f, false, OutError)
			&& UpgradeTrafficSignalCountdownMaterial(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/M_TL_Countdown_Screen.M_TL_Countdown_Screen"), OutError);
	}

	void RepairMeterScaleStaticMeshesInDirs(TConstArrayView<const TCHAR*> MeshDirs, TArray<FString>& OutErrors)
	{
		FAssetRegistryModule& ARM = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
		int32 ScaledMeshCount = 0;

		for (const TCHAR* DirPath : MeshDirs)
		{
			TArray<FAssetData> Assets;
			ARM.Get().GetAssetsByPath(FName(DirPath), Assets, false);
			for (const FAssetData& AD : Assets)
			{
				if (AD.AssetClassPath.GetAssetName() != FName(TEXT("StaticMesh")))
				{
					continue;
				}
				UStaticMesh* SM = Cast<UStaticMesh>(AD.GetAsset());
				if (!SM || SM->GetNumSourceModels() == 0)
				{
					continue;
				}
				const FVector BoundsSize = SM->GetBoundingBox().GetSize();
				const float MaxDim = BoundsSize.GetMax();
				// 若 MaxDim 处于 0.01~25cm，说明仍停留在未放大 100x 的米制尺度，幂等执行 BuildScale3D *= 100
				if (MaxDim > 0.01f && MaxDim < 25.0f)
				{
					SM->Modify();
					for (int32 LodIdx = 0; LodIdx < SM->GetNumSourceModels(); ++LodIdx)
					{
						FStaticMeshSourceModel& SrcModel = SM->GetSourceModel(LodIdx);
						SrcModel.BuildSettings.BuildScale3D *= 100.0;
					}
					SM->Build(false);
					SM->PostEditChange();
					SM->MarkPackageDirty();

					FString SaveErr;
					if (!SaveGeneratedPackage(SM, SaveErr))
					{
						OutErrors.Add(SaveErr);
					}
					else
					{
						++ScaledMeshCount;
						UE_LOG(LogRoadProceduralGen, Log,
							TEXT("[100x SCALE FIX] %s: 原尺寸 %.2fcm -> 修复后 %.2fcm"),
							*SM->GetName(),
							MaxDim,
							SM->GetBoundingBox().GetSize().GetMax());
					}
				}
			}
		}

		UE_LOG(LogRoadProceduralGen, Log, TEXT("静态网格厘米尺度校准完成，本次修复 %d 个模型资产。"), ScaledMeshCount);
	}

	void EnsureKitMaterialUsageFlagsAndSave(TConstArrayView<const TCHAR*> MeshDirs, TArray<FString>& OutErrors)
	{
		FAssetRegistryModule& ARM = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
		int32 FixedMatCount = 0;

		for (const TCHAR* DirPath : MeshDirs)
		{
			TArray<FAssetData> Assets;
			ARM.Get().GetAssetsByPath(FName(DirPath), Assets, false);
			for (const FAssetData& AD : Assets)
			{
				if (AD.AssetClassPath.GetAssetName() != FName(TEXT("Material")))
				{
					continue;
				}
				UMaterial* Mat = Cast<UMaterial>(AD.GetAsset());
				if (!Mat)
				{
					continue;
				}
				if (!Mat->bUsedWithInstancedStaticMeshes || !Mat->bUsedWithSplineMeshes || !Mat->bUsedWithStaticLighting)
				{
					Mat->Modify();
					Mat->bUsedWithInstancedStaticMeshes = true;
					Mat->bUsedWithSplineMeshes = true;
					Mat->bUsedWithStaticLighting = true;
					FString SaveErr;
					if (!CompileAndSaveMaterial(Mat, SaveErr))
					{
						OutErrors.Add(SaveErr);
					}
					else
					{
						++FixedMatCount;
					}
				}
			}
		}

		UE_LOG(LogRoadProceduralGen, Log, TEXT("套件材质 ISM/SplineMesh 标志补齐完成，本次更新 %d 个材质。"), FixedMatCount);
	}

	bool CreateOrUpdateGeneratorBlueprint(URoadProceduralStyleDataAsset* StyleDA, FString& OutError)
	{
		if (!StyleDA)
		{
			OutError = TEXT("CreateOrUpdateGeneratorBlueprint: StyleDA 为空");
			return false;
		}

		const FString BPPackagePath = FString::Printf(TEXT("%s/BP_RoadProceduralGenerator"), RoadProceduralBasePath);
		UBlueprint* BP = LoadObject<UBlueprint>(nullptr, *(BPPackagePath + TEXT(".BP_RoadProceduralGenerator")));
		if (!BP)
		{
			UPackage* Pkg = CreatePackage(*BPPackagePath);
			Pkg->FullyLoad();
			BP = FKismetEditorUtilities::CreateBlueprint(
				ARoadProceduralGeneratorActor::StaticClass(),
				Pkg,
				TEXT("BP_RoadProceduralGenerator"),
				BPTYPE_Normal,
				UBlueprint::StaticClass(),
				UBlueprintGeneratedClass::StaticClass());
		}

		if (!BP)
		{
			OutError = TEXT("无法创建或加载 BP_RoadProceduralGenerator");
			return false;
		}

		if (BP->GeneratedClass)
		{
			if (ARoadProceduralGeneratorActor* CDO = Cast<ARoadProceduralGeneratorActor>(BP->GeneratedClass->GetDefaultObject()))
			{
				CDO->StyleDataAsset = StyleDA;
				CDO->bPreviewInEditor = true;
				CDO->bEnableRoadsideDistrict = true;
				CDO->bRebuildOnBeginPlay = true;
			}
		}

		FKismetEditorUtilities::CompileBlueprint(BP);
		BP->MarkPackageDirty();
		FAssetRegistryModule::AssetCreated(BP);
		return SaveGeneratedPackage(BP, OutError);
	}

	UMaterial* BuildAtlasPerInstanceMasterMaterial(UTexture2D* DefaultAtlasTex, FString& OutError)
	{
		UMaterial* Mat = CreateOrResetMaterialAsset(RoadProceduralMatPath, TEXT("M_Atlas_PerInstance"));
		Mat->BlendMode = BLEND_Masked;
		Mat->OpacityMaskClipValue = 0.333f;
		Mat->bUsedWithInstancedStaticMeshes = true;
		Mat->bUsedWithStaticLighting = true;

		auto* TexCoord = AddMatExpr<UMaterialExpressionTextureCoordinate>(Mat, -1100, -180);
		UClass* PerInstScalarClass = StaticLoadClass(UMaterialExpression::StaticClass(), nullptr, TEXT("/Script/Engine.MaterialExpressionPerInstanceCustomData"));
		UClass* PerInstVec3Class = StaticLoadClass(UMaterialExpression::StaticClass(), nullptr, TEXT("/Script/Engine.MaterialExpressionPerInstanceCustomData3Vector"));

		UMaterialExpression* PicIndex = NewObject<UMaterialExpression>(Mat, PerInstScalarClass);
		PicIndex->MaterialExpressionEditorX = -1100;
		PicIndex->MaterialExpressionEditorY = -40;
		if (FProperty* Prop = PerInstScalarClass->FindPropertyByName(TEXT("DataIndex")))
		{
			CastFieldChecked<FNumericProperty>(Prop)->SetIntPropertyValue(Prop->ContainerPtrToValuePtr<void>(PicIndex), static_cast<uint64>(0));
		}
		if (FProperty* Prop = PerInstScalarClass->FindPropertyByName(TEXT("ConstDefaultValue")))
		{
			CastFieldChecked<FFloatProperty>(Prop)->SetFloatingPointPropertyValue(Prop->ContainerPtrToValuePtr<void>(PicIndex), 0.0);
		}
		Mat->GetExpressionCollection().AddExpression(PicIndex);

		UMaterialExpression* PicTint = NewObject<UMaterialExpression>(Mat, PerInstVec3Class);
		PicTint->MaterialExpressionEditorX = -700;
		PicTint->MaterialExpressionEditorY = 260;
		if (FProperty* Prop = PerInstVec3Class->FindPropertyByName(TEXT("DataIndex")))
		{
			CastFieldChecked<FNumericProperty>(Prop)->SetIntPropertyValue(Prop->ContainerPtrToValuePtr<void>(PicTint), static_cast<uint64>(1));
		}
		if (FStructProperty* StructProp = CastField<FStructProperty>(PerInstVec3Class->FindPropertyByName(TEXT("ConstDefaultValue"))))
		{
			FLinearColor* ColorPtr = StructProp->ContainerPtrToValuePtr<FLinearColor>(PicTint);
			*ColorPtr = FLinearColor::White;
		}
		Mat->GetExpressionCollection().AddExpression(PicTint);

		auto* ColsParam = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -1100, 80);
		ColsParam->ParameterName = TEXT("AtlasCols");
		ColsParam->Group = TEXT("Atlas");
		ColsParam->DefaultValue = 4.0f;

		auto* RowsParam = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -1100, 160);
		RowsParam->ParameterName = TEXT("AtlasRows");
		RowsParam->Group = TEXT("Atlas");
		RowsParam->DefaultValue = 4.0f;

		auto* EmissiveParam = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -700, 420);
		EmissiveParam->ParameterName = TEXT("EmissiveStrength");
		EmissiveParam->Group = TEXT("Atlas");
		EmissiveParam->DefaultValue = 0.0f;

		auto* ForceOpaqueParam = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -700, 500);
		ForceOpaqueParam->ParameterName = TEXT("ForceOpaque");
		ForceOpaqueParam->Group = TEXT("Atlas");
		ForceOpaqueParam->DefaultValue = 0.0f;

		auto* AtlasUVNode = AddMatExpr<UMaterialExpressionCustom>(Mat, -820, -40);
		AtlasUVNode->Description = TEXT("AtlasSubTileUV");
		AtlasUVNode->OutputType = CMOT_Float2;
		RebuildCustomOutputsLocal(AtlasUVNode);

		auto AddUVInput = [AtlasUVNode](const TCHAR* Name, UMaterialExpression* SrcExpr)
		{
			FCustomInput& In = AtlasUVNode->Inputs.AddDefaulted_GetRef();
			In.InputName = Name;
			In.Input.Connect(0, SrcExpr);
		};
		AddUVInput(TEXT("UV"), TexCoord);
		AddUVInput(TEXT("AtlasIdx"), PicIndex);
		AddUVInput(TEXT("Cols"), ColsParam);
		AddUVInput(TEXT("Rows"), RowsParam);

		AtlasUVNode->Code = TEXT(
			"float c = max(1.0, round(Cols));\n"
			"float r = max(1.0, round(Rows));\n"
			"float idx = max(0.0, floor(AtlasIdx + 0.5));\n"
			"float col = fmod(idx, c);\n"
			"float row = floor(idx / c);\n"
			"return (float2(col, row) + UV) / float2(c, r);"
		);

		auto* AtlasSample = AddMatExpr<UMaterialExpressionTextureSampleParameter2D>(Mat, -540, -60);
		AtlasSample->ParameterName = TEXT("AtlasTexture");
		AtlasSample->Group = TEXT("Atlas");
		AtlasSample->Texture = DefaultAtlasTex;
		AtlasSample->SamplerType = UMaterialExpressionTextureBase::GetSamplerTypeForTexture(DefaultAtlasTex);
		AtlasSample->Coordinates.Connect(0, AtlasUVNode);

		auto* FinalBlendNode = AddMatExpr<UMaterialExpressionCustom>(Mat, -220, 60);
		FinalBlendNode->Description = TEXT("AtlasTintEmissiveMask");
		FinalBlendNode->OutputType = CMOT_Float3;
		FCustomOutput& OpacityOut = FinalBlendNode->AdditionalOutputs.AddDefaulted_GetRef();
		OpacityOut.OutputName = TEXT("OutOpacityMask");
		OpacityOut.OutputType = CMOT_Float1;
		FCustomOutput& EmissiveOut = FinalBlendNode->AdditionalOutputs.AddDefaulted_GetRef();
		EmissiveOut.OutputName = TEXT("OutEmissive");
		EmissiveOut.OutputType = CMOT_Float3;
		RebuildCustomOutputsLocal(FinalBlendNode);

		auto AddOutInput = [FinalBlendNode](const TCHAR* Name, UMaterialExpression* SrcExpr, int32 OutIdx = 0)
		{
			FCustomInput& In = FinalBlendNode->Inputs.AddDefaulted_GetRef();
			In.InputName = Name;
			In.Input.Connect(OutIdx, SrcExpr);
		};
		AddOutInput(TEXT("SampleRGB"), AtlasSample, 0);
		AddOutInput(TEXT("SampleA"), AtlasSample, 4);
		AddOutInput(TEXT("TintRGB"), PicTint, 0);
		AddOutInput(TEXT("EmissiveStr"), EmissiveParam, 0);
		AddOutInput(TEXT("ForceOpaque"), ForceOpaqueParam, 0);

		FinalBlendNode->Code = TEXT(
			"float3 tinted = SampleRGB * TintRGB;\n"
			"OutOpacityMask = max(SampleA, ForceOpaque);\n"
			"OutEmissive = tinted * max(0.0, EmissiveStr);\n"
			"return tinted;"
		);

		auto* RoughConst = AddMatExpr<UMaterialExpressionConstant>(Mat, -220, 260);
		RoughConst->R = 0.55f;

		UMaterialEditorOnlyData* EditorData = Mat->GetEditorOnlyData();
		EditorData->BaseColor.Connect(0, FinalBlendNode);
		EditorData->OpacityMask.Connect(1, FinalBlendNode);
		EditorData->EmissiveColor.Connect(2, FinalBlendNode);
		EditorData->Roughness.Connect(0, RoughConst);

		return CompileAndSaveMaterial(Mat, OutError) ? Mat : nullptr;
	}

	UMaterialInstanceConstant* CreateAtlasMIC(
		UMaterial* ParentMat,
		const FString& InstanceName,
		UTexture2D* AtlasTex,
		const float Cols,
		const float Rows,
		const float ForceOpaque,
		const float EmissiveStrength,
		FString& OutError)
	{
		if (!ParentMat || !AtlasTex)
		{
			OutError = FString::Printf(TEXT("CreateAtlasMIC 参数为空: %s"), *InstanceName);
			return nullptr;
		}

		const FString PackagePath = FString::Printf(TEXT("%s/%s"), RoadProceduralMatPath, *InstanceName);
		UPackage* Pkg = CreatePackage(*PackagePath);
		Pkg->FullyLoad();

		UMaterialInstanceConstantFactoryNew* Factory = NewObject<UMaterialInstanceConstantFactoryNew>();
		Factory->InitialParent = ParentMat;

		UMaterialInstanceConstant* MIC = Cast<UMaterialInstanceConstant>(Factory->FactoryCreateNew(
			UMaterialInstanceConstant::StaticClass(),
			Pkg,
			FName(*InstanceName),
			RF_Public | RF_Standalone,
			nullptr,
			GWarn));

		MIC->SetParentEditorOnly(ParentMat);
		MIC->SetTextureParameterValueEditorOnly(FMaterialParameterInfo(TEXT("AtlasTexture")), AtlasTex);
		MIC->SetScalarParameterValueEditorOnly(FMaterialParameterInfo(TEXT("AtlasCols")), Cols);
		MIC->SetScalarParameterValueEditorOnly(FMaterialParameterInfo(TEXT("AtlasRows")), Rows);
		MIC->SetScalarParameterValueEditorOnly(FMaterialParameterInfo(TEXT("ForceOpaque")), ForceOpaque);
		MIC->SetScalarParameterValueEditorOnly(FMaterialParameterInfo(TEXT("EmissiveStrength")), EmissiveStrength);
		MIC->PostEditChange();
		MIC->MarkPackageDirty();
		FAssetRegistryModule::AssetCreated(MIC);

		return SaveGeneratedPackage(MIC, OutError) ? MIC : nullptr;
	}

	UMaterial* BuildSignalEdgeGridOverlayMaterial(FString& OutError)
	{
		UMaterial* Mat = CreateOrResetMaterialAsset(RoadProceduralMatPath, TEXT("M_Road_SignalEdgeGrid"));
		Mat->MaterialDomain = MD_Surface;
		Mat->BlendMode = BLEND_Translucent;
		Mat->SetShadingModel(MSM_Unlit);
		Mat->TwoSided = true;
		Mat->bDisableDepthTest = false;

		auto* TexCoord = AddMatExpr<UMaterialExpressionTextureCoordinate>(Mat, -720, -240);
		TexCoord->CoordinateIndex = 0;

		auto* TimeNode = AddMatExpr<UMaterialExpressionTime>(Mat, -720, -140);

		auto MakeScalarParam = [&](const TCHAR* ParamName, float DefaultVal, int32 PosY)
		{
			auto* P = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -720, PosY);
			P->ParameterName = ParamName;
			P->Group = TEXT("SignalGridOverlay");
			P->DefaultValue = DefaultVal;
			return P;
		};

		auto* CellsUParam = MakeScalarParam(TEXT("GridCellsU"), 4.0f, -40);
		auto* CellsVParam = MakeScalarParam(TEXT("GridCellsV"), 9.0f, 40);
		auto* PulseSpeedParam = MakeScalarParam(TEXT("PulseSpeed"), 3.8f, 120);
		auto* ScanSpeedParam = MakeScalarParam(TEXT("ScanSpeed"), 0.55f, 200);
		auto* OpacityScaleParam = MakeScalarParam(TEXT("OpacityScale"), 1.0f, 280);

		UMaterialExpressionCustom* CustomNode = AddMatExpr<UMaterialExpressionCustom>(Mat, -320, -40);
		CustomNode->Description = TEXT("SignalEdge_HolographicGreenGrid");
		CustomNode->OutputType = CMOT_Float3;

		FCustomOutput& OpacityOut = CustomNode->AdditionalOutputs.AddDefaulted_GetRef();
		OpacityOut.OutputName = TEXT("OutOpacity");
		OpacityOut.OutputType = CMOT_Float1;
		RebuildCustomOutputsLocal(CustomNode);

		auto AddCustomInput = [CustomNode](const TCHAR* Name, UMaterialExpression* SrcExpr, int32 OutIdx = 0)
		{
			FCustomInput& In = CustomNode->Inputs.AddDefaulted_GetRef();
			In.InputName = Name;
			In.Input.Connect(OutIdx, SrcExpr);
		};

		AddCustomInput(TEXT("UV"), TexCoord);
		AddCustomInput(TEXT("TimeSec"), TimeNode);
		AddCustomInput(TEXT("CellsU"), CellsUParam);
		AddCustomInput(TEXT("CellsV"), CellsVParam);
		AddCustomInput(TEXT("PulseSpeed"), PulseSpeedParam);
		AddCustomInput(TEXT("ScanSpeed"), ScanSpeedParam);
		AddCustomInput(TEXT("OpacityScale"), OpacityScaleParam);

		CustomNode->Code = TEXT(
			"float2 uv = saturate(UV);\n"
			"float2 gridCount = float2(max(CellsU, 1.0), max(CellsV, 1.0));\n"
			"float2 g = uv * gridCount;\n"
			"float2 cellFrac = frac(g);\n"
			"float2 distEdge = min(cellFrac, 1.0 - cellFrac);\n"
			"float2 fw = max(fwidth(g), float2(0.015, 0.015));\n"
			"float lineU = 1.0 - smoothstep(0.014, 0.014 + fw.x * 1.4, distEdge.x);\n"
			"float lineV = 1.0 - smoothstep(0.014, 0.014 + fw.y * 1.4, distEdge.y);\n"
			"float gridLine = saturate(max(lineU, lineV));\n"
			"float nodeGlow = saturate(lineU * lineV);\n"
			"float2 cid = floor(g);\n"
			"float cellRand = frac(sin(dot(cid, float2(127.1, 311.7))) * 43758.5453);\n"
			"float cellPatch = smoothstep(0.45, 0.92, cellRand) * 0.14;\n"
			"\n"
			"// 呼吸脉冲 + 沿车流向前推扫波\n"
			"float pulse = 0.62 + 0.38 * sin(TimeSec * PulseSpeed);\n"
			"float scanPos = frac(TimeSec * ScanSpeed);\n"
			"float scanDist = abs(uv.y - scanPos);\n"
			"scanDist = min(scanDist, 1.0 - scanDist);\n"
			"float scanWave = exp(-scanDist * 14.0);\n"
			"\n"
			"// 停止线前沿加粗导光条 + 两侧边线 + 上游羽化渐隐\n"
			"float frontBar = smoothstep(0.955, 0.992, uv.y);\n"
			"float sideRail = saturate((1.0 - smoothstep(0.0, 0.032, uv.x)) + (1.0 - smoothstep(0.0, 0.032, 1.0 - uv.x)));\n"
			"float tailFade = smoothstep(0.0, 0.28, uv.y);\n"
			"float edgeFade = smoothstep(0.0, 0.04, uv.x) * smoothstep(0.0, 0.04, 1.0 - uv.x);\n"
			"\n"
			"float fillAlpha = (0.12 + cellPatch + 0.14 * scanWave) * pulse * tailFade * edgeFade;\n"
			"float lineAlpha = saturate(gridLine * (0.48 + 0.38 * scanWave) + nodeGlow * 0.25 + frontBar * 0.85 + sideRail * 0.45) * tailFade;\n"
			"OutOpacity = saturate(max(fillAlpha, lineAlpha) * saturate(OpacityScale));\n"
			"\n"
			"float3 baseGreen = float3(0.04, 0.90, 0.46);\n"
			"float3 scanMint = float3(0.32, 1.00, 0.78);\n"
			"float3 col = lerp(baseGreen, scanMint, saturate(scanWave * 0.65 + nodeGlow * 0.45 + frontBar * 0.55));\n"
			"float boost = (0.85 + 0.65 * gridLine + 0.95 * scanWave + 0.80 * frontBar) * pulse;\n"
			"return col * boost;\n"
		);

		UMaterialEditorOnlyData* EditorData = Mat->GetEditorOnlyData();
		EditorData->EmissiveColor.Connect(0, CustomNode);
		EditorData->Opacity.Connect(1, CustomNode);

		return CompileAndSaveMaterial(Mat, OutError) ? Mat : nullptr;
	}
}

int32 URoadProceduralAssetsBuilderCommandlet::Main(const FString& Params)
{
	UE_LOG(LogRoadProceduralGen, Log, TEXT("=== Phase 0: 开始生成程序化道路材质与默认样式 DataAsset ==="));

	FString BuildErr;
	if (Params.Contains(TEXT("OnlySignalLensMaterials")) || FParse::Param(FCommandLine::Get(), TEXT("OnlySignalLensMaterials")))
	{
		if (!UpgradeAllTrafficSignalLensMaterials(BuildErr))
		{
			UE_LOG(LogRoadProceduralGen, Error, TEXT("信号灯灯盘材质升级失败: %s"), *BuildErr);
			return 1;
		}
		UE_LOG(LogRoadProceduralGen, Log, TEXT("=== OnlySignalLensMaterials 完成：5 个信号灯灯盘材质已保存 ==="));
		return 0;
	}
	if (FParse::Param(*Params, TEXT("OnlySignalGrid")))
	{
		TArray<FString> MatErrors;
		UStaticMesh* SMAsphalt = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_AsphaltStrip_1m.SM_Road_AsphaltStrip_1m"), MatErrors);
		UTexture2D* TexMicroDetail = LoadRequiredAsset<UTexture2D>(TEXT("/Game/Blender2UE/TexturePacks/CoreAtlases/T_Asphalt_MicroDetail.T_Asphalt_MicroDetail"), MatErrors);
		if (!MatErrors.IsEmpty() || !SMAsphalt || !TexMicroDetail)
		{
			for (const FString& Err : MatErrors)
			{
				UE_LOG(LogRoadProceduralGen, Error, TEXT("%s"), *Err);
			}
			return 1;
		}
		const bool bInvertV = FRoadMarkingCPDDriver::DetectAsphaltStripInvertV(SMAsphalt);
		if (!BuildAsphaltSDFMasterMaterial(TexMicroDetail, bInvertV, BuildErr))
		{
			UE_LOG(LogRoadProceduralGen, Error, TEXT("M_Road_Asphalt_Param 更新失败: %s"), *BuildErr);
			return 1;
		}
		if (!BuildSignalEdgeGridOverlayMaterial(BuildErr))
		{
			UE_LOG(LogRoadProceduralGen, Error, TEXT("M_Road_SignalEdgeGrid 生成失败: %s"), *BuildErr);
			return 1;
		}
		UE_LOG(LogRoadProceduralGen, Log, TEXT("=== OnlySignalGrid 完成：M_Road_Asphalt_Param 与 M_Road_SignalEdgeGrid 已保存 ==="));
		return 0;
	}

	TArray<FString> Errors;

	// 1. 加载核心图集与 RoadKit 基准切片，实测 UV0.y 朝向
	UStaticMesh* SMAsphalt = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_AsphaltStrip_1m.SM_Road_AsphaltStrip_1m"), Errors);
	UTexture2D* TexMicroDetail = LoadRequiredAsset<UTexture2D>(TEXT("/Game/Blender2UE/TexturePacks/CoreAtlases/T_Asphalt_MicroDetail.T_Asphalt_MicroDetail"), Errors);
	UTexture2D* TexTurnArrow = LoadRequiredAsset<UTexture2D>(TEXT("/Game/Blender2UE/TexturePacks/CoreAtlases/T_Road_TurnArrow_Atlas.T_Road_TurnArrow_Atlas"), Errors);
	UTexture2D* TexLaneNumber = LoadRequiredAsset<UTexture2D>(TEXT("/Game/Blender2UE/TexturePacks/CoreAtlases/T_Road_LaneNumber_Atlas.T_Road_LaneNumber_Atlas"), Errors);
	UTexture2D* TexSpecialMarks = LoadRequiredAsset<UTexture2D>(TEXT("/Game/Blender2UE/TexturePacks/CoreAtlases/T_Road_SpecialMarks_Atlas.T_Road_SpecialMarks_Atlas"), Errors);
	UTexture2D* TexSignalFaces = LoadRequiredAsset<UTexture2D>(TEXT("/Game/Blender2UE/TexturePacks/CoreAtlases/T_TL_SignalFaces_Atlas.T_TL_SignalFaces_Atlas"), Errors);
	UTexture2D* TexOverheadSigns = LoadRequiredAsset<UTexture2D>(TEXT("/Game/Blender2UE/TexturePacks/CNRoadSignsPack/T_CN_OverheadLaneSigns_Atlas.T_CN_OverheadLaneSigns_Atlas"), Errors);
	UTexture2D* TexVariableLED = LoadRequiredAsset<UTexture2D>(TEXT("/Game/Blender2UE/TexturePacks/CNRoadSignsPack/T_CN_VariableLaneLED_Atlas.T_CN_VariableLaneLED_Atlas"), Errors);
	UTexture2D* TexTrafficSigns = LoadRequiredAsset<UTexture2D>(TEXT("/Game/Blender2UE/TexturePacks/CoreAtlases/T_TrafficSigns_CN_Atlas.T_TrafficSigns_CN_Atlas"), Errors);

	if (Errors.Num() > 0)
	{
		for (const FString& Err : Errors)
		{
			UE_LOG(LogRoadProceduralGen, Error, TEXT("%s"), *Err);
		}
		return 1;
	}

	const TCHAR* MeterScaleMeshDirs[] = {
		TEXT("/Game/Blender2UE/RoadKit/Meshes"),
		TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes"),
		TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes")
	};
	RepairMeterScaleStaticMeshesInDirs(MeterScaleMeshDirs, Errors);

	const bool bInvertV = FRoadMarkingCPDDriver::DetectAsphaltStripInvertV(SMAsphalt);

	// 2. 构建三大写实母材质（含沥青/水泥双模式）+ 混凝土路缘/人行道 + 信号灯真红黄绿灯盘 + 信号边绿色全息网格
	if (!BuildSignalEdgeGridOverlayMaterial(BuildErr))
	{
		UE_LOG(LogRoadProceduralGen, Error, TEXT("M_Road_SignalEdgeGrid 生成失败: %s"), *BuildErr);
		return 1;
	}
	UMaterial* MatAsphaltParam = BuildAsphaltSDFMasterMaterial(TexMicroDetail, bInvertV, BuildErr);
	if (!MatAsphaltParam)
	{
		UE_LOG(LogRoadProceduralGen, Error, TEXT("M_Road_Asphalt_Param 生成失败: %s"), *BuildErr);
		return 1;
	}

	UMaterial* MatIntersection = BuildIntersectionAsphaltMaterial(TexMicroDetail, BuildErr);
	if (!MatIntersection)
	{
		UE_LOG(LogRoadProceduralGen, Error, TEXT("M_Road_Intersection_Asphalt 生成失败: %s"), *BuildErr);
		return 1;
	}

	UMaterialInstanceConstant* MICConcreteParam = CreateSurfaceModeMIC(MatAsphaltParam, TEXT("MI_Road_Concrete_Param"), 1.0f, BuildErr);
	UMaterialInstanceConstant* MICIntersectionConcrete = CreateSurfaceModeMIC(MatIntersection, TEXT("MI_Road_Intersection_Concrete"), 1.0f, BuildErr);
	if (!MICConcreteParam || !MICIntersectionConcrete)
	{
		UE_LOG(LogRoadProceduralGen, Error, TEXT("水泥路面材质实例生成失败: %s"), *BuildErr);
		return 1;
	}

	UpgradeConcreteMaterialAsset(
		TEXT("/Game/Blender2UE/RoadKit/Meshes/M_Road_Curb_Concrete.M_Road_Curb_Concrete"),
		TexMicroDetail,
		FLinearColor(0.32f, 0.315f, 0.305f),
		FLinearColor(0.49f, 0.485f, 0.47f),
		100.0f,
		BuildErr);
	UpgradeConcreteMaterialAsset(
		TEXT("/Game/Blender2UE/RoadKit/Meshes/M_Road_Sidewalk_Concrete.M_Road_Sidewalk_Concrete"),
		TexMicroDetail,
		FLinearColor(0.37f, 0.365f, 0.355f),
		FLinearColor(0.55f, 0.54f, 0.525f),
		60.0f,
		BuildErr);
	UpgradeConcreteMaterialAsset(
		TEXT("/Game/Blender2UE/RoadKit/Meshes/M_Road_Guardrail_Concrete.M_Road_Guardrail_Concrete"),
		TexMicroDetail,
		FLinearColor(0.35f, 0.345f, 0.34f),
		FLinearColor(0.50f, 0.495f, 0.485f),
		200.0f,
		BuildErr);
	UpgradeConcreteMaterialAsset(
		TEXT("/Game/Blender2UE/RoadKit/Meshes/M_Road_Bridge_Concrete.M_Road_Bridge_Concrete"),
		TexMicroDetail,
		FLinearColor(0.31f, 0.305f, 0.30f),
		FLinearColor(0.45f, 0.44f, 0.43f),
		0.0f,
		BuildErr);
	UpgradeConcreteMaterialAsset(
		TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes/M_Road_Curb_Concrete.M_Road_Curb_Concrete"),
		TexMicroDetail,
		FLinearColor(0.32f, 0.315f, 0.305f),
		FLinearColor(0.49f, 0.485f, 0.47f),
		100.0f,
		BuildErr);
	UpgradeConcreteMaterialAsset(
		TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes/M_Road_Sidewalk_Concrete.M_Road_Sidewalk_Concrete"),
		TexMicroDetail,
		FLinearColor(0.37f, 0.365f, 0.355f),
		FLinearColor(0.55f, 0.54f, 0.525f),
		60.0f,
		BuildErr);
	UpgradeConcreteMaterialAsset(
		TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes/M_Road_Guardrail_Concrete.M_Road_Guardrail_Concrete"),
		TexMicroDetail,
		FLinearColor(0.35f, 0.345f, 0.34f),
		FLinearColor(0.50f, 0.495f, 0.485f),
		200.0f,
		BuildErr);

	// 信号灯红/黄/绿与行人灯盘真自发光材质升级（含 PerInstanceCustomData 与 bUsedWithInstancedStaticMeshes=true）
	UpgradeAllTrafficSignalLensMaterials(BuildErr);

	const TCHAR* AllKitMeshDirs[] = {
		TEXT("/Game/Blender2UE/RoadKit/Meshes"),
		TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes"),
		TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes"),
		TEXT("/Game/Blender2UE/TrafficSignKit/Meshes"),
		TEXT("/Game/Blender2UE/TrafficLightKit/Meshes"),
		TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes"),
		TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes"),
		TEXT("/Game/Blender2UE/ParkAndWaterfrontKit/Meshes"),
		TEXT("/Game/Blender2UE/DioramaBoxKit/Meshes")
	};
	EnsureKitMaterialUsageFlagsAndSave(AllKitMeshDirs, Errors);

	UMaterial* MatAtlasMaster = BuildAtlasPerInstanceMasterMaterial(TexTurnArrow, BuildErr);
	if (!MatAtlasMaster)
	{
		UE_LOG(LogRoadProceduralGen, Error, TEXT("M_Atlas_PerInstance 生成失败: %s"), *BuildErr);
		return 1;
	}

	// 3. 构建 6 个图集材质实例
	auto* MICTurnArrow = CreateAtlasMIC(MatAtlasMaster, TEXT("MI_Road_TurnArrow_Atlas"), TexTurnArrow, 4.0f, 4.0f, 0.0f, 0.0f, BuildErr);
	auto* MICLaneNumber = CreateAtlasMIC(MatAtlasMaster, TEXT("MI_Road_LaneNumber_Atlas"), TexLaneNumber, 4.0f, 4.0f, 0.0f, 0.0f, BuildErr);
	auto* MICSpecialMarks = CreateAtlasMIC(MatAtlasMaster, TEXT("MI_Road_SpecialMarks_Atlas"), TexSpecialMarks, 2.0f, 2.0f, 0.0f, 0.0f, BuildErr);
	auto* MICOverheadSigns = CreateAtlasMIC(MatAtlasMaster, TEXT("MI_CN_OverheadLaneSigns_Atlas"), TexOverheadSigns, 4.0f, 4.0f, 1.0f, 0.1f, BuildErr);
	auto* MICVariableLED = CreateAtlasMIC(MatAtlasMaster, TEXT("MI_CN_VariableLaneLED_Atlas"), TexVariableLED, 4.0f, 2.0f, 1.0f, 2.2f, BuildErr);
	auto* MICSignalLens = CreateAtlasMIC(MatAtlasMaster, TEXT("MI_TL_Lens_Emissive"), TexSignalFaces, 4.0f, 4.0f, 1.0f, 3.5f, BuildErr);
	auto* MICTrafficSigns = CreateAtlasMIC(MatAtlasMaster, TEXT("MI_TrafficSigns_CN_Atlas"), TexTrafficSigns, 4.0f, 4.0f, 0.0f, 0.0f, BuildErr);

	if (!MICTurnArrow || !MICLaneNumber || !MICSpecialMarks || !MICOverheadSigns || !MICVariableLED || !MICSignalLens || !MICTrafficSigns)
	{
		UE_LOG(LogRoadProceduralGen, Error, TEXT("图集材质实例生成失败: %s"), *BuildErr);
		return 1;
	}

	// 4. 构建并填充默认 URoadProceduralStyleDataAsset (/Game/Blender2UE/RoadProcedural/DA_RoadProceduralStyle_CN)
	const FString DAPackagePath = FString::Printf(TEXT("%s/DA_RoadProceduralStyle_CN"), RoadProceduralBasePath);
	UPackage* DAPkg = CreatePackage(*DAPackagePath);
	DAPkg->FullyLoad();

	URoadProceduralStyleDataAsset* StyleDA = NewObject<URoadProceduralStyleDataAsset>(
		DAPkg,
		TEXT("DA_RoadProceduralStyle_CN"),
		RF_Public | RF_Standalone);

	// L1 路基与高架
	StyleDA->BaseMesh.AsphaltStrip_1m = SMAsphalt;
	StyleDA->BaseMesh.Curb_1m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_Curb_1m.SM_Road_Curb_1m"), Errors);
	StyleDA->BaseMesh.Sidewalk_1m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_Sidewalk_1m.SM_Road_Sidewalk_1m"), Errors);
	StyleDA->BaseMesh.CurbEndCap = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_CurbEndCap.SM_Road_CurbEndCap"), Errors);
	StyleDA->BaseMesh.SidewalkRamp_CurbCut = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes/SM_Road_SidewalkRamp_CurbCut.SM_Road_SidewalkRamp_CurbCut"), Errors);
	StyleDA->BaseMesh.ElevatedDeck_1m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_ElevatedDeck_1m.SM_Road_ElevatedDeck_1m"), Errors);
	StyleDA->BaseMesh.ElevatedGuardrail_1m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_ElevatedGuardrail_1m.SM_Road_ElevatedGuardrail_1m"), Errors);
	StyleDA->BaseMesh.ElevatedRampWall_1m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes/SM_Road_ElevatedRampWall_1m.SM_Road_ElevatedRampWall_1m"), Errors);
	StyleDA->BaseMesh.BridgePier = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_BridgePier.SM_Road_BridgePier"), Errors);
	StyleDA->BaseMesh.SteelBridgeTruss_10m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes/SM_Road_SteelBridgeTruss_10m.SM_Road_SteelBridgeTruss_10m"), Errors);
	StyleDA->BaseMesh.GoreIsland = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes/SM_Road_GoreIsland.SM_Road_GoreIsland"), Errors);
	StyleDA->BaseMesh.AsphaltMarkingMaterial = MatAsphaltParam;
	StyleDA->BaseMesh.IntersectionAsphaltMaterial = MatIntersection;

	// L3 路面离散标符
	StyleDA->SurfaceMarkings.TurnArrowQuad = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_TurnArrowQuad.SM_Road_TurnArrowQuad"), Errors);
	StyleDA->SurfaceMarkings.LaneNumberQuad = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_LaneNumberQuad.SM_Road_LaneNumberQuad"), Errors);
	StyleDA->SurfaceMarkings.CrosswalkBar = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_CrosswalkBar.SM_Road_CrosswalkBar"), Errors);
	StyleDA->SurfaceMarkings.WaitBoxDash_1m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes/SM_Road_WaitBoxDash_1m.SM_Road_WaitBoxDash_1m"), Errors);
	StyleDA->SurfaceMarkings.WaitBoxStopLine = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes/SM_Road_WaitBoxStopLine.SM_Road_WaitBoxStopLine"), Errors);
	StyleDA->SurfaceMarkings.BusLaneMarkQuad = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes/SM_Road_BusLaneMarkQuad.SM_Road_BusLaneMarkQuad"), Errors);
	StyleDA->SurfaceMarkings.VariableLaneSawtooth_1m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_VariableLaneSawtooth_1m.SM_CN_VariableLaneSawtooth_1m"), Errors);
	StyleDA->SurfaceMarkings.TurnArrowMaterial = MICTurnArrow;
	StyleDA->SurfaceMarkings.LaneNumberMaterial = MICLaneNumber;
	StyleDA->SurfaceMarkings.SpecialMarksMaterial = MICSpecialMarks;

	// L3 中国路口设施
	StyleDA->CNFacilities.MedianFence_2m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_MedianFence_2m.SM_CN_MedianFence_2m"), Errors);
	StyleDA->CNFacilities.MedianFence_EndCap = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_MedianFence_EndCap.SM_CN_MedianFence_EndCap"), Errors);
	StyleDA->CNFacilities.SidewalkFence_2m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_SidewalkFence_2m.SM_CN_SidewalkFence_2m"), Errors);
	StyleDA->CNFacilities.GantryPost_6m5 = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_GantryPost_6m5.SM_CN_GantryPost_6m5"), Errors);
	StyleDA->CNFacilities.GantryCrossbeam_3m5 = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_GantryCrossbeam_3m5.SM_CN_GantryCrossbeam_3m5"), Errors);
	StyleDA->CNFacilities.GantryBracket_EndCap = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_GantryBracket_EndCap.SM_CN_GantryBracket_EndCap"), Errors);
	StyleDA->CNFacilities.LaneSign_Static = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_LaneSign_Static.SM_CN_LaneSign_Static"), Errors);
	StyleDA->CNFacilities.LaneSign_VariableLED = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_LaneSign_VariableLED.SM_CN_LaneSign_VariableLED"), Errors);
	StyleDA->CNFacilities.Camera_Enforcement = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_Camera_Enforcement.SM_CN_Camera_Enforcement"), Errors);
	StyleDA->CNFacilities.Camera_StrobeLight = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_Camera_StrobeLight.SM_CN_Camera_StrobeLight"), Errors);
	StyleDA->CNFacilities.Camera_DomePTZ = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_Camera_DomePTZ.SM_CN_Camera_DomePTZ"), Errors);
	StyleDA->CNFacilities.SignalCantileverPole_6m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/SM_TL_CN_CantileverPole_6m.SM_TL_CN_CantileverPole_6m"), Errors);
	StyleDA->CNFacilities.SignalAuxPole_3m5 = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/SM_TL_CN_AuxPole_3m5.SM_TL_CN_AuxPole_3m5"), Errors);
	StyleDA->CNFacilities.SignalVehHead_Horiz3 = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/SM_TL_CN_Head_Horizontal3.SM_TL_CN_Head_Horizontal3"), Errors);
	StyleDA->CNFacilities.SignalVehHead_Vert3 = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/SM_TL_CN_Head_Vertical3.SM_TL_CN_Head_Vertical3"), Errors);
	StyleDA->CNFacilities.SignalCountdownBox = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/SM_TL_CN_CountdownBox.SM_TL_CN_CountdownBox"), Errors);
	StyleDA->CNFacilities.SignalPedHead_Vert2 = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/SM_TL_CN_PedestrianHead.SM_TL_CN_PedestrianHead"), Errors);
	StyleDA->CNFacilities.RoadsideSignPole_2m8 = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/TrafficSignKit/Meshes/SM_Sign_Pole_2m8.SM_Sign_Pole_2m8"), Errors);
	StyleDA->CNFacilities.RoadsideSignPlate_Circle = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/TrafficSignKit/Meshes/SM_Sign_Circle_60cm.SM_Sign_Circle_60cm"), Errors);
	StyleDA->CNFacilities.RoadsideSignPlate_Rect = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/TrafficSignKit/Meshes/SM_Sign_Rect_60x80.SM_Sign_Rect_60x80"), Errors);
	StyleDA->CNFacilities.OverheadLaneSignMaterial = MICOverheadSigns;
	StyleDA->CNFacilities.VariableLaneLEDMaterial = MICVariableLED;
	StyleDA->CNFacilities.SignalLensMaterial = MICSignalLens;
	StyleDA->CNFacilities.TrafficSignsCNMaterial = MICTrafficSigns;
	StyleDA->LayoutParams.bGlobalEnableMedianFence = true;

	// L4 沿路建筑与街景模组绑定
	StyleDA->RoadsideDistrict.Res_WallPlain_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Res_WallPlain_4m.SM_MBK_Res_WallPlain_4m"), Errors);
	StyleDA->RoadsideDistrict.Res_WallWindow_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Res_WallWindow_4m.SM_MBK_Res_WallWindow_4m"), Errors);
	StyleDA->RoadsideDistrict.Res_WallDoorPorch_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Res_WallDoorPorch_4m.SM_MBK_Res_WallDoorPorch_4m"), Errors);
	StyleDA->RoadsideDistrict.Res_WallGarage_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Res_WallGarage_4m.SM_MBK_Res_WallGarage_4m"), Errors);
	StyleDA->RoadsideDistrict.Res_CornerPillar_3m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Res_CornerPillar_3m.SM_MBK_Res_CornerPillar_3m"), Errors);
	StyleDA->RoadsideDistrict.Res_RoofGable_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Res_RoofGable_4m.SM_MBK_Res_RoofGable_4m"), Errors);
	StyleDA->RoadsideDistrict.Res_RoofHipCorner_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Res_RoofHipCorner_4m.SM_MBK_Res_RoofHipCorner_4m"), Errors);
	StyleDA->RoadsideDistrict.Res_FenceYard_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Res_FenceYard_4m.SM_MBK_Res_FenceYard_4m"), Errors);

	StyleDA->RoadsideDistrict.Com_Shopfront_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Com_Shopfront_4m.SM_MBK_Com_Shopfront_4m"), Errors);
	StyleDA->RoadsideDistrict.Com_ShopCorner_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Com_ShopCorner_4m.SM_MBK_Com_ShopCorner_4m"), Errors);
	StyleDA->RoadsideDistrict.Com_AwningStriped_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Com_AwningStriped_4m.SM_MBK_Com_AwningStriped_4m"), Errors);
	StyleDA->RoadsideDistrict.Com_UpperFloor_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Com_UpperFloor_4m.SM_MBK_Com_UpperFloor_4m"), Errors);
	StyleDA->RoadsideDistrict.Com_ParapetRoof_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Com_ParapetRoof_4m.SM_MBK_Com_ParapetRoof_4m"), Errors);
	StyleDA->RoadsideDistrict.Com_RoofHVAC = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Com_RoofHVAC.SM_MBK_Com_RoofHVAC"), Errors);
	StyleDA->RoadsideDistrict.Com_SignBlade = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Com_SignBlade.SM_MBK_Com_SignBlade"), Errors);
	StyleDA->RoadsideDistrict.Com_BalconyRail_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Com_BalconyRail_4m.SM_MBK_Com_BalconyRail_4m"), Errors);

	StyleDA->RoadsideDistrict.Ind_WallCorrugated_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Ind_WallCorrugated_4m.SM_MBK_Ind_WallCorrugated_4m"), Errors);
	StyleDA->RoadsideDistrict.Ind_LoadingBay_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Ind_LoadingBay_4m.SM_MBK_Ind_LoadingBay_4m"), Errors);
	StyleDA->RoadsideDistrict.Ind_SawtoothRoof_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Ind_SawtoothRoof_4m.SM_MBK_Ind_SawtoothRoof_4m"), Errors);
	StyleDA->RoadsideDistrict.Ind_StorageTank = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Ind_StorageTank.SM_MBK_Ind_StorageTank"), Errors);
	StyleDA->RoadsideDistrict.Ind_ShippingContainer_6m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ParkAndWaterfrontKit/Meshes/SM_Ind_ShippingContainer_6m.SM_Ind_ShippingContainer_6m"), Errors);

	StyleDA->RoadsideDistrict.Civic_ApartmentBlock_8x8 = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Civic_ApartmentBlock_8x8.SM_MBK_Civic_ApartmentBlock_8x8"), Errors);
	StyleDA->RoadsideDistrict.Civic_HospitalCanopy = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Civic_HospitalCanopy.SM_MBK_Civic_HospitalCanopy"), Errors);
	StyleDA->RoadsideDistrict.Civic_SchoolGate = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Civic_SchoolGate.SM_MBK_Civic_SchoolGate"), Errors);
	StyleDA->RoadsideDistrict.Park_Gazebo = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ParkAndWaterfrontKit/Meshes/SM_Park_Gazebo.SM_Park_Gazebo"), Errors);
	StyleDA->RoadsideDistrict.Park_Fountain = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ParkAndWaterfrontKit/Meshes/SM_Park_Fountain.SM_Park_Fountain"), Errors);
	StyleDA->RoadsideDistrict.Park_PicnicTable = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ParkAndWaterfrontKit/Meshes/SM_Park_PicnicTable.SM_Park_PicnicTable"), Errors);
	StyleDA->RoadsideDistrict.Plot_Grass_10x10 = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/DioramaBoxKit/Meshes/SM_Diorama_PlotGrass_10x10.SM_Diorama_PlotGrass_10x10"), Errors);
	StyleDA->RoadsideDistrict.Plot_Plaza_10x10 = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/DioramaBoxKit/Meshes/SM_Diorama_PlotPlaza_10x10.SM_Diorama_PlotPlaza_10x10"), Errors);

	StyleDA->RoadsideDistrict.Prop_StreetLamp_Single = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Prop_StreetLamp_Single.SM_Prop_StreetLamp_Single"), Errors);
	StyleDA->RoadsideDistrict.Prop_BusShelter = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Prop_BusShelter.SM_Prop_BusShelter"), Errors);
	StyleDA->RoadsideDistrict.Prop_Bench = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Prop_Bench.SM_Prop_Bench"), Errors);
	StyleDA->RoadsideDistrict.Prop_TrashBin = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Prop_TrashBin.SM_Prop_TrashBin"), Errors);
	StyleDA->RoadsideDistrict.Prop_FireHydrant = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Prop_FireHydrant.SM_Prop_FireHydrant"), Errors);
	StyleDA->RoadsideDistrict.Foliage_StreetTree_Round = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Foliage_StreetTree_Round.SM_Foliage_StreetTree_Round"), Errors);
	StyleDA->RoadsideDistrict.Foliage_PalmTree_WestCoast = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Foliage_PalmTree_WestCoast.SM_Foliage_PalmTree_WestCoast"), Errors);
	StyleDA->RoadsideDistrict.Foliage_Hedge_2m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Foliage_Hedge_2m.SM_Foliage_Hedge_2m"), Errors);
	StyleDA->RoadsideDistrict.Foliage_PlanterBush = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Foliage_PlanterBush.SM_Foliage_PlanterBush"), Errors);

	// 同步修复 SM_CN_LaneSign_Static / SM_CN_LaneSign_VariableLED 的 Slot 1 材质槽并消除断链编译告警
	if (UStaticMesh* StaticSignMesh = StyleDA->CNFacilities.LaneSign_Static.Get())
	{
		TArray<FStaticMaterial>& Mats = StaticSignMesh->GetStaticMaterials();
		if (Mats.IsValidIndex(1))
		{
			Mats[1].MaterialInterface = MICOverheadSigns;
			StaticSignMesh->PostEditChange();
			StaticSignMesh->MarkPackageDirty();
			SaveGeneratedPackage(StaticSignMesh, BuildErr);
		}
	}
	if (UStaticMesh* VarSignMesh = StyleDA->CNFacilities.LaneSign_VariableLED.Get())
	{
		TArray<FStaticMaterial>& Mats = VarSignMesh->GetStaticMaterials();
		if (Mats.IsValidIndex(1))
		{
			Mats[1].MaterialInterface = MICVariableLED;
			VarSignMesh->PostEditChange();
			VarSignMesh->MarkPackageDirty();
			SaveGeneratedPackage(VarSignMesh, BuildErr);
		}
	}
	if (UMaterial* BrokenSignMat = LoadObject<UMaterial>(nullptr, TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/M_CN_LaneSign_Atlas.M_CN_LaneSign_Atlas")))
	{
		ResetExistingMaterialGraph(BrokenSignMat);
		BrokenSignMat->bUsedWithInstancedStaticMeshes = true;
		auto* TexExpr = AddMatExpr<UMaterialExpressionTextureSampleParameter2D>(BrokenSignMat, -300, 0);
		TexExpr->ParameterName = TEXT("AtlasTexture");
		TexExpr->Texture = TexOverheadSigns;
		TexExpr->SamplerType = UMaterialExpressionTextureBase::GetSamplerTypeForTexture(TexOverheadSigns);
		BrokenSignMat->GetEditorOnlyData()->BaseColor.Connect(0, TexExpr);
		CompileAndSaveMaterial(BrokenSignMat, BuildErr);
	}
	if (UMaterial* BrokenVarMat = LoadObject<UMaterial>(nullptr, TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/M_CN_VariableLED_Atlas.M_CN_VariableLED_Atlas")))
	{
		ResetExistingMaterialGraph(BrokenVarMat);
		BrokenVarMat->bUsedWithInstancedStaticMeshes = true;
		auto* TexExpr = AddMatExpr<UMaterialExpressionTextureSampleParameter2D>(BrokenVarMat, -300, 0);
		TexExpr->ParameterName = TEXT("AtlasTexture");
		TexExpr->Texture = TexVariableLED;
		TexExpr->SamplerType = UMaterialExpressionTextureBase::GetSamplerTypeForTexture(TexVariableLED);
		BrokenVarMat->GetEditorOnlyData()->BaseColor.Connect(0, TexExpr);
		BrokenVarMat->GetEditorOnlyData()->EmissiveColor.Connect(0, TexExpr);
		CompileAndSaveMaterial(BrokenVarMat, BuildErr);
	}

	if (Errors.Num() > 0)
	{
		for (const FString& Err : Errors)
		{
			UE_LOG(LogRoadProceduralGen, Error, TEXT("%s"), *Err);
		}
		return 1;
	}

	StyleDA->PostEditChange();
	StyleDA->MarkPackageDirty();
	FAssetRegistryModule::AssetCreated(StyleDA);

	if (!SaveGeneratedPackage(StyleDA, BuildErr))
	{
		UE_LOG(LogRoadProceduralGen, Error, TEXT("DA_RoadProceduralStyle_CN 保存失败: %s"), *BuildErr);
		return 1;
	}

	if (!CreateOrUpdateGeneratorBlueprint(StyleDA, BuildErr))
	{
		UE_LOG(LogRoadProceduralGen, Error, TEXT("BP_RoadProceduralGenerator 生成失败: %s"), *BuildErr);
		return 1;
	}

	UE_LOG(LogRoadProceduralGen, Log,
		TEXT("=== Phase 0/资产修复完成：已校验厘米尺度 + 写实沥青/水泥/混凝土/信号灯材质 + 7图集MIC + DA_RoadProceduralStyle_CN + BP_RoadProceduralGenerator (bInvertV=%s) ==="),
		bInvertV ? TEXT("true") : TEXT("false"));
	return 0;
}

#else

int32 URoadProceduralAssetsBuilderCommandlet::Main(const FString& Params)
{
	return 1;
}

#endif // WITH_EDITOR
