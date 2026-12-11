// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Settings/ReplayModuleSettings.h"
#include "Blueprint/UserWidget.h"
#include "UObject/UObjectIterator.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Materials/MaterialInterface.h"

UReplayModuleSettings::UReplayModuleSettings()
{
	PlaybackSpeedSteps = { 1.f, 2.f, 4.f, 8.f, 16.f };
}

FName UReplayModuleSettings::GetCategoryName() const
{
	return TEXT("Plugins");
}

UMaterialInterface* UReplayModuleSettings::ResolveUIMaterial(const APlayerController* PC, EReplayUIMaterial Which) const
{
	auto Pick = [Which](const TSoftObjectPtr<UMaterialInterface>& Normal, const TSoftObjectPtr<UMaterialInterface>& Hovered,
		const TSoftObjectPtr<UMaterialInterface>& Pressed, const TSoftObjectPtr<UMaterialInterface>& Border,
		const TSoftObjectPtr<UMaterialInterface>& Frame) -> const TSoftObjectPtr<UMaterialInterface>&
	{
		switch (Which)
		{
		case EReplayUIMaterial::ButtonHovered: return Hovered;
		case EReplayUIMaterial::ButtonPressed: return Pressed;
		case EReplayUIMaterial::Border: return Border;
		case EReplayUIMaterial::Frame: return Frame;
		default: return Normal;
		}
	};

	UWorld* World = PC ? PC->GetWorld() : nullptr;
	if (World)
	{
		for (const FReplayHudStyle& Style : HudStyles)
		{
			UClass* StyleClass = Style.HUDWidgetClass.LoadSynchronous();
			if (!StyleClass)
			{
				continue;
			}
			bool bHasHud = false;
			for (TObjectIterator<UUserWidget> It; It && !bHasHud; ++It)
			{
				bHasHud = It->GetWorld() == World && It->IsA(StyleClass) && (!It->GetOwningPlayer() || It->GetOwningPlayer() == PC);
			}
			if (!bHasHud)
			{
				continue;
			}
			const TSoftObjectPtr<UMaterialInterface>& Chosen = Pick(Style.ButtonNormalMaterial, Style.ButtonHoveredMaterial,
				Style.ButtonPressedMaterial, Style.BorderMaterial, Style.FrameMaterial);
			if (!Chosen.IsNull())
			{
				return Chosen.LoadSynchronous();
			}
			break; // matched, but this slot is empty: the default below
		}
	}
	const TSoftObjectPtr<UMaterialInterface>& Default = Pick(ButtonNormalMaterial, ButtonHoveredMaterial, ButtonPressedMaterial,
		BorderMaterial, FrameMaterial);
	return Default.IsNull() ? nullptr : Default.LoadSynchronous();
}
