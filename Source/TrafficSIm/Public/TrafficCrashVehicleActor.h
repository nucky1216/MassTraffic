#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "MassEntityTypes.h"
#include "TrafficCrashVehicleTypes.h"
#include "VehicleKinematicsFragment.h"
#include "TrafficCrashVehicleActor.generated.h"

class UBoxComponent;
class UMaterialInstanceDynamic;
class UNiagaraComponent;
class UPoseableMeshComponent;
class UStaticMeshComponent;
class UTrafficCollisionCrashSubsystem;

/**
 * 事故车生成请求数据包（碰撞瞬间从 Mass 实体提取状态无缝接管）
 */
struct TRAFFICSIM_API FTrafficCrashSpawnRequest
{
	FMassEntityHandle EntityHandle;
	FName VehicleId = NAME_None;
	FTransform WorldTransform = FTransform::Identity;
	FVector PreImpactVelocityCmPerSec = FVector::ZeroVector;
	FVector ImpactPointWorld = FVector::ZeroVector;
	FVector ImpactImpulseDirWorld = FVector::ForwardVector;
	float RelativeImpactSpeedCmPerSec = 600.0f;
	FVehicleCrashProfile CrashProfile;
	TObjectPtr<UStaticMesh> FallbackWheelMesh = nullptr;
	TArray<FVehicleWheelMount> WheelMounts;
	float BaseWheelRadiusCm = 33.0f;
	float BaseWheelWidthCm = 22.0f;
};

/**
 * 路口发生碰撞事故后接管实体视觉与 Chaos 物理破坏效果的独立 Actor：
 * - 双盒体刚体动力学（反弹、甩尾、侧翻与后续追尾碰撞）
 * - UPoseableMeshComponent 金属塑性凹陷与损伤材质联动
 * - 车门/车灯/车轮物理脱落飞散 + 碎玻璃飞溅 + 引擎盖冒烟 + 3D 撞击音效
 */
UCLASS()
class TRAFFICSIM_API ATrafficCrashVehicleActor : public AActor
{
	GENERATED_BODY()

public:
	ATrafficCrashVehicleActor();

	/** 按碰撞瞬间的实体位姿与动量初始化刚体、塑性骨架、损伤效应并施加初速度 */
	void InitializeFromCrashRequest(
		const FTrafficCrashSpawnRequest& Request,
		UTrafficCollisionCrashSubsystem* InCrashSubsystem);

	/** 对当前车体施加一次世界空间撞击（用于首撞与后续二次追尾/撞地连续凹陷） */
	void ApplyImpactDamage(
		const FVector& ImpactPointWorld,
		const FVector& ImpulseDirWorld,
		float ImpactSpeedCmPerSec,
		bool bAllowVisualAndAudioFX = true);

	/** 查询当前是否已存在发生塑性偏移的骨骼数量（用于测试与诊断） */
	int32 GetDeformedBoneCount() const;

	/** 查询当前可供变形的可塑性骨骼总数 */
	int32 GetTotalDeformableBoneCount() const { return DeformableBones.Num() + ExteriorDeformableBones.Num(); }

	/** 查询已触发脱落的独立部件数 */
	int32 GetDetachedPartCount() const { return DetachedPartIndices.Num(); }

	UBoxComponent* GetRootChassisBox() const { return RootChassisBox; }
	UPoseableMeshComponent* GetDeformableMesh() const { return DeformableMesh; }
	UPoseableMeshComponent* GetExteriorDeformableMesh() const { return ExteriorDeformableMesh; }
	UStaticMeshComponent* GetTransparentGlassComponent() const { return TransparentGlassComp; }
	FMassEntityHandle GetSourceEntityHandle() const { return SourceEntityHandle; }

protected:
	UFUNCTION()
	void HandleChassisHit(
		UPrimitiveComponent* HitComponent,
		AActor* OtherActor,
		UPrimitiveComponent* OtherComp,
		FVector NormalImpulse,
		const FHitResult& Hit);

private:
	void CacheDeformableBonesFromRefSkeleton(UPoseableMeshComponent* MeshComp, TArray<FVehicleDeformBoneState>& OutBones);
	void ApplyAccumulatedBoneTransforms(UPoseableMeshComponent* MeshComp, const TArray<FVehicleDeformBoneState>& Bones);
	void SetupDamageMIDsForMesh(UPoseableMeshComponent* MeshComp);
	void SpawnDetachedPartActor(int32 PartIdx, const FVector& ImpulseDirWorld, float ImpactSpeedCmPerSec);
	void ActivateHoodSmoke();

	UPROPERTY(VisibleAnywhere, Category = "Crash|Collision")
	TObjectPtr<UBoxComponent> RootChassisBox = nullptr;

	UPROPERTY(VisibleAnywhere, Category = "Crash|Collision")
	TObjectPtr<UBoxComponent> CabinCollisionBox = nullptr;

	UPROPERTY(VisibleAnywhere, Category = "Crash|Visual")
	TObjectPtr<UPoseableMeshComponent> DeformableMesh = nullptr;

	UPROPERTY(VisibleAnywhere, Category = "Crash|Visual")
	TObjectPtr<UPoseableMeshComponent> ExteriorDeformableMesh = nullptr;

	UPROPERTY(VisibleAnywhere, Category = "Crash|Visual")
	TObjectPtr<UStaticMeshComponent> FallbackStaticMeshComp = nullptr;

	UPROPERTY(VisibleAnywhere, Category = "Crash|Visual")
	TObjectPtr<UStaticMeshComponent> TransparentGlassComp = nullptr;

	UPROPERTY(VisibleAnywhere, Category = "Crash|FX")
	TObjectPtr<UNiagaraComponent> HoodSmokeComponent = nullptr;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UStaticMeshComponent>> FallbackWheelComponents;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UMaterialInstanceDynamic>> DamageMIDs;

	UPROPERTY(Transient)
	TObjectPtr<UTrafficCollisionCrashSubsystem> CrashSubsystem = nullptr;

	FMassEntityHandle SourceEntityHandle;
	FVehicleCrashProfile ActiveProfile;
	TArray<FVehicleDeformBoneState> DeformableBones;
	TArray<FVehicleDeformBoneState> ExteriorDeformableBones;
	TSet<int32> DetachedPartIndices;
	float AccumulatedDamageAlpha = 0.0f;
	double LastHitProcessTime = -10.0;
	bool bHoodSmokeActivated = false;
	uint32 DeterministicSeed = 1337u;
};
