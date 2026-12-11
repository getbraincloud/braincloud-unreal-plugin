// Copyright 2026 bitHeads, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "BrainCloudDirectConnectSettings.generated.h"

/**
 * Direct Connect build options, under Project Settings > Plugins > brainCloud Direct Connect.
 * Saved to the project's DefaultEngine.ini and read when the plugin compiles, so a change takes effect on the next build.
 */
UCLASS(config = Engine, defaultconfig, meta = (DisplayName = "brainCloud Direct Connect"))
class BCCLIENTPLUGIN_API UBrainCloudDirectConnectSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	/** Compiles in chacha20-poly1305 encryption for direct connect traffic. Without it, packets are authenticated (hmac-sha256) but not encrypted. Requires a rebuild. */
	UPROPERTY(config, EditAnywhere, Category = "Encryption", meta = (ConfigRestartRequired = true))
	bool Encryption = false;

	/** Uses only the OpenSSL library that ships with Unreal Engine, leaving out the plugin's own cipher. Platforms without it then cannot encrypt. Requires a rebuild. */
	UPROPERTY(config, EditAnywhere, Category = "Encryption", meta = (EditCondition = "Encryption", ConfigRestartRequired = true))
	bool OSEncryptionOnly = false;

	virtual FName GetCategoryName() const override { return TEXT("Plugins"); }
};
