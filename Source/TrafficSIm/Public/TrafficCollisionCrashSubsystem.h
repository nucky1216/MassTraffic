#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "TrafficCrashVehicleActor.h"
#include "TrafficCollisionCrashSubsystem.generated.h"

class UNiagaraSystem;
class USoundWave;
class UStaticMesh;

/**
 * 事故车辆物理破坏与碎玻璃/冒烟/撞击音效统一宿主子系统：
 * - 负责在路口发生碰撞时原地生成并托管 ATrafficCrashVehicleActor 及飞散碎片
 * - 同屏上限保护与一键仿真停机清理
 */
UCLASS()
class TRAFFICSIM_API UTrafficCollisionCrashSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;
	virtual bool IsTickable() const override { return !ActiveCrashActors.IsEmpty() || !ActiveDebrisActors.IsEmpty(); }

	/** 生成物理事故车（同一 EntityHandle 幂等，不会重复生成） */
	ATrafficCrashVehicleActor* SpawnCrashVehicle(const FTrafficCrashSpawnRequest& Request);

	/** 注册可脱落碎片与玻璃颗粒，超上限自动淘汰最旧件 */
	void RegisterDebrisActor(AActor* DebrisActor);

	/** 在撞击点触发碎玻璃飞溅特效及 3D 金属撞击音效 */
	void TriggerImpactFXAndAudio(
		const FVector& ImpactPointWorld,
		const FVector& ImpulseDirWorld,
		float ImpactSpeedCmPerSec,
		const FVector& BaseVelocity);

	/** 立即销毁全部物理事故车及飞散碎片（StopManagedSimulation / 重置时调用） */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|Collision")
	void ClearAllCrashActors();

	/** 同步当前关卡 DA_TrafficConfig 中的碰撞破坏严重程度配置 */
	void SetCrashSeverityConfig(const FTrafficCrashSeverityConfig& InConfig);

	/** 获取按预设解析并生效的碰撞破坏配置 */
	FTrafficCrashSeverityConfig GetEffectiveCrashSeverityConfig() const;

	/** 判断给定世界坐标是否满足近景相机距离门控，可派生 Chaos 物理破坏 Actor（远景返回 false，0 Chaos 开销） */
	bool ShouldSpawnCrashPhysicsAtLocation(const FVector& WorldLocation) const;

	/** 查询已托管物理事故车的当前实时世界位置（供调试标记/镜头追踪跟随） */
	bool GetCrashActorWorldLocation(FMassEntityHandle EntityHandle, FVector& OutLocation) const;

	int32 GetActiveCrashActorCount() const { return ActiveCrashActors.Num(); }
	int32 GetActiveDebrisActorCount() const { return ActiveDebrisActors.Num(); }

	UNiagaraSystem* GetHoodSmokeSystem();
	UNiagaraSystem* GetBrokenGlassSystem();

private:
	void EnsureSharedAssetsLoaded();
	void SpawnFallbackGlassShardBurst(
		const FVector& ImpactPointWorld,
		const FVector& ImpulseDirWorld,
		float ImpactSpeedCmPerSec,
		const FVector& BaseVelocity);

	UPROPERTY(Transient)
	TArray<TObjectPtr<ATrafficCrashVehicleActor>> ActiveCrashActors;

	UPROPERTY(Transient)
	TArray<TObjectPtr<AActor>> ActiveDebrisActors;

	UPROPERTY(Transient)
	TObjectPtr<UNiagaraSystem> HoodSmokeSystem = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UNiagaraSystem> BrokenGlassSystem = nullptr;

	UPROPERTY(Transient)
	TArray<TObjectPtr<USoundWave>> ImpactSoundWaves;

	UPROPERTY(Transient)
	TObjectPtr<UStaticMesh> FallbackShardCubeMesh = nullptr;

	TSet<uint64> SpawnedEntityKeys;
	TMap<uint64, TWeakObjectPtr<ATrafficCrashVehicleActor>> CrashActorByEntityKey;
	FTrafficCrashSeverityConfig ActiveCrashSeverityConfig;
	int32 AudioRoundRobinCursor = 0;
	bool bSharedAssetsScanned = false;
};
