// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Data/ReplayFrameData.h"
#include "ReplayPlaybackSubsystem.generated.h"

class AReplayProxyActor;
class UUserWidget;
class UFXSystemComponent;

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnReplayPlaybackStateChanged, bool, bIsActive);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnReplayProxySelected, AReplayProxyActor*, Proxy);

/**
 * Plays a recording back in the viewport, as opposed to UReplayWidget which draws it on a minimap.
 *
 * Spawns one AReplayProxyActor per recorded unit and moves it along the frames, interpolating
 * between the two frames around the current time so a one-second recording interval still looks
 * continuous. The live units are hidden for the duration rather than destroyed, so leaving the
 * replay puts the level back exactly as it was.
 *
 * Time is owned here, not in the widget: seeking, speed and pause all have to move the proxies, and
 * having two clocks that can disagree is how a replay ends up with the minimap and the viewport
 * showing different moments.
 */
UCLASS()
class REPLAYMODULE_API UReplayPlaybackSubsystem : public UWorldSubsystem, public FTickableGameObject
{
	GENERATED_BODY()

public:
	static UReplayPlaybackSubsystem* Get(const UObject* WorldContextObject);

	// ~ USubsystem
	virtual bool ShouldCreateSubsystem(UObject* Outer) const override;
	virtual void Deinitialize() override;

	/**
	 * Startet die Wiedergabe von selbst, wenn wir gerade wegen eines Replays hierher gewechselt sind.
	 *
	 * Der Merker steht im Speicher-Subsystem, weil nur das den Kartenwechsel ueberlebt.
	 */
	virtual void OnWorldBeginPlay(UWorld& InWorld) override;

	// ~ FTickableGameObject
	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;
	virtual bool IsTickable() const override { return bActive; }
	// Auch in einer pausierten Welt: Tick hebt die Pause wieder auf (ReplayRTS::KeepLiveWorldRunning).
	virtual bool IsTickableWhenPaused() const override { return bActive; }
	virtual bool IsTickableInEditor() const override { return false; }
	virtual UWorld* GetTickableGameObjectWorld() const override { return GetWorld(); }

	UPROPERTY(BlueprintAssignable, Category = "Replay|Playback")
	FOnReplayPlaybackStateChanged OnPlaybackStateChanged;

	/** RTS.Talents.PauseOnPoint vor der Wiedergabe; INDEX_NONE wenn nicht angefasst. */
	int32 GemerkteTalentPause = INDEX_NONE;

	UPROPERTY(BlueprintAssignable, Category = "Replay|Playback")
	FOnReplayProxySelected OnProxySelected;

	// --- Control ---

	/**
	 * Takes the recording out of the storage subsystem, hides the live units and spawns the proxies.
	 * False when there is no recording or it holds no actor states (an older, minimap-only capture).
	 */
	UFUNCTION(BlueprintCallable, Category = "Replay|Playback")
	bool BeginPlayback();

	/** Removes every proxy and unhides the live units. */
	UFUNCTION(BlueprintCallable, Category = "Replay|Playback")
	void EndPlayback();

	UFUNCTION(BlueprintPure, Category = "Replay|Playback")
	bool IsPlaybackActive() const { return bActive; }

	UFUNCTION(BlueprintCallable, Category = "Replay|Playback")
	void SetPaused(bool bInPaused);

	UFUNCTION(BlueprintPure, Category = "Replay|Playback")
	bool IsPaused() const { return bPaused; }

	/** Clamped to MaxPlaybackSpeed (6x by default) - beyond that the interpolation stops keeping up. */
	UFUNCTION(BlueprintCallable, Category = "Replay|Playback")
	void SetSpeed(float NewSpeed);

	UFUNCTION(BlueprintPure, Category = "Replay|Playback")
	float GetSpeed() const { return Speed; }

	/** Jumps to a point in time, forwards or backwards, and re-seats every proxy. */
	UFUNCTION(BlueprintCallable, Category = "Replay|Playback")
	void SeekToTime(float TimeSeconds);

	/**
	 * Setzt die Kamera auf die Weltposition, die einem Punkt (0..1) auf der Minimap entspricht.
	 *
	 * Oeffentlich, weil das Replayfenster den Klick entgegennimmt: die Umrechnung von Kartenpunkt
	 * auf Weltposition braucht die Kartengrenzen der AUFNAHME, und die liegen hier.
	 */
	bool JumpCameraToNormalized(float U, float V);

	UFUNCTION(BlueprintPure, Category = "Replay|Playback")
	float GetPlaybackTime() const { return PlaybackTime; }

	UFUNCTION(BlueprintPure, Category = "Replay|Playback")
	float GetDurationSeconds() const;

	UFUNCTION(BlueprintPure, Category = "Replay|Playback")
	bool ShouldLoop() const { return bLoop; }

	UFUNCTION(BlueprintCallable, Category = "Replay|Playback")
	void SetLoop(bool bInLoop) { bLoop = bInLoop; }

	// --- Selection ---

	/** Traces under the cursor and selects whatever proxy is there. Never issues an order. */
	UFUNCTION(BlueprintCallable, Category = "Replay|Playback")
	AReplayProxyActor* SelectProxyUnderCursor();

	UFUNCTION(BlueprintCallable, Category = "Replay|Playback")
	void ClearSelection();

	/**
	 * Logs what the current frame says the units should be doing next to what their anim instances
	 * actually show. The two differing is the whole question when animations look wrong.
	 */
	UFUNCTION(BlueprintCallable, Category = "Replay|Playback")
	void LogAnimStateBreakdown();

	UFUNCTION(BlueprintPure, Category = "Replay|Playback")
	AReplayProxyActor* GetSelectedProxy() const { return SelectedProxy.Get(); }

private:
	/** Places every proxy at PlaybackTime, spawning and retiring as the frame's cast changes. */
	void ApplyTime(float TimeSeconds);

	/** Frame at or before the time, plus the blend factor towards the next one. */
	void ResolveFrames(float TimeSeconds, int32& OutFrameA, int32& OutFrameB, float& OutAlpha) const;

	AReplayProxyActor* AcquireProxy(const FReplayActorState& State);

	/** Same idea as AcquireProxy, for shots in flight. */
	AReplayProxyActor* AcquireProjectileProxy(const FReplayProjectileState& State);

	/** Places the projectiles of the current moment and retires the ones that have landed. */
	void ApplyProjectiles(const FReplayFrame& A, const FReplayFrame& B, float Alpha);

	/** Places the work areas of the current moment, including their shrinking scale. */
	void ApplyWorkAreas(const FReplayFrame& Frame);

	/** Setzt die aufgezeichnete Kulisse (steigende Lava und dergleichen) auf ihren Bildstand. */
	void ApplyProps(const FReplayFrame& Frame);

	/**
	 * Legt die Strassen und Pipelines des Bildes FrameIndex und nimmt die weg, die es nicht mehr gibt.
	 * Im normalen Ablauf wachsen neue Strassen wie im Spiel; nach einem Sprung liegen sie gleich ganz.
	 */
	void ApplyRoads(const FReplayFrame& Frame, int32 FrameIndex);

	/**
	 * Loest die Effekte aus, deren Zeitpunkt seit dem letzten Bild ueberschritten wurde.
	 *
	 * Ereignisbasiert statt zustandsbasiert: ein Effekt ist ein Zeitpunkt. NaechsterEffekt zeigt auf
	 * das erste noch nicht ausgeloeste Ereignis und wird beim Spulen neu gesetzt - ohne das wuerde
	 * ein Ruecksprung die halbe Partie an Explosionen auf einmal abfeuern.
	 */
	void ApplyEffects(float VonZeit, float BisZeit);

	/**
	 * Bringt die laufenden Dauereffekte auf den Stand, der zu Zeit gehoert.
	 *
	 * Noetig nach jedem Sprung auf der Zeitleiste. Ein Dauereffekt ist ein ZUSTAND, kein Ereignis:
	 * spult man vor den Brandbeginn zurueck, muss das Feuer weg sein; spult man mitten in den Brand,
	 * muss es da sein, obwohl sein Startereignis laengst passiert ist. Beides leistet das blosse
	 * Versetzen des Lesezeigers nicht.
	 */
	void ReconcilePersistentEffects(float Zeit);

	/** Loescht alle vom Replay gehaltenen Dauereffekte. */
	void ClearPersistentEffects();

	/** Merkt sich einen Einzelschuss-Effekt und die Zeit, zu der er abgeschaltet wird. */
	void VerfolgeEinmalEffekt(UFXSystemComponent* Komponente, float EndeBei, const FString& AssetName);

	/** Schaltet abgelaufene Einzelschuss-Effekte ab. Wird je Bild gerufen. */
	void AktualisiereEinmalEffekte(float Zeit);

	/** Loescht alle Einzelschuss-Effekte sofort - beim Spulen, Stoppen und Neustart. */
	void ClearEinmalEffekte();

	/**
	 * Haelt den Kriegsnebel waehrend der Wiedergabe aus.
	 *
	 * Einmal abschalten genuegt nicht: Multi_InitFogOfWar schaltet das Post-Process spaeter wieder
	 * ein, und ohne lebende Einheiten liegt die Karte danach vollstaendig unter Nebel.
	 */
	void HalteNebelAus();

	/**
	 * Zeichnet die Nebelmaske aus dem gerade gezeigten Bild neu.
	 *
	 * Der lebende Nebel wird von den Mass-Entitaeten gespeist; in der Wiedergabe gibt es keine, also
	 * uebernimmt das hier die Aufnahme. Jede aufgezeichnete Einheit wird zu einem Sichtkreis, und
	 * ReplayRTS::FeedFogOfWar reicht sie ALLE als freundlich weiter - der Zuschauer sieht damit die
	 * ganze Partie, aber nur dort, wo tatsaechlich jemand steht.
	 */
	void SpeiseNebel();

public:
	/** Diagnose: Soll- gegen Ist-Lage aller laufenden Dauereffekte ins Log. */
	void LogLaufendeEffekte() const;

private:

	/**
	 * Schiebt laufende Dauereffekte auf ihre aufgezeichnete Bahn.
	 *
	 * Betrifft nur Effekte, die sich im Spiel bewegt haben - Geschossschweife und die Effekte
	 * versetzter Wegpunkte. Ortsfeste Effekte haben keine Bahn und werden nicht angefasst.
	 */
	void FuehreEffekteNach(float Zeit);

	/**
	 * Legt die laufenden Effekte der LEBENDEN Welt still, solange die Wiedergabe laeuft.
	 *
	 * SetLiveUnitsHidden erwischt nur Einheiten, Bauplaetze und die konfigurierte Kulisse. Ein
	 * Wegpunkt faellt durch dieses Raster, traegt aber eine dauerhaft laufende Niagara-Komponente -
	 * die lief neben der aufgezeichneten Kopie weiter, und man sah denselben Effekt zweimal.
	 */
	void SetLiveEffectsSuppressed(bool bUnterdruecken);

	/** Was beim Start stillgelegt wurde und am Ende wieder anzuschalten ist. */
	TArray<TWeakObjectPtr<class UFXSystemComponent>> UnterdruectkeEffekte;

	/** Sekunden bis zur naechsten Nebelspeisung. */
	float NebelSpeisTimer = 0.f;

	/** Sichtweite je Klassenindex, einmal vom Klassenstandard gelesen. */
	TMap<int32, float> SichtweiteJeKlasse;

	/** Einmal melden, wenn kein Nebelaktor zu speisen war. */
	bool bNebelFehltGemeldet = false;

	/** Sekunden bis zur naechsten Nebelnachpruefung. */
	float NebelPruefTimer = 0.f;

	/** Wie viele Nebelaktoren beim Start gefunden wurden - fuer die Diagnose. */
	int32 NebelAktorenGefunden = 0;

	/** Startet einen Dauereffekt und haelt ihn fest. */
	void SpawnPersistentEffect(int32 EreignisIndex);

	AReplayProxyActor* AcquireWorkAreaProxy(const FReplayWorkAreaState& State);

	AReplayProxyActor* AcquirePropProxy(const FReplayPropState& State);

	/** Schreibt die aufgezeichneten Instanzversaetze (Tweens, Drohnenflug) auf die Stellvertreter. */
	void ApplyVisualOffsets(const FReplayFrame& Frame);

	/** Takt des letzten Wiedergabeschritts - fuer die Eigendrehung der Stellvertreter. */
	float LetzterTakt = 0.f;

	/** Wie viele Instanzversaetze im letzten Bild gesetzt wurden. */
	int32 VersatzGesetztAnzahl = 0;

	/** Wie viele Bauplaetze im letzten Bild ein Baumaterial bekommen haben und wie viele nicht. */
	int32 BauplaetzeMitMaterial = 0;
	int32 BauplaetzeOhneMaterial = 0;

	/** Schreibt den aufgezeichneten Ressourcenstand in die Anzeige des Spiels. */
	void ApplyResources(const FReplayFrame& Frame);

	/**
	 * Schaltet den Kriegsnebel fuer die Dauer der Wiedergabe ab und danach wieder an.
	 *
	 * Aufgezeichnet ist die ganze Karte samt Gegner; der Nebel liegt aber als Post-Process ueber
	 * dem Bild und verdunkelt auch die Stellvertreter. Ein Replay soll zeigen, was passiert ist.
	 */
	void SetFogDisabled(bool bDisabled);

	/** Post-Process-Komponenten, die fuer die Wiedergabe abgeschaltet wurden. */
	TArray<TWeakObjectPtr<class UPostProcessComponent>> AusgeschalteterNebel;

	/** Resolves a class table index to a loaded class, caching the answer (including a failure). */
	UClass* ResolveClass(uint16 ClassIndex);

	/**
	 * Das aufgezeichnete Aussehen einer Klasse, oder nullptr bei aelteren Aufnahmen.
	 * Siehe FReplayRecording::ClassVisuals.
	 */
	const struct FReplayClassVisual* AussehenFuerKlasse(uint16 ClassIndex) const;

	void ReleaseAllProxies();

	/** Pushes the current playback rate onto every proxy's animation. */
	void RefreshAnimationRates();

	/** Hides the live units so the replay is not played on top of the finished match. */
	void SetLiveUnitsHidden(bool bHidden);

public:
	/**
	 * Blendet das Spielmenue (MapMenuWidget) aus, solange ein Replay laeuft.
	 *
	 * Das Replay wird auch auf dem Client geladen, wenn der Server es startet - dort liegt das
	 * Menue sonst ueber der Wiedergabe. Ausgeblendet wird per Klassennamen, damit dieses Modul
	 * weiter keinen Header des RTSUnitTemplate braucht.
	 */
	UFUNCTION(BlueprintCallable, Category = "Replay")
	void SetGameMenuHidden(bool bHidden);

	/** Schaltet das Spielmenue um - der Zuschauer braucht es, um das Spiel verlassen zu koennen. */
	UFUNCTION(BlueprintCallable, Category = "Replay")
	void ToggleGameMenu();

	UFUNCTION(BlueprintPure, Category = "Replay")
	bool IsGameMenuHidden() const { return bGameMenuHidden; }

private:

	/** Polls the mouse button so a click selects a proxy - without touching the project's controller. */
	void PollSelectionInput();

	TSharedPtr<FReplayRecording, ESPMode::ThreadSafe> Recording;

	UPROPERTY()
	TMap<uint32, TObjectPtr<AReplayProxyActor>> Proxies;

	UPROPERTY()
	TMap<uint32, TObjectPtr<AReplayProxyActor>> ProjectileProxies;

	UPROPERTY()
	TMap<uint32, TObjectPtr<AReplayProxyActor>> WorkAreaProxies;

	/** Stellvertreter der bewegten Kulisse, eigener Id-Raum wie bei den anderen Kanaelen. */
	UPROPERTY()
	TMap<uint32, TObjectPtr<AReplayProxyActor>> PropProxies;

	/** Nachgebaute Strassen je Index in FReplayRecording::Roads. */
	UPROPERTY()
	TMap<int32, TObjectPtr<AActor>> RoadProxies;

	/** Das Bild, dessen Strassen zuletzt gelegt wurden - unterscheidet Weiterlaufen von Springen. */
	int32 LastRoadFrame = INDEX_NONE;

	/** Strassen, die sich gerade zurueckziehen (sie entfernen sich danach selbst) - beim Springen und am Ende weg. */
	TArray<TWeakObjectPtr<AActor>> RetiringRoads;

	void DestroyRetiringRoads();

	UPROPERTY()
	TWeakObjectPtr<AReplayProxyActor> SelectedProxy;

	/** Kartenwerte des Stellvertreters ActorId, die zur Zeit gelten (die letzten davor, sonst die ersten). */
	const FReplayUnitStats* FindeKartenwerte(uint32 ActorId, float Zeit);

	/** Indizes in Recording->UnitStats je Einheit, beim ersten Klick aufgebaut. */
	TMap<uint32, TArray<int32>> KartenwerteJeEinheit;
	bool bKartenIndexGebaut = false;
	float KarteSeitAktualisierung = 0.f;

	/** Live actors we hid on BeginPlayback, so EndPlayback can restore exactly those. */
	UPROPERTY()
	TArray<TWeakObjectPtr<AActor>> HiddenLiveActors;

	/**
	 * Aktoren aus PlaybackHiddenClasses, bei denen NUR das Schreiben in die Runtime Virtual Texture
	 * abgeschaltet wurde. Bewusst eine eigene Liste: an ihrer Sichtbarkeit und Kollision wird nichts
	 * veraendert, sonst wuerde das Wiedereinschalten eine vom Nebel verdeckte Flaeche aufdecken.
	 */
	TArray<TWeakObjectPtr<AActor>> DecalOnlyHiddenActors;

	/** Menue-Widgets, die fuer die Wiedergabe eingeklappt wurden - zum Wiederherstellen. */
	TArray<TWeakObjectPtr<UUserWidget>> HiddenGameMenus;

	bool bGameMenuHidden = false;

	/** Resolved once per class index; a soft path lookup per unit per frame would be far too slow. */
	UPROPERTY()
	TMap<uint16, TObjectPtr<UClass>> ResolvedClasses;

	/** Index des naechsten noch nicht ausgeloesten Effekts in FReplayRecording::Effects. */
	int32 NaechsterEffekt = 0;

	/**
	 * Die gerade brennenden Dauereffekte: Ereignisindex -> gespawnte Komponente.
	 *
	 * Nur Dauereffekte stehen hier. Einzelschuesse bleiben Feuer-und-vergiss mit bAutoDestroy und
	 * brauchen keine Buchfuehrung - sie sind vorbei, ehe jemand spulen kann.
	 */
	TMap<int32, TWeakObjectPtr<UFXSystemComponent>> LaufendeEffekte;

	/**
	 * Ein als Einzelschuss gespawnter Effekt samt Frist, zu der er abgeschaltet wird.
	 *
	 * WARUM DAS NOETIG IST (gemeldet 16.09.2026: Niagara steht im Replay in der Luft):
	 * Einzelschuesse wurden mit bAutoDestroy gespawnt und danach vergessen. bAutoDestroy
	 * raeumt eine Komponente aber erst auf, wenn das System FERTIG ist - und ein
	 * SCHLEIFENDES System wird nie fertig. Der Schweif eines Geschosses ist genau so eins.
	 *
	 * Im Spiel faellt das nicht auf, weil das Geschoss seinen Schweif beim Einschlag selbst
	 * abschaltet. In der Wiedergabe gibt es kein Geschoss, das das taete - der Schweif bleibt
	 * an der Stelle stehen, an der er entstanden ist, und brennt bis zum Ende der Wiedergabe.
	 *
	 * Die Einstufung als Einzelschuss ist dabei NICHT falsch: der Schweif lebt kuerzer als ein
	 * Abtastschritt, also ist er einer. Falsch war die Annahme, ein Einzelschuss beende sich
	 * von selbst.
	 */
	struct FEinmalEffekt
	{
		TWeakObjectPtr<UFXSystemComponent> Komponente;
		/** Wiedergabezeit, ab der abgeschaltet wird. */
		float EndeBei = 0.f;
		/** Nur fuer die Diagnose: welches System hier haengt. */
		FString AssetName;
	};


	/** Laufende Einzelschuss-Effekte, die noch auf ihre Frist warten. */
	TArray<FEinmalEffekt> EinmalEffekte;

	float PlaybackTime = 0.f;
	float Speed = 1.f;

	bool bActive = false;
	bool bPaused = false;
	bool bLoop = true;

	/** Edge detection for the select click. */
	bool bSelectKeyWasDown = false;
};
