// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Integration/ReplayRTSIntegration.h"
#include "Settings/ReplayModuleSettings.h"

#include "ReplayModule.h"

#if WITH_RTSUNITTEMPLATE

#include "Actors/EffectArea.h"
#include "Actors/AreaDecalComponent.h"
#include "Actors/WorkArea.h"
#include "Actors/MinimapActor.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/UnitBase.h"
#include "Actors/FogActor.h"
#include "NiagaraComponent.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Actors/EnergyWall.h"
#include "Actors/LogisticsRoad.h"
#include "Actors/LogisticsPipeline.h"
#include "Characters/Unit/BuildingBase.h"
#include "System/LogisticsSubsystem.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Characters/Unit/PerformanceUnit.h"
#include "Components/CapsuleComponent.h"
#include "Controller/PlayerController/ControllerBase.h"
#include "Core/UnitData.h"
#include "GAS/AttributeSetBase.h"
#include "GameStates/ResourceGameState.h"
#include "Core/WorkerData.h"
#include "Animations/UnitBaseAnimInstance.h"
#include "Animations/UnitAnimationProcessor.h"
#include "Engine/DataTable.h"
#include "Components/SkeletalMeshComponent.h"
#include "EngineUtils.h"
#include "Engine/World.h"
#include "Mass/MassActorBindingComponent.h"
#include "Mass/MassUnitVisualFragments.h"
// Must be pulled in before the projectile query below: the engine static_asserts that a fragment
// is trivially copyable, and FMassProjectileFragment opts out of that through the
// TMassFragmentTraits specialisation declared in this header. Without it the query fails to
// compile even though the fragment is perfectly usable.
#include "Mass/MassFragmentTraitsOverrides.h"
#include "MassCommonFragments.h"
#include "MassEntityManager.h"
#include "MassEntitySubsystem.h"
#include "MassExecutionContext.h"
#include "Mass/UnitMassTag.h"
#include "UObject/UObjectIterator.h"
#include "Widgets/WinLoseWidget.h"
#include "GameStates/UpgradeGameState.h"
#include "GameFramework/WorldSettings.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "Widgets/UnitStatsTooltipWidget.h"
#include "GAS/GameplayAbilityBase.h"

namespace
{
	/** Team of the player this machine is recording for. -1 when it cannot be determined yet. */
	int32 GetLocalTeamId(const UWorld* World)
	{
		if (!World)
		{
			return -1;
		}

		if (const AControllerBase* PC = Cast<AControllerBase>(World->GetFirstPlayerController()))
		{
			return PC->SelectableTeamId;
		}

		return -1;
	}

	/** Team mask of the local player, so allies get their own color like they do on the minimap. */
	int64 GetLocalAllianceMask(const UWorld* World, int32 LocalTeamId)
	{
		if (World)
		{
			if (const AControllerBase* PC = Cast<AControllerBase>(World->GetFirstPlayerController()))
			{
				if (PC->AlliedTeamsMask != 0)
				{
					return PC->AlliedTeamsMask;
				}
			}
		}

		return LocalTeamId >= 0 ? (1LL << LocalTeamId) : 0;
	}

	/** Picks the minimap actor belonging to the local team, or any as a fallback. */
	AMinimapActor* FindMinimapActor(const UWorld* World, int32 LocalTeamId)
	{
		AMinimapActor* Fallback = nullptr;

		for (TActorIterator<AMinimapActor> It(const_cast<UWorld*>(World)); It; ++It)
		{
			AMinimapActor* Actor = *It;
			if (!Actor)
			{
				continue;
			}

			if (Actor->TeamId == LocalTeamId)
			{
				return Actor;
			}

			if (!Fallback)
			{
				Fallback = Actor;
			}
		}

		return Fallback;
	}

	uint8 QuantizeRadius(float WorldRadius, double WorldExtentX, int32 ReferenceTextureSize)
	{
		if (WorldRadius <= 0.f || WorldExtentX <= 0.0)
		{
			return 0;
		}

		const double Pixels = (WorldRadius / WorldExtentX) * static_cast<double>(ReferenceTextureSize);
		return static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Pixels), 1, 255));
	}
}

bool ReplayRTS::IsAvailable()
{
	return true;
}

bool ReplayRTS::ResolveRecordingSetup(
	const UWorld* World,
	FVector2D& OutWorldMin,
	FVector2D& OutWorldMax,
	FReplayStyle& OutStyle,
	int32& OutLocalTeamId,
	UTexture2D*& OutBackgroundTexture)
{
	if (!World)
	{
		return false;
	}

	const int32 LocalTeamId = GetLocalTeamId(World);
	AMinimapActor* Minimap = FindMinimapActor(World, LocalTeamId);
	if (!Minimap)
	{
		return false;
	}

	// Replicated bounds arrive a moment after the actor itself; recording against a zero-sized map
	// would quantize every unit onto the same pixel.
	if (FMath::IsNearlyEqual(Minimap->MinimapMaxBounds.X, Minimap->MinimapMinBounds.X)
		|| FMath::IsNearlyEqual(Minimap->MinimapMaxBounds.Y, Minimap->MinimapMinBounds.Y))
	{
		return false;
	}

	OutWorldMin = Minimap->MinimapMinBounds;
	OutWorldMax = Minimap->MinimapMaxBounds;
	OutLocalTeamId = LocalTeamId;

	// A style handed in from Blueprint may carry a shorter palette than the slots written below.
	const int32 RequiredPaletteSize = static_cast<int32>(EReplayMarkerCategory::Count);
	if (OutStyle.Palette.Num() < RequiredPaletteSize)
	{
		OutStyle.Palette.SetNum(RequiredPaletteSize);
	}

	// Take the look of the live minimap so the replay matches what the player stared at all match.
	OutStyle.FogColor = Minimap->FogColor;
	OutStyle.FogColor.A = 255;
	OutStyle.FogOpacity = Minimap->FogOpacity;
	OutStyle.RevealedColor = Minimap->BackgroundColor;
	OutStyle.bDrawDotOutline = Minimap->bDrawUnitOutline;
	OutStyle.DotOutlineColor = Minimap->UnitOutlineColor;
	OutStyle.DotOutlineThickness = Minimap->UnitOutlineThickness;
	OutStyle.bDrawViewport = Minimap->bDrawViewport;
	OutStyle.ViewportColor = Minimap->ViewportColor;
	OutStyle.ViewportThickness = Minimap->ViewportLineThickness;
	OutStyle.DotScale = FMath::Max(0.1f, Minimap->DotMultiplier);

	OutStyle.Palette[static_cast<int32>(EReplayMarkerCategory::FriendlyUnit)] = Minimap->FriendlyUnitColor;
	OutStyle.Palette[static_cast<int32>(EReplayMarkerCategory::AlliedUnit)] = Minimap->AlliedUnitColor;
	OutStyle.Palette[static_cast<int32>(EReplayMarkerCategory::EnemyUnit)] = Minimap->EnemyUnitColor;

	// Buildings used to be brightened by +90 here so bases would "read as bases". The live minimap does
	// no such thing - AMinimapActor picks one color per relation and draws units and buildings with it -
	// so the replay came out in a palette the player had never seen. Same color, no exception.
	OutStyle.Palette[static_cast<int32>(EReplayMarkerCategory::FriendlyBuilding)] = Minimap->FriendlyUnitColor;
	OutStyle.Palette[static_cast<int32>(EReplayMarkerCategory::AlliedBuilding)] = Minimap->AlliedUnitColor;
	OutStyle.Palette[static_cast<int32>(EReplayMarkerCategory::EnemyBuilding)] = Minimap->EnemyUnitColor;

	// The recorder files effect areas under the friendly/allied/enemy slots, exactly as the minimap
	// colors them. This slot is only left for projects pushing their own dots through PushDot.
	OutStyle.Palette[static_cast<int32>(EReplayMarkerCategory::EffectArea)] = Minimap->EnemyUnitColor;
	OutStyle.Palette[static_cast<int32>(EReplayMarkerCategory::PointOfInterest)] = Minimap->MapSwitcherColor;

	// The topography texture is generated on a delay, so it may still be missing here. That only
	// costs the replay its terrain layer, never the recording itself.
	OutBackgroundTexture = Minimap->GetTopographyTexture();

	return true;
}

bool ReplayRTS::TryFetchBackgroundPixels(const UWorld* World, TArray<FColor>& OutPixels, int32& OutSize)
{
	OutSize = 0;

	if (!World)
	{
		return false;
	}

	AMinimapActor* Minimap = FindMinimapActor(World, GetLocalTeamId(World));
	if (!Minimap)
	{
		return false;
	}

	const int32 Size = Minimap->GetTopographyPixelSize();
	if (Size <= 0)
	{
		return false;   // topography not captured yet - normal for the first seconds
	}

	const TArray<FColor>& Terrain = Minimap->GetTopographyPixels();
	if (Terrain.Num() != Size * Size)
	{
		return false;
	}

	OutPixels = Terrain;
	OutSize = Size;
	return true;
}

void ReplayRTS::GatherUnitDots(
	const UWorld* World,
	const FReplayRecording& Recording,
	EReplayVisibilityMode VisibilityMode,
	int32 MaxDots,
	TArray<FReplayDot>& OutDots)
{
	if (!World)
	{
		return;
	}

	const double WorldExtentX = FMath::Max(1.0, Recording.WorldMax.X - Recording.WorldMin.X);
	const int32 LocalTeamId = Recording.LocalTeamId;
	const int64 AllianceMask = GetLocalAllianceMask(World, LocalTeamId);
	const bool bRevealAll = (VisibilityMode == EReplayVisibilityMode::RevealAll);

	for (TActorIterator<AUnitBase> It(const_cast<UWorld*>(World)); It; ++It)
	{
		if (OutDots.Num() >= MaxDots)
		{
			return;
		}

		AUnitBase* Unit = *It;
		if (!IsValid(Unit))
		{
			continue;
		}

		// A corpse still exists for its despawn time; a replay reads much better without them.
		if (Unit->GetUnitState() == UnitData::Dead)
		{
			continue;
		}

		const bool bIsFriendly = (Unit->TeamId == LocalTeamId);
		const bool bIsAllied = !bIsFriendly && LocalTeamId >= 0 && (AllianceMask & (1LL << Unit->TeamId)) != 0;

		if (!bIsFriendly && !bIsAllied && !bRevealAll && !Unit->IsVisibleEnemy)
		{
			continue;
		}

		const bool bIsBuilding = Unit->IsA(ABuildingBase::StaticClass());

		EReplayMarkerCategory Category;
		if (bIsFriendly)
		{
			Category = bIsBuilding ? EReplayMarkerCategory::FriendlyBuilding : EReplayMarkerCategory::FriendlyUnit;
		}
		else if (bIsAllied)
		{
			Category = bIsBuilding ? EReplayMarkerCategory::AlliedBuilding : EReplayMarkerCategory::AlliedUnit;
		}
		else
		{
			Category = bIsBuilding ? EReplayMarkerCategory::EnemyBuilding : EReplayMarkerCategory::EnemyUnit;
		}

		FReplayDot Dot;
		if (!Recording.WorldToNormalized(Unit->GetActorLocation(), Dot.X, Dot.Y))
		{
			continue;
		}

		float UnitWorldRadius = 150.f;
		if (const UCapsuleComponent* Capsule = Unit->GetCapsuleComponent())
		{
			UnitWorldRadius = Capsule->GetScaledCapsuleRadius() * 3.f;
		}

		// Nach Team einfaerben, wenn eingestellt. Die Kategorien unterscheiden nur eigen, verbuendet
		// und feindlich - in einer Partie mit drei Gegnern sind die alle gleich rot, und auf der
		// Minimap ist dann nicht zu erkennen, wer da gerade kaempft.
		Dot.ColorIndex = GetDefault<UReplayModuleSettings>()->bColorDotsByTeam
			? Recording.Style.GetTeamColorIndex(Unit->TeamId)
			: static_cast<uint8>(Category);
		Dot.PixelRadius = QuantizeRadius(UnitWorldRadius, WorldExtentX, Recording.ReferenceTextureSize);

		// Only what the recording player owns opens the fog, exactly like the live minimap.
		if (bIsFriendly || bIsAllied)
		{
			const float UnitSightRadius = Unit->MassActorBindingComponent
				? Unit->MassActorBindingComponent->SightRadius
				: 0.f;

			Dot.SightPixelRadius = QuantizeRadius(UnitSightRadius, WorldExtentX, Recording.ReferenceTextureSize);
		}

		OutDots.Add(Dot);
	}

	// Effect areas. The live minimap draws them alongside the units, in the same relation color and
	// with no sight radius of their own; leaving them out was the other half of "the replay does not
	// look like the minimap". They never open the fog, so no SightPixelRadius here.
	for (TActorIterator<AEffectArea> It(const_cast<UWorld*>(World)); It; ++It)
	{
		if (OutDots.Num() >= MaxDots)
		{
			return;
		}

		AEffectArea* Area = *It;
		if (!IsValid(Area))
		{
			continue;
		}

		const bool bIsFriendly = (Area->TeamId == LocalTeamId);
		const bool bIsAllied = !bIsFriendly && LocalTeamId >= 0 && (AllianceMask & (1LL << Area->TeamId)) != 0;

		if (!bIsFriendly && !bIsAllied && !bRevealAll && !Area->bIsVisibleByFog)
		{
			continue;
		}

		FReplayDot Dot;
		if (!Recording.WorldToNormalized(Area->GetActorLocation(), Dot.X, Dot.Y))
		{
			continue;
		}

		const EReplayMarkerCategory Category = bIsFriendly
			? EReplayMarkerCategory::FriendlyUnit
			: (bIsAllied ? EReplayMarkerCategory::AlliedUnit : EReplayMarkerCategory::EnemyUnit);

		Dot.ColorIndex = GetDefault<UReplayModuleSettings>()->bColorDotsByTeam
			? Recording.Style.GetTeamColorIndex(Area->TeamId)
			: static_cast<uint8>(Category);
		Dot.PixelRadius = QuantizeRadius(Area->BaseRadius, WorldExtentX, Recording.ReferenceTextureSize);

		OutDots.Add(Dot);
	}
}

void ReplayRTS::GatherUnitStates(
	const UWorld* World,
	FReplayRecording& Recording,
	int32 MaxStates,
	TMap<FObjectKey, uint32>& ActorIds,
	uint32& NextActorId,
	TArray<FReplayActorState>& OutStates)
{
	if (!World)
	{
		return;
	}

	for (TActorIterator<AUnitBase> It(const_cast<UWorld*>(World)); It; ++It)
	{
		if (OutStates.Num() >= MaxStates)
		{
			return;
		}

		AUnitBase* Unit = *It;
		if (!IsValid(Unit))
		{
			continue;
		}

		// Dying units ARE recorded, unlike on the minimap.
		//
		// Skipping them made every death an instant vanishing: a unit fighting in one frame was
		// simply absent in the next. The game plays a death animation, and the anim blueprint has a
		// Dead state for exactly that, so the state is recorded and the proxy plays it out. The
		// corpse disappears when the game destroys the actor, which is when it stops appearing in
		// the frames - the same moment it goes away in the match.
		//
		// Cost is small: a dead unit is recorded for its despawn time only.

		const int32 ClassIndex = Recording.FindOrAddClass(FSoftClassPath(Unit->GetClass()));
		if (ClassIndex == INDEX_NONE)
		{
			continue;
		}

		FReplayActorState State;

		// Ids come from our own counter, keyed by FObjectKey.
		//
		// GetUniqueID looks like the obvious choice and is wrong: it is the actor's slot in the global
		// object array, and that slot is recycled once the actor is destroyed and collected. In an RTS
		// units die constantly, so a later unit inherits a dead one's id - and the replay then hands
		// that unit the dead one's proxy, complete with the wrong mesh, teleporting across the map.
		// FObjectKey carries the serial number alongside the index, so a recycled slot is a new key.
		const FObjectKey Key(Unit);
		if (const uint32* Known = ActorIds.Find(Key))
		{
			State.ActorId = *Known;
		}
		else
		{
			State.ActorId = ++NextActorId;
			ActorIds.Add(Key, State.ActorId);
		}
		State.ClassIndex = static_cast<uint16>(ClassIndex);
		State.Location = FVector3f(Unit->GetActorLocation());
		State.SetYawDegrees(Unit->GetActorRotation().Yaw);
		State.StateIndex = static_cast<uint8>(Unit->GetUnitState());

		// The animation state is read off the live anim instance rather than derived from the unit
		// state, because the two genuinely differ: the anim instance downgrades Run/Chase/Patrol to
		// Idle whenever the unit is not actually moving. Recomputing that here would mean duplicating
		// its rules and drifting out of sync with them.
		State.AnimStateIndex = State.StateIndex;
		if (const USkeletalMeshComponent* Mesh = Unit->GetMesh())
		{
			if (const UUnitBaseAnimInstance* Anim = Cast<UUnitBaseAnimInstance>(Mesh->GetAnimInstance()))
			{
				State.AnimStateIndex = static_cast<uint8>(Anim->CharAnimState.GetValue());
				State.SetSpeed(Anim->MassSpeed);
			}
		}

		// Animation values come from the Mass fragment, not from the anim instance.
		//
		// The instance only receives them while UnitBase->IsOnViewport holds, so anything off-camera
		// carries stale numbers - that is what made a whole army replay standing still. The fragment is
		// updated for every unit regardless of where the camera points.
		if (Unit->MassActorBindingComponent)
		{
			const FMassEntityHandle Entity = Unit->MassActorBindingComponent->GetEntityHandle();
			if (Entity.IsValid())
			{
				if (UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>())
				{
					const FMassEntityManager& EntityManager = EntitySubsystem->GetEntityManager();
					if (EntityManager.IsEntityValid(Entity))
					{
						if (const FUnitAnimationFragment* AnimFrag = EntityManager.GetFragmentDataPtr<FUnitAnimationFragment>(Entity))
						{
							State.SetBlendPoints(AnimFrag->CurrentBlendPoint_1, AnimFrag->CurrentBlendPoint_2);
							State.ContinuousPlayRate = AnimFrag->PlayRate;
							State.ContinuousAnimationPosition = AnimFrag->AnimationPosition;
						}

						// Die getragene Ressource. Sie ist eine Instanz in einer gepoolten ISM, die der
						// UMassResourcePlacementProcessor jedes Bild an den Traeger setzt - kein Teil der
						// Einheit, also bisher auch nicht im Replay. Mesh und Material stehen an der ISM,
						// Versatz, Groesse und Drehung im Fragment.
						if (const FMassCarriedResourceFragment* Carry = EntityManager.GetFragmentDataPtr<FMassCarriedResourceFragment>(Entity))
						{
							const UInstancedStaticMeshComponent* CarryISM = Carry->TargetISM.Get();
							if (Carry->bIsCarrying && CarryISM && CarryISM->GetStaticMesh())
							{
								FReplayCarryVisual Visual;
								Visual.Mesh = FSoftObjectPath(CarryISM->GetStaticMesh());
								if (const UMaterialInterface* CarryMaterial = CarryISM->GetMaterial(0))
								{
									Visual.Material = FSoftObjectPath(CarryMaterial);
								}
								Visual.Offset = FVector3f(Carry->SocketOffset);
								Visual.Scale = FVector3f(Carry->ResourceScale);
								Visual.Rotation = FRotator3f(Carry->ResourceRotation);
								State.CarryIndex = Recording.FindOrAddCarryVisual(Visual);
							}
						}
					}
				}
			}
		}
		State.TeamId = static_cast<int8>(FMath::Clamp(Unit->TeamId, -128, 127));

		// Health lives on the GAS attribute set, not on the unit - and Attributes is null for a short
		// window after spawn, so it has to be checked rather than assumed.
		if (Unit->Attributes)
		{
			const float MaxHealth = Unit->Attributes->GetMaxHealth();
			const float Health = Unit->Attributes->GetHealth();
			State.HealthPercent = (MaxHealth > KINDA_SMALL_NUMBER)
				? static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Health / MaxHealth * 255.f), 0, 255))
				: 255;
		}

		if (Unit->IsA(ABuildingBase::StaticClass()))
		{
			State.Flags |= 0x1;
		}

		// Versteckte Einheiten als solche mitschreiben.
		//
		// Gemeldet am 20.09.2026: eine in einen Transporter eingeladene Einheit war im Replay
		// weiter zu sehen. Im Spiel blendet das Einladen die KOMPLETTE Einheit samt Niagara aus;
		// die Aufzeichnung kannte diesen Zustand bisher gar nicht.
		if (Unit->IsHiddenForReplay())
		{
			State.Flags |= 0x4;
		}

		OutStates.Add(State);
	}
}

void ReplayRTS::GatherWorkAreas(
	const UWorld* World,
	FReplayRecording& Recording,
	int32 MaxAreas,
	TMap<FObjectKey, uint32>& AreaIds,
	uint32& NextAreaId,
	TArray<FReplayWorkAreaState>& OutStates)
{
	if (!World)
	{
		return;
	}

	for (TActorIterator<AWorkArea> It(const_cast<UWorld*>(World)); It; ++It)
	{
		if (OutStates.Num() >= MaxAreas)
		{
			return;
		}

		AWorkArea* Area = *It;
		if (!IsValid(Area) || Area->IsHidden())
		{
			continue;
		}

		const int32 ClassIndex = Recording.FindOrAddClass(FSoftClassPath(Area->GetClass()));
		if (ClassIndex == INDEX_NONE)
		{
			continue;
		}

		FReplayWorkAreaState State;

		// Same reasoning as for units: FObjectKey rather than GetUniqueID, because an object index is
		// recycled once the actor is gone and a later area would inherit an earlier one's identity.
		const FObjectKey Key(Area);
		if (const uint32* Known = AreaIds.Find(Key))
		{
			State.AreaId = *Known;
		}
		else
		{
			State.AreaId = ++NextAreaId;
			AreaIds.Add(Key, State.AreaId);
		}

		State.ClassIndex = static_cast<uint16>(ClassIndex);
		State.Location = FVector3f(Area->GetActorLocation());
		State.SetYawDegrees(Area->GetActorRotation().Yaw);
		State.AreaType = static_cast<uint8>(Area->Type.GetValue());

		// Scale is recorded per frame rather than taken from the class: resource nodes shrink as they
		// are mined, so using the default would show full deposits all the way through the replay.
		State.SetScale(Area->GetActorScale3D().X);

		// Baufortschritt. Dieselbe Formel wie in AWorkArea::Tick - der Wert steht nur im dynamischen
		// Material, und aus einer Materialinstanz laesst er sich nicht verlaesslich zurueckfragen.
		// Fortschritt IMMER aufzeichnen, nicht nur bei aktiver Materialinstanz. bMIDEnabled haengt an
		// EnableMID, und das ruft nur der Baudrohnen-Blueprint der Singularianer - bei den Xeno bliebe
		// der Fortschritt sonst dauerhaft 0, obwohl dort genauso gebaut wird.
		State.SetMIDAktiv(Area->bMIDEnabled);

		if (Area->BuildTime > 0.f)
		{
			const float Anteil = FMath::Clamp(Area->CurrentBuildTime / Area->BuildTime, 0.f, 1.f);
			State.SetBuildProgress(FMath::Pow(Anteil, Area->MaterializePower));
		}

		OutStates.Add(State);
	}
}

void ReplayRTS::GatherProjectiles(
	const UWorld* World,
	FReplayRecording& Recording,
	int32 MaxProjectiles,
	TArray<FReplayProjectileState>& OutStates)
{
	if (!World)
	{
		return;
	}

	UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
	if (!EntitySubsystem)
	{
		return;
	}

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

	FMassEntityQuery Query(EntityManager.AsShared());
	Query.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
	Query.AddRequirement<FMassProjectileFragment>(EMassFragmentAccess::ReadOnly);

	FMassExecutionContext Context(EntityManager);
	Query.ForEachEntityChunk(Context, [&Recording, &OutStates, MaxProjectiles](FMassExecutionContext& ChunkContext)
	{
		const TConstArrayView<FTransformFragment> Transforms = ChunkContext.GetFragmentView<FTransformFragment>();
		const TConstArrayView<FMassProjectileFragment> Projectiles = ChunkContext.GetFragmentView<FMassProjectileFragment>();

		for (int32 i = 0; i < ChunkContext.GetNumEntities(); ++i)
		{
			if (OutStates.Num() >= MaxProjectiles)
			{
				return;
			}

			const FMassProjectileFragment& Projectile = Projectiles[i];
			if (!Projectile.ProjectileClass)
			{
				continue;
			}

			const int32 ClassIndex = Recording.FindOrAddClass(FSoftClassPath(Projectile.ProjectileClass));
			if (ClassIndex == INDEX_NONE)
			{
				continue;
			}

			const FTransform& Transform = Transforms[i].GetTransform();

			FReplayProjectileState State;

			// A Mass entity handle is index plus serial number, and unlike an actor's object index the
			// serial number is bumped on reuse - so this is stable for the shot's lifetime and never
			// silently inherited by the next one.
			const FMassEntityHandle Entity = ChunkContext.GetEntity(i);
			State.ProjectileId = static_cast<uint32>(Entity.Index) ^ (static_cast<uint32>(Entity.SerialNumber) << 16);

			State.ClassIndex = static_cast<uint16>(ClassIndex);
			State.Location = FVector3f(Transform.GetLocation());

			const FRotator Rotation = Transform.Rotator();
			State.SetRotation(Rotation.Yaw, Rotation.Pitch);

			// The live shot is drawn at the shooter's ProjectileScale (see SpawnMassProjectile); without it
			// the replay showed every projectile at its class size - far too big for e.g. the Orbital Carrier.
			State.Scale = static_cast<float>(Projectile.ProjectileScale.GetMax());

			OutStates.Add(State);
		}
	});
}

bool ReplayRTS::ApplyAnimState(USkeletalMeshComponent* Mesh, uint8 AnimStateIndex, float BlendPoint1, float BlendPoint2, float Speed,
	float ContinuousPlayRate, float ContinuousPosition)
{
	if (!Mesh)
	{
		return false;
	}

	UUnitBaseAnimInstance* Anim = Cast<UUnitBaseAnimInstance>(Mesh->GetAnimInstance());
	if (!Anim)
	{
		return false;
	}

	const TEnumAsByte<UnitData::EState> NewState = static_cast<UnitData::EState>(AnimStateIndex);

	// LastAnimState is what the anim instance uses to notice a change (and retrigger its sound), so
	// it has to move with CharAnimState - otherwise the first transition after playback starts is
	// swallowed and the unit keeps the pose it was spawned in.
	if (Anim->CharAnimState != NewState)
	{
		Anim->LastAnimState = Anim->CharAnimState;
	}

	Anim->CharAnimState = NewState;

	// Blend points are looked up from the anim data table by state, not taken from the recording.
	//
	// Recording them off the live anim instance looked right and was not: NativeUpdateAnimation only
	// copies those values while UnitBase->IsOnViewport is true, so every unit off-camera carried a
	// stale value - almost always 0. Zero is the resting corner of the blend space, which is why the
	// whole army replayed standing still no matter what its states said.
	//
	// This table is the same source the animation processor reads, so the pose matches the game by
	// construction rather than by luck.
	// Recorded values win - they come straight from the Mass fragment and are what the unit really
	// showed. The table is only consulted when the recording has nothing (older captures).
	float B1 = BlendPoint1;
	float B2 = BlendPoint2;

	if (FMath::IsNearlyZero(B1) && FMath::IsNearlyZero(B2))
	{
		if (const UDataTable* Table = Anim->AnimDataTable)
		{
			// Exact row, else the Idle row - mirroring FindAnimRowForStateOrIdle in the animation
			// processor. States like Rooted and ContinousAttack have no row of their own, and the game
			// falls back to Idle for them rather than keeping the previous state's values.
			const FUnitAnimData* Exact = nullptr;
			const FUnitAnimData* IdleRow = nullptr;

			for (const TPair<FName, uint8*>& Row : Table->GetRowMap())
			{
				const FUnitAnimData* Data = reinterpret_cast<const FUnitAnimData*>(Row.Value);
				if (!Data)
				{
					continue;
				}

				if (Data->AnimState == NewState)
				{
					Exact = Data;
					break;
				}

				if (Data->AnimState == UnitData::Idle)
				{
					IdleRow = Data;
				}
			}

			if (const FUnitAnimData* Use = Exact ? Exact : IdleRow)
			{
				B1 = Use->BlendPoint_1;
				B2 = Use->BlendPoint_2;
				Anim->TransitionRate_1 = Use->TransitionRate_1;
				Anim->TransitionRate_2 = Use->TransitionRate_2;
				Anim->Resolution_1 = Use->Resolution_1;
				Anim->Resolution_2 = Use->Resolution_2;
			}
		}
	}

	Anim->CurrentBlendPoint_1 = B1;
	Anim->CurrentBlendPoint_2 = B2;
	Anim->BlendPoint_1 = B1;
	Anim->BlendPoint_2 = B2;

	// Sustained fire: ranged units drive their shooting animation off these two, and without them
	// they hold an idle pose while firing.
	Anim->ContinuousPlayRate = ContinuousPlayRate;
	Anim->ContinuousAnimationPosition = ContinuousPosition;

	// bMassSpeedValid has to come along: the anim blueprint treats the speed as meaningless without
	// it, and would fall back to a standing pose no matter what the state says.
	Anim->MassSpeed = Speed;
	Anim->bMassSpeedValid = true;

	// Lauftempo wie im Spiel (UUnitBaseAnimInstance rechnet es nur fuer echte Einheiten): ohne das
	// liefen die Beine eines Stellvertreters immer im Grundtempo, egal wie schnell er unterwegs war.
	// Der Stellvertreter schaut in Laufrichtung, die Richtung relativ zum Blick ist also vorwaerts.
	if (Speed > Anim->IdleAnimSpeedThreshold)
	{
		Anim->LocomotionDirection = 0.f;
		Anim->LocomotionPlayRate = FMath::Clamp(Speed / FMath::Max(Anim->LocomotionReferenceSpeed, 1.f),
			Anim->LocomotionMinPlayRate, Anim->LocomotionMaxPlayRate);
	}
	else
	{
		Anim->LocomotionDirection = 0.f;
		Anim->LocomotionPlayRate = 1.f;
	}

	return true;
}

uint8 ReplayRTS::ReadAnimState(USkeletalMeshComponent* Mesh)
{
	if (!Mesh)
	{
		return 255;
	}

	if (const UUnitBaseAnimInstance* Anim = Cast<UUnitBaseAnimInstance>(Mesh->GetAnimInstance()))
	{
		return static_cast<uint8>(Anim->CharAnimState.GetValue());
	}

	return 255;
}

bool ReplayRTS::ReadBlendPoints(USkeletalMeshComponent* Mesh, float& OutB1, float& OutB2,
	float& OutSpeed, bool& bOutSpeedValid)
{
	OutB1 = 0.f;
	OutB2 = 0.f;
	OutSpeed = 0.f;
	bOutSpeedValid = false;

	if (!Mesh)
	{
		return false;
	}

	if (const UUnitBaseAnimInstance* Anim = Cast<UUnitBaseAnimInstance>(Mesh->GetAnimInstance()))
	{
		OutB1 = Anim->CurrentBlendPoint_1;
		OutB2 = Anim->CurrentBlendPoint_2;
		OutSpeed = Anim->MassSpeed;
		bOutSpeedValid = Anim->bMassSpeedValid;
		return true;
	}

	return false;
}

FString ReplayRTS::GetStateName(uint8 StateIndex)
{
	if (const UEnum* Enum = StaticEnum<UnitData::EState>())
	{
		return Enum->GetNameStringByValue(static_cast<int64>(StateIndex));
	}

	return FString::FromInt(StateIndex);
}

bool ReplayRTS::FetchISMAnimRow(UClass* RecordedClass, uint8 AnimStateIndex,
	float& OutStateValue, float& OutTransitionRate, float& OutStartFrame, float& OutEndFrame, float& OutPlayRate)
{
	if (!RecordedClass)
	{
		return false;
	}

	const AMassUnitBase* CDO = RecordedClass->GetDefaultObject<AMassUnitBase>();
	if (!CDO || !CDO->ISMAnimationDataTable)
	{
		return false;
	}

	const TEnumAsByte<UnitData::EState> Gesucht = static_cast<UnitData::EState>(AnimStateIndex);

	const FISMAnimationData* Treffer = nullptr;
	const FISMAnimationData* IdleZeile = nullptr;

	for (const TPair<FName, uint8*>& Eintrag : CDO->ISMAnimationDataTable->GetRowMap())
	{
		const FISMAnimationData* Zeile = reinterpret_cast<const FISMAnimationData*>(Eintrag.Value);
		if (!Zeile)
		{
			continue;
		}
		if (Zeile->AnimState == Gesucht)
		{
			Treffer = Zeile;
			break;
		}
		if (Zeile->AnimState == UnitData::Idle)
		{
			IdleZeile = Zeile;
		}
	}

	// Dieselbe Rueckfallregel wie im Spiel: lieber die Idle-Zeile als gar keine. Zustaende wie
	// Rooted oder Pause haben oft keine eigene Zeile, und ohne Rueckfall bliebe die Einheit auf
	// den Nullwerten stehen - also Frames 0..0 und damit ein Standbild.
	const FISMAnimationData* Genutzt = Treffer ? Treffer : IdleZeile;
	if (!Genutzt)
	{
		return false;
	}

	OutStateValue     = Genutzt->StateCustomDataValue;
	OutTransitionRate = Genutzt->TransitionRate;
	OutStartFrame     = Genutzt->StartFrame;
	OutEndFrame       = Genutzt->EndFrame;
	OutPlayRate       = Genutzt->PlayRate;

	// Wie UUnitAnimationProcessor: der Angriffsclip einer Vertex-Einheit wird im Spiel auf
	// AttackDuration gestreckt (PlayRateRunTimeCalculation). Das Replay nahm bisher das Tempo aus
	// der Tabelle - der Angriff lief dort sichtbar schneller oder langsamer als im Spiel.
	// 30 = VATBildrate des Prozessors (TimeMultiplier in Mat_Master_Skin_VAT).
	const AUnitBase* UnitCDO = Cast<AUnitBase>(CDO);
	if (UnitCDO && Gesucht == UnitData::Attack && UnitCDO->PlayRateRunTimeCalculation
		&& UnitCDO->AttackDuration > KINDA_SMALL_NUMBER)
	{
		const float Frames = Genutzt->EndFrame - Genutzt->StartFrame;
		if (Frames > KINDA_SMALL_NUMBER)
		{
			OutPlayRate = Frames / (30.f * UnitCDO->AttackDuration);
		}
	}
	return true;
}

int32 ReplayRTS::RebuildAreaDecals(AActor* ProxyActor, const TArray<const UActorComponent*>& Templates)
{
	USceneComponent* Wurzel = IsValid(ProxyActor) ? ProxyActor->GetRootComponent() : nullptr;
	if (!Wurzel)
	{
		return 0;
	}

	int32 Angelegt = 0;
	for (const UActorComponent* Vorlage : Templates)
	{
		const UAreaDecalComponent* DecalVorlage = Cast<const UAreaDecalComponent>(Vorlage);
		if (!DecalVorlage)
		{
			continue;
		}

		// NewObject MIT Vorlage kopiert saemtliche Eigenschaften - also Zieltextur, Writer-Material,
		// Maschengroesse und Radiusgrenzen. Genau die entscheiden, wie der Creep aussieht; sie von
		// Hand zu uebertragen hiesse, jede spaeter dazukommende Einstellung zu vergessen.
		UAreaDecalComponent* Neu = NewObject<UAreaDecalComponent>(
			ProxyActor, UAreaDecalComponent::StaticClass(), NAME_None, RF_NoFlags,
			const_cast<UAreaDecalComponent*>(DecalVorlage));
		if (!Neu)
		{
			continue;
		}

		Neu->SetupAttachment(Wurzel);
		Neu->SetRelativeTransform(DecalVorlage->GetRelativeTransform());
		// RegisterComponent zieht in einer bereits laufenden Welt BeginPlay selbst nach - und genau
		// dort entsteht der RVT-Writer, ohne den nichts gemalt wird.
		//
		// Das neue Decal faengt von selbst STUMM an und muss nicht eigens abgeschaltet werden:
		// UpdateDecalVisuals schaltet den Writer nur bei CurrentDecalRadius > 0.1 sichtbar, und
		// dieses Feld ist Transient, steht auf einer Vorlage also auf null. Erst
		// PushAreaDecalRadius/ApplyReplayState weckt es. Wichtig fuer Stellvertreter von EINHEITEN,
		// deren Klasse ebenfalls ein Flaechen-Decal traegt - die bekaemen sonst hier einen
		// Creep-Fleck, den die Aufzeichnung nie gesehen hat.
		Neu->RegisterComponent();
		++Angelegt;
	}

	return Angelegt;
}

float ReplayRTS::GetAreaDecalRadius(const AActor* Actor)
{
	if (!IsValid(Actor))
	{
		return 0.f;
	}

	float Groesster = 0.f;
	TInlineComponentArray<UAreaDecalComponent*> Decals;
	Actor->GetComponents(Decals);
	for (const UAreaDecalComponent* Decal : Decals)
	{
		if (IsValid(Decal))
		{
			Groesster = FMath::Max(Groesster, Decal->GetCurrentDecalRadius());
		}
	}

	return Groesster;
}

void ReplayRTS::PushAreaDecalRadius(AActor* ProxyActor, float Radius)
{
	if (!IsValid(ProxyActor) || Radius <= 0.f)
	{
		return;
	}

	TInlineComponentArray<UAreaDecalComponent*> Decals;
	ProxyActor->GetComponents(Decals);
	for (UAreaDecalComponent* Decal : Decals)
	{
		if (IsValid(Decal))
		{
			Decal->ApplyReplayState(Radius);
		}
	}
}

bool ReplayRTS::PushLiveUnitVisual(AActor* Actor, bool bVisible)
{
	if (!IsValid(Actor))
	{
		return false;
	}

	// Flaechen-Decals zuerst, und zwar unabhaengig davon, ob der Aktor eine Einheit ist.
	//
	// Der Creep der Xeno schreibt ueber UAreaDecalComponent in eine Runtime Virtual Texture. Dieser
	// Weg haengt NICHT an der Sichtbarkeit des Aktors: das Schreibprimitiv rendert mit
	// VirtualTextureRenderPassType::Exclusive am Hauptdurchgang vorbei und traegt ohnehin dauerhaft
	// bHiddenInGame. SetActorHiddenInGame laesst es deshalb unberuehrt weitermalen - der Creep des
	// LAUFENDEN Spiels lag waehrend der ganzen Wiedergabe unter dem Replay.
	bool bTouchedDecal = false;
	TInlineComponentArray<UAreaDecalComponent*> AreaDecals;
	Actor->GetComponents(AreaDecals);
	for (UAreaDecalComponent* AreaDecal : AreaDecals)
	{
		if (IsValid(AreaDecal))
		{
			AreaDecal->SetVirtualTextureWritingEnabled(bVisible);
			bTouchedDecal = true;
		}
	}

	APerformanceUnit* Einheit = Cast<APerformanceUnit>(Actor);
	if (!Einheit)
	{
		return bTouchedDecal;
	}

	// SetCharacterVisibility rechnet die endgueltige Sichtbarkeit selbst aus
	// (ComputeInherentVisibility beruecksichtigt Nebel, Unsichtbarkeit UND IsHidden). Der Parameter
	// steuert nur die Komponenten des Aktors; die gepoolte ISM-Instanz haengt an der Berechnung.
	// Deshalb muss der Aufrufer VORHER SetActorHiddenInGame gesetzt haben - sonst macht der Aufruf
	// die Einheit sofort wieder sichtbar.
	Einheit->SetCharacterVisibility(bVisible);
	return true;
}

void ReplayRTS::GatherVisualOffsets(
	const UWorld* World,
	const TMap<FObjectKey, uint32>& ActorIds,
	TArray<FReplayVisualOffset>& OutOffsets)
{
	UMassEntitySubsystem* EntitySubsystem = World ? World->GetSubsystem<UMassEntitySubsystem>() : nullptr;
	if (!EntitySubsystem)
	{
		return;
	}

	const FMassEntityManager& EntityManager = EntitySubsystem->GetEntityManager();

	for (TActorIterator<AMassUnitBase> It(const_cast<UWorld*>(World)); It; ++It)
	{
		AMassUnitBase* Unit = *It;
		if (!IsValid(Unit) || !Unit->MassActorBindingComponent)
		{
			continue;
		}

		const uint32* Id = ActorIds.Find(FObjectKey(Unit));
		if (!Id)
		{
			// Diese Einheit steht nicht in der Aufnahme - dann hat auch niemand einen
			// Stellvertreter, dem der Versatz gelten koennte.
			continue;
		}

		const FMassEntityHandle Entity = Unit->MassActorBindingComponent->GetEntityHandle();
		if (!Entity.IsValid() || !EntityManager.IsEntityValid(Entity))
		{
			continue;
		}

		const FMassUnitVisualFragment* Visual = EntityManager.GetFragmentDataPtr<FMassUnitVisualFragment>(Entity);
		if (!Visual)
		{
			continue;
		}

		for (int32 i = 0; i < Visual->VisualInstances.Num() && i < 255; ++i)
		{
			const FMassUnitVisualInstance& Instanz = Visual->VisualInstances[i];

			// Nur Abweichungen. Die Ruhelage baut der Stellvertreter ohnehin aus der Klasse nach;
			// sie jedes Bild mitzuschreiben waere reine Wiederholung.
			if (Instanz.CurrentRelativeTransform.Equals(Instanz.BaseOffset, 0.01f))
			{
				continue;
			}

			FReplayVisualOffset Versatz;
			Versatz.ActorId = *Id;
			Versatz.InstanceIndex = static_cast<uint8>(i);
			Versatz.Location = FVector3f(Instanz.CurrentRelativeTransform.GetLocation());
			Versatz.Rotation = FQuat4f(Instanz.CurrentRelativeTransform.GetRotation());
			Versatz.Scale = FVector3f(Instanz.CurrentRelativeTransform.GetScale3D());
			OutOffsets.Add(Versatz);
		}
	}
}

bool ReplayRTS::RestoreGameInput(const UWorld* World)
{
	APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
	if (!PC)
	{
		return false;
	}

	// GameAndUI statt GameOnly: die Bedienleiste des Replays muss weiter anklickbar bleiben.
	FInputModeGameAndUI Modus;
	Modus.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
	Modus.SetHideCursorDuringCapture(false);
	PC->SetInputMode(Modus);
	PC->bShowMouseCursor = true;

	// Und die Kamerasperre loesen, die der Spielmodus beim Spielende setzt.
	bool bSperreGeloest = false;
	if (ACameraControllerBase* Kamera = Cast<ACameraControllerBase>(PC))
	{
		if (Kamera->CameraBase)
		{
			bSperreGeloest = Kamera->CameraBase->BlockControls;
			Kamera->CameraBase->BlockControls = false;
		}
	}

	// Beide Teile getrennt melden: "WASD geht nicht" kann am Eingabemodus liegen oder an der
	// Kamerasperre, und die beiden werden an verschiedenen Stellen gesetzt.
	UE_LOG(LogReplayModule, Display,
		TEXT("Eingabe freigegeben: Modus auf GameAndUI, Kamerasperre %s."),
		bSperreGeloest ? TEXT("war gesetzt und wurde geloest") : TEXT("war offen"));
	return true;
}

void ReplayRTS::GetPooledVisualComponentNames(const AActor* Actor, TArray<FName>& OutNames)
{
	OutNames.Reset();

	// Die Energiewand zeichnet seit dem Batch-Umbau ueber ein GEMEINSAMES ISM des
	// UEnergyWallBatchSubsystem und schaltet ihre eigenen drei Komponenten auf unsichtbar. Ohne
	// diesen Zweig faende der Rekorder an einer Wand keine sichtbare Meshkomponente mehr und wuerde
	// ihr Aussehen nie festhalten - das Replay fiele auf das Raten am Klassenstandard zurueck.
	if (const AEnergyWall* Wand = Cast<AEnergyWall>(Actor))
	{
		auto NimmWand = [&OutNames](const UInstancedStaticMeshComponent* Komponente)
		{
			if (IsValid(Komponente) && Komponente->GetStaticMesh()
				&& !Komponente->GetName().StartsWith(TEXT("TRASH_")))
			{
				OutNames.AddUnique(Komponente->GetFName());
			}
		};

		NimmWand(Wand->ShieldISM);
		NimmWand(Wand->TopRodISM);
		NimmWand(Wand->BottomRodISM);
		return;
	}

	const AMassUnitBase* Unit = Cast<AMassUnitBase>(Actor);
	if (!Unit)
	{
		return;
	}

	// Die HAUPT-ISM zuerst: der Stellvertreter macht aus der ersten die primaere und haengt jede
	// weitere daneben. Andersherum stuende das Beiwerk vorn.
	auto Nimm = [&OutNames](const UInstancedStaticMeshComponent* Komponente)
	{
		if (!IsValid(Komponente) || !Komponente->GetStaticMesh())
		{
			return;
		}

		// Leichen aus einem erneut gelaufenen Konstruktionsskript ueberspringen. AdditionalISMComponents
		// haelt sie weiter, obwohl die Engine sie schon in TRASH_... umbenannt und zum Abraeumen
		// vorgemerkt hat; im Messlauf stand beim Nuclear ein TRASH_InstancedStaticMeshComponent_0
		// zwischen Depot und Rakete. Aufloesen laesst sich der Name spaeter nie.
		if (Komponente->GetName().StartsWith(TEXT("TRASH_")))
		{
			return;
		}

		OutNames.AddUnique(Komponente->GetFName());
	};

	Nimm(Unit->ISMComponent);

	for (const UInstancedStaticMeshComponent* Zusatz : Unit->AdditionalISMComponents)
	{
		Nimm(Zusatz);
	}
}

float ReplayRTS::GetClassSightRadius(UClass* RecordedClass)
{
	const AActor* CDO = RecordedClass ? RecordedClass->GetDefaultObject<AActor>() : nullptr;
	if (!CDO)
	{
		return 0.f;
	}

	if (const UMassActorBindingComponent* Bindung = CDO->FindComponentByClass<UMassActorBindingComponent>())
	{
		return Bindung->SightRadius;
	}

	// Blueprint-Klassen tragen ihre Komponenten nicht am Klassenstandard, sondern in den
	// Vorlagen der Klasse. Ohne diesen zweiten Blick kaeme bei jeder BP-Einheit 0 heraus.
	for (UClass* Klasse = RecordedClass; Klasse; Klasse = Klasse->GetSuperClass())
	{
		const UBlueprintGeneratedClass* BPKlasse = Cast<UBlueprintGeneratedClass>(Klasse);
		if (!BPKlasse)
		{
			continue;
		}

		for (const USCS_Node* Knoten : BPKlasse->SimpleConstructionScript
			? BPKlasse->SimpleConstructionScript->GetAllNodes() : TArray<USCS_Node*>())
		{
			if (const UMassActorBindingComponent* Vorlage =
				Cast<UMassActorBindingComponent>(Knoten ? Knoten->ComponentTemplate : nullptr))
			{
				return Vorlage->SightRadius;
			}
		}
	}

	return 0.f;
}

int32 ReplayRTS::FeedFogOfWar(UWorld* World, const TArray<FVector>& Positions, const TArray<float>& Radii)
{
	if (!World)
	{
		return 0;
	}

	const int32 Anzahl = FMath::Min(Positions.Num(), Radii.Num());

	TArray<FVector_NetQuantize> Orte;
	TArray<float> Weiten;
	Orte.Reserve(Anzahl);
	Weiten.Reserve(Anzahl);

	for (int32 i = 0; i < Anzahl; ++i)
	{
		Orte.Add(FVector_NetQuantize(Positions[i]));
		Weiten.Add(Radii[i]);
	}

	int32 Gespeist = 0;
	for (TActorIterator<AFogActor> It(World); It; ++It)
	{
		AFogActor* Nebel = *It;
		if (!IsValid(Nebel))
		{
			continue;
		}

		// Jeder Kreis bekommt die Teamnummer DIESES Nebelaktors. Der Teamfilter in
		// UpdateFogMaskWithCircles_Local vergleicht genau damit und laesst so jede Einheit durch,
		// egal welcher Fraktion sie in der Partie angehoerte.
		TArray<uint8> Teams;
		Teams.Init(static_cast<uint8>(FMath::Clamp(Nebel->TeamId, 0, 255)), Orte.Num());

		Nebel->UpdateFogMaskWithCircles_Local(Orte, Weiten, Teams);
		++Gespeist;
	}

	return Gespeist;
}

bool ReplayRTS::EnsureFogReady(UWorld* World)
{
	if (!World)
	{
		return false;
	}

	bool bBereit = false;
	for (TActorIterator<AFogActor> It(World); It; ++It)
	{
		AFogActor* Nebel = *It;
		if (!IsValid(Nebel))
		{
			continue;
		}

		// Beides ist bei mehrfachem Aufruf harmlos: InitFogMaskTexture legt die Textur an, wenn
		// keine da ist, und InitializeFogPostProcess setzt das Material auf die Komponente.
		Nebel->InitFogMaskTexture();
		Nebel->InitializeFogPostProcess();

		// Ab jetzt zeichnet die Wiedergabe die Maske. Die lebenden Einheiten muessen draussen
		// bleiben, sonst schreiben zwei Quellen abwechselnd hinein - das war das Flackern nach
		// "Aufgeben" und "Replay ansehen".
		Nebel->bExternalFogSource = true;

		if (UPostProcessComponent* PP = Nebel->PostProcessComponent)
		{
			PP->bEnabled = true;
			bBereit = true;
		}
	}

	return bBereit;
}

void ReplayRTS::GatherProjectileEffectComponents(const UWorld* World,
	TArray<UFXSystemComponent*>& OutComponents)
{
	OutComponents.Reset();
	if (!World)
	{
		return;
	}

	UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
	if (!EntitySubsystem)
	{
		return;
	}

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

	FMassEntityQuery Query(EntityManager.AsShared());
	Query.AddRequirement<FMassProjectileVisualFragment>(EMassFragmentAccess::ReadOnly);

	FMassExecutionContext Context(EntityManager);
	Query.ForEachEntityChunk(Context, [&OutComponents](FMassExecutionContext& ChunkContext)
	{
		const TConstArrayView<FMassProjectileVisualFragment> Visuals =
			ChunkContext.GetFragmentView<FMassProjectileVisualFragment>();

		for (int32 i = 0; i < ChunkContext.GetNumEntities(); ++i)
		{
			if (UNiagaraComponent* A = Visuals[i].Niagara_A.Get())
			{
				OutComponents.Add(A);
			}
			if (UNiagaraComponent* B = Visuals[i].Niagara_B.Get())
			{
				OutComponents.Add(B);
			}
		}
	});
}

void ReplayRTS::ReleaseFog(UWorld* World)
{
	if (!World)
	{
		return;
	}

	for (TActorIterator<AFogActor> It(World); It; ++It)
	{
		if (IsValid(*It))
		{
			It->bExternalFogSource = false;
		}
	}
}

UMaterialInterface* ReplayRTS::GetWorkAreaBuildMaterial(UClass* RecordedClass)
{
	const AWorkArea* CDO = RecordedClass ? RecordedClass->GetDefaultObject<AWorkArea>() : nullptr;
	if (!CDO)
	{
		return nullptr;
	}

	// nullptr ist hier KEIN Fehlschlag, sondern der Normalfall.
	//
	// Gemessen am 08.09.2026: BuildMaterial ist auf saemtlichen WorkArea-Klassen des Projekts nicht
	// gesetzt. AWorkArea::SetupMID faellt dann auf das Material des Meshes zurueck
	// (SourceMaterial = BuildMaterial ? BuildMaterial : Mesh->GetMaterial(0)), und genau das muss
	// der Stellvertreter auch tun. Die erste Fassung verlangte ein gesetztes BuildMaterial und lief
	// deshalb nie an - der Baufortschritt fehlte im Replay vollstaendig.
	return CDO->BuildMaterial;
}

bool ReplayRTS::GatherPlayerResources(const UWorld* World, int32 TeamId, TArray<float>& OutResources)
{
	OutResources.Reset();

	const AResourceGameState* GameState = World ? World->GetGameState<AResourceGameState>() : nullptr;
	if (!GameState)
	{
		return false;
	}

	// Die Aufnahme kennt ihr Team aus dem Minimap-Aufbau, und der liefert nicht immer eines - in
	// einem Kommandozeilenlauf steht dort -1. Dann direkt beim Spielercontroller nachfragen, statt
	// die Ressourcen kommentarlos wegzulassen.
	if (TeamId < 0)
	{
		TeamId = GetLocalTeamId(World);
	}

	if (TeamId < 0)
	{
		return false;
	}

	// TeamResources ist nach RESSOURCENART aufgeteilt, und erst INNERHALB eines Eintrags steht ein
	// Wert je Team. Wer das verwechselt, liest den Vorrat einer fremden Fraktion.
	OutResources.Reserve(GameState->TeamResources.Num());
	for (const FResourceArray& Art : GameState->TeamResources)
	{
		OutResources.Add(Art.Resources.IsValidIndex(TeamId) ? Art.Resources[TeamId] : 0.f);
	}

	return OutResources.Num() > 0;
}

bool ReplayRTS::PushPlayerResources(const UWorld* World, int32 TeamId, const TArray<float>& Resources)
{
	AResourceGameState* GameState = World ? World->GetGameState<AResourceGameState>() : nullptr;
	if (!GameState || Resources.Num() == 0)
	{
		return false;
	}

	// Dieselbe Rueckfallebene wie beim Lesen. Sie hier zu vergessen war genau der Grund, warum die
	// Anzeige im Messlauf 363 statt der aufgezeichneten 171 zeigte: gelesen wurde mit dem
	// nachgeschlagenen Team, geschrieben mit der -1 aus der Aufnahme, und das war ein stiller
	// Fehlschlag.
	if (TeamId < 0)
	{
		TeamId = GetLocalTeamId(World);
	}

	if (TeamId < 0)
	{
		return false;
	}

	// Ueber SetTeamResources statt direkt ins Feld: das ist der Weg, den auch das Spiel geht, und
	// er stoesst die Anzeige an. Ein direkter Schreibvorgang aendert die Zahlen, ohne dass jemand
	// davon erfaehrt - die Anzeige bliebe dann bis zur naechsten Aenderung auf dem alten Stand.
	TArray<FResourceArray> Kopie = GameState->TeamResources;
	for (int32 i = 0; i < Kopie.Num() && i < Resources.Num(); ++i)
	{
		if (Kopie[i].Resources.IsValidIndex(TeamId))
		{
			Kopie[i].Resources[TeamId] = Resources[i];
		}
	}

	GameState->SetTeamResources(Kopie);
	return true;
}

bool ReplayRTS::IsMatchOverScreenVisible(const UWorld* World)
{
	if (!World)
	{
		return false;
	}

	// RTSUnitTemplate creates its win/lose widget from a Blueprint class the project configures, so
	// there is no delegate to bind to on the client. Spotting the widget in the viewport is the one
	// hook that works for both outcomes without touching that plugin.
	for (TObjectIterator<UWinLoseWidget> It; It; ++It)
	{
		UWinLoseWidget* Widget = *It;
		if (!IsValid(Widget) || Widget->HasAnyFlags(RF_ClassDefaultObject))
		{
			continue;
		}

		if (Widget->GetWorld() == World && Widget->IsInViewport())
		{
			return true;
		}
	}

	return false;
}

void ReplayRTS::GatherRoads(const UWorld* World, FReplayRecording& Recording, TMap<FObjectKey, int32>& RoadIndices, TArray<int32>& OutRoads)
{
	if (!World)
	{
		return;
	}

	for (TActorIterator<ALogisticsRoad> It(World); It; ++It)
	{
		const ALogisticsRoad* Road = *It;
		// Nachgebaute Strassen einer laufenden Wiedergabe gehoeren nicht zur Partie.
		if (!IsValid(Road) || Road->bReplayRoad || Road->GroundPoints.Num() < 2)
		{
			continue;
		}
		// Eine Strasse, die gerade wieder aufgenommen wird, liegt fuer das Replay nicht mehr: so beginnt der
		// Nachbau sein Einziehen im selben Moment wie das Spiel, statt sie bis zum Ende voll zu zeigen.
		const ALogisticsPipeline* Pipe = Cast<ALogisticsPipeline>(Road);
		if (Road->RoadRetractStartTime >= 0.0 || (Pipe && Pipe->RetractStartTime >= 0.0))
		{
			continue;
		}

		const FObjectKey Key(Road);
		int32 Index = INDEX_NONE;
		if (const int32* Known = RoadIndices.Find(Key))
		{
			Index = *Known;
		}
		else
		{
			FReplayRoadShape Shape;
			Shape.RoadClass = FSoftClassPath(Road->GetClass());
			Shape.TeamId = Road->TeamId;
			Shape.bSupplyRoad = Road->bIsSupplyRoad;
			Shape.bHasGroundLane = Road->bHasGroundLane;
			Shape.AirHeight = Road->AirHeight;
			Shape.Points.Reserve(Road->GroundPoints.Num());
			for (const FVector& Point : Road->GroundPoints)
			{
				Shape.Points.Add(FVector3f(Point));
			}
			if (IsValid(Road->SourceBase))
			{
				Shape.SourceCentre = FVector3f(Road->SourceBase->GetActorLocation());
				Shape.SourceRadius = ULogisticsSubsystem::GetBaseRadius(Road->SourceBase);
			}
			if (IsValid(Road->SinkBase))
			{
				Shape.SinkCentre = FVector3f(Road->SinkBase->GetActorLocation());
				Shape.SinkRadius = ULogisticsSubsystem::GetBaseRadius(Road->SinkBase);
			}
			Shape.OrderTime = Road->RoadOrderTime;
			Index = Recording.Roads.Add(MoveTemp(Shape));
			RoadIndices.Add(Key, Index);
		}
		OutRoads.Add(Index);
	}
}

AActor* ReplayRTS::SpawnReplayRoad(UWorld* World, const FReplayRoadShape& Shape, bool bGrow)
{
	UClass* RoadClass = Shape.RoadClass.TryLoadClass<ALogisticsRoad>();
	if (!World || !RoadClass || Shape.Points.Num() < 2)
	{
		return nullptr;
	}

	TArray<FVector> Points;
	Points.Reserve(Shape.Points.Num() + 4);
	for (const FVector3f& Point : Shape.Points)
	{
		Points.Add(FVector(Point));
	}

	// Die Enden wie im Spiel verlaengern (ALogisticsRoad::RebuildVisuals / ALogisticsPipeline::BuildCenterLine):
	// das Spiel nimmt dafuer die Gebaeude, der Nachbau hat keine - also Kante und Mitte aus der Aufnahme.
	// Pipeline: bis zur Mitte. Strasse als RVT/Decal: bis zur Kante, als RVT unter dem Gebaeude bis zur Mitte -
	// dort endet sie verdeckt vom Gebaeude, und dort ueberlappen und verschmelzen die Strassen eines Gebaeudes.
	// Die Punkte gehen in die Bodenlinie ein; der Nachbau legt sie wie alle anderen auf den Boden.
	const ALogisticsRoad* Defaults = RoadClass->GetDefaultObject<ALogisticsRoad>();
	const bool bPipe = RoadClass->IsChildOf(ALogisticsPipeline::StaticClass());
	const bool bStrip = Defaults && Shape.bHasGroundLane && (Defaults->bGroundLaneAsRVT || Defaults->bGroundLaneAsDecal);
	const bool bUnder = Defaults && Defaults->bGroundLaneAsRVT && Defaults->bRVTRunUnderBuildings;
	auto EndPoints = [&](const FVector3f& InCentre, float Radius, const FVector& LaneEnd, TArray<FVector>& Out)
	{
		const FVector Centre(InCentre.X, InCentre.Y, LaneEnd.Z);
		if (Radius < 0.f || FVector::Dist2D(Centre, LaneEnd) < 1.f)
		{
			return;
		}
		if (bPipe)
		{
			Out.Add(Centre);
			return;
		}
		if (!bStrip)
		{
			return;
		}
		FVector ToBase = Centre - LaneEnd;
		ToBase.Z = 0.f;
		const float Gap = ToBase.Size() - Radius;
		if (Gap > 1.f)
		{
			Out.Add(LaneEnd + ToBase.GetSafeNormal() * Gap);
		}
		if (bUnder)
		{
			Out.Add(Centre);
		}
	};
	// Quellende: in Laufrichtung von der Mitte zur Spur, also verkehrt herum vorn einfuegen.
	TArray<FVector> Head;
	EndPoints(Shape.SourceCentre, Shape.SourceRadius, Points[0], Head);
	for (const FVector& P : Head)
	{
		Points.Insert(P, 0);
	}
	TArray<FVector> Tail;
	EndPoints(Shape.SinkCentre, Shape.SinkRadius, Points.Last(), Tail);
	Points.Append(Tail);

	// Deferred, damit die Replikation aus ist, bevor die Strasse ins Spiel kommt: auf einem Server
	// ginge sie sonst an die Clients, die ihr Replay selbst abspielen und die Strasse doppelt saehen.
	ALogisticsRoad* Road = World->SpawnActorDeferred<ALogisticsRoad>(RoadClass, FTransform(Points[0]), nullptr, nullptr,
		ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
	if (!Road)
	{
		return nullptr;
	}
	Road->SetReplicates(false);
	Road->bReplayRoad = true;
	// Der Zuschauer sieht alle Teams (auch die Einheiten werden ihm alle gezeigt) - sonst blieben die
	// Strassen und Pipelines jedes fremden Teams unsichtbar.
	Road->bOnlyVisibleToOwnTeam = false;
	// Die Reihenfolge aus dem Spiel: beim Verschmelzen bleibt dieselbe Strasse liegen wie dort.
	if (Shape.OrderTime >= 0.0)
	{
		Road->RoadOrderTime = Shape.OrderTime;
	}
	Road->FinishSpawning(FTransform(Points[0]));
	Road->InitializeReplayRoad(Shape.TeamId, Points, Shape.bHasGroundLane, Shape.AirHeight, Shape.bSupplyRoad, bGrow);
	return Road;
}

void ReplayRTS::KeepLiveWorldRunning(UWorld* World)
{
	if (!World || !World->IsPaused())
	{
		return;
	}
	// Die Talentpause ordentlich beenden - sie raeumt dabei auch Countdown und Baum weg.
	if (AUpgradeGameState* Upgrades = World->GetGameState<AUpgradeGameState>())
	{
		if (Upgrades->IsTalentPauseActive())
		{
			Upgrades->EndTalentPause(TEXT("Replay laeuft"));
		}
	}
	// Alles andere (Menue, Startauswahl) haelt das Replay ebenfalls an - im Replay gibt es aber nur
	// die eigene Pause der Wiedergabe.
	if (World->IsPaused())
	{
		if (AWorldSettings* Settings = World->GetWorldSettings())
		{
			if (Settings->GetPauserPlayerState() != nullptr)
			{
				UE_LOG(LogReplayModule, Log, TEXT("Lebende Welt war pausiert - fuer das Replay wieder freigegeben."));
				Settings->SetPauserPlayerState(nullptr);
			}
		}
	}
}

void ReplayRTS::SetLiveRoadsHidden(UWorld* World, bool bHidden)
{
	if (!World)
	{
		return;
	}
	for (TActorIterator<ALogisticsRoad> It(World); It; ++It)
	{
		if (IsValid(*It) && !It->bReplayRoad)
		{
			It->SetHiddenForReplay(bHidden);
		}
	}
}

void ReplayRTS::RetireReplayRoad(AActor* Road)
{
	ALogisticsRoad* Logistics = Cast<ALogisticsRoad>(Road);
	if (Logistics && Logistics->bReplayRoad)
	{
		Logistics->Retire();
	}
	else if (IsValid(Road))
	{
		Road->Destroy();
	}
}

void ReplayRTS::GatherUnitStats(const UWorld* World, const TMap<FObjectKey, uint32>& ActorIds, float TimeSeconds,
	TMap<uint32, FReplayUnitStats>& LastById, TArray<FReplayUnitStats>& OutStats)
{
	if (!World)
	{
		return;
	}
	for (TActorIterator<AUnitBase> It(const_cast<UWorld*>(World)); It; ++It)
	{
		const AUnitBase* Unit = *It;
		const uint32* Id = IsValid(Unit) ? ActorIds.Find(FObjectKey(Unit)) : nullptr;
		FUnitStatsValues Werte;
		if (!Id || !UUnitStatsTooltipWidget::CaptureUnitStats(Unit, Werte))
		{
			continue;
		}

		FReplayUnitStats Neu;
		Neu.TimeSeconds = TimeSeconds;
		Neu.ActorId = *Id;
		Neu.MaxHealth = Werte.MaxHealth;
		Neu.Shield = Werte.Shield;
		Neu.MaxShield = Werte.MaxShield;
		Neu.AttackDamage = Werte.AttackDamage;
		Neu.AttackInterval = Werte.AttackInterval;
		Neu.Range = Werte.Range;
		Neu.RunSpeed = Werte.RunSpeed;
		Neu.Armor = Werte.Armor;
		Neu.MagicResistance = Werte.MagicResistance;
		Neu.Stamina = Werte.Stamina;
		Neu.AttackPower = Werte.AttackPower;
		Neu.Willpower = Werte.Willpower;
		Neu.Haste = Werte.Haste;
		Neu.HealthRegeneration = Werte.HealthRegeneration;
		for (const TSubclassOf<UGameplayAbilityBase>& Auto : Werte.AutoAbilities)
		{
			Neu.AutoAbilities.Add(FSoftClassPath(Auto.Get()));
		}

		FReplayUnitStats* Alt = LastById.Find(*Id);
		if (Alt && Alt->GleicheWerte(Neu))
		{
			continue;
		}
		LastById.Add(*Id, Neu);
		OutStats.Add(Neu);
	}
}

namespace
{
	FUnitStatsValues KartenWerte(const FReplayUnitStats* Stats, float HealthFraction)
	{
		FUnitStatsValues Werte;
		if (!Stats)
		{
			// Aeltere Aufnahme ohne Kartenwerte: wenigstens die Lebenspunkte in Prozent.
			Werte.MaxHealth = 100.f;
			Werte.Health = FMath::Clamp(HealthFraction, 0.f, 1.f) * 100.f;
			return Werte;
		}
		Werte.MaxHealth = Stats->MaxHealth;
		Werte.Health = FMath::Clamp(HealthFraction, 0.f, 1.f) * Stats->MaxHealth;
		Werte.Shield = Stats->Shield;
		Werte.MaxShield = Stats->MaxShield;
		Werte.AttackDamage = Stats->AttackDamage;
		Werte.AttackInterval = Stats->AttackInterval;
		Werte.Range = Stats->Range;
		Werte.RunSpeed = Stats->RunSpeed;
		Werte.Armor = Stats->Armor;
		Werte.MagicResistance = Stats->MagicResistance;
		Werte.Stamina = Stats->Stamina;
		Werte.AttackPower = Stats->AttackPower;
		Werte.Willpower = Stats->Willpower;
		Werte.Haste = Stats->Haste;
		Werte.HealthRegeneration = Stats->HealthRegeneration;
		for (const FSoftClassPath& Path : Stats->AutoAbilities)
		{
			if (UClass* Klasse = Path.TryLoadClass<UGameplayAbilityBase>())
			{
				Werte.AutoAbilities.Add(Klasse);
			}
		}
		return Werte;
	}

	ACustomControllerBase* SpielController(UWorld* World)
	{
		return World ? Cast<ACustomControllerBase>(World->GetFirstPlayerController()) : nullptr;
	}
}

bool ReplayRTS::ShowProxyCard(UWorld* World, UClass* RecordedClass, const FReplayUnitStats* Stats, float HealthFraction, AActor* Proxy)
{
	ACustomControllerBase* PC = SpielController(World);
	TSubclassOf<AUnitBase> Klasse = RecordedClass && RecordedClass->IsChildOf(AUnitBase::StaticClass()) ? RecordedClass : nullptr;
	return PC && PC->ShowUnitStatsPopupForSnapshot(Klasse, KartenWerte(Stats, HealthFraction), Proxy) != nullptr;
}

void ReplayRTS::UpdateProxyCard(UWorld* World, const FReplayUnitStats* Stats, float HealthFraction)
{
	ACustomControllerBase* PC = SpielController(World);
	if (PC && PC->UnitStatsPopup && PC->UnitStatsPopup->IsInViewport())
	{
		PC->UnitStatsPopup->UpdateStatsSnapshot(KartenWerte(Stats, HealthFraction));
	}
}

void ReplayRTS::HideProxyCard(UWorld* World)
{
	if (ACustomControllerBase* PC = SpielController(World))
	{
		PC->HideUnitStatsPopup();
	}
}

void ReplayRTS::SetReplayViewing(UWorld* World, bool bViewing)
{
	if (ACustomControllerBase* PC = SpielController(World))
	{
		PC->bReplayViewing = bViewing;
		// Eine Karte aus der Partie (oder aus dem Replay) ueberlebt den Wechsel nicht.
		PC->HideUnitStatsPopup();
	}
}

#else // WITH_RTSUNITTEMPLATE

bool ReplayRTS::IsAvailable()
{
	return false;
}

bool ReplayRTS::ResolveRecordingSetup(const UWorld*, FVector2D&, FVector2D&, FReplayStyle&, int32&, UTexture2D*&)
{
	return false;
}

bool ReplayRTS::TryFetchBackgroundPixels(const UWorld*, TArray<FColor>&, int32& OutSize)
{
	OutSize = 0;
	return false;
}

void ReplayRTS::GatherUnitDots(const UWorld*, const FReplayRecording&, EReplayVisibilityMode, int32, TArray<FReplayDot>&)
{
}

void ReplayRTS::GatherUnitStates(const UWorld*, FReplayRecording&, int32, TMap<FObjectKey, uint32>&, uint32&, TArray<FReplayActorState>&)
{
}

void ReplayRTS::GatherWorkAreas(const UWorld*, FReplayRecording&, int32, TMap<FObjectKey, uint32>&, uint32&, TArray<FReplayWorkAreaState>&)
{
}

void ReplayRTS::GatherProjectiles(const UWorld*, FReplayRecording&, int32, TArray<FReplayProjectileState>&)
{
}

bool ReplayRTS::ApplyAnimState(USkeletalMeshComponent*, uint8, float, float, float, float, float)
{
	return false;
}

uint8 ReplayRTS::ReadAnimState(USkeletalMeshComponent*)
{
	return 255;
}

bool ReplayRTS::ReadBlendPoints(USkeletalMeshComponent*, float& OutB1, float& OutB2, float& OutSpeed, bool& bOutSpeedValid)
{
	OutB1 = 0.f;
	OutB2 = 0.f;
	OutSpeed = 0.f;
	bOutSpeedValid = false;
	return false;
}

FString ReplayRTS::GetStateName(uint8 StateIndex)
{
	return FString::FromInt(StateIndex);
}

bool ReplayRTS::FetchISMAnimRow(UClass*, uint8, float&, float&, float&, float&, float&)
{
	return false;
}

bool ReplayRTS::PushLiveUnitVisual(AActor*, bool)
{
	return false;
}

void ReplayRTS::GatherVisualOffsets(const UWorld*, const TMap<FObjectKey, uint32>&, TArray<FReplayVisualOffset>&)
{
}

bool ReplayRTS::RestoreGameInput(const UWorld*)
{
	return false;
}

void ReplayRTS::GetPooledVisualComponentNames(const AActor*, TArray<FName>& OutNames)
{
	OutNames.Reset();
}

float ReplayRTS::GetClassSightRadius(UClass*)
{
	return 0.f;
}

int32 ReplayRTS::FeedFogOfWar(UWorld*, const TArray<FVector>&, const TArray<float>&)
{
	return 0;
}

bool ReplayRTS::EnsureFogReady(UWorld*)
{
	return false;
}

void ReplayRTS::ReleaseFog(UWorld*)
{
}

void ReplayRTS::GatherProjectileEffectComponents(const UWorld*, TArray<UFXSystemComponent*>& OutComponents)
{
	OutComponents.Reset();
}

UMaterialInterface* ReplayRTS::GetWorkAreaBuildMaterial(UClass*)
{
	return nullptr;
}

bool ReplayRTS::GatherPlayerResources(const UWorld*, int32, TArray<float>& OutResources)
{
	OutResources.Reset();
	return false;
}

bool ReplayRTS::PushPlayerResources(const UWorld*, int32, const TArray<float>&)
{
	return false;
}

bool ReplayRTS::IsMatchOverScreenVisible(const UWorld*)
{
	return false;
}

void ReplayRTS::GatherRoads(const UWorld*, FReplayRecording&, TMap<FObjectKey, int32>&, TArray<int32>&)
{
}

AActor* ReplayRTS::SpawnReplayRoad(UWorld*, const FReplayRoadShape&, bool)
{
	return nullptr;
}

void ReplayRTS::SetLiveRoadsHidden(UWorld*, bool)
{
}

void ReplayRTS::KeepLiveWorldRunning(UWorld* World)
{
	if (World && World->IsPaused())
	{
		if (AWorldSettings* Settings = World->GetWorldSettings())
		{
			Settings->SetPauserPlayerState(nullptr);
		}
	}
}

void ReplayRTS::RetireReplayRoad(AActor* Road)
{
	if (IsValid(Road))
	{
		Road->Destroy();
	}
}

void ReplayRTS::GatherUnitStats(const UWorld*, const TMap<FObjectKey, uint32>&, float, TMap<uint32, FReplayUnitStats>&, TArray<FReplayUnitStats>&)
{
}

bool ReplayRTS::ShowProxyCard(UWorld*, UClass*, const FReplayUnitStats*, float, AActor*)
{
	return false;
}

void ReplayRTS::UpdateProxyCard(UWorld*, const FReplayUnitStats*, float)
{
}

void ReplayRTS::HideProxyCard(UWorld*)
{
}

void ReplayRTS::SetReplayViewing(UWorld*, bool)
{
}

#endif // WITH_RTSUNITTEMPLATE
