// Copyright Epic Games, Inc. All Rights Reserved.

#include "TrafficLevelVehicleLayoutAsset.h"

namespace
{
	FName ApplyGatePrefix(const FName BaseId, const FString& Prefix)
	{
		if (BaseId == NAME_None || Prefix.IsEmpty())
		{
			return BaseId;
		}
		return FName(*(Prefix + BaseId.ToString()));
	}

	FName ApplyRemap(const FName GateId, const TMap<FName, FName>* Remap)
	{
		if (Remap)
		{
			if (const FName* Mapped = Remap->Find(GateId))
			{
				return *Mapped;
			}
		}
		return GateId;
	}
}

void UTrafficLevelVehicleLayoutAsset::BuildDemandSchedule(FTrafficDemandSchedule& OutSchedule) const
{
	BuildDemandScheduleTransformed(OutSchedule, FTransform::Identity, FString(), nullptr);
}

void UTrafficLevelVehicleLayoutAsset::BuildDemandScheduleTransformed(
	FTrafficDemandSchedule& OutSchedule,
	const FTransform& WorldPlacementTransform,
	const FString& GateIdPrefix,
	const TMap<FName, FName>* OptionalSeamTargetRemap) const
{
	OutSchedule = FTrafficDemandSchedule();
	OutSchedule.RandomSeed = RandomSeed;
	OutSchedule.bEnableDeterministicSupplementFlow = bEnableDeterministicSupplementFlow;
	OutSchedule.SupplementSpawnIntervalSeconds = SupplementSpawnIntervalSeconds;
	OutSchedule.DetourPenaltyPerVehicle = DetourPenaltyPerVehicle;
	OutSchedule.bPreferExplicitPlacedVehicles = true;
	OutSchedule.bIncludeWavesAfterExplicitVehicles = !AdditionalWaves.IsEmpty();

	AppendIntoDemandSchedule(OutSchedule, WorldPlacementTransform, GateIdPrefix, OptionalSeamTargetRemap);
}

void UTrafficLevelVehicleLayoutAsset::AppendIntoDemandSchedule(
	FTrafficDemandSchedule& InOutSchedule,
	const FTransform& WorldPlacementTransform,
	const FString& GateIdPrefix,
	const TMap<FName, FName>* OptionalSeamTargetRemap) const
{
	const FTransform RelativeToNewWorld = BlockOriginTransform.Inverse() * WorldPlacementTransform;
	const bool bTransformPoints = !RelativeToNewWorld.Equals(FTransform::Identity, 1e-3);

	for (const FTrafficGateDefinition& Gate : Gates)
	{
		const FName PrefixedId = ApplyGatePrefix(Gate.GateId, GateIdPrefix);
		// 若该 Gate 已被接缝重映射吸收为内部通道，则不再作为外围终点加入
		if (OptionalSeamTargetRemap && OptionalSeamTargetRemap->Contains(PrefixedId))
		{
			continue;
		}

		FTrafficGateDefinition TransformedGate = Gate;
		TransformedGate.GateId = PrefixedId;
		if (!GateIdPrefix.IsEmpty() && !TransformedGate.ShortCode.IsEmpty())
		{
			TransformedGate.ShortCode = GateIdPrefix + TransformedGate.ShortCode;
		}
		if (bTransformPoints)
		{
			TransformedGate.WorldAnchorLocation = RelativeToNewWorld.TransformPosition(Gate.WorldAnchorLocation);
		}
		if (!Gate.SupplementFlow.TargetGateWeights.IsEmpty())
		{
			TMap<FName, float> RemappedWeights;
			for (const TPair<FName, float>& WPair : Gate.SupplementFlow.TargetGateWeights)
			{
				if (WPair.Key == NAME_None || WPair.Value <= 0.0f)
				{
					continue;
				}
				const FName MappedTarget = ApplyRemap(ApplyGatePrefix(WPair.Key, GateIdPrefix), OptionalSeamTargetRemap);
				if (MappedTarget != NAME_None && MappedTarget != PrefixedId)
				{
					RemappedWeights.FindOrAdd(MappedTarget) += WPair.Value;
				}
			}
			TransformedGate.SupplementFlow.TargetGateWeights = MoveTemp(RemappedWeights);
		}
		InOutSchedule.Gates.Add(MoveTemp(TransformedGate));
	}

	for (const FTrafficPlacedVehicleSpec& Spec : ExplicitPlacedVehicles)
	{
		FTrafficPlacedVehicleSpec TransformedSpec = Spec;
		TransformedSpec.OriginGateId = ApplyGatePrefix(Spec.OriginGateId, GateIdPrefix);
		TransformedSpec.TargetGateId = ApplyRemap(ApplyGatePrefix(Spec.TargetGateId, GateIdPrefix), OptionalSeamTargetRemap);
		if (bTransformPoints)
		{
			TransformedSpec.AuthoredWorldLocation = RelativeToNewWorld.TransformPosition(Spec.AuthoredWorldLocation);
			TransformedSpec.AuthoredWorldRotation = RelativeToNewWorld.TransformRotation(Spec.AuthoredWorldRotation.Quaternion()).Rotator();
		}
		if (TransformedSpec.bIsPlayerHeroVehicle)
		{
			InOutSchedule.HeroVehicle.bEnabled = true;
			InOutSchedule.HeroVehicle.OriginGateId = TransformedSpec.OriginGateId;
			InOutSchedule.HeroVehicle.TargetGateId = TransformedSpec.TargetGateId;
			InOutSchedule.HeroVehicle.VehicleTypeIndex = TransformedSpec.VehicleTypeIndex;
			InOutSchedule.HeroVehicle.HeroPaintFraction = TransformedSpec.PaintRandomFraction;
			InOutSchedule.HeroVehicle.ScheduledSpawnTime = 0.0f;
		}
		InOutSchedule.ExplicitPlacedVehicles.Add(MoveTemp(TransformedSpec));
	}

	for (const FTrafficODWaveEntry& Wave : AdditionalWaves)
	{
		FTrafficODWaveEntry TransformedWave = Wave;
		TransformedWave.OriginGateId = ApplyGatePrefix(Wave.OriginGateId, GateIdPrefix);
		TransformedWave.TargetGateId = ApplyRemap(ApplyGatePrefix(Wave.TargetGateId, GateIdPrefix), OptionalSeamTargetRemap);
		InOutSchedule.Waves.Add(MoveTemp(TransformedWave));
	}
}
