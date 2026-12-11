// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Actors/ReplayBrowserActor.h"

#include "Blueprint/ReplayFunctionLibrary.h"
#include "Components/CapsuleComponent.h"
#include "Engine/World.h"
#include "ReplayModule.h"
#include "TimerManager.h"
#include "Widgets/ReplayBrowserWidget.h"

#if WITH_RTSUNITTEMPLATE
#include "Characters/Unit/UnitBase.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "Kismet/GameplayStatics.h"
#endif

AReplayBrowserActor::AReplayBrowserActor()
{
	PrimaryActorTick.bCanEverTick = false;

	OverlapCapsule = CreateDefaultSubobject<UCapsuleComponent>(TEXT("OverlapCapsule"));
	RootComponent = OverlapCapsule;
	OverlapCapsule->SetCapsuleHalfHeight(90.f);
	OverlapCapsule->SetCapsuleRadius(45.f);

	bReplicates = true;
}

void AReplayBrowserActor::BeginPlay()
{
	Super::BeginPlay();

	OverlapCapsule->OnComponentBeginOverlap.AddDynamic(this, &AReplayBrowserActor::OnOverlapBegin);
	OverlapCapsule->OnComponentEndOverlap.AddDynamic(this, &AReplayBrowserActor::OnOverlapEnd);
}

bool AReplayBrowserActor::IstEigeneEinheit(AActor* OtherActor) const
{
	if (!OtherActor)
	{
		return false;
	}

#if WITH_RTSUNITTEMPLATE
	AUnitBase* Unit = Cast<AUnitBase>(OtherActor);
	if (!Unit)
	{
		return false;
	}

	if (!bOnlyOwnTeam)
	{
		return true;
	}

	// Der lokale Regler, nicht der Besitzer des Aktors: die Liste ist eine reine Anzeige und
	// gehoert dem Menschen vor dem Bildschirm.
	const ACustomControllerBase* PC =
		Cast<ACustomControllerBase>(UGameplayStatics::GetPlayerController(GetWorld(), 0));

	return PC != nullptr && Unit->TeamId == PC->SelectableTeamId;
#else
	// Ohne RTSUnitTemplate gibt es keinen Teambegriff - dann oeffnet jeder Pawn die Liste.
	return true;
#endif
}

void AReplayBrowserActor::OnOverlapBegin(UPrimitiveComponent* OverlappedComp, AActor* OtherActor,
	UPrimitiveComponent* OtherComp, int32 OtherBodyIndex, bool bFromSweep, const FHitResult& SweepResult)
{
	if (!IstEigeneEinheit(OtherActor))
	{
		return;
	}

	// Wieder drin, bevor der Nachlauf abgelaufen ist: Fenster offen lassen.
	if (CloseTimerHandle.IsValid())
	{
		GetWorldTimerManager().ClearTimer(CloseTimerHandle);
	}

	if (IsValid(ActiveWidget))
	{
		return;
	}

	ActiveWidget = UReplayFunctionLibrary::OpenReplayBrowser(this);

	// Auf das Schliessen von innen hoeren: der Close-Knopf und das Laden einer Aufnahme nehmen
	// das Fenster weg, ohne hier vorbeizukommen.
	if (IsValid(ActiveWidget))
	{
		ActiveWidget->OnBrowserClosed.AddUniqueDynamic(this, &AReplayBrowserActor::HandleWidgetClosed);
	}

	// Solange die Liste offen ist, soll die Kamera stillstehen - sonst laeuft die CameraUnit
	// weiter der Maus hinterher, waehrend man in der Liste klickt. Derselbe Schalter, den
	// AMapSwitchActor und ASaveGameActor benutzen; er deckt sowohl Server_UpdateCameraUnitMovement
	// als auch den Tick-Pfad ab.
	SetzeKamerastopp(true);

	UE_LOG(LogReplayModule, Log, TEXT("ReplayBrowserActor: Liste %s."),
		IsValid(ActiveWidget) ? TEXT("geoeffnet") : TEXT("konnte NICHT geoeffnet werden"));
}

void AReplayBrowserActor::SetzeKamerastopp(bool bAnhalten)
{
#if WITH_RTSUNITTEMPLATE
	if (ACameraControllerBase* CameraPC =
		Cast<ACameraControllerBase>(UGameplayStatics::GetPlayerController(GetWorld(), 0)))
	{
		CameraPC->bIsCameraMovementHaltedByUI = bAnhalten;
	}
#endif
}

void AReplayBrowserActor::OnOverlapEnd(UPrimitiveComponent* OverlappedComp, AActor* OtherActor,
	UPrimitiveComponent* OtherComp, int32 OtherBodyIndex)
{
	if (!IstEigeneEinheit(OtherActor) || !IsValid(ActiveWidget))
	{
		return;
	}

	if (CloseDelaySeconds <= 0.f)
	{
		CloseBrowser();
		return;
	}

	GetWorldTimerManager().SetTimer(CloseTimerHandle, this, &AReplayBrowserActor::CloseBrowser,
		CloseDelaySeconds, false);
}

void AReplayBrowserActor::HandleWidgetClosed()
{
	// Nur aufraeumen, NICHT erneut RemoveFromParent aufrufen - wir stecken gerade in dessen
	// Ablauf. Den Kamerastopp gibt die Liste selbst frei; hier steht er nur zur Sicherheit.
	if (CloseTimerHandle.IsValid())
	{
		GetWorldTimerManager().ClearTimer(CloseTimerHandle);
	}

	ActiveWidget = nullptr;
	SetzeKamerastopp(false);
}

void AReplayBrowserActor::CloseBrowser()
{
	if (CloseTimerHandle.IsValid())
	{
		GetWorldTimerManager().ClearTimer(CloseTimerHandle);
	}

	if (IsValid(ActiveWidget))
	{
		ActiveWidget->RemoveFromParent();
	}
	ActiveWidget = nullptr;

	// Kamera wieder freigeben - sonst bleibt sie fuer den Rest der Partie stehen.
	SetzeKamerastopp(false);
}
