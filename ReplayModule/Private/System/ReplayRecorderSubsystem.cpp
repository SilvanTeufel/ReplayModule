// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "System/ReplayRecorderSubsystem.h"

#include "Blueprint/UserWidget.h"
#include "Components/AudioComponent.h"
#include "Components/MeshComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Sound/SoundBase.h"
#include "Particles/ParticleSystemComponent.h"
#include "UObject/UObjectIterator.h"
#include "Components/ReplayMarkerComponent.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "Integration/ReplayRTSIntegration.h"
#include "ReplayModule.h"
#include "Settings/ReplayModuleSettings.h"
#include "System/ReplayPlaybackSubsystem.h"
#include "System/ReplayStorageSubsystem.h"
#include "TimerManager.h"
#include "Widgets/ReplayLauncherWidget.h"

UReplayRecorderSubsystem* UReplayRecorderSubsystem::Get(const UObject* WorldContextObject)
{
	if (!WorldContextObject)
	{
		return nullptr;
	}

	const UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
	return World ? World->GetSubsystem<UReplayRecorderSubsystem>() : nullptr;
}

bool UReplayRecorderSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
	const UWorld* World = Cast<UWorld>(Outer);
	if (!World)
	{
		return false;
	}

	// A replay is a picture of what a player saw, so an editor preview or an inactive world has
	// nothing to record.
	return World->IsGameWorld();
}

void UReplayRecorderSubsystem::OnWorldBeginPlay(UWorld& InWorld)
{
	Super::OnWorldBeginPlay(InWorld);

	// A dedicated server has no local view to record; the clients each record their own.
	if (InWorld.GetNetMode() == NM_DedicatedServer)
	{
		return;
	}

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
	RecordInterval = FMath::Max(0.05f, Settings->RecordIntervalSeconds);

	if (Settings->bAutoRecord)
	{
		BootstrapDeadline = InWorld.GetTimeSeconds() + FMath::Max(1.f, Settings->BootstrapTimeoutSeconds);

		InWorld.GetTimerManager().SetTimer(
			BootstrapTimerHandle,
			FTimerDelegate::CreateUObject(this, &UReplayRecorderSubsystem::TryBootstrap),
			FMath::Max(0.1f, Settings->BootstrapRetryInterval),
			/*bLoop=*/true,
			/*FirstDelay=*/FMath::Max(0.1f, Settings->BootstrapRetryInterval));
	}

	if (Settings->bDetectGameEnd)
	{
		InWorld.GetTimerManager().SetTimer(
			GameEndTimerHandle,
			FTimerDelegate::CreateUObject(this, &UReplayRecorderSubsystem::PollGameEnd),
			FMath::Max(0.1f, Settings->GameEndPollInterval),
			/*bLoop=*/true);
	}
}

void UReplayRecorderSubsystem::Deinitialize()
{
	StopTimers();

	// A match that ends through a level change rather than a win screen would otherwise lose
	// everything recorded so far.
	if (bRecording)
	{
		StopRecording();
	}

	Markers.Reset();
	WorkingRecording.Reset();
	ActiveDotSink = nullptr;

	Super::Deinitialize();
}

void UReplayRecorderSubsystem::TryBootstrap()
{
	UWorld* World = GetWorld();
	if (!World || bBootstrapFinished || bRecording)
	{
		return;
	}

	// Nicht aufnehmen, wenn diese Karte nur geladen wurde, um ein Replay darauf abzuspielen.
	//
	// Sonst laeuft neben der Wiedergabe eine frische Aufnahme mit, die beim Beenden die GELADENE
	// im Speicher-Subsystem ersetzt - und weil die Wiedergabe alle lebenden Aktoren abraeumt, waere
	// das eine Aufnahme von einer leeren Karte. Das gespeicherte Replay waere damit weg.
	if (const UReplayStorageSubsystem* Speicher = UReplayStorageSubsystem::Get(World))
	{
		if (Speicher->bAutoPlayAfterTravel)
		{
			return;
		}
	}

	if (const UReplayPlaybackSubsystem* Wiedergabe = UReplayPlaybackSubsystem::Get(World))
	{
		if (Wiedergabe->IsPlaybackActive())
		{
			return;
		}
	}

	FVector2D WorldMin = FVector2D::ZeroVector;
	FVector2D WorldMax = FVector2D::ZeroVector;
	FReplayStyle Style = PendingStyle;
	int32 LocalTeamId = -1;
	UTexture2D* Background = nullptr;

	if (ReplayRTS::ResolveRecordingSetup(World, WorldMin, WorldMax, Style, LocalTeamId, Background))
	{
		PendingStyle = Style;

		if (Background)
		{
			PendingBackgroundTexture = Background;
		}

		bBootstrapFinished = true;
		World->GetTimerManager().ClearTimer(BootstrapTimerHandle);

		// Before StartRecording, not after: the very first frame is captured inside it and needs the
		// team to pick friend/enemy colors.
		PendingLocalTeamId = LocalTeamId;

		StartRecording(WorldMin, WorldMax);
		return;
	}

	if (World->GetTimeSeconds() >= BootstrapDeadline)
	{
		bBootstrapFinished = true;
		World->GetTimerManager().ClearTimer(BootstrapTimerHandle);

		UE_LOG(LogReplayModule, Log,
			TEXT("No map bounds could be resolved within the bootstrap window - auto recording is off for this match. ")
			TEXT("Call StartRecording with your own bounds to record anyway."));
	}
}

void UReplayRecorderSubsystem::StartRecording(FVector2D WorldMin, FVector2D WorldMax)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	if (FMath::IsNearlyEqual(WorldMin.X, WorldMax.X) || FMath::IsNearlyEqual(WorldMin.Y, WorldMax.Y))
	{
		UE_LOG(LogReplayModule, Warning, TEXT("StartRecording was given degenerate bounds (%s .. %s) - ignoring."),
			*WorldMin.ToString(), *WorldMax.ToString());
		return;
	}

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();

	// A fresh recording starts its ids at 1 again - otherwise a second match in the same session
	// would carry the previous one's counter and its class table lookups would not line up.
	ActorIdsByObject.Reset();
	LetzteKartenwerte.Reset();
	NextActorId = 0;
	WorkAreaIdsByObject.Reset();
	NextWorkAreaId = 0;
	PropIdsByObject.Reset();
	NextPropId = 0;
	RoadIndexByObject.Reset();
	BekannteEffekte.Reset();
	LaufendeEffekte.Reset();
	BeendeteEffekte = 0;
	Dauereffekte = 0;
	ResolvedPropClasses.Reset();
	bPropClassesResolved = false;

	WorkingRecording = MakeShared<FReplayRecording, ESPMode::ThreadSafe>();
	// PIE-Praefix in BEIDEN Feldern entfernen.
	//
	// Der frueher hier stehende Kommentar behauptete, der Paketpfad sei praefixfrei - das stimmt
	// nicht. Gemessen am 09.09.2026 an zwei Aufnahmen aus einer PIE-Sitzung:
	//   Karte: /Game/RTSUnits/Level/Campaign/Chapter1/UEDPIE_0_Level_2_Survive
	// Mit diesem Pfad kann OpenLevel nicht reisen; der Spieler bleibt in der Menuekarte stehen und
	// sieht deren Minimap statt der aufgezeichneten.
	WorkingRecording->MapName = UWorld::RemovePIEPrefix(World->GetMapName());

	if (const UPackage* Paket = World->GetOutermost())
	{
		WorkingRecording->MapPackagePath = UWorld::RemovePIEPrefix(Paket->GetName());
	}
	WorkingRecording->RecordedAtUtc = FDateTime::UtcNow();
	WorkingRecording->IntervalSeconds = RecordInterval;
	WorkingRecording->ReferenceTextureSize = FMath::Clamp(Settings->ReferenceTextureSize, 64, 2048);
	WorkingRecording->WorldMin = FVector2D(FMath::Min(WorldMin.X, WorldMax.X), FMath::Min(WorldMin.Y, WorldMax.Y));
	WorkingRecording->WorldMax = FVector2D(FMath::Max(WorldMin.X, WorldMax.X), FMath::Max(WorldMin.Y, WorldMax.Y));
	WorkingRecording->Style = PendingStyle;
	WorkingRecording->LocalTeamId = PendingLocalTeamId;

	RecordStartTime = World->GetTimeSeconds();
	bRecording = true;

	StartTimers();

	// The first frame goes down immediately so a very short match still has something to show.
	CaptureFrame();

	UE_LOG(LogReplayModule, Log, TEXT("Recording started on '%s' (%.0f x %.0f uu, every %.2fs, RTS integration %s)."),
		*WorkingRecording->MapName,
		WorkingRecording->WorldMax.X - WorkingRecording->WorldMin.X,
		WorkingRecording->WorldMax.Y - WorkingRecording->WorldMin.Y,
		RecordInterval,
		ReplayRTS::IsAvailable() ? TEXT("on") : TEXT("off"));

	OnRecordingStateChanged.Broadcast(true);
}

void UReplayRecorderSubsystem::StopRecording()
{
	if (!bRecording)
	{
		return;
	}

	bRecording = false;
	StopTimers();

	if (WorkingRecording.IsValid() && WorkingRecording->IsValid())
	{
		if (UReplayStorageSubsystem* Storage = UReplayStorageSubsystem::Get(this))
		{
			if (PendingBackgroundTexture)
			{
				Storage->SetBackgroundTexture(PendingBackgroundTexture);
			}

			Storage->SetRecording(WorkingRecording);
		}

		// Bilanz ueber die ganze Aufnahme. Ohne sie ist ein Replay ohne Schuesse nicht von einem
		// Replay eines Spiels ohne Kampf zu unterscheiden - und man sucht den Fehler an der falschen
		// Stelle.
		int32 ActorStates = 0;
		int32 ProjectileStates = 0;
		int32 FramesWithProjectiles = 0;
		int32 WorkAreaStates = 0;
		int32 PropStates = 0;
		for (const FReplayFrame& Frame : WorkingRecording->Frames)
		{
			ActorStates += Frame.Actors.Num();
			ProjectileStates += Frame.Projectiles.Num();
			WorkAreaStates += Frame.WorkAreas.Num();
			PropStates += Frame.Props.Num();
			if (Frame.Projectiles.Num() > 0)
			{
				++FramesWithProjectiles;
			}
		}

		UE_LOG(LogReplayModule, Log,
			TEXT("Recorded content: %d unit states, %d projectile states across %d of %d frames, %d work area states, %d classes."),
			ActorStates, ProjectileStates, FramesWithProjectiles, WorkingRecording->Frames.Num(),
			WorkAreaStates, WorkingRecording->ClassTable.Num());

		// Getrennt ausgewiesen: "keine Lava im Replay" kann heissen, dass nichts aufgezeichnet wurde
		// oder dass die Wiedergabe es nicht zeigt - das sind zwei verschiedene Fehler.
		int32 VFXEreignisse = 0;
		int32 KlangEreignisse = 0;
		for (const FReplayEffectEvent& E : WorkingRecording->Effects)
		{
			if (E.Kind == EReplayEffectKind::Sound) { ++KlangEreignisse; } else { ++VFXEreignisse; }
		}

		UE_LOG(LogReplayModule, Log,
			TEXT("Recorded extras: %d Kulissen-Zustaende, %d Effekte (%d VFX, %d Klang), %d Effekt-Assets, %d Dauerklaenge uebersprungen."),
			PropStates, WorkingRecording->Effects.Num(), VFXEreignisse, KlangEreignisse,
			WorkingRecording->EffectAssetTable.Num(), UebersprungeneDauerklaenge);

		// Diagnose zu den Dauereffekten: ohne diese Zeile ist "das Feuer geht nicht aus" nicht von
		// "es wurde nie ein Ende aufgezeichnet" zu unterscheiden.
		UE_LOG(LogReplayModule, Log,
			TEXT("  Effektdauer: %d Dauereffekte erkannt, %d mit Endzeit versehen, %d liefen bis zum Aufnahmeende."),
			Dauereffekte, BeendeteEffekte, LaufendeEffekte.Num());
	}
	else
	{
		UE_LOG(LogReplayModule, Log, TEXT("Recording stopped without a usable frame - nothing was published."));
	}

	WorkingRecording.Reset();

	OnRecordingStateChanged.Broadcast(false);
}

void UReplayRecorderSubsystem::SetRecordInterval(float Seconds)
{
	RecordInterval = FMath::Clamp(Seconds, 0.05f, 60.f);

	if (WorkingRecording.IsValid())
	{
		WorkingRecording->IntervalSeconds = RecordInterval;
	}

	if (bRecording)
	{
		StartTimers();
	}
}

void UReplayRecorderSubsystem::CaptureFrameNow()
{
	if (bRecording)
	{
		CaptureFrame();
	}
}

void UReplayRecorderSubsystem::SetLocalTeamId(int32 InTeamId)
{
	PendingLocalTeamId = InTeamId;

	if (WorkingRecording.IsValid())
	{
		WorkingRecording->LocalTeamId = InTeamId;
	}
}

void UReplayRecorderSubsystem::SetStyle(const FReplayStyle& InStyle)
{
	PendingStyle = InStyle;

	if (WorkingRecording.IsValid())
	{
		WorkingRecording->Style = InStyle;
	}
}

void UReplayRecorderSubsystem::SetBackgroundTexture(UTexture2D* InTexture)
{
	PendingBackgroundTexture = InTexture;

	// Publishing right away keeps a replay that is opened mid-match on the same terrain layer.
	if (UReplayStorageSubsystem* Storage = UReplayStorageSubsystem::Get(this))
	{
		Storage->SetBackgroundTexture(InTexture);
	}
}

void UReplayRecorderSubsystem::SetBackgroundPixels(const TArray<FColor>& Pixels, int32 Size)
{
	if (!WorkingRecording.IsValid())
	{
		UE_LOG(LogReplayModule, Warning, TEXT("SetBackgroundPixels needs a running recording."));
		return;
	}

	if (Size <= 0 || Pixels.Num() != Size * Size)
	{
		UE_LOG(LogReplayModule, Warning, TEXT("SetBackgroundPixels expected %d pixels for size %d, got %d."),
			Size * Size, Size, Pixels.Num());
		return;
	}

	WorkingRecording->BackgroundPixels = Pixels;
	WorkingRecording->BackgroundSize = Size;
}

void UReplayRecorderSubsystem::NotifyGameEnded()
{
	if (bGameEnded)
	{
		return;
	}

	bGameEnded = true;

	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(GameEndTimerHandle);
		World->GetTimerManager().ClearTimer(BootstrapTimerHandle);
	}

	StopRecording();

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();

	if (Settings->bAutoSaveOnGameEnd)
	{
		if (UReplayStorageSubsystem* Storage = UReplayStorageSubsystem::Get(this))
		{
			Storage->SaveReplayToSlot(Settings->AutoSaveSlotName, Settings->AutoSaveUserIndex);
		}
	}

	if (Settings->bShowLauncherOnGameEnd)
	{
		ShowLauncherWidget();
	}
}

void UReplayRecorderSubsystem::RegisterMarker(UReplayMarkerComponent* Marker)
{
	if (Marker)
	{
		Markers.AddUnique(Marker);
	}
}

void UReplayRecorderSubsystem::UnregisterMarker(UReplayMarkerComponent* Marker)
{
	if (Marker)
	{
		Markers.RemoveSingleSwap(Marker);
	}
}

bool UReplayRecorderSubsystem::PushDot(FVector WorldLocation, uint8 ColorIndex, float WorldRadius, float SightRadius)
{
	if (!ActiveDotSink || !WorkingRecording.IsValid())
	{
		return false;
	}

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
	if (ActiveDotSink->Num() >= Settings->MaxDotsPerFrame)
	{
		return false;
	}

	FReplayDot Dot;
	if (!WorkingRecording->WorldToNormalized(WorldLocation, Dot.X, Dot.Y))
	{
		return false;
	}

	Dot.ColorIndex = ColorIndex;
	Dot.PixelRadius = QuantizeRadius(WorldRadius);
	Dot.SightPixelRadius = QuantizeRadius(SightRadius);

	ActiveDotSink->Add(Dot);
	return true;
}

void UReplayRecorderSubsystem::CaptureFrame()
{
	UWorld* World = GetWorld();
	if (!World || !WorkingRecording.IsValid())
	{
		return;
	}

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();

	if (WorkingRecording->Frames.Num() >= Settings->MaxFrames)
	{
		UE_LOG(LogReplayModule, Warning, TEXT("Frame budget of %d reached - recording stops here."), Settings->MaxFrames);
		StopRecording();
		return;
	}

	// The terrain layer is captured by the minimap on a delay (AMinimapActor::DelayTime, 2 s), which is
	// well after the bootstrap that started this recording - so asking once at the start always came
	// back empty and every replay played on bare fog. Retry until it lands. Once it is in the recording
	// it also survives into a save game, which the live transient texture never could.
	if (WorkingRecording->BackgroundSize == 0)
	{
		TArray<FColor> Terrain;
		int32 TerrainSize = 0;
		if (ReplayRTS::TryFetchBackgroundPixels(World, Terrain, TerrainSize))
		{
			WorkingRecording->BackgroundPixels = MoveTemp(Terrain);
			WorkingRecording->BackgroundSize = TerrainSize;

			UE_LOG(LogReplayModule, Log, TEXT("Terrain layer picked up from the minimap (%d x %d)."),
				TerrainSize, TerrainSize);
		}
	}

	FReplayFrame Frame;
	Frame.TimeSeconds = World->GetTimeSeconds() - RecordStartTime;

	// PushDot writes through this pointer, so it is only ever live for the length of one capture.
	ActiveDotSink = &Frame.Dots;
	GatherDots(Frame.Dots);
	OnCaptureFrame.Broadcast();
	ActiveDotSink = nullptr;

	if (Settings->bRecordViewport && WorkingRecording->Style.bDrawViewport)
	{
		GatherViewport(Frame.Viewport);
	}

	// Full unit states for the viewport replay. Separate from the dots on purpose: the dots stay
	// fog-filtered so the minimap replay keeps looking like the live minimap, while the states are
	// recorded unfiltered because a 3D replay that pops units in and out is unwatchable.
	if (Settings->bRecordActorStates)
	{
		ReplayRTS::GatherUnitStates(World, *WorkingRecording, Settings->MaxActorStatesPerFrame,
			ActorIdsByObject, NextActorId, Frame.Actors);

		// Projectiles are Mass entities and are gathered separately - an actor iterator finds none,
		// which is why replays showed the shooters but never the shots.
		if (Settings->bRecordProjectiles)
		{
			ReplayRTS::GatherProjectiles(World, *WorkingRecording, Settings->MaxProjectilesPerFrame, Frame.Projectiles);
		}

		// Work areas are plain actors and were missed by the unit pass - without them a replay shows
		// workers walking to nothing.
		if (Settings->bRecordWorkAreas)
		{
			ReplayRTS::GatherWorkAreas(World, *WorkingRecording, Settings->MaxWorkAreasPerFrame,
				WorkAreaIdsByObject, NextWorkAreaId, Frame.WorkAreas);
		}

		// Was der Tween-Prozessor an den Instanzen verstellt hat. NACH den Einheiten, weil die
		// Zuordnung ueber die dort vergebenen Ids laeuft.
		if (Settings->bRecordVisualOffsets)
		{
			ReplayRTS::GatherVisualOffsets(World, ActorIdsByObject, Frame.VisualOffsets);
		}

		// Werte der Einheitenkarten - die Wiedergabe zeigt sie beim Klick auf einen Stellvertreter.
		ReplayRTS::GatherUnitStats(World, ActorIdsByObject, Frame.TimeSeconds, LetzteKartenwerte, WorkingRecording->UnitStats);
	}

	// Bewegte Kulisse. Ausserhalb von bRecordActorStates, weil sie mit den Einheiten nichts zu tun
	// hat: ein Projekt kann die Lava zeigen wollen, ohne das 3D-Einheiten-Replay zu benutzen.
	if (Settings->bRecordProps)
	{
		GatherProps(Frame.Props);
	}

	// Strassen und Pipelines. Fehlten bisher ganz: sie sind keine Einheiten, keine Bauplaetze und
	// aus ihrer Klasse allein nicht nachzubauen.
	if (Settings->bRecordRoads)
	{
		ReplayRTS::GatherRoads(World, *WorkingRecording, RoadIndexByObject, Frame.Roads);
	}

	// Ressourcenstand des aufzeichnenden Spielers. Damit zeigt das Replay den Stand von damals und
	// nicht den, der zufaellig gerade in der Anzeige steht.
	if (Settings->bRecordPlayerResources)
	{
		ReplayRTS::GatherPlayerResources(World, WorkingRecording->LocalTeamId, Frame.TeamResources);
	}

	// Einmal je Klasse aufschreiben, welche Meshkomponenten auf einer LEBENDEN Instanz gezeichnet
	// wurden. Nur solange noch Klassen offen sind, danach kostet es nichts mehr.
	ErfasseKlassenAussehen();

	WorkingRecording->Frames.Add(MoveTemp(Frame));
}

void UReplayRecorderSubsystem::ErfasseKlassenAussehen()
{
	UWorld* World = GetWorld();
	if (!World || !WorkingRecording.IsValid())
	{
		return;
	}

	// Erst pruefen, ob ueberhaupt noch etwas offen ist: sobald jede Klasse einmal gesehen wurde,
	// darf dieser Durchgang keinen Aktoriterator mehr anwerfen.
	bool bNochOffen = false;
	for (const FReplayClassVisual& Eintrag : WorkingRecording->ClassVisuals)
	{
		if (!Eintrag.bCaptured)
		{
			bNochOffen = true;
			break;
		}
	}

	if (!bNochOffen)
	{
		return;
	}

	for (TActorIterator<AActor> It(World); It; ++It)
	{
		AActor* Actor = *It;
		if (!IsValid(Actor))
		{
			continue;
		}

		const int32 Index = WorkingRecording->ClassTable.IndexOfByKey(FSoftClassPath(Actor->GetClass()));
		if (Index == INDEX_NONE || !WorkingRecording->ClassVisuals.IsValidIndex(Index)
			|| WorkingRecording->ClassVisuals[Index].bCaptured)
		{
			continue;
		}

		// Ein verstecktes Exemplar taugt nicht als Vorlage - im Nebel des Krieges ist ALLES
		// unsichtbar, und daraus wuerde "diese Klasse hat kein Aussehen" abgeleitet.
		if (Actor->IsHidden())
		{
			continue;
		}

		FReplayClassVisual& Eintrag = WorkingRecording->ClassVisuals[Index];
		TArray<FName> Gefunden;

		for (UActorComponent* Komponente : Actor->GetComponents())
		{
			const UMeshComponent* Mesh = Cast<UMeshComponent>(Komponente);
			if (!Mesh || !Mesh->IsVisible() || Mesh->bHiddenInGame)
			{
				continue;
			}

			// Widgets erben von UMeshComponent, sind aber kein Aussehen: der Bautimer ueber einem
			// Gebaeude landete so als "sichtbares Mesh" in der Liste. Ohne diese Zeile baut die
			// Wiedergabe eine leere Widgetflaeche nach und meldet sie als Erfolg.
			if (!Mesh->IsA<UStaticMeshComponent>() && !Mesh->IsA<USkeletalMeshComponent>())
			{
				continue;
			}

			// Eine sichtbare Komponente OHNE Mesh ist kein Aussehen. CharacterMesh0 steht bei
			// ISM-Einheiten leer da und wuerde die Liste sonst nur verlaengern.
			if (const UStaticMeshComponent* Statik = Cast<UStaticMeshComponent>(Mesh))
			{
				if (!Statik->GetStaticMesh())
				{
					continue;
				}
			}
			else if (const USkeletalMeshComponent* Skelett = Cast<USkeletalMeshComponent>(Mesh))
			{
				if (!Skelett->GetSkeletalMeshAsset())
				{
					continue;
				}
			}

			Gefunden.AddUnique(Mesh->GetFName());
		}

		// Die ueber eine GEPOOLTE ISM gezeichneten Komponenten dazu, und zwar OHNE Sichtbarkeitstest.
		//
		// Bei denen sagt die eigene Flagge nichts: RTSUnitTemplate setzt sie auf unsichtbar, sobald
		// das Bild in die gepoolte ISM umgezogen ist. Genau daran hing der gemeldete Fehler - beim
		// Reactor, beim Nuclear und bei der Baudrohne blieb die HAUPT-ISM aussen vor, waehrend ihr
		// Beiwerk aus dem Konstruktionsskript aufgenommen wurde. Im Replay war dann die Kugel zu
		// sehen und das Gebaeude nicht.
		//
		// Vorangestellt, weil der Stellvertreter die ERSTE ISM zur primaeren macht: die Haupt-ISM
		// gehoert nach vorn, das Beiwerk daneben.
		TArray<FName> Gepoolte;
		ReplayRTS::GetPooledVisualComponentNames(Actor, Gepoolte);
		for (int32 i = Gepoolte.Num() - 1; i >= 0; --i)
		{
			Gefunden.Remove(Gepoolte[i]);
			Gefunden.Insert(Gepoolte[i], 0);
		}

		// NICHTS gefunden heisst fast nie "diese Klasse sieht nach nichts aus", sondern "dieses
		// Exemplar war gerade nicht zu sehen": im Nebel des Krieges und ausserhalb des Sichtfelds
		// schaltet RTSUnitTemplate saemtliche Meshkomponenten ab. Wer das als Ergebnis festschreibt,
		// merkt sich fuer den Reactor "kein Aussehen" - genau das ist im ersten Messlauf passiert,
		// 20 von 31 Klassen kamen leer heraus. Also NICHT festschreiben, sondern im naechsten Bild
		// noch einmal nachsehen. Klassen, die nie zu sehen waren, behalten den Ausweichweg.
		if (Gefunden.Num() == 0)
		{
			continue;
		}

		// Der Name der Instanz. Vorlagen aus dem Konstruktionsskript heissen anders
		// ("water_GEN_VARIABLE" statt "water"); den Ausgleich macht die Wiedergabe.
		Eintrag.VisibleComponents = MoveTemp(Gefunden);
		Eintrag.bCaptured = true;

		UE_LOG(LogReplayModule, Verbose, TEXT("Aussehen erfasst fuer %s: %d sichtbare Meshkomponente(n)."),
			*Actor->GetClass()->GetName(), Eintrag.VisibleComponents.Num());
	}
}

void UReplayRecorderSubsystem::GatherProps(TArray<FReplayPropState>& OutStates)
{
	UWorld* World = GetWorld();
	if (!World || !WorkingRecording.IsValid())
	{
		return;
	}

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();

	if (!bPropClassesResolved)
	{
		bPropClassesResolved = true;
		for (const FSoftClassPath& Pfad : Settings->RecordedPropClasses)
		{
			if (UClass* Klasse = Pfad.TryLoadClass<AActor>())
			{
				ResolvedPropClasses.Add(Klasse);
			}
			else if (!Pfad.ToString().IsEmpty())
			{
				// Nicht still verschlucken: ein Tippfehler im Pfad wuerde sonst als "die Lava wird
				// eben nicht aufgezeichnet" durchgehen und erst im fertigen Replay auffallen.
				UE_LOG(LogReplayModule, Warning,
					TEXT("RecordedPropClasses: '%s' liess sich nicht laden - wird nicht aufgezeichnet."),
					*Pfad.ToString());
			}
		}

		UE_LOG(LogReplayModule, Log, TEXT("Kulisse: %d von %d konfigurierten Klassen aufgeloest."),
			ResolvedPropClasses.Num(), Settings->RecordedPropClasses.Num());
	}

	if (ResolvedPropClasses.Num() == 0)
	{
		return;
	}

	for (TActorIterator<AActor> It(World); It; ++It)
	{
		if (OutStates.Num() >= Settings->MaxPropsPerFrame)
		{
			return;
		}

		AActor* Aktor = *It;
		if (!IsValid(Aktor))
		{
			continue;
		}

		bool bPasst = false;
		for (const TWeakObjectPtr<UClass>& Klasse : ResolvedPropClasses)
		{
			if (Klasse.IsValid() && Aktor->IsA(Klasse.Get()))
			{
				bPasst = true;
				break;
			}
		}
		if (!bPasst)
		{
			continue;
		}

		const int32 ClassIndex = WorkingRecording->FindOrAddClass(FSoftClassPath(Aktor->GetClass()));
		if (ClassIndex == INDEX_NONE)
		{
			continue;
		}

		FReplayPropState State;

		// FObjectKey statt GetUniqueID, aus demselben Grund wie bei Einheiten und Bauplaetzen: ein
		// Objektindex wird nach dem Zerstoeren wiederverwendet.
		const FObjectKey Key(Aktor);
		if (const uint32* Bekannt = PropIdsByObject.Find(Key))
		{
			State.PropId = *Bekannt;
		}
		else
		{
			State.PropId = ++NextPropId;
			PropIdsByObject.Add(Key, State.PropId);
		}

		State.ClassIndex = static_cast<uint16>(ClassIndex);
		State.Location = FVector3f(Aktor->GetActorLocation());
		State.SetYawDegrees(Aktor->GetActorRotation().Yaw);
		State.Scale = FVector3f(Aktor->GetActorScale3D());

		// Die Skalierung der gezeichneten Instanz dazu, siehe FReplayPropState::InstanceScale.
		//
		// Bewusst ohne Klassenwissen: JEDE Kulisse, die ueber eine ISM mit genau EINER Instanz
		// zeichnet, traegt ihre sichtbare Groesse dort und nicht am Aktor. Die Energiewand ist der
		// Anlassfall - sie stand im Replay in nativer Laenge da. Mehr als eine Instanz waere ein
		// Schwarm und keine einzelne Kulisse; dann bleibt es bei Eins.
		for (const UActorComponent* Komponente : Aktor->GetComponents())
		{
			const UInstancedStaticMeshComponent* ISM = Cast<UInstancedStaticMeshComponent>(Komponente);
			if (!ISM || ISM->GetInstanceCount() != 1)
			{
				continue;
			}

			FTransform Instanz;
			if (ISM->GetInstanceTransform(0, Instanz, /*bWorldSpace=*/false))
			{
				State.InstanceScale = FVector3f(Instanz.GetScale3D());
				break;
			}
		}

		// Der Radius der Flaechen-Decals, siehe FReplayPropState::DecalRadius. Ueber die Integration,
		// damit diese Datei keine Projektklasse kennt.
		State.DecalRadius = ReplayRTS::GetAreaDecalRadius(Aktor);

		OutStates.Add(State);
	}
}

void UReplayRecorderSubsystem::PollEffects()
{
	UWorld* World = GetWorld();
	if (!World || !bRecording || !WorkingRecording.IsValid())
	{
		return;
	}

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
	if (WorkingRecording->Effects.Num() >= Settings->MaxEffectsPerRecording)
	{
		return;
	}

	const float Jetzt = World->GetTimeSeconds() - RecordStartTime;

	// ------------------------------------------------------------------ Enden nachtragen
	//
	// ZUERST die laufenden Effekte durchsehen, vor dem Aufsammeln neuer. Ein Effekt ist kein
	// Zeitpunkt, sondern ein Zeitraum: ein brennendes Gebaeude hoert irgendwann auf zu brennen.
	// Ohne diesen Durchgang fehlt die Endzeit und die Schleife laeuft in der Wiedergabe ewig.
	// Ein Effekt, den der Spieler nicht sieht, gehoert nicht in die Aufnahme.
	//
	// Gemeldet am 13.11.2026: "die VFX der MainBase sitzt im Replay ganz oben und ist sichtbar,
	// obwohl die MainBase nicht fliegt". Gebaeude tragen ihre Flug-Niagara dauerhaft aktiv, aber
	// mit bHiddenInGame; erst das Abheben macht sie sichtbar. Die Allgemeinsuche nahm sie trotzdem
	// auf, und die Wiedergabe spawnt jeden Effekt sichtbar. Geprueft werden nur die Schalter der
	// Komponente selbst - der Nebel blendet Aktoren aus, deren Effekte das Replay (ohne Nebel)
	// aber zeigen soll.
	const auto IstZuSehen = [](const UFXSystemComponent* Komponente)
	{
		return Komponente->IsActive() && Komponente->GetVisibleFlag() && !Komponente->bHiddenInGame;
	};

	for (auto It = LaufendeEffekte.CreateIterator(); It; ++It)
	{
		const int32 Index = It->Value;
		if (!WorkingRecording->Effects.IsValidIndex(Index))
		{
			It.RemoveCurrent();
			continue;
		}

		FReplayEffectEvent& Ereignis = WorkingRecording->Effects[Index];
		UFXSystemComponent* Komponente = It->Key.Get();

		// Weg heisst: zerstoert, in eine andere Welt gewandert oder ausgeschaltet. Alle drei sind
		// aus Sicht des Zuschauers dasselbe - der Effekt ist nicht mehr zu sehen.
		const bool bWeg = !IsValid(Komponente)
			|| Komponente->GetWorld() != World
			|| !IstZuSehen(Komponente);

		if (bWeg)
		{
			Ereignis.EndTimeSeconds = Jetzt;
			++BeendeteEffekte;
			// Nur ausgeblendet oder ausgeschaltet: wieder freigeben, damit ein erneutes Einblenden
			// (das Gebaeude hebt ein zweites Mal ab) ein neues Ereignis bekommt.
			if (IsValid(Komponente))
			{
				BekannteEffekte.Remove(FObjectKey(Komponente));
			}
			It.RemoveCurrent();
			continue;
		}

		// Ueberlebt einen weiteren Abtastschritt -> Dauereffekt und kein Einzelschuss.
		if (!Ereignis.bPersistent)
		{
			Ereignis.bPersistent = true;
			++Dauereffekte;
		}

		// Bewegt er sich, dann die Bahn mitschreiben.
		//
		// Ohne das kennt die Wiedergabe nur den Ort des Entstehens. Der Schweif eines Geschosses
		// stand deshalb still, waehrend das Geschoss weiterflog, und der Effekt eines versetzten
		// Wegpunkts blieb am alten Platz kleben.
		if (Ereignis.Track.Num() < Settings->MaxEffectTrackSamples)
		{
			const FVector Ort = Komponente->GetComponentLocation();
			const FVector Zuletzt = Ereignis.Track.Num() > 0
				? FVector(Ereignis.Track.Last().Location)
				: FVector(Ereignis.Location);

			const float Schwelle = FMath::Max(1.f, Settings->EffectTrackMinDistance);
			if (FVector::DistSquared(Ort, Zuletzt) > Schwelle * Schwelle)
			{
				FReplayEffectSample Punkt;
				Punkt.TimeSeconds = Jetzt;
				Punkt.Location = FVector3f(Ort);
				Ereignis.Track.Add(Punkt);
			}
		}
	}

	// Ein Ereignis anlegen, gemeinsam fuer VFX und Klang.
	auto Merken = [&](UObject* Komponente, const FSoftObjectPath& Asset, const FVector& Ort,
					  float Yaw, float Skalierung, EReplayEffectKind Art) -> int32
	{
		if (Asset.IsNull() || WorkingRecording->Effects.Num() >= Settings->MaxEffectsPerRecording)
		{
			return INDEX_NONE;
		}

		const int32 AssetIndex = WorkingRecording->FindOrAddEffectAsset(Asset);
		if (AssetIndex == INDEX_NONE)
		{
			return INDEX_NONE;
		}

		FReplayEffectEvent Ereignis;
		Ereignis.TimeSeconds = Jetzt;
		Ereignis.AssetIndex = static_cast<uint16>(AssetIndex);
		Ereignis.Location = FVector3f(Ort);
		Ereignis.SetYawDegrees(Yaw);
		Ereignis.Scale = Skalierung;
		Ereignis.Kind = Art;

		BekannteEffekte.Add(FObjectKey(Komponente));
		return WorkingRecording->Effects.Add(Ereignis);
	};

	// ------------------------------------------------------------- Geschossschweife zuerst
	//
	// Gezielt und in JEDEM Durchgang. Ein Schweif lebt rund eine Zehntelsekunde; die allgemeine
	// Suche unten laeuft nur jeden n-ten Durchgang und saehe ihn genau einmal - dann stuende er in
	// der Wiedergabe am Muendungspunkt still. Diese Abfrage geht nur ueber die Geschosse und ist
	// billig genug fuer den schnellen Takt.
	{
		TArray<UFXSystemComponent*> Schweife;
		ReplayRTS::GatherProjectileEffectComponents(World, Schweife);

		for (UFXSystemComponent* Komponente : Schweife)
		{
			if (!IsValid(Komponente) || Komponente->GetWorld() != World)
			{
				continue;
			}

			const FObjectKey Key(Komponente);
			if (BekannteEffekte.Contains(Key) || !IstZuSehen(Komponente))
			{
				continue;
			}

			UObject* Asset = Komponente->GetFXSystemAsset();
			if (!Asset)
			{
				continue;
			}

			const FTransform Xf = Komponente->GetComponentTransform();
			const int32 Index = Merken(Komponente, FSoftObjectPath(Asset), Xf.GetLocation(),
				Xf.Rotator().Yaw, Xf.GetScale3D().X, EReplayEffectKind::Niagara);

			if (Index != INDEX_NONE)
			{
				LaufendeEffekte.Add(Komponente, Index);
			}
		}
	}

	// Die teure Allgemeinsuche nur jeden n-ten Durchgang.
	++EffektSuchZaehler;
	const int32 JedesWievielte = FMath::Max(1, FMath::RoundToInt(
		FMath::Max(Settings->EffectPollHz, Settings->EffectTrackPollHz)
		/ FMath::Max(1.f, Settings->EffectPollHz)));
	if ((EffektSuchZaehler % JedesWievielte) != 0)
	{
		return;
	}

	// Ueber alle Komponenten der Welt statt ueber Aktoren: SpawnSystemAtLocation und
	// SpawnSoundAtLocation haengen ihre Komponente an KEINEN Aktor, ein Aktoriterator findet sie
	// also nie - genau der Grund, warum Replays bisher stumm und effektlos blieben.
	for (TObjectIterator<UFXSystemComponent> It; It; ++It)
	{
		UFXSystemComponent* Komponente = *It;
		if (!IsValid(Komponente) || Komponente->GetWorld() != World)
		{
			continue;
		}

		const FObjectKey Key(Komponente);
		if (BekannteEffekte.Contains(Key))
		{
			continue;
		}

		// Versteckt oder aus: (noch) nicht aufnehmen. Bewusst NICHT als bekannt merken - wird sie
		// spaeter sichtbar, faengt ein spaeterer Durchgang sie ein.
		if (!IstZuSehen(Komponente))
		{
			continue;
		}

		UObject* Asset = Komponente->GetFXSystemAsset();
		if (!Asset)
		{
			continue;
		}

		const FTransform Xf = Komponente->GetComponentTransform();
		const int32 Index = Merken(Komponente, FSoftObjectPath(Asset), Xf.GetLocation(),
			   Xf.Rotator().Yaw, Xf.GetScale3D().X, EReplayEffectKind::Niagara);

		// Ab jetzt beobachten: verschwindet die Komponente, bekommt das Ereignis seine Endzeit.
		if (Index != INDEX_NONE)
		{
			LaufendeEffekte.Add(Komponente, Index);
		}
	}

	for (TObjectIterator<UAudioComponent> It; It; ++It)
	{
		UAudioComponent* Komponente = *It;
		if (!IsValid(Komponente) || Komponente->GetWorld() != World)
		{
			continue;
		}

		const FObjectKey Key(Komponente);
		if (BekannteEffekte.Contains(Key))
		{
			continue;
		}

		if (!Komponente->Sound)
		{
			continue;
		}

		// Musik und Umgebungsschleifen gehoeren NICHT in die Aufnahme.
		//
		// Gemeldet am 08.09.2026: "Musik spielt doppelt, sobald das Replay startet". Der Grund steht
		// hier - diese Schleife nimmt jede Audiokomponente der Welt als Effekt auf, also auch die
		// laufende Hintergrundmusik. Bei der Wiedergabe startete SpawnSoundAtLocation sie ein
		// zweites Mal, waehrend die lebende weiterlief.
		//
		// Ein Effekt ist ein Ereignis: ein Schuss, ein Einschlag, ein Ruf. Eine Schleife ist ein
		// Zustand und laeuft ohnehin weiter. IsLooping ist genau diese Unterscheidung und braucht
		// keinerlei Projektwissen; die Laengenschranke faengt zusaetzlich lange, nicht als Schleife
		// markierte Stuecke ab.
		if (Komponente->Sound->IsLooping()
			|| (Settings->MaxRecordedSoundSeconds > 0.f
				&& Komponente->Sound->GetDuration() > Settings->MaxRecordedSoundSeconds)
			|| Komponente->bIsUISound)
		{
			// Mitzaehlen, sonst ist "die Musik ist weg" nicht von "es lief keine" zu unterscheiden.
			BekannteEffekte.Add(Key);
			++UebersprungeneDauerklaenge;
			continue;
		}

		Merken(Komponente, FSoftObjectPath(Komponente->Sound), Komponente->GetComponentLocation(),
			   0.f, Komponente->VolumeMultiplier, EReplayEffectKind::Sound);
	}
}

void UReplayRecorderSubsystem::GatherDots(TArray<FReplayDot>& OutDots) const
{
	const UWorld* World = GetWorld();
	if (!World || !WorkingRecording.IsValid())
	{
		return;
	}

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
	const int32 MaxDots = Settings->MaxDotsPerFrame;

	OutDots.Reserve(FMath::Min(MaxDots, 256));

	// The RTS integration is a no-op in a project without RTSUnitTemplate.
	ReplayRTS::GatherUnitDots(World, *WorkingRecording, Settings->VisibilityMode, MaxDots, OutDots);

	// Marker components come on top, which is also the only source in a standalone project.
	for (const TWeakObjectPtr<UReplayMarkerComponent>& WeakMarker : Markers)
	{
		if (OutDots.Num() >= MaxDots)
		{
			break;
		}

		const UReplayMarkerComponent* Marker = WeakMarker.Get();
		if (!Marker || !Marker->bRecordable)
		{
			continue;
		}

		const AActor* Owner = Marker->GetOwner();
		if (!IsValid(Owner))
		{
			continue;
		}

		FReplayDot Dot;
		if (!WorkingRecording->WorldToNormalized(Owner->GetActorLocation(), Dot.X, Dot.Y))
		{
			continue;
		}

		Dot.ColorIndex = Marker->GetColorIndex();
		Dot.PixelRadius = QuantizeRadius(Marker->WorldRadius);
		Dot.SightPixelRadius = QuantizeRadius(Marker->SightRadius);

		OutDots.Add(Dot);
	}
}

void UReplayRecorderSubsystem::GatherViewport(FReplayViewportQuad& OutQuad) const
{
	const UWorld* World = GetWorld();
	if (!World || !WorkingRecording.IsValid())
	{
		return;
	}

	APlayerController* PC = World->GetFirstPlayerController();
	if (!PC)
	{
		return;
	}

	int32 ViewportWidth = 0;
	int32 ViewportHeight = 0;
	PC->GetViewportSize(ViewportWidth, ViewportHeight);

	if (ViewportWidth <= 0 || ViewportHeight <= 0)
	{
		return;
	}

	const FVector2D ScreenCorners[4] =
	{
		FVector2D(0.f, 0.f),
		FVector2D(static_cast<float>(ViewportWidth), 0.f),
		FVector2D(static_cast<float>(ViewportWidth), static_cast<float>(ViewportHeight)),
		FVector2D(0.f, static_cast<float>(ViewportHeight))
	};

	const double ExtentX = WorkingRecording->WorldMax.X - WorkingRecording->WorldMin.X;
	const double ExtentY = WorkingRecording->WorldMax.Y - WorkingRecording->WorldMin.Y;

	TArray<FVector2f> Corners;
	Corners.Reserve(4);

	for (const FVector2D& ScreenPos : ScreenCorners)
	{
		FVector RayOrigin;
		FVector RayDirection;
		if (!PC->DeprojectScreenPositionToWorld(ScreenPos.X, ScreenPos.Y, RayOrigin, RayDirection))
		{
			return;
		}

		// Same ground-plane intersection the live minimap uses for its camera rectangle.
		if (FMath::Abs(RayDirection.Z) <= KINDA_SMALL_NUMBER)
		{
			return;
		}

		const double T = -RayOrigin.Z / RayDirection.Z;
		if (T <= 0.0)
		{
			return;
		}

		const FVector Ground = RayOrigin + RayDirection * T;

		// Unlike unit dots the camera quad may hang off the map, so clamp instead of dropping it.
		Corners.Add(FVector2f(
			static_cast<float>(FMath::Clamp((Ground.X - WorkingRecording->WorldMin.X) / ExtentX, 0.0, 1.0)),
			static_cast<float>(FMath::Clamp((Ground.Y - WorkingRecording->WorldMin.Y) / ExtentY, 0.0, 1.0))));
	}

	OutQuad.Corners = MoveTemp(Corners);
	OutQuad.bValid = true;
}

uint8 UReplayRecorderSubsystem::QuantizeRadius(float WorldRadius) const
{
	if (WorldRadius <= 0.f || !WorkingRecording.IsValid())
	{
		return 0;
	}

	const double ExtentX = FMath::Max(1.0, WorkingRecording->WorldMax.X - WorkingRecording->WorldMin.X);
	const double Pixels = (WorldRadius / ExtentX) * static_cast<double>(WorkingRecording->ReferenceTextureSize);

	return static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Pixels), 1, 255));
}

void UReplayRecorderSubsystem::StartTimers()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	World->GetTimerManager().SetTimer(
		CaptureTimerHandle,
		FTimerDelegate::CreateUObject(this, &UReplayRecorderSubsystem::CaptureFrame),
		RecordInterval,
		/*bLoop=*/true);

	// Eigener, schnellerer Takt fuer Effekte. Sie im Bildtakt zu suchen hiesse, alles zu verpassen,
	// was kuerzer lebt als eine Sekunde - also so gut wie jeden Einschlag und jeden Schuss.
	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
	if (Settings->bRecordEffects)
	{
		// Der Timer laeuft im SCHNELLEN Takt; die teure Allgemeinsuche drosselt sich in
		// PollEffects selbst auf EffectPollHz herunter.
		const float Takt = 1.f / FMath::Max(1.f, FMath::Max(Settings->EffectPollHz, Settings->EffectTrackPollHz));
		World->GetTimerManager().SetTimer(
			EffectPollTimerHandle,
			FTimerDelegate::CreateUObject(this, &UReplayRecorderSubsystem::PollEffects),
			Takt,
			/*bLoop=*/true);
	}
}

void UReplayRecorderSubsystem::StopTimers()
{
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(CaptureTimerHandle);
		World->GetTimerManager().ClearTimer(BootstrapTimerHandle);
		World->GetTimerManager().ClearTimer(EffectPollTimerHandle);
	}
}

void UReplayRecorderSubsystem::PollGameEnd()
{
	if (bGameEnded)
	{
		return;
	}

	if (ReplayRTS::IsMatchOverScreenVisible(GetWorld()))
	{
		UE_LOG(LogReplayModule, Log, TEXT("Win/lose screen detected - closing the recording."));
		NotifyGameEnded();
	}
}

void UReplayRecorderSubsystem::ShowLauncherWidget()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	APlayerController* PC = World->GetFirstPlayerController();
	if (!PC)
	{
		return;
	}

	const UReplayStorageSubsystem* Storage = UReplayStorageSubsystem::Get(this);
	if (!Storage || !Storage->HasReplay())
	{
		// Nothing worth offering - a match that ended before the first frame, for instance.
		return;
	}

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();

	UClass* LauncherClass = Settings->LauncherWidgetClass.IsNull()
		? UReplayLauncherWidget::StaticClass()
		: Settings->LauncherWidgetClass.LoadSynchronous();

	if (!LauncherClass)
	{
		LauncherClass = UReplayLauncherWidget::StaticClass();
	}

	if (UReplayLauncherWidget* Launcher = CreateWidget<UReplayLauncherWidget>(PC, LauncherClass))
	{
		Launcher->AddToViewport(Settings->LauncherZOrder);
	}
}
