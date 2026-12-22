/* Copyright © 2026 BestProject Team */
#ifndef GAME_CLIENT_COMPONENTS_BESTCLIENT_VOICE_VOICE_H
#define GAME_CLIENT_COMPONENTS_BESTCLIENT_VOICE_VOICE_H

#include "protocol.h"

#include <base/net.h>
#include <base/types.h>
#include <base/vmath.h>

#include <engine/console.h>
#include <engine/shared/host_lookup.h>

#include <game/client/component.h>
#include <game/client/lineinput.h>
#include <game/client/ui.h>

#include <SDL_audio.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct OpusEncoder;
struct OpusDecoder;
class IHttpRequest;

namespace BestClientVoice
{
	template<size_t Capacity>
	class CFixedSampleRingBuffer
	{
	public:
		size_t PushBack(const int16_t *pData, size_t Count);
		size_t PopFront(int16_t *pDst, size_t Count);
		size_t DiscardFront(size_t Count);
		size_t Size() const;
		void Clear();

	private:
		std::array<int16_t, Capacity> m_aData = {};
		size_t m_Head = 0;
		size_t m_Size = 0;
	};
}

class CVoiceChat : public CComponent
{
public:
	int Sizeof() const override { return sizeof(*this); }

	struct SModPlayer
	{
		uint16_t m_SessionId = 0;
		int16_t m_GameClientId = -1;
		std::string m_Name;
		bool m_IsMuted = false;
	};
	bool IsVoiceRegistered() const { return m_Registered; }
	bool IsVoiceModAuthed() const { return m_ModAuthed; }
	bool IsVoiceModAuthFailed() const { return m_ModAuthFailed; }
	bool IsVoiceModAuthPending() const { return m_ModAuthPending; }
	const std::vector<SModPlayer> &GetVoiceModPlayers() const { return m_vModPlayers; }
	void VoiceModAuth(const char *pKey);
	void VoiceModRefresh() { SendModPlayerListReq(); }
	void VoiceModMute(uint16_t SessionId, bool Mute) { SendModMuteReq(SessionId, Mute); }

	void OnConsoleInit() override;
	void OnReset() override;
	void OnStateChange(int NewState, int OldState) override;
	void OnUpdate() override;
	void OnRelease() override;
	void OnRender() override;
	bool OnCursorMove(float x, float y, IInput::ECursorType CursorType) override;
	bool OnInput(const IInput::CEvent &Event) override;
	void OnShutdown() override;
	bool IsClientTalking(int ClientId) const;
	bool IsNameMuted(const char *pName) const;
	int GetNameVolumePercent(const char *pName) const;
	std::optional<int> GetClientVolumePercent(int ClientId) const;
	void SetClientVolumePercent(int ClientId, int VolumePercent);
	void RenderHudTalkingIndicator(float HudWidth, float HudHeight, bool ForcePreview = false);
	void RenderHudMuteStatusIndicator(float HudWidth, float HudHeight, bool ForcePreview = false);
	CUIRect GetHudTalkingIndicatorRect(float HudWidth, float HudHeight, bool ForcePreview = false) const;
	CUIRect GetHudMuteStatusIndicatorRect(float HudWidth, float HudHeight, bool ForcePreview = false) const;
	void RenderMenuPanel(const CUIRect &View);
	void RenderMenuSettingsBlock(const CUIRect &View, float RevealPhase = 1.0f);
	float GetMenuSettingsBlockHeight(float RevealPhase = 1.0f) const;
	void RenderMenuControlBinds(const CUIRect &View);
	void RenderMenuPanelToggleBind(const CUIRect &View);
	bool TryHandleChatCommand(const char *pLine);

	void RequestSoundboardDeleteConfirm(int Index);
	void ConfirmSoundboardDelete();
	void CancelSoundboardDelete();
	bool IsSoundboardDeleteLocal() const { return m_SoundboardDeleteIsLocal; }

private:
	enum class ESoundboardItemSource
	{
		REMOTE = 0,
		LOCAL_VOICE_RECORD,
	};
	enum ERuntimeState
	{
		RUNTIME_STOPPED = 0,
		RUNTIME_STARTING,
		RUNTIME_REGISTERED,
		RUNTIME_STALE,
		RUNTIME_RECONNECTING,
	};

	struct STalkingEntry
	{
		int m_ClientId = -1;
		uint16_t m_PeerId = 0;
		bool m_IsLocal = false;
	};

	struct CRemotePeer
	{
		OpusDecoder *m_pDecoder = nullptr;
		BestClientVoice::CFixedSampleRingBuffer<BestClientVoice::FRAME_SIZE * 8> m_DecodedPcm;
		int64_t m_LastReceiveTick = 0;
		int64_t m_LastArrivalTick = 0;
		uint16_t m_LastSequence = 0;
		bool m_HasSequence = false;
		vec2 m_Position = vec2(0.0f, 0.0f);
		int m_Team = 0;
		int64_t m_LastVoiceTick = 0;
		int m_AnnouncedGameClientId = BestClientVoice::INVALID_GAME_CLIENT_ID;
		float m_JitterMs = 0.0f;
		float m_LossEwma = 0.0f;
		int m_ConsecutiveDecodeFails = 0;
	};
	struct CVoiceServerEntry
	{
		std::string m_Name;
		std::string m_Address;
		int m_Flag = 0;
		NETADDR m_Addr = NETADDR_ZEROED;
		bool m_HasAddr = false;
		int m_PingMs = -1;
		uint16_t m_PingToken = 0;
		int64_t m_LastPingSendTick = 0;
		bool m_PingInFlight = false;
	};

	enum class EVoiceNetOpen
	{
		FAILED,
		PENDING,
		READY,
	};

	NETSOCKET m_Socket = nullptr;
	NETSOCKET m_SecondarySocket = nullptr;
	NETSOCKET m_ServerListPingSocket = nullptr;
	NETADDR m_ServerAddr = NETADDR_ZEROED;
	std::shared_ptr<CHostLookup> m_pHostLookup;
	bool m_HasServerAddr = false;
	bool m_Registered = false;
	bool m_SecondaryRegistered = false;
	uint16_t m_ClientVoiceId = 0;
	uint16_t m_SecondaryClientVoiceId = 0;
	int64_t m_LastHelloTick = 0;
	int64_t m_SecondaryLastHelloTick = 0;
	int64_t m_LastServerPacketTick = 0;
	int64_t m_SecondaryLastServerPacketTick = 0;
	int64_t m_LastHeartbeatTick = 0;
	int64_t m_SecondaryLastHeartbeatTick = 0;
	uint16_t m_SendSequence = 0;
	uint16_t m_SecondarySendSequence = 0;
	int m_LastBitrate = -1;
	bool m_HelloResetPending = false;
	bool m_SecondaryHelloResetPending = false;

	bool m_ChallengeActive = false;
	uint8_t m_ChallengeNonce[BestClientVoice::CHALLENGE_NONCE_SIZE] = {};
	std::vector<uint8_t> m_PendingHelloPayload;
	bool m_SecondaryChallengeActive = false;
	uint8_t m_SecondaryChallengeNonce[BestClientVoice::CHALLENGE_NONCE_SIZE] = {};
	std::vector<uint8_t> m_SecondaryPendingHelloPayload;
	ERuntimeState m_RuntimeState = RUNTIME_STOPPED;

	SDL_AudioDeviceID m_CaptureDevice = 0;
	SDL_AudioDeviceID m_PlaybackDevice = 0;
	SDL_AudioSpec m_CaptureSpec = {};
	SDL_AudioSpec m_PlaybackSpec = {};
	OpusEncoder *m_pEncoder = nullptr;

	BestClientVoice::CFixedSampleRingBuffer<BestClientVoice::SAMPLE_RATE * 2> m_CapturePcm;
	BestClientVoice::CFixedSampleRingBuffer<BestClientVoice::SAMPLE_RATE * 2> m_MicMonitorPcm;
	std::unordered_map<uint16_t, CRemotePeer> m_Peers;
	std::unordered_map<uint16_t, int> m_PeerVolumePercent;
	std::unordered_set<std::string> m_MutedNameKeys;
	std::unordered_map<std::string, int> m_NameVolumePercent;
	char m_aLastMutedNames[512] = {};
	char m_aLastPersistedMutedNames[512] = {};
	char m_aLastNameVolumes[512] = {};
	bool m_MutedNamesLoadedFromFile = false;
	bool m_PushToTalkPressed = false;
	int64_t m_AutoActivationUntilTick = 0;
	float m_MicLevel = 0.0f;
	float m_MicLevelTarget = 0.0f;
	bool m_MicLevelVisible = false;
	float m_MicLimiterGain = 1.0f;
	float m_AutoNsNoiseFloor = 0.0f;
	float m_AutoNsGate = 1.0f;
	float m_AutoHpfPrevIn = 0.0f;
	float m_AutoHpfPrevOut = 0.0f;
	float m_AutoCompEnv = 0.0f;
	bool m_WasTransmitActive = false;
	char m_aLastServerAddr[128] = "";
	int64_t m_LastStartAttempt = 0;
	int64_t m_LastEncoderTuneTick = 0;
	int m_LastEncoderLossPerc = -1;
	int m_LastEncoderFec = -1;
	bool m_PlaybackQueueErrorLogged = false;
	int64_t m_LastServerListPingSweepTick = 0;
	int64_t m_LastServerListAutoFetchTick = 0;
	int64_t m_LastActiveTick = 0;
	int64_t m_LastProcessNetworkTick = 0;
	int64_t m_LastProcessCaptureTick = 0;
	int64_t m_LastPerfReportTick = 0;
	int64_t m_LastUpdateCostTick = 0;
	int64_t m_MaxUpdateCostTick = 0;
	int64_t m_TotalUpdateCostTick = 0;
	int64_t m_UpdateSamples = 0;
	int m_LastInputDevice = -2;
	int m_LastOutputDevice = -2;
	std::vector<CVoiceServerEntry> m_vServerEntries;
	std::vector<CButtonContainer> m_ServerRowButtons;
	std::shared_ptr<IHttpRequest> m_pServerListTask = nullptr;
	std::string m_AdvertisedRoomKey;
	std::string m_AdvertisedPlayerName;
	int m_AdvertisedGameClientId = BestClientVoice::INVALID_GAME_CLIENT_ID - 1;
	int m_AdvertisedTeam = std::numeric_limits<int>::min();
	CUuid m_ClientInstanceId = UUID_ZEROED;
	uint8_t m_LinkToken[BestClientVoice::LINK_TOKEN_SIZE] = {};
	bool m_HasLinkToken = false;
	bool m_OfficialRejected = false;
	int64_t m_LastUnofficialNoticeTick = 0;
	std::string m_SecondaryAdvertisedRoomKey;
	std::string m_SecondaryAdvertisedPlayerName;
	int m_SecondaryAdvertisedGameClientId = BestClientVoice::INVALID_GAME_CLIENT_ID - 1;
	int m_SecondaryAdvertisedTeam = std::numeric_limits<int>::min();
	CUuid m_SecondaryClientInstanceId = UUID_ZEROED;
	float m_EnableYourGroupRevealPhase = 0.0f;
	bool m_LastUseTeam0Mode = false;
	bool m_LastEnableYourGroup = false;

	bool m_ModAuthed = false;
	bool m_ModAuthFailed = false;
	bool m_ModAuthPending = false;
	std::string m_PendingModKey;
	bool m_IsMutedByMod = false;
	int64_t m_MutedByModNotifyTick = 0;
	std::vector<SModPlayer> m_vModPlayers;
	int64_t m_LastModPlayerListReqTick = 0;

	std::vector<uint16_t> m_vSortedPeerIds;
	std::vector<uint16_t> m_vVisibleMemberPeerIds;
	std::vector<STalkingEntry> m_vTalkingEntries;
	std::unordered_map<uint16_t, int> m_PeerResolvedClientIds;
	bool m_PeerListDirty = true;
	bool m_SnapMappingDirty = true;
	bool m_TalkingStateDirty = true;
	bool m_MutedListDirty = false;
	int64_t m_LastMuteSaveTime = 0;
	CUi::SDropDownState m_InputDeviceDropDownState;
	CUi::SDropDownState m_OutputDeviceDropDownState;

	CButtonContainer m_EnableVoiceButton;
	CButtonContainer m_InGameOnlyButton;
	CButtonContainer m_UseTeam0Button;
	CButtonContainer m_EnableYourGroupButton;
	CButtonContainer m_RadiusFilterButton;
	CButtonContainer m_MicCheckButton;
	CButtonContainer m_ReloadServerListButton;

	void StartVoice();
	void StopVoice();
	bool ShouldStartVoicePipeline(bool Online) const;
	bool ShouldKeepVoicePipelineActive() const;
	bool ShouldUseSecondaryTeamConnection() const;
	bool HasPendingPlaybackAudio() const;
	bool IsHostLookupPending() const;
	void ResetFailedHostLookup();
	EVoiceNetOpen OpenNetworking();
	bool OpenSecondaryNetworking();
	void CloseNetworking();
	void CloseSecondaryNetworking();
	bool OpenAudioDevices();
	void CloseAudioDevices();
	bool CreateEncoder();
	void DestroyEncoder();
	void TuneEncoderForNetwork();
	void ClearPeerState();
	void SendHello();
	void SendHelloSecondary();
	void SendHelloResponse(NETSOCKET Socket, const uint8_t *pNonce, const std::vector<uint8_t> &vHelloPayload);
	void SendGoodbye();
	void SendGoodbyeSecondary();
	void SendVoiceFrame(const uint8_t *pOpusData, int OpusSize, int Team, vec2 Position);
	void SendVoiceFrameSecondary(const uint8_t *pOpusData, int OpusSize, int Team, vec2 Position);
	void ProcessNetwork();
	void ProcessSecondaryNetwork();
	void ProcessVoiceRelayPacket(const uint8_t *pRawData, int DataSize, int Offset, uint16_t SelfVoiceId);
	void ProcessServerListPing();
	void ProcessCapture();
	void ProcessPlayback();
	void CleanupPeers();
	bool ShouldTransmit() const;
	void NotifyUnofficialTalkAttempt();
	bool IsInGameOnlyBlocked() const;
	int LocalTeam() const;
	int LocalVoiceTeam() const;
	int LocalOwnVoiceTeam() const;
	bool IsUseTeam0Mode() const;
	bool IsEnableYourGroupMode() const;
	bool IsVoiceTeamAudible(int Team) const;
	vec2 LocalPosition() const;
	std::string CurrentRoomKey() const;
	int LocalGameClientId() const;
	void BeginReconnect();
	void InvalidatePeerCaches(bool MappingDirty = true, bool TalkingDirty = true);
	void RefreshPeerCaches();
	void RefreshPeerMappingCache();
	void RefreshTalkingCache();
	int ResolvePeerClientId(const CRemotePeer &Peer) const;
	bool ShouldShowPeerInMembers(const CRemotePeer &Peer) const;
	float ComputePeerGain(const CRemotePeer &Peer) const;
	bool IsRadiusFilterEnabled() const;
	float RadiusFilterDistanceUnits() const;
	bool IsPositionWithinRadiusFilter(vec2 Position) const;
	void FetchServerList();
	void FinishServerList();
	void ResetServerListTask();
	void StartServerListPings();
	void CloseServerListPingSocket();
	void LoadMutedNamesFromFile();
	void SaveMutedNamesToFile();
	void SyncNameLists();
	std::string EffectiveServerAddress() const;
	const char *EffectiveServerLabel() const;
	bool IsManagedServerConfig() const;
	uint64_t CurrentHelloAuthTimestamp() const;

	void SendModPlayerListReq();
	void SendModMuteReq(uint16_t SessionId, bool Mute);

	std::unordered_map<uint16_t, CButtonContainer> m_PeerVolumeSliderButtons;
	float m_VadNoiseFloor = 0.0f;
	float m_VadSpeechScore = 0.0f;
	float m_VadLastActivationLevel = 0.0f;
	bool m_WasEnabled = false;
	bool m_PanelActive = false;
	bool m_SoundboardPanelActive = false;
	bool m_SoundboardPanelRestoreAfterDeleteConfirm = false;
	bool m_DeactivateMenusAfterDeleteConfirm = false;
	bool m_MouseUnlocked = false;
	std::optional<vec2> m_LastMousePos;
	int m_ActiveSection = 0;
	std::vector<std::string> m_vOnlineServers;
	int m_SelectedServerIndex = -1;
	CLineInputBuffered<128> m_ModKeyInput;
	std::vector<CButtonContainer> m_vModMuteButtons;

	CButtonContainer m_SectionRoomButton;
	CButtonContainer m_SectionMembersButton;
	CButtonContainer m_SectionSettingsButton;
	CButtonContainer m_SectionModButton;
	CButtonContainer m_ClosePanelButton;
	CButtonContainer m_ModAuthButton;
	CButtonContainer m_ModRefreshButton;
	CButtonContainer m_MicMuteButton;
	CButtonContainer m_HeadphonesMuteButton;
	CButtonContainer m_ActivationModeButton;
	CButtonContainer m_ReconnectButton;
	CButtonContainer m_DisconnectButton;
	CButtonContainer m_PttBindReaderButton;
	CButtonContainer m_PttBindClearButton;
	CButtonContainer m_PanelBindReaderButton;
	CButtonContainer m_PanelBindClearButton;
	CButtonContainer m_SoundboardPanelBindReaderButton;
	CButtonContainer m_SoundboardPanelBindClearButton;
	CButtonContainer m_MicMuteBindReaderButton;
	CButtonContainer m_MicMuteBindClearButton;
	CButtonContainer m_HeadphonesMuteBindReaderButton;
	CButtonContainer m_HeadphonesMuteBindClearButton;
	CButtonContainer m_SoundboardClosePanelButton;
	std::vector<CButtonContainer> m_vSoundboardItemButtons;
	std::vector<CButtonContainer> m_vSoundboardItemDeleteButtons;
	int m_SoundboardDeleteConfirmIndex = -1;
	bool m_SoundboardDeleteIsLocal = false;
	std::shared_ptr<IHttpRequest> m_pSoundboardDeleteTask;
	int m_SoundboardDeleteTaskIndex = -1;
	CButtonContainer m_SoundboardDeleteConfirmBtn;
	CButtonContainer m_SoundboardDeleteCancelBtn;

	struct SSoundboardItem
	{
		ESoundboardItemSource m_Source = ESoundboardItemSource::REMOTE;
		std::string m_Id;
		std::string m_Title;
		std::string m_Url;
		std::string m_OwnerId;
		std::string m_OwnerName;
		std::string m_Scope;
		int m_DurationMs = 0;
		char m_aLocalPath[IO_MAX_PATH_LENGTH] = "";
	};
	struct SVoiceRecordSession
	{
		int m_TargetClientId = -1;
		bool m_Active = false;
		bool m_WasTalking = false;
		std::vector<int16_t> m_vPcm;
	};
	struct SSoundboardCachedAudio
	{
		std::vector<int16_t> m_vPcm;
		bool m_Loaded = false;
		bool m_Loading = false;
		bool m_Error = false;
		int m_PendingPlayToVoice = 0;
		int m_PendingPlayLocal = 0;
		std::shared_ptr<IHttpRequest> m_pTask;
	};
	struct SSoundboardPlayInstance
	{
		std::vector<int16_t> m_vPcm;
		size_t m_LocalPlayQueued = 0;
		size_t m_VoiceInjectPos = 0;
		bool m_SendToVoice = false;
		int m_ItemIndex = -1;
		int64_t m_StartTick = 0;
	};
	std::vector<SSoundboardItem> m_vSoundboardItems;
	std::unordered_map<std::string, bool> m_SoundboardGroupExpanded;
	std::unordered_map<std::string, CButtonContainer> m_SoundboardGroupButtons;
	std::shared_ptr<IHttpRequest> m_pSoundboardListTask;
	int m_SoundboardLoadState = 0;
	std::unordered_map<int, SSoundboardCachedAudio> m_SoundboardAudioCache;
	std::vector<SSoundboardPlayInstance> m_vSoundboardPlayInstances;
	enum class ESoundboardUploadState { IDLE = 0, UPLOADING, DONE, ERROR };
	struct SSoundboardUploadState
	{
		ESoundboardUploadState m_State = ESoundboardUploadState::IDLE;
		std::shared_ptr<IHttpRequest> m_pTask;
		char m_aError[128] = {};
		char m_aTitleBuf[128] = {};
		char m_aPathBuf[512] = {};
	};
	SSoundboardUploadState m_SoundboardUpload;
	SVoiceRecordSession m_VoiceRecord;
	CButtonContainer m_SoundboardUploadButton;
	CButtonContainer m_SoundboardBrowseFileButton;
	CButtonContainer m_SoundboardUploadRefreshButton;

	bool HasRecentVoiceActivity(int64_t Now) const;
	void SetPanelActive(bool Active);
	void SetSoundboardPanelActive(bool Active);
	void SetUiMousePos(vec2 Pos);
	void RenderPanel(const CUIRect &Screen, bool ShowCloseButton);
	void RenderSoundboardPanel(const CUIRect &Screen);
	void RenderServersSection(CUIRect View);
	void RenderMembersSection(CUIRect View);
	void RenderSettingsSection(CUIRect View);
	void RenderModSection(CUIRect View);
	std::vector<uint16_t> SortedPeerIds() const;
	void FetchSoundboardList();
	void FinishSoundboardList();
	void ReloadLocalVoiceRecordItems();
	void StartSoundboardItemDownload(int Index);
	void StartSoundboardItemDelete(int Index);
	void TickSoundboardDelete();
	void TickSoundboard();
	void PlaySoundboardItem(int Index, bool SendToVoice);
	void StopSoundboard();
	void ProcessSoundboardVoiceInject();
	bool IsSoundboardItemPlaying(int ItemIndex) const;
	void StartSoundboardUpload();
	void TickSoundboardUpload();
	static bool TryDecodeWav(const uint8_t *pData, int DataSize, int NativeSampleRate, int NativeChannels, std::vector<int16_t> &vPcmOut);
	void ArmVoiceRecord(int ClientId);
	void CancelVoiceRecord(bool Notify);
	void TickVoiceRecord();
	void AppendVoiceRecordSamples(int ClientId, const int16_t *pSamples, size_t SampleCount);
	void FinalizeVoiceRecord();
	bool SaveVoiceRecordWav(const std::vector<int16_t> &vPcm, const char *pPlayerName, int ClientId, char *pOutTitle, int TitleSize);
	void DeleteLocalVoiceRecordItem(int Index);
	void AppendHelloAuthProof(std::vector<uint8_t> &vPacket) const;
	bool IsUcTeamOverrideMode() const;
	int UcTargetVoiceTeam() const;
	bool IsUcIncludeOwnTeamMode() const;
	void SendModAuthReq();

	static void ConVoiceConnect(IConsole::IResult *pResult, void *pUserData);
	static void ConVoiceDisconnect(IConsole::IResult *pResult, void *pUserData);
	static void ConVoiceStatus(IConsole::IResult *pResult, void *pUserData);
	static void ConToggleVoicePanel(IConsole::IResult *pResult, void *pUserData);
	static void ConKeyVoiceTalk(IConsole::IResult *pResult, void *pUserData);
	static void ConToggleVoiceMicMute(IConsole::IResult *pResult, void *pUserData);
	static void ConToggleVoiceHeadphonesMute(IConsole::IResult *pResult, void *pUserData);
	static void ConToggleVoiceSoundboardPanel(IConsole::IResult *pResult, void *pUserData);
	static void ConRecordVoice(IConsole::IResult *pResult, void *pUserData);
	static void ConRecordVoiceStop(IConsole::IResult *pResult, void *pUserData);
};

#endif
