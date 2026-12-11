// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Data/ReplayFrameData.h"

namespace ReplayCoords
{
	/** Full range of the uint16 grid a dot position is quantized onto. */
	static constexpr float NormalizedScale = 65535.f;
}

FReplayStyle::FReplayStyle()
{
	Palette.SetNum(static_cast<int32>(EReplayMarkerCategory::Count));

	Palette[static_cast<int32>(EReplayMarkerCategory::FriendlyUnit)]		= FColor(0, 255, 0, 255);
	Palette[static_cast<int32>(EReplayMarkerCategory::AlliedUnit)]			= FColor(128, 0, 128, 255);
	Palette[static_cast<int32>(EReplayMarkerCategory::EnemyUnit)]			= FColor(255, 0, 0, 255);
	Palette[static_cast<int32>(EReplayMarkerCategory::FriendlyBuilding)]	= FColor(120, 255, 120, 255);
	Palette[static_cast<int32>(EReplayMarkerCategory::AlliedBuilding)]		= FColor(190, 120, 220, 255);
	Palette[static_cast<int32>(EReplayMarkerCategory::EnemyBuilding)]		= FColor(255, 120, 120, 255);
	Palette[static_cast<int32>(EReplayMarkerCategory::NeutralUnit)]			= FColor(200, 200, 200, 255);
	Palette[static_cast<int32>(EReplayMarkerCategory::EffectArea)]			= FColor(255, 180, 40, 255);
	Palette[static_cast<int32>(EReplayMarkerCategory::PointOfInterest)]		= FColor(255, 255, 0, 255);
	Palette[static_cast<int32>(EReplayMarkerCategory::Custom)]				= FColor(255, 255, 255, 255);

	// Teamfarben, wie vom Nutzer vorgegeben: Gruen, Rot, Violett, Blau, Orange - danach noch drei,
	// damit auch eine Partie mit acht Parteien auskommt, ohne dass zwei gleich aussehen.
	TeamPalette = {
		FColor(60, 220, 60, 255),      // 0 Gruen
		FColor(230, 50, 50, 255),      // 1 Rot
		FColor(170, 80, 220, 255),     // 2 Violett
		FColor(60, 130, 240, 255),     // 3 Blau
		FColor(250, 150, 40, 255),     // 4 Orange
		FColor(60, 220, 220, 255),     // 5 Tuerkis
		FColor(240, 230, 70, 255),     // 6 Gelb
		FColor(240, 240, 240, 255),    // 7 Weiss
	};

	// Hinter die Kategorien haengen: GetTeamColorIndex zeigt genau dorthin.
	Palette.Append(TeamPalette);
}

uint8 FReplayStyle::GetTeamColorIndex(int32 TeamId) const
{
	const int32 Basis = static_cast<int32>(EReplayMarkerCategory::Count);

	// Ohne Teamfarben oder ohne Team auf die neutrale Kategorie zurueck - besser ein grauer Punkt
	// als ein Griff ins Leere, der ueber GetColor als Weiss herauskaeme und wie Team 7 aussieht.
	if (TeamPalette.Num() == 0 || TeamId < 0)
	{
		return static_cast<uint8>(EReplayMarkerCategory::NeutralUnit);
	}

	const int32 Index = Basis + (TeamId % TeamPalette.Num());
	return static_cast<uint8>(FMath::Clamp(Index, 0, 255));
}

FColor FReplayStyle::GetColor(uint8 ColorIndex) const
{
	if (Palette.IsValidIndex(ColorIndex))
	{
		return Palette[ColorIndex];
	}

	return FColor::White;
}

FColor FReplayStyle::GetEffectiveFogColor() const
{
	FColor Result = FogColor;
	Result.A = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(FogOpacity * 255.f), 0, 255));
	return Result;
}

bool FReplayRecording::IsValid() const
{
	return Frames.Num() > 0
		&& !FMath::IsNearlyEqual(WorldMax.X, WorldMin.X)
		&& !FMath::IsNearlyEqual(WorldMax.Y, WorldMin.Y);
}

float FReplayRecording::GetDurationSeconds() const
{
	return Frames.Num() > 0 ? Frames.Last().TimeSeconds : 0.f;
}

int32 FReplayRecording::FindFrameIndexForTime(float TimeSeconds) const
{
	if (Frames.Num() == 0)
	{
		return INDEX_NONE;
	}

	if (TimeSeconds <= Frames[0].TimeSeconds)
	{
		return 0;
	}

	if (TimeSeconds >= Frames.Last().TimeSeconds)
	{
		return Frames.Num() - 1;
	}

	// Frames are written at a fixed interval, but a hitching game can space them unevenly, so
	// binary search rather than dividing by the interval.
	int32 Low = 0;
	int32 High = Frames.Num() - 1;

	while (Low + 1 < High)
	{
		const int32 Mid = (Low + High) / 2;
		if (Frames[Mid].TimeSeconds <= TimeSeconds)
		{
			Low = Mid;
		}
		else
		{
			High = Mid;
		}
	}

	return Low;
}

int64 FReplayRecording::GetApproxMemoryBytes() const
{
	int64 Bytes = sizeof(FReplayRecording);
	Bytes += static_cast<int64>(BackgroundPixels.Num()) * sizeof(FColor);

	for (const FReplayFrame& Frame : Frames)
	{
		Bytes += sizeof(FReplayFrame);
		Bytes += static_cast<int64>(Frame.Dots.Num()) * sizeof(FReplayDot);
		Bytes += static_cast<int64>(Frame.Actors.Num()) * sizeof(FReplayActorState);
		Bytes += static_cast<int64>(Frame.Projectiles.Num()) * sizeof(FReplayProjectileState);
		Bytes += static_cast<int64>(Frame.WorkAreas.Num()) * sizeof(FReplayWorkAreaState);
		Bytes += static_cast<int64>(Frame.Viewport.Corners.Num()) * sizeof(FVector2f);
		Bytes += static_cast<int64>(Frame.Roads.Num()) * sizeof(int32);
	}
	for (const FReplayRoadShape& Road : Roads)
	{
		Bytes += sizeof(FReplayRoadShape) + static_cast<int64>(Road.Points.Num()) * sizeof(FVector3f);
	}

	return Bytes;
}

FReplayInfo FReplayRecording::GetInfo() const
{
	FReplayInfo Info;
	Info.MapName = MapName;
	Info.RecordedAtUtc = RecordedAtUtc;
	Info.FrameCount = Frames.Num();
	Info.DurationSeconds = GetDurationSeconds();
	Info.IntervalSeconds = IntervalSeconds;
	Info.LocalTeamId = LocalTeamId;
	Info.ApproxMemoryKB = static_cast<int32>(GetApproxMemoryBytes() / 1024);
	Info.bHasViewportData = HasActorStates();
	return Info;
}

bool FReplayRecording::WorldToNormalized(const FVector& WorldLocation, uint16& OutX, uint16& OutY) const
{
	const double ExtentX = WorldMax.X - WorldMin.X;
	const double ExtentY = WorldMax.Y - WorldMin.Y;

	if (FMath::IsNearlyZero(ExtentX) || FMath::IsNearlyZero(ExtentY))
	{
		return false;
	}

	const double U = (WorldLocation.X - WorldMin.X) / ExtentX;
	const double V = (WorldLocation.Y - WorldMin.Y) / ExtentY;

	// Markers outside the map would clamp onto the border and draw a misleading line of dots there.
	if (U < 0.0 || U > 1.0 || V < 0.0 || V > 1.0)
	{
		return false;
	}

	OutX = static_cast<uint16>(FMath::Clamp(FMath::RoundToInt(U * ReplayCoords::NormalizedScale), 0, 65535));
	OutY = static_cast<uint16>(FMath::Clamp(FMath::RoundToInt(V * ReplayCoords::NormalizedScale), 0, 65535));
	return true;
}

void FReplayRecording::Reset()
{
	MapName.Reset();
	RecordedAtUtc = FDateTime();
	LocalTeamId = -1;
	IntervalSeconds = 1.f;
	ReferenceTextureSize = 256;
	WorldMin = FVector2D::ZeroVector;
	WorldMax = FVector2D::ZeroVector;
	Style = FReplayStyle();
	Frames.Reset();
	BackgroundPixels.Reset();
	BackgroundSize = 0;
	ClassTable.Reset();
	ClassVisuals.Reset();
	EffectAssetTable.Reset();
	Effects.Reset();
	Roads.Reset();
	CarryVisuals.Reset();
	UnitStats.Reset();
}

uint8 FReplayRecording::FindOrAddCarryVisual(const FReplayCarryVisual& Visual)
{
	const int32 Existing = CarryVisuals.IndexOfByKey(Visual);
	if (Existing != INDEX_NONE)
	{
		return static_cast<uint8>(Existing + 1);
	}
	// CarryIndex ist uint8 mit 0 als "nichts" - mehr als 254 verschiedene Lasten gibt es nicht.
	if (CarryVisuals.Num() >= MAX_uint8 - 1)
	{
		return 0;
	}
	return static_cast<uint8>(CarryVisuals.Add(Visual) + 1);
}

void FReplayActorState::SetYawDegrees(float Yaw)
{
	// Auf -180..180 bringen, sonst laeuft die Multiplikation aus dem int16 heraus und ein
	// Yaw von 200 Grad kippt auf -159.
	const float Wrapped = FMath::UnwindDegrees(Yaw);
	YawCentiDegrees = static_cast<int16>(FMath::Clamp(FMath::RoundToInt(Wrapped * 100.f), -32768, 32767));
}

bool FReplayRecording::HasActorStates() const
{
	for (const FReplayFrame& Frame : Frames)
	{
		if (Frame.Actors.Num() > 0)
		{
			return true;
		}
	}

	return false;
}

int32 FReplayRecording::FindOrAddClass(const FSoftClassPath& ClassPath)
{
	if (ClassPath.IsNull())
	{
		return INDEX_NONE;
	}

	const int32 Existing = ClassTable.IndexOfByKey(ClassPath);
	if (Existing != INDEX_NONE)
	{
		return Existing;
	}

	// ClassIndex is a uint16, so the table cannot grow past 65535 entries. A project would have to
	// field that many distinct unit classes to hit this, but silently wrapping would spawn the wrong
	// mesh for every unit past the limit.
	if (ClassTable.Num() >= MAX_uint16)
	{
		return INDEX_NONE;
	}

	const int32 Index = ClassTable.Add(ClassPath);

	// ClassVisuals wird ueber den Index gelesen, muss also immer gleich lang sein. Waechst es hier
	// nicht mit, greift die Wiedergabe spaeter daneben oder findet gar nichts und faellt fuer JEDE
	// Klasse auf das Raten zurueck.
	ClassVisuals.SetNum(ClassTable.Num());
	return Index;
}

void FReplayActorState::SetBlendPoints(float B1, float B2)
{
	// Stored as-is. Clamping these to -1..1 was a mistake: the live values reach 75.
	BlendPoint1 = B1;
	BlendPoint2 = B2;
}

void FReplayProjectileState::SetRotation(float Yaw, float Pitch)
{
	const float WrappedYaw = FMath::UnwindDegrees(Yaw);
	const float WrappedPitch = FMath::UnwindDegrees(Pitch);
	YawCentiDegrees = static_cast<int16>(FMath::Clamp(FMath::RoundToInt(WrappedYaw * 100.f), -32768, 32767));
	PitchCentiDegrees = static_cast<int16>(FMath::Clamp(FMath::RoundToInt(WrappedPitch * 100.f), -32768, 32767));
}

void FReplayWorkAreaState::SetYawDegrees(float Yaw)
{
	const float Wrapped = FMath::UnwindDegrees(Yaw);
	YawCentiDegrees = static_cast<int16>(FMath::Clamp(FMath::RoundToInt(Wrapped * 100.f), -32768, 32767));
}

void FReplayEffectEvent::SetYawDegrees(float Yaw)
{
	const float Wrapped = FMath::UnwindDegrees(Yaw);
	YawCentiDegrees = static_cast<int16>(FMath::Clamp(FMath::RoundToInt(Wrapped * 100.f), -32768, 32767));
}

int32 FReplayRecording::FindOrAddEffectAsset(const FSoftObjectPath& AssetPath)
{
	if (AssetPath.IsNull())
	{
		return INDEX_NONE;
	}

	const int32 Existing = EffectAssetTable.IndexOfByKey(AssetPath);
	if (Existing != INDEX_NONE)
	{
		return Existing;
	}

	// AssetIndex ist uint16 - dieselbe Grenze und derselbe Grund wie bei FindOrAddClass: still
	// ueberlaufen wuerde ab dem 65536. Asset den falschen Effekt abspielen.
	if (EffectAssetTable.Num() >= MAX_uint16)
	{
		return INDEX_NONE;
	}

	return EffectAssetTable.Add(AssetPath);
}

void FReplayPropState::SetYawDegrees(float Yaw)
{
	const float Wrapped = FMath::UnwindDegrees(Yaw);
	YawCentiDegrees = static_cast<int16>(FMath::Clamp(FMath::RoundToInt(Wrapped * 100.f), -32768, 32767));
}

void FReplayWorkAreaState::SetScale(float Scale)
{
	// 0..2.55 in one byte. A work area larger than that would be clamped, which is far better than
	// wrapping round to something tiny.
	ScalePercent = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Scale * 100.f), 0, 255));
}

void FReplayActorState::SetSpeed(float Speed)
{
	// Tenths of a unit per second in a uint16 covers up to ~6553 uu/s, well past anything an RTS
	// unit moves at, and keeps the resolution fine enough for a blend space.
	SpeedDeciUnits = static_cast<uint16>(FMath::Clamp(FMath::RoundToInt(Speed * 10.f), 0, 65535));
}

FVector FReplayEffectEvent::OrtBei(float Zeit) const
{
	if (Track.Num() == 0)
	{
		return FVector(Location);
	}

	// Vor dem ersten Stuetzpunkt: von der Entstehungslage dorthin blenden.
	if (Zeit <= Track[0].TimeSeconds)
	{
		const float Spanne = Track[0].TimeSeconds - TimeSeconds;
		if (Spanne <= KINDA_SMALL_NUMBER)
		{
			return FVector(Track[0].Location);
		}

		const float Anteil = FMath::Clamp((Zeit - TimeSeconds) / Spanne, 0.f, 1.f);
		return FMath::Lerp(FVector(Location), FVector(Track[0].Location), Anteil);
	}

	// Nach dem letzten: dort stehen bleiben.
	if (Zeit >= Track.Last().TimeSeconds)
	{
		return FVector(Track.Last().Location);
	}

	// Dazwischen suchen. Die Bahnen sind kurz (Geschosse) oder duenn besetzt (versetzte
	// Wegpunkte); eine lineare Suche ist hier billiger als der Verwaltungsaufwand einer binaeren.
	for (int32 i = 1; i < Track.Num(); ++i)
	{
		if (Zeit <= Track[i].TimeSeconds)
		{
			const float Spanne = Track[i].TimeSeconds - Track[i - 1].TimeSeconds;
			if (Spanne <= KINDA_SMALL_NUMBER)
			{
				return FVector(Track[i].Location);
			}

			const float Anteil = (Zeit - Track[i - 1].TimeSeconds) / Spanne;
			return FMath::Lerp(FVector(Track[i - 1].Location), FVector(Track[i].Location), Anteil);
		}
	}

	return FVector(Track.Last().Location);
}
