// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "Data/ReplayFrameData.h"
#include "ReplayModuleSettings.generated.h"

class UReplayWidget;
class UReplayLauncherWidget;
class APlayerController;

/**
 * Faction look of the replay UI: when the local player has a widget of HUDWidgetClass (its main HUD), the replay window and
 * browser take these materials instead of the defaults below - the replay shows the style of what was played.
 * Empty entries fall back to the defaults.
 */
USTRUCT(BlueprintType)
struct REPLAYMODULE_API FReplayHudStyle
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Styling")
	TSoftClassPtr<class UUserWidget> HUDWidgetClass;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Styling", meta = (AllowedClasses = "/Script/Engine.MaterialInterface"))
	TSoftObjectPtr<class UMaterialInterface> ButtonNormalMaterial;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Styling", meta = (AllowedClasses = "/Script/Engine.MaterialInterface"))
	TSoftObjectPtr<class UMaterialInterface> ButtonHoveredMaterial;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Styling", meta = (AllowedClasses = "/Script/Engine.MaterialInterface"))
	TSoftObjectPtr<class UMaterialInterface> ButtonPressedMaterial;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Styling", meta = (AllowedClasses = "/Script/Engine.MaterialInterface"))
	TSoftObjectPtr<class UMaterialInterface> BorderMaterial;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Styling", meta = (AllowedClasses = "/Script/Engine.MaterialInterface"))
	TSoftObjectPtr<class UMaterialInterface> FrameMaterial;
};

/**
 * Project Settings > Plugins > Replay Module.
 *
 * Everything a project normally wants to tune without touching Blueprints lives here; the recorder
 * reads these once when it starts, so a Blueprint may still override the interval per match through
 * UReplayRecorderSubsystem::SetRecordInterval.
 */
UCLASS(Config = Game, DefaultConfig, meta = (DisplayName = "Replay Module"))
class REPLAYMODULE_API UReplayModuleSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	UReplayModuleSettings();

	virtual FName GetCategoryName() const override;

	// --- Recording ---

	/** Start recording by itself as soon as the map bounds can be resolved. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording")
	bool bAutoRecord = true;

	/** Seconds between two recorded frames. One frame per second reads well and costs very little. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording", meta = (ClampMin = "0.05", ClampMax = "60.0", UIMin = "0.1", UIMax = "10.0"))
	float RecordIntervalSeconds = 1.0f;

	/** Hard ceiling on frames. At the default interval this is two hours of match. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording", meta = (ClampMin = "10", ClampMax = "100000"))
	int32 MaxFrames = 7200;

	/** Markers per frame. Anything beyond this is dropped so a mass battle cannot blow up memory. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording", meta = (ClampMin = "16", ClampMax = "16384"))
	int32 MaxDotsPerFrame = 1024;

	/**
	 * Also record full unit states, which is what the viewport replay plays back.
	 * Off means minimap-only recordings, as before - noticeably smaller, but no 3D playback.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording")
	bool bRecordActorStates = true;

	/** Upper bound per frame, mirroring MaxDotsPerFrame. A state is ~28 bytes. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording", meta = (EditCondition = "bRecordActorStates", ClampMin = "16", ClampMax = "16384"))
	int32 MaxActorStatesPerFrame = 2048;

	/** Also record projectiles in flight, so the replay shows the shots and not just the shooters. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording", meta = (EditCondition = "bRecordActorStates"))
	bool bRecordProjectiles = true;

	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording", meta = (EditCondition = "bRecordProjectiles", ClampMin = "16", ClampMax = "16384"))
	int32 MaxProjectilesPerFrame = 1024;

	/** Also record work areas - resource nodes, build sites and base markers. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording", meta = (EditCondition = "bRecordActorStates"))
	bool bRecordWorkAreas = true;

	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording", meta = (EditCondition = "bRecordWorkAreas", ClampMin = "16", ClampMax = "16384"))
	int32 MaxWorkAreasPerFrame = 1024;

	/**
	 * Bewegte Kulisse mitschneiden - Aktoren, die weder Einheit noch Bauplatz noch Geschoss sind,
	 * sich aber waehrend der Partie bewegen oder wachsen.
	 *
	 * Anlassfall ist die steigende Lava in Level_7_Volcano_L2: ohne diesen Kanal laeuft bei der
	 * Wiedergabe der LEBENDE Aktor auf seiner eigenen Uhr weiter und zeigt einen Lavastand, der zum
	 * gezeigten Moment nicht passt.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording")
	bool bRecordProps = true;

	/**
	 * Strassen und Pipelines der Logistik aufzeichnen und in der Wiedergabe nachbauen.
	 *
	 * Sie entstehen zur Laufzeit aus einem berechneten Verlauf - kein Stellvertreter aus der Klasse
	 * koennte sie zeigen, darum ein eigener Kanal (FReplayRoadShape).
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording")
	bool bRecordRoads = true;

	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording", meta = (EditCondition = "bRecordProps", ClampMin = "1", ClampMax = "4096"))
	int32 MaxPropsPerFrame = 256;

	/**
	 * Klassen, deren Aktoren als Kulisse aufgezeichnet werden. Unterklassen zaehlen mit.
	 *
	 * Bewusst als Konfiguration und nicht als Codeabhaengigkeit: das ReplayModule kennt damit keine
	 * einzige Projektklasse und bleibt in jedem Projekt einsetzbar. Eintragen in DefaultGame.ini
	 * unter [/Script/ReplayModule.ReplayModuleSettings].
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording", meta = (EditCondition = "bRecordProps", AllowedClasses = "/Script/Engine.Actor"))
	TArray<FSoftClassPath> RecordedPropClasses;

	/**
	 * Klassen, deren Aktoren waehrend der Wiedergabe nur AUSGEBLENDET werden - ohne sie
	 * aufzuzeichnen. Unterklassen zaehlen mit.
	 *
	 * Wofuer der Unterschied zu RecordedPropClasses: manches muss aus dem Bild, ist als
	 * Stellvertreter aber wertlos oder zu zahlreich, um es Bild fuer Bild mitzuschreiben. Der Fall,
	 * der dazu gefuehrt hat, sind die Creep-Flaechen der Xeno: sie sind AActor (kein Pawn, kein
	 * Bauplatz) und fielen deshalb durch das Kandidatenraster - ihre AreaDecalComponent malte
	 * waehrend der Wiedergabe munter weiter in die Runtime Virtual Texture, der Creep des laufenden
	 * Spiels lag also ueber dem Replay. Als Kulisse aufzeichnen waere der falsche Hebel gewesen:
	 * davon stehen hunderte im Level, und ein Stellvertreter ohne Decal zeigt ohnehin nichts.
	 *
	 * Bewusst als Konfiguration, aus demselben Grund wie RecordedPropClasses.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback", meta = (AllowedClasses = "/Script/Engine.Actor"))
	TArray<FSoftClassPath> PlaybackHiddenClasses;

	/**
	 * VFX und Klaenge mitschneiden und bei der Wiedergabe erneut ausloesen.
	 *
	 * Erfasst wird ueber die entstehenden Komponenten - alles, was ueber SpawnSystemAtLocation,
	 * SpawnSystemAttached, SpawnSoundAtLocation oder SpawnSoundAttached startet. NICHT erfasst wird
	 * UGameplayStatics::PlaySoundAtLocation und PlaySound2D: die erzeugen bewusst keine Komponente,
	 * sondern melden den Klang direkt am Audiogeraet an, und von aussen ist daran nichts zu sehen.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording")
	bool bRecordEffects = true;

	/**
	 * Abtastrate fuer Effekte, unabhaengig vom Bildtakt.
	 *
	 * Der Bildtakt liegt bei einer Sekunde; ein Einschlag dauert Bruchteile davon und waere darin
	 * unsichtbar. 10 Hz faengt alles ein, was laenger als 0,1 s lebt - also praktisch jeden Effekt.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording", meta = (EditCondition = "bRecordEffects", ClampMin = "1.0", ClampMax = "60.0"))
	float EffectPollHz = 10.f;

	/**
	 * Ab welcher Bewegung ein Dauereffekt einen Bahn-Stuetzpunkt bekommt, in Unreal-Einheiten.
	 *
	 * Null hiesse: jeder Effekt bekommt zehnmal je Sekunde einen Stuetzpunkt, auch der ortsfeste.
	 * Mit einer Schwelle kostet ein stehender Effekt gar nichts und ein fliegendes Geschoss genau
	 * so viele Punkte, wie seine Bahn braucht.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording", meta = (ClampMin = "1.0"))
	float EffectTrackMinDistance = 25.f;

	/**
	 * Takt fuer die BAHN der Effekte, in Hertz. Deutlich schneller als EffectPollHz.
	 *
	 * Die allgemeine Effektsuche laeuft ueber alle Objekte der Welt und ist deshalb teuer - sie
	 * bleibt bei EffectPollHz. Das Nachfuehren bekannter Effekte und das Auffinden der
	 * Geschossschweife kostet dagegen fast nichts, weil beides nur ueber wenige Eintraege geht.
	 * Ein Schweif lebt rund 0,1 s; mit zehn Abtastungen je Sekunde wird er genau einmal gesehen und
	 * bleibt in der Wiedergabe am Muendungspunkt stehen.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording", meta = (EditCondition = "bRecordEffects", ClampMin = "1.0", ClampMax = "120.0"))
	float EffectTrackPollHz = 60.f;

	/** Obergrenze der Stuetzpunkte je Effekt - gegen einen Effekt, der die ganze Partie umherwandert. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording", meta = (ClampMin = "0"))
	int32 MaxEffectTrackSamples = 900;

	/** Obergrenze fuer die ganze Aufnahme, damit eine lange Partie den Speicher nicht sprengt. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording", meta = (EditCondition = "bRecordEffects", ClampMin = "64", ClampMax = "200000"))
	int32 MaxEffectsPerRecording = 20000;

	/**
	 * Klaenge, die laenger als das hier dauern, werden NICHT aufgezeichnet. 0 schaltet die Schranke ab.
	 *
	 * Zusammen mit der Schleifenpruefung haelt das Musik und Umgebungsklang aus der Aufnahme heraus.
	 * Ohne sie startete die Wiedergabe die laufende Hintergrundmusik ein zweites Mal - man hoerte
	 * sie doppelt, weil die lebende ja weiterlaeuft. Ein Effekt ist ein Ereignis von Sekunden,
	 * kein Musikstueck.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording", meta = (EditCondition = "bRecordEffects", ClampMin = "0.0", ClampMax = "600.0"))
	float MaxRecordedSoundSeconds = 30.f;

	/**
	 * Laengste Zeit, die ein als EINZELSCHUSS aufgezeichneter Effekt in der Wiedergabe laufen darf.
	 *
	 * Gemeldet am 16.09.2026: Niagara-Effekte standen im Replay dauerhaft in der Luft, vermutlich
	 * vom Geschoss. Die Ursache liegt nicht in der Aufnahme, sondern in der Annahme, ein
	 * Einzelschuss beende sich selbst. bAutoDestroy raeumt eine Komponente erst auf, wenn das
	 * System FERTIG ist - ein SCHLEIFENDES System wird nie fertig. Im Spiel schaltet das Geschoss
	 * seinen Schweif beim Einschlag selbst ab; in der Wiedergabe gibt es kein Geschoss, das das
	 * taete.
	 *
	 * Diese Schranke greift deshalb NUR bei schleifenden Systemen - ein Effekt, der sich selbst
	 * beendet, ist lange vorher weg und erreicht sie nie. Hat die Aufnahme ein Ende gesehen
	 * (EndTimeSeconds), gilt dieses und nicht dieser Wert.
	 *
	 * 3 Sekunden: laenger als jeder Einschlag, kuerzer als alles, was als Dauereffekt durchgeht.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback", meta = (ClampMin = "0.1", ClampMax = "60.0"))
	float OneShotEffectMaxSeconds = 3.f;

	/**
	 * Ressourcenstand des aufzeichnenden Spielers je Bild mitschreiben.
	 *
	 * Erst damit kann das Replay den Stand von damals zeigen statt den, der gerade in der Anzeige
	 * steht.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording")
	bool bRecordPlayerResources = true;

	/**
	 * Den Versatz bewegter Instanzen mitschreiben (Tweens, Drohnenflug, Pulsieren).
	 *
	 * Ohne das steht im Replay alles starr, was nicht ueber Vertexanimation laeuft - die Baudrohne
	 * zum Beispiel. Aufgezeichnet wird nur, was von seiner Ruhelage abweicht; unbewegte Einheiten
	 * kosten nichts.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording")
	bool bRecordVisualOffsets = true;

	/**
	 * Wie schnell ein Stellvertreter in die aufgezeichnete Blickrichtung dreht (Interp-Geschwindigkeit).
	 *
	 * Zwischen zwei Bildern liegt eine Sekunde. Wer linear ueber dieses Fenster blendet, verteilt
	 * eine Drehung, die im Spiel in zwei Zehnteln fertig ist, auf die ganze Sekunde - genau das
	 * wurde als "die Einheiten drehen sich im Replay langsamer" gemeldet. Das Spiel dreht mit
	 * QInterpTo und Geschwindigkeit 10 (UnitRotateToTargetProcessor); derselbe Wert hier bildet das
	 * Verhalten nach, statt es zu glaetten. 0 schaltet zurueck auf die lineare Ueberblendung.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback", meta = (ClampMin = "0.0", ClampMax = "60.0"))
	float ProxyRotationInterpSpeed = 10.f;

	/** Effekte bei der Wiedergabe abspielen. Aus, wenn ein Replay bewusst still bleiben soll. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback")
	bool bPlayRecordedEffects = true;

	/**
	 * Lebende Einheiten, Gebaeude und Bauplaetze bei der Wiedergabe ENTFERNEN statt nur ausblenden.
	 *
	 * Ausblenden allein reicht nicht: die Einheiten laufen weiter, sammeln unsichtbar Ressourcen
	 * und bewegen sich - das Replay zeigt dann eine Vergangenheit vor einer Gegenwart, die sich
	 * hinter dem Vorhang weiterdreht.
	 *
	 * DREI FOLGEN, die man kennen muss, bevor man das anschaltet:
	 *   - Es ist nicht rueckgaengig zu machen. Nach dem Replay ist die Karte leer.
	 *   - Auf dem Server zaehlt die Siegbedingung lebende Gebaeude im Sekundentakt; das Entfernen
	 *     beendet die laufende Partie.
	 *   - In einer Mehrspielerpartie trifft das auf einem Listen-Server alle Mitspieler.
	 * Wer das nicht will, stellt hier aus und bekommt das alte Verhalten (nur ausblenden).
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback")
	bool bDestroyLiveActorsDuringPlayback = true;

	/**
	 * Den aufgezeichneten Ressourcenstand waehrend der Wiedergabe in die Anzeige schreiben.
	 *
	 * Schreibt in den Ressourcen-Spielstand, damit die vorhandene Anzeige des Spiels ihn ohne
	 * eigenes Widget zeigt. Zusammen mit dem Entfernen der lebenden Aktoren ist das unschaedlich -
	 * es gibt dann niemanden mehr, der den Stand noch braeuchte.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback")
	bool bShowRecordedResources = true;

	/**
	 * Den Kriegsnebel waehrend der Wiedergabe abschalten.
	 *
	 * Aufgezeichnet wird die ganze Karte - GatherUnitStates laeuft ueber JEDE Einheit, ohne Nebel-
	 * und ohne Teamfilter, weil ein Replay, in dem Einheiten auf- und zupoppen, unbrauchbar ist.
	 * Zu sehen war davon trotzdem nur die eigene Haelfte: der Nebel liegt als Post-Process ueber dem
	 * ganzen Bild und verdunkelt auch die Stellvertreter. Ein Replay soll aber zeigen, was passiert
	 * ist, und nicht, was man damals sehen durfte.
	 *
	 * Getroffen werden UPostProcessComponent-Komponenten auf Aktoren, deren Klassenname
	 * FogActorNameFilter enthaelt; der vorherige Zustand wird gemerkt und beim Schliessen
	 * wiederhergestellt.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback")
	bool bDisableFogDuringPlayback = true;

	/**
	 * Den Kriegsnebel in der Wiedergabe ANLASSEN und aus der Aufnahme speisen.
	 *
	 * Sticht bDisableFogDuringPlayback: ist das hier an, wird der Nebel nicht abgeschaltet.
	 *
	 * Ohne Speisung waere ein eingeschalteter Nebel unbrauchbar. Der lebende Nebel wird von
	 * UUnitSightProcessor aus den Mass-Entitaeten gefuettert; in der Wiedergabe gibt es keine
	 * Entitaeten, sondern Stellvertreter. Die Maske bekaeme also nie eine Aktualisierung und bliebe
	 * schwarz - die ganze Karte unter Nebel. Deshalb speist die Wiedergabe die Maske selbst aus den
	 * aufgezeichneten Einheitenpositionen.
	 *
	 * Dabei zaehlt JEDE Einheit als freundlich, egal welcher Fraktion. Ein Zuschauer soll die ganze
	 * Partie sehen und nicht die Sicht einer Seite; gleichzeitig soll unbeobachtetes Gelaende dunkel
	 * bleiben. Beides zusammen heisst: Nebel an, aber die Sicht ALLER Einheiten deckt ihn auf.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback")
	bool bDriveFogDuringPlayback = true;

	/**
	 * Sichtweite fuer aufgezeichnete Einheiten, deren Klasse keine hergibt.
	 *
	 * Der Regelfall ist, dass die Klasse selbst eine mitbringt (UMassActorBindingComponent::
	 * SightRadius auf dem Klassenstandard). Dieser Wert greift nur, wenn dort nichts steht.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback", meta = (EditCondition = "bDriveFogDuringPlayback", ClampMin = "100.0"))
	float ReplayFallbackSightRadius = 2000.f;

	/** Wie oft die Nebelmaske in der Wiedergabe neu gezeichnet wird, in Sekunden. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback", meta = (EditCondition = "bDriveFogDuringPlayback", ClampMin = "0.02"))
	float ReplayFogUpdateInterval = 0.1f;

	/**
	 * Namensbestandteil der Nebelaktoren.
	 *
	 * Ueber den Namen statt ueber die Klasse, damit dieses Modul weiter keine Projektklasse kennt -
	 * dieselbe Technik, mit der auch Bauplaetze und das Kartenmenue gefunden werden.
	 *
	 * Absichtlich nur "Fog" und nicht "FogActor": der Nebel kann als Blueprint mit eigenem Namen im
	 * Level liegen. Weiter gefasst schadet nichts, weil ausschliesslich Post-Process-Komponenten
	 * angefasst werden - ein AExponentialHeightFog hat keine und bleibt unberuehrt.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback", meta = (EditCondition = "bDisableFogDuringPlayback"))
	FString FogActorNameFilter = TEXT("Fog");

	/** Texture size the stored pixel radii are computed for. Playback rescales them. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording", meta = (ClampMin = "64", ClampMax = "2048"))
	int32 ReferenceTextureSize = 256;

	/** Record the camera footprint so the replay shows where the player was looking. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording")
	bool bRecordViewport = true;

	/**
	 * Wieviel die MINIMAP des Replays zeigt.
	 *
	 * Steht auf RevealAll: ein Replay soll zeigen, was passiert ist, nicht was man damals sehen
	 * durfte. Mit AsSeen fehlt jede gegnerische Einheit, die im Nebel stand - auf der Minimap,
	 * waehrend das 3D-Replay sie sehr wohl zeigt, denn GatherUnitStates filtert nie. Die beiden
	 * Haelften desselben Replays widersprachen sich also.
	 *
	 * Auf AsSeen zurueckstellen, wenn ein Replay bewusst die Sicht des Spielers nachstellen soll.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording")
	EReplayVisibilityMode VisibilityMode = EReplayVisibilityMode::RevealAll;

	/** How long the recorder keeps looking for map bounds before it gives up on this match. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording", meta = (ClampMin = "1.0", ClampMax = "600.0"))
	float BootstrapTimeoutSeconds = 60.f;

	/** Interval of the retry/bootstrap timer while the recorder waits for a minimap to appear. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording", meta = (ClampMin = "0.1", ClampMax = "10.0"))
	float BootstrapRetryInterval = 1.0f;

	// --- Game end ---

	/**
	 * Watch for the end of the match by ourselves. With RTSUnitTemplate installed this notices the
	 * win/lose screen; without it, call UReplayFunctionLibrary::NotifyGameEnded from Blueprint.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Game End")
	bool bDetectGameEnd = true;

	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Game End", meta = (EditCondition = "bDetectGameEnd", ClampMin = "0.1", ClampMax = "5.0"))
	float GameEndPollInterval = 0.5f;

	/** Put the small "Replay" button on screen once the match is over. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Game End")
	bool bShowLauncherOnGameEnd = true;

	/** Z order of that button. Above the win/lose screen on purpose. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Game End")
	int32 LauncherZOrder = 500;

	/** Z order of the replay window itself. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Game End")
	int32 ReplayZOrder = 510;

	// --- Widgets ---

	/** Blueprint subclass used for the replay window. Empty falls back to the C++ layout. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Widgets", meta = (MetaClass = "/Script/ReplayModule.ReplayWidget"))
	TSoftClassPtr<UReplayWidget> ReplayWidgetClass;

	/** Blueprint subclass used for the end-of-match button. Empty falls back to the C++ layout. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Widgets", meta = (MetaClass = "/Script/ReplayModule.ReplayLauncherWidget"))
	TSoftClassPtr<UReplayLauncherWidget> LauncherWidgetClass;

	/** Blueprint subclass used for the replay list. Empty falls back to the C++ layout. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Widgets", meta = (MetaClass = "/Script/ReplayModule.ReplayBrowserWidget"))
	TSoftClassPtr<class UReplayBrowserWidget> BrowserWidgetClass;

	// --- Styling ---
	//
	// Set from the project, not from the plugin. The widget assets ship with this module and go out
	// to other projects, so they must not reference project materials - those assets do not exist
	// there and the reference would come up as a broken redirector. A soft path in DefaultGame.ini
	// keeps the plugin self-contained while every project still gets its own look.

	/**
	 * Drawn as the window frame and background. Takes precedence over BackdropMaterial and
	 * BackdropColor on the widget - it is the one meant to carry the project's panel style.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Styling", meta = (AllowedClasses = "/Script/Engine.MaterialInterface"))
	TSoftObjectPtr<class UMaterialInterface> BorderMaterial;

	/** Ring or bezel drawn over the minimap. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Styling", meta = (AllowedClasses = "/Script/Engine.MaterialInterface"))
	TSoftObjectPtr<class UMaterialInterface> FrameMaterial;

	/**
	 * Replaces the replay window's own map material, e.g. the project's round in-game minimap material. It must take
	 * the same texture parameters (MinimapTexture = markers, TopographyTexture = terrain). Empty = the widget's own.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Styling", meta = (AllowedClasses = "/Script/Engine.MaterialInterface"))
	TSoftObjectPtr<class UMaterialInterface> MinimapMaterial;

	/**
	 * Round minimap like the in-game one: the map box gets no panel behind it (only the FrameMaterial ring - otherwise
	 * the square panel and the ring made a double frame), the project/faction FrameMaterial wins over the widget's own,
	 * and clicks outside the circle are ignored.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Styling")
	bool bRoundMinimap = false;

	/** Turn the minimap with the camera like the in-game minimap, so what is "up" on the map is what the camera looks at. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Styling")
	bool bRotateMinimapWithCamera = false;

	/** Backdrop behind the whole window. Only used when no BorderMaterial is set. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Styling", meta = (AllowedClasses = "/Script/Engine.MaterialInterface"))
	TSoftObjectPtr<class UMaterialInterface> BackdropMaterial;

	/**
	 * Knopfmaterialien fuer den Replay-Browser (Zeilen und "Close").
	 *
	 * Weiche Verweise und leer als Vorgabe: das Plugin soll ohne Projektinhalte laufen. Bleiben sie
	 * leer, zeichnet Slate den Standardknopf. Das Projekt traegt hier seine eigenen ein - in
	 * AstraHelix die MI_SciFi_Btn_*-Instanzen.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Styling", meta = (AllowedClasses = "/Script/Engine.MaterialInterface"))
	TSoftObjectPtr<class UMaterialInterface> ButtonNormalMaterial;

	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Styling", meta = (AllowedClasses = "/Script/Engine.MaterialInterface"))
	TSoftObjectPtr<class UMaterialInterface> ButtonHoveredMaterial;

	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Styling", meta = (AllowedClasses = "/Script/Engine.MaterialInterface"))
	TSoftObjectPtr<class UMaterialInterface> ButtonPressedMaterial;

	/** Faction looks by HUD class (see FReplayHudStyle). First match wins; no match = the defaults above. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Styling")
	TArray<FReplayHudStyle> HudStyles;

	/** The material the replay UI uses for this player: the matching HudStyles entry, else the default. Loaded. */
	enum class EReplayUIMaterial : uint8 { ButtonNormal, ButtonHovered, ButtonPressed, Border, Frame };
	class UMaterialInterface* ResolveUIMaterial(const APlayerController* PC, EReplayUIMaterial Which) const;

	/** Schrift fuer Titel und Zeilen. Leer = Slate-Standardschrift. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Styling", meta = (AllowedClasses = "/Script/Engine.Font"))
	TSoftObjectPtr<class UFont> UIFont;

	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Styling")
	int32 TitleFontSize = 28;

	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Styling")
	int32 RowFontSize = 18;

	/** Ueberschrift des Browsers. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Styling")
	FLinearColor TitleColor = FLinearColor(0.209f, 0.644f, 0.694f, 1.f);

	/** Zeilentext und Knopfbeschriftungen. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Styling")
	FLinearColor RowTextColor = FLinearColor(0.82f, 0.89f, 0.96f, 1.f);

	// --- Playback ---

	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback", meta = (ClampMin = "0.1", ClampMax = "100.0"))
	float DefaultPlaybackSpeed = 4.f;

	/** Speeds the widget's speed button cycles through. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback")
	TArray<float> PlaybackSpeedSteps;

	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback")
	bool bLoopPlayback = true;

	/**
	 * Upper bound for the viewport playback. Past roughly this the proxies jump between recorded
	 * frames instead of gliding, because the recording interval and not the frame rate becomes the
	 * limiting factor.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback", meta = (ClampMin = "1.0", ClampMax = "20.0"))
	float MaxPlaybackSpeed = 6.f;

	/** Play the recording in the viewport with unit proxies, not just on the minimap. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback")
	bool bEnableViewportPlayback = true;

	/**
	 * When the server opens a replay, take every connected client along: the recording is sent over
	 * and their windows open on the same moment. Without this the host watches alone while the
	 * clients keep playing the live match.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback")
	bool bShareReplayWithClients = true;

	/** Let the viewer click units during playback. Selection only - no orders are ever issued. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback", meta = (EditCondition = "bEnableViewportPlayback"))
	bool bAllowUnitSelection = true;

	/**
	 * Wo die Minimap waehrend der Wiedergabe sitzt. (1,1) ist unten rechts, (0,1) unten links.
	 *
	 * Die Bedienleiste sitzt unten mittig und hat einen eigenen Rahmen, kommt der Karte also in
	 * keiner der beiden Ecken in die Quere.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback", meta = (EditCondition = "bEnableViewportPlayback"))
	FVector2D MinimapAnchor = FVector2D(1.f, 1.f);

	/** Minimap edge length during viewport playback, in pixels. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback", meta = (EditCondition = "bEnableViewportPlayback", ClampMin = "64.0", ClampMax = "1024.0"))
	float MinimapOverlaySize = 220.f;

	/**
	 * Massstab des ganzen Replayfensters waehrend der Wiedergabe.
	 *
	 * Wirkt auf ALLES - Karte, Knoepfe, Schrift -, weil eine allein verkleinerte Karte neben
	 * unveraendert grossen Knoepfen nur schief aussieht. Ueber die Renderskalierung, damit die
	 * Schrift mitwaechst statt umzubrechen.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback", meta = (EditCondition = "bEnableViewportPlayback", ClampMin = "0.3", ClampMax = "2.0"))
	float ReplayUIScale = 0.8f;

	/**
	 * Ein Klick auf die Minimap setzt die Kamera an die getroffene Weltposition.
	 *
	 * Ohne das ist ein 3D-Replay auf einer grossen Karte kaum zu bedienen: man sieht auf der
	 * Minimap, wo etwas passiert, und muss dann von Hand hinfahren.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback", meta = (EditCondition = "bEnableViewportPlayback"))
	bool bMinimapClickJumpsCamera = true;

	/**
	 * Wo die Bedienleiste sitzt, wenn sie einen eigenen Rahmen hat. (0.5, 1) ist unten mittig.
	 *
	 * Karte und Bedienung steckten frueher in EINEM Kasten in der Ecke. Getrennt ist die Karte dort,
	 * wo eine Minimap hingehoert, und die Bedienung dort, wo man sie sucht.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback", meta = (EditCondition = "bEnableViewportPlayback"))
	FVector2D ControlBarAnchor = FVector2D(0.5f, 1.f);

	/** Abstand der Bedienleiste zum unteren Bildrand, in Pixeln. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback", meta = (EditCondition = "bEnableViewportPlayback", ClampMin = "0.0", ClampMax = "400.0"))
	float ControlBarBottomMargin = 24.f;

	/** Abstand der Minimap zur unteren rechten Ecke, in Pixeln. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback", meta = (EditCondition = "bEnableViewportPlayback", ClampMin = "0.0", ClampMax = "400.0"))
	float MinimapCornerMargin = 12.f;

	/**
	 * Punkte auf der Minimap nach TEAM einfaerben statt nach Freund/Feind.
	 *
	 * Die Vorgabefarben unterscheiden nur eigene, verbuendete und feindliche Einheiten - in einer
	 * Partie mit drei Gegnern sind die alle gleich rot. Die Farben stehen in FReplayStyle::TeamPalette.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Recording")
	bool bColorDotsByTeam = true;

	/**
	 * Skalarparameter, ueber den ein Bauplatz sein Gebaeude materialisiert.
	 *
	 * Muss zum Materialparameter des Projekts passen; leer schaltet die Nachbildung ab. Der Wert
	 * selbst wird je Bild aufgezeichnet, nur der Name steht hier.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback")
	FName WorkAreaProgressParameter = FName(TEXT("Materialize Amount"));

	/**
	 * Beim Abspielen eines gespeicherten Replays auf dessen Originalkarte wechseln.
	 *
	 * Ohne das laeuft ein aus dem Menue geladenes Replay auf der Menuekarte: die Stellvertreter
	 * stehen an ihren aufgezeichneten Weltkoordinaten, also irgendwo im Nichts, und zu sehen ist
	 * nur das 2D-Fenster. Die Aufnahme traegt ihren Kartenpfad mit sich (MapPackagePath), und das
	 * Speicher-Subsystem ueberlebt den Kartenwechsel - die Wiedergabe startet danach von selbst.
	 *
	 * Die geladene Karte startet dabei ihre eigene Partie; die raeumt der Replaystart mit weg
	 * (siehe bDestroyLiveActorsDuringPlayback).
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback")
	bool bTravelToRecordedMapOnLoad = true;

	/**
	 * Karte, auf die das Schliessen des Replays zurueckfuehrt.
	 *
	 * Leer gelassen bleibt alles wie bisher: das Fenster geht zu und man steht wieder dort, wo
	 * man war. Ist eine Karte eingetragen, wird sie nach dem Schliessen geladen - gedacht fuer
	 * den Rueckweg ins Menue oder ins Sonnensystem, weil die aufgezeichnete Karte nach dem
	 * Replay kein sinnvoller Aufenthaltsort ist.
	 */
	UPROPERTY(config, EditAnywhere, Category = "Playback")
	TSoftObjectPtr<UWorld> MapAfterClose;

	/**
	 * Wartezeit nach dem Kartenwechsel, bevor die Wiedergabe startet.
	 *
	 * Sofort ginge schief: Spielercontroller, Kamera und Spielmodus entstehen erst im Laufe der
	 * ersten Bilder, und ein Replay ohne Spielercontroller oeffnet kein Fenster.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback", meta = (ClampMin = "0.0", ClampMax = "30.0"))
	float AutoPlayAfterTravelDelay = 2.f;

	/** Resolution the replay picture is rendered at. Independent of the recorded reference size. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Playback", meta = (ClampMin = "64", ClampMax = "2048"))
	int32 PlaybackTextureSize = 512;

	// --- Persistence ---

	/** Write the finished recording to a save game slot when the match ends. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Persistence")
	bool bAutoSaveOnGameEnd = false;

	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Persistence", meta = (EditCondition = "bAutoSaveOnGameEnd"))
	FString AutoSaveSlotName = TEXT("LastReplay");

	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Persistence", meta = (EditCondition = "bAutoSaveOnGameEnd"))
	int32 AutoSaveUserIndex = 0;
};
