// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Data/ReplayFrameData.h"

class UTexture2D;
class UWorld;

/**
 * Everything the recorder knows about RTSUnitTemplate lives behind these four functions.
 *
 * They are declared unconditionally and stubbed out when the plugin is not installed
 * (WITH_RTSUNITTEMPLATE == 0), which keeps the recorder itself free of preprocessor branches and
 * lets the exact same source tree build in a project that never heard of RTSUnitTemplate.
 *
 * Nothing here writes to RTSUnitTemplate - it only reads the minimap actor, the units and the
 * win/lose widget.
 */
// Auf GLOBALER Ebene vorwaertsdeklarieren, nicht im Namespace: ein "class X" innerhalb von
// namespace ReplayRTS deklariert ReplayRTS::X - einen anderen Typ als den der Engine, und die
// Umsetzung in der .cpp passt dann nicht mehr dazu.
class UFXSystemComponent;

namespace ReplayRTS
{
	/** True when this build was compiled against RTSUnitTemplate. */
	REPLAYMODULE_API bool IsAvailable();

	/**
	 * Reads the local player's minimap actor for the bounds, colors and terrain texture a recording
	 * should use. False while no minimap exists yet, which is normal during the first seconds of a
	 * match - the recorder keeps retrying.
	 */
	REPLAYMODULE_API bool ResolveRecordingSetup(
		const UWorld* World,
		FVector2D& OutWorldMin,
		FVector2D& OutWorldMax,
		FReplayStyle& OutStyle,
		int32& OutLocalTeamId,
		UTexture2D*& OutBackgroundTexture);

	/**
	 * Copies the minimap's terrain layer out as pixels, so the recording carries its own background.
	 *
	 * False until AMinimapActor has actually captured its topography - that runs on a delay (DelayTime,
	 * 2 s by default) and is therefore never ready at bootstrap time, which is why grabbing the live
	 * texture once when the recording starts left every replay without a background. Call it until it
	 * returns true. Pixels rather than the texture, because a transient texture cannot be saved.
	 */
	REPLAYMODULE_API bool TryFetchBackgroundPixels(
		const UWorld* World,
		TArray<FColor>& OutPixels,
		int32& OutSize);

	/** Appends one dot per visible unit, building and effect area to OutDots. */
	REPLAYMODULE_API void GatherUnitDots(
		const UWorld* World,
		const FReplayRecording& Recording,
		EReplayVisibilityMode VisibilityMode,
		int32 MaxDots,
		TArray<FReplayDot>& OutDots);

	/**
	 * Appends one state per living unit and building to OutStates - the 3D counterpart to GatherUnitDots.
	 *
	 * Records everything regardless of fog: a replay is watched after the match, and a viewport that
	 * pops units in and out as the recording player's vision changed is unwatchable. Fog filtering
	 * stays where it belongs, on the minimap dots.
	 *
	 * Recording is the frame's recording (for the class table, which this call may extend).
	 */
	REPLAYMODULE_API void GatherUnitStates(
		const UWorld* World,
		FReplayRecording& Recording,
		int32 MaxStates,
		TMap<FObjectKey, uint32>& ActorIds,
		uint32& NextActorId,
		TArray<FReplayActorState>& OutStates);

	/**
	 * Appends one state per work area - resource nodes, build sites, base markers.
	 *
	 * They are plain actors, not units, so GatherUnitStates never saw them and replays came out with
	 * the terrain but none of the things the workers were actually working on.
	 */
	REPLAYMODULE_API void GatherWorkAreas(
		const UWorld* World,
		FReplayRecording& Recording,
		int32 MaxAreas,
		TMap<FObjectKey, uint32>& AreaIds,
		uint32& NextAreaId,
		TArray<FReplayWorkAreaState>& OutStates);

	/**
	 * Appends one state per projectile currently in flight.
	 *
	 * Projectiles are Mass entities, not actors - iterating actors finds nothing, which is why a
	 * replay showed no shots at all. This runs a Mass query instead.
	 */
	REPLAYMODULE_API void GatherProjectiles(
		const UWorld* World,
		FReplayRecording& Recording,
		int32 MaxProjectiles,
		TArray<FReplayProjectileState>& OutStates);

	/**
	 * Pushes a recorded animation state onto a replay proxy's mesh.
	 *
	 * The anim blueprint reads UUnitBaseAnimInstance::CharAnimState. On a proxy its own update pass
	 * bails out early (the owner is not an AUnitBase), so a value written here survives the frame -
	 * which is exactly what makes the proxy animate like the unit it stands for.
	 *
	 * False when the mesh has no RTSUnitTemplate anim instance, which is not an error: a project can
	 * perfectly well use its own.
	 */
	REPLAYMODULE_API bool ApplyAnimState(
		class USkeletalMeshComponent* Mesh,
		uint8 AnimStateIndex,
		float BlendPoint1,
		float BlendPoint2,
		float Speed,
		float ContinuousPlayRate,
		float ContinuousPosition);

	/**
	 * Reads back what the anim instance is currently showing. Only used for diagnostics - to tell
	 * "the value never arrived" apart from "the value arrived and the blueprint ignores it".
	 * Returns 255 when the mesh has no RTSUnitTemplate anim instance.
	 */
	REPLAYMODULE_API uint8 ReadAnimState(class USkeletalMeshComponent* Mesh);

	/** Reads back the two blend inputs, for the same diagnostic reason as ReadAnimState. */
	REPLAYMODULE_API bool ReadBlendPoints(class USkeletalMeshComponent* Mesh, float& OutB1, float& OutB2,
		float& OutSpeed, bool& bOutSpeedValid);

	/** Human-readable name of a UnitData::EState value, for logs. */
	REPLAYMODULE_API FString GetStateName(uint8 StateIndex);

	/**
	 * Liest eine Zeile der ISM-Animationstabelle einer aufgezeichneten Klasse.
	 *
	 * Das ist die Vertexanimations-Entsprechung zu ApplyAnimState: Einheiten, die als ISM mit
	 * Vertexanimation gezeichnet werden, haben gar kein Skelettmesh mehr, an dem eine
	 * Animationsblaupause haengen koennte. Ihr Zustand steht stattdessen in den Instanzdaten der
	 * ISM, und woher die Zahlen kommen, weiss nur die ISMAnimationDataTable der Klasse.
	 *
	 * Genau wie im Spiel (FindISMRowForStateOrIdle im UnitAnimationProcessor) faellt die Suche auf
	 * die Idle-Zeile zurueck, wenn es fuer den Zustand keine eigene gibt. False heisst: die Klasse
	 * hat keine Tabelle oder die Tabelle hat weder den Zustand noch Idle - dann gibt es nichts zu
	 * animieren und der Aufrufer laesst die Instanzdaten in Ruhe.
	 */
	REPLAYMODULE_API bool FetchISMAnimRow(
		class UClass* RecordedClass,
		uint8 AnimStateIndex,
		float& OutStateValue,
		float& OutTransitionRate,
		float& OutStartFrame,
		float& OutEndFrame,
		float& OutPlayRate);

	/**
	 * Schiebt den Sichtbarkeitszustand eines LEBENDEN Aktors durch RTSUnitTemplate durch.
	 *
	 * SetActorHiddenInGame allein genuegt bei ISM-Einheiten nicht: gezeichnet wird eine Instanz in
	 * einer gepoolten ISM am UnitVisualISMManagerActor, die von der Actor-Sichtbarkeit gar nichts
	 * mitbekommt. APerformanceUnit::ComputeInherentVisibility beruecksichtigt IsHidden() zwar, aber
	 * gefragt wird es nur, wenn der Sichtbarkeitsprozessor die Einheit anstoesst - und der stoesst
	 * nur bei einer Nebel-AENDERUNG an. Beim Start einer Wiedergabe aendert sich am Nebel nichts,
	 * also blieb die gesamte lebende Armee neben dem Replay stehen. Diese Funktion stoesst den Weg
	 * direkt an, statt auf ein Ereignis zu warten, das nicht kommt.
	 *
	 * False, wenn der Aktor keine RTSUnitTemplate-Einheit ist.
	 */
	REPLAYMODULE_API bool PushLiveUnitVisual(class AActor* Actor, bool bVisible);

	/**
	 * Baut die Flaechen-Decals einer aufgezeichneten Klasse auf einem Stellvertreter nach.
	 *
	 * Der Creep der Xeno ist kein Mesh, sondern ein Schreibvorgang in eine Runtime Virtual Texture,
	 * den eine UAreaDecalComponent ausloest. Der Stellvertreter besitzt so eine Komponente nicht -
	 * deshalb war waehrend der Wiedergabe UEBERHAUPT kein Creep zu sehen, sobald der lebende Aktor
	 * abgeschaltet war. Hier wird die Vorlage der Klasse eins zu eins nachgebaut und das Schreiben
	 * eingeschaltet, sodass der Stellvertreter genau das malt, was der aufgezeichnete Aktor malte.
	 *
	 * Liegt in der Integration und nicht im Stellvertreter, weil UAreaDecalComponent eine
	 * Projektklasse ist und ReplayProxyActor.cpp frei davon bleiben soll.
	 *
	 * Gibt die Zahl der angelegten Komponenten zurueck.
	 */
	REPLAYMODULE_API int32 RebuildAreaDecals(class AActor* ProxyActor, const TArray<const class UActorComponent*>& Templates);

	/** Groesster Decal-Radius an diesem Aktor, 0 wenn er keine Flaechen-Decals hat. */
	REPLAYMODULE_API float GetAreaDecalRadius(const class AActor* Actor);

	/** Setzt Sichtbarkeit und Radius auf allen Flaechen-Decals eines Stellvertreters. */
	REPLAYMODULE_API void PushAreaDecalRadius(class AActor* ProxyActor, float Radius);

	/**
	 * Liest den Ressourcenstand eines Teams aus dem Ressourcen-Spielstand, ein Wert je Ressourcenart.
	 *
	 * Leert OutResources und laesst es leer, wenn es keinen Ressourcen-Spielstand gibt oder das Team
	 * unbekannt ist - die Wiedergabe hat dann schlicht nichts anzuzeigen und ruehrt die Anzeige nicht an.
	 */
	REPLAYMODULE_API bool GatherPlayerResources(const UWorld* World, int32 TeamId, TArray<float>& OutResources);

	/**
	 * Schreibt einen aufgezeichneten Ressourcenstand in den Spielstand, damit die vorhandene Anzeige
	 * des Spiels ihn zeigt.
	 *
	 * Das ist die EINZIGE Stelle, an der dieses Modul in RTSUnitTemplate hineinschreibt, und sie ist
	 * bewusst so: ein eigenes Ressourcenwidget im Replayfenster waere ein zweiter, anders aussehender
	 * Satz Zahlen neben dem echten. Unschaedlich ist es nur, weil waehrend der Wiedergabe die lebende
	 * Partie ohnehin abgeraeumt wird - sonst wuerde man dem laufenden Spiel den Kontostand verstellen.
	 */
	REPLAYMODULE_API bool PushPlayerResources(const UWorld* World, int32 TeamId, const TArray<float>& Resources);

	/**
	 * Sammelt die Instanzen, die gerade von ihrer Ruhelage abweichen (Tweens, Drohnenflug).
	 *
	 * Das Ergebnis des UMassUnitVisualTweenProcessor steht in
	 * FMassUnitVisualInstance::CurrentRelativeTransform; verglichen wird gegen BaseOffset, damit
	 * eine unbewegte Einheit gar nichts kostet.
	 */
	REPLAYMODULE_API void GatherVisualOffsets(
		const UWorld* World,
		const TMap<FObjectKey, uint32>& ActorIds,
		TArray<FReplayVisualOffset>& OutOffsets);

	/**
	 * Gibt die Spieleingabe frei, damit sich die Kamera im Replay bewegen laesst.
	 *
	 * Nach dem Aufgeben setzt der Siegbildschirm den Eingabemodus auf UI-Only und der Spielmodus
	 * blockiert die Kamerasteuerung - danach reagiert WASD nicht mehr. Ein Replay ist aber genau
	 * dann zu gebrauchen, wenn man sich darin bewegen kann.
	 */
	REPLAYMODULE_API bool RestoreGameInput(const UWorld* World);

	/**
	 * Namen der Meshkomponenten, deren Bild ueber eine GEPOOLTE ISM gezeichnet wird.
	 *
	 * Fuer die ist die eigene Sichtbarkeitsflagge wertlos: RTSUnitTemplate setzt sie auf unsichtbar,
	 * sobald das Bild in die gepoolte ISM umgezogen ist (AMassUnitBase::InitializeAdditionalISM und
	 * RemoveAdditionalISMInstances). Wer beim Aufzeichnen des Klassenaussehens nur IsVisible()
	 * fragt, uebersieht sie - genau daran waren Reactor, Nuclear und die Baudrohne im Replay
	 * unsichtbar, waehrend ihr Beiwerk zu sehen war.
	 *
	 * Reihenfolge: erst ISMComponent, dann AdditionalISMComponents.
	 */
	REPLAYMODULE_API void GetPooledVisualComponentNames(const class AActor* Actor, TArray<FName>& OutNames);

	/**
	 * Die Sichtweite, die der Klassenstandard mitbringt, oder 0 wenn die Klasse keine hergibt.
	 *
	 * Gelesen wird UMassActorBindingComponent::SightRadius vom Klassenstandard - dieselbe Groesse,
	 * mit der der lebende Nebel arbeitet (FMassCombatStatsFragment::SightRadius wird daraus
	 * gespeist). Damit deckt eine Einheit in der Wiedergabe genau so viel auf wie im Spiel.
	 */
	REPLAYMODULE_API float GetClassSightRadius(UClass* RecordedClass);

	/**
	 * Zeichnet die Nebelmaske aus den uebergebenen Sichtkreisen neu - ALLE als freundlich.
	 *
	 * Jeder Kreis bekommt die Teamnummer des jeweiligen Nebelaktors, damit dessen Teamfilter ihn
	 * durchlaesst. Fuer den Zuschauer ist damit jede Einheit auf dem Feld eine eigene: er sieht die
	 * ganze Partie, aber nur dort, wo tatsaechlich jemand steht.
	 *
	 * Gibt die Zahl der gespeisten Nebelaktoren zurueck; 0 heisst "kein Nebelaktor in der Welt".
	 */
	REPLAYMODULE_API int32 FeedFogOfWar(UWorld* World, const TArray<FVector>& Positions, const TArray<float>& Radii);

	/**
	 * Sorgt dafuer, dass die Nebelaktoren ihre Maske und ihren Post-Process haben.
	 *
	 * Auf dem Client richtet ACustomControllerBase::Multi_InitFogOfWar den Post-Process erst ein,
	 * wenn der Controller steht; wer frueher hinsieht, findet nichts. Gibt true zurueck, sobald
	 * mindestens ein Nebelaktor eine Maske hat.
	 */
	REPLAYMODULE_API bool EnsureFogReady(UWorld* World);

	/** Gibt den Nebel wieder an die lebenden Einheiten zurueck. Gegenstueck zu EnsureFogReady. */
	REPLAYMODULE_API void ReleaseFog(UWorld* World);

	/**
	 * Die Effektkomponenten der gerade fliegenden Geschosse.
	 *
	 * Gebraucht, weil ein Geschossschweif nur rund eine Zehntelsekunde lebt. Der allgemeine
	 * Effektsucher laeuft ueber ALLE Objekte der Welt und ist deshalb auf zehnmal je Sekunde
	 * gedeckelt - damit sieht er einen Schweif genau EINMAL, am Muendungspunkt, und die Wiedergabe
	 * setzte ihn dorthin und liess ihn stehen (gemeldet am 10.09.2026).
	 *
	 * Diese Abfrage geht nur ueber die Geschoss-Entitaeten und ist damit billig genug, um sie
	 * vielfach je Sekunde zu fahren. Alles andere bleibt beim langsamen Takt.
	 */
	REPLAYMODULE_API void GatherProjectileEffectComponents(const UWorld* World,
		TArray<UFXSystemComponent*>& OutComponents);

	/**
	 * Das Baumaterial einer Bauplatzklasse, oder nullptr wenn die Klasse keines benutzt.
	 *
	 * Ein Bauplatz materialisiert sein Gebaeude ueber eine dynamische Materialinstanz aus genau
	 * diesem Material; das Mesh selbst aendert sich dabei nicht. Wer nur das Mesh nachbaut, zeigt im
	 * Replay jeden Bauplatz auf demselben Stand.
	 */
	REPLAYMODULE_API class UMaterialInterface* GetWorkAreaBuildMaterial(class UClass* RecordedClass);

	/** True once RTSUnitTemplate's win/lose screen is up, whichever way the match ended. */
	REPLAYMODULE_API bool IsMatchOverScreenVisible(const UWorld* World);

	/**
	 * Haengt die Indizes der Strassen und Pipelines an, die gerade liegen. Eine Strasse, die zum
	 * ersten Mal auftaucht, kommt dabei einmal in Recording.Roads (RoadIndices merkt sie sich).
	 */
	REPLAYMODULE_API void GatherRoads(
		const UWorld* World,
		FReplayRecording& Recording,
		TMap<FObjectKey, int32>& RoadIndices,
		TArray<int32>& OutRoads);

	/**
	 * Baut eine aufgezeichnete Strasse in World nach - lokal, ohne Replikation und ohne Gebaeude an
	 * den Enden. bGrow: wie eine neue Strasse ausgelegt, sonst gleich ganz da. nullptr ohne RTS.
	 */
	REPLAYMODULE_API class AActor* SpawnReplayRoad(UWorld* World, const FReplayRoadShape& Shape, bool bGrow);

	/** Blendet die lebenden Strassen aus (oder wieder ein), solange ein Replay darueber laeuft. */
	REPLAYMODULE_API void SetLiveRoadsHidden(UWorld* World, bool bHidden);

	/**
	 * Hebt eine Pause der lebenden Welt auf, solange ein Replay darueber laeuft. Das Replay spielt in
	 * derselben Welt - eine Talentpause (ein Talentpunkt im verdeckten Spiel) oder die Startauswahl
	 * hielt es mit an, samt "Choose an attribute" auf dem Bild.
	 */
	REPLAYMODULE_API void KeepLiveWorldRunning(UWorld* World);

	/**
	 * Haengt an OutStats die Kartenwerte jeder aufgezeichneten Einheit an, deren Werte sich seit
	 * LastById geaendert haben (und traegt sie dort ein). Ohne RTS: nichts.
	 */
	REPLAYMODULE_API void GatherUnitStats(const UWorld* World, const TMap<FObjectKey, uint32>& ActorIds, float TimeSeconds,
		TMap<uint32, FReplayUnitStats>& LastById, TArray<FReplayUnitStats>& OutStats);

	/**
	 * Oeffnet die Einheitenkarte des Spiels fuer einen Stellvertreter - Kopf aus der Klasse, Werte
	 * aus der Aufnahme (Stats darf fehlen: aeltere Replays), 3D-Fenster aus den Meshes des
	 * Stellvertreters. False ohne RTS oder ohne Kartenklasse.
	 */
	REPLAYMODULE_API bool ShowProxyCard(UWorld* World, UClass* RecordedClass, const FReplayUnitStats* Stats, float HealthFraction, AActor* Proxy);

	/** Neue Werte fuer die offene Karte (Lebenspunkte aendern sich waehrend der Wiedergabe). */
	REPLAYMODULE_API void UpdateProxyCard(UWorld* World, const FReplayUnitStats* Stats, float HealthFraction);

	REPLAYMODULE_API void HideProxyCard(UWorld* World);

	/**
	 * Sagt dem Spielcontroller, dass ein Replay ueber der Partie laeuft: Linksklicks gehoeren dann
	 * dem Replay. Sonst oeffnete ein Klick die Karte einer vom Nebel verdeckten lebenden Feindeinheit.
	 */
	REPLAYMODULE_API void SetReplayViewing(UWorld* World, bool bViewing);

	/**
	 * Nimmt eine nachgebaute Strasse oder Pipeline wie im Spiel wieder auf (sie zieht sich zurueck und
	 * entfernt sich dann selbst). Ohne RTS oder fuer etwas anderes: gleich zerstoert.
	 */
	REPLAYMODULE_API void RetireReplayRoad(class AActor* Road);
}
