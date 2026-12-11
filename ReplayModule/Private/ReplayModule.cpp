// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "ReplayModule.h"

#include "Actors/ReplayProxyActor.h"
#include "Blueprint/ReplayFunctionLibrary.h"
#include "Data/ReplayFrameData.h"
#include "Save/ReplaySaveGame.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "TimerManager.h"
#include "Kismet/GameplayStatics.h"
#include "Settings/ReplayModuleSettings.h"
#include "System/ReplayPlaybackSubsystem.h"
#include "System/ReplayRecorderSubsystem.h"
#include "Integration/ReplayRTSIntegration.h"
#include "System/ReplaySessionActor.h"
#include "System/ReplayStorageSubsystem.h"


#define LOCTEXT_NAMESPACE "FReplayModuleModule"

DEFINE_LOG_CATEGORY(LogReplayModule);

namespace ReplayConsole
{
	/**
	 * The console commands below exist so a replay can be exercised without a win screen and
	 * without a Blueprint - during development, and for anyone verifying a build.
	 *
	 * All of them work on the first game world they can find, which is the PIE world while testing.
	 */
	static UWorld* FindGameWorld()
	{
		if (!GEngine)
		{
			return nullptr;
		}

		for (const FWorldContext& Context : GEngine->GetWorldContexts())
		{
			if (Context.World() && Context.World()->IsGameWorld())
			{
				return Context.World();
			}
		}

		return nullptr;
	}

	static void OpenReplay(const TArray<FString>& Args)
	{
		UWorld* World = FindGameWorld();
		if (!World)
		{
			UE_LOG(LogReplayModule, Warning, TEXT("Replay.Open: no running game world."));
			return;
		}

		// Stop the recording first, otherwise there is nothing published to play back yet.
		if (UReplayRecorderSubsystem* Recorder = UReplayRecorderSubsystem::Get(World))
		{
			if (Recorder->IsRecording())
			{
				Recorder->StopRecording();
				UE_LOG(LogReplayModule, Log, TEXT("Replay.Open: recording stopped and published."));
			}
		}

		if (!UReplayFunctionLibrary::OpenReplayWindow(World))
		{
			UE_LOG(LogReplayModule, Warning, TEXT("Replay.Open: the replay window could not be opened."));
		}
	}

	static void CloseReplay(const TArray<FString>& Args)
	{
		if (UWorld* World = FindGameWorld())
		{
			UReplayFunctionLibrary::CloseReplayWindow(World);
		}
	}

	static void ReplayStatus(const TArray<FString>& Args)
	{
		UWorld* World = FindGameWorld();
		if (!World)
		{
			UE_LOG(LogReplayModule, Display, TEXT("Replay.Status: no running game world."));
			return;
		}

		if (const UReplayRecorderSubsystem* Recorder = UReplayRecorderSubsystem::Get(World))
		{
			UE_LOG(LogReplayModule, Display, TEXT("Recording: %s (interval %.2f s)"),
				Recorder->IsRecording() ? TEXT("yes") : TEXT("no"), Recorder->GetRecordInterval());
		}

		if (const UReplayStorageSubsystem* Storage = UReplayStorageSubsystem::Get(World))
		{
			const FReplayInfo Info = Storage->GetReplayInfo();
			UE_LOG(LogReplayModule, Display,
				TEXT("Stored replay: %d frames, %.1f s, %d KB, viewport data: %s"),
				Info.FrameCount, Info.DurationSeconds, Info.ApproxMemoryKB,
				Info.bHasViewportData ? TEXT("yes") : TEXT("NO - minimap only"));
		}

		if (const UReplayPlaybackSubsystem* Playback = UReplayPlaybackSubsystem::Get(World))
		{
			UE_LOG(LogReplayModule, Display, TEXT("Viewport playback: %s, time %.1f s, speed %.1fx, paused: %s"),
				Playback->IsPlaybackActive() ? TEXT("running") : TEXT("stopped"),
				Playback->GetPlaybackTime(), Playback->GetSpeed(),
				Playback->IsPaused() ? TEXT("yes") : TEXT("no"));
		}
	}

	static void ReplaySeek(const TArray<FString>& Args)
	{
		if (Args.Num() < 1)
		{
			UE_LOG(LogReplayModule, Display, TEXT("Usage: Replay.Seek <seconds>"));
			return;
		}

		if (UReplayPlaybackSubsystem* Playback = UReplayPlaybackSubsystem::Get(FindGameWorld()))
		{
			Playback->SeekToTime(FCString::Atof(*Args[0]));
			UE_LOG(LogReplayModule, Display, TEXT("Replay.Seek: now at %.1f s."), Playback->GetPlaybackTime());
		}
	}

	static void ReplaySpeed(const TArray<FString>& Args)
	{
		if (Args.Num() < 1)
		{
			UE_LOG(LogReplayModule, Display, TEXT("Usage: Replay.Speed <factor>"));
			return;
		}

		if (UReplayPlaybackSubsystem* Playback = UReplayPlaybackSubsystem::Get(FindGameWorld()))
		{
			Playback->SetSpeed(FCString::Atof(*Args[0]));
			UE_LOG(LogReplayModule, Display, TEXT("Replay.Speed: now %.2fx (capped by MaxPlaybackSpeed)."),
				Playback->GetSpeed());
		}
	}

	static void ReplayPause(const TArray<FString>& Args)
	{
		if (UReplayPlaybackSubsystem* Playback = UReplayPlaybackSubsystem::Get(FindGameWorld()))
		{
			Playback->SetPaused(!Playback->IsPaused());
			UE_LOG(LogReplayModule, Display, TEXT("Replay.Pause: %s."),
				Playback->IsPaused() ? TEXT("paused") : TEXT("running"));
		}
	}

	static void CountProjectiles(const TArray<FString>& Args)
	{
		UWorld* World = FindGameWorld();
		if (!World)
		{
			UE_LOG(LogReplayModule, Display, TEXT("Replay.Projectiles: no running game world."));
			return;
		}

		// Runs the recorder's own query against the live world. That separates the two reasons a
		// replay can end up without shots: the query finds nothing, or nothing is shooting.
		FReplayRecording Scratch;
		TArray<FReplayProjectileState> States;
		ReplayRTS::GatherProjectiles(World, Scratch, 4096, States);

		UE_LOG(LogReplayModule, Display, TEXT("Replay.Projectiles: %d in flight right now (%d classes)."),
			States.Num(), Scratch.ClassTable.Num());
	}

	static void SaveReplay(const TArray<FString>& Args)
	{
		UWorld* World = FindGameWorld();
		UReplayStorageSubsystem* Storage = World ? UReplayStorageSubsystem::Get(World) : nullptr;
		if (!Storage)
		{
			UE_LOG(LogReplayModule, Display, TEXT("Replay.Save: no storage subsystem."));
			return;
		}

		// Save what is in memory - stopping the recording first, since a running one is not published.
		if (UReplayRecorderSubsystem* Recorder = UReplayRecorderSubsystem::Get(World))
		{
			if (Recorder->IsRecording())
			{
				Recorder->StopRecording();
			}
		}

		const FString Slot = Args.Num() > 0
			? (Storage->SaveReplayToSlot(Args[0]) ? Args[0] : FString())
			: Storage->SaveReplayToNewSlot();

		UE_LOG(LogReplayModule, Display, TEXT("Replay.Save: %s"),
			Slot.IsEmpty() ? TEXT("failed") : *FString::Printf(TEXT("saved as '%s'"), *Slot));
	}

	static void ListReplays(const TArray<FString>& Args)
	{
		UWorld* World = FindGameWorld();
		const UReplayStorageSubsystem* Storage = World ? UReplayStorageSubsystem::Get(World) : nullptr;
		if (!Storage)
		{
			UE_LOG(LogReplayModule, Display, TEXT("Replay.List: no storage subsystem."));
			return;
		}

		const TArray<FReplaySlotInfo> Slots = Storage->GetStoredReplays();
		UE_LOG(LogReplayModule, Display, TEXT("Replay.List: %d stored replay(s)."), Slots.Num());

		// Der Kartenpfad steht NICHT im Index, sondern in der Aufnahme selbst - also jede Datei kurz
		// laden. Ohne ihn kann der Browser beim Laden nicht auf die Originalkarte wechseln, und das
		// Replay laeuft auf der Menuekarte ins Leere. Genau diese Frage liess sich von aussen nicht
		// beantworten: .sav-Dateien sind komprimiert, eine Textsuche darin findet nichts.
		UReplayStorageSubsystem* LadbarerSpeicher = UReplayStorageSubsystem::Get(World);
		for (const FReplaySlotInfo& Slot : Slots)
		{
			FString Kartenpfad = TEXT("(nicht lesbar)");
			if (LadbarerSpeicher && LadbarerSpeicher->LoadReplayFromSlot(Slot.SlotName))
			{
				TSharedPtr<const FReplayRecording, ESPMode::ThreadSafe> Aufnahme = LadbarerSpeicher->GetRecording();
				if (Aufnahme.IsValid())
				{
					Kartenpfad = Aufnahme->MapPackagePath.IsEmpty()
						? TEXT("FEHLT - kein Kartenwechsel moeglich")
						: Aufnahme->MapPackagePath;

					// Gelaende mitmelden: fehlt es, faellt das Fenster auf die LEBENDE Minimap zurueck
					// und zeigt die Karte, auf der man gerade steht - im Menue also die Menuekarte.
					Kartenpfad += FString::Printf(TEXT(" | Gelaende %dx%d"),
						Aufnahme->BackgroundSize, Aufnahme->BackgroundSize);
				}
			}

			UE_LOG(LogReplayModule, Display, TEXT("  %s | %s | %.1f s | %d frames | viewport: %s | Karte: %s"),
				*Slot.SlotName, *Slot.MapName, Slot.DurationSeconds, Slot.FrameCount,
				Slot.bHasViewportData ? TEXT("yes") : TEXT("no"), *Kartenpfad);
		}
	}

	static void LoadReplay(const TArray<FString>& Args)
	{
		if (Args.Num() < 1)
		{
			UE_LOG(LogReplayModule, Display, TEXT("Usage: Replay.Load <slotname>"));
			return;
		}

		UWorld* World = FindGameWorld();
		UReplayStorageSubsystem* Storage = World ? UReplayStorageSubsystem::Get(World) : nullptr;
		if (!Storage)
		{
			return;
		}

		if (!Storage->LoadReplayFromSlot(Args[0]))
		{
			UE_LOG(LogReplayModule, Display, TEXT("Replay.Load: '%s' could not be loaded."), *Args[0]);
			return;
		}

		UE_LOG(LogReplayModule, Display, TEXT("Replay.Load: '%s' loaded."), *Args[0]);
		UReplayFunctionLibrary::OpenReplayWindow(World);
	}

	static void OpenBrowser(const TArray<FString>& Args)
	{
		if (UWorld* World = FindGameWorld())
		{
			UReplayFunctionLibrary::OpenReplayBrowser(World);
		}
	}

	static void ShareReplay(const TArray<FString>& Args)
	{
		UWorld* World = FindGameWorld();
		if (!World)
		{
			return;
		}

		if (UReplayRecorderSubsystem* Recorder = UReplayRecorderSubsystem::Get(World))
		{
			if (Recorder->IsRecording())
			{
				Recorder->StopRecording();
			}
		}

		AReplaySessionActor* Session = AReplaySessionActor::GetOrCreate(World);
		if (!Session)
		{
			UE_LOG(LogReplayModule, Display, TEXT("Replay.Share: only the server can share a replay."));
			return;
		}

		const bool bStarted = Session->BroadcastRecording();
		UE_LOG(LogReplayModule, Display, TEXT("Replay.Share: %s"),
			bStarted ? TEXT("transfer started") : TEXT("nothing to send"));
	}

	static void WatchTogether(const TArray<FString>& Args)
	{
		if (AReplaySessionActor* Session = AReplaySessionActor::GetOrCreate(FindGameWorld()))
		{
			Session->StartSharedPlayback();
			UE_LOG(LogReplayModule, Display, TEXT("Replay.WatchTogether: shared playback started."));
		}
		else
		{
			UE_LOG(LogReplayModule, Display, TEXT("Replay.WatchTogether: server only."));
		}
	}

	static void SessionStatus(const TArray<FString>& Args)
	{
		AReplaySessionActor* Session = AReplaySessionActor::Find(FindGameWorld());
		if (!Session)
		{
			UE_LOG(LogReplayModule, Display, TEXT("Replay.Session: no session actor in this world."));
			return;
		}

		UE_LOG(LogReplayModule, Display,
			TEXT("Replay.Session: %s, shared playback: %s, transfer: %s (%.0f %%)"),
			Session->HasAuthority() ? TEXT("server") : TEXT("client"),
			Session->IsSharedPlaybackActive() ? TEXT("on") : TEXT("off"),
			Session->IsTransferInProgress() ? TEXT("running") : TEXT("idle"),
			Session->GetTransferProgress() * 100.f);
	}

	static void AnimStates(const TArray<FString>& Args)
	{
		if (UReplayPlaybackSubsystem* Playback = UReplayPlaybackSubsystem::Get(FindGameWorld()))
		{
			Playback->LogAnimStateBreakdown();
		}
	}

	/**
	 * Replay.SelfTest [Aufnahmesekunden] [Sprungziel]
	 *
	 * Nimmt auf, oeffnet danach das Replay, springt hinein und zieht die Diagnose - alles ohne
	 * Bedienung. Damit laesst sich ein Replay in einem Kommandozeilenlauf pruefen; -ExecCmds kann
	 * nur beim Start feuern, und ein Replay braucht erst einmal eine Aufzeichnung.
	 */
	static void SelfTest(const TArray<FString>& Args)
	{
		UWorld* World = FindGameWorld();
		if (!World)
		{
			UE_LOG(LogReplayModule, Warning, TEXT("Replay.SelfTest: no running game world."));
			return;
		}

		const float Aufnahme = Args.Num() > 0 ? FCString::Atof(*Args[0]) : 60.f;
		const float Sprungziel = Args.Num() > 1 ? FCString::Atof(*Args[1]) : 0.f;

		UE_LOG(LogReplayModule, Display, TEXT("Replay.SelfTest: nimmt %.0f s auf, springt dann auf %.0f s."),
			Aufnahme, Sprungziel);

		FTimerHandle Handle;
		World->GetTimerManager().SetTimer(Handle, FTimerDelegate::CreateLambda([Sprungziel]()
		{
			UWorld* W = FindGameWorld();
			if (!W)
			{
				return;
			}

			OpenReplay(TArray<FString>());

			UReplayPlaybackSubsystem* Playback = UReplayPlaybackSubsystem::Get(W);
			if (!Playback)
			{
				UE_LOG(LogReplayModule, Warning, TEXT("Replay.SelfTest: kein Wiedergabe-Subsystem."));
				return;
			}

			Playback->SeekToTime(Sprungziel);

			// Zwei Sekunden laufen lassen, bevor gemessen wird: die Stellvertreter entstehen erst im
			// naechsten Wiedergabetakt, und die Instanzdaten schreibt der Zustandswechsel danach.
			FTimerHandle Zweiter;
			W->GetTimerManager().SetTimer(Zweiter, FTimerDelegate::CreateLambda([]()
			{
				if (UReplayPlaybackSubsystem* P = UReplayPlaybackSubsystem::Get(FindGameWorld()))
				{
					P->LogAnimStateBreakdown();
				}

				// Gleich mit wegspeichern: damit hinterlaesst ein Selbsttest eine Aufnahme auf der
				// Platte, mit der sich der Browser und die Replaykarte pruefen lassen. Ohne das
				// muesste man erst von Hand eine Partie spielen, um ueberhaupt etwas zum Laden zu haben.
				if (UReplayStorageSubsystem* Speicher = UReplayStorageSubsystem::Get(FindGameWorld()))
				{
					const FString Slot = Speicher->SaveReplayToNewSlot();
					UE_LOG(LogReplayModule, Display, TEXT("Replay.SelfTest: gespeichert als '%s'."), *Slot);
				}

				UE_LOG(LogReplayModule, Display, TEXT("Replay.SelfTest: fertig."));
			}), 2.f, false);
		}), FMath::Max(1.f, Aufnahme), false);
	}

	/**
	 * Replay.PlaySlot <Slotname> [Wartesekunden]
	 *
	 * Laedt ein gespeichertes Replay und spielt es ab - denselben Weg, den ein Klick im Browser
	 * geht, samt Kartenwechsel auf die Originalkarte. Damit ist die Replaykarte in einem
	 * Kommandozeilenlauf pruefbar.
	 */
	static void PlaySlot(const TArray<FString>& Args)
	{
		UWorld* World = FindGameWorld();
		if (!World || Args.Num() == 0)
		{
			UE_LOG(LogReplayModule, Warning, TEXT("Replay.PlaySlot: Slotname fehlt."));
			return;
		}

		const FString Slot = Args[0];
		const float Warten = Args.Num() > 1 ? FCString::Atof(*Args[1]) : 3.f;

		FTimerHandle Handle;
		World->GetTimerManager().SetTimer(Handle, FTimerDelegate::CreateLambda([Slot]()
		{
			UWorld* W = FindGameWorld();
			UReplayStorageSubsystem* Speicher = W ? UReplayStorageSubsystem::Get(W) : nullptr;
			if (!Speicher)
			{
				return;
			}

			if (!Speicher->LoadReplayFromSlot(Slot))
			{
				UE_LOG(LogReplayModule, Warning, TEXT("Replay.PlaySlot: '%s' liess sich nicht laden."), *Slot);
				return;
			}

			const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
			TSharedPtr<const FReplayRecording, ESPMode::ThreadSafe> Aufnahme = Speicher->GetRecording();
			const FString Jetzige = W->GetOutermost() ? W->GetOutermost()->GetName() : FString();

			if (Settings->bTravelToRecordedMapOnLoad && Aufnahme.IsValid()
				&& !Aufnahme->MapPackagePath.IsEmpty() && Aufnahme->MapPackagePath != Jetzige)
			{
				UE_LOG(LogReplayModule, Display, TEXT("Replay.PlaySlot: wechsle auf %s."),
					*Aufnahme->MapPackagePath);
				Speicher->bAutoPlayAfterTravel = true;
				UGameplayStatics::OpenLevel(W, FName(*Aufnahme->MapPackagePath));
				return;
			}

			UReplayFunctionLibrary::OpenReplayWindow(W);
		}), FMath::Max(0.1f, Warten), false);

		UE_LOG(LogReplayModule, Display, TEXT("Replay.PlaySlot: '%s' in %.0f s."), *Slot, Warten);
	}

	/**
	 * Replay.TestProxy <Klassenpfad> [Abstand] [Sekunden bis zum Bild]
	 *
	 * Stellt den Stellvertreter EINER Klasse allein vor die Kamera und misst, was er zeichnet.
	 *
	 * "Gebaeude X ist im Replay unsichtbar" laesst sich sonst nur in einer ganzen Partie
	 * nachstellen, und dort ueberlagern sich Aufzeichnung, Kartenwechsel und Sichtbarkeit. Hier
	 * bleibt genau ein Schritt uebrig: baut BuildFromClass fuer diese Klasse etwas Sichtbares?
	 */
	static void TestProxy(const TArray<FString>& Args)
	{
		UWorld* World = FindGameWorld();
		if (!World || Args.Num() == 0)
		{
			UE_LOG(LogReplayModule, Warning, TEXT("Replay.TestProxy: Klassenpfad fehlt."));
			return;
		}

		UClass* Klasse = LoadClass<AActor>(nullptr, *Args[0]);
		if (!Klasse)
		{
			// Ohne _C laedt LoadClass eine Blaupause nicht; der Zusatz ist die haeufigste Ursache
			// fuer ein stilles Nichts an dieser Stelle.
			Klasse = LoadClass<AActor>(nullptr, *(Args[0] + TEXT("_C")));
		}

		if (!Klasse)
		{
			UE_LOG(LogReplayModule, Warning, TEXT("Replay.TestProxy: '%s' laesst sich nicht laden."), *Args[0]);
			return;
		}

		const float Abstand = Args.Num() > 1 ? FCString::Atof(*Args[1]) : 1500.f;

		FVector Ort = FVector::ZeroVector;
		FRotator Blick = FRotator::ZeroRotator;
		if (const APlayerController* PC = World->GetFirstPlayerController())
		{
			PC->GetPlayerViewPoint(Ort, Blick);
			Ort += Blick.Vector() * Abstand;
		}

		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Params.ObjectFlags |= RF_Transient;

		AReplayProxyActor* Proxy = World->SpawnActor<AReplayProxyActor>(
			AReplayProxyActor::StaticClass(), Ort, FRotator::ZeroRotator, Params);
		if (!Proxy)
		{
			return;
		}

		Proxy->BuildFromClass(Klasse, nullptr);

		// Die gerenderte Ausdehnung ist die eigentliche Antwort: 0 heisst, es wird nichts
		// gezeichnet, egal was die Komponenten melden.
		FVector Mitte = FVector::ZeroVector;
		FVector Ausdehnung = FVector::ZeroVector;
		Proxy->GetActorBounds(/*bOnlyCollidingComponents=*/false, Mitte, Ausdehnung, /*bIncludeFromChildActors=*/true);

		UE_LOG(LogReplayModule, Display,
			TEXT("Replay.TestProxy %s: %s | Ausdehnung %.0f/%.0f/%.0f | HasVisibleMesh=%d | bei %.0f/%.0f/%.0f"),
			*Klasse->GetName(), *Proxy->AufbauBericht,
			Ausdehnung.X, Ausdehnung.Y, Ausdehnung.Z,
			Proxy->HasVisibleMesh() ? 1 : 0, Ort.X, Ort.Y, Ort.Z);

		// Nach ein paar Sekunden noch einmal messen UND ein Bild machen.
		//
		// Die Ausdehnung oben ist nicht belastbar: die Bounds einer ISM stehen erst, wenn der
		// Renderstate durch ist, direkt nach AddInstance liefern sie noch die alten Werte. Und
		// "unsichtbar" ist ohnehin eine Aussage ueber das Bild, nicht ueber Komponentenflaggen -
		// deshalb hier eines.
		TWeakObjectPtr<AReplayProxyActor> Schwach(Proxy);
		FTimerHandle Handle;
		World->GetTimerManager().SetTimer(Handle, FTimerDelegate::CreateLambda([Schwach]()
		{
			UWorld* W = FindGameWorld();
			AReplayProxyActor* P = Schwach.Get();
			if (!W || !P)
			{
				return;
			}

			FVector M, A;
			P->GetActorBounds(false, M, A, true);
			UE_LOG(LogReplayModule, Display,
				TEXT("Replay.TestProxy nachgemessen: Ausdehnung %.0f/%.0f/%.0f, Mitte %.0f/%.0f/%.0f"),
				A.X, A.Y, A.Z, M.X, M.Y, M.Z);

			GEngine->Exec(W, TEXT("HighResShot 1280x720"));
		}), 4.f, false);
	}

	static FAutoConsoleCommand CmdTestProxy(
		TEXT("Replay.TestProxy"),
		TEXT("Replay.TestProxy <Klassenpfad> [Abstand] - stellt den Stellvertreter einer Klasse vor die Kamera und misst seine Ausdehnung."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&TestProxy));

	static FAutoConsoleCommand CmdPlaySlot(
		TEXT("Replay.PlaySlot"),
		TEXT("Replay.PlaySlot <Slotname> [Wartesekunden] - laedt ein gespeichertes Replay und spielt es ab, mit Kartenwechsel."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&PlaySlot));

	/**
	 * Replay.Props
	 *
	 * Listet die Kulissenstuecke des GELADENEN Replays mit Aktor- und Instanzskalierung.
	 *
	 * Die Energiewand traegt ihre Laenge in der Instanz und nicht am Aktor; genau das war der
	 * Grund, warum sie im Replay in nativer Laenge dastand statt von Turm zu Turm zu reichen. Mit
	 * diesem Befehl laesst sich in einem Kommandozeilenlauf nachsehen, was tatsaechlich in der
	 * Aufnahme steht.
	 */
	static void ListProps(const TArray<FString>& Args)
	{
		UReplayStorageSubsystem* Speicher = UReplayStorageSubsystem::Get(FindGameWorld());
		TSharedPtr<const FReplayRecording, ESPMode::ThreadSafe> Aufnahme = Speicher ? Speicher->GetRecording() : nullptr;

		if (!Aufnahme.IsValid() || Aufnahme->Frames.Num() == 0)
		{
			UE_LOG(LogReplayModule, Display, TEXT("Replay.Props: keine geladene Aufnahme."));
			return;
		}

		// Das LETZTE Bild, nicht das erste: eine Wand entsteht mitten in der Partie und ist zu
		// Beginn der Aufnahme noch gar nicht da.
		const int32 BildNr = Args.Num() > 0 ? FMath::Clamp(FCString::Atoi(*Args[0]), 0, Aufnahme->Frames.Num() - 1)
										   : Aufnahme->Frames.Num() - 1;
		const FReplayFrame& Bild = Aufnahme->Frames[BildNr];

		UE_LOG(LogReplayModule, Display, TEXT("Replay.Props: Bild %d von %d, %d Kulissenstueck(e)."),
			BildNr, Aufnahme->Frames.Num(), Bild.Props.Num());

		for (const FReplayPropState& Zustand : Bild.Props)
		{
			const FString Klasse = Aufnahme->ClassTable.IsValidIndex(Zustand.ClassIndex)
				? FPaths::GetBaseFilename(Aufnahme->ClassTable[Zustand.ClassIndex].ToString())
				: TEXT("?");

			UE_LOG(LogReplayModule, Display,
				TEXT("  #%u %s  Ort %.0f/%.0f/%.0f  Gier %.0f  Aktorskalierung %.2f/%.2f/%.2f  Instanzskalierung %.2f/%.2f/%.2f"),
				Zustand.PropId, *Klasse,
				Zustand.Location.X, Zustand.Location.Y, Zustand.Location.Z, Zustand.GetYawDegrees(),
				Zustand.Scale.X, Zustand.Scale.Y, Zustand.Scale.Z,
				Zustand.InstanceScale.X, Zustand.InstanceScale.Y, Zustand.InstanceScale.Z);
		}
	}

	/**
	 * Replay.Effects [Filter]
	 *
	 * Listet die Effektereignisse der geladenen Aufnahme: Zeitraum, ortsfest oder bewegt, Bahnlaenge.
	 *
	 * Damit laesst sich die Frage "warum stehen im Replay zwei Niagara desselben Wegpunkts" ohne
	 * Raten beantworten: entweder fehlt dem ersten Ereignis die Endzeit (dann endet es nie), oder
	 * es sind tatsaechlich zwei Ereignisse mit ueberlappendem Zeitraum.
	 */
	static void ListEffects(const TArray<FString>& Args)
	{
		UReplayStorageSubsystem* Speicher = UReplayStorageSubsystem::Get(FindGameWorld());
		TSharedPtr<const FReplayRecording, ESPMode::ThreadSafe> Aufnahme = Speicher ? Speicher->GetRecording() : nullptr;

		if (!Aufnahme.IsValid())
		{
			UE_LOG(LogReplayModule, Display, TEXT("Replay.Effects: keine geladene Aufnahme."));
			return;
		}

		const FString Filter = Args.Num() > 0 ? Args[0] : FString();

		int32 Gezeigt = 0;
		int32 Dauernd = 0;
		int32 OhneEnde = 0;
		int32 MitBahn = 0;

		for (int32 i = 0; i < Aufnahme->Effects.Num(); ++i)
		{
			const FReplayEffectEvent& E = Aufnahme->Effects[i];
			const FString Asset = Aufnahme->EffectAssetTable.IsValidIndex(E.AssetIndex)
				? FPaths::GetBaseFilename(Aufnahme->EffectAssetTable[E.AssetIndex].ToString())
				: TEXT("?");

			if (E.bPersistent) { ++Dauernd; }
			if (E.bPersistent && E.EndTimeSeconds < 0.f) { ++OhneEnde; }
			if (E.Track.Num() > 0) { ++MitBahn; }

			if (!Filter.IsEmpty() && !Asset.Contains(Filter))
			{
				continue;
			}

			UE_LOG(LogReplayModule, Display,
				TEXT("  #%d %s  %s  von %.1f bis %s  Ort %.0f/%.0f/%.0f  Bahn %d Punkt(e)"),
				i, *Asset,
				E.bPersistent ? TEXT("dauernd") : TEXT("einzeln"),
				E.TimeSeconds,
				E.EndTimeSeconds < 0.f ? TEXT("ENDE FEHLT") : *FString::Printf(TEXT("%.1f"), E.EndTimeSeconds),
				E.Location.X, E.Location.Y, E.Location.Z,
				E.Track.Num());
			++Gezeigt;
		}

		UE_LOG(LogReplayModule, Display,
			TEXT("Replay.Effects: %d Ereignisse gesamt, davon %d dauernd, %d davon ohne Endzeit, %d mit Bahn.%s"),
			Aufnahme->Effects.Num(), Dauernd, OhneEnde, MitBahn,
			Filter.IsEmpty() ? TEXT("") : *FString::Printf(TEXT(" (%d gezeigt, Filter '%s')"), Gezeigt, *Filter));
	}

	/**
	 * Replay.EffectsLive
	 *
	 * Vergleicht fuer jeden LAUFENDEN Dauereffekt die Soll-Lage aus der Bahn mit der Ist-Lage der
	 * Komponente. Damit ist die Wiedergabeseite pruefbar: die Aufnahmeseite laesst sich mit
	 * Replay.Effects belegen, aber ob der Effekt im Bild auch nachgefuehrt wird, sagt erst das hier.
	 */
	static void ListLiveEffects(const TArray<FString>& Args)
	{
		UReplayPlaybackSubsystem* Playback = UReplayPlaybackSubsystem::Get(FindGameWorld());
		if (!Playback)
		{
			UE_LOG(LogReplayModule, Display, TEXT("Replay.EffectsLive: kein Wiedergabe-Subsystem."));
			return;
		}

		Playback->LogLaufendeEffekte();
	}

	static FAutoConsoleCommand CmdEffectsLive(
		TEXT("Replay.EffectsLive"),
		TEXT("Replay.EffectsLive - vergleicht Soll- und Ist-Lage der laufenden Dauereffekte."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&ListLiveEffects));

	static FAutoConsoleCommand CmdEffects(
		TEXT("Replay.Effects"),
		TEXT("Replay.Effects [Namensfilter] - listet die Effektereignisse der geladenen Aufnahme."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&ListEffects));

	static FAutoConsoleCommand CmdProps(
		TEXT("Replay.Props"),
		TEXT("Replay.Props [Bildnummer] - listet die Kulissenstuecke der geladenen Aufnahme mit ihren Skalierungen."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&ListProps));

	static FAutoConsoleCommand CmdSelfTest(
		TEXT("Replay.SelfTest"),
		TEXT("Replay.SelfTest [Aufnahmesekunden] [Sprungziel] - nimmt auf, oeffnet das Replay und zieht die Diagnose."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&SelfTest));

	static FAutoConsoleCommand CmdAnimStates(
		TEXT("Replay.AnimStates"),
		TEXT("Lists the recorded animation states against what the proxies are showing."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&AnimStates));

	static FAutoConsoleCommand CmdShare(
		TEXT("Replay.Share"),
		TEXT("Server: sends the recording to every connected client."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&ShareReplay));

	static FAutoConsoleCommand CmdWatchTogether(
		TEXT("Replay.WatchTogether"),
		TEXT("Server: starts a shared viewing - everyone watches the same moment."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&WatchTogether));

	static FAutoConsoleCommand CmdSession(
		TEXT("Replay.Session"),
		TEXT("Prints the state of the shared replay session."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&SessionStatus));

	static FAutoConsoleCommand CmdSave(
		TEXT("Replay.Save"),
		TEXT("Replay.Save [slotname] - saves the current replay; without a name one is generated."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&SaveReplay));

	static FAutoConsoleCommand CmdList(
		TEXT("Replay.List"),
		TEXT("Lists every stored replay."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&ListReplays));

	static FAutoConsoleCommand CmdLoad(
		TEXT("Replay.Load"),
		TEXT("Replay.Load <slotname> - loads a stored replay and opens the replay window."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&LoadReplay));

	static FAutoConsoleCommand CmdBrowser(
		TEXT("Replay.Browser"),
		TEXT("Opens the replay browser to pick a stored replay."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&OpenBrowser));

	static FAutoConsoleCommand CmdProjectiles(
		TEXT("Replay.Projectiles"),
		TEXT("Counts the projectiles currently in flight, using the recorder's own query."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&CountProjectiles));

	static FAutoConsoleCommand CmdOpen(
		TEXT("Replay.Open"),
		TEXT("Stops the running recording and opens the replay window."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&OpenReplay));

	static FAutoConsoleCommand CmdClose(
		TEXT("Replay.Close"),
		TEXT("Closes the replay window and restores the level."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&CloseReplay));

	static FAutoConsoleCommand CmdStatus(
		TEXT("Replay.Status"),
		TEXT("Prints recording and playback state."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&ReplayStatus));

	static FAutoConsoleCommand CmdSeek(
		TEXT("Replay.Seek"),
		TEXT("Replay.Seek <seconds> - jumps to a point in the replay."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&ReplaySeek));

	static FAutoConsoleCommand CmdSpeed(
		TEXT("Replay.Speed"),
		TEXT("Replay.Speed <factor> - sets playback speed, capped at MaxPlaybackSpeed."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&ReplaySpeed));

	static FAutoConsoleCommand CmdPause(
		TEXT("Replay.Pause"),
		TEXT("Toggles pause on the running replay."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&ReplayPause));
}

void FReplayModuleModule::StartupModule()
{
}

void FReplayModuleModule::ShutdownModule()
{
}

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FReplayModuleModule, ReplayModule)
