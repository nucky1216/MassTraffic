#include "RoadProceduralGen/RoadMarkingCPDDriver.h"

#include "Components/PrimitiveComponent.h"
#include "Engine/StaticMesh.h"
#include "StaticMeshResources.h"

#if WITH_EDITOR
#include "MeshDescription.h"
#include "StaticMeshAttributes.h"
#endif

bool FRoadMarkingCPDDriver::DetectAsphaltStripInvertV(const UStaticMesh* AsphaltMesh)
{
	if (!AsphaltMesh)
	{
		return false;
	}

#if WITH_EDITOR
	if (const FMeshDescription* MeshDesc = AsphaltMesh->GetMeshDescription(0))
	{
		FStaticMeshConstAttributes Attributes(*MeshDesc);
		const TVertexAttributesConstRef<FVector3f> VertexPositions = Attributes.GetVertexPositions();
		const TVertexInstanceAttributesConstRef<FVector2f> VertexUVs = Attributes.GetVertexInstanceUVs();

		float MinY = MAX_flt, MaxY = -MAX_flt;
		float MinZ = MAX_flt, MaxZ = -MAX_flt;
		for (const FVertexID VertID : MeshDesc->Vertices().GetElementIDs())
		{
			const FVector3f& Pos = VertexPositions[VertID];
			MinY = FMath::Min(MinY, Pos.Y);
			MaxY = FMath::Max(MaxY, Pos.Y);
			MinZ = FMath::Min(MinZ, Pos.Z);
			MaxZ = FMath::Max(MaxZ, Pos.Z);
		}

		const float SpanY = FMath::Max(0.0f, MaxY - MinY);
		const float SpanZ = FMath::Max(0.0f, MaxZ - MinZ);
		const float TopZThresh = MaxZ - FMath::Max(0.005f, SpanZ * 0.1f);
		const float MidY = 0.5f * (MinY + MaxY);
		const float ThreshY = FMath::Max(0.02f, SpanY * 0.2f);
		const float ThreshX = ThreshY;

		double AccumVPosY = 0.0, AccumVNegY = 0.0;
		double AccumUPosX = 0.0, AccumUNegX = 0.0;
		int32 CntPosY = 0, CntNegY = 0, CntPosX = 0, CntNegX = 0;

		for (const FVertexInstanceID InstID : MeshDesc->VertexInstances().GetElementIDs())
		{
			const FVertexID VertID = MeshDesc->GetVertexInstanceVertex(InstID);
			const FVector3f Pos = VertexPositions[VertID];
			if (Pos.Z < TopZThresh)
			{
				continue;
			}

			const FVector2f UV = VertexUVs.Get(InstID, 0);
			if (Pos.Y > MidY + ThreshY) { AccumVPosY += UV.Y; ++CntPosY; }
			else if (Pos.Y < MidY - ThreshY) { AccumVNegY += UV.Y; ++CntNegY; }

			if (Pos.X > ThreshX) { AccumUPosX += UV.X; ++CntPosX; }
			else if (Pos.X < -ThreshX) { AccumUNegX += UV.X; ++CntNegX; }
		}

		if (CntPosY > 0 && CntNegY > 0)
		{
			const double AvgVPosY = AccumVPosY / static_cast<double>(CntPosY);
			const double AvgVNegY = AccumVNegY / static_cast<double>(CntNegY);
			const double AvgUPosX = CntPosX > 0 ? (AccumUPosX / static_cast<double>(CntPosX)) : 0.0;
			const double AvgUNegX = CntNegX > 0 ? (AccumUNegX / static_cast<double>(CntNegX)) : 0.0;
			const bool bInvertV = AvgVPosY > AvgVNegY;

			UE_LOG(LogRoadProceduralGen, Log,
				TEXT("[MeshDescription] %s 顶面实测(SpanY=%.2f): AvgU(+X)=%.4f AvgU(-X)=%.4f | AvgV(+Y/Right)=%.4f AvgV(-Y/Left)=%.4f -> InvertV=%s"),
				*AsphaltMesh->GetName(),
				SpanY, AvgUPosX, AvgUNegX, AvgVPosY, AvgVNegY,
				bInvertV ? TEXT("true") : TEXT("false"));

			return bInvertV;
		}
	}
#endif // WITH_EDITOR

	if (!AsphaltMesh->GetRenderData() || AsphaltMesh->GetRenderData()->LODResources.Num() == 0)
	{
		return false;
	}

	const FStaticMeshLODResources& LOD = AsphaltMesh->GetRenderData()->LODResources[0];
	const int32 NumVerts = LOD.VertexBuffers.PositionVertexBuffer.GetNumVertices();
	if (NumVerts == 0 || LOD.VertexBuffers.StaticMeshVertexBuffer.GetNumTexCoords() == 0)
	{
		return false;
	}

	float MinY = MAX_flt, MaxY = -MAX_flt;
	float MinZ = MAX_flt, MaxZ = -MAX_flt;
	for (int32 i = 0; i < NumVerts; ++i)
	{
		const FVector3f& Pos = LOD.VertexBuffers.PositionVertexBuffer.VertexPosition(i);
		MinY = FMath::Min(MinY, Pos.Y);
		MaxY = FMath::Max(MaxY, Pos.Y);
		MinZ = FMath::Min(MinZ, Pos.Z);
		MaxZ = FMath::Max(MaxZ, Pos.Z);
	}

	const float SpanY = FMath::Max(0.0f, MaxY - MinY);
	const float SpanZ = FMath::Max(0.0f, MaxZ - MinZ);
	const float TopZThresh = MaxZ - FMath::Max(0.005f, SpanZ * 0.1f);
	const float MidY = 0.5f * (MinY + MaxY);
	const float ThreshY = FMath::Max(0.02f, SpanY * 0.2f);

	double AccumVPosY = 0.0, AccumVNegY = 0.0;
	int32 CntPosY = 0, CntNegY = 0;
	for (int32 i = 0; i < NumVerts; ++i)
	{
		const FVector3f Pos = LOD.VertexBuffers.PositionVertexBuffer.VertexPosition(i);
		if (Pos.Z >= TopZThresh)
		{
			const FVector2f UV = LOD.VertexBuffers.StaticMeshVertexBuffer.GetVertexUV(i, 0);
			if (Pos.Y > MidY + ThreshY) { AccumVPosY += UV.Y; ++CntPosY; }
			else if (Pos.Y < MidY - ThreshY) { AccumVNegY += UV.Y; ++CntNegY; }
		}
	}

	if (CntPosY == 0 || CntNegY == 0)
	{
		return false;
	}

	const double AvgVPosY = AccumVPosY / static_cast<double>(CntPosY);
	const double AvgVNegY = AccumVNegY / static_cast<double>(CntNegY);
	const bool bInvertV = AvgVPosY > AvgVNegY;
	UE_LOG(LogRoadProceduralGen, Log,
		TEXT("[RenderData] %s 顶面实测 AvgV(+Y)=%.4f AvgV(-Y)=%.4f -> InvertV=%s"),
		*AsphaltMesh->GetName(), AvgVPosY, AvgVNegY, bInvertV ? TEXT("true") : TEXT("false"));

	return bInvertV;
}

void FRoadMarkingCPDDriver::ComputeSegmentCPD(
	const FRoadSegmentTopology& Segment,
	const int32 SpecialBusLaneBits,
	const int32 VariableLaneBits,
	const float DraftHighlightAlpha,
	const float WaitHeatmapIntensity,
	FRoadMarkingCPDValues& OutCPD)
{
	int32 TrafficLaneCount = 0;
	float StartStopMinV = 2.0f;
	float StartStopMaxV = -1.0f;
	float EndStopMinV = 2.0f;
	float EndStopMaxV = -1.0f;

	for (const FRoadLaneSlotProjection& Proj : Segment.LaneProjections)
	{
		if (Proj.Direction == EZoneLaneDirection::None)
		{
			continue;
		}
		++TrafficLaneCount;

		if (Proj.Direction == EZoneLaneDirection::Backward)
		{
			StartStopMinV = FMath::Min(StartStopMinV, Proj.VMin);
			StartStopMaxV = FMath::Max(StartStopMaxV, Proj.VMax);
		}
		else if (Proj.Direction == EZoneLaneDirection::Forward)
		{
			EndStopMinV = FMath::Min(EndStopMinV, Proj.VMin);
			EndStopMaxV = FMath::Max(EndStopMaxV, Proj.VMax);
		}
	}

	const bool bHasStartStop = (Segment.StartPolygonSnapIdx != INDEX_NONE) && (StartStopMaxV >= StartStopMinV);
	const bool bHasEndStop = (Segment.EndPolygonSnapIdx != INDEX_NONE) && (EndStopMaxV >= EndStopMinV);

	OutCPD.Values[FRoadMarkingCPDValues::CPD_TotalWidthCm] = Segment.TotalWidthCm;
	OutCPD.Values[FRoadMarkingCPDValues::CPD_SlotCount] = static_cast<float>(FMath::Max(1, TrafficLaneCount));
	OutCPD.Values[FRoadMarkingCPDValues::CPD_DividerVMin] = Segment.DividerVMin;
	OutCPD.Values[FRoadMarkingCPDValues::CPD_DividerVMax] = Segment.DividerVMax;
	OutCPD.Values[FRoadMarkingCPDValues::CPD_StartStopLineVMin] = bHasStartStop ? StartStopMinV : -1.0f;
	OutCPD.Values[FRoadMarkingCPDValues::CPD_StartStopLineVMax] = bHasStartStop ? StartStopMaxV : -1.0f;
	OutCPD.Values[FRoadMarkingCPDValues::CPD_EndStopLineVMin] = bHasEndStop ? EndStopMinV : -1.0f;
	OutCPD.Values[FRoadMarkingCPDValues::CPD_EndStopLineVMax] = bHasEndStop ? EndStopMaxV : -1.0f;
	OutCPD.Values[FRoadMarkingCPDValues::CPD_SegmentLengthM] = Segment.TotalLengthM;
	OutCPD.Values[FRoadMarkingCPDValues::CPD_SolidLaneBoundaryBits] = 0.0f;
	OutCPD.Values[FRoadMarkingCPDValues::CPD_SpecialBusLaneBits] = static_cast<float>(SpecialBusLaneBits);
	OutCPD.Values[FRoadMarkingCPDValues::CPD_DraftHighlightAlpha] = FMath::Clamp(DraftHighlightAlpha, 0.0f, 1.0f);
	OutCPD.Values[FRoadMarkingCPDValues::CPD_WaitHeatmapIntensity] = FMath::Clamp(WaitHeatmapIntensity, 0.0f, 1.0f);
	OutCPD.Values[FRoadMarkingCPDValues::CPD_VariableLaneBits] = static_cast<float>(VariableLaneBits);
	OutCPD.Values[FRoadMarkingCPDValues::CPD_ChunkStartArcM] = 0.0f;
	OutCPD.Values[FRoadMarkingCPDValues::CPD_ChunkLengthM] = Segment.TotalLengthM;
}

void FRoadMarkingCPDDriver::ApplyToSplineMeshChunk(
	UPrimitiveComponent* TargetComp,
	const FRoadMarkingCPDValues& BaseCPD,
	const float ChunkStartArcM,
	const float ChunkLengthM)
{
	if (!TargetComp)
	{
		return;
	}

	FRoadMarkingCPDValues ChunkCPD = BaseCPD;
	ChunkCPD.Values[FRoadMarkingCPDValues::CPD_ChunkStartArcM] = ChunkStartArcM;
	ChunkCPD.Values[FRoadMarkingCPDValues::CPD_ChunkLengthM] = FMath::Max(0.01f, ChunkLengthM);

	for (int32 Idx = 0; Idx < FRoadMarkingCPDValues::NumCPDSlots; ++Idx)
	{
		TargetComp->SetCustomPrimitiveDataFloat(Idx, ChunkCPD.Values[Idx]);
	}
}
