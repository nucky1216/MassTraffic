#pragma once

#include "CoreMinimal.h"
#include "Commandlets/Commandlet.h"
#include "RoadProceduralAssetsBuilderCommandlet.generated.h"

/**
 * Phase 0 纯编辑器无头资产构建 Commandlet。
 * 用法: UnrealEditor-Cmd.exe <Project> -run=RoadProceduralAssetsBuilder -unattended -nop4
 * 职责:
 *   1. 检测 SM_Road_AsphaltStrip_1m 顶面真实 UV0.y 朝向；
 *   2. 构建并保存 UE 5.3 原生 SDF 母材质 M_Road_Asphalt_Param、M_Road_Intersection_Asphalt、M_Atlas_PerInstance；
 *   3. 构建并保存 6 个预绑定中国国标/道路图集的 UMaterialInstanceConstant；
 *   4. 构建并保存预填全部 /Game/Blender2UE/ 真实资产的 DA_RoadProceduralStyle_CN。
 */
UCLASS()
class URoadProceduralAssetsBuilderCommandlet : public UCommandlet
{
	GENERATED_BODY()

public:
	URoadProceduralAssetsBuilderCommandlet();
	virtual int32 Main(const FString& Params) override;
};
