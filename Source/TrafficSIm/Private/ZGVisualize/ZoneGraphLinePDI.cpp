// Fill out your copyright notice in the Description page of Project Settings.

#include "ZGVisualize/ZoneGraphLinePDI.h"
#include "Components/LineBatchComponent.h"

uint8 FZGVisualizeLinePDI::ResolveDepthPriority(const uint8 DepthPriorityGroup) const
{
	return (uint8)FMath::Clamp<int32>(int32(DepthPriorityGroup) + int32(DepthPriorityOffset), int32(SDPG_World), int32(SDPG_Foreground));
}

void FZGVisualizeLinePDI::DrawLine(const FVector& Start, const FVector& End, const FLinearColor& Color, uint8 DepthPriorityGroup, float Thickness, float DepthBias, bool bScreenSpace)
{
	if (LineBatch == nullptr)
	{
		return;
	}

	// LifeTime 传 0：线会一直保留，直到有人清理它所在的批次。
	LineBatch->DrawLine(Start + WorldOffset, End + WorldOffset, Color, ResolveDepthPriority(DepthPriorityGroup), Thickness, 0.0f, BatchID);
}

void FZGVisualizeLinePDI::DrawTranslucentLine(const FVector& Start, const FVector& End, const FLinearColor& Color, uint8 DepthPriorityGroup, float Thickness, float DepthBias, bool bScreenSpace)
{
	// 故意转成不透明线，原因见类注释。
	DrawLine(Start, End, Color, DepthPriorityGroup, Thickness, DepthBias, bScreenSpace);
}

void FZGVisualizeLinePDI::DrawPoint(const FVector& Position, const FLinearColor& Color, float PointSize, uint8 DepthPriorityGroup)
{
	if (LineBatch == nullptr)
	{
		return;
	}

	LineBatch->DrawPoint(Position + WorldOffset, Color, PointSize, ResolveDepthPriority(DepthPriorityGroup), 0.0f, BatchID);
}
