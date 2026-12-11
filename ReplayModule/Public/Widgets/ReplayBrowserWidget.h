// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "Save/ReplaySaveGame.h"
#include "ReplayBrowserWidget.generated.h"

class UButton;
class UScrollBox;
class UTextBlock;
class UVerticalBox;

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnReplayChosen, const FString&, SlotName);

/** Feuert, sobald die Liste aus dem Bild genommen wird - egal auf welchem Weg. */
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FOnReplayBrowserClosed);

/**
 * Picks a stored replay to watch.
 *
 * Like UReplayWidget this builds a plain layout when no Blueprint subclass supplies one, so the
 * module stays usable without any content work. A Blueprint subclass that names its widgets the
 * same way (ListBox, TitleText, CloseButton) keeps its own design and only inherits the behaviour.
 */
UCLASS()
class REPLAYMODULE_API UReplayBrowserWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	/** Fires with the chosen slot name; the widget closes itself right after. */
	UPROPERTY(BlueprintAssignable, Category = "Replay|Browser")
	FOnReplayChosen OnReplayChosen;

	/**
	 * Feuert beim Schliessen - ueber den Close-Knopf, beim Laden einer Aufnahme und beim
	 * Weggehen vom Standplatz gleichermassen.
	 *
	 * Es gibt drei Wege, auf denen die Liste verschwindet, und nur EINER davon lief bisher ueber
	 * AReplayBrowserActor. Die anderen beiden nahmen das Fenster weg, ohne dass der Standplatz
	 * davon erfuhr - der hielt seinen Kamerastopp weiter fest. Hier haengt sich der Standplatz
	 * ein, damit ihm kein Weg entgeht.
	 */
	UPROPERTY(BlueprintAssignable, Category = "Replay|Browser")
	FOnReplayBrowserClosed OnBrowserClosed;

	/** Reads the index and rebuilds the rows. Called on construct and after a deletion. */
	UFUNCTION(BlueprintCallable, Category = "Replay|Browser")
	void RefreshList();

	/**
	 * Loads the replay and opens the replay window on it. False when the slot is gone or holds a
	 * recording this build cannot read.
	 */
	UFUNCTION(BlueprintCallable, Category = "Replay|Browser")
	bool LoadAndPlay(const FString& SlotName);

	UFUNCTION(BlueprintCallable, Category = "Replay|Browser")
	void CloseBrowser();

	UFUNCTION(BlueprintPure, Category = "Replay|Browser")
	int32 GetEntryCount() const { return Entries.Num(); }

	/** Which save-game user index to read. Matches the one used when saving. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Replay|Browser")
	int32 UserIndex = 0;

protected:
	virtual bool Initialize() override;
	virtual void NativeConstruct() override;
	virtual void NativeDestruct() override;

	/**
	 * Nimmt den Kamerastopp zurueck, den der Standplatz beim Oeffnen gesetzt hat.
	 *
	 * Sicherheitsnetz fuer den Fall, dass die Liste OHNE Standplatz aufging (Konsole, Blueprint):
	 * dann gibt es niemanden, der auf OnBrowserClosed hoert. Der Aufruf ist mehrfach unschaedlich.
	 */
	void GibKameraFrei();

	/** Builds a usable window when no Blueprint subclass provided a widget tree. */
	void BuildFallbackLayout();

	/** One row per stored replay, with a button that loads it. */
	void BuildRows();

	UFUNCTION()
	void HandleCloseClicked();

	/** Row buttons cannot carry a payload, so the slot name is looked up by button. */
	UFUNCTION()
	void HandleRowClicked();

	/**
	 * Merkt sich beim Druecken, WELCHE Zeile es war.
	 *
	 * OnClicked traegt keinen Absender, und die bisherige Suche ueber UButton::IsPressed() lief ins
	 * Leere: OnClicked feuert beim LOSLASSEN, da ist kein Knopf mehr gedrueckt. Der Browser fand
	 * deshalb keine Zeile und lud nichts - genau das vom Nutzer gemeldete "Load laesst sich nicht
	 * klicken". Beim OnPressed ist der Knopf sicher gedrueckt, also wird die Zeile dort festgehalten.
	 */
	UFUNCTION()
	void HandleRowPressed();

	/** Die beim Druecken gemerkte Zeile. Leer, wenn nichts ansteht. */
	FString GedrueckterSlot;

	/**
	 * Die AUSGEWAEHLTE Zeile. Ein Klick waehlt nur aus, geladen wird erst ueber den Load-Knopf.
	 *
	 * Vorher lud ein Klick sofort - wer sich vertippt hat, war schon in der anderen Karte. Auswahl
	 * und Ausfuehrung sind jetzt getrennt.
	 */
	FString AusgewaehlterSlot;

	UFUNCTION()
	void HandleLoadClicked();

	/** Hebt die gewaehlte Zeile hervor und graut den Load-Knopf aus, solange nichts gewaehlt ist. */
	void AktualisiereAuswahlanzeige();

	/**
	 * Blendet den Ladebildschirm ein, BEVOR der Kartenwechsel angestossen wird.
	 *
	 * OpenLevel setzt nur World->NextURL; geladen wird erst auf einem spaeteren TickWorldTravel.
	 * Ohne diesen Aufruf sieht der Spieler die ganze Ladezeit die alte Karte. Ohne RTSUnitTemplate
	 * passiert nichts - das Plugin bringt keinen eigenen Ladebildschirm mit.
	 */
	void ZeigeLadebildschirm();

	UPROPERTY(BlueprintReadOnly, meta = (BindWidgetOptional), Category = "Replay|Widgets")
	TObjectPtr<class UButton> LoadButton = nullptr;

	/**
	 * Loeschen der gewaehlten Aufnahme, zweistufig.
	 *
	 * Der erste Druck stellt die Beschriftung auf die Rueckfrage um, erst der zweite loescht. Eine
	 * Aufnahme ist danach unwiederbringlich weg, und die Zeilen der Liste sehen einander sehr
	 * aehnlich - ein einzelner Fehlklick darf sie nicht kosten. Eine andere Zeile zu waehlen
	 * nimmt die Rueckfrage zurueck.
	 */
	UPROPERTY()
	TObjectPtr<class UButton> DeleteButton = nullptr;

	UPROPERTY()
	TObjectPtr<class UTextBlock> DeleteText = nullptr;

	bool bLoeschenBestaetigt = false;

	UFUNCTION()
	void HandleDeleteClicked();

	void SetzeLoeschbestaetigung(bool bAn);

	UPROPERTY(BlueprintReadOnly, meta = (BindWidgetOptional), Category = "Replay|Widgets")
	TObjectPtr<class UTextBlock> LoadText = nullptr;

	/**
	 * Legt die Knopfmaterialien des Projekts auf einen Knopf.
	 *
	 * Nimmt die weichen Verweise aus UReplayModuleSettings. Sind sie leer - etwa in einem Projekt
	 * ohne eigene UI-Materialien - bleibt der Slate-Standard stehen, der Browser sieht dann schlicht
	 * aus, funktioniert aber unveraendert.
	 */
	void WendeKnopfstilAn(class UButton* Knopf) const;

	/** Setzt Schrift, Groesse und Farbe eines Textblocks aus den Einstellungen. */
	void WendeTextstilAn(class UTextBlock* Text, bool bIstTitel) const;

	UPROPERTY(BlueprintReadOnly, Category = "Replay|Widgets", meta = (BindWidgetOptional, AllowPrivateAccess = "true"))
	TObjectPtr<UScrollBox> ListBox = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "Replay|Widgets", meta = (BindWidgetOptional, AllowPrivateAccess = "true"))
	TObjectPtr<UTextBlock> TitleText = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "Replay|Widgets", meta = (BindWidgetOptional, AllowPrivateAccess = "true"))
	TObjectPtr<UButton> CloseButton = nullptr;

private:
	UPROPERTY()
	TArray<FReplaySlotInfo> Entries;

	/** Row button to slot name. UButton::OnClicked carries no payload, so the mapping lives here. */
	UPROPERTY()
	TMap<TObjectPtr<UButton>, FString> RowSlots;
};
