// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "ReplayFrameData.generated.h"

/**
 * Slot a recorded dot takes in FReplayStyle::Palette.
 *
 * The renderer only ever reads FReplayDot::ColorIndex, so a project is free to append its own
 * entries behind Custom - the enum just names the slots the built-in RTS integration fills.
 */
UENUM(BlueprintType)
enum class EReplayMarkerCategory : uint8
{
	FriendlyUnit		UMETA(DisplayName = "Friendly Unit"),
	AlliedUnit			UMETA(DisplayName = "Allied Unit"),
	EnemyUnit			UMETA(DisplayName = "Enemy Unit"),
	FriendlyBuilding	UMETA(DisplayName = "Friendly Building"),
	AlliedBuilding		UMETA(DisplayName = "Allied Building"),
	EnemyBuilding		UMETA(DisplayName = "Enemy Building"),
	NeutralUnit			UMETA(DisplayName = "Neutral Unit"),
	EffectArea			UMETA(DisplayName = "Effect Area"),
	PointOfInterest		UMETA(DisplayName = "Point Of Interest"),
	Custom				UMETA(DisplayName = "Custom"),

	Count				UMETA(Hidden)
};

/** Which units end up in a frame. */
UENUM(BlueprintType)
enum class EReplayVisibilityMode : uint8
{
	/** Only what the recording player could actually see (fog rules apply). Matches the live minimap. */
	AsSeen				UMETA(DisplayName = "As Seen (fog of war)"),

	/** Everything the recording machine knows about. Useful for a host-side "director" replay. */
	RevealAll			UMETA(DisplayName = "Reveal All")
};

/**
 * One marker in one frame - deliberately 8 bytes so a long match stays in the low megabytes.
 *
 * X/Y are the position normalized across the recording's world bounds; the two radii are pixel
 * radii valid at FReplayRecording::ReferenceTextureSize and are rescaled at render time.
 */
USTRUCT()
struct REPLAYMODULE_API FReplayDot
{
	GENERATED_BODY()

	UPROPERTY()
	uint16 X = 0;

	UPROPERTY()
	uint16 Y = 0;

	/** Radius of the drawn dot. */
	UPROPERTY()
	uint8 PixelRadius = 1;

	/** Radius this marker clears the fog with. 0 = the marker does not reveal anything. */
	UPROPERTY()
	uint8 SightPixelRadius = 0;

	/** Index into FReplayStyle::Palette. */
	UPROPERTY()
	uint8 ColorIndex = 0;

	/** Reserved for per-dot flags so the struct keeps its 8 byte alignment. */
	UPROPERTY()
	uint8 Flags = 0;

	FReplayDot() = default;
};

/** The player's camera footprint at the time of a frame, normalized to the map bounds. */
USTRUCT()
struct REPLAYMODULE_API FReplayViewportQuad
{
	GENERATED_BODY()

	/** Four corners in 0..1 map space, in order TL, TR, BR, BL. Empty when bValid is false. */
	UPROPERTY()
	TArray<FVector2f> Corners;

	UPROPERTY()
	bool bValid = false;
};

/**
 * One actor in one frame - the 3D counterpart to FReplayDot.
 *
 * FReplayDot carries a position and a colour and nothing else, which is all a minimap needs but
 * far too little to rebuild a scene: no identity (so a dot cannot be followed across frames), no
 * orientation, no height, no idea what was standing there. This struct adds exactly what a viewport
 * playback has to have, and stays small enough that a long match still fits in memory.
 *
 * Kept as a separate array next to Dots rather than replacing them - the minimap replay keeps
 * reading Dots and is unaffected by anything here.
 */
USTRUCT()
struct REPLAYMODULE_API FReplayActorState
{
	GENERATED_BODY()

	/** Stable across frames, so a unit can be matched to its proxy and followed. */
	UPROPERTY()
	uint32 ActorId = 0;

	/** Index into FReplayRecording::ClassTable. */
	UPROPERTY()
	uint16 ClassIndex = 0;

	/** World position. Full precision - quantizing this is what makes replays look jittery. */
	UPROPERTY()
	FVector3f Location = FVector3f::ZeroVector;

	/** Yaw only; RTS units do not meaningfully pitch or roll. Degrees * 100, so 0.01 deg resolution. */
	UPROPERTY()
	int16 YawCentiDegrees = 0;

	/** The unit's logical state at that moment, cast from UnitData::EState. */
	UPROPERTY()
	uint8 StateIndex = 0;

	/**
	 * What the animation blueprint was actually showing - which is NOT the same as StateIndex.
	 *
	 * The live anim instance starts from the unit state but then corrects it: a unit whose state
	 * says Run/Chase/Patrol while it is standing still gets reported as Idle, so it does not run on
	 * the spot. Replaying StateIndex therefore produces running units standing still - exactly the
	 * mismatch this field exists to avoid.
	 */
	UPROPERTY()
	uint8 AnimStateIndex = 0;

	/**
	 * Movement speed the anim blueprint saw, in tenths of a unit per second.
	 *
	 * Blend spaces for walking and running are driven by this, not by the state: a unit can sit in
	 * Run with a speed of zero and the blend space will still show it standing. Without this the
	 * proxies looked frozen even though their states were correct.
	 */
	UPROPERTY()
	uint16 SpeedDeciUnits = 0;

	/**
	 * The anim blueprint's two blend inputs.
	 *
	 * Full floats, not quantized bytes. They were int8 over -1..1 on the assumption that a blend
	 * point is a normalized value; measured against the live game they run up to 75, so every value
	 * above 1.27 was being clipped and the blend space never left its resting corner.
	 */
	UPROPERTY()
	float BlendPoint1 = 0.f;

	UPROPERTY()
	float BlendPoint2 = 0.f;

	/**
	 * Play rate and position of the continuous animation - what drives sustained fire on ranged
	 * units. The anim instance takes both from the Mass fragment; without them a ranged unit holds
	 * its idle pose while shooting.
	 */
	UPROPERTY()
	float ContinuousPlayRate = 1.f;

	UPROPERTY()
	float ContinuousAnimationPosition = 0.f;

	/** 0..255 mapped over 0..100 % so the health bar can be reproduced. */
	UPROPERTY()
	uint8 HealthPercent = 255;

	UPROPERTY()
	int8 TeamId = -1;

	/**
	 * Bit 0: is a building. Bit 1: was selectable by the recording player.
	 * Bit 2: war beim Aufzeichnen VERSTECKT (eingeladen, getarnt, Aktor versteckt) - der
	 *        Stellvertreter blendet dann alles aus, Meshes wie Niagara. Bewusst OHNE Nebel des
	 *        Krieges, sonst verschwaende im Replay die halbe gegnerische Armee.
	 * Rest reserved.
	 */
	UPROPERTY()
	uint8 Flags = 0;

	/**
	 * Die getragene Ressource (Arbeiter, Logistiker): 0 = nichts, sonst Index + 1 in
	 * FReplayRecording::CarryVisuals. Im Spiel eine Instanz in einer gepoolten ISM des
	 * UResourceVisualManager - der Stellvertreter kennt die nicht und fehlte deshalb ganz.
	 */
	UPROPERTY()
	uint8 CarryIndex = 0;

	FReplayActorState() = default;

	float GetYawDegrees() const { return static_cast<float>(YawCentiDegrees) * 0.01f; }
	float GetBlendPoint1() const { return BlendPoint1; }
	float GetBlendPoint2() const { return BlendPoint2; }
	void SetBlendPoints(float B1, float B2);
	float GetSpeed() const { return static_cast<float>(SpeedDeciUnits) * 0.1f; }
	void SetSpeed(float Speed);
	void SetYawDegrees(float Yaw);

	bool IsBuilding() const { return (Flags & 0x1) != 0; }

	/** War die Einheit in diesem Bild versteckt? Siehe Bit 2 oben. */
	bool IsHidden() const { return (Flags & 0x4) != 0; }
};

/**
 * One projectile in flight, in one frame.
 *
 * Separate from FReplayActorState because projectiles are a different kind of thing to replay:
 * they have no health, no team-coloured selection, no animation - but they do need pitch, which
 * units do not, since a shot arcs and a unit does not.
 */
USTRUCT()
struct REPLAYMODULE_API FReplayProjectileState
{
	GENERATED_BODY()

	/** Stable across frames so a shot can be interpolated along its path instead of blinking. */
	UPROPERTY()
	uint32 ProjectileId = 0;

	/** Index into FReplayRecording::ClassTable, shared with the unit states. */
	UPROPERTY()
	uint16 ClassIndex = 0;

	UPROPERTY()
	FVector3f Location = FVector3f::ZeroVector;

	UPROPERTY()
	int16 YawCentiDegrees = 0;

	UPROPERTY()
	int16 PitchCentiDegrees = 0;

	/** Per-shot scale (the shooter's ProjectileScale). Recordings from before this field read 1. */
	UPROPERTY()
	float Scale = 1.f;

	FReplayProjectileState() = default;

	float GetYawDegrees() const { return static_cast<float>(YawCentiDegrees) * 0.01f; }
	float GetPitchDegrees() const { return static_cast<float>(PitchCentiDegrees) * 0.01f; }
	void SetRotation(float Yaw, float Pitch);
};

/**
 * One work area in one frame - resource nodes, build sites, base markers.
 *
 * Separate from FReplayActorState because a work area is not a unit: it has no team colour, no
 * animation and no health, but it does have a scale that changes over the match. Resource nodes
 * shrink as they are mined (AWorkArea::ShrinkResource), so replaying them at their original size
 * would show a full deposit where the match had a nearly exhausted one.
 */
USTRUCT()
struct REPLAYMODULE_API FReplayWorkAreaState
{
	GENERATED_BODY()

	UPROPERTY()
	uint32 AreaId = 0;

	/** Index into FReplayRecording::ClassTable, shared with units and projectiles. */
	UPROPERTY()
	uint16 ClassIndex = 0;

	UPROPERTY()
	FVector3f Location = FVector3f::ZeroVector;

	UPROPERTY()
	int16 YawCentiDegrees = 0;

	/** Uniform scale in percent of 1.0, so a mined-down node keeps its reduced size. */
	UPROPERTY()
	uint8 ScalePercent = 100;

	/** WorkAreaData::WorkAreaType, kept for tooling and future colouring. */
	UPROPERTY()
	uint8 AreaType = 0;

	/**
	 * Baufortschritt 0..255, so wie ihn das dynamische Material des Bauplatzes zeigt.
	 *
	 * Ein Bauplatz materialisiert sein Gebaeude ueber einen Materialparameter, nicht ueber Meshes.
	 * Der Stellvertreter uebernahm bisher nur das Ausgangsmaterial, also stand im Replay jeder
	 * Bauplatz auf demselben Stand - meistens auf null.
	 */
	UPROPERTY()
	uint8 BuildProgress = 0;

	/**
	 * Bit 0: die dynamische Materialinstanz war zu diesem Zeitpunkt AKTIV.
	 *
	 * Ohne diese Unterscheidung waere BuildProgress = 0 zweideutig: es hiesse sowohl "der Bau hat
	 * gerade erst begonnen" als auch "hier wird gar nicht gebaut". Der Unterschied ist gross - das
	 * Spiel legt die Materialinstanz erst beim Baubeginn an (AWorkArea::EnableMID) und setzt
	 * "Materialize Amount" dabei auf 0, also auf NICHT materialisiert. Wer diesen Wert einem
	 * Rohstoffvorkommen aufzwingt, laesst es verschwinden.
	 */
	UPROPERTY()
	uint8 Flags = 0;

	static constexpr uint8 FlagMIDAktiv = 1 << 0;

	FReplayWorkAreaState() = default;

	bool IsMIDAktiv() const { return (Flags & FlagMIDAktiv) != 0; }
	void SetMIDAktiv(bool bAktiv)
	{
		Flags = bAktiv ? (Flags | FlagMIDAktiv) : (Flags & ~FlagMIDAktiv);
	}

	float GetYawDegrees() const { return static_cast<float>(YawCentiDegrees) * 0.01f; }
	float GetScale() const { return static_cast<float>(ScalePercent) * 0.01f; }
	float GetBuildProgress() const { return static_cast<float>(BuildProgress) / 255.f; }
	void SetBuildProgress(float Value)
	{
		BuildProgress = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Value * 255.f), 0, 255));
	}
	void SetYawDegrees(float Yaw);
	void SetScale(float Scale);
};

/**
 * One world prop in one frame - Kulisse, die sich waehrend der Partie bewegt oder waechst.
 *
 * Gedacht fuer Aktoren, die weder Einheit noch Bauplatz noch Geschoss sind und die das Replay
 * trotzdem zeigen muss: die steigende Lava in Level_7_Volcano_L2 ist der Anlassfall. Ohne diesen
 * Kanal laeuft bei der Wiedergabe der LEBENDE Aktor weiter - auf seiner eigenen Uhr, die mit der
 * Aufnahme nichts zu tun hat. Das Replay zeigte dann einen Lavastand, der zum gezeigten Moment
 * nicht passt.
 *
 * Welche Klassen aufgezeichnet werden, steht in UReplayModuleSettings::RecordedPropClasses. Das
 * Modul kennt die Klassen also nur ueber die Konfiguration und bleibt frei von Projektabhaengigkeiten.
 *
 * Anders als FReplayWorkAreaState mit NICHT-uniformer Skalierung: eine Lavaflaeche ist eine breite
 * duenne Ebene, deren Achsen sich unabhaengig aendern koennen.
 */
USTRUCT()
struct REPLAYMODULE_API FReplayPropState
{
	GENERATED_BODY()

	/** Stabil ueber die Frames, damit der Stellvertreter mitwandert statt neu zu entstehen. */
	UPROPERTY()
	uint32 PropId = 0;

	/** Index in FReplayRecording::ClassTable, geteilt mit Einheiten, Geschossen und Bauplaetzen. */
	UPROPERTY()
	uint16 ClassIndex = 0;

	/** Volle Genauigkeit - die Lava steigt in Zentimetern je Sekunde, Quantisierung wuerde stufen. */
	UPROPERTY()
	FVector3f Location = FVector3f::ZeroVector;

	UPROPERTY()
	int16 YawCentiDegrees = 0;

	UPROPERTY()
	FVector3f Scale = FVector3f::OneVector;

	/**
	 * Skalierung der GEZEICHNETEN Instanz, falls die Kulisse ueber eine ISM zeichnet.
	 *
	 * Die Aktorskalierung allein reicht nicht. Die Energiewand steht mit Skalierung 1 zwischen ihren
	 * beiden Tuermen; ihre Laenge steckt in der Instanz INNERHALB der ISM - dort faehrt sie beim
	 * Aufbau ueber die Y-Achse auf den Abstand der Tuerme hoch. Aufgezeichnet wurde bisher nur die
	 * Aktorskalierung, also stand die Wand im Replay in ihrer nativen Laenge da und reichte nicht
	 * von Turm zu Turm.
	 *
	 * Ein Wert je Kulissenstueck, nicht je Komponente: die drei Teile einer Wand (zwei Stangen und
	 * das Schild) tragen bauartbedingt dieselbe Streckung. Kulisse ohne ISM - die steigende Lava -
	 * behaelt Eins und bleibt unberuehrt.
	 */
	UPROPERTY()
	FVector3f InstanceScale = FVector3f::OneVector;

	/**
	 * Radius der Flaechen-Decals dieses Kulissenstuecks in Unreal-Einheiten, 0 = keine.
	 *
	 * Der Creep der Xeno ist kein Mesh: eine UAreaDecalComponent schreibt ihn in eine Runtime
	 * Virtual Texture, und ihr Radius waechst waehrend der Partie. Aktorskalierung und
	 * Instanzskalierung tragen davon nichts - ohne diesen Wert stuenden alle Creep-Flaechen der
	 * Wiedergabe auf ihrem Startradius.
	 *
	 * Ein Wert je Kulissenstueck, nicht je Komponente: eine Flaeche hat genau ein Decal.
	 */
	UPROPERTY()
	float DecalRadius = 0.f;

	FReplayPropState() = default;

	float GetYawDegrees() const { return static_cast<float>(YawCentiDegrees) * 0.01f; }
	void SetYawDegrees(float Yaw);
};

/** Art eines aufgezeichneten Effekts. */
UENUM()
enum class EReplayEffectKind : uint8
{
	Niagara,
	Sound
};

/**
 * Ein Stuetzpunkt der Bahn eines bewegten Effekts.
 *
 * Aufgezeichnet wird NICHT in festem Takt, sondern nur, wenn sich der Effekt seit dem letzten
 * Stuetzpunkt sichtbar bewegt hat. Ein ortsfester Effekt - der Normalfall - bekommt damit gar
 * keine Bahn und kostet nichts.
 */
USTRUCT()
struct REPLAYMODULE_API FReplayEffectSample
{
	GENERATED_BODY()

	UPROPERTY()
	float TimeSeconds = 0.f;

	UPROPERTY()
	FVector3f Location = FVector3f::ZeroVector;
};

/**
 * Ein Effekt, der im Spiel gestartet wurde - VFX oder Klang.
 *
 * Als flache Ereignisliste ueber die ganze Aufnahme statt je Bild: ein Effekt ist ein ZEITPUNKT,
 * kein Zustand. Er in ein Bild zu legen wuerde ihn beim Spulen entweder verschlucken oder doppelt
 * ausloesen, je nachdem wie die Bildgrenze faellt.
 *
 * Aufgezeichnet wird ueber einen eigenen, schnellen Abtaster (UReplayModuleSettings::EffectPollHz),
 * nicht im Bildtakt: der liegt bei einer Sekunde, und ein Einschlag dauert Bruchteile davon.
 */
USTRUCT()
struct REPLAYMODULE_API FReplayEffectEvent
{
	GENERATED_BODY()

	/** Sekunden seit Aufnahmebeginn, dieselbe Zeitachse wie FReplayFrame::TimeSeconds. */
	UPROPERTY()
	float TimeSeconds = 0.f;

	/** Index in FReplayRecording::EffectAssetTable. */
	UPROPERTY()
	uint16 AssetIndex = 0;

	UPROPERTY()
	FVector3f Location = FVector3f::ZeroVector;

	UPROPERTY()
	int16 YawCentiDegrees = 0;

	/** Niagara: gleichmaessige Skalierung. Sound: Lautstaerke. */
	UPROPERTY()
	float Scale = 1.f;

	UPROPERTY()
	EReplayEffectKind Kind = EReplayEffectKind::Niagara;

	/**
	 * Sekunde, in der der Effekt im Spiel verschwand. Negativ heisst "kein Ende aufgezeichnet",
	 * also entweder ein Einzelschuss oder ein Dauereffekt, der bis zum Aufnahmeende brannte.
	 *
	 * Ohne dieses Feld war ein Effekt ein reiner ZEITPUNKT. Fuer einen Einschlag stimmt das, fuer
	 * ein brennendes Gebaeude nicht: die Schleife lief in der Wiedergabe ewig weiter, auch wenn das
	 * Feuer im Spiel laengst geloescht war.
	 */
	UPROPERTY()
	float EndTimeSeconds = -1.f;

	/**
	 * Dauereffekt statt Einzelschuss - die Komponente hat mindestens einen weiteren Abtastschritt
	 * ueberlebt.
	 *
	 * Das ist die einzige Unterscheidung, die OHNE Projektwissen auskommt: eine Explosion ist nach
	 * Bruchteilen einer Sekunde durch, ein Brand nicht. Nur Dauereffekte werden bei der Wiedergabe
	 * festgehalten und beim Spulen wieder eingesammelt; Einzelschuesse bleiben Feuer-und-vergiss.
	 */
	UPROPERTY()
	bool bPersistent = false;

	/**
	 * Die Bahn eines BEWEGTEN Effekts, leer bei ortsfesten.
	 *
	 * `Location` allein ist der Ort zum Zeitpunkt des Entstehens. Fuer einen Einschlag genuegt das,
	 * fuer den Schweif eines fliegenden Geschosses nicht: der stand in der Wiedergabe still, waehrend
	 * das Geschoss weiterflog. Dasselbe beim Effekt eines Wegpunkts, der im Spiel versetzt wurde.
	 *
	 * Stuetzpunkte entstehen nur bei sichtbarer Bewegung (siehe
	 * UReplayModuleSettings::EffectTrackMinDistance), die Wiedergabe blendet dazwischen linear.
	 */
	UPROPERTY()
	TArray<FReplayEffectSample> Track;

	FReplayEffectEvent() = default;

	float GetYawDegrees() const { return static_cast<float>(YawCentiDegrees) * 0.01f; }
	void SetYawDegrees(float Yaw);

	/**
	 * Der Ort dieses Effekts zum Zeitpunkt Zeit.
	 *
	 * Ohne Bahn immer `Location`. Mit Bahn linear zwischen den Stuetzpunkten, davor von `Location`
	 * zum ersten und danach der letzte.
	 */
	FVector OrtBei(float Zeit) const;

	/** Laeuft dieser Effekt zum Zeitpunkt Zeit? Nur fuer Dauereffekte sinnvoll. */
	bool LaeuftBei(float Zeit) const
	{
		return Zeit >= TimeSeconds && (EndTimeSeconds < 0.f || Zeit < EndTimeSeconds);
	}
};

/** One recorded moment. */
/**
 * Der Versatz EINER gezeichneten Instanz gegenueber ihrer Ruhelage.
 *
 * Das Spiel animiert Einheiten nicht nur ueber Vertexanimation: der UMassUnitVisualTweenProcessor
 * schreibt Drehungen, Verschiebungen, Pulsieren und die ganze Drohnensimulation in
 * FMassUnitVisualInstance::CurrentRelativeTransform, und gezeichnet wird
 * CurrentRelativeTransform * BaseTransform. Diese Logik im Replay nachzubauen hiesse, mehrere
 * hundert Zeilen zu verdoppeln, die danach auseinanderlaufen - aufgezeichnet wird deshalb das
 * ERGEBNIS.
 *
 * Nur Instanzen, die von ihrer Ruhelage (BaseOffset) abweichen, landen hier. Eine Einheit ohne
 * Tween kostet damit nichts.
 */
USTRUCT()
struct REPLAYMODULE_API FReplayVisualOffset
{
	GENERATED_BODY()

	UPROPERTY()
	uint32 ActorId = 0;

	/** Welche Instanz der Einheit - 0 ist die Haupt-ISM. */
	UPROPERTY()
	uint8 InstanceIndex = 0;

	UPROPERTY()
	FVector3f Location = FVector3f::ZeroVector;

	UPROPERTY()
	FQuat4f Rotation = FQuat4f::Identity;

	UPROPERTY()
	FVector3f Scale = FVector3f(1.f, 1.f, 1.f);

	FTransform AlsTransform() const
	{
		return FTransform(FQuat(Rotation), FVector(Location), FVector(Scale));
	}
};

/**
 * Eine Strasse oder Pipeline der Logistik, so wie sie lag.
 *
 * Eine Strasse aendert sich nie - wird ihr Verlauf neu berechnet, legt das Spiel eine neue. Darum
 * steht jede genau einmal in FReplayRecording::Roads, und die Bilder tragen nur die Indizes der
 * Strassen, die gerade liegen. Ein paar Ganzzahlen je Bild statt der ganzen Linien.
 */
USTRUCT()
struct REPLAYMODULE_API FReplayRoadShape
{
	GENERATED_BODY()

	/** Die Strassenklasse (Strasse, Xeno-Pipeline), damit sie mit ihrem eigenen Aussehen nachgebaut wird. */
	UPROPERTY()
	FSoftClassPath RoadClass;

	UPROPERTY()
	int32 TeamId = 0;

	/** Versorgungsstrasse zu einem Konverter - eigenes Material. */
	UPROPERTY()
	bool bSupplyRoad = false;

	/** false: es gibt nur die Luftlinie, keine befahrbare Spur. */
	UPROPERTY()
	bool bHasGroundLane = false;

	UPROPERTY()
	float AirHeight = 0.f;

	/** Der Verlauf am Boden, Quellende zuerst. */
	UPROPERTY()
	TArray<FVector3f> Points;

	/**
	 * Die Gebaeude an den Enden: Mitte und Radius (ULogisticsSubsystem::GetBaseRadius). Im Spiel fuehrt die
	 * Strasse von der Spur bis zur Gebaeudekante und unter dem Gebaeude bis zur Mitte (die Pipeline bis zur
	 * Mitte) - erst dort laeuft sie aus, und erst dort ueberlappen die Strassen eines Gebaeudes und
	 * verschmelzen. Der Nachbau hat keine Gebaeude, darum stehen sie hier. Radius < 0 = kein Gebaeude
	 * (oder eine Aufnahme von vor diesem Feld).
	 */
	UPROPERTY()
	FVector3f SourceCentre = FVector3f::ZeroVector;

	UPROPERTY()
	float SourceRadius = -1.f;

	UPROPERTY()
	FVector3f SinkCentre = FVector3f::ZeroVector;

	UPROPERTY()
	float SinkRadius = -1.f;

	/** ALogisticsRoad::RoadOrderTime im Spiel: wo zwei Strassen verschmelzen, bleibt die aeltere. < 0 = unbekannt. */
	UPROPERTY()
	double OrderTime = -1.0;
};

USTRUCT()
struct REPLAYMODULE_API FReplayFrame
{
	GENERATED_BODY()

	/** Seconds since the recording started. */
	UPROPERTY()
	float TimeSeconds = 0.f;

	UPROPERTY()
	TArray<FReplayDot> Dots;

	/** Empty on recordings made before the viewport playback existed, and on projects that disable it. */
	UPROPERTY()
	TArray<FReplayActorState> Actors;

	/** Projectiles in flight at this moment. */
	UPROPERTY()
	TArray<FReplayProjectileState> Projectiles;

	/** Resource nodes, build sites and base markers as they stood at this moment. */
	UPROPERTY()
	TArray<FReplayWorkAreaState> WorkAreas;

	/** Bewegte Kulisse (steigende Lava und dergleichen), siehe FReplayPropState. */
	UPROPERTY()
	TArray<FReplayPropState> Props;

	UPROPERTY()
	FReplayViewportQuad Viewport;

	/**
	 * Ressourcenstand des aufzeichnenden Spielers zu diesem Zeitpunkt, ein Wert je EResourceType.
	 *
	 * Damit im Replay der Stand von damals steht und nicht der von jetzt. Leer bei Aufnahmen aus
	 * der Zeit vor dieser Erweiterung und in Projekten ohne Ressourcen - der Wiedergabe faellt
	 * dann schlicht nichts ein, was sie setzen koennte, und der laufende Stand bleibt stehen.
	 */
	UPROPERTY()
	TArray<float> TeamResources;

	/**
	 * Instanzen, die zu diesem Zeitpunkt von ihrer Ruhelage abwichen (Tweens, Drohnenflug,
	 * Pulsieren). Leer, solange sich nichts bewegt.
	 */
	UPROPERTY()
	TArray<FReplayVisualOffset> VisualOffsets;

	/** Indizes in FReplayRecording::Roads: die Strassen und Pipelines, die in diesem Moment lagen. */
	UPROPERTY()
	TArray<int32> Roads;
};

/**
 * Everything the renderer needs to reproduce the look of the live minimap. Captured once when the
 * recording starts so a replay keeps the colors the match was played with.
 */
USTRUCT(BlueprintType)
struct REPLAYMODULE_API FReplayStyle
{
	GENERATED_BODY()

	/** Unexplored area. Its alpha is what makes the terrain underneath disappear. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Replay|Style")
	FColor FogColor = FColor(26, 26, 26, 255);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Replay|Style", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float FogOpacity = 0.8f;

	/** Drawn where a marker with a sight radius clears the fog. Alpha 0 lets the background show. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Replay|Style")
	FColor RevealedColor = FColor(50, 60, 50, 0);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Replay|Style")
	bool bDrawDotOutline = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Replay|Style", meta = (EditCondition = "bDrawDotOutline"))
	FColor DotOutlineColor = FColor(0, 0, 0, 255);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Replay|Style", meta = (EditCondition = "bDrawDotOutline", ClampMin = "1", ClampMax = "5"))
	int32 DotOutlineThickness = 1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Replay|Style")
	bool bDrawViewport = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Replay|Style", meta = (EditCondition = "bDrawViewport"))
	FColor ViewportColor = FColor(255, 255, 255, 255);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Replay|Style", meta = (EditCondition = "bDrawViewport", ClampMin = "1", ClampMax = "5"))
	int32 ViewportThickness = 1;

	/** Multiplies every dot radius at render time. Bump it when replaying at a small widget size. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Replay|Style", meta = (ClampMin = "0.1", ClampMax = "10.0"))
	float DotScale = 1.f;

	/** One color per EReplayMarkerCategory slot; extra entries are free for project use. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Replay|Style")
	TArray<FColor> Palette;

	/**
	 * Eine Farbe je Team, benutzt wenn UReplayModuleSettings::bColorDotsByTeam an ist.
	 *
	 * Die Kategoriefarben unterscheiden nur eigen, verbuendet und feindlich - bei drei Gegnern sind
	 * die alle gleich rot und man sieht auf der Minimap nicht, wer da kaempft.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Replay|Style")
	TArray<FColor> TeamPalette;

	FReplayStyle();

	/** Palette lookup that never goes out of range. */
	FColor GetColor(uint8 ColorIndex) const;

	/**
	 * Farbindex fuer ein Team.
	 *
	 * Die Teamfarben liegen HINTER den Kategorien in derselben Palette, damit FReplayDot mit seinem
	 * einen uint8 auskommt und 8 Byte gross bleibt - eine Aufnahme haelt Hunderttausende davon.
	 */
	uint8 GetTeamColorIndex(int32 TeamId) const;

	/** Fog color with FogOpacity folded into its alpha. */
	FColor GetEffectiveFogColor() const;
};

/**
 * Das sichtbare Geruest einer aufgezeichneten Klasse.
 *
 * Namen statt Zeigern: eine Aufnahme wird in einen Spielstand geschrieben und darf nichts am Leben
 * halten. Beim Nachbauen werden die Namen gegen die Komponentenvorlagen der Klasse aufgeloest.
 */
/**
 * Aussehen einer getragenen Ressource, wie UResourceVisualManager::AssignResource es aufgeloest hat:
 * Mesh und Material der Pool-ISM, dazu Versatz, Groesse und Drehung am Traeger. Gesetzt wird sie wie
 * im UMassResourcePlacementProcessor - am "ResourceSocket" des Skelettmeshes, sonst an der Einheit.
 */
USTRUCT()
struct REPLAYMODULE_API FReplayCarryVisual
{
	GENERATED_BODY()

	UPROPERTY()
	FSoftObjectPath Mesh;

	UPROPERTY()
	FSoftObjectPath Material;

	UPROPERTY()
	FVector3f Offset = FVector3f::ZeroVector;

	UPROPERTY()
	FVector3f Scale = FVector3f::OneVector;

	UPROPERTY()
	FRotator3f Rotation = FRotator3f::ZeroRotator;

	bool operator==(const FReplayCarryVisual& Other) const
	{
		return Mesh == Other.Mesh && Material == Other.Material && Offset.Equals(Other.Offset, 0.01f)
			&& Scale.Equals(Other.Scale, 0.001f) && Rotation.Equals(Other.Rotation, 0.01f);
	}
};

/**
 * Die Werte der Einheitenkarte einer Einheit ab TimeSeconds - Schaden, Ruestung, Reichweite und so
 * weiter. Ein Klick auf einen Stellvertreter zeigt sie wie im Spiel. Aufgezeichnet nur, wenn sich
 * etwas geaendert hat (Upgrade, Stufe, Buff), nicht jedes Bild; die Lebenspunkte selbst stehen
 * ohnehin im Bild (HealthPercent) und loesen keinen neuen Eintrag aus.
 */
USTRUCT()
struct REPLAYMODULE_API FReplayUnitStats
{
	GENERATED_BODY()

	UPROPERTY()
	float TimeSeconds = 0.f;

	UPROPERTY()
	uint32 ActorId = 0;

	UPROPERTY()
	float MaxHealth = 0.f;
	UPROPERTY()
	float Shield = 0.f;
	UPROPERTY()
	float MaxShield = 0.f;
	UPROPERTY()
	float AttackDamage = 0.f;
	UPROPERTY()
	float AttackInterval = 0.f;
	UPROPERTY()
	float Range = 0.f;
	/** Unter 0: die Einheit kann sich nicht bewegen. */
	UPROPERTY()
	float RunSpeed = -1.f;
	UPROPERTY()
	float Armor = 0.f;
	UPROPERTY()
	float MagicResistance = 0.f;
	UPROPERTY()
	float Stamina = 0.f;
	UPROPERTY()
	float AttackPower = 0.f;
	UPROPERTY()
	float Willpower = 0.f;
	UPROPERTY()
	float Haste = 0.f;
	UPROPERTY()
	float HealthRegeneration = 0.f;

	/** Automatic abilities of the unit at that time (icons on the replay card). Older recordings: empty. */
	UPROPERTY()
	TArray<FSoftClassPath> AutoAbilities;

	/** Gleich bis auf die Zeit. Der Schild zaehlt erst ab einem Viertel seines Maximums - er schwankt im Kampf staendig. */
	bool GleicheWerte(const FReplayUnitStats& O) const
	{
		const float SchildSchwelle = FMath::Max(1.f, MaxShield * 0.25f);
		return FMath::IsNearlyEqual(MaxHealth, O.MaxHealth, 0.05f) && FMath::IsNearlyEqual(Shield, O.Shield, SchildSchwelle)
			&& FMath::IsNearlyEqual(MaxShield, O.MaxShield, 0.05f) && FMath::IsNearlyEqual(AttackDamage, O.AttackDamage, 0.05f)
			&& FMath::IsNearlyEqual(AttackInterval, O.AttackInterval, 0.005f) && FMath::IsNearlyEqual(Range, O.Range, 0.5f)
			&& FMath::IsNearlyEqual(RunSpeed, O.RunSpeed, 0.5f) && FMath::IsNearlyEqual(Armor, O.Armor, 0.05f)
			&& FMath::IsNearlyEqual(MagicResistance, O.MagicResistance, 0.05f) && FMath::IsNearlyEqual(Stamina, O.Stamina, 0.05f)
			&& FMath::IsNearlyEqual(AttackPower, O.AttackPower, 0.05f) && FMath::IsNearlyEqual(Willpower, O.Willpower, 0.05f)
			&& FMath::IsNearlyEqual(Haste, O.Haste, 0.05f) && FMath::IsNearlyEqual(HealthRegeneration, O.HealthRegeneration, 0.05f)
			&& AutoAbilities == O.AutoAbilities;
	}
};

USTRUCT()
struct REPLAYMODULE_API FReplayClassVisual
{
	GENERATED_BODY()

	/** Namen der Meshkomponenten, die auf der lebenden Instanz gezeichnet wurden. */
	UPROPERTY()
	TArray<FName> VisibleComponents;

	/** False, solange noch keine lebende Instanz dieser Klasse gesehen wurde. */
	UPROPERTY()
	bool bCaptured = false;
};

/** Blueprint-facing summary of a recording; the frame data itself is far too large to copy around. */
USTRUCT(BlueprintType)
struct REPLAYMODULE_API FReplayInfo
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Replay")
	FString MapName;

	UPROPERTY(BlueprintReadOnly, Category = "Replay")
	FDateTime RecordedAtUtc = FDateTime();

	UPROPERTY(BlueprintReadOnly, Category = "Replay")
	int32 FrameCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Replay")
	float DurationSeconds = 0.f;

	UPROPERTY(BlueprintReadOnly, Category = "Replay")
	float IntervalSeconds = 0.f;

	UPROPERTY(BlueprintReadOnly, Category = "Replay")
	int32 LocalTeamId = -1;

	UPROPERTY(BlueprintReadOnly, Category = "Replay")
	int32 ApproxMemoryKB = 0;

	/** False for older recordings that only hold minimap dots - the viewport playback is then unavailable. */
	UPROPERTY(BlueprintReadOnly, Category = "Replay")
	bool bHasViewportData = false;
};

/**
 * A complete recorded match. Held by UReplayStorageSubsystem (which lives on the GameInstance, so
 * it survives the ServerTravel a win/lose screen usually triggers) and consumed by
 * UReplayFrameRenderer.
 */
USTRUCT()
struct REPLAYMODULE_API FReplayRecording
{
	GENERATED_BODY()

	UPROPERTY()
	FString MapName;

	UPROPERTY()
	FDateTime RecordedAtUtc = FDateTime();

	/** Team the recording was taken from; -1 when the project does not use teams. */
	UPROPERTY()
	int32 LocalTeamId = -1;

	/** Seconds between two frames as configured while recording. */
	UPROPERTY()
	float IntervalSeconds = 1.f;

	/** Texture size the stored pixel radii refer to. */
	UPROPERTY()
	int32 ReferenceTextureSize = 256;

	UPROPERTY()
	FVector2D WorldMin = FVector2D::ZeroVector;

	UPROPERTY()
	FVector2D WorldMax = FVector2D::ZeroVector;

	UPROPERTY()
	FReplayStyle Style;

	/**
	 * Vollstaendiger Paketpfad der Karte, z.B. /Game/RTSUnits/Level/....
	 *
	 * MapName daneben ist der kurze Anzeigename und traegt in PIE noch das UEDPIE-Praefix - zum
	 * Nachladen der Karte taugt er deshalb nicht.
	 */
	UPROPERTY()
	FString MapPackagePath;

	UPROPERTY()
	TArray<FReplayFrame> Frames;

	/**
	 * CPU-side terrain layer, BGRA, BackgroundSize x BackgroundSize.
	 *
	 * The RTS integration used to skip this and point the widget at the minimap's live topography
	 * texture instead. That texture is generated on a delay and did not exist yet when the recording
	 * bootstrapped, so the pointer was null and replays played on bare fog - and a transient texture
	 * could not have been written to a save game anyway. The recorder now copies the pixels in as soon
	 * as the minimap has them (see ReplayRTS::TryFetchBackgroundPixels). Still optional: a project
	 * without a minimap simply leaves it empty.
	 */
	UPROPERTY()
	TArray<FColor> BackgroundPixels;

	UPROPERTY()
	int32 BackgroundSize = 0;

	/**
	 * Classes referenced by FReplayActorState::ClassIndex.
	 *
	 * Soft paths, because a recording is written to a save game and must not keep hard references
	 * alive - and because a replay may well be watched in a session that never loaded these classes.
	 */
	UPROPERTY()
	TArray<FSoftClassPath> ClassTable;

	/**
	 * Zu jedem Eintrag in ClassTable: welche Meshkomponenten auf einer LEBENDEN Instanz dieser
	 * Klasse tatsaechlich sichtbar waren.
	 *
	 * Ohne das muss die Wiedergabe raten, und Raten geht schief. Auf dem Klassenstandard sieht ein
	 * Bauindikator (die Kugel des Reactors mit OverlapMaterial_Blue_Inst) genauso sichtbar aus wie
	 * das Gebaeudemesh, und ein Sockelwuerfel genauso wie ein Geschuetzturm - ausgeblendet werden
	 * die Hilfsteile erst zur Laufzeit vom Blueprint. Ein Bauplatz wiederum besteht aus ZWEI
	 * sichtbaren Meshes (Kristall und Wasser), da ist jede Auswahl eines einzelnen falsch.
	 *
	 * Der Rekorder hat die lebende Instanz in der Hand und schreibt einmal je Klasse auf, was
	 * gezeichnet wurde. Parallel zu ClassTable gefuehrt, also gleicher Index.
	 */
	UPROPERTY()
	TArray<FReplayClassVisual> ClassVisuals;

	/** Assets der aufgezeichneten Effekte - Niagara-Systeme und SoundBases gemischt. */
	UPROPERTY()
	TArray<FSoftObjectPath> EffectAssetTable;

	/** Alle Effekte der Aufnahme, aufsteigend nach Zeit. */
	UPROPERTY()
	TArray<FReplayEffectEvent> Effects;

	/** Jede Strasse und Pipeline der Partie einmal, siehe FReplayRoadShape und FReplayFrame::Roads. */
	UPROPERTY()
	TArray<FReplayRoadShape> Roads;

	/** Getragene Ressourcen, siehe FReplayActorState::CarryIndex. */
	UPROPERTY()
	TArray<FReplayCarryVisual> CarryVisuals;

	/** Werte der Einheitenkarten, zeitlich geordnet, je Einheit nur bei Aenderung. Aeltere Replays: leer. */
	UPROPERTY()
	TArray<FReplayUnitStats> UnitStats;

	/** CarryIndex fuer dieses Aussehen (Index + 1), neu angehaengt wenn unbekannt; 0 wenn die Tabelle voll ist. */
	uint8 FindOrAddCarryVisual(const FReplayCarryVisual& Visual);

	/** True when at least one frame carries actor states, i.e. a viewport replay is possible. */
	bool HasActorStates() const;

	/** Index of the class in ClassTable, appending it when new. INDEX_NONE when the table is full. */
	int32 FindOrAddClass(const FSoftClassPath& ClassPath);

	/** Wie FindOrAddClass, fuer Effekt-Assets. */
	int32 FindOrAddEffectAsset(const FSoftObjectPath& AssetPath);

	/** A recording is usable once it has non-degenerate bounds and at least one frame. */
	bool IsValid() const;

	float GetDurationSeconds() const;

	/** Index of the last frame at or before TimeSeconds. INDEX_NONE while there are no frames. */
	int32 FindFrameIndexForTime(float TimeSeconds) const;

	int64 GetApproxMemoryBytes() const;

	FReplayInfo GetInfo() const;

	/** Maps a world position onto the recording's 0..65535 grid. Returns false when off the map. */
	bool WorldToNormalized(const FVector& WorldLocation, uint16& OutX, uint16& OutY) const;

	void Reset();
};
