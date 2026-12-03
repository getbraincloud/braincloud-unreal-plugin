// Copyright 2026 bitHeads, Inc. All Rights Reserved.

#include "BrainCloudWrapper.h"
#include "BCClientPluginPrivatePCH.h"

#include "BCConfigStore.h"
#include "Misc/Paths.h"
#include "BrainCloudFunctionLibrary.h"

#include "BCAuthType.h"
#include "BrainCloudClient.h"
#include "ServiceName.h"
#include "ServiceOperation.h"
#include "OperationParam.h"

#include "BrainCloudSave.h"
#include "Kismet/GameplayStatics.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"

#include "SmartSwitchAuthenticateCallback.h"
#include "BrainCloudAuthentication.h"
#include "BrainCloudComms.h"

UBrainCloudWrapper::UBrainCloudWrapper()
{
    _client = new BrainCloudClient();
}

UBrainCloudWrapper::UBrainCloudWrapper(FString wrapperName)
{
    _client = new BrainCloudClient();
    _wrapperName = wrapperName;
}

UBrainCloudWrapper::UBrainCloudWrapper(BrainCloudClient *client)
{
    _createdWithClient = true;
    _client = client;
}

void UBrainCloudWrapper::BeginDestroy()
{
    Super::BeginDestroy();
    if (_createdWithClient)
        _client = nullptr;
    else
        delete _client;
}

bool UBrainCloudWrapper::init()
{
    FBCStoredCredentials Credentials;
    TMap<FString, FBCAppProfile> AppProfiles;
    if (!FBCConfigStore::ResolveAppProfiles(Credentials, AppProfiles))
    {
        if (!FBCConfigStore::IsSupported())
        {
            UE_LOG(LogBrainCloud, Error, TEXT("brainCloud: the app configuration cannot be read on this platform. ")
                TEXT("Use initialize with your app's id and secret instead. The client has NOT been initialized."));
        }
        else if (FBCConfigStore::DetectState() == EBCConfigState::Legacy)
        {
            UE_LOG(LogBrainCloud, Error, TEXT("brainCloud: Config/BrainCloudSettings.ini still holds the app secret in plain text. ")
                TEXT("Open Tools > brainCloud in the editor to update it. The client has NOT been initialized."));
        }
        else if (FPaths::FileExists(FBCConfigStore::GetConfigPath()))
        {
            UE_LOG(LogBrainCloud, Error, TEXT("brainCloud: the app configuration in %s can't be read. ")
                TEXT("Open Tools > brainCloud in the editor, pick the app again and rebuild. The client has NOT been initialized."),
                *FBCConfigStore::GetConfigPath());
        }
        else
        {
            UE_LOG(LogBrainCloud, Error, TEXT("brainCloud: no app configured in %s. ")
                TEXT("Open Tools > brainCloud in the editor and sign in to pick your app. The client has NOT been initialized."),
                *FBCConfigStore::GetConfigPath());
        }
        return false;
    }

    const FString Url = Credentials.ServerUrl.IsEmpty() ? TEXT("https://api.braincloudservers.com/dispatcherv2") : Credentials.ServerUrl;
    const FString Version = Credentials.Version.IsEmpty() ? UBrainCloudFunctionLibrary::GetProjectVersion() : Credentials.Version;

    if (Credentials.ChildApps.Num() > 0)
    {
        initializeWithApps(Url, Credentials.AppId, AppProfiles, Version, _company, _appName);
    }
    else
    {
        initialize(Url, AppProfiles[Credentials.AppId], Credentials.AppId, Version);
    }

    if (FBCConfigStore::ResolveDebugLogging())
    {
        _client->enableLogging(true);
    }

    if (_client->isLoggingEnabled())
    {
        TArray<FString> ChildIds;
        for (const FBCStoredChildApp& Child : Credentials.ChildApps)
        {
            ChildIds.Add(Child.AppId);
        }
        UE_LOG(LogBrainCloud, Log, TEXT("brainCloud: initialized app %s on %s, version %s. Child apps for switchToChildProfile: %s"),
            *Credentials.AppId, *UBrainCloudFunctionLibrary::GetEnvironmentFromUrl(Url), *Version,
            ChildIds.Num() > 0 ? *FString::Join(ChildIds, TEXT(", ")) : TEXT("none"));
    }
    return true;
}

void UBrainCloudWrapper::initialize(FString url, FString secretKey, FString appId, FString appVersion)
{
    // initialize the client with our app info
    _client->initialize(url, secretKey, appId, appVersion);
    loadData();
}

void UBrainCloudWrapper::initialize(FString url, const FBCAppProfile& appProfile, FString appId, FString appVersion)
{
    _client->initialize(url, appProfile, appId, appVersion);
    loadData();
}

void UBrainCloudWrapper::initializeWithApps(FString url, FString appId, TMap<FString, FString> secretMap, FString appVersion, FString company, FString appName)
{
    if (_client == nullptr)
    {
        _client = new BrainCloudClient();
    }

    FString defaultSecretKey = "MISSING";
    if (secretMap.Contains(appId))
    {
        defaultSecretKey = secretMap[appId];
    }

    _lastUrl = url;
    _lastSecretKey = defaultSecretKey;
    _lastGameId = appId;
    _lastGameVersion = appVersion;
    _company = company;
    _appName = appName;

    // initialize the client with our app info
    _client->initializeWithApps(url, appId, secretMap, appVersion);

    loadData();
}

void UBrainCloudWrapper::initializeWithApps(FString url, FString appId, TMap<FString, FBCAppProfile> appProfiles, FString appVersion, FString company, FString appName)
{
    if (_client == nullptr)
    {
        _client = new BrainCloudClient();
    }

    _lastUrl = url;
    _lastGameId = appId;
    _lastGameVersion = appVersion;
    _company = company;
    _appName = appName;

    _client->initializeWithApps(url, appId, appProfiles, appVersion);

    loadData();
}

void UBrainCloudWrapper::enableAutoReconnect(bool enabled)
{
    initializeIdentity(true);
    _client->getBrainCloudComms()->SetAutoReconnectEnabled(enabled);
}

void UBrainCloudWrapper::initializeIdentity(bool isAnonymousAuth)
{
    // create an anonymous ID if necessary
    FString profileId = getStoredProfileId();
    FString anonId = getStoredAnonymousId();

    if ((!anonId.IsEmpty() && profileId.IsEmpty()) || anonId.IsEmpty())
    {
        anonId = _client->getAuthenticationService()->generateAnonymousId();
        setStoredAnonymousId(anonId);
        setStoredProfileId(TEXT(""));
    }

    if (!isAnonymousAuth && _alwaysAllowProfileSwitch)
    {
        profileId = TEXT("");
    }
    setStoredAuthenticationType(isAnonymousAuth ? OperationParam::AuthenticateServiceAuthenticateAuthAnonymous.getValue() : TEXT(""));

    // send our IDs to brainCloud
    _client->initializeIdentity(profileId, anonId);
}

void UBrainCloudWrapper::reauthenticate()
{
    // send our saved game info to brainCloud
    // company and game name can be nullptr since they are already set
    const FString serverURL = _client->getBrainCloudComms()->GetServerUrl();
    const FBCAppProfile appProfile = _client->getBrainCloudComms()->GetAppProfile();
    const FString appId = _client->getAppId();
    const FString appVersion = _client->getAppVersion();

    initialize(serverURL, appProfile, appId, appVersion);
    authenticateAnonymous();
}

// authenticate the player with an anonymous id
void UBrainCloudWrapper::authenticateAnonymous(IServerCallback *callback, bool forceCreate)
{
    _authenticateCallback = callback;
    initializeIdentity(true);
    _client->getAuthenticationService()->authenticateAnonymous(forceCreate, this);
}

void UBrainCloudWrapper::authenticateEmailPassword(FString email, FString password, bool forceCreate, IServerCallback *callback)
{
    _authenticateCallback = callback;
    initializeIdentity();
    _client->getAuthenticationService()->authenticateEmailPassword(email, password, forceCreate, this);
}

void UBrainCloudWrapper::authenticateExternal(FString userid, FString token, FString externalAuthName, bool forceCreate, IServerCallback *callback)
{
    _authenticateCallback = callback;
    initializeIdentity();
    _client->getAuthenticationService()->authenticateExternal(userid, token, externalAuthName, forceCreate, this);
}

void UBrainCloudWrapper::authenticateFacebook(FString fbUserId, FString fbAuthToken, bool forceCreate, IServerCallback *callback)
{
    _authenticateCallback = callback;
    initializeIdentity();
    _client->getAuthenticationService()->authenticateFacebook(fbUserId, fbAuthToken, forceCreate, this);
}

void UBrainCloudWrapper::authenticateFacebookLimited(FString fbLimitedUserId, FString fbAuthToken, bool forceCreate, IServerCallback *callback)
{
    _authenticateCallback = callback;
    initializeIdentity();
    _client->getAuthenticationService()->authenticateFacebookLimited(fbLimitedUserId, fbAuthToken, forceCreate, this);
}

void UBrainCloudWrapper::authenticateOculus(FString oculusUserId, FString oculusNonce, bool forceCreate, IServerCallback *callback)
{
    _authenticateCallback = callback;
    initializeIdentity();
    _client->getAuthenticationService()->authenticateOculus(oculusUserId, oculusNonce, forceCreate, this);
}

void UBrainCloudWrapper::authenticatePlaystationNetwork(FString psnAccountId, FString psnAuthToken, bool forceCreate, IServerCallback *callback)
{
    _authenticateCallback = callback;
    initializeIdentity();
    _client->getAuthenticationService()->authenticatePlaystationNetwork(psnAccountId, psnAuthToken, forceCreate, this);
}

void UBrainCloudWrapper::authenticatePlaystation5(FString psnAccountId, FString psnAuthToken, bool forceCreate, IServerCallback* callback)
{
    _authenticateCallback = callback;
    initializeIdentity();
    _client->getAuthenticationService()->authenticatePlaystation5(psnAccountId, psnAuthToken, forceCreate, this);
}

void UBrainCloudWrapper::authenticateGameCenter(FString gameCenterId, bool forceCreate, IServerCallback *callback)
{
    _authenticateCallback = callback;
    initializeIdentity();
    _client->getAuthenticationService()->authenticateGameCenter(gameCenterId, forceCreate, this);
}

void UBrainCloudWrapper::authenticateGameCenter(const FString &gameCenterId, bool forceCreate,
                                                 int64 timestamp, const FString &publicKeyUrl,
                                                 const TArray<uint8> &signature, const TArray<uint8> &salt,
                                                 const FString &teamPlayerId, IServerCallback *callback)
{
    _authenticateCallback = callback;
    initializeIdentity();
    _client->getAuthenticationService()->authenticateGameCenter(gameCenterId, forceCreate, timestamp, publicKeyUrl, signature, salt, teamPlayerId, this);
}

void UBrainCloudWrapper::authenticateGoogle(FString userid, FString token, bool forceCreate, IServerCallback *callback)
{
    _authenticateCallback = callback;
    initializeIdentity();
    _client->getAuthenticationService()->authenticateGoogle(userid, token, forceCreate, this);
}

void UBrainCloudWrapper::authenticateGoogleOpenId(FString googleUserAccountEmail, FString IdToken, bool forceCreate, IServerCallback *callback)
{
    _authenticateCallback = callback;
    initializeIdentity();
	_client->getAuthenticationService()->authenticateGoogleOpenId(googleUserAccountEmail, IdToken, forceCreate, this);
}

void UBrainCloudWrapper::authenticateApple(FString appleUserId, FString identityToken, bool forceCreate, IServerCallback *callback)
{
    _authenticateCallback = callback;
    initializeIdentity();
	_client->getAuthenticationService()->authenticateApple(appleUserId, identityToken, forceCreate, this);
}

void UBrainCloudWrapper::authenticateEpicGames(FString epicAccountId, FString authIdToken, bool forceCreate, IServerCallback* callback)
{
	_authenticateCallback = callback;
	initializeIdentity();
	_client->getAuthenticationService()->authenticateEpicGames(epicAccountId, authIdToken, forceCreate, this);
}

void UBrainCloudWrapper::authenticateSteam(FString userid, FString sessionticket, bool forceCreate, IServerCallback *callback)
{
    _authenticateCallback = callback;
    initializeIdentity();
    _client->getAuthenticationService()->authenticateSteam(userid, sessionticket, forceCreate, this);
}

void UBrainCloudWrapper::authenticateTwitter(FString userid, FString token, FString secret, bool forceCreate, IServerCallback *callback)
{
    _authenticateCallback = callback;
    initializeIdentity();
    _client->getAuthenticationService()->authenticateTwitter(userid, token, secret, forceCreate, this);
}

void UBrainCloudWrapper::authenticateUniversal(FString userid, FString password, bool forceCreate, IServerCallback *callback)
{
    _authenticateCallback = callback;
    initializeIdentity();
    _client->getAuthenticationService()->authenticateUniversal(userid, password, forceCreate, this);
}

void UBrainCloudWrapper::authenticateAdvanced(EBCAuthType in_authenticationType, const FAuthenticationIds& in_ids, bool in_forceCreate, const FString& in_extraJson, IServerCallback* in_callback)
{
    _authenticateCallback = in_callback;
    initializeIdentity();
    _client->getAuthenticationService()->authenticateAdvanced(in_authenticationType, in_ids, in_forceCreate, in_extraJson, in_callback);
}

void UBrainCloudWrapper::authenticateUltra(const FString& in_ultraUsername, const FString& in_ultraIdToken, bool in_forceCreate, IServerCallback* in_callback)
{
    _authenticateCallback = in_callback;
    initializeIdentity();
    _client->getAuthenticationService()->authenticateUltra(in_ultraUsername, in_ultraIdToken, in_forceCreate, this);
}

void UBrainCloudWrapper::authenticateNintendo(const FString& in_accountId, const FString& in_authToken,
    bool in_forceCreate, IServerCallback* in_callback)
{
    _authenticateCallback = in_callback;
    initializeIdentity();
    _client->getAuthenticationService()->authenticateNintendo(in_accountId, in_authToken, in_forceCreate, this);
}

void UBrainCloudWrapper::authenticateHandoff(FString &handoffId, FString &securityToken, bool forceCreate, IServerCallback *callback)
{
    _authenticateCallback = callback;
    initializeIdentity();
    _client->getAuthenticationService()->authenticateHandoff(handoffId, securityToken, forceCreate, this);
}

void UBrainCloudWrapper::authenticateSettopHandoff(FString &handoffCode, IServerCallback *callback)
{
    _authenticateCallback = callback;
    initializeIdentity();
    _client->getAuthenticationService()->authenticateSettopHandoff(handoffCode, this);
}

void UBrainCloudWrapper::smartSwitchAuthenticateEmailPassword(const FString &in_email, const FString &in_password, bool in_forceCreate, IServerCallback *in_callback)
{
    SmartSwitchAuthenticateCallback *smartCallback = new SmartSwitchAuthenticateCallback(this, EBCAuthType::Email, in_email, in_password, in_forceCreate, in_callback);
    getIdentitiesCallback(smartCallback);
}

void UBrainCloudWrapper::smartSwitchAuthenticateExternal(const FString &userid, const FString &token, const FString &externalAuthName, bool in_forceCreate, IServerCallback *in_callback)
{
    SmartSwitchAuthenticateCallback *smartCallback = new SmartSwitchAuthenticateCallback(this, EBCAuthType::External, userid, token, externalAuthName, in_forceCreate, in_callback);
    getIdentitiesCallback(smartCallback);
}

void UBrainCloudWrapper::smartSwitchAuthenticateFacebook(const FString &fbUserId, const FString &fbAuthToken, bool in_forceCreate, IServerCallback *in_callback)
{
    SmartSwitchAuthenticateCallback *smartCallback = new SmartSwitchAuthenticateCallback(this, EBCAuthType::Facebook, fbUserId, fbAuthToken, in_forceCreate, in_callback);
    getIdentitiesCallback(smartCallback);
}

void UBrainCloudWrapper::smartSwitchAuthenticateFacebookLimited(const FString &fbLimitedUserId, const FString &fbAuthToken, bool in_forceCreate, IServerCallback *in_callback)
{
    SmartSwitchAuthenticateCallback *smartCallback = new SmartSwitchAuthenticateCallback(this, EBCAuthType::FacebookLimited, fbLimitedUserId, fbAuthToken, in_forceCreate, in_callback);
    getIdentitiesCallback(smartCallback);
}

void UBrainCloudWrapper::smartSwitchAuthenticateOculus(const FString &oculusUserId, const FString &oculusNonce, bool in_forceCreate, IServerCallback *in_callback)
{
    SmartSwitchAuthenticateCallback *smartCallback = new SmartSwitchAuthenticateCallback(this, EBCAuthType::Oculus, oculusUserId, oculusNonce, in_forceCreate, in_callback);
    getIdentitiesCallback(smartCallback);
}

void UBrainCloudWrapper::smartSwitchAuthenticatePlaystationNetwork(const FString &psnAccountId, const FString &psnAuthToken, bool in_forceCreate, IServerCallback *in_callback)
{
    SmartSwitchAuthenticateCallback *smartCallback = new SmartSwitchAuthenticateCallback(this, EBCAuthType::PlaystationNetwork, psnAccountId, psnAuthToken, in_forceCreate, in_callback);
    getIdentitiesCallback(smartCallback);
}

void UBrainCloudWrapper::smartSwitchAuthenticatePlaystationNetwork5(const FString &psnAccountId, const FString &psnAuthToken, bool in_forceCreate, IServerCallback *in_callback)
{
    SmartSwitchAuthenticateCallback *smartCallback = new SmartSwitchAuthenticateCallback(this, EBCAuthType::PlaystationNetwork5, psnAccountId, psnAuthToken, in_forceCreate, in_callback);
    getIdentitiesCallback(smartCallback);
}

void UBrainCloudWrapper::smartSwitchAuthenticateGameCenter(const FString &gameCenterId, bool in_forceCreate, IServerCallback *in_callback)
{
    FString emptyToken = TEXT("");
    SmartSwitchAuthenticateCallback *smartCallback = new SmartSwitchAuthenticateCallback(this, EBCAuthType::GameCenter, gameCenterId, emptyToken, in_forceCreate, in_callback);
    getIdentitiesCallback(smartCallback);
}

void UBrainCloudWrapper::smartSwitchAuthenticateGameCenter(const FString &gameCenterId, bool in_forceCreate,
                                                            int64 timestamp, const FString &publicKeyUrl,
                                                            const TArray<uint8> &signature, const TArray<uint8> &salt,
                                                            const FString &teamPlayerId, IServerCallback *in_callback)
{
    FString authToken = BrainCloudAuthentication::createGameCenterAuthenticationToken(timestamp, publicKeyUrl, signature, salt, teamPlayerId);
    SmartSwitchAuthenticateCallback *smartCallback = new SmartSwitchAuthenticateCallback(this, EBCAuthType::GameCenter, gameCenterId, authToken, in_forceCreate, in_callback);
    getIdentitiesCallback(smartCallback);
}

void UBrainCloudWrapper::smartSwitchAuthenticateGoogle(const FString &userid, const FString &token, bool in_forceCreate, IServerCallback *in_callback)
{
    SmartSwitchAuthenticateCallback *smartCallback = new SmartSwitchAuthenticateCallback(this, EBCAuthType::Google, userid, token, in_forceCreate, in_callback);
    getIdentitiesCallback(smartCallback);
}

void UBrainCloudWrapper::smartSwitchAuthenticateGoogleOpenId(const FString &googleUserAccountEmail, const FString &IdToken, bool in_forceCreate, IServerCallback *in_callback)
{
    SmartSwitchAuthenticateCallback *smartCallback = new SmartSwitchAuthenticateCallback(this, EBCAuthType::GoogleOpenId, googleUserAccountEmail, IdToken, in_forceCreate, in_callback);
    getIdentitiesCallback(smartCallback);
}

void UBrainCloudWrapper::smartSwitchAuthenticateApple(const FString &appleUserId, const FString &identityToken, bool in_forceCreate, IServerCallback *in_callback)
{
    SmartSwitchAuthenticateCallback *smartCallback = new SmartSwitchAuthenticateCallback(this, EBCAuthType::Apple, appleUserId, identityToken, in_forceCreate, in_callback);
    getIdentitiesCallback(smartCallback);
}

void UBrainCloudWrapper::smartSwitchAuthenticateEpicGames(const FString& epicAccountId, const FString& authIdToken, bool in_forceCreate, IServerCallback* in_callback)
{
	SmartSwitchAuthenticateCallback* smartCallback = new SmartSwitchAuthenticateCallback(this, EBCAuthType::EpicGames, epicAccountId, authIdToken, in_forceCreate, in_callback);
	getIdentitiesCallback(smartCallback);
}

void UBrainCloudWrapper::smartSwitchAuthenticateSteam(const FString &userid, const FString &sessionticket, bool in_forceCreate, IServerCallback *in_callback)
{
    SmartSwitchAuthenticateCallback *smartCallback = new SmartSwitchAuthenticateCallback(this, EBCAuthType::Steam, userid, sessionticket, in_forceCreate, in_callback);
    getIdentitiesCallback(smartCallback);
}

void UBrainCloudWrapper::smartSwitchAuthenticateTwitter(const FString &userid, const FString &token, const FString &secret, bool in_forceCreate, IServerCallback *in_callback)
{
    SmartSwitchAuthenticateCallback *smartCallback = new SmartSwitchAuthenticateCallback(this, EBCAuthType::Twitter, userid, token, secret, in_forceCreate, in_callback);
    getIdentitiesCallback(smartCallback);
}

void UBrainCloudWrapper::smartSwitchAuthenticateUniversal(const FString &userid, const FString &password, bool in_forceCreate, IServerCallback *in_callback)
{
    SmartSwitchAuthenticateCallback *smartCallback = new SmartSwitchAuthenticateCallback(this, EBCAuthType::Universal, userid, password, in_forceCreate, in_callback);
    getIdentitiesCallback(smartCallback);
}

void UBrainCloudWrapper::smartSwitchAuthenticateAdvanced(EBCAuthType in_authenticationType, const FAuthenticationIds& in_ids, bool in_forceCreate, const FString& in_extraJson, IServerCallback* in_callback)
{
    SmartSwitchAuthenticateCallback* smartCallback = new SmartSwitchAuthenticateCallback(this, in_authenticationType, in_ids, in_extraJson, in_forceCreate, in_callback);
    getIdentitiesCallback(smartCallback);
}

void UBrainCloudWrapper::smartSwitchAuthenticateUltra(const FString& in_ultraUsername, const FString& in_ultraIdToken, bool in_forceCreate,
    IServerCallback* in_callback)
{
    SmartSwitchAuthenticateCallback* smartCallback = new SmartSwitchAuthenticateCallback(this, EBCAuthType::Ultra, in_ultraUsername, in_ultraIdToken, in_forceCreate, in_callback);
    getIdentitiesCallback(smartCallback);
}

void UBrainCloudWrapper::smartSwitchAuthenticateNintendo(const FString& in_accountId, const FString& in_authToken, bool in_forceCreate, IServerCallback* in_callback)
{
    SmartSwitchAuthenticateCallback* smartCallback = new SmartSwitchAuthenticateCallback(this, EBCAuthType::Nintendo, in_accountId, in_authToken, in_forceCreate, in_callback);
    getIdentitiesCallback(smartCallback);
}

void UBrainCloudWrapper::getIdentitiesCallback(IServerCallback *success)
{
    BCIdentityCallback *identityCallback = new BCIdentityCallback(this, success);
    if (_client->isAuthenticated())
    {
        _client->getIdentityService()->getIdentities(identityCallback);
    }
    else
    {
        success->serverCallback(ServiceName::AuthenticateV2, ServiceOperation::Authenticate, "");
    }
}

void UBrainCloudWrapper::resetEmailPassword(const FString &in_email, IServerCallback *in_callback)
{
    _client->getAuthenticationService()->resetEmailPassword(in_email, in_callback);
}

void UBrainCloudWrapper::resetEmailPasswordAdvanced(const FString &in_emailAddress, const FString &in_serviceParams, IServerCallback *in_callback)
{
    _client->getAuthenticationService()->resetEmailPasswordAdvanced(in_emailAddress, in_serviceParams, in_callback);
}

void UBrainCloudWrapper::resetEmailPasswordWithExpiry(const FString &in_email, int32 in_tokenTtlInMinutes, IServerCallback *in_callback)
{
    _client->getAuthenticationService()->resetEmailPasswordWithExpiry(in_email, in_tokenTtlInMinutes, in_callback);
}

void UBrainCloudWrapper::resetEmailPasswordAdvancedWithExpiry(const FString &in_emailAddress, const FString &in_serviceParams, int32 in_tokenTtlInMinutes, IServerCallback *in_callback)
{
    _client->getAuthenticationService()->resetEmailPasswordAdvancedWithExpiry(in_emailAddress, in_serviceParams, in_tokenTtlInMinutes, in_callback);
}

void UBrainCloudWrapper::resetUniversalIdPassword(const FString &in_universalId, IServerCallback *in_callback)
{
    _client->getAuthenticationService()->resetUniversalIdPassword(in_universalId, in_callback);
}

void UBrainCloudWrapper::resetUniversalIdPasswordAdvanced(const FString &in_universalId, const FString &in_serviceParams, IServerCallback *in_callback)
{
    _client->getAuthenticationService()->resetUniversalIdPasswordAdvanced(in_universalId, in_serviceParams, in_callback);
}

void UBrainCloudWrapper::resetUniversalIdPasswordWithExpiry(const FString &in_universalId, int32 in_tokenTtlInMinutes, IServerCallback *in_callback)
{
    _client->getAuthenticationService()->resetUniversalIdPasswordWithExpiry(in_universalId, in_tokenTtlInMinutes, in_callback);
}

void UBrainCloudWrapper::resetUniversalIdPasswordAdvancedWithExpiry(const FString &in_universalId, const FString &in_serviceParams, int32 in_tokenTtlInMinutes, IServerCallback *in_callback)
{
    _client->getAuthenticationService()->resetUniversalIdPasswordAdvancedWithExpiry(in_universalId, in_serviceParams, in_tokenTtlInMinutes, in_callback);
}

void UBrainCloudWrapper::reconnect(IServerCallback *callback)
{
    authenticateAnonymous(callback, false);
}

void UBrainCloudWrapper::logoutOnApplicationQuit(bool forgetUser, IServerCallback* in_callback)
{
    if (forgetUser)
        resetStoredProfileId();

    _client->flushCachedMessages(false);

    getPlayerStateService()->logout(in_callback);

    _client->runCallbacks(eBCUpdateType::REST);
}

void UBrainCloudWrapper::logout(bool forgetUser, IServerCallback* in_callback)
{
    if (forgetUser)
        resetStoredProfileId();

    getPlayerStateService()->logout(in_callback);
}

void UBrainCloudWrapper::runCallbacks()
{
    _client->runCallbacks();
}

void UBrainCloudWrapper::setAlwaysAllowProfileSwitch(bool alwaysAllow)
{
    _alwaysAllowProfileSwitch = alwaysAllow;
}

bool UBrainCloudWrapper::getAlwaysAllowProfileSwitch()
{
    return _alwaysAllowProfileSwitch;
}

void UBrainCloudWrapper::serverCallback(ServiceName serviceName, ServiceOperation serviceOperation, FString const &jsonData)
{
    if (serviceName == ServiceName::AuthenticateV2 && serviceOperation == ServiceOperation::Authenticate)
    {
        FString profileId = TEXT("");
        TSharedRef<TJsonReader<TCHAR>> reader = TJsonReaderFactory<TCHAR>::Create(jsonData);
        TSharedPtr<FJsonObject> jsonPacket = MakeShareable(new FJsonObject());
        bool res = FJsonSerializer::Deserialize(reader, jsonPacket);

        if (res)
        {
            TSharedPtr<FJsonObject> data = jsonPacket->GetObjectField(TEXT("data"));
            profileId = data->GetStringField(TEXT("profileId"));
        }

        if (profileId != TEXT(""))
        {
            setStoredProfileId(profileId);
        }
    }

    if (_authenticateCallback != nullptr)
    {
        _authenticateCallback->serverCallback(serviceName, serviceOperation, jsonData);
    }
}

void UBrainCloudWrapper::serverError(ServiceName serviceName, ServiceOperation serviceOperation,
                                     int32 statusCode, int32 reasonCode, const FString &message)
{
    if (_authenticateCallback != nullptr)
    {
        _authenticateCallback->serverError(serviceName, serviceOperation, statusCode, reasonCode, message);
    }
}

FString UBrainCloudWrapper::buildErrorJson(int32 statusCode, int32 reasonCode, const FString &statusMessage)
{
    TSharedRef<FJsonObject> jsonObj = MakeShareable(new FJsonObject());
	jsonObj->SetNumberField(TEXT("status"), statusCode);
	jsonObj->SetNumberField(TEXT("reason_code"), reasonCode);
	jsonObj->SetStringField(TEXT("statusMessage"), statusMessage);
	jsonObj->SetStringField(TEXT("severity"), TEXT("ERROR"));

    FString errorStr = UBrainCloudWrapper::GetJsonString(jsonObj);
	return errorStr;
}

FString UBrainCloudWrapper::GetJsonString(TSharedRef<FJsonObject> jsonDataObject)
{
	FString jsonStr;
	TSharedRef<TJsonWriter<>> writer = TJsonWriterFactory<>::Create(&jsonStr);
	FJsonSerializer::Serialize(jsonDataObject, writer);
	return jsonStr;
}

void UBrainCloudWrapper::loadData()
{
    UBrainCloudSave *LoadGameInstance = Cast<UBrainCloudSave>(UGameplayStatics::CreateSaveGameObject(UBrainCloudSave::StaticClass()));

    FString slotPrefix = _wrapperName;
    FString slotName = slotPrefix + LoadGameInstance->SaveSlotName;

    // Check whether the save file exists before attempting to load it.
    // LoadGameFromSlot emits a LogStreaming warning when the file is missing,
    // which can trigger false test failures when log output is scanned for keywords.
    FString savePath = FPaths::ProjectSavedDir() / TEXT("SaveGames") / slotName + TEXT(".sav");
    if (!IFileManager::Get().FileExists(*savePath))
    {
        UE_LOG(LogBrainCloud, Log, TEXT("BrainCloudWrapper::loadData - Save file not found at '%s'. Creating new save data."), *savePath);
        saveData();
        return;
    }

    LoadGameInstance = Cast<UBrainCloudSave>(UGameplayStatics::LoadGameFromSlot(slotName, LoadGameInstance->UserIndex));
    if (LoadGameInstance == nullptr)
    {
        // The file exists but could not be deserialized — likely a permissions issue or file corruption.
        UE_LOG(LogBrainCloud, Warning, TEXT("BrainCloudWrapper::loadData - Save file exists at '%s' but could not be loaded. Check file permissions and integrity. Creating new save data."), *savePath);
        saveData();
        return;
    }

    _client->getAuthenticationService()->setProfileId(LoadGameInstance->ProfileId);
    _client->getAuthenticationService()->setAnonymousId(LoadGameInstance->AnonymousId);
    _authenticationType = LoadGameInstance->AuthenticationType;
}

void UBrainCloudWrapper::saveData()
{
    UBrainCloudSave *SaveGameInstance = Cast<UBrainCloudSave>(UGameplayStatics::CreateSaveGameObject(UBrainCloudSave::StaticClass()));
    SaveGameInstance->ProfileId = _client->getAuthenticationService()->getProfileId();
    SaveGameInstance->AnonymousId = _client->getAuthenticationService()->getAnonymousId();
    SaveGameInstance->AuthenticationType = _authenticationType;

    FString slotPrefix = _wrapperName;

    UGameplayStatics::SaveGameToSlot(SaveGameInstance, _wrapperName + SaveGameInstance->SaveSlotName, SaveGameInstance->UserIndex);
}
