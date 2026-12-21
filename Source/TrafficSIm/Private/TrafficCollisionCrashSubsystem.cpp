#include "TrafficCollisionCrashSubsystem.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/CollisionProfile.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Kismet/GameplayStatics.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "NiagaraFunctionLibrary.h"
#include "NiagaraSystem.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Sound/SoundWave.h"
#include "TrafficSimSubsystem.h"

static TAutoConsoleVariable<int32> CVarTrafficCrashPhysicsEnable(
	TEXT("TrafficSim.CrashPhysics.Enable"),
	1,
	TEXT("Enable CitySample-style Chaos physics crash actors, bone deformation, detachable parts and FX (1=Enabled, 0=Disabled)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarTrafficCrashMaxActiveActors(
	TEXT("TrafficSim.CrashPhysics.MaxActiveCrashActors"),
	16,
	TEXT("Maximum simultaneous active physical crash vehicle actors in world."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarTrafficCrashMaxActiveDebris(
	TEXT("TrafficSim.CrashPhysics.MaxActiveDebris"),
	48,
	TEXT("Maximum simultaneous detached vehicle debris and shard actors in world."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarTrafficCrashDeformScale(
	TEXT("TrafficSim.CrashPhysics.DeformScale"),
	1.0f,
	TEXT("Multiplier applied to skeletal plastic crumple deformation upon vehicle impacts."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarTrafficCrashAudioEnable(
	TEXT("TrafficSim.CrashPhysics.EnableAudio"),
	1,
	TEXT("Enable 3D metal impact SoundWaves on vehicle crashes (1=Enabled, 0=Disabled)."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarTrafficCrashMaxCameraDistanceCm(
	TEXT("TrafficSim.CrashPhysics.MaxCameraDistanceCm"),
	-1.0f,
	TEXT("近景物理破坏表现最大相机距离覆盖 (cm): <0 跟随 DA_TrafficConfig, 0 不限距离, >0 指定最大触发距离"),
	ECVF_Default);

void UTrafficCollisionCrashSubsystem::SetCrashSeverityConfig(const FTrafficCrashSeverityConfig& InConfig)
{
	ActiveCrashSeverityConfig = InConfig;
}

FTrafficCrashSeverityConfig UTrafficCollisionCrashSubsystem::GetEffectiveCrashSeverityConfig() const
{
	return FTrafficCrashSeverityConfig::ResolvePreset(ActiveCrashSeverityConfig);
}

bool UTrafficCollisionCrashSubsystem::ShouldSpawnCrashPhysicsAtLocation(const FVector& WorldLocation) const
{
	if (CVarTrafficCrashPhysicsEnable.GetValueOnGameThread() == 0)
	{
		return false;
	}

	const FTrafficCrashSeverityConfig EffectiveCfg = GetEffectiveCrashSeverityConfig();
	const float CVarOverrideDist = CVarTrafficCrashMaxCameraDistanceCm.GetValueOnGameThread();
	float MaxDistCm = 0.0f;
	if (CVarOverrideDist > 0.0f)
	{
		MaxDistCm = CVarOverrideDist;
	}
	else if (FMath::IsNearlyZero(CVarOverrideDist))
	{
		return true;
	}
	else if (EffectiveCfg.bGateCrashPhysicsByCameraDistance)
	{
		MaxDistCm = FMath::Max(0.0f, EffectiveCfg.CrashPhysicsMaxCameraDistanceCm);
	}

	if (MaxDistCm <= KINDA_SMALL_NUMBER)
	{
		return true;
	}

	UWorld* World = GetWorld();
	if (!World)
	{
		return true;
	}

	// 读取主视口玩家相机坐标；无头自动化测试世界无 PlayerController 时默认放行
	APlayerController* PC = World->GetFirstPlayerController();
	if (!PC || !PC->PlayerCameraManager)
	{
		return true;
	}

	const FVector CameraLoc = PC->PlayerCameraManager->GetCameraLocation();
	const double DistSq = FVector::DistSquared(CameraLoc, WorldLocation);
	return DistSq <= static_cast<double>(MaxDistCm) * static_cast<double>(MaxDistCm);
}

bool UTrafficCollisionCrashSubsystem::GetCrashActorWorldLocation(
	const FMassEntityHandle EntityHandle,
	FVector& OutLocation) const
{
	const uint64 EntityKey = (static_cast<uint64>(static_cast<uint32>(EntityHandle.Index)) << 32)
		| static_cast<uint64>(static_cast<uint32>(EntityHandle.SerialNumber));
	if (const TWeakObjectPtr<ATrafficCrashVehicleActor>* Found = CrashActorByEntityKey.Find(EntityKey))
	{
		if (ATrafficCrashVehicleActor* CrashActor = Found->Get())
		{
			OutLocation = CrashActor->GetActorLocation();
			return true;
		}
	}
	return false;
}

void UTrafficCollisionCrashSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
}

void UTrafficCollisionCrashSubsystem::Deinitialize()
{
	ClearAllCrashActors();
	Super::Deinitialize();
}

TStatId UTrafficCollisionCrashSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UTrafficCollisionCrashSubsystem, STATGROUP_Tickables);
}

void UTrafficCollisionCrashSubsystem::Tick(const float DeltaTime)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UTrafficCollisionCrashSubsystem_Tick);

	for (int32 i = ActiveCrashActors.Num() - 1; i >= 0; --i)
	{
		if (!IsValid(ActiveCrashActors[i]))
		{
			ActiveCrashActors.RemoveAtSwap(i);
		}
	}

	for (int32 i = ActiveDebrisActors.Num() - 1; i >= 0; --i)
	{
		if (!IsValid(ActiveDebrisActors[i]))
		{
			ActiveDebrisActors.RemoveAtSwap(i);
		}
	}
}

void UTrafficCollisionCrashSubsystem::EnsureSharedAssetsLoaded()
{
	if (bSharedAssetsScanned)
	{
		return;
	}
	bSharedAssetsScanned = true;

	HoodSmokeSystem = LoadObject<UNiagaraSystem>(nullptr, TEXT("/Game/Effect/Niagara/Pyro/NS_CarHood_Smoke.NS_CarHood_Smoke"));
	BrokenGlassSystem = LoadObject<UNiagaraSystem>(nullptr, TEXT("/Game/Effect/Vehicle/Niagara/BrokenGlass.BrokenGlass"));
	FallbackShardCubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));

	const TCHAR* SoundPaths[] = {
		TEXT("/Game/Audio/SoundWaves/Vehicle/Impacts/VehToVeh/Metal_Body/sfx_Veh_Impact_Body_nl_01.sfx_Veh_Impact_Body_nl_01"),
		TEXT("/Game/Audio/SoundWaves/Vehicle/Impacts/VehToVeh/Metal_Body/sfx_Veh_Impact_Body_nl_03.sfx_Veh_Impact_Body_nl_03"),
		TEXT("/Game/Audio/SoundWaves/Vehicle/Impacts/VehToVeh/Metal_Body/sfx_Veh_Impact_Body_nl_05.sfx_Veh_Impact_Body_nl_05"),
		TEXT("/Game/Audio/SoundWaves/Vehicle/Impacts/VehToVeh/Metal_Body/sfx_Veh_Impact_Body_nl_08.sfx_Veh_Impact_Body_nl_08"),
		TEXT("/Game/Audio/SoundWaves/Vehicle/Impacts/VehToVeh/Metal_Med/sfx_Veh_Impact_Med_nl_01.sfx_Veh_Impact_Med_nl_01"),
		TEXT("/Game/Audio/SoundWaves/Vehicle/Impacts/VehToVeh/Metal_Med/sfx_Veh_Impact_Med_nl_03.sfx_Veh_Impact_Med_nl_03"),
	};

	for (const TCHAR* Path : SoundPaths)
	{
		if (USoundWave* Wave = LoadObject<USoundWave>(nullptr, Path))
		{
			ImpactSoundWaves.Add(Wave);
		}
	}
}

UNiagaraSystem* UTrafficCollisionCrashSubsystem::GetHoodSmokeSystem()
{
	EnsureSharedAssetsLoaded();
	return HoodSmokeSystem;
}

UNiagaraSystem* UTrafficCollisionCrashSubsystem::GetBrokenGlassSystem()
{
	EnsureSharedAssetsLoaded();
	return BrokenGlassSystem;
}

ATrafficCrashVehicleActor* UTrafficCollisionCrashSubsystem::SpawnCrashVehicle(const FTrafficCrashSpawnRequest& Request)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UTrafficCollisionCrashSubsystem_SpawnCrashVehicle);

	if (CVarTrafficCrashPhysicsEnable.GetValueOnGameThread() == 0)
	{
		return nullptr;
	}

	UWorld* World = GetWorld();
	if (!World)
	{
		return nullptr;
	}

	const uint64 EntityKey = (static_cast<uint64>(static_cast<uint32>(Request.EntityHandle.Index)) << 32)
		| static_cast<uint64>(static_cast<uint32>(Request.EntityHandle.SerialNumber));
	if (SpawnedEntityKeys.Contains(EntityKey))
	{
		return nullptr;
	}

	EnsureSharedAssetsLoaded();

	const int32 MaxCrash = FMath::Max(1, CVarTrafficCrashMaxActiveActors.GetValueOnGameThread());
	while (ActiveCrashActors.Num() >= MaxCrash)
	{
		if (ATrafficCrashVehicleActor* Oldest = ActiveCrashActors[0])
		{
			if (IsValid(Oldest))
			{
				Oldest->Destroy();
			}
		}
		ActiveCrashActors.RemoveAt(0);
	}

	FActorSpawnParameters SpawnParams;
	SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	ATrafficCrashVehicleActor* CrashActor = World->SpawnActor<ATrafficCrashVehicleActor>(
		ATrafficCrashVehicleActor::StaticClass(),
		Request.WorldTransform,
		SpawnParams);
	if (!CrashActor)
	{
		return nullptr;
	}

	SpawnedEntityKeys.Add(EntityKey);
	ActiveCrashActors.Add(CrashActor);
	CrashActorByEntityKey.Add(EntityKey, CrashActor);
	CrashActor->InitializeFromCrashRequest(Request, this);
	return CrashActor;
}

void UTrafficCollisionCrashSubsystem::RegisterDebrisActor(AActor* DebrisActor)
{
	if (!IsValid(DebrisActor))
	{
		return;
	}

	const int32 MaxDebris = FMath::Max(4, CVarTrafficCrashMaxActiveDebris.GetValueOnGameThread());
	while (ActiveDebrisActors.Num() >= MaxDebris)
	{
		if (AActor* Oldest = ActiveDebrisActors[0])
		{
			if (IsValid(Oldest))
			{
				Oldest->Destroy();
			}
		}
		ActiveDebrisActors.RemoveAt(0);
	}
	ActiveDebrisActors.Add(DebrisActor);
}

void UTrafficCollisionCrashSubsystem::TriggerImpactFXAndAudio(
	const FVector& ImpactPointWorld,
	const FVector& ImpulseDirWorld,
	const float ImpactSpeedCmPerSec,
	const FVector& BaseVelocity)
{
	UWorld* World = GetWorld();
	if (!World || !World->IsGameWorld())
	{
		return;
	}

	EnsureSharedAssetsLoaded();

	const FTrafficCrashSeverityConfig EffectiveCfg = GetEffectiveCrashSeverityConfig();
	const float ImpactSpeedKmh = ImpactSpeedCmPerSec * 0.036f;

	// 1. 尝试生成 CitySample 碎玻璃 Niagara 粒子
	if (EffectiveCfg.bEnableGlassShards && ImpactSpeedKmh >= EffectiveCfg.MinGlassShardSpeedKmh)
	{
		if (IsValid(BrokenGlassSystem))
		{
			UNiagaraFunctionLibrary::SpawnSystemAtLocation(
				World,
				BrokenGlassSystem,
				ImpactPointWorld,
				ImpulseDirWorld.Rotation(),
				FVector::OneVector,
				true,
				true,
				ENCPoolMethod::AutoRelease);
		}

		// 2. 3/4 俯视视角清晰可见的物理玻璃碎片飞溅（与 Niagara 互补兜底）
		SpawnFallbackGlassShardBurst(ImpactPointWorld, ImpulseDirWorld, ImpactSpeedCmPerSec, BaseVelocity);
	}

	// 3. 3D 金属撞击音效
	if (EffectiveCfg.bEnableImpactAudio && CVarTrafficCrashAudioEnable.GetValueOnGameThread() != 0 && !ImpactSoundWaves.IsEmpty())
	{
		USoundWave* ChosenWave = ImpactSoundWaves[AudioRoundRobinCursor % ImpactSoundWaves.Num()];
		++AudioRoundRobinCursor;
		if (IsValid(ChosenWave))
		{
			const float Vol = FMath::Clamp(ImpactSpeedCmPerSec / 900.0f, 0.25f, 1.15f);
			UGameplayStatics::PlaySoundAtLocation(World, ChosenWave, ImpactPointWorld, Vol, 1.0f);
		}
	}
}

void UTrafficCollisionCrashSubsystem::SpawnFallbackGlassShardBurst(
	const FVector& ImpactPointWorld,
	const FVector& ImpulseDirWorld,
	const float ImpactSpeedCmPerSec,
	const FVector& BaseVelocity)
{
	UWorld* World = GetWorld();
	if (!World || !IsValid(FallbackShardCubeMesh))
	{
		return;
	}

	const int32 ShardCount = FMath::Clamp(FMath::RoundToInt(ImpactSpeedCmPerSec / 200.0f), 4, 8);
	const FVector SafeImpulse = ImpulseDirWorld.GetSafeNormal(UE_SMALL_NUMBER, FVector::ForwardVector);
	FRandomStream Rng(FMath::RoundToInt(ImpactPointWorld.X + ImpactPointWorld.Y) ^ (ShardCount * 7919));

	for (int32 i = 0; i < ShardCount; ++i)
	{
		const FVector SpawnLoc = ImpactPointWorld + FVector(
			Rng.FRandRange(-45.0f, 45.0f),
			Rng.FRandRange(-45.0f, 45.0f),
			Rng.FRandRange(20.0f, 75.0f));
		const FRotator SpawnRot(
			Rng.FRandRange(-45.0f, 45.0f),
			Rng.FRandRange(-180.0f, 180.0f),
			Rng.FRandRange(-45.0f, 45.0f));

		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		AStaticMeshActor* Shard = World->SpawnActor<AStaticMeshActor>(AStaticMeshActor::StaticClass(), SpawnLoc, SpawnRot, Params);
		if (!Shard)
		{
			continue;
		}

		UStaticMeshComponent* SM = Shard->GetStaticMeshComponent();
		Shard->SetMobility(EComponentMobility::Movable);
		SM->SetStaticMesh(FallbackShardCubeMesh);
		SM->SetWorldScale3D(FVector(Rng.FRandRange(0.08f, 0.16f), Rng.FRandRange(0.06f, 0.14f), 0.015f));
		SM->SetCollisionProfileName(UCollisionProfile::PhysicsActor_ProfileName);
		SM->SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);
		SM->SetCollisionResponseToChannel(ECC_Vehicle, ECR_Ignore);
		SM->SetSimulatePhysics(true);
		SM->SetMassOverrideInKg(NAME_None, 0.6f, true);

		const FVector LaunchVel = BaseVelocity * 0.25f
			+ SafeImpulse * Rng.FRandRange(120.0f, 380.0f)
			+ FVector(Rng.FRandRange(-240.0f, 240.0f), Rng.FRandRange(-240.0f, 240.0f), Rng.FRandRange(180.0f, 460.0f));
		SM->SetPhysicsLinearVelocity(LaunchVel);
		SM->SetPhysicsAngularVelocityInRadians(FVector(
			Rng.FRandRange(-18.0f, 18.0f),
			Rng.FRandRange(-18.0f, 18.0f),
			Rng.FRandRange(-18.0f, 18.0f)));

		RegisterDebrisActor(Shard);
	}
}

void UTrafficCollisionCrashSubsystem::ClearAllCrashActors()
{
	for (ATrafficCrashVehicleActor* CrashActor : ActiveCrashActors)
	{
		if (IsValid(CrashActor))
		{
			CrashActor->Destroy();
		}
	}
	ActiveCrashActors.Reset();

	for (AActor* Debris : ActiveDebrisActors)
	{
		if (IsValid(Debris))
		{
			Debris->Destroy();
		}
	}
	ActiveDebrisActors.Reset();
	SpawnedEntityKeys.Reset();
	CrashActorByEntityKey.Reset();
}
