// Copyright 2026 bitHeads, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "BCConfigStore.h"

#include <string>

/**
 * An app to save in the app configuration. An empty AppSecret keeps the secret already
 * saved for the app.
 */
struct FBCEditorAppCredentials
{
    FString AppId;
    FString AppName;
    FString AppSecret;
};

/**
 * The state of the project's BrainCloudTuning.cpp, which the app configuration only reads with.
 */
struct FBCTuningStatus
{
    /** True if the project has a tuning value. */
    bool bPresent = false;
    /** True if the app configuration reads with it. */
    bool bMatches = false;
    /** True if the game module depends on BCClientPlugin, which the tuning value needs to link. */
    bool bModuleLinksPlugin = false;
};

/**
 * Writes the app configuration read by FBCConfigStore. Editor only.
 *
 * Config/BrainCloudNative.ini only reads with the tuning value in Source/<Module>/BrainCloudTuning.cpp,
 * which is compiled into the game. Ids, names and the server url read without it.
 */
class BCWIDGET_API FBCEditorConfigStore
{
public:
    /**
     * Saves the app and its child apps, replacing the saved configuration.
     *
     * @param App The app
     * @param ChildApps The app's child apps
     * @param ServerUrl The url to the brainCloud server
     * @param OutError The reason the configuration could not be saved
     * @return True if the configuration was saved
     */
    static bool Save(const FBCEditorAppCredentials& App, const TArray<FBCEditorAppCredentials>& ChildApps,
        const FString& ServerUrl, FString& OutError);

    /**
     * Updates the url to the brainCloud server, keeping the saved apps.
     *
     * @param ServerUrl The url to the brainCloud server
     * @return True if the configuration was updated
     */
    static bool SaveServerUrl(const FString& ServerUrl);

    /**
     * Reads the saved app and child apps, with their names.
     *
     * @param Out The saved app
     * @return True if an app is saved
     */
    static bool Resolve(FBCStoredCredentials& Out);

    /**
     * Reads the saved secret of the app or one of its child apps, to show in the editor panel.
     *
     * @param AppId The app id or a child app id
     * @return The app's secret, or an empty string if the app is not saved
     */
    static FString ReadSecret(const FString& AppId);

    /**
     * Saves plain text credentials from Config/BrainCloudSettings.ini in the app configuration,
     * then removes the plain text app secrets.
     *
     * @param OutError The reason the credentials could not be saved
     * @return True if the credentials were saved
     */
    static bool MigrateLegacy(FString& OutError);

    /**
     * Removes the saved app configuration. BrainCloudTuning.cpp is kept for the next one.
     */
    static void Clear();

    /**
     * Returns the state of the app configuration, without needing a build that has the tuning value.
     */
    static EBCConfigState DetectState();

    /**
     * Returns the saved app id.
     */
    static FString ResolveAppId();

    /**
     * Returns the saved server url.
     */
    static FString ResolveServerUrl();

    /**
     * Returns the saved child app ids.
     */
    static TArray<FString> ResolveChildAppIds();

    /**
     * Returns the path to BrainCloudTuning.cpp in the project's game module.
     */
    static FString GetTuningPath();

    /**
     * Returns the state of BrainCloudTuning.cpp.
     */
    static FBCTuningStatus GetTuningStatus();

    /**
     * Returns the tuning value as hex, or an empty string if there is none.
     */
    static FString ReadTuningHex();

    /**
     * Rewrites the app configuration and BrainCloudTuning.cpp with a new tuning value.
     *
     * @param OutError The reason they could not be rewritten
     * @return True if they were rewritten
     */
    static bool RegenerateTuning(FString& OutError);

    /**
     * Uses a tuning value: restores BrainCloudTuning.cpp if the configuration was written with it,
     * else rewrites the configuration with it.
     *
     * @param Hex The tuning value, 64 hex characters
     * @param OutError The reason it could not be used
     * @return True if it is in use
     */
    static bool UseTuning(const FString& Hex, FString& OutError);

    /**
     * Returns, then clears, a note about the last save to show in the editor.
     */
    static FString TakeNotice();

    static std::string ToNative(const FString& Value);
    static FString FromNative(const std::string& Value);
};
