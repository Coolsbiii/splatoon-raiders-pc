// A stand-in for the Steamworks SDK, for tests/steam_search_test.cpp: written from what spr_steam_bridge.cpp calls, with
// nothing of Valve's in it. The test sets up `fake` and answers the joins itself. Nothing here reaches Steam.
#pragma once
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

using uint64 = uint64_t;
using AppId_t = uint32_t;
using SteamAPICall_t = uint64_t;
constexpr SteamAPICall_t k_uAPICallInvalid = 0;

// Lobbies are the numbers from 9000, people the ones below.
struct CSteamID {
    uint64_t v = 0;
    CSteamID() = default;
    CSteamID(uint64_t x) : v(x) {}
    uint64_t ConvertToUint64() const { return v; }
    bool IsValid() const { return v != 0; }
    bool IsLobby() const { return v >= 9000; }
    bool BIndividualAccount() const { return v && v < 9000; }
    bool operator==(const CSteamID &o) const { return v == o.v; }
    bool operator!=(const CSteamID &o) const { return v != o.v; }
};

enum ELobbyType { k_ELobbyTypeFriendsOnly, k_ELobbyTypePrivate };
enum EResult { k_EResultOK = 1 };
enum { k_EFriendFlagImmediate = 4 };
enum { k_EFriendRelationshipFriend = 3 };
enum { k_EChatRoomEnterResponseSuccess = 1 };

struct LobbyCreated_t { EResult m_eResult; uint64_t m_ulSteamIDLobby; };
struct LobbyEnter_t { uint32_t m_EChatRoomEnterResponse; uint64_t m_ulSteamIDLobby; };
struct LobbyDataUpdate_t { uint64_t m_ulSteamIDLobby; };
struct LobbyChatUpdate_t { uint64_t m_ulSteamIDLobby; };
struct GameLobbyJoinRequested_t { CSteamID m_steamIDLobby; };
struct CGameID { AppId_t app = 0; AppId_t AppID() const { return app; } };
struct FriendGameInfo_t { CGameID m_gameID; CSteamID m_steamIDLobby; };

struct FakeLobby {
    CSteamID owner;
    std::vector<uint64_t> members;
    std::map<std::string, std::string> data;
};
struct FakeWorld {
    std::vector<uint64_t> friends, joins, leaves;
    std::map<uint64_t, uint64_t> playing;      // a friend's lobby
    std::map<uint64_t, FakeLobby> lobbies;
    bool late_data = false;                    // GetLobbyData knows nothing before RequestLobbyData
    bool asked = false;
};
inline FakeWorld fake;

#define STEAM_CALLBACK(Class, name, Type) public: void name(Type *pParam)
template <class C, class T> struct CCallResult {
    bool active = false;
    C *object = nullptr;
    void (C::*call)(T *, bool) = nullptr;
    static CCallResult *&last() { static CCallResult *p; return p; }
    void Set(SteamAPICall_t, C *o, void (C::*f)(T *, bool)) { active = true, object = o, call = f, last() = this; }
    void Cancel() { active = false; }
    bool IsActive() const { return active; }
    void fire(T *t) { active = false; (object->*call)(t, false); }
};

struct FakeMatchmaking {
    SteamAPICall_t CreateLobby(ELobbyType, int) { return 1; }
    SteamAPICall_t JoinLobby(CSteamID l) {
        fake.joins.push_back(l.v);
        fake.lobbies[l.v].members.push_back(1);
        return 2;
    }
    void LeaveLobby(CSteamID l) { fake.leaves.push_back(l.v); }
    bool RequestLobbyData(CSteamID) { return fake.asked = true; }
    int GetNumLobbyMembers(CSteamID l) { return static_cast<int>(fake.lobbies[l.v].members.size()); }
    CSteamID GetLobbyMemberByIndex(CSteamID l, int i) { return fake.lobbies[l.v].members[static_cast<size_t>(i)]; }
    CSteamID GetLobbyOwner(CSteamID l) { return fake.lobbies[l.v].owner; }
    const char *GetLobbyData(CSteamID l, const char *k) {
        return fake.late_data && !fake.asked ? "" : fake.lobbies[l.v].data[k].c_str();
    }
    bool SetLobbyData(CSteamID l, const char *k, const char *v) { fake.lobbies[l.v].data[k] = v; return true; }
};
struct FakeFriends {
    int GetFriendCount(int) { return static_cast<int>(fake.friends.size()); }
    CSteamID GetFriendByIndex(int i, int) { return fake.friends[static_cast<size_t>(i)]; }
    bool GetFriendGamePlayed(CSteamID f, FriendGameInfo_t *out) {
        auto it = fake.playing.find(f.v);
        if (it == fake.playing.end()) return false;
        out->m_gameID.app = 480;
        out->m_steamIDLobby = CSteamID(it->second);
        return true;
    }
    int GetFriendRelationship(CSteamID p) {
        for (uint64_t f : fake.friends) if (f == p.v) return k_EFriendRelationshipFriend;
        return 0;
    }
    void ActivateGameOverlayInviteDialog(CSteamID) {}
};
struct FakeUtils { AppId_t GetAppID() { return 480; } bool IsOverlayEnabled() { return true; } };
struct FakeUser { bool BLoggedOn() { return true; } CSteamID GetSteamID() { return CSteamID(1); } };
inline FakeMatchmaking *SteamMatchmaking() { static FakeMatchmaking m; return &m; }
inline FakeFriends *SteamFriends() { static FakeFriends m; return &m; }
inline FakeUtils *SteamUtils() { static FakeUtils m; return &m; }
inline FakeUser *SteamUser() { static FakeUser m; return &m; }
inline bool SteamAPI_Init() { return true; }
inline void SteamAPI_Shutdown() {}
inline void SteamAPI_RunCallbacks() {}

struct SteamNetworkingIdentity {
    uint64_t v = 0;
    void SetSteamID64(uint64_t x) { v = x; }
    uint64_t GetSteamID64() const { return v; }
};
struct SteamNetworkingMessage_t {
    SteamNetworkingIdentity m_identityPeer;
    void *m_pData;
    int m_cbSize;
    void Release() {}
};
struct SteamNetworkingMessagesSessionRequest_t { SteamNetworkingIdentity m_identityRemote; };
struct SteamNetConnectionInfo_t { SteamNetworkingIdentity m_identityRemote; };
struct SteamNetworkingMessagesSessionFailed_t { SteamNetConnectionInfo_t m_info; };
enum { k_nSteamNetworkingSend_UnreliableNoDelay = 1 };
struct FakeMessages {
    void CloseSessionWithUser(const SteamNetworkingIdentity &) {}
    void AcceptSessionWithUser(const SteamNetworkingIdentity &) {}
    int SendMessageToUser(const SteamNetworkingIdentity &, const void *, uint32_t, int, int) { return 1; }
    int ReceiveMessagesOnChannel(int, SteamNetworkingMessage_t **, int) { return 0; }
};
inline FakeMessages *SteamNetworkingMessages() { static FakeMessages m; return &m; }

enum ESteamNetworkingConfigDataType { k_ESteamNetworkingConfig_Int32 = 1 };
enum { k_ESteamNetworkingConfig_P2P_Transport_ICE_Enable = 104, k_ESteamNetworkingConfig_Global = 1, k_ESteamNetworkingGetConfigValue_OK = 1 };
struct ISteamNetworkingUtils {
    int GetConfigValue(int, int, int, ESteamNetworkingConfigDataType *type, void *value, size_t *size) {
        *type = k_ESteamNetworkingConfig_Int32;
        *static_cast<int *>(value) = 0;
        *size = sizeof(int);
        return k_ESteamNetworkingGetConfigValue_OK;
    }
    bool SetGlobalConfigValueInt32(int, int) { return true; }
    void InitRelayNetworkAccess() {}
};
inline ISteamNetworkingUtils *SteamNetworkingUtils() { static ISteamNetworkingUtils m; return &m; }
