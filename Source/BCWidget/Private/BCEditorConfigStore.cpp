// Copyright 2026 bitHeads, Inc. All Rights Reserved.

#include "BCEditorConfigStore.h"

#include "Containers/StringConv.h"
#include "HAL/FileManager.h"
#include "Interfaces/IProjectManager.h"
#include "Misc/App.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "ProjectDescriptor.h"

THIRD_PARTY_INCLUDES_START
#include "braincloud/BrainCloudNativeWriter.h"
THIRD_PARTY_INCLUDES_END

namespace
{
    const TCHAR* GCredentialsSection = TEXT("Credentials");

    std::string NativeConfigPath()
    {
        return FBCEditorConfigStore::ToNative(FPaths::ConvertRelativePathToFull(FBCConfigStore::GetConfigPath()));
    }

    braincloud::AppCredentials ToNativeApp(const FBCEditorAppCredentials& App)
    {
        braincloud::AppCredentials Native;
        Native.appId = FBCEditorConfigStore::ToNative(App.AppId);
        Native.appName = FBCEditorConfigStore::ToNative(App.AppName);
        Native.secret = FBCEditorConfigStore::ToNative(App.AppSecret);
        return Native;
    }

    void Wipe(std::string& Value)
    {
        std::fill(Value.begin(), Value.end(), '\0');
    }

    void Wipe(std::vector<uint8_t>& Value)
    {
        std::fill(Value.begin(), Value.end(), 0);
    }

    const TCHAR* GTuningFilename = TEXT("BrainCloudTuning.cpp");

    FString GNotice;

    FString TuningModuleName()
    {
        if (const FProjectDescriptor* Project = IProjectManager::Get().GetCurrentProject())
        {
            if (Project->Modules.Num() > 0)
            {
                return Project->Modules[0].Name.ToString();
            }
        }
        return FApp::GetProjectName();
    }

    std::string NativeTuningPath()
    {
        return FBCEditorConfigStore::ToNative(FPaths::ConvertRelativePathToFull(FBCEditorConfigStore::GetTuningPath()));
    }

    bool ReadTuning(std::vector<uint8_t>& Out)
    {
        return FPaths::FileExists(FBCEditorConfigStore::GetTuningPath()) && braincloud::ConfigWriter::ReadTuningSource(NativeTuningPath(), Out);
    }

    // Walks up from the project to the folder holding .git.
    FString RepoRoot()
    {
        FString Dir = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
        FPaths::NormalizeDirectoryName(Dir);
        while (!Dir.IsEmpty())
        {
            const FString Git = FPaths::Combine(Dir, TEXT(".git"));
            if (FPaths::DirectoryExists(Git) || FPaths::FileExists(Git))
            {
                return Dir;
            }
            const FString Parent = FPaths::GetPath(Dir);
            if (Parent == Dir)
            {
                break;
            }
            Dir = Parent;
        }
        return FString();
    }

    void EnsureIgnored(const FString& File)
    {
        const FString Root = RepoRoot();
        if (Root.IsEmpty())
        {
            return;
        }
        FString Rel = FPaths::ConvertRelativePathToFull(File);
        if (!FPaths::MakePathRelativeTo(Rel, *(Root + TEXT("/"))))
        {
            return;
        }
        const FString Name = FPaths::GetCleanFilename(File);
        const FString GitIgnore = FPaths::Combine(Root, TEXT(".gitignore"));
        FString Existing;
        FFileHelper::LoadFileToString(Existing, *GitIgnore);
        TArray<FString> Lines;
        Existing.ParseIntoArrayLines(Lines);
        for (const FString& Line : Lines)
        {
            const FString Trimmed = Line.TrimStartAndEnd();
            if (Trimmed == Rel || Trimmed == TEXT("/") + Rel || Trimmed == Name || Trimmed == TEXT("**/") + Name)
            {
                return;
            }
        }
        FString Append = !Existing.IsEmpty() && !Existing.EndsWith(TEXT("\n")) ? TEXT("\n") : TEXT("");
        Append += FString::Printf(TEXT("# brainCloud app config (generated)\n/%s\n"), *Rel);
        FFileHelper::SaveStringToFile(Append, *GitIgnore, FFileHelper::EEncodingOptions::AutoDetect, &IFileManager::Get(), FILEWRITE_Append);
    }

    // Reuses the project's tuning value unless Override is set; a new one only reads what is written with it.
    bool Write(const braincloud::AppCredentials& App, const std::vector<braincloud::AppCredentials>& Children,
        const std::string& ServerUrl, const std::vector<uint8_t>* Override, FString& OutError)
    {
        const FString TuningPath = FBCEditorConfigStore::GetTuningPath();
        if (!FPaths::DirectoryExists(FPaths::GetPath(TuningPath)))
        {
            OutError = FString::Printf(TEXT("This project has no C++ module at %s. Add a C++ class (Tools > New C++ Class), then pick the app again."),
                *FPaths::GetPath(TuningPath));
            return false;
        }

        std::vector<uint8_t> Current;
        const bool bExisting = ReadTuning(Current);
        std::vector<uint8_t> Tuning = Override ? *Override : bExisting ? Current : braincloud::ConfigWriter::NewTuning();
        const bool bReplace = !bExisting || Tuning != Current;
        const bool bUnreadable = FPaths::FileExists(FBCConfigStore::GetConfigPath()) &&
            !(bExisting && braincloud::ConfigWriter::Verify(NativeConfigPath(), Current));
        FString Previous;
        if (bReplace)
        {
            if (bExisting)
            {
                FFileHelper::LoadFileToString(Previous, *TuningPath);
            }
            if (!FFileHelper::SaveStringToFile(FBCEditorConfigStore::FromNative(braincloud::ConfigWriter::TuningSource(Tuning)), *TuningPath))
            {
                Wipe(Tuning);
                Wipe(Current);
                OutError = TEXT("Could not save. Check the project folder can be written to.");
                return false;
            }
        }

        const bool bWrote = braincloud::ConfigWriter::WriteConfig(NativeConfigPath(), App, Children, ServerUrl, std::string(), Tuning);
        Wipe(Tuning);
        Wipe(Current);
        if (!bWrote)
        {
            if (bReplace && bExisting)
            {
                FFileHelper::SaveStringToFile(Previous, *TuningPath);
            }
            else if (bReplace)
            {
                IFileManager::Get().Delete(*TuningPath, false, false, true);
            }
            // Kept values need the tuning they were written with.
            OutError = bUnreadable
                ? FString(TEXT("Saved values can't be read. Select the app again."))
                : FString::Printf(TEXT("Could not save the app configuration to %s. Pick the app again to fetch its secret."), *FBCConfigStore::GetConfigPath());
            return false;
        }

        EnsureIgnored(FBCConfigStore::GetConfigPath());
        EnsureIgnored(TuningPath);
        if (bReplace)
        {
            GNotice = bExisting ? TEXT("Updated the tuning value. Rebuild the game (or restart the editor) before playing.")
                : TEXT("Rebuild the game (or restart the editor) before playing.");
        }
        return true;
    }

    // Every saved app in full, read with the current tuning value.
    bool ReadAll(braincloud::AppCredentials& OutApp, std::vector<braincloud::AppCredentials>& OutChildren, std::string& OutServerUrl, FString& OutError)
    {
        std::vector<uint8_t> Tuning;
        braincloud::AppName App;
        std::vector<braincloud::AppName> Children;
        std::string Version;
        bool bOk = ReadTuning(Tuning) && braincloud::ConfigWriter::Verify(NativeConfigPath(), Tuning) &&
            braincloud::ConfigWriter::ReadAppNames(NativeConfigPath(), App, Children) &&
            braincloud::ConfigWriter::ReadSettings(NativeConfigPath(), OutServerUrl, Version);
        if (bOk)
        {
            OutApp = braincloud::AppCredentials{App.appId, App.appName, std::string()};
            bOk = braincloud::ConfigWriter::ReadSecret(NativeConfigPath(), App.appId, Tuning, OutApp.secret);
            for (const braincloud::AppName& Child : Children)
            {
                braincloud::AppCredentials Entry{Child.appId, Child.appName, std::string()};
                bOk = bOk && braincloud::ConfigWriter::ReadSecret(NativeConfigPath(), Child.appId, Tuning, Entry.secret);
                OutChildren.push_back(Entry);
            }
        }
        Wipe(Tuning);
        if (!bOk)
        {
            Wipe(OutApp.secret);
            for (braincloud::AppCredentials& Child : OutChildren)
            {
                Wipe(Child.secret);
            }
            OutError = TEXT("Saved values can't be read. Select the app again.");
        }
        return bOk;
    }

    // Removes plain text secrets and keys written by pre-release builds of the editor panel.
    void RemoveOldSettings(bool bRemoveSecrets)
    {
        const FString SettingsPath = FBCConfigStore::GetSettingsPath();
        if (!FPaths::FileExists(SettingsPath))
        {
            return;
        }
        GConfig->LoadFile(SettingsPath);

        TArray<FString> Keys = { TEXT("SecureVersion"), TEXT("AppName"), TEXT("ChildAppName"), TEXT("ChildAppCount") };
        if (bRemoveSecrets)
        {
            Keys.Add(TEXT("AppSecret"));
            Keys.Add(TEXT("ChildAppSecret"));
        }
        FString CountValue;
        GConfig->GetString(GCredentialsSection, TEXT("ChildAppCount"), CountValue, SettingsPath);
        const int32 Count = FCString::Atoi(*CountValue);
        TArray<FString> Sections = { TEXT("ClientTuning"), TEXT("ChildTuning") };
        for (int32 i = 0; i < Count; ++i)
        {
            Keys.Add(FString::Printf(TEXT("ChildAppId%d"), i));
            Keys.Add(FString::Printf(TEXT("ChildAppName%d"), i));
            Keys.Add(FString::Printf(TEXT("ChildAppSecret%d"), i));
            Sections.Add(FString::Printf(TEXT("ChildTuning%d"), i));
        }

        for (const FString& Key : Keys)
        {
            GConfig->RemoveKey(GCredentialsSection, *Key, SettingsPath);
        }
        for (const FString& Section : Sections)
        {
            if (GConfig->DoesSectionExist(*Section, SettingsPath))
            {
                GConfig->EmptySection(*Section, SettingsPath);
            }
        }
        GConfig->Flush(false, SettingsPath);
    }
}

std::string FBCEditorConfigStore::ToNative(const FString& Value)
{
    FTCHARToUTF8 Converted(*Value);
    return std::string(Converted.Get(), Converted.Length());
}

FString FBCEditorConfigStore::FromNative(const std::string& Value)
{
    return FString(UTF8_TO_TCHAR(Value.c_str()));
}

bool FBCEditorConfigStore::Save(const FBCEditorAppCredentials& App, const TArray<FBCEditorAppCredentials>& ChildApps,
    const FString& ServerUrl, FString& OutError)
{
    if (App.AppId.IsEmpty())
    {
        OutError = TEXT("Pick an app first.");
        return false;
    }

    braincloud::AppCredentials NativeApp = ToNativeApp(App);
    std::vector<braincloud::AppCredentials> NativeChildApps;
    for (const FBCEditorAppCredentials& Child : ChildApps)
    {
        NativeChildApps.push_back(ToNativeApp(Child));
    }

    const bool bSaved = Write(NativeApp, NativeChildApps, ToNative(ServerUrl), nullptr, OutError);

    Wipe(NativeApp.secret);
    for (braincloud::AppCredentials& Child : NativeChildApps)
    {
        Wipe(Child.secret);
    }

    if (!bSaved)
    {
        return false;
    }

    RemoveOldSettings(true);
    UE_LOG(LogTemp, Log, TEXT("brainCloud app %s saved to %s"), *App.AppId, *FBCConfigStore::GetConfigPath());
    return true;
}

bool FBCEditorConfigStore::SaveServerUrl(const FString& ServerUrl)
{
    return FPaths::FileExists(FBCConfigStore::GetConfigPath()) &&
        braincloud::ConfigWriter::WriteSettings(NativeConfigPath(), ToNative(ServerUrl), std::string());
}

bool FBCEditorConfigStore::Resolve(FBCStoredCredentials& Out)
{
    if (!FPaths::FileExists(FBCConfigStore::GetConfigPath()))
    {
        return FBCConfigStore::ResolveLegacy(Out);
    }

    // Ids and names only: a missing or other tuning value shows in the Build Tuning row. Older formats read as unset.
    braincloud::AppName App;
    std::vector<braincloud::AppName> Children;
    std::string ServerUrl;
    std::string Version;
    if (!braincloud::ConfigWriter::ReadAppNames(NativeConfigPath(), App, Children) ||
        !braincloud::ConfigWriter::ReadSettings(NativeConfigPath(), ServerUrl, Version))
    {
        return false;
    }

    Out = FBCStoredCredentials();
    Out.AppId = FromNative(App.appId);
    Out.AppName = FromNative(App.appName);
    Out.ServerUrl = FromNative(ServerUrl);
    Out.Version = FromNative(Version);
    for (const braincloud::AppName& Child : Children)
    {
        FBCStoredChildApp Stored;
        Stored.AppId = FromNative(Child.appId);
        Stored.AppName = FromNative(Child.appName);
        Out.ChildApps.Add(Stored);
    }
    return true;
}

FString FBCEditorConfigStore::ReadSecret(const FString& AppId)
{
    std::string Secret;
    std::vector<uint8_t> Tuning;
    const bool bRead = FPaths::FileExists(FBCConfigStore::GetConfigPath()) && ReadTuning(Tuning) &&
        braincloud::ConfigWriter::ReadSecret(NativeConfigPath(), ToNative(AppId), Tuning, Secret);
    Wipe(Tuning);
    if (!bRead)
    {
        return FString();
    }
    const FString Result = FromNative(Secret);
    Wipe(Secret);
    return Result;
}

EBCConfigState FBCEditorConfigStore::DetectState()
{
    if (!FPaths::FileExists(FBCConfigStore::GetConfigPath()))
    {
        return FBCConfigStore::DetectState();
    }
    FBCStoredCredentials Stored;
    return Resolve(Stored) ? EBCConfigState::Ready : EBCConfigState::None;
}

FString FBCEditorConfigStore::ResolveAppId()
{
    FBCStoredCredentials Stored;
    Resolve(Stored);
    return Stored.AppId;
}

FString FBCEditorConfigStore::ResolveServerUrl()
{
    FBCStoredCredentials Stored;
    Resolve(Stored);
    return Stored.ServerUrl;
}

TArray<FString> FBCEditorConfigStore::ResolveChildAppIds()
{
    FBCStoredCredentials Stored;
    Resolve(Stored);
    TArray<FString> Ids;
    for (const FBCStoredChildApp& Child : Stored.ChildApps)
    {
        Ids.Add(Child.AppId);
    }
    return Ids;
}

FString FBCEditorConfigStore::GetTuningPath()
{
    return FPaths::Combine(FPaths::GameSourceDir(), TuningModuleName(), GTuningFilename);
}

FBCTuningStatus FBCEditorConfigStore::GetTuningStatus()
{
    FBCTuningStatus Status;
    std::vector<uint8_t> Tuning;
    Status.bPresent = ReadTuning(Tuning);
    Status.bMatches = Status.bPresent && FPaths::FileExists(FBCConfigStore::GetConfigPath()) &&
        braincloud::ConfigWriter::Verify(NativeConfigPath(), Tuning);
    Wipe(Tuning);

    const FString Module = TuningModuleName();
    FString BuildRules;
    FFileHelper::LoadFileToString(BuildRules, *FPaths::Combine(FPaths::GameSourceDir(), Module, Module + TEXT(".Build.cs")));
    Status.bModuleLinksPlugin = BuildRules.Contains(TEXT("\"BCClientPlugin\""));
    return Status;
}

FString FBCEditorConfigStore::ReadTuningHex()
{
    std::vector<uint8_t> Tuning;
    if (!ReadTuning(Tuning))
    {
        return FString();
    }
    const FString Hex = FromNative(braincloud::ConfigWriter::TuningHex(Tuning));
    Wipe(Tuning);
    return Hex;
}

bool FBCEditorConfigStore::RegenerateTuning(FString& OutError)
{
    braincloud::AppCredentials App;
    std::vector<braincloud::AppCredentials> Children;
    std::string ServerUrl;
    if (!ReadAll(App, Children, ServerUrl, OutError))
    {
        return false;
    }
    std::vector<uint8_t> Tuning = braincloud::ConfigWriter::NewTuning();
    const bool bWrote = Write(App, Children, ServerUrl, &Tuning, OutError);
    Wipe(Tuning);
    Wipe(App.secret);
    for (braincloud::AppCredentials& Child : Children)
    {
        Wipe(Child.secret);
    }
    return bWrote;
}

bool FBCEditorConfigStore::UseTuning(const FString& Hex, FString& OutError)
{
    std::vector<uint8_t> Tuning;
    if (!braincloud::ConfigWriter::ParseTuningHex(ToNative(Hex), Tuning))
    {
        OutError = FString::Printf(TEXT("The tuning value must be %d hex characters."), (int32)braincloud::ConfigWriter::kTuningLength * 2);
        return false;
    }

    // The value the configuration was written with: only the source needs restoring.
    if (FPaths::FileExists(FBCConfigStore::GetConfigPath()) && braincloud::ConfigWriter::Verify(NativeConfigPath(), Tuning))
    {
        const FString TuningPath = GetTuningPath();
        const bool bSaved = FPaths::DirectoryExists(FPaths::GetPath(TuningPath)) &&
            FFileHelper::SaveStringToFile(FromNative(braincloud::ConfigWriter::TuningSource(Tuning)), *TuningPath);
        Wipe(Tuning);
        if (!bSaved)
        {
            OutError = TEXT("Could not save. Check the project folder can be written to.");
            return false;
        }
        EnsureIgnored(TuningPath);
        GNotice = TEXT("Updated the tuning value. Rebuild the game (or restart the editor) before playing.");
        return true;
    }

    braincloud::AppCredentials App;
    std::vector<braincloud::AppCredentials> Children;
    std::string ServerUrl;
    bool bUsed = ReadAll(App, Children, ServerUrl, OutError) && Write(App, Children, ServerUrl, &Tuning, OutError);
    Wipe(Tuning);
    Wipe(App.secret);
    for (braincloud::AppCredentials& Child : Children)
    {
        Wipe(Child.secret);
    }
    return bUsed;
}

FString FBCEditorConfigStore::TakeNotice()
{
    FString Notice = GNotice;
    GNotice.Empty();
    return Notice;
}

bool FBCEditorConfigStore::MigrateLegacy(FString& OutError)
{
    if (FBCConfigStore::DetectState() != EBCConfigState::Legacy)
    {
        OutError = TEXT("No plain text credentials to migrate.");
        return false;
    }

    const FString SettingsPath = FBCConfigStore::GetSettingsPath();
    GConfig->LoadFile(SettingsPath);
    auto Read = [&SettingsPath](const TCHAR* Key)
    {
        FString Value;
        GConfig->GetString(GCredentialsSection, Key, Value, SettingsPath);
        return Value;
    };

    FBCEditorAppCredentials App;
    App.AppId = Read(TEXT("AppId"));
    App.AppSecret = Read(TEXT("AppSecret"));

    TArray<FBCEditorAppCredentials> ChildApps;
    FBCEditorAppCredentials Child;
    Child.AppId = Read(TEXT("ChildAppId"));
    Child.AppSecret = Read(TEXT("ChildAppSecret"));
    if (!Child.AppId.IsEmpty() && !Child.AppSecret.IsEmpty())
    {
        ChildApps.Add(Child);
    }

    if (!Save(App, ChildApps, Read(TEXT("ServerUrl")), OutError))
    {
        return false;
    }

    UE_LOG(LogTemp, Log, TEXT("Moved the plain text brainCloud credentials for app %s to %s."), *App.AppId, *FBCConfigStore::GetConfigPath());
    return true;
}

void FBCEditorConfigStore::Clear()
{
    IFileManager::Get().Delete(*FBCConfigStore::GetConfigPath(), false, false, true);
    RemoveOldSettings(true);
}
