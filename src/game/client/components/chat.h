/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#ifndef GAME_CLIENT_COMPONENTS_CHAT_H
#define GAME_CLIENT_COMPONENTS_CHAT_H

#include <base/str.h>

#include <engine/console.h>
#include <engine/shared/config.h>
#include <engine/shared/protocol.h>
#include <engine/shared/jobs.h>
#include <engine/shared/ringbuffer.h>
#include <engine/shared/uuid_manager.h>

#include <generated/protocol7.h>

#include <game/client/component.h>
#include <game/client/components/hud_layout.h> // bestclient
#include <game/client/lineinput.h>
#include <game/client/render.h>
#include <game/client/ui.h> // bestclient
#include <game/client/ui_rect.h> // bestclient
#include <game/client/components/bestclient/media_decoder.h>
#include <game/client/components/giphy_browser.h>
#include <game/client/components/uclient/chat_paste_image.h>
#include <game/client/components/uclient/settings_link.h>
#include <game/client/ui_scrollregion.h>

#include <algorithm> // bestclient
#include <memory>
#include <optional> // bestclient
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class CTranslateResponse
{
public:
	bool m_Error = false;
	bool m_Shown = true;
	char m_Text[1024] = "";
	char m_Language[16] = "";
};

constexpr auto SAVES_FILE = "ddnet-saves.txt";
constexpr int CHAT_LINE_LENGTH = MAX_CHAT_LENGTH;

void DrawRoundedMediaPreview(IGraphics *pGraphics, const IGraphics::CTextureHandle &Texture, float X, float Y, float W, float H, float Rounding, float Alpha);

class CChat : public CComponent
{
public:
	enum class EMediaState
	{
		NONE = 0,
		QUEUED,
		LOADING,
		DECODING,
		READY,
		FAILED,
	};
	enum class EMediaKind
	{
		UNKNOWN = 0,
		PHOTO,
		ANIMATED,
		VIDEO,
	};
	struct SRenderRect
	{
		float m_X = 0.0f;
		float m_Y = 0.0f;
		float m_W = 0.0f;
		float m_H = 0.0f;
	};
	class CMediaDecodeJob;
private:
	static constexpr float CHAT_HEIGHT_FULL = 200.0f;
	static constexpr float CHAT_HEIGHT_MIN = 50.0f;
	static constexpr float CHAT_FONTSIZE_WIDTH_RATIO = 2.5f;

	enum
	{
		MAX_LINES = 64,
	};

	CLineInputBuffered<MAX_CHAT_LENGTH> m_Input;
	class CLine
	{
	public:
		CLine();
		void Reset(CChat &This);

		bool m_Initialized;
		int64_t m_Time;
		float m_aYOffset[2];
		int m_ClientId;
		int m_TeamNumber;
		bool m_Team;
		bool m_UClient = false;
		bool m_UClientFromCurrentServer = false;
		bool m_Whisper;
		int m_NameColor;
		char m_aName[64];
		char m_aText[MAX_CHAT_LENGTH];
		bool m_Friend;
		bool m_Highlighted;
		std::optional<ColorRGBA> m_CustomColor;
		// bestclient
		bool m_BcCopyAsLoad = false;
		bool m_BcSavesChat = false;
		// bestclient

		STextContainerIndex m_TextContainerIndex;
		int m_QuadContainerIndex;

		std::shared_ptr<CManagedTeeRenderInfo> m_pManagedTeeRenderInfo;

		float m_TextYOffset;

		int m_TimesRepeated;

		std::shared_ptr<CTranslateResponse> m_pTranslateResponse;
		char m_aDisplayText[MAX_CHAT_LENGTH] = "";
		char m_aMapUrl[512] = "";
		char m_aMapFileName[128] = "";
		int64_t m_MapFileSize = 0;
		std::shared_ptr<class IHttpRequest> m_pMapSizeRequest;
		float m_aMapCardHeight[2] = {};
		SRenderRect m_MapCardRect{};
		bool m_MapCardRectValid = false;
		SRenderRect m_MapDownloadBtnRect{};
		bool m_MapDownloadBtnRectValid = false;

		bool m_HasReply = false;
		int m_ReplyToClientId = -1;
		int m_ReplyMessageIndex = 0;
		char m_aReplyToName[64] = "";
		char m_aReplyPreview[64] = "";
		char m_aReplyQuoteText[MAX_CHAT_LENGTH] = "";
		SRenderRect m_ReplyQuoteRect{};
		bool m_ReplyQuoteRectValid = false;
		float m_ReplyQuoteHeight = 0.0f;
		SRenderRect m_LineRect{};
		bool m_LineRectValid = false;
		SRenderRect m_ReplyButtonRect{};
		bool m_ReplyButtonRectValid = false;
		float m_ReplyButtonAnchorX = 0.0f;
		float m_ReplyButtonAnchorY = 0.0f;
		bool m_ReplyButtonAnchorValid = false;
		float m_MessageFullWidth = 0.0f;

		struct SReaction
		{
			char m_aEmoji[16] = "";
			std::vector<int> m_vReactorClientIds;
			std::vector<std::string> m_vReactorNames;
			std::vector<CUuid> m_vReactorKeys;
		};
		std::vector<SReaction> m_vReactions;
		std::vector<SRenderRect> m_vReactionRects;
		bool m_ReactionRectsValid = false;
		float m_aReactionRowHeight[2] = {};

		CUuid m_UClientMessageId = UUID_ZEROED;
		int m_UClientSeq = 0;
		bool m_UClientMine = false;
		SRenderRect m_ReadLabelRect{};
		bool m_ReadLabelRectValid = false;

		bool m_ServerAnnouncement = false;
		int m_UClientScope = -1;
		char m_aUClientServerAddress[64] = "";
		char m_aUClientRoomName[64] = "";
		char m_aUClientRoomId[64] = "";
		SRenderRect m_ScopeHoverRect{};
		bool m_ScopeHoverRectValid = false;
		float m_aScopeNoteHeight[2] = {0.0f, 0.0f};

		bool m_HasServerJoinLink = false;
		char m_aServerJoinAddress[64] = "";
		char m_aServerJoinServerName[128] = "";
		STextBoundingBox m_ServerJoinBounds{};
		bool m_ServerJoinBoundsValid = false;
		float m_ServerJoinFontSize = 0.0f;

		bool m_HasSettingsLink = false;
		bool m_SettingsLinkMissing = false;
		bool m_SettingsLinkPageOnly = false;
		char m_aSettingsLinkUri[512] = "";
		CUClientSettingsLink::SParsed m_SettingsLinkParsed{};
		float m_aSettingsLinkHeight[2] = {};
		float m_aSettingsLinkWidth[2] = {};
		SRenderRect m_SettingsLinkRect{};
		bool m_SettingsLinkRectValid = false;
		SRenderRect m_SettingsShortcutRect{};
		bool m_SettingsShortcutRectValid = false;
		std::vector<STextBoundingBox> m_vLinkBounds;
		std::vector<std::string> m_vLinks;
		bool m_aUClientHeightApplied[2] = {false, false};
	};

	bool m_PrevScoreBoardShowed;
	bool m_PrevShowChat;
	// bestclient
	float m_PrevHudLayoutX = -10000.0f;
	float m_PrevHudLayoutY = -10000.0f;
	int m_PrevHudLayoutScale = -1;
	bool m_PrevHudLayoutEnabled = true;
	bool m_PrevModeActive = false;
	// bestclient

	CLine m_aLines[MAX_LINES];
	int m_CurrentLine;
	// bestclient
	float m_BacklogScrollOffset = 0.0f;
	float m_BacklogScrollOffsetChange = 0.0f;
	float m_ChatMaxScrollOffset = 0.0f;
	bool m_ScrollbarDragging = false;
	float m_ScrollbarDragOffset = 0.0f;
	int m_ActionLineIndex = -1;
	vec2 m_ActionMenuPos = vec2(0.0f, 0.0f);
	// bestclient

	enum
	{
		// client IDs for special messages
		CLIENT_MSG = -2,
		SERVER_MSG = -1,
	};

	enum
	{
		MODE_NONE = 0,
		MODE_ALL,
		MODE_TEAM,
		MODE_UCLIENT,
	};

	enum
	{
		CHAT_SERVER = 0,
		CHAT_HIGHLIGHT,
		CHAT_CLIENT,
		CHAT_NUM,
	};

	int m_Mode;
	static constexpr int TEAM_UCLIENT = 4;
	bool m_SavedInputPending = false;
	char m_aSavedInputText[256] = "";
	// bestclient
	std::optional<vec2> m_LastMousePos;
	// bestclient
	bool m_Show;
	bool m_CompletionUsed;
	int m_CompletionChosen;
	char m_aCompletionBuffer[MAX_CHAT_LENGTH];
	int m_PlaceholderOffset;
	int m_PlaceholderLength;
	static char ms_aDisplayText[MAX_CHAT_LENGTH];
	class CRateablePlayer
	{
	public:
		int m_ClientId;
		int m_Score;
	};
	CRateablePlayer m_aPlayerCompletionList[MAX_CLIENTS];
	int m_PlayerCompletionListLength;

	struct CCommand
	{
		char m_aName[IConsole::TEMPCMD_NAME_LENGTH];
		char m_aParams[IConsole::TEMPCMD_PARAMS_LENGTH];
		char m_aHelpText[IConsole::TEMPCMD_HELP_LENGTH];

		CCommand() = default;
		CCommand(const char *pName, const char *pParams, const char *pHelpText)
		{
			str_copy(m_aName, pName);
			str_copy(m_aParams, pParams);
			str_copy(m_aHelpText, pHelpText);
		}

		bool operator<(const CCommand &Other) const { return str_comp(m_aName, Other.m_aName) < 0; }
		bool operator<=(const CCommand &Other) const { return str_comp(m_aName, Other.m_aName) <= 0; }
		bool operator==(const CCommand &Other) const { return str_comp(m_aName, Other.m_aName) == 0; }
	};

	std::vector<CCommand> m_vServerCommands;
	bool m_ServerCommandsNeedSorting;

	struct CHistoryEntry
	{
		int m_Team;
		bool m_LocalPractice; // bestclient
		char m_aText[1];
	};
	CHistoryEntry *m_pHistoryEntry;
	CStaticRingBuffer<CHistoryEntry, 64 * 1024, CRingBufferBase::FLAG_RECYCLE> m_History;
	int m_PendingChatCounter;
	struct CPendingChatEntry
	{
		int m_Team;
		char m_aText[256];
	};
	std::vector<CPendingChatEntry> m_vPendingChatQueue;
	int64_t m_LastChatSend;
	int64_t m_aLastSoundPlayed[CHAT_NUM];
	bool m_IsInputCensored;
	char m_aCurrentInputText[MAX_CHAT_LENGTH];
	bool m_EditingNewLine;

	bool m_ServerSupportsCommandInfo;

	// bestclient
	CButtonContainer m_TranslateSettingsButton;
	CButtonContainer m_TranslateSettingsIncomingButton;
	CButtonContainer m_TranslateSettingsOutgoingButton;
	CButtonContainer m_TranslateSettingsPunctuationButton;
	SPopupMenuId m_TranslateSettingsPopupId;
	bool m_TranslateSettingsInputActive = false;
	bool m_TranslateButtonPressed = false;
	bool m_TranslateButtonRectValid = false;
	CUIRect m_TranslateButtonRect;
	CUIRect m_TranslateButtonUiRect;
	CButtonContainer m_TranslateMessageButtonToggle;
	int m_TranslateMessageHoverLine = -1;
	int m_TranslateMessagePressedLine = -1;
	// bestclient

	static void ConSay(IConsole::IResult *pResult, void *pUserData);
	static void ConSayTeam(IConsole::IResult *pResult, void *pUserData);
	static void ConChat(IConsole::IResult *pResult, void *pUserData);
	static void ConShowChat(IConsole::IResult *pResult, void *pUserData);
	static void ConEcho(IConsole::IResult *pResult, void *pUserData);
	static void ConClearChat(IConsole::IResult *pResult, void *pUserData);

	static void ConchainChatOld(IConsole::IResult *pResult, void *pUserData, IConsole::FCommandCallback pfnCallback, void *pCallbackUserData);
	static void ConchainChatFontSize(IConsole::IResult *pResult, void *pUserData, IConsole::FCommandCallback pfnCallback, void *pCallbackUserData);
	static void ConchainChatWidth(IConsole::IResult *pResult, void *pUserData, IConsole::FCommandCallback pfnCallback, void *pCallbackUserData);


	static void ConSayUClient(IConsole::IResult *pResult, void *pUserData);
	void EchoUClientDisabled();
	static void ConClipboardGifTest(IConsole::IResult *pResult, void *pUserData);

	const char *FilterText(const char *pMessage, int ClientId = -2, bool IsChat = false);
	bool ShouldShowFriendMarker(const CLine &Line) const;
	const char *GetLineDisplayText(const CLine &Line) const;
	const char *GetLineReplyQuoteText(const CLine &Line) const;
	int ComputeSenderRecentIndex(int SourceLineIndex, const char *pName, int ClientId = -1) const;
	bool TryResolveReplyQuoteByIndex(int ReplyLineIndex, const char *pReplyToName, int MessageIndex, char *pOut, int OutSize, int ReplyToClientId = -1) const;
	bool TryResolveReplyQuoteText(int ReplyClientId, const char *pReplyToName, const char *pWirePreview, char *pOut, int OutSize, int SkipLineIndex = -1) const;
	void SetPendingReply(int ClientId, const char *pName, int SourceLineIndex, const char *pQuoteText);
	void ClearPendingReply();
	bool TryEncodePendingReply(const char *pLine, char *pOut, int OutSize);
	void StashUcReplySendScopePrompt(int ClientId, const char *pName, int SourceLineIndex, const char *pQuoteText);
	bool CanShowReplyButton(const CLine &Line) const;
	void ApplySettingsLinkToLine(CLine &Line, const char *pSourceText);
	float MeasureSettingsLinkHeight(const CLine &Line, float FontSize, float CardWidth = -1.0f) const;
	float MeasureSettingsLinkWidth(const CLine &Line, float FontSize) const;
	float SettingsCardRenderWidth(const CLine &Line, float FontSize, bool ScoreboardOpen, float AvailWidth, float RealMsgPaddingX) const;
	void RenderSettingsLinkBubble(CLine &Line, float X, float Y, float MaxWidth, float FontSize, float Blend);
	bool CanShowSettingsShortcut(const CLine &Line) const;
	bool TryHandleSettingsLinkClick(CLine &Line, vec2 MousePos, float FontSize);
	static bool LineNeedsNameColon(const CLine &Line);
	static const char *LineNameSeparator(const CLine &Line);
	void PrintChatLineToConsole(const CLine &Line);
	void PopulateParkedServerChatLine(int ClientId, int Team, const char *pText, CLine &Line);
	static bool UClientScopeNoteText(const CLine &Line, char *pBuf, size_t BufSize);
	float ScopeNoteFontSize() const;
	static bool LineNeedsTeePadding(const CLine &Line);
	bool CanReactToLine(const CLine &Line) const;
	float ReplyBannerHeight(float ScaledFontSize) const;
	void RenderReplyBanner(float x, float InputY, float ScaledFontSize);
	float AutomationAskBannerHeight(float ScaledFontSize) const;
	void RenderAutomationAskBanner(float x, float AnchorY, float ScaledFontSize, float LineWidth);
	bool IsReadingChat() const;
	void OpenRoomSelectPopup(const CUIRect &ButtonRect);
	void RenderRoomSelectButton(const CUIRect &ButtonRect);
	static CUi::EPopupMenuFunctionResult PopupRoomSelect(void *pContext, CUIRect View, bool Active);
	void UpdateGiphyPreviewCache();
	void OpenGiphyPopup(const CUIRect &ButtonRect);
	void BeginGiphySearch(bool LoadMore = false);
	void UpdateGiphySearch();
	void ClearGiphyPreviewCache();
	bool GetGiphyPreviewTexture(const struct SGifResult &Result, IGraphics::CTextureHandle &Texture, int &Width, int &Height) const;
	static CUi::EPopupMenuFunctionResult PopupGiphyBrowser(void *pContext, CUIRect View, bool Active);
	void RenderGiphyButton(const CUIRect &ButtonRect);
	static EMediaKind MediaKindFromUrl(const char *pUrl);
	static bool ExtractMapUrlFromText(const char *pText, char *pOutUrl, int UrlSize, char *pOutName, int NameSize);
	void SetMapAttachment(CLine &Line, const char *pUrl, const char *pFileName);
	bool HasMapAttachment(const CLine &Line) const;
	void OpenMapContextMenu(int LineIndex);
	void BeginMapAddDownload();
	void UpdateMapSave();
	void UpdateMapSizeRequests();
	static CUi::EPopupMenuFunctionResult PopupMapContext(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupMapAdd(void *pContext, CUIRect View, bool Active);
	static uint64_t ComputeMessageHash(const char *pText);
	int FindLineForReaction(int TargetClientId, uint64_t MessageHash) const;
	bool IsLocalClientId(int ClientId) const;
	void ApplyReactionToLineData(CLine &Line, const char *pEmoji, int ReactorClientId, const char *pReactorName, bool Add, const CUuid *pReactorKey = nullptr);
	void ToggleLocalReaction(int LineIndex, const char *pEmoji);
	float LayoutReactionRow(const CLine &Line, float FontSize, float AvailWidth, float OriginX, float OriginY, std::vector<SRenderRect> *pOutRects) const;
	void OpenReactionPicker(int LineIndex, float X, float Y);
	static CUi::EPopupMenuFunctionResult PopupReactionPicker(void *pContext, CUIRect View, bool Active);
	void ApplyUClientIncomingLine(CLine &CurrentLine, int ClientId, int Team, const char *pLine);
	float UClientLineExtraHeight(const CLine &Line, float FontSize, float AvailWidth) const;
	void ApplyUClientLineHeights(int OffsetType, float FontSize, float AvailWidth);
	void RenderUClientLineExtras(CLine &Line, float X, float LineY, float LineH, float FontSize, float Blend);
	void RenderUClientChatChrome(float x, float y, float ScaledFontSize, float Width, float Height);
	bool HandleUClientChatInput(const IInput::CEvent &Event);
	bool LineShouldHighlight(const char *pLine, const char *pName);
	void StoreSave(const char *pText);
	// bestclient
	vec2 ChatMousePos() const;
	void OpenTranslateSettingsPopup();
	void RenderTranslateSettingsButton(const CUIRect &ButtonRect);
	static CUi::EPopupMenuFunctionResult PopupTranslateSettings(void *pContext, CUIRect View, bool Active);
	// bestclient

	friend class CBindChat;
	friend class CTranslate;
	friend class CTClient;
	// bestclient
	friend class CChatBubbles;
	friend class CChatQoL;
	friend class CChatScroll;

	enum class EParkedChatEventType
	{
		SERVER_CHAT,
		UCLIENT_CHAT,
		SERVER_JOIN,
		SERVER_LEAVE,
	};
	struct SParkedChatEvent
	{
		EParkedChatEventType m_Type = EParkedChatEventType::SERVER_CHAT;
		int m_ClientId = -1;
		int m_Team = 0;
		int m_SuggestedClientId = -1;
		std::string m_Name;
		std::string m_Text;
		std::string m_ServerAddress;
		std::string m_ServerName;
		CUuid m_MessageId = UUID_ZEROED;
		bool m_Mine = false;
		std::string m_SkinName;
		int m_UseCustomColor = 0;
		int m_ColorBody = 0;
		int m_ColorFeet = 0;
		int m_Scope = -1;
		std::string m_RoomName;
		std::string m_RoomId;
		bool m_Moved = false;
	};
	CLine m_aParkedLiveLines[MAX_LINES];
	int m_ParkedLiveCurrentLine = 0;
	float m_ParkedLiveBacklogScrollOffset = 0.0f;
	bool m_ParkedLiveLinesInitialized = false;
	bool m_ParkedDemoPlaybackActive = false;
	bool m_ReplayingParkedChat = false;
	std::vector<SParkedChatEvent> m_vParkedChatEvents;
	void QueueParkedChatEvent(SParkedChatEvent &&Event);

	CButtonContainer m_RoomSelectButton;
	SPopupMenuId m_RoomSelectPopupId;
	bool m_RoomButtonPressed = false;
	bool m_RoomButtonRectValid = false;
	SRenderRect m_RoomButtonRect{};
	int m_HoveredReplyLineIndex = -1;
	std::string m_HoveredLink;
	int m_HoveredSettingsShortcutLineIndex = -1;
	int m_HoveredReactionLineIndex = -1;
	int m_HoveredReactionIndex = -1;
	SRenderRect m_HoveredReactionRect{};

	struct SReadMarker
	{
		CUuid m_MessageId = UUID_ZEROED;
		std::string m_Name;
		std::string m_RoomId;
		int m_Order = 0;
	};
	struct SLocalReadMarker
	{
		int m_Seq = 0;
		CUuid m_MessageId = UUID_ZEROED;
	};
	std::unordered_map<std::string, SReadMarker> m_UcReadMarkers;
	std::unordered_map<std::string, SLocalReadMarker> m_UcLocalReadByRoom;
	int m_UcSeqCounter = 0;
	int m_UcReadOrderCounter = 0;
	int m_HoveredReadLineIndex = -1;
	SRenderRect m_HoveredReadRect{};
	int m_HoveredServerJoinLineIndex = -1;
	SRenderRect m_HoveredServerJoinRect{};

	char m_aPendingUClientName[64] = "";
	char m_aPendingUClientRoomName[64] = "";
	char m_aPendingUClientRoomId[64] = "";

	bool m_HasSelection = false;
	bool m_WantsSelectionCopy = false;
	bool m_PendingReplyActive = false;
	int m_PendingReplyClientId = -1;
	int m_PendingReplySourceLineIndex = -1;
	char m_aPendingReplyName[64] = "";
	char m_aPendingReplyPreview[MAX_CHAT_LENGTH] = "";
	bool m_UcReplySendScopePromptPending = false;
	int m_UcReplySendScopePromptClientId = -1;
	int m_UcReplySendScopePromptSourceLineIndex = -1;
	char m_aUcReplySendScopePromptName[64] = "";
	char m_aUcReplySendScopePromptPreview[MAX_CHAT_LENGTH] = "";
	CButtonContainer m_ReplyCancelButton;
	SRenderRect m_ReplyCancelButtonRect{};
	bool m_ReplyCancelButtonRectValid = false;
	int64_t m_LastOutgoingReplyTime = 0;
	char m_aLastOutgoingReplyWire[MAX_CHAT_LENGTH] = "";
	int m_LastOutgoingReplyToClientId = -1;
	int m_LastOutgoingReplyMessageIndex = 0;
	char m_aLastOutgoingReplyToName[64] = "";
	char m_aLastOutgoingReplyPreview[MAX_CHAT_LENGTH] = "";
	char m_aLastOutgoingReplyBody[MAX_CHAT_LENGTH] = "";

	CButtonContainer m_GiphyButton;
	CButtonContainer m_GiphySearchButton;
	std::vector<CButtonContainer> m_vGiphyResultButtons;
	CScrollRegion m_GiphyScrollRegion;
	vec2 m_GiphyScrollOffset = vec2(0.0f, 0.0f);
	SPopupMenuId m_GiphyPopupId;
	bool m_GiphyButtonPressed = false;
	bool m_GiphyButtonRectValid = false;
	SRenderRect m_GiphyButtonRect{};
	bool m_GiphyPopupHasStoredPos = false;
	vec2 m_GiphyPopupPos = vec2(0.0f, 0.0f);
	bool m_GiphyPopupDragging = false;
	vec2 m_GiphyPopupDragOffset = vec2(0.0f, 0.0f);
	CGiphyBrowser m_GiphyBrowser;
	CLineInputBuffered<128> m_GiphySearchInput;
	bool m_GiphySearching = false;
	bool m_GiphyLoadingMore = false;
	bool m_GiphyHasMoreResults = false;
	int m_GiphyNextPageToLoad = 0;
	int m_GiphyRequestedPage = 0;
	std::unordered_set<std::string> m_GiphyVisibleResultIds;
	std::string m_GiphyStatusText;
	std::shared_ptr<class IHttpRequest> m_pGiphyRequest;
	struct SGiphyPreviewEntry
	{
		EMediaState m_State = EMediaState::NONE;
		std::shared_ptr<class IHttpRequest> m_pRequest;
		std::shared_ptr<CMediaDecodeJob> m_pDecodeJob;
		std::vector<SMediaFrame> m_vFrames;
		int m_Width = 0;
		int m_Height = 0;
		bool m_Animated = false;
		int64_t m_AnimationStart = 0;
		int64_t m_LastUsedTick = 0;
	};
	std::unordered_map<std::string, SGiphyPreviewEntry> m_GiphyPreviewCache;

	SPopupMenuId m_MapContextPopupId;
	SPopupMenuId m_MapAddPopupId;
	int m_MapContextLineIndex = -1;
	int m_MapDownloadBtnPressLine = -1;
	char m_aMapContextUrl[512] = "";
	char m_aMapContextFileName[128] = "";
	CLineInputBuffered<64> m_MapAddNameInput;
	bool m_MapAddUseAsBackground = true;
	CButtonContainer m_aMapContextButtons[2];
	CButtonContainer m_MapAddConfirmButton;
	CButtonContainer m_MapAddCancelButton;
	CButtonContainer m_MapAddUseBgButton;
	std::shared_ptr<class IHttpRequest> m_pMapSaveRequest;
	char m_aMapSaveName[64] = "";
	bool m_MapSaveApplyBackground = false;

	SPopupMenuId m_ReactionPickerPopupId;
	int m_ReactionPickerLineIndex = -1;
	std::vector<CButtonContainer> m_vReactionPickerButtons;
	friend class CUClientChatPasteImage;
	friend class CMenus;
	// bestclient

public:
	CChat();
	int Sizeof() const override { return sizeof(*this); }

	static constexpr float MESSAGE_TEE_PADDING_RIGHT = 0.5f;

	bool IsActive() const { return m_Mode != MODE_NONE; }
	void AddLine(int ClientId, int Team, const char *pLine);

	void AddUClientChatLine(const char *pName, int SuggestedClientId, const char *pLine, const char *pServerAddress,
		const CUuid &MessageId, bool Mine,
		const char *pSkinName = nullptr, int UseCustomColor = 0, int ColorBody = 0, int ColorFeet = 0, int Scope = -1,
		const char *pRoomName = nullptr, const char *pRoomId = nullptr);
	void EchoUClientNotice(const char *pText);
	void OnChatReactionReceived(int TargetClientId, uint64_t MessageHash, const char *pEmoji, int ReactorClientId, const char *pReactorName, bool Add);
	void OnUClientReactionReceived(const CUuid &MessageId, const CUuid &ReactorKey, const char *pEmoji, const char *pReactorName, bool Add);
	void OnChatReadReceived(const CUuid &ReaderKey, const char *pReaderName, const CUuid &MessageId, const char *pRoomId);
	bool IsUClientFriendName(const char *pName) const;
	void AddServerJoinLine(const char *pJoinerName, const char *pServerAddress, const char *pServerName,
		const char *pSkinName = nullptr, int UseCustomColor = 0, int ColorBody = 0, int ColorFeet = 0, bool Moved = false,
		const char *pRoomName = nullptr, const char *pRoomId = nullptr);
	void AddServerLeaveLine(const char *pLeaverName, const char *pServerAddress,
		const char *pSkinName = nullptr, int UseCustomColor = 0, int ColorBody = 0, int ColorFeet = 0,
		const char *pRoomName = nullptr, const char *pRoomId = nullptr);
	void BeginParkedDemoPlayback();
	void RestartParkedDemoPlayback();
	void EndParkedDemoPlayback(bool ReplayPending);
	void BufferParkedServerChat(int ClientId, int Team, const char *pText);
	void SayUClient(const char *pLine, const char *pRoomId = nullptr);
	void MaybeOfferAutoLoginFromChat(const char *pLine);
	void ForwardDiscordServerChat(int ClientId, int Team, const char *pText);
	static bool LineContainsUClientAudienceMention(const char *pLine, const char *pMention);
	void EnableMode(int Team);
	void DisableMode();
	void RegisterCommand(const char *pName, const char *pParams, const char *pHelpText);
	void UnregisterCommand(const char *pName);
	void Echo(const char *pString);
	// bestclient
	void AddColoredLine(const char *pLine, ColorRGBA Color, bool PlaySystemSound = false, bool CopyAsLoad = false);
	CGameClient *BcGameClient() { return GameClient(); }
	const CGameClient *BcGameClient() const { return GameClient(); }
	// bestclient

	void OnWindowResize() override;
	void OnConsoleInit() override;
	void OnStateChange(int NewState, int OldState) override;
	void OnRender() override;
	void OnPrepareLines(float y);
	CUIRect GetHudRect(float HudWidth, float HudHeight, bool ForcePreview = false) const; // bestclient
	void Reset();
	void OnRelease() override;
	void OnMessage(int MsgType, void *pRawMsg) override;
	bool OnInput(const IInput::CEvent &Event) override;
	bool OnCursorMove(float x, float y, IInput::ECursorType CursorType) override; // bestclient
	void OnInit() override;

	void ApplyStashedUcReplyAfterSendScopePrompt();
	void ClearStashedUcReplySendScopePrompt();
	void RenderUClientChatTargetDropDown(const CUIRect &Rect, CUi::SDropDownState &DropDownState, CScrollRegion &ScrollRegion);
	CUClientChatPasteImage m_UcChatPaste;
	void AddHistoryEntry(int Team, const char *pLine);
	void SendChatPayloadQueued(int Team, const char *pLine);

	void RebuildChat();
	void ClearLines();

	void EnsureCoherentFontSize() const;
	void EnsureCoherentWidth() const;

	// bestclient
	float LayoutScaleFactor() const
	{
		return std::clamp(HudLayout::Get(HudLayout::MODULE_CHAT, HudLayout::CANVAS_WIDTH, HudLayout::CANVAS_HEIGHT).m_Scale / 100.0f, 0.25f, 3.0f);
	}
	float FontSize() const { return (g_Config.m_ClChatFontSize / 10.0f) * LayoutScaleFactor(); }
	float ChatWidth() const { return g_Config.m_ClChatWidth * LayoutScaleFactor(); }
	// bestclient
	float MessagePaddingX() const { return FontSize() * (5 / 6.f); }
	float MessagePaddingY() const { return FontSize() * (1 / 6.f); }
	float MessageTeeSize() const { return FontSize() * (7 / 6.f); }
	float MessageRounding() const { return FontSize() * (1 / 2.f); }

	// ----- send functions -----

	// Sends a chat message to the server.
	//
	// @param Team MODE_ALL=0 MODE_TEAM=1
	// @param pLine the chat message
	void SendChat(int Team, const char *pLine);

	// Sends a chat message to the server.
	//
	// It uses a queue with a maximum of 3 entries
	// that ensures there is a minimum delay of one second
	// between sent messages.
	//
	// It uses team or public chat depending on m_Mode.
	// bestclient
	void SendChatQueued(const char *pLine);

	void SendTranslatedChatQueued(int Team, const char *pLine);
	// bestclient
};
#endif
