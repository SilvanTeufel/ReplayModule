// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "System/ReplayPlaybackSubsystem.h"
#include "Blueprint/UserWidget.h"
#include "UObject/UObjectIterator.h"

#include "Actors/ReplayProxyActor.h"
#include "Kismet/GameplayStatics.h"
#include "NiagaraFunctionLibrary.h"
#include "NiagaraSystem.h"
#include "NiagaraComponent.h"
#include "Particles/ParticleSystem.h"
// UFXSystemComponent ist die gemeinsame Basis von Niagara und Cascade und wohnt in diesem Header,
// nicht in einem eigenen - deshalb steht er hier, obwohl das Replay kein Cascade spawnt.
#include "Particles/ParticleSystemComponent.h"
#include "Sound/SoundBase.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/PostProcessComponent.h"
#include "Blueprint/ReplayFunctionLibrary.h"
#include "Integration/ReplayRTSIntegration.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "ReplayModule.h"
#include "Settings/ReplayModuleSettings.h"
#include "System/ReplayStorageSubsystem.h"
#include "TimerManager.h"
#include "HAL/IConsoleManager.h"
#include "Framework/Application/SlateApplication.h"

UReplayPlaybackSubsystem* UReplayPlaybackSubsystem::Get(const UObject* WorldContextObject)
{
	if (const UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr)
	{
		return World->GetSubsystem<UReplayPlaybackSubsystem>();
	}

	return nullptr;
}

bool UReplayPlaybackSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
	// Game worlds only - an editor preview world has no player controller to trace from and no
	// business spawning proxies.
	if (const UWorld* World = Cast<UWorld>(Outer))
	{
		return World->IsGameWorld();
	}

	return false;
}

void UReplayPlaybackSubsystem::OnWorldBeginPlay(UWorld& InWorld)
{
	Super::OnWorldBeginPlay(InWorld);

	UReplayStorageSubsystem* Storage = UReplayStorageSubsystem::Get(&InWorld);
	if (!Storage || !Storage->bAutoPlayAfterTravel)
	{
		return;
	}

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();

	// Nicht sofort: Spielercontroller, Kamera und Spielmodus entstehen erst im Laufe der ersten
	// Bilder, und OpenReplayWindow braucht einen Controller. Ohne die Wartezeit passiert schlicht
	// nichts, und zwar lautlos.
	//
	// Der Merker wird ERST in diesem Rueckruf zurueckgesetzt, nicht schon hier. Er ist naemlich
	// zugleich das Signal an den Rekorder, auf dieser Karte gar nicht erst anzufangen - und der
	// bootstrappt in genau den Sekunden, die wir hier abwarten. Ihn vorher zu loeschen liess neben
	// der Wiedergabe eine frische Aufnahme mitlaufen, die das GELADENE Replay im Speicher ersetzt
	// haette; und weil die Wiedergabe alle lebenden Aktoren abraeumt, waere das eine Aufnahme von
	// einer leeren Karte gewesen.
	FTimerHandle Handle;
	InWorld.GetTimerManager().SetTimer(Handle, FTimerDelegate::CreateWeakLambda(this, [this]()
	{
		if (UReplayStorageSubsystem* Speicher = UReplayStorageSubsystem::Get(this))
		{
			Speicher->bAutoPlayAfterTravel = false;
		}

		UE_LOG(LogReplayModule, Log, TEXT("Kartenwechsel abgeschlossen - Wiedergabe wird gestartet."));
		UReplayFunctionLibrary::OpenReplayWindow(this);
	}), FMath::Max(0.1f, Settings->AutoPlayAfterTravelDelay), false);
}

void UReplayPlaybackSubsystem::Deinitialize()
{
	if (bActive)
	{
		EndPlayback();
	}

	Super::Deinitialize();
}

TStatId UReplayPlaybackSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UReplayPlaybackSubsystem, STATGROUP_Tickables);
}

float UReplayPlaybackSubsystem::GetDurationSeconds() const
{
	return Recording.IsValid() ? Recording->GetDurationSeconds() : 0.f;
}

bool UReplayPlaybackSubsystem::BeginPlayback()
{
	if (bActive)
	{
		return true;
	}

	UWorld* World = GetWorld();
	if (!World)
	{
		return false;
	}

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
	if (!Settings->bEnableViewportPlayback)
	{
		UE_LOG(LogReplayModule, Log, TEXT("Viewport playback is switched off in the settings."));
		return false;
	}

	UReplayStorageSubsystem* Storage = UReplayStorageSubsystem::Get(this);
	if (!Storage)
	{
		return false;
	}

	TSharedPtr<const FReplayRecording, ESPMode::ThreadSafe> Stored = Storage->GetRecording();
	if (!Stored.IsValid() || !Stored->IsValid())
	{
		UE_LOG(LogReplayModule, Warning, TEXT("No recording to play back."));
		return false;
	}

	if (!Stored->HasActorStates())
	{
		// A recording made before this existed, or with bRecordActorStates off. The minimap replay
		// still works - only the viewport cannot be filled.
		UE_LOG(LogReplayModule, Warning,
			TEXT("Recording holds no unit states - minimap replay only. Enable bRecordActorStates and record again."));
		return false;
	}

	Recording = ConstCastSharedPtr<FReplayRecording>(Stored);

	ResolvedClasses.Reset();
	PlaybackTime = 0.f;
	// Ohne das bliebe ein zweites Replay in derselben Sitzung stumm: der Zeiger stuende noch am
	// Ende der vorigen Wiedergabe und kein Ereignis waere je wieder "faellig".
	NaechsterEffekt = 0;
	ClearPersistentEffects();
	ClearEinmalEffekte();
	Speed = FMath::Clamp(Settings->DefaultPlaybackSpeed, 0.1f, Settings->MaxPlaybackSpeed);
	bLoop = Settings->bLoopPlayback;
	bPaused = false;
	bSelectKeyWasDown = false;

	SetLiveUnitsHidden(true);
	ReplayRTS::SetLiveRoadsHidden(World, true);
	ReplayRTS::SetReplayViewing(World, true);
	KartenwerteJeEinheit.Reset();
	bKartenIndexGebaut = false;

	// Keine neue Talentpause aus der verdeckten Partie, solange das Replay laeuft.
	if (IConsoleVariable* TalentPause = IConsoleManager::Get().FindConsoleVariable(TEXT("RTS.Talents.PauseOnPoint")))
	{
		GemerkteTalentPause = TalentPause->GetInt();
		TalentPause->Set(0, ECVF_SetByCode);
	}
	ReplayRTS::KeepLiveWorldRunning(World);
	SetLiveEffectsSuppressed(true);
	SetGameMenuHidden(true);

	// Entweder abschalten ODER selbst speisen - beides zusammen waere widerspruechlich.
	if (Settings->bDriveFogDuringPlayback)
	{
		SichtweiteJeKlasse.Reset();
		bNebelFehltGemeldet = false;
		NebelSpeisTimer = 0.f;

		const bool bBereit = ReplayRTS::EnsureFogReady(World);
		UE_LOG(LogReplayModule, Log,
			TEXT("Kriegsnebel fuer die Wiedergabe: %s - die Maske wird aus der Aufnahme gespeist, jede Einheit gilt als freundlich."),
			bBereit ? TEXT("Nebelaktor bereit") : TEXT("noch kein Nebelaktor bereit, wird beim Speisen erneut versucht"));
	}
	else
	{
		SetFogDisabled(true);
	}

	// Eingabe freigeben. Nach dem Aufgeben steht der Eingabemodus auf UI-Only und die
	// Kamerasteuerung ist gesperrt - dann laesst sich im Replay nichts mehr bewegen.
	if (!ReplayRTS::RestoreGameInput(GetWorld()))
	{
		UE_LOG(LogReplayModule, Verbose, TEXT("Eingabe konnte nicht freigegeben werden (kein Spielercontroller)."));
	}

	bActive = true;
	ApplyTime(0.f);

	// Counted per side: "the client sees nothing" can mean the proxies were never spawned there or
	// that they exist and are invisible - two completely different faults.
	int32 WithMesh = 0;
	for (const TPair<uint32, TObjectPtr<AReplayProxyActor>>& Pair : Proxies)
	{
		if (IsValid(Pair.Value) && Pair.Value->HasVisibleMesh())
		{
			++WithMesh;
		}
	}

	UE_LOG(LogReplayModule, Log,
		TEXT("Viewport playback started [%s]: %d frames over %.1f s, %d classes, %d proxies (%d with a visible mesh), %d work areas."),
		World->GetNetMode() == NM_Client ? TEXT("client") : TEXT("server"),
		Recording->Frames.Num(), Recording->GetDurationSeconds(), Recording->ClassTable.Num(),
		Proxies.Num(), WithMesh, WorkAreaProxies.Num());

	OnPlaybackStateChanged.Broadcast(true);
	return true;
}

void UReplayPlaybackSubsystem::EndPlayback()
{
	if (!bActive)
	{
		return;
	}

	ClearSelection();
	ReplayRTS::SetReplayViewing(GetWorld(), false);
	ReleaseAllProxies();
	// Die Dauereffekte gehoeren dem Replay (bAutoDestroy=false) - ohne dieses Aufraeumen brennt
	// das Feuer im wiederhergestellten Level weiter.
	ClearPersistentEffects();
	ClearEinmalEffekte();
	SetLiveUnitsHidden(false);
	ReplayRTS::SetLiveRoadsHidden(GetWorld(), false);
	if (GemerkteTalentPause != INDEX_NONE)
	{
		if (IConsoleVariable* TalentPause = IConsoleManager::Get().FindConsoleVariable(TEXT("RTS.Talents.PauseOnPoint")))
		{
			TalentPause->Set(GemerkteTalentPause, ECVF_SetByCode);
		}
		GemerkteTalentPause = INDEX_NONE;
	}
	SetLiveEffectsSuppressed(false);
	SetGameMenuHidden(false);
	SetFogDisabled(false);

	// Den Nebel wieder den lebenden Einheiten ueberlassen. Ohne das bliebe er nach dem Replay
	// stehen, wie er im letzten Bild war.
	ReplayRTS::ReleaseFog(GetWorld());

	Recording.Reset();
	ResolvedClasses.Reset();
	bActive = false;
	bPaused = false;
	PlaybackTime = 0.f;
	NaechsterEffekt = 0;

	UE_LOG(LogReplayModule, Log, TEXT("Viewport playback ended, level restored."));
	OnPlaybackStateChanged.Broadcast(false);
}

void UReplayPlaybackSubsystem::SetPaused(bool bInPaused)
{
	bPaused = bInPaused;
	RefreshAnimationRates();
}

void UReplayPlaybackSubsystem::RefreshAnimationRates()
{
	const float Rate = bPaused ? 0.f : Speed;
	for (TPair<uint32, TObjectPtr<AReplayProxyActor>>& Pair : Proxies)
	{
		if (IsValid(Pair.Value))
		{
			Pair.Value->SetAnimationRate(Rate);
		}
	}
}

void UReplayPlaybackSubsystem::SetSpeed(float NewSpeed)
{
	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
	Speed = FMath::Clamp(NewSpeed, 0.05f, Settings->MaxPlaybackSpeed);
	RefreshAnimationRates();
}

void UReplayPlaybackSubsystem::SeekToTime(float TimeSeconds)
{
	if (!bActive || !Recording.IsValid())
	{
		return;
	}

	PlaybackTime = FMath::Clamp(TimeSeconds, 0.f, Recording->GetDurationSeconds());
	ApplyTime(PlaybackTime);

	// Sprung: den Effektzeiger auf die neue Zeit stellen, ohne dabei etwas auszuloesen.
	ApplyEffects(PlaybackTime + 1.f, PlaybackTime);
}

void UReplayPlaybackSubsystem::Tick(float DeltaTime)
{
	if (!bActive || !Recording.IsValid())
	{
		return;
	}

	// Im Replay wird nie pausiert - ausser ueber die eigene Pause der Wiedergabe. Talentpause,
	// Startauswahl oder Menue der darunter weiterlaufenden Partie halten sonst alles mit an.
	ReplayRTS::KeepLiveWorldRunning(GetWorld());

	// Der Takt wird gebraucht, damit die Stellvertreter selbst drehen koennen statt linear ueber das
	// Bildfenster zu blenden - ApplyFrame bekommt ihn sonst nicht.
	LetzterTakt = DeltaTime;

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
	if (Settings->bAllowUnitSelection)
	{
		PollSelectionInput();
	}

	// Die offene Einheitenkarte mitfuehren: Lebenspunkte und Werte aendern sich, waehrend es laeuft.
	if (const AReplayProxyActor* Gewaehlt = SelectedProxy.Get())
	{
		KarteSeitAktualisierung += DeltaTime;
		if (KarteSeitAktualisierung >= 0.25f)
		{
			KarteSeitAktualisierung = 0.f;
			ReplayRTS::UpdateProxyCard(GetWorld(), FindeKartenwerte(Gewaehlt->RecordedActorId, PlaybackTime), Gewaehlt->HealthFraction);
		}
	}

	if (bPaused)
	{
		return;
	}

	const float Duration = Recording->GetDurationSeconds();
	const float VorherigeZeit = PlaybackTime;
	PlaybackTime += DeltaTime * Speed;

	if (PlaybackTime >= Duration)
	{
		if (bLoop && Duration > KINDA_SMALL_NUMBER)
		{
			PlaybackTime = FMath::Fmod(PlaybackTime, Duration);
		}
		else
		{
			PlaybackTime = Duration;
			bPaused = true;
		}
	}

	ApplyTime(PlaybackTime);
	ApplyEffects(VorherigeZeit, PlaybackTime);
	FuehreEffekteNach(PlaybackTime);

	const UReplayModuleSettings* NebelEinst = GetDefault<UReplayModuleSettings>();
	if (NebelEinst->bDriveFogDuringPlayback)
	{
		// Die Maske aus dem laufenden Bild neu zeichnen. Zehnmal je Sekunde ist die Rate, mit der
		// auch der lebende Nebel arbeitet (AFogActor::FogUpdateRate).
		NebelSpeisTimer -= DeltaTime;
		if (NebelSpeisTimer <= 0.f)
		{
			NebelSpeisTimer = FMath::Max(0.02f, NebelEinst->ReplayFogUpdateInterval);
			SpeiseNebel();
		}
	}
	else
	{
		// Nebel nachfassen. Zweimal je Sekunde reicht: der Einschalter kommt einmal kurz nach dem
		// Start, und ein halbsekuendiger Nebelblitz faellt nicht auf.
		NebelPruefTimer -= DeltaTime;
		if (NebelPruefTimer <= 0.f)
		{
			NebelPruefTimer = 0.5f;
			HalteNebelAus();
		}
	}
}

void UReplayPlaybackSubsystem::ResolveFrames(float TimeSeconds, int32& OutFrameA, int32& OutFrameB, float& OutAlpha) const
{
	OutFrameA = INDEX_NONE;
	OutFrameB = INDEX_NONE;
	OutAlpha = 0.f;

	if (!Recording.IsValid() || Recording->Frames.Num() == 0)
	{
		return;
	}

	OutFrameA = Recording->FindFrameIndexForTime(TimeSeconds);
	if (OutFrameA == INDEX_NONE)
	{
		OutFrameA = 0;
	}

	OutFrameB = FMath::Min(OutFrameA + 1, Recording->Frames.Num() - 1);

	const float TimeA = Recording->Frames[OutFrameA].TimeSeconds;
	const float TimeB = Recording->Frames[OutFrameB].TimeSeconds;
	const float Span = TimeB - TimeA;

	// Guard the division: two frames can share a timestamp when CaptureFrameNow lands in the same
	// tick as a scheduled capture, and dividing by that zero would put every unit at NaN - which
	// does not merely look wrong, it makes the proxies disappear entirely.
	OutAlpha = (Span > KINDA_SMALL_NUMBER) ? FMath::Clamp((TimeSeconds - TimeA) / Span, 0.f, 1.f) : 0.f;
}

void UReplayPlaybackSubsystem::ApplyTime(float TimeSeconds)
{
	if (!Recording.IsValid())
	{
		return;
	}

	int32 FrameA = INDEX_NONE;
	int32 FrameB = INDEX_NONE;
	float Alpha = 0.f;
	ResolveFrames(TimeSeconds, FrameA, FrameB, Alpha);

	if (FrameA == INDEX_NONE)
	{
		return;
	}

	const FReplayFrame& A = Recording->Frames[FrameA];
	const FReplayFrame& B = Recording->Frames[FrameB];

	// Index the next frame by actor id so each unit can be blended towards where it is going. A unit
	// missing from B died in between and simply holds its last position for this step.
	TMap<uint32, const FReplayActorState*> NextById;
	NextById.Reserve(B.Actors.Num());
	for (const FReplayActorState& State : B.Actors)
	{
		NextById.Add(State.ActorId, &State);
	}

	TSet<uint32> Seen;
	Seen.Reserve(A.Actors.Num());

	for (const FReplayActorState& State : A.Actors)
	{
		AReplayProxyActor* Proxy = AcquireProxy(State);
		if (!Proxy)
		{
			continue;
		}

		Seen.Add(State.ActorId);

		FVector Location = FVector(State.Location);
		float Yaw = State.GetYawDegrees();

		// Animation values are blended towards the next frame as well, not just the transform.
		// Setting them straight from the current frame made every state change a jump: at a one
		// second recording interval the blend point snaps from one value to the next in a single
		// tick, which reads as a pop. The game gets its smoothing from FInterpTo in the animation
		// processor; here the two surrounding frames provide it, which has the added advantage of
		// being deterministic - seeking to the same moment always produces the same pose.
		float BlendA = State.GetBlendPoint1();
		float BlendB = State.GetBlendPoint2();
		float UnitSpeed = State.GetSpeed();
		float PlayRate = State.ContinuousPlayRate;
		float AnimPos = State.ContinuousAnimationPosition;

		if (const FReplayActorState* const* Found = NextById.Find(State.ActorId))
		{
			const FReplayActorState* Next = *Found;
			Location = FMath::Lerp(FVector(State.Location), FVector(Next->Location), Alpha);

			// Shortest way round, so a unit turning past 180 degrees does not spin the long way.
			const float Delta = FMath::UnwindDegrees(Next->GetYawDegrees() - State.GetYawDegrees());
			Yaw = State.GetYawDegrees() + Delta * Alpha;

			BlendA = FMath::Lerp(BlendA, Next->GetBlendPoint1(), Alpha);
			BlendB = FMath::Lerp(BlendB, Next->GetBlendPoint2(), Alpha);
			UnitSpeed = FMath::Lerp(UnitSpeed, Next->GetSpeed(), Alpha);
			PlayRate = FMath::Lerp(PlayRate, Next->ContinuousPlayRate, Alpha);

			// The animation position runs forward and wraps; blending across a wrap would rewind
			// the animation, so it is only blended while it is still moving forward.
			AnimPos = (Next->ContinuousAnimationPosition >= AnimPos)
				? FMath::Lerp(AnimPos, Next->ContinuousAnimationPosition, Alpha)
				: AnimPos;
		}

		Proxy->TeamId = State.TeamId;
		Proxy->HealthFraction = State.HealthPercent / 255.f;

		// Versteckte Einheiten auch im Replay verstecken (eingeladen, getarnt, Aktor versteckt).
		// Steht VOR ApplyState, damit eine gerade eingeblendete Einheit im selben Bild schon an
		// der richtigen Stelle steht und nicht einen Takt lang an der alten auftaucht.
		Proxy->SetHiddenForReplay(State.IsHidden());

		Proxy->ApplyState(Location, Yaw, LetzterTakt,
			GetDefault<UReplayModuleSettings>()->ProxyRotationInterpSpeed);

		Proxy->SetzeTraglast(State.CarryIndex,
			Recording->CarryVisuals.IsValidIndex(State.CarryIndex - 1) ? &Recording->CarryVisuals[State.CarryIndex - 1] : nullptr);

		// The animation state comes from the frame we are standing on, not the blend towards the next
		// one: it is a discrete state, and interpolating between, say, Attack and Run would land on
		// whatever enum value sits between them.
		ReplayRTS::ApplyAnimState(Proxy->SkeletalMesh, State.AnimStateIndex,
			BlendA, BlendB, UnitSpeed, PlayRate, AnimPos);

		// Einheiten mit Vertexanimation haben gar kein Skelettmesh mehr - der Aufruf darueber
		// findet bei ihnen keine Animationsinstanz und tut nichts. Ihr Zustand geht stattdessen in
		// die Instanzdaten der ISM. Beides nebeneinander, weil eine Aufzeichnung beide Sorten
		// enthaelt und der Stellvertreter je nach Klasse das eine oder das andere hat.
		Proxy->ApplyVATAnimState(State.AnimStateIndex);
	}

	ApplyVisualOffsets(A);
	ApplyProjectiles(A, B, Alpha);
	ApplyWorkAreas(A);
	ApplyProps(A);
	ApplyRoads(A, FrameA);
	ApplyResources(A);

	// Retire proxies whose unit is not in this frame - it died, or we seeked back before it existed.
	TArray<uint32> Gone;
	for (const TPair<uint32, TObjectPtr<AReplayProxyActor>>& Pair : Proxies)
	{
		if (!Seen.Contains(Pair.Key))
		{
			Gone.Add(Pair.Key);
		}
	}

	for (uint32 Id : Gone)
	{
		if (TObjectPtr<AReplayProxyActor>* Proxy = Proxies.Find(Id))
		{
			if (IsValid(*Proxy))
			{
				if (SelectedProxy.Get() == *Proxy)
				{
					ClearSelection();
				}

				(*Proxy)->Destroy();
			}
		}

		Proxies.Remove(Id);
	}
}

AReplayProxyActor* UReplayPlaybackSubsystem::AcquireProxy(const FReplayActorState& State)
{
	if (TObjectPtr<AReplayProxyActor>* Existing = Proxies.Find(State.ActorId))
	{
		if (IsValid(*Existing))
		{
			// Belt and braces against an id ever standing for two different units: if the class
			// changed under an id, the proxy would keep showing the first unit's mesh at the second
			// unit's position. Rebuild instead of drawing something wrong.
			if ((*Existing)->BuiltForClassIndex == static_cast<int32>(State.ClassIndex))
			{
				return *Existing;
			}

			UE_LOG(LogReplayModule, Warning,
				TEXT("Replay id %u changed class (%d -> %d) - rebuilding its proxy."),
				State.ActorId, (*Existing)->BuiltForClassIndex, State.ClassIndex);

			(*Existing)->Destroy();
		}

		Proxies.Remove(State.ActorId);
	}

	UWorld* World = GetWorld();
	if (!World || !Recording.IsValid())
	{
		return nullptr;
	}

	UClass* RecordedClass = ResolveClass(State.ClassIndex);

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	Params.ObjectFlags |= RF_Transient;   // a proxy must never end up saved in the level

	AReplayProxyActor* Proxy = World->SpawnActor<AReplayProxyActor>(
		AReplayProxyActor::StaticClass(),
		FVector(State.Location),
		FRotator(0.f, State.GetYawDegrees(), 0.f),
		Params);

	if (!Proxy)
	{
		return nullptr;
	}

	Proxy->RecordedActorId = State.ActorId;
	Proxy->BuiltForClassIndex = static_cast<int32>(State.ClassIndex);
	Proxy->BuildFromClass(RecordedClass, AussehenFuerKlasse(State.ClassIndex));

	// A proxy spawned mid-playback has to start at the current rate, not at 1x.
	Proxy->SetAnimationRate(bPaused ? 0.f : Speed);

	Proxies.Add(State.ActorId, Proxy);
	return Proxy;
}

const FReplayClassVisual* UReplayPlaybackSubsystem::AussehenFuerKlasse(uint16 ClassIndex) const
{
	// Aufnahmen von vor dieser Erweiterung haben die Liste gar nicht; dann gibt es nichts
	// nachzubauen und der Stellvertreter faellt auf die Komponentensuche zurueck.
	if (Recording.IsValid() && Recording->ClassVisuals.IsValidIndex(ClassIndex))
	{
		return &Recording->ClassVisuals[ClassIndex];
	}

	return nullptr;
}

UClass* UReplayPlaybackSubsystem::ResolveClass(uint16 ClassIndex)
{
	// Resolved once per index. TryLoadClass goes through the asset registry, which is far too
	// expensive to run per unit per frame.
	if (TObjectPtr<UClass>* Cached = ResolvedClasses.Find(ClassIndex))
	{
		return *Cached;
	}

	UClass* Loaded = nullptr;
	if (Recording.IsValid() && Recording->ClassTable.IsValidIndex(ClassIndex))
	{
		Loaded = Recording->ClassTable[ClassIndex].TryLoadClass<AActor>();
	}

	// Cached even when null, so a class that cannot be resolved is not retried every frame.
	ResolvedClasses.Add(ClassIndex, Loaded);

	if (!Loaded)
	{
		UE_LOG(LogReplayModule, Warning, TEXT("Recorded class %d could not be loaded - those actors stay invisible."),
			ClassIndex);
	}

	return Loaded;
}

AReplayProxyActor* UReplayPlaybackSubsystem::AcquireProjectileProxy(const FReplayProjectileState& State)
{
	if (TObjectPtr<AReplayProxyActor>* Existing = ProjectileProxies.Find(State.ProjectileId))
	{
		if (IsValid(*Existing))
		{
			return *Existing;
		}

		ProjectileProxies.Remove(State.ProjectileId);
	}

	UWorld* World = GetWorld();
	if (!World)
	{
		return nullptr;
	}

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	Params.ObjectFlags |= RF_Transient;

	AReplayProxyActor* Proxy = World->SpawnActor<AReplayProxyActor>(
		AReplayProxyActor::StaticClass(),
		FVector(State.Location),
		FRotator(State.GetPitchDegrees(), State.GetYawDegrees(), 0.f),
		Params);

	if (!Proxy)
	{
		return nullptr;
	}

	// Order matters: MakeProjectile first, so BuildFromClass skips the capsule fitting a shot does
	// not want.
	Proxy->MakeProjectile();
	Proxy->RecordedActorId = State.ProjectileId;
	Proxy->BuiltForClassIndex = static_cast<int32>(State.ClassIndex);
	Proxy->BuildFromClass(ResolveClass(State.ClassIndex), AussehenFuerKlasse(State.ClassIndex));

	ProjectileProxies.Add(State.ProjectileId, Proxy);
	return Proxy;
}

void UReplayPlaybackSubsystem::ApplyProjectiles(const FReplayFrame& A, const FReplayFrame& B, float Alpha)
{
	TMap<uint32, const FReplayProjectileState*> NextById;
	NextById.Reserve(B.Projectiles.Num());
	for (const FReplayProjectileState& State : B.Projectiles)
	{
		NextById.Add(State.ProjectileId, &State);
	}

	TSet<uint32> Seen;
	Seen.Reserve(A.Projectiles.Num());

	for (const FReplayProjectileState& State : A.Projectiles)
	{
		AReplayProxyActor* Proxy = AcquireProjectileProxy(State);
		if (!Proxy)
		{
			continue;
		}

		Seen.Add(State.ProjectileId);

		FVector Location = FVector(State.Location);
		float Yaw = State.GetYawDegrees();
		float Pitch = State.GetPitchDegrees();

		// Interpolation matters far more here than for units: at a one-second recording interval a
		// shot covers thousands of units between two frames, so without this it would appear as a
		// row of stationary projectiles rather than something in flight.
		if (const FReplayProjectileState* const* Found = NextById.Find(State.ProjectileId))
		{
			const FReplayProjectileState* Next = *Found;
			Location = FMath::Lerp(FVector(State.Location), FVector(Next->Location), Alpha);
			Yaw += FMath::UnwindDegrees(Next->GetYawDegrees() - State.GetYawDegrees()) * Alpha;
			Pitch += FMath::UnwindDegrees(Next->GetPitchDegrees() - State.GetPitchDegrees()) * Alpha;
		}

		Proxy->ApplyProjectileState(Location, Yaw, Pitch, State.Scale);
	}

	// A projectile that is gone hit something or timed out - either way it stops existing.
	TArray<uint32> Gone;
	for (const TPair<uint32, TObjectPtr<AReplayProxyActor>>& Pair : ProjectileProxies)
	{
		if (!Seen.Contains(Pair.Key))
		{
			Gone.Add(Pair.Key);
		}
	}

	for (uint32 Id : Gone)
	{
		if (TObjectPtr<AReplayProxyActor>* Proxy = ProjectileProxies.Find(Id))
		{
			if (IsValid(*Proxy))
			{
				(*Proxy)->Destroy();
			}
		}

		ProjectileProxies.Remove(Id);
	}
}

AReplayProxyActor* UReplayPlaybackSubsystem::AcquireWorkAreaProxy(const FReplayWorkAreaState& State)
{
	if (TObjectPtr<AReplayProxyActor>* Existing = WorkAreaProxies.Find(State.AreaId))
	{
		if (IsValid(*Existing))
		{
			return *Existing;
		}

		WorkAreaProxies.Remove(State.AreaId);
	}

	UWorld* World = GetWorld();
	if (!World)
	{
		return nullptr;
	}

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	Params.ObjectFlags |= RF_Transient;

	AReplayProxyActor* Proxy = World->SpawnActor<AReplayProxyActor>(
		AReplayProxyActor::StaticClass(),
		FVector(State.Location),
		FRotator(0.f, State.GetYawDegrees(), 0.f),
		Params);

	if (!Proxy)
	{
		return nullptr;
	}

	// Work areas are scenery, not something the viewer selects - so no click collision, and no
	// capsule fitting that would fight the recorded scale.
	Proxy->MakeProjectile();
	Proxy->RecordedActorId = State.AreaId;
	Proxy->BuiltForClassIndex = static_cast<int32>(State.ClassIndex);
	Proxy->BuildFromClass(ResolveClass(State.ClassIndex), AussehenFuerKlasse(State.ClassIndex));

	WorkAreaProxies.Add(State.AreaId, Proxy);
	return Proxy;
}

void UReplayPlaybackSubsystem::ApplyWorkAreas(const FReplayFrame& Frame)
{
	TSet<uint32> Seen;
	Seen.Reserve(Frame.WorkAreas.Num());

	// Zaehler fuer die Diagnose: "das Baumaterial fehlt" kann heissen, dass die Aufnahme keinen
	// aktiven Bau kennt, oder dass die Wiedergabe ihn nicht setzt. Zwei verschiedene Fehler.
	BauplaetzeMitMaterial = 0;
	BauplaetzeOhneMaterial = 0;

	for (const FReplayWorkAreaState& State : Frame.WorkAreas)
	{
		AReplayProxyActor* Proxy = AcquireWorkAreaProxy(State);
		if (!Proxy)
		{
			continue;
		}

		Seen.Add(State.AreaId);

		// No interpolation here: work areas do not move, and their scale changes in discrete steps
		// as resources are taken out. Blending would only smear those steps.
		Proxy->ApplyState(FVector(State.Location), State.GetYawDegrees());
		Proxy->SetActorScale3D(FVector(State.GetScale()));

		// Der Baufortschritt steckt im Material, nicht in der Geometrie: ohne das steht im Replay
		// jeder Bauplatz auf seinem Ausgangsstand, waehrend im Spiel ein Gebaeude hochwuchs.
		//
		// Baumaterial nur auf BAUPLAETZEN, und dort immer.
		//
		// Der erste Versuch hing an bMIDEnabled - das ist der falsche Schalter: EnableMID wird nur
		// aus dem Baudrohnen-Blueprint der Singularianer gerufen, bei den Xeno also nie. Bauplaetze
		// beider Fraktionen brauchen das Material aber gleichermassen.
		//
		// Der Typ ist der richtige Schalter und wird laengst je Bild aufgezeichnet: ein
		// Rohstoffvorkommen (Primary/Secondary/...) darf KEINES bekommen, sonst zwingt ihm
		// "Materialize Amount" = 0 den Zustand "noch nicht materialisiert" auf und es verschwindet.
		// 7 ist WorkAreaData::BuildArea; die Zahl steht hier, weil dieses Modul den Header nicht
		// einbindet - der Wert wird beim Aufzeichnen aus demselben Enum genommen.
		constexpr uint8 TypBauplatz = 7;
		if (State.AreaType == TypBauplatz)
		{
			Proxy->SetzeBaufortschritt(ResolveClass(State.ClassIndex), State.GetBuildProgress());
			++BauplaetzeMitMaterial;
		}
		else
		{
			++BauplaetzeOhneMaterial;
		}
	}

	// An area that is gone was mined out or built over.
	TArray<uint32> Gone;
	for (const TPair<uint32, TObjectPtr<AReplayProxyActor>>& Pair : WorkAreaProxies)
	{
		if (!Seen.Contains(Pair.Key))
		{
			Gone.Add(Pair.Key);
		}
	}

	for (uint32 Id : Gone)
	{
		if (TObjectPtr<AReplayProxyActor>* Proxy = WorkAreaProxies.Find(Id))
		{
			if (IsValid(*Proxy))
			{
				(*Proxy)->Destroy();
			}
		}

		WorkAreaProxies.Remove(Id);
	}
}

void UReplayPlaybackSubsystem::ApplyEffects(float VonZeit, float BisZeit)
{
	if (!Recording.IsValid() || Recording->Effects.Num() == 0)
	{
		return;
	}

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
	if (!Settings->bPlayRecordedEffects)
	{
		return;
	}

	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	// Rueckwaerts gesprungen (Spulen oder Schleifenende): den Zeiger neu setzen, sonst bleibt er
	// hinter der Zeit stehen und es wird nie wieder etwas ausgeloest.
	if (BisZeit < VonZeit || NaechsterEffekt > Recording->Effects.Num())
	{
		NaechsterEffekt = 0;
		while (NaechsterEffekt < Recording->Effects.Num()
			&& Recording->Effects[NaechsterEffekt].TimeSeconds < BisZeit)
		{
			++NaechsterEffekt;
		}

		// Die Dauereffekte muessen auf den neuen Zeitpunkt gebracht werden. Frueher endete die
		// Funktion hier - deshalb brannte ein Gebaeude nach dem Zurueckspulen weiter, obwohl der
		// Brand zu diesem Zeitpunkt noch gar nicht begonnen hatte.
		ReconcilePersistentEffects(BisZeit);
		// Beim Spulen gilt fuer Einzelschuesse dasselbe wie fuer Dauereffekte: was zu einem
		// verlassenen Zeitpunkt gehoert, darf nicht stehen bleiben.
		ClearEinmalEffekte();
		return;
	}

	// Vorwaertslauf: abgelaufene Dauereffekte einsammeln. Ein Effekt mit Endzeit hoert im Replay
	// genau dann auf, wenn er im Spiel aufgehoert hat.
	for (auto It = LaufendeEffekte.CreateIterator(); It; ++It)
	{
		UFXSystemComponent* Komponente = It->Value.Get();
		const bool bAbgelaufen = !Recording->Effects.IsValidIndex(It->Key)
			|| !Recording->Effects[It->Key].LaeuftBei(BisZeit);

		if (bAbgelaufen || !IsValid(Komponente))
		{
			if (IsValid(Komponente))
			{
				Komponente->Deactivate();
				Komponente->DestroyComponent();
			}
			It.RemoveCurrent();
		}
	}

	while (NaechsterEffekt < Recording->Effects.Num()
		&& Recording->Effects[NaechsterEffekt].TimeSeconds <= BisZeit)
	{
		const int32 EreignisIndex = NaechsterEffekt;
		const FReplayEffectEvent& Ereignis = Recording->Effects[NaechsterEffekt];
		++NaechsterEffekt;

		// Dauereffekt: nur starten, wenn er zu diesem Zeitpunkt ueberhaupt noch laeuft, und dann
		// festhalten statt vergessen.
		if (Ereignis.bPersistent && Ereignis.Kind == EReplayEffectKind::Niagara)
		{
			if (Ereignis.LaeuftBei(BisZeit))
			{
				SpawnPersistentEffect(EreignisIndex);
			}
			continue;
		}

		if (!Recording->EffectAssetTable.IsValidIndex(Ereignis.AssetIndex))
		{
			continue;
		}

		// Synchron laden: die Effekte einer Aufnahme sind dieselben Assets, die das Spiel gerade
		// benutzt hat, liegen also in aller Regel noch im Speicher.
		UObject* Asset = Recording->EffectAssetTable[Ereignis.AssetIndex].TryLoad();
		if (!Asset)
		{
			continue;
		}

		const FVector Ort(Ereignis.Location);

		if (Ereignis.Kind == EReplayEffectKind::Sound)
		{
			if (USoundBase* Klang = Cast<USoundBase>(Asset))
			{
				UGameplayStatics::SpawnSoundAtLocation(World, Klang, Ort, FRotator::ZeroRotator,
					Ereignis.Scale);
			}
			continue;
		}

		// VFX. Niagara zuerst, weil das Projekt ausschliesslich darueber spawnt; Cascade bleibt als
		// Rueckfall drin, damit aeltere Effekte in anderen Projekten nicht stumm ausfallen.
		const FRotator Drehung(0.f, Ereignis.GetYawDegrees(), 0.f);
		const FVector Skalierung(Ereignis.Scale);

		if (UNiagaraSystem* NiagaraSystem = Cast<UNiagaraSystem>(Asset))
		{
			UNiagaraComponent* Neu = UNiagaraFunctionLibrary::SpawnSystemAtLocation(
				World, NiagaraSystem, Ort, Drehung, Skalierung,
				/*bAutoDestroy=*/true, /*bAutoActivate=*/true);

			// bAutoDestroy bleibt an - ein Effekt, der sich selbst beendet, raeumt weiter selbst
			// auf und wird von der Frist unten nie erreicht. Die Frist greift nur bei einem
			// SCHLEIFENDEN System, das von allein nie fertig wird. Siehe FEinmalEffekt.
			//
			// Wann abschalten: hat die Aufnahme ein Ende gesehen, gilt dieses. Sonst die
			// Obergrenze aus den Einstellungen - es ist ein Einzelschuss, der so lange gar nicht
			// dauern kann.
			const UReplayModuleSettings* Einst = GetDefault<UReplayModuleSettings>();
			const float MaxSek = Einst ? Einst->OneShotEffectMaxSeconds : 3.f;
			const float Frist = (Ereignis.EndTimeSeconds >= 0.f)
				? Ereignis.EndTimeSeconds
				: Ereignis.TimeSeconds + MaxSek;
			VerfolgeEinmalEffekt(Neu, Frist, NiagaraSystem->GetName());
		}
		else if (UParticleSystem* Cascade = Cast<UParticleSystem>(Asset))
		{
			UGameplayStatics::SpawnEmitterAtLocation(World, Cascade, Ort, Drehung, Skalierung);
		}
	}

	// Abgelaufene Einzelschuesse abschalten. Muss JE BILD laufen und nicht nur beim Spulen:
	// genau das Stehenbleiben zwischen zwei Spruengen war der gemeldete Fehler.
	AktualisiereEinmalEffekte(BisZeit);
}

void UReplayPlaybackSubsystem::LogLaufendeEffekte() const
{
	if (!Recording.IsValid())
	{
		UE_LOG(LogReplayModule, Display, TEXT("Replay.EffectsLive: keine Aufnahme."));
		return;
	}

	// Einzelschuesse mitzaehlen, nicht nur Dauereffekte.
	//
	// Genau die fehlten hier, und deshalb war der gemeldete Fehler ueber diese Zeile gar nicht
	// zu sehen: die stehengebliebenen Geschossschweife sind EINZELSCHUESSE, der Zaehler zeigte
	// aber nur die Dauereffekte. Eine Diagnose, die die betroffene Sorte nicht zaehlt, meldet
	// Ruhe, waehrend der Fehler danebensteht.
	int32 EinmalLebend = 0;
	for (const FEinmalEffekt& E : EinmalEffekte)
	{
		if (IsValid(E.Komponente.Get()))
		{
			++EinmalLebend;
		}
	}

	UE_LOG(LogReplayModule, Display,
		TEXT("Replay.EffectsLive: Zeit %.2f s, %d laufende(r) Dauereffekt(e), %d offene(r) Einzelschuss(e)."),
		PlaybackTime, LaufendeEffekte.Num(), EinmalLebend);

	for (const TPair<int32, TWeakObjectPtr<UFXSystemComponent>>& Paar : LaufendeEffekte)
	{
		const UFXSystemComponent* Komponente = Paar.Value.Get();
		if (!Recording->Effects.IsValidIndex(Paar.Key))
		{
			continue;
		}

		const FReplayEffectEvent& E = Recording->Effects[Paar.Key];
		const FString Asset = Recording->EffectAssetTable.IsValidIndex(E.AssetIndex)
			? FPaths::GetBaseFilename(Recording->EffectAssetTable[E.AssetIndex].ToString())
			: TEXT("?");

		const FVector Soll = E.OrtBei(PlaybackTime);
		const FVector Ist = IsValid(Komponente) ? Komponente->GetComponentLocation() : FVector::ZeroVector;

		UE_LOG(LogReplayModule, Display,
			TEXT("  #%d %s  Bahn %d  Soll %.0f/%.0f/%.0f  Ist %.0f/%.0f/%.0f  Abstand %.0f  Komponente %s"),
			Paar.Key, *Asset, E.Track.Num(),
			Soll.X, Soll.Y, Soll.Z, Ist.X, Ist.Y, Ist.Z,
			FVector::Dist(Soll, Ist),
			IsValid(Komponente) ? TEXT("ok") : TEXT("WEG"));
	}
}

void UReplayPlaybackSubsystem::FuehreEffekteNach(float Zeit)
{
	if (!Recording.IsValid())
	{
		return;
	}

	for (const TPair<int32, TWeakObjectPtr<UFXSystemComponent>>& Paar : LaufendeEffekte)
	{
		UFXSystemComponent* Komponente = Paar.Value.Get();
		if (!IsValid(Komponente) || !Recording->Effects.IsValidIndex(Paar.Key))
		{
			continue;
		}

		const FReplayEffectEvent& Ereignis = Recording->Effects[Paar.Key];
		if (Ereignis.Track.Num() == 0)
		{
			// Ortsfest - nichts zu tun, und das ist der Normalfall.
			continue;
		}

		Komponente->SetWorldLocation(Ereignis.OrtBei(Zeit));
	}
}

void UReplayPlaybackSubsystem::SpawnPersistentEffect(int32 EreignisIndex)
{
	UWorld* World = GetWorld();
	if (!World || !Recording.IsValid() || !Recording->Effects.IsValidIndex(EreignisIndex))
	{
		return;
	}

	// Schon am Brennen? Dann nicht ein zweites Mal anzuenden.
	if (const TWeakObjectPtr<UFXSystemComponent>* Vorhanden = LaufendeEffekte.Find(EreignisIndex))
	{
		if (Vorhanden->IsValid())
		{
			return;
		}
	}

	const FReplayEffectEvent& Ereignis = Recording->Effects[EreignisIndex];
	if (!Recording->EffectAssetTable.IsValidIndex(Ereignis.AssetIndex))
	{
		return;
	}

	UNiagaraSystem* NiagaraSystem = Cast<UNiagaraSystem>(
		Recording->EffectAssetTable[Ereignis.AssetIndex].TryLoad());
	if (!NiagaraSystem)
	{
		return;
	}

	// bAutoDestroy=false: der Effekt gehoert ab jetzt dem Replay, nicht der Engine. Genau darum
	// geht es - eine Schleife wird von selbst nie fertig, das Ende steht in der Aufnahme.
	// Lage aus der Bahn statt aus dem Entstehungsort: nach einem Sprung mitten in die Aufnahme
	// gehoert ein fliegender Effekt dorthin, wo er zu DIESEM Zeitpunkt war.
	UNiagaraComponent* Komponente = UNiagaraFunctionLibrary::SpawnSystemAtLocation(
		World, NiagaraSystem, Ereignis.OrtBei(PlaybackTime),
		FRotator(0.f, Ereignis.GetYawDegrees(), 0.f), FVector(Ereignis.Scale),
		/*bAutoDestroy=*/false, /*bAutoActivate=*/true);

	if (Komponente)
	{
		LaufendeEffekte.Add(EreignisIndex, Komponente);
	}
}

void UReplayPlaybackSubsystem::ClearPersistentEffects()
{
	for (auto& Paar : LaufendeEffekte)
	{
		if (UFXSystemComponent* Komponente = Paar.Value.Get())
		{
			Komponente->Deactivate();
			Komponente->DestroyComponent();
		}
	}
	LaufendeEffekte.Reset();
}

void UReplayPlaybackSubsystem::VerfolgeEinmalEffekt(UFXSystemComponent* Komponente, float EndeBei,
	const FString& AssetName)
{
	if (!Komponente)
	{
		return;
	}
	FEinmalEffekt Eintrag;
	Eintrag.Komponente = Komponente;
	Eintrag.EndeBei = EndeBei;
	Eintrag.AssetName = AssetName;
	EinmalEffekte.Add(Eintrag);
}

void UReplayPlaybackSubsystem::AktualisiereEinmalEffekte(float Zeit)
{
	for (int32 i = EinmalEffekte.Num() - 1; i >= 0; --i)
	{
		UFXSystemComponent* K = EinmalEffekte[i].Komponente.Get();
		if (!IsValid(K))
		{
			// Hat sich selbst beendet - der Normalfall bei einem echten Einzelschuss.
			EinmalEffekte.RemoveAtSwap(i, EAllowShrinking::No);
			continue;
		}
		if (Zeit >= EinmalEffekte[i].EndeBei)
		{
			// Deactivate statt DestroyComponent: das Nachspawnen hoert auf, die schon
			// fliegenden Teilchen duerfen zu Ende leben. Danach raeumt bAutoDestroy die
			// Komponente von selbst weg. Ein hartes Zerstoeren liesse den Effekt mitten im
			// Bild verschwinden.
			// Diese Zeile ist der BELEG des Fehlers: sie feuert nur, wenn ein als Einzelschuss
			// aufgezeichneter Effekt seine Frist erreicht, ohne sich selbst beendet zu haben -
			// also genau bei einem schleifenden System, das sonst stehen geblieben waere.
			K->Deactivate();
			EinmalEffekte.RemoveAtSwap(i, EAllowShrinking::No);
		}
	}
}

void UReplayPlaybackSubsystem::ClearEinmalEffekte()
{
	for (FEinmalEffekt& E : EinmalEffekte)
	{
		if (UFXSystemComponent* K = E.Komponente.Get())
		{
			if (IsValid(K))
			{
				// Beim Spulen und Stoppen hart weg: hier darf nichts nachklingen, sonst steht
				// der Effekt eines Zeitpunkts noch da, den die Wiedergabe laengst verlassen hat.
				K->Deactivate();
				K->DestroyComponent();
			}
		}
	}
	EinmalEffekte.Reset();
}

void UReplayPlaybackSubsystem::ReconcilePersistentEffects(float Zeit)
{
	if (!Recording.IsValid())
	{
		ClearPersistentEffects();
	ClearEinmalEffekte();
		return;
	}

	// 1. Alles loeschen, was zu diesem Zeitpunkt nicht (mehr oder noch nicht) laeuft.
	for (auto It = LaufendeEffekte.CreateIterator(); It; ++It)
	{
		UFXSystemComponent* Komponente = It->Value.Get();
		const bool bSollWeg = !Recording->Effects.IsValidIndex(It->Key)
			|| !Recording->Effects[It->Key].LaeuftBei(Zeit);

		if (bSollWeg || !IsValid(Komponente))
		{
			if (IsValid(Komponente))
			{
				Komponente->Deactivate();
				Komponente->DestroyComponent();
			}
			It.RemoveCurrent();
		}
	}

	// 2. Alles anzuenden, was laufen muesste und nicht laeuft. Der volle Durchlauf ueber die
	//    Ereignisliste ist vertretbar, weil er nur beim Spulen anfaellt, nicht je Bild.
	int32 Wieder = 0;
	for (int32 i = 0; i < Recording->Effects.Num(); ++i)
	{
		const FReplayEffectEvent& Ereignis = Recording->Effects[i];
		if (!Ereignis.bPersistent || Ereignis.Kind != EReplayEffectKind::Niagara)
		{
			continue;
		}
		if (Ereignis.TimeSeconds > Zeit)
		{
			// Ereignisse sind nach Zeit sortiert - ab hier kann nichts mehr laufen.
			break;
		}
		if (!Ereignis.LaeuftBei(Zeit) || LaufendeEffekte.Contains(i))
		{
			continue;
		}

		SpawnPersistentEffect(i);
		++Wieder;
	}

	UE_LOG(LogReplayModule, Log, TEXT("Dauereffekte bei %.1f s: %d laufen, %d neu gesetzt."),
		Zeit, LaufendeEffekte.Num(), Wieder);
}

AReplayProxyActor* UReplayPlaybackSubsystem::AcquirePropProxy(const FReplayPropState& State)
{
	if (TObjectPtr<AReplayProxyActor>* Vorhanden = PropProxies.Find(State.PropId))
	{
		if (IsValid(*Vorhanden))
		{
			return *Vorhanden;
		}

		PropProxies.Remove(State.PropId);
	}

	UWorld* World = GetWorld();
	if (!World)
	{
		return nullptr;
	}

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	Params.ObjectFlags |= RF_Transient;

	AReplayProxyActor* Proxy = World->SpawnActor<AReplayProxyActor>(
		AReplayProxyActor::StaticClass(),
		FVector(State.Location),
		FRotator(0.f, State.GetYawDegrees(), 0.f),
		Params);

	if (!Proxy)
	{
		return nullptr;
	}

	// Kulisse ist nichts, was der Zuschauer auswaehlt - also wie bei den Bauplaetzen keine
	// Klickkollision und keine Kapselanpassung, die gegen die aufgezeichnete Skalierung arbeiten wuerde.
	Proxy->MakeProjectile();
	Proxy->RecordedActorId = State.PropId;
	Proxy->BuiltForClassIndex = static_cast<int32>(State.ClassIndex);
	Proxy->BuildFromClass(ResolveClass(State.ClassIndex), AussehenFuerKlasse(State.ClassIndex));

	PropProxies.Add(State.PropId, Proxy);
	return Proxy;
}

void UReplayPlaybackSubsystem::ApplyProps(const FReplayFrame& Frame)
{
	TSet<uint32> Gesehen;
	Gesehen.Reserve(Frame.Props.Num());

	for (const FReplayPropState& State : Frame.Props)
	{
		AReplayProxyActor* Proxy = AcquirePropProxy(State);
		if (!Proxy)
		{
			continue;
		}

		Gesehen.Add(State.PropId);

		// Ohne Interpolation, wie bei den Bauplaetzen. Die Lava steigt langsam und in kleinen
		// Schritten; ein Blenden zwischen zwei Bildern brachte hier nichts, was den zusaetzlichen
		// Zustand rechtfertigt.
		Proxy->ApplyState(FVector(State.Location), State.GetYawDegrees());

		// Aktor- MAL Instanzskalierung, siehe FReplayPropState::InstanceScale.
		//
		// Der Stellvertreter baut die Komponenten mit ihrer Vorlagen-Transformation nach und haengt
		// sie unter den Aktor. Die Instanzskalierung an den Aktor zu geben ist deshalb gleichwertig
		// damit, sie in die Instanz zu schreiben: die drei Teile der Wand sitzen gegenueber dem
		// Aktor ohne Drehung und ohne Y-Versatz, ihre lokale Y-Achse IST die des Aktors.
		Proxy->SetActorScale3D(FVector(State.Scale) * FVector(State.InstanceScale));

		// Den Creep-Radius nachziehen. Er steckt weder in der Aktor- noch in der Instanzskalierung,
		// sondern im Decal selbst - ohne das stuenden alle Flaechen auf ihrem Startradius.
		if (State.DecalRadius > 0.f)
		{
			ReplayRTS::PushAreaDecalRadius(Proxy, State.DecalRadius);
		}
	}

	TArray<uint32> Verschwunden;
	for (const TPair<uint32, TObjectPtr<AReplayProxyActor>>& Paar : PropProxies)
	{
		if (!Gesehen.Contains(Paar.Key))
		{
			Verschwunden.Add(Paar.Key);
		}
	}

	for (uint32 Id : Verschwunden)
	{
		if (TObjectPtr<AReplayProxyActor>* Proxy = PropProxies.Find(Id))
		{
			if (IsValid(*Proxy))
			{
				(*Proxy)->Destroy();
			}
		}

		PropProxies.Remove(Id);
	}
}

void UReplayPlaybackSubsystem::ApplyRoads(const FReplayFrame& Frame, int32 FrameIndex)
{
	if (!Recording.IsValid())
	{
		return;
	}

	// Gleiches oder naechstes Bild: die Wiedergabe laeuft, eine neue Strasse waechst wie im Spiel.
	// Alles andere ist ein Sprung - dann liegt sie gleich ganz, sonst wuechse beim Spulen das halbe Netz neu.
	const bool bRunning = LastRoadFrame != INDEX_NONE && (FrameIndex == LastRoadFrame || FrameIndex == LastRoadFrame + 1);
	LastRoadFrame = FrameIndex;

	TSet<int32> Liegend;
	Liegend.Reserve(Frame.Roads.Num());
	for (const int32 Index : Frame.Roads)
	{
		if (!Recording->Roads.IsValidIndex(Index))
		{
			continue;
		}
		Liegend.Add(Index);

		const TObjectPtr<AActor>* Vorhanden = RoadProxies.Find(Index);
		if (Vorhanden && IsValid(*Vorhanden))
		{
			continue;
		}
		if (AActor* Road = ReplayRTS::SpawnReplayRoad(GetWorld(), Recording->Roads[Index], bRunning))
		{
			RoadProxies.Add(Index, Road);
		}
	}

	TArray<int32> Weg;
	for (const TPair<int32, TObjectPtr<AActor>>& Paar : RoadProxies)
	{
		if (!Liegend.Contains(Paar.Key))
		{
			Weg.Add(Paar.Key);
		}
	}
	// Beim Springen gibt es kein Einziehen: was sich noch zurueckzieht, ist dann sofort weg.
	if (!bRunning)
	{
		DestroyRetiringRoads();
	}
	for (const int32 Index : Weg)
	{
		if (AActor* Road = RoadProxies[Index].Get(); IsValid(Road))
		{
			// Waehrend die Wiedergabe laeuft, wie im Spiel wieder aufnehmen statt verschwinden lassen.
			if (bRunning)
			{
				RetiringRoads.Add(Road);
				ReplayRTS::RetireReplayRoad(Road);
			}
			else
			{
				Road->Destroy();
			}
		}
		RoadProxies.Remove(Index);
	}
}

void UReplayPlaybackSubsystem::DestroyRetiringRoads()
{
	for (const TWeakObjectPtr<AActor>& Weak : RetiringRoads)
	{
		if (AActor* Road = Weak.Get(); IsValid(Road))
		{
			Road->Destroy();
		}
	}
	RetiringRoads.Reset();
}

void UReplayPlaybackSubsystem::ReleaseAllProxies()
{
	for (TPair<uint32, TObjectPtr<AReplayProxyActor>>& Pair : Proxies)
	{
		if (IsValid(Pair.Value))
		{
			Pair.Value->Destroy();
		}
	}

	Proxies.Reset();

	for (TPair<uint32, TObjectPtr<AReplayProxyActor>>& Pair : ProjectileProxies)
	{
		if (IsValid(Pair.Value))
		{
			Pair.Value->Destroy();
		}
	}

	ProjectileProxies.Reset();

	for (TPair<uint32, TObjectPtr<AReplayProxyActor>>& Pair : WorkAreaProxies)
	{
		if (IsValid(Pair.Value))
		{
			Pair.Value->Destroy();
		}
	}

	WorkAreaProxies.Reset();

	for (TPair<uint32, TObjectPtr<AReplayProxyActor>>& Pair : PropProxies)
	{
		if (IsValid(Pair.Value))
		{
			Pair.Value->Destroy();
		}
	}

	PropProxies.Reset();

	for (TPair<int32, TObjectPtr<AActor>>& Pair : RoadProxies)
	{
		if (IsValid(Pair.Value))
		{
			Pair.Value->Destroy();
		}
	}

	RoadProxies.Reset();
	DestroyRetiringRoads();
	LastRoadFrame = INDEX_NONE;
}

void UReplayPlaybackSubsystem::ApplyVisualOffsets(const FReplayFrame& Frame)
{
	// Erst alles zurueckstellen, was im letzten Bild verstellt war, dann das aktuelle Bild setzen.
	// Ohne das Zuruecksetzen bliebe eine Drohne fuer immer in ihrer letzten Flugstellung stehen,
	// sobald sie aufhoert sich zu bewegen.
	for (const TPair<uint32, TObjectPtr<AReplayProxyActor>>& Pair : Proxies)
	{
		if (IsValid(Pair.Value))
		{
			Pair.Value->SetzeInstanzenAufRuhelage();
		}
	}

	VersatzGesetztAnzahl = 0;

	for (const FReplayVisualOffset& Versatz : Frame.VisualOffsets)
	{
		if (TObjectPtr<AReplayProxyActor>* Proxy = Proxies.Find(Versatz.ActorId))
		{
			if (IsValid(*Proxy))
			{
				(*Proxy)->SetzeInstanzversatz(Versatz.InstanceIndex, Versatz.AlsTransform());
				++VersatzGesetztAnzahl;
			}
		}
	}
}

void UReplayPlaybackSubsystem::ApplyResources(const FReplayFrame& Frame)
{
	if (Frame.TeamResources.Num() == 0)
	{
		return;
	}

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
	if (!Settings->bShowRecordedResources || !Recording.IsValid())
	{
		return;
	}

	// Nicht ueberblenden. Ressourcen sind Zahlen, die der Spieler abliest; ein Zwischenwert
	// zwischen zwei Bildern waere ein Stand, den es nie gab.
	ReplayRTS::PushPlayerResources(GetWorld(), Recording->LocalTeamId, Frame.TeamResources);
}

void UReplayPlaybackSubsystem::SetLiveEffectsSuppressed(bool bUnterdruecken)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	if (!bUnterdruecken)
	{
		for (const TWeakObjectPtr<UFXSystemComponent>& Schwach : UnterdruectkeEffekte)
		{
			if (UFXSystemComponent* Komponente = Schwach.Get())
			{
				Komponente->Activate();
			}
		}
		UnterdruectkeEffekte.Reset();
		return;
	}

	// Laufende Effekte der lebenden Welt stilllegen.
	//
	// SetLiveUnitsHidden nimmt sich Einheiten, Bauplaetze und die konfigurierte Kulisse vor - alles
	// andere bleibt stehen. Ein Wegpunkt (AWaypoint) ist nichts davon, traegt aber eine dauerhaft
	// laufende Niagara-Komponente. Die lief also waehrend der Wiedergabe weiter, waehrend die
	// Aufnahme ihre eigene Kopie desselben Effekts anzuendete: der gemeldete Fall "zwei Niagara auf
	// der Karte, wenn der Wegpunkt versetzt wurde" - eine am alten Platz aus der Aufnahme, eine am
	// neuen vom lebenden Aktor.
	//
	// Absichtlich ueber die Komponente statt ueber den Aktor: das trifft auch Effekte, die an gar
	// keinem Aktor haengen (SpawnSystemAtLocation), und braucht keinerlei Projektwissen.
	//
	// Der Zeitpunkt ist entscheidend: dieser Durchgang laeuft, BEVOR die Wiedergabe den ersten
	// eigenen Effekt anzuendet. Was danach entsteht, gehoert dem Replay und wird nicht angefasst.
	UnterdruectkeEffekte.Reset();

	for (TObjectIterator<UFXSystemComponent> It; It; ++It)
	{
		UFXSystemComponent* Komponente = *It;
		if (!IsValid(Komponente) || Komponente->GetWorld() != World || !Komponente->IsActive())
		{
			continue;
		}

		Komponente->Deactivate();
		UnterdruectkeEffekte.Add(Komponente);
	}

	UE_LOG(LogReplayModule, Log, TEXT("Lebende Effekte fuer die Wiedergabe: %d stillgelegt."),
		UnterdruectkeEffekte.Num());
}

void UReplayPlaybackSubsystem::SetLiveUnitsHidden(bool bHidden)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();

	if (bHidden)
	{
		HiddenLiveActors.Reset();
		DecalOnlyHiddenActors.Reset();

		// Hidden by base type rather than by RTSUnitTemplate class: this file must not depend on
		// that plugin's headers - the integration is the only place allowed to know about them.
		// Every recorded unit is a Pawn, so that is the net to cast.
		const APlayerController* PC = World->GetFirstPlayerController();
		const APawn* PlayerPawn = PC ? PC->GetPawn() : nullptr;

		int32 CandidateCount = 0;
		int32 PawnCount = 0;
		int32 WorkAreaCount = 0;
		int32 AlreadyHiddenCount = 0;
		int32 DurchgedruecktCount = 0;
		int32 EntferntCount = 0;
		int32 DecalAusCount = 0;

		for (TActorIterator<AActor> It(World); It; ++It)
		{
			AActor* Actor = *It;
			if (!IsValid(Actor) || Actor == PlayerPawn || Actor->IsA(AReplayProxyActor::StaticClass()))
			{
				continue;
			}

			// Pawns are the units; work areas are plain actors and are matched by class name so this
			// file stays free of RTSUnitTemplate headers. Without hiding them the replay would show the
			// live resource nodes on top of the recorded ones.
			const bool bIsUnit = Actor->IsA(APawn::StaticClass());
			const bool bIsWorkArea = Actor->GetClass()->GetName().Contains(TEXT("WorkArea"));

			// Die aufgezeichnete Kulisse gehoert genauso weg wie Einheiten und Bauplaetze. Ohne das
			// laeuft z.B. der lebende Lava-Aktor waehrend der Wiedergabe auf SEINER Uhr weiter und
			// steigt ueber dem Stellvertreter, der den aufgezeichneten Stand zeigt - man saehe zwei
			// Lavaflaechen auf verschiedenen Hoehen. Klassen kommen aus der Konfiguration, damit
			// diese Datei weiter keine Projektklasse kennt.
			bool bIsProp = false;
			for (const FSoftClassPath& Pfad : Settings->RecordedPropClasses)
			{
				if (UClass* Klasse = Pfad.ResolveClass())
				{
					if (Actor->IsA(Klasse))
					{
						bIsProp = true;
						break;
					}
				}
			}

			// Nur-Ausblenden: was aus dem Bild muss, aber als Stellvertreter wertlos oder zu
			// zahlreich fuer eine Aufzeichnung ist. Ohne das blieben die Creep-Flaechen der Xeno
			// stehen und malten waehrend der Wiedergabe weiter in die Runtime Virtual Texture -
			// siehe PlaybackHiddenClasses in den Einstellungen.
			bool bIsHiddenOnly = false;
			for (const FSoftClassPath& Pfad : Settings->PlaybackHiddenClasses)
			{
				if (UClass* Klasse = Pfad.ResolveClass())
				{
					if (Actor->IsA(Klasse))
					{
						bIsHiddenOnly = true;
						break;
					}
				}
			}

			// Nur-Ausblenden bekommt einen eigenen, minimalen Weg: Sichtbarkeit und Kollision des
			// Aktors bleiben unangetastet - darueber entscheidet weiter der Nebel. Abgeschaltet wird
			// ausschliesslich das, was am Aktorzustand ohnehin vorbeilaeuft, naemlich das Schreiben
			// in die Runtime Virtual Texture.
			//
			// Das muss VOR der Abkuerzung fuer bereits versteckte Aktoren stehen: eine vom Nebel
			// verdeckte Creep-Flaeche ist "hidden" und malt trotzdem weiter.
			if (bIsHiddenOnly)
			{
				if (ReplayRTS::PushLiveUnitVisual(Actor, false))
				{
					++DecalAusCount;
					DecalOnlyHiddenActors.Add(Actor);
				}
				continue;
			}

			if (!bIsUnit && !bIsWorkArea && !bIsProp)
			{
				continue;
			}

			++CandidateCount;
			if (bIsUnit) { ++PawnCount; } else { ++WorkAreaCount; }

			// Something already invisible stays that way - and is counted, because on a client most
			// units are hidden by fog and that is what makes the client's number so much smaller.
			if (Actor->IsHidden())
			{
				// Das Schreiben in die Runtime Virtual Texture haengt NICHT an der Sichtbarkeit des
				// Aktors: eine versteckte Creep-Flaeche malt munter weiter. Deshalb auch hier
				// durchdruecken, statt sich auf IsHidden() zu verlassen.
				ReplayRTS::PushLiveUnitVisual(Actor, false);
				++AlreadyHiddenCount;
				continue;
			}

			// ENTFERNEN statt verstecken, wenn so eingestellt.
			//
			// Verstecken allein genuegt nicht: eine unsichtbare Einheit laeuft weiter, sammelt
			// Ressourcen und kaempft. Das Replay zeigte dann eine Vergangenheit, hinter der sich die
			// Gegenwart weiterdrehte - gemeldet als "die Einheiten sammeln versteckt immer noch".
			//
			// Das ist nicht rueckgaengig zu machen, und auf dem Server zaehlt die Siegbedingung im
			// Sekundentakt lebende Gebaeude. Beides ist so gewollt (Nutzerentscheidung vom
			// 08.09.2026) und ueber bDestroyLiveActorsDuringPlayback abschaltbar.
			if (Settings->bDestroyLiveActorsDuringPlayback)
			{
				Actor->Destroy();
				++EntferntCount;
				continue;
			}

			Actor->SetActorHiddenInGame(true);
			Actor->SetActorEnableCollision(false);

			// SetActorHiddenInGame allein genuegt seit der Umstellung auf ISM/Vertexanimation nicht
			// mehr: gezeichnet wird eine Instanz in einer gepoolten ISM, die am
			// UnitVisualISMManagerActor haengt und von der Sichtbarkeit des Aktors nichts mitbekommt.
			// RTSUnitTemplate wertet IsHidden() zwar aus, fragt aber nur nach, wenn der
			// Sichtbarkeitsprozessor die Einheit anstoesst - und der stoesst nur bei einer
			// Nebel-AENDERUNG an. Beim Start einer Wiedergabe aendert sich am Nebel nichts, also blieb
			// die lebende Armee neben dem Replay stehen. Hier wird der Weg direkt angestossen.
			if (ReplayRTS::PushLiveUnitVisual(Actor, false))
			{
				++DurchgedruecktCount;
			}

			HiddenLiveActors.Add(Actor);
		}

		// Broken down on purpose: "1 hidden" on a client next to "67" on the server says the client
		// barely has these actors at all, not that hiding failed - and those are very different problems.
		// "durchgedrueckt" ist die entscheidende Zahl bei ISM-Einheiten: SetActorHiddenInGame allein
		// laesst ihre gepoolte Instanz stehen. Steht hier 0, obwohl Einheiten versteckt wurden, ist
		// die RTSUnitTemplate-Anbindung nicht da und Spiel und Replay laufen wieder uebereinander.
		UE_LOG(LogReplayModule, Log,
			TEXT("Lebende Aktoren fuer die Wiedergabe [%s]: %d von %d Kandidaten versteckt, %d ENTFERNT (%d Einheiten, %d Bauplaetze, %d schon versteckt, %d ISM-Sichtbarkeit durchgedrueckt, %d Flaechen-Decals abgeschaltet)."),
			World->GetNetMode() == NM_Client ? TEXT("Client") : TEXT("Server"),
			HiddenLiveActors.Num(), CandidateCount, EntferntCount, PawnCount, WorkAreaCount,
			AlreadyHiddenCount, DurchgedruecktCount, DecalAusCount);
	}
	else
	{
		for (const TWeakObjectPtr<AActor>& Weak : HiddenLiveActors)
		{
			if (AActor* Actor = Weak.Get())
			{
				Actor->SetActorHiddenInGame(false);
				Actor->SetActorEnableCollision(true);

				// Gegenstueck zum Ausblenden: ohne diesen Anstoss bliebe die ISM-Instanz auch nach
				// dem Replay auf Nullgroesse stehen, bis sich zufaellig der Nebel aendert.
				ReplayRTS::PushLiveUnitVisual(Actor, true);
			}
		}

		HiddenLiveActors.Reset();

		// Gegenstueck zum Nur-Ausblenden: das Schreiben in die Runtime Virtual Texture wieder
		// freigeben. SetVirtualTextureWritingEnabled merkt sich den Zustand von vorher, eine
		// Flaeche, die ohnehin nicht gemalt hat, bleibt also aus.
		for (const TWeakObjectPtr<AActor>& Weak : DecalOnlyHiddenActors)
		{
			if (AActor* Actor = Weak.Get())
			{
				ReplayRTS::PushLiveUnitVisual(Actor, true);
			}
		}

		DecalOnlyHiddenActors.Reset();
	}
}

bool UReplayPlaybackSubsystem::JumpCameraToNormalized(float U, float V)
{
	UWorld* World = GetWorld();
	if (!World || !Recording.IsValid())
	{
		return false;
	}

	const double ExtentX = Recording->WorldMax.X - Recording->WorldMin.X;
	const double ExtentY = Recording->WorldMax.Y - Recording->WorldMin.Y;
	if (FMath::IsNearlyZero(ExtentX) || FMath::IsNearlyZero(ExtentY))
	{
		return false;
	}

	// Umkehrung von FReplayRecording::WorldToNormalized: dort wird Welt-X auf U und Welt-Y auf V
	// abgebildet. Wer das vertauscht, landet auf einer nicht quadratischen Karte sofort daneben.
	const double WeltX = Recording->WorldMin.X + U * ExtentX;
	const double WeltY = Recording->WorldMin.Y + V * ExtentY;

	APlayerController* PC = World->GetFirstPlayerController();
	AActor* Kamera = PC ? PC->GetViewTarget() : nullptr;
	if (!Kamera)
	{
		return false;
	}

	// Nur X und Y: die Hoehe ist die eingestellte Kamerahoehe des Spiels, und die auf den
	// aufgezeichneten Bodenpunkt zu setzen wuerde die Kamera in die Landschaft stellen.
	FVector Ziel = Kamera->GetActorLocation();
	Ziel.X = WeltX;
	Ziel.Y = WeltY;
	Kamera->SetActorLocation(Ziel, /*bSweep=*/false, nullptr, ETeleportType::TeleportPhysics);

	// Sichtbar, nicht Verbose: ob der Sprung an der richtigen Stelle landet, laesst sich nur mit
	// diesen Zahlen beurteilen, und die Drehrichtung der Karte war schon einmal falsch herum.
	UE_LOG(LogReplayModule, Display, TEXT("Minimap-Klick: %.3f/%.3f -> Welt %.0f/%.0f (%s)."),
		U, V, WeltX, WeltY, *Kamera->GetName());
	return true;
}

void UReplayPlaybackSubsystem::SetFogDisabled(bool bDisabled)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
	if (!Settings->bDisableFogDuringPlayback || Settings->FogActorNameFilter.IsEmpty())
	{
		return;
	}

	if (bDisabled)
	{
		if (AusgeschalteterNebel.Num() > 0)
		{
			return;
		}

		int32 NebelAktoren = 0;
		int32 SchonAus = 0;

		for (TActorIterator<AActor> It(World); It; ++It)
		{
			AActor* Actor = *It;
			if (!IsValid(Actor) || !Actor->GetClass()->GetName().Contains(Settings->FogActorNameFilter))
			{
				continue;
			}

			++NebelAktoren;

			for (UActorComponent* Komponente : Actor->GetComponents())
			{
				UPostProcessComponent* PP = Cast<UPostProcessComponent>(Komponente);
				if (!PP)
				{
					continue;
				}

				if (!PP->bEnabled)
				{
					++SchonAus;
					continue;
				}

				PP->bEnabled = false;
				AusgeschalteterNebel.Add(PP);
			}
		}

		// Alle drei Zahlen getrennt: "0 abgeschaltet" heisst je nach Begleitzahl "es gibt keinen
		// Nebelaktor" (Namensfilter passt nicht) oder "der Nebel war ohnehin aus". Das sind zwei
		// verschiedene Fehler, und ohne die Aufschluesselung sieht man den ersten nie.
		UE_LOG(LogReplayModule, Log,
			TEXT("Kriegsnebel fuer die Wiedergabe: %d Nebelaktor(en) gefunden, %d Post-Process abgeschaltet, %d waren schon aus."),
			NebelAktoren, AusgeschalteterNebel.Num(), SchonAus);

		NebelAktorenGefunden = NebelAktoren;
		return;
	}

	for (const TWeakObjectPtr<UPostProcessComponent>& Schwach : AusgeschalteterNebel)
	{
		if (UPostProcessComponent* PP = Schwach.Get())
		{
			PP->bEnabled = true;
		}
	}

	AusgeschalteterNebel.Reset();
}

void UReplayPlaybackSubsystem::SpeiseNebel()
{
	UWorld* World = GetWorld();
	if (!World || !Recording.IsValid())
	{
		return;
	}

	int32 FrameA = INDEX_NONE;
	int32 FrameB = INDEX_NONE;
	float Alpha = 0.f;
	ResolveFrames(PlaybackTime, FrameA, FrameB, Alpha);
	if (FrameA == INDEX_NONE)
	{
		return;
	}

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
	const FReplayFrame& Bild = Recording->Frames[FrameA];

	TArray<FVector> Orte;
	TArray<float> Weiten;
	Orte.Reserve(Bild.Actors.Num());
	Weiten.Reserve(Bild.Actors.Num());

	for (const FReplayActorState& Zustand : Bild.Actors)
	{
		// Tote decken nichts mehr auf. Ohne das bliebe der Ort eines gefallenen Trupps bis zum
		// Ende der Aufnahme hell, weil er in jedem Bild noch mit Gesundheit 0 auftaucht.
		if (Zustand.HealthPercent == 0)
		{
			continue;
		}

		const int32 Index = static_cast<int32>(Zustand.ClassIndex);

		float* Gemerkt = SichtweiteJeKlasse.Find(Index);
		if (!Gemerkt)
		{
			// Einmal je Klasse vom Klassenstandard lesen. Pro Einheit und Bild waere das viel zu
			// teuer - ResolveClass geht ueber die Assetregistrierung.
			float Weite = ReplayRTS::GetClassSightRadius(ResolveClass(Zustand.ClassIndex));
			if (Weite <= 0.f)
			{
				Weite = Settings->ReplayFallbackSightRadius;
			}
			Gemerkt = &SichtweiteJeKlasse.Add(Index, Weite);
		}

		Orte.Add(FVector(Zustand.Location));
		Weiten.Add(*Gemerkt);
	}

	const int32 Gespeist = ReplayRTS::FeedFogOfWar(World, Orte, Weiten);

	if (Gespeist == 0)
	{
		// Kein Nebelaktor da. Einmal melden - und weiter versuchen, denn auf dem Client richtet
		// der Controller den Nebel erst ein, wenn er steht.
		if (!bNebelFehltGemeldet)
		{
			bNebelFehltGemeldet = true;
			UE_LOG(LogReplayModule, Warning,
				TEXT("Kriegsnebel: kein Nebelaktor in dieser Welt - die Wiedergabe kann die Maske nicht speisen."));
		}

		ReplayRTS::EnsureFogReady(World);
	}
	else if (bNebelFehltGemeldet)
	{
		bNebelFehltGemeldet = false;
		UE_LOG(LogReplayModule, Log, TEXT("Kriegsnebel: %d Nebelaktor(en) gefunden, Maske wird gespeist."), Gespeist);
	}
}

void UReplayPlaybackSubsystem::HalteNebelAus()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
	if (!Settings->bDisableFogDuringPlayback || Settings->FogActorNameFilter.IsEmpty())
	{
		return;
	}

	// Nachfassen statt einmal abschalten.
	//
	// ACustomControllerBase::Multi_InitFogOfWar ruft AFogActor::InitializeFogPostProcess ERST, wenn
	// alle Teams ihre Id haben - das ist NACH dem Wiedergabestart. Der einmalige Ausschalter lief
	// also gegen ein Post-Process, das kurz darauf wieder eingeschaltet wurde. Weil die Wiedergabe
	// alle lebenden Einheiten entfernt, gibt es dann keine Sichtquelle mehr und die Karte liegt
	// vollstaendig unter Nebel - das vom Nutzer gemeldete "FoW wird nicht korrekt gezeigt".
	//
	// Laeuft auf Server UND Client: das Post-Process ist rein oertlich, jede Seite schaltet ihr
	// eigenes ab.
	int32 ErneutAus = 0;
	for (TActorIterator<AActor> It(World); It; ++It)
	{
		AActor* Actor = *It;
		if (!IsValid(Actor) || !Actor->GetClass()->GetName().Contains(Settings->FogActorNameFilter))
		{
			continue;
		}

		for (UActorComponent* Komponente : Actor->GetComponents())
		{
			UPostProcessComponent* PP = Cast<UPostProcessComponent>(Komponente);
			if (PP && PP->bEnabled)
			{
				PP->bEnabled = false;
				AusgeschalteterNebel.AddUnique(PP);
				++ErneutAus;
			}
		}
	}

	if (ErneutAus > 0)
	{
		UE_LOG(LogReplayModule, Log,
			TEXT("Kriegsnebel: %d Post-Process nachtraeglich wieder abgeschaltet (jemand hat ihn nach dem Wiedergabestart eingeschaltet)."),
			ErneutAus);
	}
}

void UReplayPlaybackSubsystem::SetGameMenuHidden(bool bHidden)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	if (bHidden)
	{
		// Nur einmal einsammeln: ein zweiter Durchlauf wuerde die schon eingeklappten Widgets als
		// "war vorher unsichtbar" merken und sie beim Verlassen des Replays nie wieder zeigen.
		if (bGameMenuHidden)
		{
			return;
		}

		HiddenGameMenus.Reset();

		for (TObjectIterator<UUserWidget> It; It; ++It)
		{
			UUserWidget* Widget = *It;
			if (!IsValid(Widget) || Widget->GetWorld() != World || !Widget->IsInViewport())
			{
				continue;
			}

			// Getroffen wird ueber den Klassennamen samt Elternkette: das faengt sowohl die
			// C++-Klasse UMapMenuWidget als auch jedes BP_MapMenuWidget_*_C, ohne dass dieses
			// Modul den Header des RTSUnitTemplate einbinden muss.
			bool bIstMenue = false;
			for (const UClass* Klasse = Widget->GetClass(); Klasse; Klasse = Klasse->GetSuperClass())
			{
				if (Klasse->GetName().Contains(TEXT("MapMenu")))
				{
					bIstMenue = true;
					break;
				}
			}

			if (!bIstMenue || Widget->GetVisibility() == ESlateVisibility::Collapsed)
			{
				continue;
			}

			Widget->SetVisibility(ESlateVisibility::Collapsed);
			HiddenGameMenus.Add(Widget);
		}

		bGameMenuHidden = true;

		UE_LOG(LogReplayModule, Log, TEXT("Spielmenue fuer die Wiedergabe eingeklappt [%s]: %d Widget(s)."),
			World->GetNetMode() == NM_Client ? TEXT("Client") : TEXT("Server"), HiddenGameMenus.Num());
	}
	else
	{
		for (const TWeakObjectPtr<UUserWidget>& Schwach : HiddenGameMenus)
		{
			if (UUserWidget* Widget = Schwach.Get())
			{
				Widget->SetVisibility(ESlateVisibility::Visible);
			}
		}

		HiddenGameMenus.Reset();
		bGameMenuHidden = false;
	}
}

void UReplayPlaybackSubsystem::ToggleGameMenu()
{
	SetGameMenuHidden(!bGameMenuHidden);
}

void UReplayPlaybackSubsystem::PollSelectionInput()
{
	UWorld* World = GetWorld();
	APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
	if (!PC)
	{
		return;
	}

	// Polling instead of binding: an input binding would have to be installed on the project's own
	// controller, and this module is not allowed to reach into it. Edge-detected so holding the
	// button does not re-select every tick.
	const bool bDown = PC->IsInputKeyDown(EKeys::LeftMouseButton);
	const bool bJustPressed = bDown && !bSelectKeyWasDown;
	bSelectKeyWasDown = bDown;

	if (bJustPressed)
	{
		SelectProxyUnderCursor();
	}
}

namespace
{
	// Ein Klick auf einen Knopf (Replay-Leiste, Menue) waehlt nichts ab und schliesst keine Karte.
	bool KlickAufBedienelement()
	{
		if (!FSlateApplication::IsInitialized())
		{
			return false;
		}
		static const FName Typen[] = {
			TEXT("SButton"), TEXT("SCheckBox"), TEXT("SSlider"), TEXT("SSpinBox<float>"), TEXT("SComboButton"),
			TEXT("SEditableText"), TEXT("SEditableTextBox") };
		FSlateApplication& Slate = FSlateApplication::Get();
		const FWidgetPath Pfad = Slate.LocateWindowUnderMouse(Slate.GetCursorPos(), Slate.GetInteractiveTopLevelWindows());
		for (int32 i = Pfad.Widgets.Num() - 1; i >= 0; --i)
		{
			const FName Typ = Pfad.Widgets[i].Widget->GetType();
			for (const FName& Bedien : Typen)
			{
				if (Typ == Bedien)
				{
					return true;
				}
			}
		}
		return false;
	}
}

const FReplayUnitStats* UReplayPlaybackSubsystem::FindeKartenwerte(uint32 ActorId, float Zeit)
{
	if (!Recording.IsValid())
	{
		return nullptr;
	}
	if (!bKartenIndexGebaut)
	{
		bKartenIndexGebaut = true;
		KartenwerteJeEinheit.Reset();
		for (int32 i = 0; i < Recording->UnitStats.Num(); ++i)
		{
			KartenwerteJeEinheit.FindOrAdd(Recording->UnitStats[i].ActorId).Add(i);
		}
	}
	const TArray<int32>* Liste = KartenwerteJeEinheit.Find(ActorId);
	if (!Liste || Liste->Num() == 0)
	{
		return nullptr;
	}
	// Zeitlich geordnet aufgezeichnet - der letzte Eintrag bis Zeit gilt, vor dem ersten der erste.
	int32 Treffer = (*Liste)[0];
	for (const int32 Index : *Liste)
	{
		if (Recording->UnitStats[Index].TimeSeconds > Zeit + KINDA_SMALL_NUMBER)
		{
			break;
		}
		Treffer = Index;
	}
	return &Recording->UnitStats[Treffer];
}

AReplayProxyActor* UReplayPlaybackSubsystem::SelectProxyUnderCursor()
{
	UWorld* World = GetWorld();
	APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
	if (!PC || KlickAufBedienelement())
	{
		return nullptr;
	}

	FHitResult Hit;
	if (!PC->GetHitResultUnderCursor(ECC_Visibility, false, Hit))
	{
		ClearSelection();
		return nullptr;
	}

	AReplayProxyActor* Proxy = Cast<AReplayProxyActor>(Hit.GetActor());
	if (!Proxy)
	{
		ClearSelection();
		return nullptr;
	}

	if (SelectedProxy.Get() == Proxy)
	{
		return Proxy;
	}

	ClearSelection();

	Proxy->SetSelected(true);
	SelectedProxy = Proxy;

	// Die Einheitenkarte wie im Spiel - fuer eigene wie fuer feindliche Einheiten.
	KarteSeitAktualisierung = 0.f;
	ReplayRTS::ShowProxyCard(World, Proxy->BuiltForClassIndex != INDEX_NONE ? ResolveClass(static_cast<uint16>(Proxy->BuiltForClassIndex)) : nullptr,
		FindeKartenwerte(Proxy->RecordedActorId, PlaybackTime), Proxy->HealthFraction, Proxy);

	UE_LOG(LogReplayModule, Verbose, TEXT("Replay selection: %s (team %d, %.0f %% health)."),
		*Proxy->DisplayName, Proxy->TeamId, Proxy->HealthFraction * 100.f);

	OnProxySelected.Broadcast(Proxy);
	return Proxy;
}

void UReplayPlaybackSubsystem::ClearSelection()
{
	if (AReplayProxyActor* Proxy = SelectedProxy.Get())
	{
		Proxy->SetSelected(false);
	}

	if (SelectedProxy.IsValid())
	{
		SelectedProxy.Reset();
		OnProxySelected.Broadcast(nullptr);
	}
	// Ein Klick ins Leere schliesst die Karte.
	ReplayRTS::HideProxyCard(GetWorld());
}

void UReplayPlaybackSubsystem::LogAnimStateBreakdown()
{
	if (!bActive || !Recording.IsValid())
	{
		UE_LOG(LogReplayModule, Display, TEXT("Anim states: no playback running."));
		return;
	}

	int32 FrameA = INDEX_NONE;
	int32 FrameB = INDEX_NONE;
	float Alpha = 0.f;
	ResolveFrames(PlaybackTime, FrameA, FrameB, Alpha);

	if (FrameA == INDEX_NONE)
	{
		return;
	}

	// What the recording says.
	TMap<uint8, int32> Recorded;
	for (const FReplayActorState& State : Recording->Frames[FrameA].Actors)
	{
		Recorded.FindOrAdd(State.AnimStateIndex)++;
	}

	// What the proxies are actually showing.
	TMap<uint8, int32> Live;
	int32 WithoutAnimInstance = 0;
	for (const TPair<uint32, TObjectPtr<AReplayProxyActor>>& Pair : Proxies)
	{
		if (!IsValid(Pair.Value))
		{
			continue;
		}

		const uint8 Actual = ReplayRTS::ReadAnimState(Pair.Value->SkeletalMesh);
		if (Actual == 255)
		{
			++WithoutAnimInstance;
			continue;
		}

		Live.FindOrAdd(Actual)++;
	}

	UE_LOG(LogReplayModule, Display, TEXT("Anim states at %.1f s (frame %d):"), PlaybackTime, FrameA);

	// Aufgezeichnetes Aussehen je Klasse. Das ist die Kontrollzeile fuer "Gebaeude/Bauplatz sieht
	// falsch aus": steht dort die erwartete Komponente nicht drin, hat der Rekorder sie auf der
	// lebenden Instanz nicht als sichtbar gesehen - dann liegt es dort und nicht an der Wiedergabe.
	int32 KlassenErfasst = 0;
	for (int32 i = 0; i < Recording->ClassTable.Num(); ++i)
	{
		if (!Recording->ClassVisuals.IsValidIndex(i) || !Recording->ClassVisuals[i].bCaptured)
		{
			continue;
		}

		++KlassenErfasst;

		FString Namen;
		for (const FName& N : Recording->ClassVisuals[i].VisibleComponents)
		{
			if (!Namen.IsEmpty()) { Namen += TEXT(", "); }
			Namen += N.ToString();
		}

		FString Klasse = Recording->ClassTable[i].GetAssetName();
		Klasse.RemoveFromEnd(TEXT("_C"));
		UE_LOG(LogReplayModule, Display, TEXT("  Aussehen  %-44s [%s]"), *Klasse,
			Namen.IsEmpty() ? TEXT("KEINE sichtbare Meshkomponente") : *Namen);
	}

	UE_LOG(LogReplayModule, Display, TEXT("  Aussehen erfasst fuer %d von %d Klassen."),
		KlassenErfasst, Recording->ClassTable.Num());

	// Ressourcen: aufgezeichnet gegen das, was jetzt in der Anzeige steht.
	{
		const TArray<float>& Aufgezeichnet = Recording->Frames[FrameA].TeamResources;
		TArray<float> Jetzt;
		ReplayRTS::GatherPlayerResources(GetWorld(), Recording->LocalTeamId, Jetzt);

		FString Zeile;
		for (int32 i = 0; i < Aufgezeichnet.Num(); ++i)
		{
			Zeile += FString::Printf(TEXT("%.0f/%s "), Aufgezeichnet[i],
				Jetzt.IsValidIndex(i) ? *FString::Printf(TEXT("%.0f"), Jetzt[i]) : TEXT("-"));
		}

		UE_LOG(LogReplayModule, Display, TEXT("  Ressourcen (aufgezeichnet/angezeigt, Team %d): %s"),
			Recording->LocalTeamId, Aufgezeichnet.Num() ? *Zeile : TEXT("nicht aufgezeichnet"));
	}

	// Klaenge in der Aufnahme. Musik gehoert hier NICHT hinein - stuende sie drin, spielte sie bei
	// der Wiedergabe ein zweites Mal ueber die laufende.
	{
		int32 Klaenge = 0;
		for (const FReplayEffectEvent& E : Recording->Effects)
		{
			if (E.Kind == EReplayEffectKind::Sound) { ++Klaenge; }
		}
		UE_LOG(LogReplayModule, Display, TEXT("  Effekte: %d gesamt, davon %d Klaenge."),
			Recording->Effects.Num(), Klaenge);
	}

	UE_LOG(LogReplayModule, Display,
		TEXT("  Instanzversatz (Tweens/Drohnenflug): %d in diesem Bild aufgezeichnet, %d gesetzt."),
		Recording->Frames[FrameA].VisualOffsets.Num(), VersatzGesetztAnzahl);

	// Bauplaetze und ihr dynamisches Material.
	{
		int32 VomTypBauplatz = 0;
		int32 MitFortschritt = 0;
		for (const FReplayWorkAreaState& Zustand : Recording->Frames[FrameA].WorkAreas)
		{
			if (Zustand.AreaType == 7)
			{
				++VomTypBauplatz;
				if (Zustand.BuildProgress > 0) { ++MitFortschritt; }
			}
		}

		UE_LOG(LogReplayModule, Display,
			TEXT("  Bauplaetze: %d Flaechen im Bild, davon %d vom Typ BuildArea (%d mit Fortschritt > 0); Material gesetzt bei %d, uebersprungen bei %d."),
			Recording->Frames[FrameA].WorkAreas.Num(), VomTypBauplatz, MitFortschritt,
			BauplaetzeMitMaterial, BauplaetzeOhneMaterial);
	}

	for (const TPair<uint8, int32>& Pair : Recorded)
	{
		UE_LOG(LogReplayModule, Display, TEXT("  recorded %-24s %d"),
			*ReplayRTS::GetStateName(Pair.Key), Pair.Value);
	}

	for (const TPair<uint8, int32>& Pair : Live)
	{
		UE_LOG(LogReplayModule, Display, TEXT("  showing  %-24s %d"),
			*ReplayRTS::GetStateName(Pair.Key), Pair.Value);
	}

	UE_LOG(LogReplayModule, Display, TEXT("  proxies without an RTS anim instance: %d"), WithoutAnimInstance);

	// Vertexanimation: "kein Animationsobjekt" ist bei diesen Einheiten KEIN Fehler, sondern der
	// Normalfall - sie haben gar kein Skelettmesh mehr. Ob bei ihnen etwas laeuft, steht nicht am
	// Skelett, sondern in den Instanzdaten der ISM. Ohne diese Zeilen sieht "60 proxies without an
	// RTS anim instance" nach einem Totalausfall aus, obwohl alles stimmt.
	int32 MitISM = 0, ISMOhneMesh = 0, ISMOhneDaten = 0, ISMBewegt = 0;
	FString ErsteISMZeile;

	// Wer keine Instanzdaten hat, ist meist voellig in Ordnung: ein Gebaeude ohne
	// ISMAnimationDataTable HAT keine Vertexanimation. Ohne die Namen ist die blosse Zahl aber nicht
	// zu deuten - "12 ohne Instanzdaten" liest sich wie ein Ausfall, auch wenn es 12 Gebaeude sind.
	TMap<FString, int32> OhneDatenKlassen;
	for (const TPair<uint32, TObjectPtr<AReplayProxyActor>>& Pair : Proxies)
	{
		AReplayProxyActor* P = Pair.Value;
		if (!IsValid(P) || !P->InstancedMesh)
		{
			continue;
		}

		++MitISM;
		if (!P->InstancedMesh->GetStaticMesh() || P->InstancedMesh->GetInstanceCount() == 0)
		{
			++ISMOhneMesh;
			continue;
		}

		// Es gibt keinen Lesezugriff auf eine einzelne Instanz - PerInstanceSMCustomData ist ein
		// flaches Feld ueber ALLE Instanzen, Instanz i beginnt bei i * NumCustomDataFloats.
		const int32 Breite = P->InstancedMesh->NumCustomDataFloats;
		const TArray<float>& Daten = P->InstancedMesh->PerInstanceSMCustomData;

		// Index 4 und 5 sind Start- und Endbild. Sind sie gleich, steht die Einheit auf einem
		// einzigen Bild - genau das Standbild, das gemeldet wurde.
		const bool bHatDaten = Breite >= 13 && Daten.Num() >= Breite;
		if (!bHatDaten || FMath::IsNearlyEqual(Daten[4], Daten[5]))
		{
			++ISMOhneDaten;
			OhneDatenKlassen.FindOrAdd(P->DisplayName)++;
		}
		else
		{
			++ISMBewegt;
			if (ErsteISMZeile.IsEmpty())
			{
				ErsteISMZeile = FString::Printf(
					TEXT("%s: Clip=%.0f Bilder %.0f..%.0f Tempo=%.2f Blend=%.2f Startzeit=%.1f"),
					*P->DisplayName, Daten[1], Daten[4], Daten[5], Daten[11], Daten[10], Daten[3]);
			}
		}
	}

	UE_LOG(LogReplayModule, Display,
		TEXT("  Vertexanimation: %d Stellvertreter mit ISM, davon %d ohne Mesh/Instanz, %d ohne Instanzdaten (Standbild), %d animiert."),
		MitISM, ISMOhneMesh, ISMOhneDaten, ISMBewegt);
	if (!ErsteISMZeile.IsEmpty())
	{
		UE_LOG(LogReplayModule, Display, TEXT("  Beispiel %s"), *ErsteISMZeile);
	}
	for (const TPair<FString, int32>& Pair : OhneDatenKlassen)
	{
		UE_LOG(LogReplayModule, Display, TEXT("  ohne Instanzdaten  %-44s %d"), *Pair.Key, Pair.Value);
	}

	// Woraus jeder Stellvertreter gebaut wurde. Das ist die Zeile, mit der sich "Gebaeude fehlt im
	// Replay" ohne Raten aufloesen laesst: sie unterscheidet das aufgezeichnete Aussehen vom
	// Ausweichweg und beide vom Fall "gar kein Mesh gefunden".
	TMap<FString, FString> Aufbau;
	TMap<FString, int32> OhneMesh;

	// Bauplaetze und Kulisse gehoeren mit hinein: sie liegen in eigenen Listen, und genau deshalb
	// stand der falsch dargestellte Bauplatz beim ersten Durchgang in keiner Diagnosezeile.
	auto Sammle = [&Aufbau, &OhneMesh](const TMap<uint32, TObjectPtr<AReplayProxyActor>>& Liste)
	{
		for (const TPair<uint32, TObjectPtr<AReplayProxyActor>>& Pair : Liste)
		{
			if (!IsValid(Pair.Value))
			{
				continue;
			}

			// Nicht nur WOHER das Aussehen kam, sondern auch WAS dabei herauskam: Mesh, Anzahl der
			// Instanzen und wo der Stellvertreter steht. "Gebaeude unsichtbar" kann heissen: kein
			// Mesh, keine Instanz, oder ein Mesh an einer unmoeglichen Stelle - ohne diese Zahlen
			// sind das drei nicht unterscheidbare Faelle.
			FString Details;
			if (const UInstancedStaticMeshComponent* Ism = Pair.Value->InstancedMesh)
			{
				Details = FString::Printf(TEXT(" | ISM %s x%d"),
					*GetNameSafe(Ism->GetStaticMesh()), Ism->GetInstanceCount());
			}
			else if (Pair.Value->StaticMesh && Pair.Value->StaticMesh->GetStaticMesh())
			{
				Details = FString::Printf(TEXT(" | Statik %s"), *GetNameSafe(Pair.Value->StaticMesh->GetStaticMesh()));
			}
			else if (Pair.Value->SkeletalMesh && Pair.Value->SkeletalMesh->GetSkeletalMeshAsset())
			{
				Details = FString::Printf(TEXT(" | Skelett %s"), *GetNameSafe(Pair.Value->SkeletalMesh->GetSkeletalMeshAsset()));
			}

			if (Pair.Value->ZusatzISMs.Num() > 0 || Pair.Value->ZusatzMeshes.Num() > 0)
			{
				Details += FString::Printf(TEXT(" +%d ISM +%d Statik"),
					Pair.Value->ZusatzISMs.Num(), Pair.Value->ZusatzMeshes.Num());
			}

			if (Pair.Value->BaufortschrittMIDs.Num() > 0)
			{
				Details += FString::Printf(TEXT(" | %d Bau-MID"), Pair.Value->BaufortschrittMIDs.Num());
			}

			const FVector Ort = Pair.Value->GetActorLocation();
			Details += FString::Printf(TEXT(" | bei %.0f/%.0f/%.0f Skal %.2f"),
				Ort.X, Ort.Y, Ort.Z, Pair.Value->GetActorScale3D().X);

			Aufbau.FindOrAdd(Pair.Value->DisplayName) = Pair.Value->AufbauBericht + Details;

			if (!Pair.Value->HasVisibleMesh())
			{
				OhneMesh.FindOrAdd(Pair.Value->DisplayName)++;
			}
		}
	};

	Sammle(Proxies);
	Sammle(WorkAreaProxies);
	Sammle(PropProxies);

	for (const TPair<FString, FString>& Pair : Aufbau)
	{
		UE_LOG(LogReplayModule, Display, TEXT("  Aufbau  %-44s %s"), *Pair.Key, *Pair.Value);
	}

	for (const TPair<FString, int32>& Pair : OhneMesh)
	{
		UE_LOG(LogReplayModule, Display, TEXT("  OHNE MESH  %-44s %d"), *Pair.Key, Pair.Value);
	}

	// Which anim blueprint is actually running. A worker showing the wrong animation while its state
	// is right points at the blueprint, not at the data.
	TMap<FString, int32> AnimClasses;
	for (const TPair<uint32, TObjectPtr<AReplayProxyActor>>& Pair : Proxies)
	{
		if (!IsValid(Pair.Value) || !Pair.Value->SkeletalMesh)
		{
			continue;
		}

		const FString Name = GetNameSafe(Pair.Value->SkeletalMesh->AnimClass);
		AnimClasses.FindOrAdd(Name)++;
	}

	for (const TPair<FString, int32>& Pair : AnimClasses)
	{
		UE_LOG(LogReplayModule, Display, TEXT("  anim class %-40s %d"), *Pair.Key, Pair.Value);
	}

	// Blend points steer the blend spaces inside a state. A unit can sit in the right state and still
	// show a standing pose when these stay at zero, which looks exactly like a stuck animation.
	float RecMin = 0.f, RecMax = 0.f, LiveMin = 0.f, LiveMax = 0.f;
	bool bFirst = true;
	for (const FReplayActorState& State : Recording->Frames[FrameA].Actors)
	{
		const float B1 = State.GetBlendPoint1();
		if (bFirst) { RecMin = RecMax = B1; bFirst = false; }
		else { RecMin = FMath::Min(RecMin, B1); RecMax = FMath::Max(RecMax, B1); }
	}

	int32 LiveMoving = 0;
	int32 LiveValid = 0;
	bFirst = true;
	for (const TPair<uint32, TObjectPtr<AReplayProxyActor>>& Pair : Proxies)
	{
		if (!IsValid(Pair.Value)) { continue; }
		float B1 = 0.f, B2 = 0.f, Sp = 0.f;
		bool bValid = false;
		if (!ReplayRTS::ReadBlendPoints(Pair.Value->SkeletalMesh, B1, B2, Sp, bValid)) { continue; }
		if (Sp > 1.f) { ++LiveMoving; }
		if (bValid) { ++LiveValid; }
		if (bFirst) { LiveMin = LiveMax = B1; bFirst = false; }
		else { LiveMin = FMath::Min(LiveMin, B1); LiveMax = FMath::Max(LiveMax, B1); }
	}

	// Distribution, not range. The range said 0.00..1.27 while nearly every proxy sat at 0 - one
	// outlier is enough to make a broken spread look healthy.
	int32 AtZero = 0, NonZero = 0;
	for (const TPair<uint32, TObjectPtr<AReplayProxyActor>>& Pair : Proxies)
	{
		if (!IsValid(Pair.Value)) { continue; }
		float b1 = 0.f, b2 = 0.f, sp = 0.f;
		bool valid = false;
		if (!ReplayRTS::ReadBlendPoints(Pair.Value->SkeletalMesh, b1, b2, sp, valid)) { continue; }
		if (FMath::IsNearlyZero(b1)) { ++AtZero; } else { ++NonZero; }
	}

	UE_LOG(LogReplayModule, Display,
		TEXT("  blend point 1: recorded %.2f..%.2f, showing %.2f..%.2f | %d proxies at zero, %d non-zero"),
		RecMin, RecMax, LiveMin, LiveMax, AtZero, NonZero);

	// Speed range, because a blend space with everything at zero is what a frozen-looking replay
	// actually is - correct states, no motion inside them.
	float SpeedMin = 0.f, SpeedMax = 0.f;
	int32 Moving = 0;
	bFirst = true;
	for (const FReplayActorState& State : Recording->Frames[FrameA].Actors)
	{
		const float S = State.GetSpeed();
		if (S > 1.f) { ++Moving; }
		if (bFirst) { SpeedMin = SpeedMax = S; bFirst = false; }
		else { SpeedMin = FMath::Min(SpeedMin, S); SpeedMax = FMath::Max(SpeedMax, S); }
	}

	UE_LOG(LogReplayModule, Display, TEXT("  speed: recorded %.0f..%.0f uu/s, %d of %d units moving"),
		SpeedMin, SpeedMax, Moving, Recording->Frames[FrameA].Actors.Num());

	// The decisive pair: how many proxies actually carry a speed, and on how many the anim instance
	// still regards it as valid. NativeUpdateAnimation clears bMassSpeedValid on every tick before
	// it looks at the owner, so a value written from outside may not survive to be used.
	UE_LOG(LogReplayModule, Display, TEXT("  on the proxies: %d with speed > 1, %d with bMassSpeedValid"),
		LiveMoving, LiveValid);
}

