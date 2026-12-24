/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */

#include "chat.h"
#include "background.h"

#include <base/color.h>
#include <base/io.h>
#include <base/log.h>
#include <base/os.h>
#include <base/log_color.h>
#include <base/time.h>

#include <engine/external/json-parser/json.h>
#include <engine/shared/json.h>

#include <engine/engine.h>
#include <engine/editor.h>
#include <engine/external/regex.h>
#include <engine/font_icons.h>
#include <engine/friends.h>
#include <engine/font_icons.h> // bestclient
#include <engine/graphics.h>
#include <engine/keys.h>
#include <engine/shared/config.h>
#include <engine/shared/csv.h>
#include <engine/shared/uclient_presence_protocol.h>
#include <engine/textrender.h>
#include <engine/http.h>
#include <engine/shared/http.h>
#include <engine/shared/jobs.h>
#include <game/client/components/bestclient/media_decoder.h>
#include <game/client/components/giphy_browser.h>
#include <game/client/components/uclient/chat_rooms.h>
#include <game/client/components/uclient/settings_link.h>

#include <generated/protocol.h>
#include <generated/protocol7.h>

#include <game/client/animstate.h>
#include <game/client/components/bestclient/chat_qol.h> // bestclient
#include <game/client/components/bestclient/chat_scroll.h> // bestclient
#include <game/client/components/censor.h>
#include <game/client/components/hud_layout.h> // bestclient
#include <game/client/components/scoreboard.h>
#include <game/client/components/uclient/chat_nearby_tab.h>
#include <game/client/components/uclient/chat_reply.h>
#include <game/client/components/uclient/uclient.h>
#include <game/client/components/bestclient/automation/automation.h>
#include <game/client/components/bestclient/bestclient.h>
#include <game/client/components/bestclient/clientindicator/client_indicator.h>
#include <game/client/components/menus.h>
#include <game/client/components/skins.h>
#include <game/client/components/sounds.h>
#include <game/client/components/tclient/colored_parts.h>
#include <game/client/gameclient.h>
#include <game/client/ui_scrollregion.h> // bestclient
#include <game/client/uclient_base.h>
#include <game/localization.h>

#include <algorithm> // bestclient

static float NormalizeMediaPreviewCoord(float Value, float Start, float Length)
{
	if(Length <= 0.0f)
		return 0.0f;
	return (Value - Start) / Length;
}

static void QuadsSetSubsetRelative(IGraphics *pGraphics, float X, float Y, float W, float H, float OriginX, float OriginY, float OriginW, float OriginH)
{
	pGraphics->QuadsSetSubset(
		NormalizeMediaPreviewCoord(X, OriginX, OriginW),
		NormalizeMediaPreviewCoord(Y, OriginY, OriginH),
		NormalizeMediaPreviewCoord(X + W, OriginX, OriginW),
		NormalizeMediaPreviewCoord(Y + H, OriginY, OriginH));
}

static void QuadsSetSubsetFreeRelative(IGraphics *pGraphics,
	float X0, float Y0, float X1, float Y1, float X2, float Y2, float X3, float Y3,
	float OriginX, float OriginY, float OriginW, float OriginH)
{
	pGraphics->QuadsSetSubsetFree(
		NormalizeMediaPreviewCoord(X0, OriginX, OriginW),
		NormalizeMediaPreviewCoord(Y0, OriginY, OriginH),
		NormalizeMediaPreviewCoord(X1, OriginX, OriginW),
		NormalizeMediaPreviewCoord(Y1, OriginY, OriginH),
		NormalizeMediaPreviewCoord(X2, OriginX, OriginW),
		NormalizeMediaPreviewCoord(Y2, OriginY, OriginH),
		NormalizeMediaPreviewCoord(X3, OriginX, OriginW),
		NormalizeMediaPreviewCoord(Y3, OriginY, OriginH));
}

static std::string ExtractUrlHostLower(const std::string &Url)
{
	const size_t SchemePos = Url.find("://");
	if(SchemePos == std::string::npos)
		return {};
	const size_t HostStart = SchemePos + 3;
	const size_t HostEnd = Url.find_first_of("/?#", HostStart);
	std::string HostPort = Url.substr(HostStart, HostEnd == std::string::npos ? std::string::npos : HostEnd - HostStart);
	const size_t AtPos = HostPort.rfind('@');
	if(AtPos != std::string::npos)
		HostPort = HostPort.substr(AtPos + 1);
	if(!HostPort.empty() && HostPort.front() == '[')
	{
		const size_t Close = HostPort.find(']');
		if(Close != std::string::npos)
			HostPort = HostPort.substr(1, Close - 1);
	}
	else
	{
		const size_t ColonPos = HostPort.find(':');
		if(ColonPos != std::string::npos)
			HostPort = HostPort.substr(0, ColonPos);
	}
	while(!HostPort.empty() && HostPort.back() == '.')
		HostPort.pop_back();
	std::transform(HostPort.begin(), HostPort.end(), HostPort.begin(), [](unsigned char c) { return (char)std::tolower(c); });
	return HostPort;
}

static bool HostIsOrEndsWith(const std::string &HostLower, const char *pDomainLower)
{
	const std::string Domain(pDomainLower);
	if(HostLower == Domain)
		return true;
	if(HostLower.size() <= Domain.size())
		return false;
	const size_t Start = HostLower.size() - Domain.size();
	return HostLower.compare(Start, Domain.size(), Domain) == 0 && HostLower[Start - 1] == '.';
}

static void MediaExtractUrlFileName(const char *pUrl, char *pOut, int OutSize)
{
	if(OutSize <= 0)
		return;
	pOut[0] = '\0';
	if(pUrl == nullptr || pUrl[0] == '\0')
		return;
	const char *pName = pUrl;
	for(const char *p = pUrl; *p != '\0'; ++p)
	{
		if(*p == '/')
			pName = p + 1;
		else if(*p == '?' || *p == '#')
			break;
	}
	int i = 0;
	for(const char *p = pName; *p != '\0' && *p != '?' && *p != '#' && i < OutSize - 1; ++p)
		pOut[i++] = *p;
	pOut[i] = '\0';
}

static void MediaSanitizeAssetName(const char *pIn, char *pOut, int OutSize)
{
	if(OutSize <= 0)
		return;
	pOut[0] = '\0';
	char aTmp[128];
	str_copy(aTmp, pIn != nullptr ? pIn : "", sizeof(aTmp));
	char *pLastDot = nullptr;
	for(char *p = aTmp; *p != '\0'; ++p)
	{
		if(*p == '.')
			pLastDot = p;
	}
	if(pLastDot != nullptr && pLastDot != aTmp)
		*pLastDot = '\0';
	int o = 0;
	for(const char *p = aTmp; *p != '\0' && o < OutSize - 1; ++p)
	{
		const unsigned char c = (unsigned char)*p;
		if(c < 32 || *p == '/' || *p == '\\' || *p == ':' || *p == '*' || *p == '?' || *p == '"' || *p == '<' || *p == '>' || *p == '|')
			continue;
		pOut[o++] = *p;
	}
	pOut[o] = '\0';
	int Start = 0;
	while(pOut[Start] == ' ')
		++Start;
	if(Start > 0)
	{
		int k = 0;
		while(pOut[Start + k] != '\0')
		{
			pOut[k] = pOut[Start + k];
			++k;
		}
		pOut[k] = '\0';
	}
	int End = str_length(pOut);
	while(End > 0 && pOut[End - 1] == ' ')
		pOut[--End] = '\0';
}

static bool IsUrlStart(const char *pStr)
{
	return str_startswith(pStr, "http://") || str_startswith(pStr, "https://") || str_startswith(pStr, "settings://");
}

static bool IsTokenEnd(char c)
{
	return c == '\0' || c == ' ' || c == '\n' || c == '\r' || c == '\t';
}

static bool IsTrimmedUrlChar(char c)
{
	return c == '.' || c == ',' || c == '!' || c == '?' || c == ';' || c == ':' ||
		c == ')' || c == ']' || c == '}' || c == '"' || c == '\'' || c == '>';
}

#if UCLIENT_HAS_BESTCLIENT
static ColorRGBA ChatLinkColor()
{
	return ColorRGBA(0.45f, 0.75f, 1.0f, 1.0f);
}

static bool IsChatLinkUrl(const char *pUrl)
{
	return str_startswith(pUrl, "http://") || str_startswith(pUrl, "https://");
}

static void MeasureChatLinkBounds(ITextRender *pTextRender, const CTextCursor &Cursor, const char *pDisplayText, int DisplayLength, const std::string &TargetUrl, std::vector<STextBoundingBox> &vBounds, std::vector<std::string> &vLinks)
{
	CTextCursor LinkCursor = Cursor;
	LinkCursor.m_LongestLineWidth = 0.0f;
	LinkCursor.m_LineCount = 1;
	LinkCursor.m_vColorSplits.clear();
	pTextRender->TextEx(&LinkCursor, pDisplayText, DisplayLength);
	if(LinkCursor.m_LineCount <= 1 || Cursor.m_LineWidth <= 0.0f)
	{
		vBounds.push_back(LinkCursor.BoundingBox());
		vLinks.push_back(TargetUrl);
		return;
	}

	// Wrapped links get one hit box per visual line so the whole URL stays clickable.
	const char *pCursor = pDisplayText;
	int Remaining = DisplayLength;
	CTextCursor Walk = Cursor;
	Walk.m_vColorSplits.clear();
	while(Remaining > 0)
	{
		const float Available = Walk.m_LineWidth > 0.0f ? maximum(1.0f, Walk.m_LineWidth - (Walk.m_X - Walk.m_StartX)) : -1.0f;
		int Take = Remaining;
		if(Available > 0.0f)
		{
			int Low = 1;
			int High = Remaining;
			int Best = 1;
			while(Low <= High)
			{
				const int Mid = (Low + High) / 2;
				if(pTextRender->TextWidth(Walk.m_FontSize, pCursor, Mid, -1.0f, Walk.m_Flags) <= Available)
				{
					Best = Mid;
					Low = Mid + 1;
				}
				else
					High = Mid - 1;
			}
			Take = Best;
		}
		CTextCursor Part = Walk;
		Part.m_LongestLineWidth = 0.0f;
		Part.m_LineCount = 1;
		pTextRender->TextEx(&Part, pCursor, Take);
		vBounds.push_back(Part.BoundingBox());
		vLinks.push_back(TargetUrl);
		pTextRender->TextEx(&Walk, pCursor, Take);
		pCursor += Take;
		Remaining -= Take;
	}
}
#endif

static void AppendChatTextWithLinks(ITextRender *pTextRender, STextContainerIndex &TextContainerIndex, CTextCursor &Cursor, const char *pText, std::vector<STextBoundingBox> *pLinkBounds, std::vector<std::string> *pLinks)
{
	if(pLinkBounds)
		pLinkBounds->clear();
	if(pLinks)
		pLinks->clear();
	if(!pText || pText[0] == '\0')
		return;

#if !UCLIENT_HAS_BESTCLIENT
	pTextRender->CreateOrAppendTextContainer(TextContainerIndex, &Cursor, pText);
	return;
#else
	int SegmentStart = 0;
	for(int i = 0; pText[i] != '\0';)
	{
		if(!IsChatLinkUrl(pText + i) || (i > 0 && !IsTokenEnd(pText[i - 1]) && pText[i - 1] != '(' && pText[i - 1] != '['))
		{
			const char *pOld = pText + i;
			str_utf8_decode(&pOld);
			i = (int)(pOld - pText);
			continue;
		}

		const char *pEnd = pText + i;
		while(!IsTokenEnd(*pEnd))
			++pEnd;
		int UrlLen = (int)(pEnd - (pText + i));
		while(UrlLen > 0 && IsTrimmedUrlChar(pText[i + UrlLen - 1]))
			--UrlLen;
		if(UrlLen <= 0)
		{
			++i;
			continue;
		}

		if(i > SegmentStart)
			pTextRender->CreateOrAppendTextContainer(TextContainerIndex, &Cursor, pText + SegmentStart, i - SegmentStart);

		std::string TargetUrl(pText + i, UrlLen);
		if(pLinkBounds && pLinks)
			MeasureChatLinkBounds(pTextRender, Cursor, pText + i, UrlLen, TargetUrl, *pLinkBounds, *pLinks);

		const auto SavedColorSplits = Cursor.m_vColorSplits;
		Cursor.m_vColorSplits.emplace_back(Cursor.m_CharCount, UrlLen, ChatLinkColor());
		pTextRender->CreateOrAppendTextContainer(TextContainerIndex, &Cursor, pText + i, UrlLen);
		Cursor.m_vColorSplits = SavedColorSplits;

		i += UrlLen;
		SegmentStart = i;
	}
	if(pText[SegmentStart] != '\0')
		pTextRender->CreateOrAppendTextContainer(TextContainerIndex, &Cursor, pText + SegmentStart);
#endif
}

static std::string ExtractUrlExtensionLower(const std::string &Url)
{
	const size_t QueryPos = Url.find_first_of("?#");
	const std::string Path = Url.substr(0, QueryPos);
	const size_t SlashPos = Path.find_last_of('/');
	const size_t DotPos = Path.find_last_of('.');
	if(DotPos == std::string::npos || (SlashPos != std::string::npos && DotPos < SlashPos))
		return {};
	std::string Ext = Path.substr(DotPos + 1);
	std::transform(Ext.begin(), Ext.end(), Ext.begin(), [](unsigned char c) { return (char)std::tolower(c); });
	return Ext;
}

static bool IsLikelyImageExtension(const std::string &Ext)
{
	return Ext == "png" || Ext == "jpg" || Ext == "jpeg" || Ext == "gif" || Ext == "webp" || Ext == "bmp" || Ext == "avif" || Ext == "apng";
}

static ColorRGBA GiphySkeletonColor(size_t Seed)
{
	static const ColorRGBA s_aPalette[] = {
		ColorRGBA(0.43f, 0.51f, 0.84f, 0.88f),
		ColorRGBA(0.55f, 0.60f, 0.90f, 0.88f),
		ColorRGBA(0.49f, 0.72f, 0.78f, 0.88f),
		ColorRGBA(0.62f, 0.69f, 0.83f, 0.88f),
		ColorRGBA(0.58f, 0.54f, 0.86f, 0.88f),
		ColorRGBA(0.50f, 0.64f, 0.88f, 0.88f),
	};
	return s_aPalette[Seed % std::size(s_aPalette)];
}

static const char *const gs_apReactionEmojis[] = {
	"\xF0\x9F\x91\x8D", "\xF0\x9F\x91\x8E", "\xE2\x9D\xA4", "\xF0\x9F\x98\x82",
	"\xF0\x9F\x98\xAE", "\xF0\x9F\x98\xA2", "\xF0\x9F\x98\xA1", "\xF0\x9F\x8E\x89",
	"\xF0\x9F\x94\xA5", "\xF0\x9F\x91\x80", "\xF0\x9F\x99\x8F", "\xF0\x9F\x92\xAF",
	"\xF0\x9F\x98\xAD", "\xF0\x9F\x98\x8D", "\xF0\x9F\xA4\x94", "\xF0\x9F\x98\x85",
	"\xF0\x9F\xA5\xB3", "\xF0\x9F\x98\x8E", "\xF0\x9F\x91\x8F", "\xF0\x9F\x99\x8C",
	"\xF0\x9F\x92\x80", "\xE2\x9C\x85", "\xE2\x9D\x8C", "\xE2\xAD\x90",
};
static constexpr int gs_NumReactionEmojis = (int)(sizeof(gs_apReactionEmojis) / sizeof(gs_apReactionEmojis[0]));
static constexpr int REACTION_PICKER_COLUMNS = 8;

static std::string UcReaderKeyString(const CUuid &Key)
{
	char aBuf[UUID_MAXSTRSIZE];
	FormatUuid(Key, aBuf, sizeof(aBuf));
	return aBuf;
}

static std::string UcReadMarkerMapKey(const CUuid &ReaderKey, const char *pRoomId)
{
	std::string Key = UcReaderKeyString(ReaderKey);
	Key.push_back('\n');
	Key.append(pRoomId ? pRoomId : "");
	return Key;
}

char CChat::ms_aDisplayText[MAX_CHAT_LENGTH] = "";

CChat::CLine::CLine()
{
	m_TextContainerIndex.Reset();
	m_QuadContainerIndex = -1;
}

void CChat::CLine::Reset(CChat &This)
{
	This.TextRender()->DeleteTextContainer(m_TextContainerIndex);
	This.Graphics()->DeleteQuadContainer(m_QuadContainerIndex);
	m_Initialized = false;
	m_UClient = false;
	m_UClientFromCurrentServer = false;
	m_HasReply = false;
	m_HasSettingsLink = false;
	m_HasServerJoinLink = false;
	m_ServerAnnouncement = false;
	m_vReactions.clear();
	m_vLinkBounds.clear();
	m_vLinks.clear();
	m_aUClientHeightApplied[0] = false;
	m_aUClientHeightApplied[1] = false;
	m_aDisplayText[0] = '\0';
	m_aMapUrl[0] = '\0';
	m_aUClientRoomName[0] = '\0';
	m_aUClientRoomId[0] = '\0';
	m_Time = 0;
	m_aText[0] = '\0';
	m_aName[0] = '\0';
	m_Friend = false;
	m_TimesRepeated = 0;
	m_pManagedTeeRenderInfo = nullptr;
	m_pTranslateResponse = nullptr;
	// bestclient
	m_CustomColor = std::nullopt;
	m_BcCopyAsLoad = false;
	m_BcSavesChat = false;
	// bestclient
}

CChat::CChat()
{
	m_Mode = MODE_NONE;

	m_Input.SetClipboardLineCallback([this](const char *pStr) { SendChatQueued(pStr); });
	m_Input.SetClipboardImagePasteCallback([this]() { return m_UcChatPaste.TryPasteFromClipboard(this); });
	m_Input.SetCalculateOffsetCallback([this]() { return m_IsInputCensored; });
	m_Input.SetDisplayTextCallback([this](char *pStr, size_t NumChars) {
		m_IsInputCensored = false;
		if(
			g_Config.m_ClStreamerMode &&
			(str_startswith(pStr, "/login ") ||
				str_startswith(pStr, "/register ") ||
				str_startswith(pStr, "/code ") ||
				str_startswith(pStr, "/timeout ") ||
				str_startswith(pStr, "/save ") ||
				str_startswith(pStr, "/load ")))
		{
			bool Censor = false;
			const size_t NumLetters = std::min(NumChars, sizeof(ms_aDisplayText) - 1);
			for(size_t i = 0; i < NumLetters; ++i)
			{
				if(Censor)
					ms_aDisplayText[i] = '*';
				else
					ms_aDisplayText[i] = pStr[i];
				if(pStr[i] == ' ')
				{
					Censor = true;
					m_IsInputCensored = true;
				}
			}
			ms_aDisplayText[NumLetters] = '\0';
			return ms_aDisplayText;
		}
		return pStr;
	});
}

void CChat::RegisterCommand(const char *pName, const char *pParams, const char *pHelpText)
{
	// Don't allow duplicate commands.
	for(const auto &Command : m_vServerCommands)
		if(str_comp(Command.m_aName, pName) == 0)
			return;

	m_vServerCommands.emplace_back(pName, pParams, pHelpText);
	m_ServerCommandsNeedSorting = true;
}

void CChat::UnregisterCommand(const char *pName)
{
	m_vServerCommands.erase(std::remove_if(m_vServerCommands.begin(), m_vServerCommands.end(), [pName](const CCommand &Command) { return str_comp(Command.m_aName, pName) == 0; }), m_vServerCommands.end());
}

void CChat::RebuildChat()
{
	for(auto &Line : m_aLines)
	{
		if(!Line.m_Initialized)
			continue;
		TextRender()->DeleteTextContainer(Line.m_TextContainerIndex);
		Graphics()->DeleteQuadContainer(Line.m_QuadContainerIndex);
		// recalculate sizes
		Line.m_aYOffset[0] = -1.0f;
		Line.m_aYOffset[1] = -1.0f;
	}
}

void CChat::ClearLines()
{
	for(auto &Line : m_aLines)
		Line.Reset(*this);
	m_PrevScoreBoardShowed = false;
	m_PrevShowChat = false;
	// bestclient
	m_PrevHudLayoutX = -10000.0f;
	m_PrevHudLayoutY = -10000.0f;
	m_PrevHudLayoutScale = -1;
	m_PrevHudLayoutEnabled = true;
	CChatScroll::Reset(*this);
	// bestclient
}

void CChat::QueueParkedChatEvent(SParkedChatEvent &&Event)
{
	if(m_vParkedChatEvents.size() >= MAX_LINES)
		m_vParkedChatEvents.erase(m_vParkedChatEvents.begin());
	m_vParkedChatEvents.emplace_back(std::move(Event));
}

void CChat::BeginParkedDemoPlayback()
{
	if(m_ParkedDemoPlaybackActive)
	{
		RestartParkedDemoPlayback();
		return;
	}
	if(!m_ParkedLiveLinesInitialized)
	{
		for(auto &Line : m_aParkedLiveLines)
			Line.Reset(*this);
		m_ParkedLiveLinesInitialized = true;
	}
	DisableMode();
	for(int i = 0; i < MAX_LINES; ++i)
		std::swap(m_aLines[i], m_aParkedLiveLines[i]);
	m_ParkedLiveCurrentLine = m_CurrentLine;
	m_ParkedLiveBacklogScrollOffset = m_BacklogScrollOffset;
	m_CurrentLine = 0;
	m_BacklogScrollOffset = 0.0f;
	ClearLines();
	m_vParkedChatEvents.clear();
	m_ParkedDemoPlaybackActive = true;
}

void CChat::RestartParkedDemoPlayback()
{
	if(!m_ParkedDemoPlaybackActive)
		return;
	ClearLines();
	m_CurrentLine = 0;
	m_BacklogScrollOffset = 0.0f;
}

void CChat::PrintChatLineToConsole(const CLine &Line)
{
	char aBuf[1024];
	str_format(aBuf, sizeof(aBuf), "%s%s%s", Line.m_aName, LineNeedsNameColon(Line) ? LineNameSeparator(Line) : "", Line.m_aText);

	ColorRGBA ChatLogColor = ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f);
	if(Line.m_Highlighted)
	{
		ChatLogColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageHighlightColor));
	}
	else
	{
		if(ShouldShowFriendMarker(Line))
			ChatLogColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageFriendColor));
		else if(Line.m_UClient)
			ChatLogColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_UcMessageColor));
		else if(Line.m_Team)
			ChatLogColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageTeamColor));
		else if(Line.m_ClientId == SERVER_MSG)
			ChatLogColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageSystemColor));
		else if(Line.m_ClientId == CLIENT_MSG)
			ChatLogColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageClientColor));
		else // regular message
			ChatLogColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageColor));
	}

	const char *pFrom;
	char aUClientFrom[160];
	if(Line.m_Whisper)
		pFrom = "chat/whisper";
	else if(Line.m_UClient)
	{
		if(Line.m_aUClientRoomName[0])
		{
			str_format(aUClientFrom, sizeof(aUClientFrom), "chat/uclient/%s", Line.m_aUClientRoomName);
			pFrom = aUClientFrom;
		}
		else
			pFrom = "chat/uclient";
	}
	else if(Line.m_Team)
		pFrom = "chat/team";
	else if(Line.m_ClientId == SERVER_MSG)
		pFrom = "chat/server";
	else if(Line.m_ClientId == CLIENT_MSG)
		pFrom = "chat/client";
	else
		pFrom = "chat/all";

	Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, pFrom, aBuf, ChatLogColor);

	if(Line.m_UClient && Client()->State() != IClient::STATE_DEMOPLAYBACK)
	{
		char aTimestamp[64];
		str_timestamp_format(aTimestamp, sizeof(aTimestamp), TimestampFormat::SPACE);
		char aLine[1280];
		str_format(aLine, sizeof(aLine), "%s I %s: %s", aTimestamp, pFrom, aBuf);
		GameClient()->m_DiscordBridge.SubmitServerLine(aLine);
	}
}

void CChat::PopulateParkedServerChatLine(int ClientId, int Team, const char *pText, CLine &Line)
{
	Line.Reset(*this);
	Line.m_Initialized = true;
	Line.m_ClientId = ClientId;
	Line.m_TeamNumber = Team;
	Line.m_Team = Team == 1;
	Line.m_UClient = Team == TEAM_UCLIENT;
	Line.m_Whisper = Team >= 2 && Team != TEAM_UCLIENT;
	str_copy(Line.m_aText, pText, sizeof(Line.m_aText));

	if(ClientId == SERVER_MSG)
	{
		str_copy(Line.m_aName, "*** ");
	}
	else if(ClientId == CLIENT_MSG)
	{
		str_copy(Line.m_aName, "— ");
	}
	else if(ClientId >= 0 && ClientId < MAX_CLIENTS)
	{
		const auto &LineAuthor = GameClient()->m_aClients[ClientId];
		const char *pFilteredLineAuthor = FilterText(LineAuthor.m_aName);

		if(Team == TEAM_WHISPER_SEND)
		{
			str_copy(Line.m_aName, "→");
			if(LineAuthor.m_Active)
			{
				char aSanitizedName[64];
				str_copy(aSanitizedName, pFilteredLineAuthor, sizeof(aSanitizedName));
				str_append(Line.m_aName, " ");
				str_append(Line.m_aName, aSanitizedName);
			}
			Line.m_Highlighted = false;
		}
		else if(Team == TEAM_WHISPER_RECV)
		{
			str_copy(Line.m_aName, "←");
			if(LineAuthor.m_Active)
			{
				char aSanitizedName[64];
				str_copy(aSanitizedName, pFilteredLineAuthor, sizeof(aSanitizedName));
				str_append(Line.m_aName, " ");
				str_append(Line.m_aName, aSanitizedName);
			}
			Line.m_Highlighted = true;
		}
		else
		{
			str_copy(Line.m_aName, pFilteredLineAuthor, sizeof(Line.m_aName));
		}

		if(LineAuthor.m_Active)
			Line.m_Friend = LineAuthor.m_Friend;
	}
}

void CChat::BufferParkedServerChat(int ClientId, int Team, const char *pText)
{
	if(!m_ParkedDemoPlaybackActive || !pText || pText[0] == '\0')
		return;
	SParkedChatEvent Event;
	Event.m_Type = EParkedChatEventType::SERVER_CHAT;
	Event.m_ClientId = ClientId;
	Event.m_Team = Team;
	Event.m_Text = pText;
	QueueParkedChatEvent(std::move(Event));

	CLine LogLine;
	PopulateParkedServerChatLine(ClientId, Team, pText, LogLine);
	PrintChatLineToConsole(LogLine);
}

void CChat::EndParkedDemoPlayback(bool ReplayPending)
{
	if(!m_ParkedDemoPlaybackActive)
		return;

	ClearLines();
	for(int i = 0; i < MAX_LINES; ++i)
		std::swap(m_aLines[i], m_aParkedLiveLines[i]);
	m_CurrentLine = m_ParkedLiveCurrentLine;
	m_BacklogScrollOffset = m_ParkedLiveBacklogScrollOffset;
	m_ParkedDemoPlaybackActive = false;

	std::vector<SParkedChatEvent> vEvents = std::move(m_vParkedChatEvents);
	m_vParkedChatEvents.clear();
	if(!ReplayPending)
		return;

	m_ReplayingParkedChat = true;
	for(const SParkedChatEvent &Event : vEvents)
	{
		switch(Event.m_Type)
		{
		case EParkedChatEventType::SERVER_CHAT:
			AddLine(Event.m_ClientId, Event.m_Team, Event.m_Text.c_str());
			break;
		case EParkedChatEventType::UCLIENT_CHAT:
			AddUClientChatLine(
				Event.m_Name.c_str(), Event.m_SuggestedClientId, Event.m_Text.c_str(), Event.m_ServerAddress.c_str(),
				Event.m_MessageId, Event.m_Mine, Event.m_SkinName.c_str(), Event.m_UseCustomColor,
				Event.m_ColorBody, Event.m_ColorFeet, Event.m_Scope, Event.m_RoomName.c_str(), Event.m_RoomId.c_str());
			break;
		case EParkedChatEventType::SERVER_JOIN:
			AddServerJoinLine(
				Event.m_Name.c_str(), Event.m_ServerAddress.c_str(), Event.m_ServerName.c_str(),
				Event.m_SkinName.c_str(), Event.m_UseCustomColor, Event.m_ColorBody, Event.m_ColorFeet,
				Event.m_Moved, Event.m_RoomName.c_str(), Event.m_RoomId.c_str());
			break;
		case EParkedChatEventType::SERVER_LEAVE:
			AddServerLeaveLine(
				Event.m_Name.c_str(), Event.m_ServerAddress.c_str(), Event.m_SkinName.c_str(),
				Event.m_UseCustomColor, Event.m_ColorBody, Event.m_ColorFeet,
				Event.m_RoomName.c_str(), Event.m_RoomId.c_str());
			break;
		}
	}
	m_ReplayingParkedChat = false;
}

void CChat::OnWindowResize()
{
	RebuildChat();
}

void CChat::Reset()
{
	ClearLines();

	m_Show = false;
	m_CompletionUsed = false;
	m_CompletionChosen = -1;
	m_aCompletionBuffer[0] = 0;
	m_PlaceholderOffset = 0;
	m_PlaceholderLength = 0;
	m_pHistoryEntry = nullptr;
	m_PendingChatCounter = 0;
	m_LastChatSend = 0;
	m_CurrentLine = 0;
	m_IsInputCensored = false;
	m_EditingNewLine = true;
	m_ServerSupportsCommandInfo = false;
	m_ServerCommandsNeedSorting = false;
	m_aCurrentInputText[0] = '\0';
	// bestclient
	GameClient()->m_BcUiAnimations.OnChatReset();
	// bestclient
	DisableMode();
	m_vServerCommands.clear();
	std::fill(std::begin(m_aLastSoundPlayed), std::end(m_aLastSoundPlayed), 0);
}

void CChat::OnRelease()
{
	m_Show = false;
}

void CChat::OnStateChange(int NewState, int OldState)
{
	if(OldState <= IClient::STATE_CONNECTING)
		Reset();
}

void CChat::ConSay(IConsole::IResult *pResult, void *pUserData)
{
	((CChat *)pUserData)->SendChat(0, pResult->GetString(0));
}

void CChat::ConSayTeam(IConsole::IResult *pResult, void *pUserData)
{
	((CChat *)pUserData)->SendChat(1, pResult->GetString(0));
}

void CChat::ConSayUClient(IConsole::IResult *pResult, void *pUserData)
{
	((CChat *)pUserData)->SayUClient(pResult->GetString(0));
}

// Shown in the chat window rather than the console so it is still visible when the command that
// hit it came from a bind. Tinted like any other UClient line.
void CChat::EchoUClientNotice(const char *pText)
{
	const int PrevShowClient = g_Config.m_TcShowChatClient;
	g_Config.m_TcShowChatClient = 1;
	Echo(pText);
	g_Config.m_TcShowChatClient = PrevShowClient;
	CLine &Line = m_aLines[m_CurrentLine];
	if(Line.m_Initialized && Line.m_ClientId == CLIENT_MSG)
		Line.m_CustomColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_UcMessageColor));
}

void CChat::EchoUClientDisabled()
{
	EchoUClientNotice("UClient chat is disabled.");
}

void CChat::ConChat(IConsole::IResult *pResult, void *pUserData)
{
	const char *pMode = pResult->GetString(0);
	if(str_comp(pMode, "all") == 0)
		((CChat *)pUserData)->EnableMode(0);
	else if(str_comp(pMode, "team") == 0)
		((CChat *)pUserData)->EnableMode(1);
	else if(str_comp(pMode, "uclient") == 0)
	{
		if(!g_Config.m_UcChat)
		{
			((CChat *)pUserData)->EchoUClientDisabled();
			return;
		}
		((CChat *)pUserData)->EnableMode(TEAM_UCLIENT);
	}
	else
		log_error("chat", "expected all, team or uclient as mode");

	if(pResult->GetString(1)[0] || g_Config.m_ClChatReset)
		((CChat *)pUserData)->m_Input.Set(pResult->GetString(1));
}

void CChat::ConShowChat(IConsole::IResult *pResult, void *pUserData)
{
	((CChat *)pUserData)->m_Show = pResult->GetInteger(0) != 0;
}

void CChat::ConEcho(IConsole::IResult *pResult, void *pUserData)
{
	((CChat *)pUserData)->Echo(pResult->GetString(0));
}

void CChat::ConClipboardGifTest(IConsole::IResult *pResult, void *pUserData)
{
	(void)pResult;
	CChat *pChat = static_cast<CChat *>(pUserData);

	std::vector<uint8_t> vGif;
	char aMessage[160];
	if(!ReadClipboardGifBytes(vGif))
	{
		str_format(aMessage, sizeof(aMessage), "GIF read failed (image formats: %s)", ClipboardHasImageFormats() ? "yes" : "no");
		pChat->Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "clipboard-test", aMessage);
		return;
	}

	str_format(aMessage, sizeof(aMessage), "GIF read succeeded: %zu bytes", vGif.size());
	pChat->Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "clipboard-test", aMessage);
	const bool Attached = pChat->m_UcChatPaste.TryPasteFromClipboard(pChat);
	pChat->Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "clipboard-test", Attached ? "GIF attach succeeded" : "GIF attach failed");
}

void CChat::ConClearChat(IConsole::IResult *pResult, void *pUserData)
{
	((CChat *)pUserData)->ClearLines();
}

void CChat::ConchainChatOld(IConsole::IResult *pResult, void *pUserData, IConsole::FCommandCallback pfnCallback, void *pCallbackUserData)
{
	pfnCallback(pResult, pCallbackUserData);
	((CChat *)pUserData)->RebuildChat();
}

void CChat::ConchainChatFontSize(IConsole::IResult *pResult, void *pUserData, IConsole::FCommandCallback pfnCallback, void *pCallbackUserData)
{
	pfnCallback(pResult, pCallbackUserData);
	CChat *pChat = (CChat *)pUserData;
	pChat->EnsureCoherentWidth();
	pChat->RebuildChat();
}

void CChat::ConchainChatWidth(IConsole::IResult *pResult, void *pUserData, IConsole::FCommandCallback pfnCallback, void *pCallbackUserData)
{
	pfnCallback(pResult, pCallbackUserData);
	CChat *pChat = (CChat *)pUserData;
	pChat->EnsureCoherentFontSize();
	pChat->RebuildChat();
}

void CChat::Echo(const char *pString)
{
	AddLine(CLIENT_MSG, 0, pString);
}

// bestclient
void CChat::AddColoredLine(const char *pLine, ColorRGBA Color, bool PlaySystemSound, bool CopyAsLoad)
{
	if(!pLine || pLine[0] == '\0')
		return;

	const int PrevShowChatClient = g_Config.m_TcShowChatClient;
	g_Config.m_TcShowChatClient = 1;
	AddLine(CLIENT_MSG, 0, pLine);
	g_Config.m_TcShowChatClient = PrevShowChatClient;

	CLine &Line = m_aLines[m_CurrentLine];
	if(!Line.m_Initialized || Line.m_ClientId != CLIENT_MSG)
		return;

	Line.m_CustomColor = Color;
	Line.m_BcCopyAsLoad = CopyAsLoad;
	Line.m_aName[0] = '\0';
	TextRender()->DeleteTextContainer(Line.m_TextContainerIndex);
	Graphics()->DeleteQuadContainer(Line.m_QuadContainerIndex);
	Line.m_TextContainerIndex.Reset();
	Line.m_QuadContainerIndex = -1;
	Line.m_aYOffset[0] = -1.0f;
	Line.m_aYOffset[1] = -1.0f;

	if(PlaySystemSound)
	{
		const int64_t Now = time();
		if(Now - m_aLastSoundPlayed[CHAT_SERVER] >= time_freq() * 3 / 10 && g_Config.m_SndServerMessage)
		{
			GameClient()->m_Sounds.Play(CSounds::CHN_GUI, SOUND_CHAT_SERVER, 1.0f);
			m_aLastSoundPlayed[CHAT_SERVER] = Now;
		}
	}
}
// bestclient

void CChat::OnConsoleInit()
{
	Console()->Register("say", "r[message]", CFGFLAG_CLIENT, ConSay, this, "Say in chat");
	Console()->Register("say_team", "r[message]", CFGFLAG_CLIENT, ConSayTeam, this, "Say in team chat");
	Console()->Register("chat", "s['team'|'all'|'uclient'] ?r[message]", CFGFLAG_CLIENT, ConChat, this, "Enable chat with all/team/uclient mode");
	Console()->Register("say_uclient", "r[message]", CFGFLAG_CLIENT, ConSayUClient, this, "Say in UClient chat");
	Console()->Register("+show_chat", "", CFGFLAG_CLIENT, ConShowChat, this, "Show chat");
	Console()->Register("echo", "r[message]", CFGFLAG_CLIENT | CFGFLAG_STORE, ConEcho, this, "Echo the text in chat window");
	Console()->Register("clipboard_gif_test", "", CFGFLAG_CLIENT, ConClipboardGifTest, this, "Read and attach a GIF file from the Windows clipboard");
	Console()->Register("clear_chat", "", CFGFLAG_CLIENT | CFGFLAG_STORE, ConClearChat, this, "Clear chat messages");
}

void CChat::OnInit()
{
	Reset();
	Console()->Chain("cl_chat_old", ConchainChatOld, this);
	Console()->Chain("cl_chat_size", ConchainChatFontSize, this);
	Console()->Chain("cl_chat_width", ConchainChatWidth, this);
}

// bestclient
vec2 CChat::ChatMousePos() const
{
	const float Height = 300.0f;
	const float Width = Height * Graphics()->ScreenAspect();
	const vec2 WindowSize(std::max(1.0f, (float)Graphics()->WindowWidth()), std::max(1.0f, (float)Graphics()->WindowHeight()));
	const vec2 UiMousePos = Ui()->UpdatedMousePos() * vec2(Ui()->Screen()->w, Ui()->Screen()->h) / WindowSize;
	return UiMousePos * vec2(Width / Ui()->Screen()->w, Height / Ui()->Screen()->h);
}

static bool TranslateBackendNeedsEndpoint(int BackendIndex)
{
	if(BackendIndex < 0 || BackendIndex >= (int)g_aTranslateBackends.size())
		return false;
	return g_aTranslateBackends[BackendIndex].m_NeedsEndpointConfig;
}

static int TranslateBackendIndex()
{
	for(size_t i = 0; i < g_aTranslateBackends.size(); ++i)
		if(str_comp_nocase(g_Config.m_TcTranslateBackend, g_aTranslateBackends[i].m_pValue) == 0)
			return (int)i;
	return 0;
}

static float TranslateSettingsPopupHeight(bool NeedsEndpointConfig)
{
	constexpr float RowHeight = 20.0f;
	constexpr float Gap = 3.0f;
	constexpr float BottomPadding = 12.0f;
	constexpr float RowsWithGap = RowHeight + Gap;
	float Height = RowsWithGap * 6 + Gap + RowHeight;
	if(NeedsEndpointConfig)
		Height += RowHeight + Gap + RowHeight;
	return Height + BottomPadding;
}

void CChat::OpenTranslateSettingsPopup()
{
	const float PopupWidth = 330.0f;
	const float PopupHeight = TranslateSettingsPopupHeight(TranslateBackendNeedsEndpoint(TranslateBackendIndex()));
	const float PopupX = std::clamp(m_TranslateButtonUiRect.x + m_TranslateButtonUiRect.w / 2.0f - PopupWidth / 2.0f, 0.0f, Ui()->Screen()->w - PopupWidth);
	const float PopupY = std::max(0.0f, m_TranslateButtonUiRect.y - PopupHeight - 4.0f);
	Ui()->DoPopupMenu(&m_TranslateSettingsPopupId, PopupX, PopupY, PopupWidth, PopupHeight, this, PopupTranslateSettings);
}

CUi::EPopupMenuFunctionResult CChat::PopupTranslateSettings(void *pContext, CUIRect View, bool Active)
{
	CChat *pChat = static_cast<CChat *>(pContext);
	(void)Active;

	static const std::vector<STranslateLanguage> s_vSourceLanguages = {
		{"Auto", "auto"},
		{"Russian", "ru"},
		{"English", "en"},
		{"German", "de"},
		{"French", "fr"},
		{"Spanish", "es"},
		{"Polish", "pl"},
		{"Chinese", "zh"},
		{"Portuguese", "pt"},
		{"Turkish", "tr"},
	};
	static CUi::SDropDownState s_IncomingSourceState;
	static CUi::SDropDownState s_IncomingTargetState;
	static CUi::SDropDownState s_OutgoingSourceState;
	static CUi::SDropDownState s_OutgoingTargetState;
	static CUi::SDropDownState s_BackendState;
	static CLineInput s_IncomingIgnoreLanguagesInput(g_Config.m_BcTranslateIncomingIgnoreLanguages, sizeof(g_Config.m_BcTranslateIncomingIgnoreLanguages));
	static CScrollRegion s_BackendScroll;
	static CScrollRegion s_IncomingSourceScroll;
	static CScrollRegion s_IncomingTargetScroll;
	static CScrollRegion s_OutgoingSourceScroll;
	static CScrollRegion s_OutgoingTargetScroll;
	s_IncomingSourceState.m_SelectionPopupContext.m_pScrollRegion = &s_IncomingSourceScroll;
	s_IncomingTargetState.m_SelectionPopupContext.m_pScrollRegion = &s_IncomingTargetScroll;
	s_OutgoingSourceState.m_SelectionPopupContext.m_pScrollRegion = &s_OutgoingSourceScroll;
	s_OutgoingTargetState.m_SelectionPopupContext.m_pScrollRegion = &s_OutgoingTargetScroll;
	s_BackendState.m_SelectionPopupContext.m_pScrollRegion = &s_BackendScroll;

	std::vector<const char *> BackendNames;
	BackendNames.reserve(std::size(g_aTranslateBackends));
	for(const STranslateBackendInfo &Backend : g_aTranslateBackends)
		BackendNames.push_back(Backend.m_pName);
	int BackendIndex = TranslateBackendIndex();
	static std::vector<const char *> s_SourceNames;

	if(Active)
		pChat->Ui()->SetPopupMenuHeight(&pChat->m_TranslateSettingsPopupId, TranslateSettingsPopupHeight(TranslateBackendNeedsEndpoint(BackendIndex)));

	const STranslateBackendInfo &Backend = g_aTranslateBackends[BackendIndex];
	std::vector<const char *> TargetNames;
	TargetNames.reserve(Backend.m_vLanguages.size());
	for(const STranslateLanguage &Language : Backend.m_vLanguages)
		TargetNames.push_back(Language.m_pName);
	s_SourceNames.clear();
	for(const STranslateLanguage &Language : s_vSourceLanguages)
		s_SourceNames.push_back(Language.m_pName);

	const float RowHeight = 20.0f;
	const float Gap = 3.0f;
	const float FontSize = 11.0f;
	CUIRect Row;
	View.HSplitTop(RowHeight, &Row, &View);
	if(pChat->GameClient()->m_Menus.DoButton_CheckBox(&pChat->m_TranslateMessageButtonToggle, Localize("Message button"), g_Config.m_BcTranslateMessageButton, &Row))
		g_Config.m_BcTranslateMessageButton ^= 1;
	View.HSplitTop(Gap, nullptr, &View);

	auto RenderLanguagePair = [&](char *pSource, size_t SourceSize, char *pTarget, size_t TargetSize, CUi::SDropDownState &SourceState, CUi::SDropDownState &TargetState) {
		CUIRect Pair, Source, Arrow, Target;
		View.HSplitTop(RowHeight, &Pair, &View);
		Pair.VSplitLeft((Pair.w - 20.0f) / 2.0f, &Source, &Pair);
		Pair.VSplitLeft(20.0f, &Arrow, &Target);
		pChat->Ui()->DoLabel(&Arrow, "→", FontSize, TEXTALIGN_MC);
		const int SourceIndex = TranslateLanguageIndex(s_vSourceLanguages, pSource);
		const int NewSourceIndex = pChat->Ui()->DoDropDown(&Source, SourceIndex, s_SourceNames.data(), s_SourceNames.size(), SourceState);
		if(NewSourceIndex != SourceIndex)
			str_copy(pSource, s_vSourceLanguages[NewSourceIndex].m_pCode, SourceSize);
		const int TargetIndex = TranslateLanguageIndex(Backend.m_vLanguages, pTarget);
		const int NewTargetIndex = pChat->Ui()->DoDropDown(&Target, TargetIndex, TargetNames.data(), TargetNames.size(), TargetState);
		if(NewTargetIndex != TargetIndex)
			str_copy(pTarget, Backend.m_vLanguages[NewTargetIndex].m_pCode, TargetSize);
	};

	RenderLanguagePair(g_Config.m_BcTranslateIncomingSource, sizeof(g_Config.m_BcTranslateIncomingSource),
		g_Config.m_TcTranslateTarget, sizeof(g_Config.m_TcTranslateTarget), s_IncomingSourceState, s_IncomingTargetState);
	View.HSplitTop(Gap, nullptr, &View);
	View.HSplitTop(RowHeight, &Row, &View);
	if(pChat->GameClient()->m_Menus.DoButton_CheckBox(&pChat->m_TranslateSettingsOutgoingButton, Localize("Yours"), g_Config.m_TcTranslateAutoOutgoing, &Row))
		g_Config.m_TcTranslateAutoOutgoing ^= 1;
	View.HSplitTop(Gap, nullptr, &View);
	RenderLanguagePair(g_Config.m_BcTranslateOutgoingSource, sizeof(g_Config.m_BcTranslateOutgoingSource),
		g_Config.m_BcTranslateOutgoingTarget, sizeof(g_Config.m_BcTranslateOutgoingTarget), s_OutgoingSourceState, s_OutgoingTargetState);
	View.HSplitTop(Gap, nullptr, &View);
	View.HSplitTop(RowHeight, &Row, &View);
	if(pChat->GameClient()->m_Menus.DoButton_CheckBox(&pChat->m_TranslateSettingsPunctuationButton, BcLocalize("Remove punctuation"), g_Config.m_BcTranslateOutgoingStripPunctuation, &Row)) // bestclient
		g_Config.m_BcTranslateOutgoingStripPunctuation ^= 1;
	View.HSplitTop(Gap, nullptr, &View);
	const STranslateBackendInfo &BackendConfig = g_aTranslateBackends[BackendIndex];
	if(BackendConfig.m_NeedsEndpointConfig)
	{
		static CLineInput s_TranslateEndpoint(g_Config.m_TcTranslateEndpoint, sizeof(g_Config.m_TcTranslateEndpoint));
		static CLineInput s_TranslateKey(g_Config.m_TcTranslateKey, sizeof(g_Config.m_TcTranslateKey));
		const bool IsDeepLBackend = str_comp_nocase(BackendConfig.m_pValue, "deepl") == 0;
		s_TranslateEndpoint.SetEmptyText(IsDeepLBackend ? "https://api-free.deepl.com/v2/translate" : "http://localhost:5000/translate");
		s_TranslateKey.SetEmptyText(IsDeepLBackend ? "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx:fx" : "optional API key");
		View.HSplitTop(RowHeight, &Row, &View);
		CUIRect Label;
		Row.VSplitLeft(90.0f, &Label, &Row);
		pChat->Ui()->DoLabel(&Label, Localize("Endpoint"), FontSize, TEXTALIGN_ML);
		pChat->Ui()->DoEditBox(&s_TranslateEndpoint, &Row, FontSize);
		View.HSplitTop(Gap, nullptr, &View);
		View.HSplitTop(RowHeight, &Row, &View);
		Row.VSplitLeft(90.0f, &Label, &Row);
		pChat->Ui()->DoLabel(&Label, Localize("API key"), FontSize, TEXTALIGN_ML);
		pChat->Ui()->DoEditBox(&s_TranslateKey, &Row, FontSize);
		View.HSplitTop(Gap, nullptr, &View);
		pChat->m_TranslateSettingsInputActive = s_TranslateEndpoint.IsActive() || s_TranslateKey.IsActive() ||
							pChat->Ui()->ActiveItem() == &s_TranslateEndpoint || pChat->Ui()->ActiveItem() == &s_TranslateKey;
	}
	else
		pChat->m_TranslateSettingsInputActive = false;
	View.HSplitTop(RowHeight, &Row, &View);
	Row.VSplitLeft(90.0f, nullptr, &Row);
	const int NewBackendIndex = pChat->Ui()->DoDropDown(&Row, BackendIndex, BackendNames.data(), BackendNames.size(), s_BackendState, true);
	if(NewBackendIndex != BackendIndex)
		str_copy(g_Config.m_TcTranslateBackend, g_aTranslateBackends[NewBackendIndex].m_pValue);
	const int DisplayBackendIndex = NewBackendIndex != BackendIndex ? NewBackendIndex : BackendIndex;
	if(Active)
		pChat->Ui()->SetPopupMenuHeight(&pChat->m_TranslateSettingsPopupId, TranslateSettingsPopupHeight(TranslateBackendNeedsEndpoint(DisplayBackendIndex)));

	return CUi::POPUP_KEEP_OPEN;
}

void CChat::RenderTranslateSettingsButton(const CUIRect &ButtonRect)
{
	const bool Hovered = Ui()->MouseHovered(&ButtonRect);
	const bool Active = g_Config.m_TcTranslateAutoOutgoing;
	const bool Open = Ui()->IsPopupOpen(&m_TranslateSettingsPopupId);
	const ColorRGBA IconColor = Open ? ColorRGBA(0.5f, 0.65f, 1.0f, 1.0f) :
					   (Active ? ColorRGBA(0.35f, 0.85f, 0.45f, 1.0f) : ColorRGBA(1.0f, 1.0f, 1.0f, Hovered ? 1.0f : 0.8f));
	const float IconSize = ButtonRect.h * 1.65f;
	TextRender()->SetFontPreset(EFontPreset::ICON_FONT);
	TextRender()->SetRenderFlags(ETextRenderFlags::TEXT_RENDER_FLAG_ONLY_ADVANCE_WIDTH |
				     ETextRenderFlags::TEXT_RENDER_FLAG_NO_X_BEARING |
				     ETextRenderFlags::TEXT_RENDER_FLAG_NO_Y_BEARING |
				     ETextRenderFlags::TEXT_RENDER_FLAG_NO_PIXEL_ALIGNMENT |
				     ETextRenderFlags::TEXT_RENDER_FLAG_NO_OVERSIZE);
	TextRender()->TextColor(IconColor);
	Ui()->DoLabel(&ButtonRect, FontIcon::EARTH_AMERICAS, IconSize, TEXTALIGN_MC);
	TextRender()->SetRenderFlags(0);
	TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
	TextRender()->TextColor(TextRender()->DefaultTextColor());
	if(Hovered)
		Ui()->SetHotItem(&m_TranslateSettingsButton);
	Ui()->DoToolTip(&m_TranslateSettingsButton, &ButtonRect, Localize("Chat translate settings"));
}
// bestclient

bool CChat::OnInput(const IInput::CEvent &Event)
{
	// bestclient
	if(CChatScroll::OnInput(*this, Event))
		return true;
	// bestclient

	if(HandleUClientChatInput(Event))
		return true;

	if(m_Mode == MODE_NONE)
		return false;

	// bestclient
	if((Event.m_Flags & IInput::FLAG_PRESS) && Event.m_Key == KEY_ESCAPE && Ui()->IsPopupOpen())
	{
		Ui()->ClosePopupMenus();
		return true;
	}
	if(Ui()->IsPopupOpen(&m_TranslateSettingsPopupId) && Ui()->OnInput(Event))
		return true;
	if(Event.m_Key == KEY_MOUSE_1 && m_TranslateMessageHoverLine >= 0)
	{
		if(Event.m_Flags & IInput::FLAG_PRESS)
		{
			m_TranslateMessagePressedLine = m_TranslateMessageHoverLine;
			return true;
		}
		if(Event.m_Flags & IInput::FLAG_RELEASE)
		{
			const int LineIndex = m_TranslateMessagePressedLine;
			m_TranslateMessagePressedLine = -1;
			if(LineIndex == m_TranslateMessageHoverLine && LineIndex >= 0 && LineIndex < MAX_LINES)
				GameClient()->m_Translate.TranslateMessage(m_aLines[LineIndex]);
			return true;
		}
	}
	if(Event.m_Key == KEY_MOUSE_1 && m_TranslateButtonRectValid)
	{
		const vec2 MousePos = ChatMousePos();
		const bool InsideButton = MousePos.x >= m_TranslateButtonRect.x && MousePos.x <= m_TranslateButtonRect.x + m_TranslateButtonRect.w &&
					  MousePos.y >= m_TranslateButtonRect.y && MousePos.y <= m_TranslateButtonRect.y + m_TranslateButtonRect.h;
		if(Event.m_Flags & IInput::FLAG_PRESS)
		{
			m_TranslateButtonPressed = InsideButton;
			if(InsideButton)
				return true;
		}
		else if(Event.m_Flags & IInput::FLAG_RELEASE)
		{
			const bool Activate = m_TranslateButtonPressed && InsideButton;
			m_TranslateButtonPressed = false;
			if(Activate)
			{
				if(Input()->ShiftIsPressed())
					GameClient()->m_Translate.ToggleShiftClick();
				else if(Ui()->IsPopupOpen(&m_TranslateSettingsPopupId))
					Ui()->ClosePopupMenu(&m_TranslateSettingsPopupId, true);
				else
					OpenTranslateSettingsPopup();
				return true;
			}
		}
	}
	// bestclient

	if(Event.m_Flags & IInput::FLAG_PRESS && Event.m_Key == KEY_ESCAPE)
	{
		DisableMode();
		GameClient()->OnRelease();
		if(g_Config.m_ClChatReset)
		{
			m_Input.Clear();
			m_pHistoryEntry = nullptr;
			m_EditingNewLine = true;
		}
	}
	else if(Event.m_Flags & IInput::FLAG_PRESS && (Event.m_Key == KEY_RETURN || Event.m_Key == KEY_KP_ENTER))
	{
		if(m_ServerCommandsNeedSorting)
		{
			std::sort(m_vServerCommands.begin(), m_vServerCommands.end());
			m_ServerCommandsNeedSorting = false;
		}

		if(m_UcChatPaste.TrySendOnEnter(this, m_Input.GetString()))
			; // paste image consumes enter
		else if(GameClient()->m_BindChat.ChatDoBinds(m_Input.GetString()))
			; // Do nothing as bindchat was executed
		// bestclient
		else if(CChatQoL::TryHandleBangCommand(*this, m_Input.GetString()))
			;
		// bestclient
		else if(GameClient()->m_TClient.ChatDoSpecId(m_Input.GetString()))
			; // Do nothing as specid was executed
		else
		{
			// bestclient
			const char *pLine = m_Input.GetString();
			char aConvertedLine[MAX_CHAT_LENGTH];
			if(CChatQoL::TryConvertWrongLayoutSlashCommand(*this, pLine, aConvertedLine, sizeof(aConvertedLine)))
				pLine = aConvertedLine;
			// bestclient
			char aReplyLine[MAX_CHAT_LENGTH];
			if(m_Mode != MODE_UCLIENT && TryEncodePendingReply(pLine, aReplyLine, sizeof(aReplyLine)))
				pLine = aReplyLine;
			if(m_Mode != MODE_UCLIENT && GameClient()->m_Translate.ChatDoTranslateOutgoing(m_Mode == MODE_TEAM ? 1 : 0, pLine))
				; // Do nothing as outgoing translate was queued
			else
				SendChatQueued(pLine);
		}
		m_pHistoryEntry = nullptr;
		m_EditingNewLine = true;
		DisableMode();
		GameClient()->OnRelease();
		m_Input.Clear();
	}
	if(Event.m_Flags & IInput::FLAG_PRESS && Event.m_Key == KEY_TAB)
	{
		const bool ShiftPressed = Input()->ShiftIsPressed();

		// fill the completion buffer
		if(!m_CompletionUsed)
		{
			const char *pCursor = m_Input.GetString() + m_Input.GetCursorOffset();
			for(size_t Count = 0; Count < m_Input.GetCursorOffset() && *(pCursor - 1) != ' '; --pCursor, ++Count)
				;
			m_PlaceholderOffset = pCursor - m_Input.GetString();

			for(m_PlaceholderLength = 0; *pCursor && *pCursor != ' '; ++pCursor)
				++m_PlaceholderLength;

			str_truncate(m_aCompletionBuffer, sizeof(m_aCompletionBuffer), m_Input.GetString() + m_PlaceholderOffset, m_PlaceholderLength);
		}

		if(!m_CompletionUsed && m_aCompletionBuffer[0] != '/')
		{
			// Create the completion list of player names through which the player can iterate
			const char *PlayerName, *FoundInput;
			m_PlayerCompletionListLength = 0;
			if(m_Mode == MODE_UCLIENT)
			{
				CUClientChatNearbyTab::SEntry aNearby[MAX_CLIENTS];
				int NearbyLength = 0;
				CUClientChatNearbyTab::BuildCompletionList(GameClient(), aNearby, NearbyLength, MAX_CLIENTS);
				for(int NearbyIndex = 0; NearbyIndex < NearbyLength; ++NearbyIndex)
				{
					const char *pNearbyName = GameClient()->m_aClients[aNearby[NearbyIndex].m_ClientId].m_aName;
					if(str_utf8_find_nocase(pNearbyName, m_aCompletionBuffer))
					{
						m_aPlayerCompletionList[m_PlayerCompletionListLength].m_ClientId = aNearby[NearbyIndex].m_ClientId;
						m_aPlayerCompletionList[m_PlayerCompletionListLength].m_Score = aNearby[NearbyIndex].m_Score;
						m_PlayerCompletionListLength++;
					}
				}
			}
			for(auto &PlayerInfo : GameClient()->m_Snap.m_apInfoByName)
			{
				if(m_Mode == MODE_UCLIENT)
					break;
				if(PlayerInfo)
				{
					PlayerName = GameClient()->m_aClients[PlayerInfo->m_ClientId].m_aName;
					FoundInput = str_utf8_find_nocase(PlayerName, m_aCompletionBuffer);
					if(FoundInput != nullptr)
					{
						m_aPlayerCompletionList[m_PlayerCompletionListLength].m_ClientId = PlayerInfo->m_ClientId;
						// The score for suggesting a player name is determined by the distance of the search input to the beginning of the player name
						m_aPlayerCompletionList[m_PlayerCompletionListLength].m_Score = (int)(FoundInput - PlayerName);
						m_PlayerCompletionListLength++;
					}
				}
			}
			std::stable_sort(m_aPlayerCompletionList, m_aPlayerCompletionList + m_PlayerCompletionListLength,
				[](const CRateablePlayer &Player1, const CRateablePlayer &Player2) -> bool {
					return Player1.m_Score < Player2.m_Score;
				});
		}

		if(GameClient()->m_BindChat.ChatDoAutocomplete(ShiftPressed))
		{
		}
		// bestclient
		else if(CChatQoL::TryBangCommandAutocomplete(*this))
		{
		}
		// bestclient
		else if(m_aCompletionBuffer[0] == '/' && !m_vServerCommands.empty())
		{
			CCommand *pCompletionCommand = nullptr;

			const size_t NumCommands = m_vServerCommands.size();

			if(ShiftPressed && m_CompletionUsed)
				m_CompletionChosen--;
			else if(!ShiftPressed)
				m_CompletionChosen++;
			m_CompletionChosen = (m_CompletionChosen + 2 * NumCommands) % (2 * NumCommands);

			m_CompletionUsed = true;

			const char *pCommandStart = m_aCompletionBuffer + 1;
			for(size_t i = 0; i < 2 * NumCommands; ++i)
			{
				int SearchType;
				int Index;

				if(ShiftPressed)
				{
					SearchType = ((m_CompletionChosen - i + 2 * NumCommands) % (2 * NumCommands)) / NumCommands;
					Index = (m_CompletionChosen - i + NumCommands) % NumCommands;
				}
				else
				{
					SearchType = ((m_CompletionChosen + i) % (2 * NumCommands)) / NumCommands;
					Index = (m_CompletionChosen + i) % NumCommands;
				}

				auto &Command = m_vServerCommands[Index];

				if(str_startswith_nocase(Command.m_aName, pCommandStart))
				{
					pCompletionCommand = &Command;
					m_CompletionChosen = Index + SearchType * NumCommands;
					break;
				}
			}

			// insert the command
			if(pCompletionCommand)
			{
				char aBuf[MAX_CHAT_LENGTH];
				// add part before the name
				str_truncate(aBuf, sizeof(aBuf), m_Input.GetString(), m_PlaceholderOffset);

				// add the command
				str_append(aBuf, "/");
				str_append(aBuf, pCompletionCommand->m_aName);

				// add separator
				const char *pSeparator = pCompletionCommand->m_aParams[0] == '\0' ? "" : " ";
				str_append(aBuf, pSeparator);

				// add part after the name
				str_append(aBuf, m_Input.GetString() + m_PlaceholderOffset + m_PlaceholderLength);

				m_PlaceholderLength = str_length(pSeparator) + str_length(pCompletionCommand->m_aName) + 1;
				m_Input.Set(aBuf);
				m_Input.SetCursorOffset(m_PlaceholderOffset + m_PlaceholderLength);
			}
		}
		else
		{
			// find next possible name
			const char *pCompletionString = nullptr;
			if(m_PlayerCompletionListLength > 0)
			{
				// We do this in a loop, if a player left the game during the repeated pressing of Tab, they are skipped
				CGameClient::CClientData *pCompletionClientData;
				for(int i = 0; i < m_PlayerCompletionListLength; ++i)
				{
					if(ShiftPressed && m_CompletionUsed)
					{
						m_CompletionChosen--;
					}
					else if(!ShiftPressed)
					{
						m_CompletionChosen++;
					}
					if(m_CompletionChosen < 0)
					{
						m_CompletionChosen += m_PlayerCompletionListLength;
					}
					m_CompletionChosen %= m_PlayerCompletionListLength;
					m_CompletionUsed = true;

					pCompletionClientData = &GameClient()->m_aClients[m_aPlayerCompletionList[m_CompletionChosen].m_ClientId];
					if(!pCompletionClientData->m_Active)
					{
						continue;
					}

					pCompletionString = pCompletionClientData->m_aName;
					break;
				}
			}

			// insert the name
			if(pCompletionString)
			{
				char aBuf[MAX_CHAT_LENGTH];
				// add part before the name
				str_truncate(aBuf, sizeof(aBuf), m_Input.GetString(), m_PlaceholderOffset);

				// quote the name
				char aQuoted[128];
				if((m_Input.GetString()[0] == '/' || GameClient()->m_BindChat.CheckBindChat(m_Input.GetString())) && (str_find(pCompletionString, " ") || str_find(pCompletionString, "\"")))
				{
					// escape the name
					str_copy(aQuoted, "\"");
					char *pDst = aQuoted + str_length(aQuoted);
					str_escape(&pDst, pCompletionString, aQuoted + sizeof(aQuoted));
					str_append(aQuoted, "\"");

					pCompletionString = aQuoted;
				}

				// add the name
				str_append(aBuf, pCompletionString);

				// add separator
				const char *pSeparator = "";
				if(*(m_Input.GetString() + m_PlaceholderOffset + m_PlaceholderLength) != ' ')
					pSeparator = m_PlaceholderOffset == 0 ? ": " : " ";
				else if(m_PlaceholderOffset == 0)
					pSeparator = ":";
				if(*pSeparator)
					str_append(aBuf, pSeparator);

				// add part after the name
				str_append(aBuf, m_Input.GetString() + m_PlaceholderOffset + m_PlaceholderLength);

				m_PlaceholderLength = str_length(pSeparator) + str_length(pCompletionString);
				m_Input.Set(aBuf);
				m_Input.SetCursorOffset(m_PlaceholderOffset + m_PlaceholderLength);
			}
		}
	}
	else
	{
		// reset name completion process
		if(Event.m_Flags & IInput::FLAG_PRESS && Event.m_Key != KEY_TAB && Event.m_Key != KEY_LSHIFT && Event.m_Key != KEY_RSHIFT)
		{
			m_CompletionChosen = -1;
			m_CompletionUsed = false;
		}

		m_Input.ProcessInput(Event);
	}

	if(Event.m_Flags & IInput::FLAG_PRESS && Event.m_Key == KEY_UP)
	{
		if(m_EditingNewLine)
		{
			str_copy(m_aCurrentInputText, m_Input.GetString());
			m_EditingNewLine = false;
		}

		if(m_pHistoryEntry)
		{
			CHistoryEntry *pTest = m_History.Prev(m_pHistoryEntry);

			if(pTest)
				m_pHistoryEntry = pTest;
		}
		else
		{
			m_pHistoryEntry = m_History.Last();
		}

		if(m_pHistoryEntry)
			m_Input.Set(m_pHistoryEntry->m_aText);
	}
	else if(Event.m_Flags & IInput::FLAG_PRESS && Event.m_Key == KEY_DOWN)
	{
		if(m_pHistoryEntry)
			m_pHistoryEntry = m_History.Next(m_pHistoryEntry);

		if(m_pHistoryEntry)
		{
			m_Input.Set(m_pHistoryEntry->m_aText);
		}
		else if(!m_EditingNewLine)
		{
			m_Input.Set(m_aCurrentInputText);
			m_EditingNewLine = true;
		}
	}

	// bestclient
	GameClient()->m_BcUiAnimations.RefreshTypingAnimation(m_Input, m_Mode != MODE_NONE, Input()->HasComposition());
	// bestclient
	return true;
}

void CChat::EnableMode(int Team)
{
	if(Client()->State() == IClient::STATE_DEMOPLAYBACK)
		return;

	if(m_Mode == MODE_NONE)
	{
		if(Team == TEAM_UCLIENT)
			m_Mode = MODE_UCLIENT;
		else if(Team)
			m_Mode = MODE_TEAM;
		else
			m_Mode = MODE_ALL;

		m_CompletionChosen = -1;
		m_CompletionUsed = false;
		// bestclient
		GameClient()->m_BcUiAnimations.OnChatEnable();
		// bestclient
		m_Input.Activate(EInputPriority::CHAT);
		// bestclient
		GameClient()->m_BcUiAnimations.SyncTypingBaseline(m_Input);
		const vec2 WindowSize(std::max(1.0f, (float)Graphics()->WindowWidth()), std::max(1.0f, (float)Graphics()->WindowHeight()));
		m_LastMousePos = Ui()->UpdatedMousePos() * vec2(Ui()->Screen()->w, Ui()->Screen()->h) / WindowSize;
		const vec2 CenterPos = Ui()->Screen()->Center() / vec2(Ui()->Screen()->w, Ui()->Screen()->h) * WindowSize;
		Ui()->OnCursorMove(CenterPos.x - Ui()->UpdatedMousePos().x, CenterPos.y - Ui()->UpdatedMousePos().y);
		// bestclient
	}
}

void CChat::DisableMode()
{
	if(m_Mode != MODE_NONE)
	{
		// bestclient
		Ui()->ClosePopupMenu(&m_TranslateSettingsPopupId, true);
		m_TranslateButtonPressed = false;
		m_TranslateMessageHoverLine = -1;
		m_TranslateMessagePressedLine = -1;
		// bestclient
		m_UcChatPaste.Reset(this);
		ClearPendingReply();
		m_Mode = MODE_NONE;
		// bestclient
		GameClient()->m_BcUiAnimations.OnChatDisable();
		CChatScroll::OnDisableMode(*this);
		// bestclient
		m_Input.Deactivate();
		// bestclient
		if(m_LastMousePos.has_value())
		{
			const vec2 WindowSize(std::max(1.0f, (float)Graphics()->WindowWidth()), std::max(1.0f, (float)Graphics()->WindowHeight()));
			const vec2 RestorePos = m_LastMousePos.value() / vec2(Ui()->Screen()->w, Ui()->Screen()->h) * WindowSize;
			Ui()->OnCursorMove(RestorePos.x - Ui()->UpdatedMousePos().x, RestorePos.y - Ui()->UpdatedMousePos().y);
		}
		m_LastMousePos = std::nullopt;
		// bestclient
	}
}

// bestclient
bool CChat::OnCursorMove(float x, float y, IInput::ECursorType CursorType)
{
	if(m_Mode == MODE_NONE)
		return false;
	Ui()->ConvertMouseMove(&x, &y, CursorType);
	Ui()->OnCursorMove(x, y);
	return true;
}
// bestclient

void CChat::OnMessage(int MsgType, void *pRawMsg)
{
	if(GameClient()->m_SuppressEvents)
		return;

	if(MsgType == NETMSGTYPE_SV_CHAT)
	{
		CNetMsg_Sv_Chat *pMsg = (CNetMsg_Sv_Chat *)pRawMsg;
		if(pMsg->m_ClientId == SERVER_MSG)
			GameClient()->m_Scoreboard.OnServerSwapMessage(pMsg->m_pMessage);

		if(GameClient()->m_TimeoutReconnect.TryConsumeTimeoutSettingsMessage(pMsg->m_ClientId, pMsg->m_pMessage))
			return;

		ForwardDiscordServerChat(pMsg->m_ClientId, pMsg->m_Team, pMsg->m_pMessage);

		/*
		if(g_Config.m_ClCensorChat)
		{
			char aMessage[MAX_CHAT_LENGTH];
			str_copy(aMessage, pMsg->m_pMessage);
			GameClient()->m_Censor.CensorMessage(aMessage);
			AddLine(pMsg->m_ClientId, pMsg->m_Team, aMessage);
		}
		else
			AddLine(pMsg->m_ClientId, pMsg->m_Team, pMsg->m_pMessage);
		*/

		AddLine(pMsg->m_ClientId, pMsg->m_Team, pMsg->m_pMessage);

		if(Client()->State() != IClient::STATE_DEMOPLAYBACK &&
			pMsg->m_ClientId == SERVER_MSG)
		{
			StoreSave(pMsg->m_pMessage);
		}
	}
	else if(MsgType == NETMSGTYPE_SV_COMMANDINFO)
	{
		CNetMsg_Sv_CommandInfo *pMsg = (CNetMsg_Sv_CommandInfo *)pRawMsg;
		if(!m_ServerSupportsCommandInfo)
		{
			m_vServerCommands.clear();
			m_ServerSupportsCommandInfo = true;
		}
		RegisterCommand(pMsg->m_pName, pMsg->m_pArgsFormat, pMsg->m_pHelpText);
	}
	else if(MsgType == NETMSGTYPE_SV_COMMANDINFOREMOVE)
	{
		CNetMsg_Sv_CommandInfoRemove *pMsg = (CNetMsg_Sv_CommandInfoRemove *)pRawMsg;
		UnregisterCommand(pMsg->m_pName);
	}
}

bool CChat::LineShouldHighlight(const char *pLine, const char *pName)
{
	const char *pHit = str_utf8_find_nocase(pLine, pName);

	while(pHit)
	{
		int Length = str_length(pName);

		if(Length > 0 && (pLine == pHit || pHit[-1] == ' ') && (pHit[Length] == 0 || pHit[Length] == ' ' || pHit[Length] == '.' || pHit[Length] == '!' || pHit[Length] == ',' || pHit[Length] == '?' || pHit[Length] == ':'))
			return true;

		pHit = str_utf8_find_nocase(pHit + 1, pName);
	}

	return false;
}

static constexpr const char *SAVES_HEADER[] = {
	"Time",
	"Player",
	"Map",
	"Code",
};

// TODO: remove this in a few releases (in 2027 or later)
//       it got deprecated by CGameClient::StoreSave
void CChat::StoreSave(const char *pText)
{
	const char *pStart = str_find(pText, "Team successfully saved by ");
	const char *pMid = str_find(pText, ". Use '/load ");
	const char *pOn = str_find(pText, "' on ");
	const char *pEnd = str_find(pText, pOn ? " to continue" : "' to continue");

	if(!pStart || !pMid || !pEnd || pMid < pStart || pEnd < pMid || (pOn && (pOn < pMid || pEnd < pOn)))
		return;

	char aName[16];
	str_truncate(aName, sizeof(aName), pStart + 27, pMid - pStart - 27);

	char aSaveCode[64];

	str_truncate(aSaveCode, sizeof(aSaveCode), pMid + 13, (pOn ? pOn : pEnd) - pMid - 13);

	char aTimestamp[20];
	str_timestamp_format(aTimestamp, sizeof(aTimestamp), TimestampFormat::SPACE);

	const bool SavesFileExists = Storage()->FileExists(SAVES_FILE, IStorage::TYPE_SAVE);
	IOHANDLE File = Storage()->OpenFile(SAVES_FILE, IOFLAG_APPEND, IStorage::TYPE_SAVE);
	if(!File)
		return;

	const char *apColumns[4] = {
		aTimestamp,
		aName,
		GameClient()->Map()->BaseName(),
		aSaveCode,
	};

	if(!SavesFileExists)
	{
		CsvWrite(File, 4, SAVES_HEADER);
	}
	CsvWrite(File, 4, apColumns);
	io_close(File);
}

void CChat::AddLine(int ClientId, int Team, const char *pLine)
{
	if(GameClient()->m_BestClient.IsChatMutedByNamePart(ClientId, Team)) // bestclient
		return; // bestclient

	if(*pLine == 0 ||
		(ClientId == SERVER_MSG && !g_Config.m_ClShowChatSystem) ||
		(ClientId >= 0 && (GameClient()->m_aClients[ClientId].m_aName[0] == '\0' || // unknown client
					  GameClient()->m_aClients[ClientId].m_ChatIgnore ||
					  (GameClient()->m_Snap.m_LocalClientId != ClientId && g_Config.m_ClShowChatFriends && !GameClient()->m_aClients[ClientId].m_Friend) ||
					  (GameClient()->m_Snap.m_LocalClientId != ClientId && g_Config.m_ClShowChatTeamMembersOnly && GameClient()->IsOtherTeam(ClientId) && GameClient()->m_Teams.Team(GameClient()->m_Snap.m_LocalClientId) != TEAM_FLOCK) ||
					  (GameClient()->m_Snap.m_LocalClientId != ClientId && GameClient()->m_aClients[ClientId].m_Foe))))
		return;

	// TClient
	if(ClientId == CLIENT_MSG && !g_Config.m_TcShowChatClient)
		return;

	// TClient
	if(([&]() {
		   if(ClientId == CLIENT_MSG || ClientId == SERVER_MSG)
			   return false;
		   for(const auto LocalClientId : GameClient()->m_aLocalIds)
			   if(LocalClientId == ClientId)
				   return false;
		   auto &Re = GameClient()->m_TClient.m_RegexChatIgnore;
		   return Re.error().empty() && Re.test(pLine);
	   })())
		return;

	// trim right and set maximum length to 256 utf8-characters
	int Length = 0;
	const char *pStr = pLine;
	const char *pEnd = nullptr;
	while(*pStr)
	{
		const char *pStrOld = pStr;
		int Code = str_utf8_decode(&pStr);

		// check if unicode is not empty
		if(!str_utf8_isspace(Code))
		{
			pEnd = nullptr;
		}
		else if(pEnd == nullptr)
		{
			pEnd = pStrOld;
		}

		if(++Length >= MAX_CHAT_LENGTH)
		{
			*(const_cast<char *>(pStr)) = '\0';
			break;
		}
	}
	if(pEnd != nullptr)
		*(const_cast<char *>(pEnd)) = '\0';

	if(*pLine == 0)
		return;

	bool Highlighted = false;

	auto &&FChatMsgCheckAndPrint = [](const CLine &Line) {
		ColorRGBA ChatLogColor = ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f);
		if(Line.m_Highlighted)
		{
			ChatLogColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageHighlightColor));
		}
		else
		{
			if(Line.m_Friend && g_Config.m_ClMessageFriend)
				ChatLogColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageFriendColor));
			else if(Line.m_Team)
				ChatLogColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageTeamColor));
			else if(Line.m_ClientId == SERVER_MSG)
				ChatLogColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageSystemColor));
			else if(Line.m_ClientId == CLIENT_MSG)
				ChatLogColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageClientColor));
			else // regular message
				ChatLogColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageColor));
		}

		const char *pFrom;
		if(Line.m_Whisper)
			pFrom = "chat/whisper";
		else if(Line.m_Team)
			pFrom = "chat/team";
		else if(Line.m_ClientId == SERVER_MSG)
			pFrom = "chat/server";
		else if(Line.m_ClientId == CLIENT_MSG)
			pFrom = "chat/client";
		else
			pFrom = "chat/all";

		log_info_color(color_cast<LOG_COLOR>(ChatLogColor), pFrom, "%s%s%s", Line.m_aName, Line.m_ClientId >= 0 ? ": " : "", Line.m_aText);
	};

	// Custom color for new line
	std::optional<ColorRGBA> CustomColor = std::nullopt;
	if(ClientId == CLIENT_MSG)
		CustomColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageClientColor));

	const char *pHighlightText = pLine;
	CUClientChatReply::SReplyMeta HighlightReplyMeta;
	char aHighlightDisplay[MAX_CHAT_LENGTH];
	aHighlightDisplay[0] = '\0';
	if(CUClientChatReply::IsReplyFeatureEnabled() && CUClientChatReply::TryParseReply(pLine, HighlightReplyMeta, aHighlightDisplay, sizeof(aHighlightDisplay)))
		pHighlightText = aHighlightDisplay;

	// bestclient
	if(Client()->State() != IClient::STATE_DEMOPLAYBACK)
	{
		if(ClientId >= 0 && ClientId != GameClient()->m_aLocalIds[0] && ClientId != GameClient()->m_aLocalIds[1])
		{
			for(int LocalId : GameClient()->m_aLocalIds)
			{
				Highlighted |= LocalId >= 0 && LineShouldHighlight(pHighlightText, GameClient()->m_aClients[LocalId].m_aName);
			}
		}
		else if(Team == TEAM_UCLIENT && ClientId == CLIENT_MSG)
		{
			for(int LocalId : GameClient()->m_aLocalIds)
			{
				if(LocalId < 0)
					continue;
				const char *pLocalName = GameClient()->m_aClients[LocalId].m_aName;
				if(m_aPendingUClientName[0] != '\0' && str_comp(m_aPendingUClientName, pLocalName) == 0)
					continue;
				Highlighted |= LineShouldHighlight(pHighlightText, pLocalName);
			}
		}
	}
	else
	{
		// on demo playback use local id from snap directly,
		// since m_aLocalIds isn't valid there
		Highlighted |= GameClient()->m_Snap.m_LocalClientId >= 0 && LineShouldHighlight(pHighlightText, GameClient()->m_aClients[GameClient()->m_Snap.m_LocalClientId].m_aName);
	}

	if(Team == TEAM_UCLIENT && !g_Config.m_UcChatDisableAudienceMentions)
	{
		Highlighted |= LineContainsUClientAudienceMention(pHighlightText, "@everyone");
		Highlighted |= LineContainsUClientAudienceMention(pHighlightText, "@here");
	}
	if(HighlightReplyMeta.m_Valid)
	{
		for(int LocalId : GameClient()->m_aLocalIds)
		{
			if(LocalId >= 0 && str_comp(HighlightReplyMeta.m_aReplyToName, GameClient()->m_aClients[LocalId].m_aName) == 0)
				Highlighted = true;
		}
	}

	if(g_Config.m_BcChatOnlyTagsAndWhispers && !Highlighted && Team < 2)
		return;
	// bestclient

	CLine &PreviousLine = m_aLines[m_CurrentLine];

	// Team Number:
	// 0 = global; 1 = team; 2 = sending whisper; 3 = receiving whisper

	// If it's a client message, m_aText will have ": " prepended so we have to work around it.
	if(PreviousLine.m_Initialized &&
		PreviousLine.m_TeamNumber == Team &&
		PreviousLine.m_ClientId == ClientId &&
		str_comp(PreviousLine.m_aText, pLine) == 0 &&
		PreviousLine.m_CustomColor == CustomColor)
	{
		PreviousLine.m_TimesRepeated++;
		TextRender()->DeleteTextContainer(PreviousLine.m_TextContainerIndex);
		Graphics()->DeleteQuadContainer(PreviousLine.m_QuadContainerIndex);
		PreviousLine.m_Time = time();
		PreviousLine.m_aYOffset[0] = -1.0f;
		PreviousLine.m_aYOffset[1] = -1.0f;

		FChatMsgCheckAndPrint(PreviousLine);
		return;
	}

	m_CurrentLine = (m_CurrentLine + 1) % MAX_LINES;

	// bestclient
	CChatScroll::OnLineAdded(*this);
	// bestclient

	CLine &CurrentLine = m_aLines[m_CurrentLine];
	CurrentLine.Reset(*this);
	CurrentLine.m_Initialized = true;
	CurrentLine.m_Time = time();
	CurrentLine.m_aYOffset[0] = -1.0f;
	CurrentLine.m_aYOffset[1] = -1.0f;
	CurrentLine.m_ClientId = ClientId;
	CurrentLine.m_TeamNumber = Team;
	CurrentLine.m_Team = Team == 1;
	CurrentLine.m_UClient = Team == TEAM_UCLIENT;
	CurrentLine.m_Whisper = Team >= 2 && Team != TEAM_UCLIENT;
	CurrentLine.m_NameColor = -2;
	CurrentLine.m_CustomColor = CustomColor;
	CurrentLine.m_Highlighted = Highlighted;

	str_copy(CurrentLine.m_aText, pLine);

	if(CurrentLine.m_ClientId == SERVER_MSG)
	{
		str_copy(CurrentLine.m_aName, "*** ");
	}
	else if(CurrentLine.m_ClientId == CLIENT_MSG)
	{
		if(Team == TEAM_UCLIENT && m_aPendingUClientName[0] != '\0')
			str_copy(CurrentLine.m_aName, m_aPendingUClientName);
		else
			str_copy(CurrentLine.m_aName, "— ");
	}
	else
	{
		const auto &LineAuthor = GameClient()->m_aClients[CurrentLine.m_ClientId];

		if(LineAuthor.m_Active)
		{
			if(LineAuthor.m_Team == TEAM_SPECTATORS)
				CurrentLine.m_NameColor = TEAM_SPECTATORS;

			if(GameClient()->IsTeamPlay())
			{
				if(LineAuthor.m_Team == TEAM_RED)
					CurrentLine.m_NameColor = TEAM_RED;
				else if(LineAuthor.m_Team == TEAM_BLUE)
					CurrentLine.m_NameColor = TEAM_BLUE;
			}
		}

		if(Team == TEAM_WHISPER_SEND)
		{
			str_copy(CurrentLine.m_aName, "→");
			if(LineAuthor.m_Active)
			{
				str_append(CurrentLine.m_aName, " ");
				str_append(CurrentLine.m_aName, LineAuthor.m_aName);
			}
			CurrentLine.m_NameColor = TEAM_BLUE;
			CurrentLine.m_Highlighted = false;
			Highlighted = false;
		}
		else if(Team == TEAM_WHISPER_RECV)
		{
			str_copy(CurrentLine.m_aName, "←");
			if(LineAuthor.m_Active)
			{
				str_append(CurrentLine.m_aName, " ");
				str_append(CurrentLine.m_aName, LineAuthor.m_aName);
			}
			CurrentLine.m_NameColor = TEAM_RED;
			CurrentLine.m_Highlighted = true;
			Highlighted = true;
		}
		else
		{
			str_copy(CurrentLine.m_aName, LineAuthor.m_aName);
		}

		if(LineAuthor.m_Active)
		{
			CurrentLine.m_Friend = LineAuthor.m_Friend;
			CurrentLine.m_pManagedTeeRenderInfo = GameClient()->CreateManagedTeeRenderInfo(LineAuthor, ClientId); // bestclient
		}
	}

	FChatMsgCheckAndPrint(CurrentLine);

	// play sound
	int64_t Now = time();
	if(ClientId == SERVER_MSG)
	{
		if(Now - m_aLastSoundPlayed[CHAT_SERVER] >= time_freq() * 3 / 10)
		{
			if(g_Config.m_SndServerMessage)
			{
				GameClient()->m_Sounds.Play(CSounds::CHN_GUI, SOUND_CHAT_SERVER, 1.0f);
				m_aLastSoundPlayed[CHAT_SERVER] = Now;
			}
		}
	}
	else if(ClientId == CLIENT_MSG && !(Team == TEAM_UCLIENT && Highlighted))
	{
		// No sound yet
	}
	else if(Highlighted && Client()->State() != IClient::STATE_DEMOPLAYBACK)
	{
		if(Now - m_aLastSoundPlayed[CHAT_HIGHLIGHT] >= time_freq() * 3 / 10)
		{
			char aBuf[1024];
			str_format(aBuf, sizeof(aBuf), "%s: %s", CurrentLine.m_aName, CurrentLine.m_aText);
			Client()->Notify("DDNet Chat", aBuf);
			if(g_Config.m_SndHighlight)
			{
				GameClient()->m_Sounds.Play(CSounds::CHN_GUI, SOUND_CHAT_HIGHLIGHT, 1.0f);
				m_aLastSoundPlayed[CHAT_HIGHLIGHT] = Now;
			}

			if(g_Config.m_ClEditor)
			{
				GameClient()->Editor()->UpdateMentions();
			}
		}
	}
	else if(Team != TEAM_WHISPER_SEND)
	{
		if(Now - m_aLastSoundPlayed[CHAT_CLIENT] >= time_freq() * 3 / 10)
		{
			bool PlaySound = CurrentLine.m_Team ? g_Config.m_SndTeamChat : g_Config.m_SndChat;
#if defined(CONF_VIDEORECORDER)
			if(IVideo::Current())
			{
				PlaySound &= (bool)g_Config.m_ClVideoShowChat;
			}
#endif
			if(PlaySound)
			{
				GameClient()->m_Sounds.Play(CSounds::CHN_GUI, SOUND_CHAT_CLIENT, 1.0f);
				m_aLastSoundPlayed[CHAT_CLIENT] = Now;
			}
		}
	}

	// TClient
	GameClient()->m_Translate.AutoTranslate(CurrentLine);
	ApplyUClientIncomingLine(CurrentLine, ClientId, Team, pLine);
}

void CChat::OnPrepareLines(float y)
{
	// bestclient
	static bool s_QuadScrollAnchorFixed = false;
	if(!s_QuadScrollAnchorFixed)
	{
		for(CLine &Line : m_aLines)
		{
			Graphics()->DeleteQuadContainer(Line.m_QuadContainerIndex);
			Line.m_QuadContainerIndex = -1;
		}
		s_QuadScrollAnchorFixed = true;
	}
	// bestclient
	const float Height = HudLayout::CANVAS_HEIGHT;
	const float Width = Height * Graphics()->ScreenAspect();
	const auto Layout = HudLayout::Get(HudLayout::MODULE_CHAT, Width, Height);
	const bool LayoutEnabled = HudLayout::IsEnabled(HudLayout::MODULE_CHAT);
	const float LayoutScale = std::clamp(Layout.m_Scale / 100.0f, 0.25f, 3.0f);
	float x = Layout.m_X;
	float FontSize = this->FontSize();
	const bool IsScoreBoardOpen = GameClient()->m_Scoreboard.IsShown() && (Graphics()->ScreenAspect() > 1.7f); // only assume scoreboard when screen ratio is widescreen(something around 16:9)
	const bool EditorPreview = GameClient()->m_HudEditor.IsActive();
	const bool ShowLargeArea = EditorPreview || m_Show || (m_Mode != MODE_NONE && g_Config.m_ClShowChat == 1) || g_Config.m_ClShowChat == 2;
	const bool LayoutChanged = Layout.m_X != m_PrevHudLayoutX || Layout.m_Y != m_PrevHudLayoutY || Layout.m_Scale != m_PrevHudLayoutScale || LayoutEnabled != m_PrevHudLayoutEnabled;
	const bool ModeActive = m_Mode != MODE_NONE;
	const bool ForceRecreate = IsScoreBoardOpen != m_PrevScoreBoardShowed || ShowLargeArea != m_PrevShowChat || ModeActive != m_PrevModeActive || LayoutChanged;
	m_PrevScoreBoardShowed = IsScoreBoardOpen;
	m_PrevShowChat = ShowLargeArea;
	m_PrevHudLayoutX = Layout.m_X;
	m_PrevHudLayoutY = Layout.m_Y;
	m_PrevHudLayoutScale = Layout.m_Scale;
	m_PrevHudLayoutEnabled = LayoutEnabled;
	m_PrevModeActive = ModeActive;
	// bestclient

	const int TeeSize = MessageTeeSize();
	float RealMsgPaddingX = MessagePaddingX();
	float RealMsgPaddingY = MessagePaddingY();
	float RealMsgPaddingTee = TeeSize + MESSAGE_TEE_PADDING_RIGHT;

	if(g_Config.m_ClChatOld)
	{
		RealMsgPaddingX = 0;
		RealMsgPaddingY = 0;
		RealMsgPaddingTee = 0;
	}

	int64_t Now = time();
	// bestclient
	float LineWidth = (IsScoreBoardOpen ? std::max(85.0f * LayoutScale, FontSize * 85.0f / 6.0f) : ChatWidth()) - (RealMsgPaddingX * 1.5f) - RealMsgPaddingTee;
	// bestclient

	// bestclient
	float HeightLimit;
	if(IsScoreBoardOpen)
		HeightLimit = y - 93.0f * LayoutScale;
	else if(ShowLargeArea)
		HeightLimit = y - 223.0f * LayoutScale;
	else
		HeightLimit = y - 73.0f * LayoutScale;
	// bestclient
	float Begin = x;
	float TextBegin = Begin + RealMsgPaddingX / 2.0f;
	int OffsetType = IsScoreBoardOpen ? 1 : 0;

	float LineY = y + m_BacklogScrollOffset;
	bool AllowTopClip = true;
	for(int i = 0; i < MAX_LINES; i++) // bestclient
	{
		CLine &Line = m_aLines[((m_CurrentLine - i) + MAX_LINES) % MAX_LINES];
		if(!Line.m_Initialized)
			break;
		// bestclient
		if(Now > Line.m_Time + 16 * time_freq() && !m_PrevShowChat && !GameClient()->m_HudEditor.IsActive())
			break;
		if(Line.m_BcSavesChat && Line.m_aText[0] == '\0')
		{
			Line.m_aYOffset[0] = 0.0f;
			Line.m_aYOffset[1] = 0.0f;
			continue;
		}
		// bestclient

		const float LineH = Line.m_aYOffset[OffsetType] >= 0.0f ? Line.m_aYOffset[OffsetType] : FontSize + RealMsgPaddingY;
		LineY -= LineH;
		if(LineY < HeightLimit && !AllowTopClip)
			break;
		AllowTopClip = false;

		if(Line.m_TextContainerIndex.Valid() && Line.m_aYOffset[OffsetType] >= 0.0f && !ForceRecreate) // bestclient
			continue;

		TextRender()->DeleteTextContainer(Line.m_TextContainerIndex);
		Graphics()->DeleteQuadContainer(Line.m_QuadContainerIndex);
		Line.m_vLinkBounds.clear();
		Line.m_vLinks.clear();

		char aClientId[16] = "";
		if(g_Config.m_ClShowIds && Line.m_ClientId >= 0 && Line.m_aName[0] != '\0')
		{
			GameClient()->FormatClientId(Line.m_ClientId, aClientId, EClientIdFormat::INDENT_AUTO);
		}

		char aCount[12];
		if(Line.m_ClientId < 0)
			str_format(aCount, sizeof(aCount), "[%d] ", Line.m_TimesRepeated + 1);
		else
			str_format(aCount, sizeof(aCount), " [%d]", Line.m_TimesRepeated + 1);

		const char *pText = Line.m_aDisplayText[0] != '\0' ? Line.m_aDisplayText : Line.m_aText;
		// bestclient
		bool TextHiddenByStreamer = false;
		if(Config()->m_ClStreamerMode && Line.m_ClientId == SERVER_MSG)
		{
			if(str_startswith(Line.m_aText, "Team save in progress. You'll be able to load with '/load ") && str_endswith(Line.m_aText, "'"))
			{
				TextHiddenByStreamer = true;
				pText = "Team save in progress. You'll be able to load with '/load *** *** ***'";
			}
			else if(str_startswith(Line.m_aText, "Team save in progress. You'll be able to load with '/load") && str_endswith(Line.m_aText, "if it fails"))
			{
				TextHiddenByStreamer = true;
				pText = "Team save in progress. You'll be able to load with '/load *** *** ***' if save is successful or with '/load *** *** ***' if it fails";
			}
			else if(str_startswith(Line.m_aText, "Team successfully saved by ") && str_endswith(Line.m_aText, " to continue"))
			{
				TextHiddenByStreamer = true;
				pText = "Team successfully saved by ***. Use '/load *** *** ***' to continue";
			}
		}
		// bestclient

		const CColoredParts ColoredParts(pText, Line.m_ClientId == CLIENT_MSG);
		if(!ColoredParts.Colors().empty() && ColoredParts.Colors()[0].m_Index == 0)
			Line.m_CustomColor = ColoredParts.Colors()[0].m_Color;
		pText = ColoredParts.Text();

		const char *pTranslatedError = nullptr;
		const char *pTranslatedText = nullptr;
		if(Line.m_pTranslateResponse != nullptr && Line.m_pTranslateResponse->m_Shown && Line.m_pTranslateResponse->m_Text[0])
		{
			// bestclient
			if(TextHiddenByStreamer)
			{
				pTranslatedError = TCLocalize("Translated text hidden due to streamer mode");
			}
			else if(Line.m_pTranslateResponse->m_Error)
			{
				pTranslatedError = Line.m_pTranslateResponse->m_Text;
			}
			else
			{
				pTranslatedText = Line.m_pTranslateResponse->m_Text;
			}
		}
		// bestclient

		// the position the text was created
		Line.m_TextYOffset = LineY + RealMsgPaddingY / 2.0f;

		int CurRenderFlags = TextRender()->GetRenderFlags();
		TextRender()->SetRenderFlags(CurRenderFlags | ETextRenderFlags::TEXT_RENDER_FLAG_NO_AUTOMATIC_QUAD_UPLOAD);

		// reset the cursor
		CTextCursor LineCursor;
		LineCursor.SetPosition(vec2(TextBegin, Line.m_TextYOffset));
		LineCursor.m_FontSize = FontSize;
		LineCursor.m_LineWidth = LineWidth;

		// Message is from valid player
		if(LineNeedsTeePadding(Line))
		{
			LineCursor.m_X += RealMsgPaddingTee;

			if(ShouldShowFriendMarker(Line))
			{
				TextRender()->TextColor(color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageFriendColor)).WithAlpha(1.0f));
				TextRender()->CreateOrAppendTextContainer(Line.m_TextContainerIndex, &LineCursor, "♥ ");
			}
		}

		// render name
		ColorRGBA NameColor;
		if(Line.m_CustomColor)
			NameColor = *Line.m_CustomColor;
		else if(Line.m_ClientId == SERVER_MSG)
			NameColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageSystemColor));
		else if(Line.m_UClient)
			NameColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_UcMessageColor));
		else if(Line.m_ClientId == CLIENT_MSG)
			NameColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageClientColor));
		else if(Line.m_ClientId >= 0 && g_Config.m_TcWarList && g_Config.m_TcWarListChat && GameClient()->m_WarList.GetAnyWar(Line.m_ClientId)) // TClient
			NameColor = GameClient()->m_WarList.GetPriorityColor(Line.m_ClientId);
		else if(Line.m_Team)
			NameColor = CalculateNameColor(ColorHSLA(g_Config.m_ClMessageTeamColor));
		else if(Line.m_NameColor == TEAM_RED)
			NameColor = ColorRGBA(1.0f, 0.5f, 0.5f, 1.0f);
		else if(Line.m_NameColor == TEAM_BLUE)
			NameColor = ColorRGBA(0.7f, 0.7f, 1.0f, 1.0f);
		else if(Line.m_NameColor == TEAM_SPECTATORS)
			NameColor = ColorRGBA(0.75f, 0.5f, 0.75f, 1.0f);
		else if(Line.m_ClientId >= 0 && g_Config.m_ClChatTeamColors && GameClient()->m_Teams.Team(Line.m_ClientId))
			NameColor = GameClient()->GetDDTeamColor(GameClient()->m_Teams.Team(Line.m_ClientId), 0.75f);
		else
			NameColor = ColorRGBA(0.8f, 0.8f, 0.8f, 1.0f);

		TextRender()->TextColor(NameColor);
		TextRender()->CreateOrAppendTextContainer(Line.m_TextContainerIndex, &LineCursor, aClientId);
		TextRender()->CreateOrAppendTextContainer(Line.m_TextContainerIndex, &LineCursor, Line.m_aName);

		if(Line.m_TimesRepeated > 0)
		{
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.3f);
			TextRender()->CreateOrAppendTextContainer(Line.m_TextContainerIndex, &LineCursor, aCount);
		}

		if(LineNeedsNameColon(Line))
		{
			TextRender()->TextColor(NameColor);
			TextRender()->CreateOrAppendTextContainer(Line.m_TextContainerIndex, &LineCursor, LineNameSeparator(Line));
		}

		ColorRGBA Color;
		if(Line.m_Highlighted)
			Color = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageHighlightColor));
		else if(Line.m_CustomColor)
			Color = *Line.m_CustomColor;
		else if(Line.m_ClientId == SERVER_MSG)
			Color = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageSystemColor));
		else if(Line.m_UClient)
			Color = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_UcMessageColor));
		else if(Line.m_ClientId == CLIENT_MSG)
			Color = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageClientColor));
		else if(Line.m_Team)
			Color = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageTeamColor));
		else // regular message
			Color = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageColor));
		TextRender()->TextColor(Color);

		CTextCursor AppendCursor = LineCursor;
		AppendCursor.m_LongestLineWidth = 0.0f;
		if(!IsScoreBoardOpen && !g_Config.m_ClChatOld)
		{
			AppendCursor.m_StartX = LineCursor.m_X;
			AppendCursor.m_LineWidth -= LineCursor.m_LongestLineWidth;
		}

		if(pTranslatedText)
		{
			// bestclient
			AppendCursor.m_LineCount = 1;
			AppendCursor.m_Y = AppendCursor.m_StartY;
			// bestclient
			TextRender()->CreateOrAppendTextContainer(Line.m_TextContainerIndex, &AppendCursor, pTranslatedText);
		}
		else if(pTranslatedError)
		{
			TextRender()->CreateOrAppendTextContainer(Line.m_TextContainerIndex, &AppendCursor, pText);
			ColorRGBA ColorSub = Color;
			ColorSub.r = 0.7f;
			ColorSub.g = 0.6f;
			ColorSub.b = 0.6f;
			TextRender()->TextColor(ColorSub);
			TextRender()->CreateOrAppendTextContainer(Line.m_TextContainerIndex, &AppendCursor, "\n");
			AppendCursor.m_FontSize *= 0.8f;
			TextRender()->CreateOrAppendTextContainer(Line.m_TextContainerIndex, &AppendCursor, pTranslatedError);
			AppendCursor.m_FontSize /= 0.8f;
			TextRender()->TextColor(Color);
		}
		else
		{
			ColoredParts.AddSplitsToCursor(AppendCursor);
			AppendChatTextWithLinks(TextRender(), Line.m_TextContainerIndex, AppendCursor, pText, &Line.m_vLinkBounds, &Line.m_vLinks);
			AppendCursor.m_vColorSplits.clear();
		}

		const CTextCursor &AnchorCursor = AppendCursor.m_Y > LineCursor.m_Y || (AppendCursor.m_Y == LineCursor.m_Y && AppendCursor.m_X >= LineCursor.m_X) ? AppendCursor : LineCursor;
		Line.m_ReplyButtonAnchorX = AnchorCursor.m_X;
		Line.m_ReplyButtonAnchorY = AnchorCursor.m_Y;
		Line.m_ReplyButtonAnchorValid = CanShowReplyButton(Line);

		const float RenderedHeight = maximum(LineCursor.Height(), AppendCursor.Height()) + RealMsgPaddingY;
		if(Line.m_aYOffset[OffsetType] < RenderedHeight)
			Line.m_aYOffset[OffsetType] = RenderedHeight;
		Line.m_aUClientHeightApplied[OffsetType] = false;

		if(!g_Config.m_ClChatOld && (Line.m_aText[0] != '\0' || Line.m_aName[0] != '\0'))
		{
			float FullWidth = RealMsgPaddingX * 1.5f;
			if(!IsScoreBoardOpen && !g_Config.m_ClChatOld)
			{
				FullWidth += LineCursor.m_LongestLineWidth + AppendCursor.m_LongestLineWidth;
			}
			else
			{
				FullWidth += std::max(LineCursor.m_LongestLineWidth, AppendCursor.m_LongestLineWidth);
			}
			Graphics()->SetColor(1, 1, 1, 1);
			Line.m_QuadContainerIndex = Graphics()->CreateRectQuadContainer(Begin, LineY, FullWidth, Line.m_aYOffset[OffsetType], MessageRounding(), IGraphics::CORNER_ALL);
		}

		TextRender()->SetRenderFlags(CurRenderFlags);
		if(Line.m_TextContainerIndex.Valid())
			TextRender()->UploadTextContainer(Line.m_TextContainerIndex);
	}

	TextRender()->TextColor(TextRender()->DefaultTextColor());
}

void CChat::OnRender()
{
	if(Client()->State() != IClient::STATE_ONLINE && Client()->State() != IClient::STATE_DEMOPLAYBACK)
		return;

	// send pending chat messages
	if(m_PendingChatCounter > 0 && m_LastChatSend + time_freq() < time())
	{
		CHistoryEntry *pEntry = m_History.Last();
		// bestclient
		int Pending = m_PendingChatCounter;
		for(; pEntry; pEntry = m_History.Prev(pEntry))
		{
			if(!pEntry->m_LocalPractice && --Pending == 0)
			// bestclient
			{
				SendChat(pEntry->m_Team, pEntry->m_aText);
				break;
			}
		}
		--m_PendingChatCounter;
	}
	if(!m_vPendingChatQueue.empty() && m_LastChatSend + time_freq() < time())
	{
		const CPendingChatEntry Entry = m_vPendingChatQueue.front();
		m_vPendingChatQueue.erase(m_vPendingChatQueue.begin());
		SendChat(Entry.m_Team, Entry.m_aText);
	}

	const float Height = 300.0f;
	const float Width = Height * Graphics()->ScreenAspect();
	Graphics()->MapScreenToSize(Width, Height);
	m_TranslateButtonRectValid = false; // bestclient

	// bestclient
	if(!HudLayout::IsEnabled(HudLayout::MODULE_CHAT) && m_Mode == MODE_NONE)
		return;
	const auto ChatLayout = HudLayout::Get(HudLayout::MODULE_CHAT, Width, Height);
	const float LayoutScale = std::clamp(ChatLayout.m_Scale / 100.0f, 0.25f, 3.0f);
	float x = ChatLayout.m_X;
	float y = ChatLayout.m_Y;
	const float ModuleAlpha = HudLayout::AlphaFactor(HudLayout::MODULE_CHAT);
	const bool EditorPreview = GameClient()->m_HudEditor.IsActive();
	// bestclient

	float ScaledFontSize = FontSize() * (8.0f / 6.0f);
	// bestclient
	const float ChatOpenOffsetY = GameClient()->m_BcUiAnimations.ChatOpenOffsetY(Height, m_Mode != MODE_NONE);
	// bestclient
	if(m_Mode != MODE_NONE)
	{
		// render chat input
		CTextCursor InputCursor;
		// bestclient
		InputCursor.SetPosition(vec2(x, y + ChatOpenOffsetY));
		// bestclient
		InputCursor.m_FontSize = ScaledFontSize;
		// bestclient
		InputCursor.m_LineWidth = ChatWidth() - 190.0f * LayoutScale;
		InputCursor.m_LineWidth = std::max(InputCursor.m_LineWidth, 190.0f * LayoutScale);
		// bestclient

		if(m_Mode == MODE_ALL)
			TextRender()->TextEx(&InputCursor, Localize("All"));
		else if(m_Mode == MODE_TEAM)
			TextRender()->TextEx(&InputCursor, Localize("Team"));
		else if(m_Mode == MODE_UCLIENT)
			TextRender()->TextEx(&InputCursor, "UClient");
		else
			TextRender()->TextEx(&InputCursor, Localize("Chat"));

		TextRender()->TextEx(&InputCursor, ": ");

		const float MessageMaxWidth = InputCursor.m_LineWidth - (InputCursor.m_X - InputCursor.m_StartX);
		const CUIRect ClippingRect = {InputCursor.m_X, InputCursor.m_Y, MessageMaxWidth, 2.25f * InputCursor.m_FontSize};
		const float XScale = Graphics()->ScreenWidth() / Width;
		const float YScale = Graphics()->ScreenHeight() / Height;
		// bestclient
		const CUIRect ChatInputClipRect = GameClient()->m_BcUiAnimations.ChatInputClipRect(ClippingRect, Width);
		Graphics()->ClipEnable((int)(ChatInputClipRect.x * XScale), (int)(ChatInputClipRect.y * YScale), (int)(ChatInputClipRect.w * XScale), (int)(ChatInputClipRect.h * YScale));
		// bestclient

		float ScrollOffset = m_Input.GetScrollOffset();
		float ScrollOffsetChange = m_Input.GetScrollOffsetChange();

		// bestclient
		if(m_TranslateSettingsInputActive && Ui()->IsPopupOpen(&m_TranslateSettingsPopupId))
			m_Input.Deactivate();
		else
		{
			m_TranslateSettingsInputActive = false;
			m_Input.Activate(EInputPriority::CHAT);
		}
		// bestclient
		const CUIRect InputCursorRect = {InputCursor.m_X, InputCursor.m_Y - ScrollOffset, 0.0f, 0.0f};
		const bool WasChanged = m_Input.WasChanged();
		const bool WasCursorChanged = m_Input.WasCursorChanged();
		const bool Changed = WasChanged || WasCursorChanged;
		// bestclient
		const STextBoundingBox BoundingBox = GameClient()->m_BcUiAnimations.RenderChatTypingInput(m_Input, InputCursorRect, InputCursor.m_FontSize, MessageMaxWidth, Changed);
		// bestclient

		Graphics()->ClipDisable();

		// Scroll up or down to keep the caret inside the clipping rect
		const float CaretPositionY = m_Input.GetCaretPosition().y - ScrollOffsetChange;
		if(CaretPositionY < ClippingRect.y)
			ScrollOffsetChange -= ClippingRect.y - CaretPositionY;
		else if(CaretPositionY + InputCursor.m_FontSize > ClippingRect.y + ClippingRect.h)
			ScrollOffsetChange += CaretPositionY + InputCursor.m_FontSize - (ClippingRect.y + ClippingRect.h);

		Ui()->DoSmoothScrollLogic(&ScrollOffset, &ScrollOffsetChange, ClippingRect.h, BoundingBox.m_H);

		m_Input.SetScrollOffset(ScrollOffset);
		m_Input.SetScrollOffsetChange(ScrollOffsetChange);

		// Autocompletion hint
		if(m_Input.GetString()[0] == '/' && m_Input.GetString()[1] != '\0' && !m_vServerCommands.empty())
		{
			for(const auto &Command : m_vServerCommands)
			{
				if(str_startswith_nocase(Command.m_aName, m_Input.GetString() + 1))
				{
					InputCursor.m_X = InputCursor.m_X + TextRender()->TextWidth(InputCursor.m_FontSize, m_Input.GetString(), -1, InputCursor.m_LineWidth);
					InputCursor.m_Y = m_Input.GetCaretPosition().y;
					TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.5f);
					TextRender()->TextEx(&InputCursor, Command.m_aName + str_length(m_Input.GetString() + 1));
					TextRender()->TextColor(TextRender()->DefaultTextColor());
					break;
				}
			}
		}
		// bestclient
		else if(m_Input.GetString()[0] == '!' && m_Input.GetString()[1] != '\0')
		{
			InputCursor.m_X = InputCursor.m_X + TextRender()->TextWidth(InputCursor.m_FontSize, m_Input.GetString(), -1, InputCursor.m_LineWidth);
			InputCursor.m_Y = m_Input.GetCaretPosition().y;
			CChatQoL::TryRenderBangCommandHint(GameClient(), m_Input.GetString(), &InputCursor, TextRender());
		}
		// bestclient

		// bestclient
		const float TranslateButtonSize = std::max(24.0f, InputCursor.m_FontSize * 1.75f);
		const float TranslateButtonGap = 4.0f;
		const float UiScale = Ui()->Screen()->h / Height;
		m_TranslateButtonRect = {
			ClippingRect.x + ClippingRect.w + TranslateButtonGap,
			y,
			TranslateButtonSize,
			InputCursor.m_FontSize};
		m_TranslateButtonUiRect = {
			m_TranslateButtonRect.x * UiScale,
			m_TranslateButtonRect.y * UiScale,
			m_TranslateButtonRect.w * UiScale,
			m_TranslateButtonRect.h * UiScale};
		m_TranslateButtonRectValid = true;
		Ui()->MapScreen();
		RenderTranslateSettingsButton(m_TranslateButtonUiRect);
		Graphics()->MapScreenToSize(Width, Height);
		// bestclient
	}

	// bestclient
#if defined(CONF_VIDEORECORDER)
	if(!EditorPreview && !((g_Config.m_ClShowChat && !IVideo::Current()) || (g_Config.m_ClVideoShowChat && IVideo::Current())))
#else
	if(!EditorPreview && !g_Config.m_ClShowChat)
#endif
		return;
	// bestclient

	// bestclient
	if(!EditorPreview && g_Config.m_ClFocusMode && g_Config.m_ClFocusModeHideChat)
		return;
	// bestclient

	y -= ScaledFontSize;

	// bestclient
	bool IsScoreBoardOpen = GameClient()->m_Scoreboard.IsShown() && (Graphics()->ScreenAspect() > 1.7f);
	const bool ShowLargeArea = EditorPreview || m_Show || (m_Mode != MODE_NONE && g_Config.m_ClShowChat == 1) || g_Config.m_ClShowChat == 2;
	int64_t Now = time();
	float HeightLimit;
	if(IsScoreBoardOpen)
		HeightLimit = y - 93.0f * LayoutScale;
	else if(ShowLargeArea)
		HeightLimit = y - 223.0f * LayoutScale;
	else
		HeightLimit = y - 73.0f * LayoutScale;

	// bestclient
	const bool ChatInteractionActive = m_Mode != MODE_NONE && !Ui()->IsPopupOpen();
	// bestclient
	int OffsetType = IsScoreBoardOpen ? 1 : 0;
	float RealMsgPaddingX = MessagePaddingX();
	float RealMsgPaddingY = MessagePaddingY();
	float RealMsgPaddingTee = MessageTeeSize() + MESSAGE_TEE_PADDING_RIGHT;
	if(g_Config.m_ClChatOld)
	{
		RealMsgPaddingX = 0;
		RealMsgPaddingY = 0;
		RealMsgPaddingTee = 0;
	}
	const float MeasureFontSize = FontSize();
	const float LineWidth = (IsScoreBoardOpen ? std::max(85.0f * LayoutScale, MeasureFontSize * 85.0f / 6.0f) : ChatWidth()) - (RealMsgPaddingX * 1.5f) - RealMsgPaddingTee;
	const float TextBegin = x + RealMsgPaddingX / 2.0f;
	const bool ModeActive = m_Mode != MODE_NONE;
	const bool LayoutEnabled = HudLayout::IsEnabled(HudLayout::MODULE_CHAT);
	const bool LayoutChanged = ChatLayout.m_X != m_PrevHudLayoutX || ChatLayout.m_Y != m_PrevHudLayoutY || ChatLayout.m_Scale != m_PrevHudLayoutScale || LayoutEnabled != m_PrevHudLayoutEnabled;
	const bool ForceRecreate = IsScoreBoardOpen != m_PrevScoreBoardShowed || ShowLargeArea != m_PrevShowChat || ModeActive != m_PrevModeActive || LayoutChanged;
	CChatScroll::MeasureHeights(*this, TextBegin, MeasureFontSize, LineWidth, RealMsgPaddingY, RealMsgPaddingTee, OffsetType, IsScoreBoardOpen, ForceRecreate);
	CChatScroll::UpdateScrollbar(*this, x, y, Width, Height, HeightLimit, OffsetType, MeasureFontSize, RealMsgPaddingY, ChatInteractionActive);
	// bestclient

	OnPrepareLines(y);
	ApplyUClientLineHeights(OffsetType, MeasureFontSize, LineWidth);

	// bestclient
	CChatScroll::SActionFrame ActionFrame = CChatScroll::BeginActions(*this);
	m_TranslateMessageHoverLine = -1;
	m_HoveredReplyLineIndex = -1;
	m_HoveredLink.clear();
	m_HoveredServerJoinLineIndex = -1;
	float RenderY = y + m_BacklogScrollOffset;
	bool AllowTopClip = true;
	// bestclient
	for(int i = 0; i < MAX_LINES; i++) // bestclient
	{
		CLine &Line = m_aLines[((m_CurrentLine - i) + MAX_LINES) % MAX_LINES];
		if(!Line.m_Initialized)
			break;
		if(Now > Line.m_Time + 16 * time_freq() && !m_PrevShowChat)
			break;

		// bestclient
		if(Line.m_BcSavesChat && Line.m_aText[0] == '\0')
			continue;
		const float LineH = Line.m_aYOffset[OffsetType] >= 0.0f ? Line.m_aYOffset[OffsetType] : MeasureFontSize + RealMsgPaddingY;
		RenderY -= LineH;

		if(RenderY < HeightLimit && !AllowTopClip)
			break;
		AllowTopClip = false;

		float Blend = Now > Line.m_Time + 14 * time_freq() && !m_PrevShowChat ? 1.0f - (Now - Line.m_Time - 14 * time_freq()) / (2.0f * time_freq()) : 1.0f;
		const float LineRenderY = RenderY + GameClient()->m_BcUiAnimations.ChatMessageYOffset(Line.m_Time, Now);
		const float LineW = ChatWidth();
		const int ArrayIndex = ((m_CurrentLine - i) + MAX_LINES) % MAX_LINES;
		Line.m_LineRect = {x, LineRenderY, LineW, LineH};
		Line.m_LineRectValid = true;
		CChatScroll::NoteLineHover(ActionFrame, *this, ArrayIndex, x, LineW, LineRenderY, LineH, ChatInteractionActive);
		if(g_Config.m_BcTranslateMessageButton && ChatInteractionActive && Line.m_ClientId >= 0 && Line.m_aName[0] != '\0' && Line.m_aText[0] != '\0')
		{
			bool OwnMessage = false;
			for(const int LocalId : GameClient()->m_aLocalIds)
			{
				if(LocalId >= 0 && LocalId == Line.m_ClientId)
					OwnMessage = true;
			}
			if(!OwnMessage)
			{
				const float ButtonSize = MeasureFontSize * 1.6f;
				CUIRect ButtonRect = {x + LineW + 2.0f, LineRenderY - ButtonSize * 0.15f, ButtonSize, ButtonSize};
				const vec2 MousePos = ChatMousePos();
				const bool Hovered = MousePos.x >= ButtonRect.x && MousePos.x <= ButtonRect.x + ButtonRect.w &&
						     MousePos.y >= ButtonRect.y && MousePos.y <= ButtonRect.y + ButtonRect.h;
				if(Hovered)
					m_TranslateMessageHoverLine = ArrayIndex;
				const bool HasTranslation = Line.m_pTranslateResponse && Line.m_pTranslateResponse->m_Shown && Line.m_pTranslateResponse->m_Text[0] && !Line.m_pTranslateResponse->m_Error;
				const ColorRGBA IconColor = HasTranslation ? ColorRGBA(0.35f, 0.85f, 0.45f, Blend) :
									     (Hovered ? ColorRGBA(1.0f, 1.0f, 1.0f, Blend) : ColorRGBA(1.0f, 1.0f, 1.0f, 0.55f * Blend));
				const float UiScale = Ui()->Screen()->h / Height;
				const CUIRect UiButtonRect = {ButtonRect.x * UiScale, ButtonRect.y * UiScale, ButtonRect.w * UiScale, ButtonRect.h * UiScale};
				Ui()->MapScreen();
				TextRender()->SetFontPreset(EFontPreset::ICON_FONT);
				TextRender()->SetRenderFlags(ETextRenderFlags::TEXT_RENDER_FLAG_ONLY_ADVANCE_WIDTH |
							     ETextRenderFlags::TEXT_RENDER_FLAG_NO_X_BEARING |
							     ETextRenderFlags::TEXT_RENDER_FLAG_NO_Y_BEARING |
							     ETextRenderFlags::TEXT_RENDER_FLAG_NO_PIXEL_ALIGNMENT |
							     ETextRenderFlags::TEXT_RENDER_FLAG_NO_OVERSIZE);
				TextRender()->TextColor(IconColor);
				TextRender()->Text(UiButtonRect.x, UiButtonRect.y, UiButtonRect.h * 0.85f, FontIcon::EARTH_AMERICAS);
				TextRender()->SetRenderFlags(0);
				TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
				TextRender()->TextColor(TextRender()->DefaultTextColor());
				Graphics()->MapScreenToSize(Width, Height);
			}
		}
		// bestclient

		if(!g_Config.m_ClChatOld)
		{
			Graphics()->TextureClear();
			if(Line.m_QuadContainerIndex != -1)
			{
				Graphics()->SetColor(color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClChatBackgroundColor, true)).WithMultipliedAlpha(Blend * ModuleAlpha));
				Graphics()->RenderQuadContainerEx(Line.m_QuadContainerIndex, 0, -1, 0, ((LineRenderY + RealMsgPaddingY / 2.0f) - Line.m_TextYOffset));
			}
		}

		// bestclient
		if(CChatScroll::ShouldHighlight(ActionFrame, *this, ArrayIndex))
			CChatScroll::DrawHighlight(*this, x, LineRenderY, LineW, LineH, Blend * ModuleAlpha);
		// bestclient

		if(Line.m_TextContainerIndex.Valid())
		{
			if(!g_Config.m_ClChatOld && Line.m_pManagedTeeRenderInfo != nullptr)
			{
				CTeeRenderInfo TeeRenderInfo = GameClient()->m_BestClient.TeeRenderInfoForEvent(*Line.m_pManagedTeeRenderInfo); // bestclient
				const int TeeSize = MessageTeeSize();
				TeeRenderInfo.m_Size = TeeSize;

				float RowHeight = FontSize() + RealMsgPaddingY;
				float OffsetTeeY = TeeSize / 2.0f;
				float FullHeightMinusTee = RowHeight - TeeSize;

				RenderTools()->RenderIdleTeeAtCenter(&TeeRenderInfo, vec2(x + (RealMsgPaddingX + TeeSize) / 2.0f, LineRenderY + OffsetTeeY + FullHeightMinusTee / 2.0f), EMOTE_NORMAL, vec2(1, 0.1f), Blend * ModuleAlpha); // bestclient
			}

			const ColorRGBA TextColor = TextRender()->DefaultTextColor().WithMultipliedAlpha(Blend * ModuleAlpha);
			const ColorRGBA TextOutlineColor = TextRender()->DefaultTextOutlineColor().WithMultipliedAlpha(Blend * ModuleAlpha);
			TextRender()->RenderTextContainer(Line.m_TextContainerIndex, TextColor, TextOutlineColor, 0, (LineRenderY + RealMsgPaddingY / 2.0f) - Line.m_TextYOffset);
		}
#if UCLIENT_HAS_BESTCLIENT
		if(m_Mode != MODE_NONE && !Line.m_vLinkBounds.empty())
		{
			const float TextOffsetY = (LineRenderY + RealMsgPaddingY / 2.0f) - Line.m_TextYOffset;
			const vec2 MousePos = ChatMousePos();
			for(size_t LinkIndex = 0; LinkIndex < Line.m_vLinkBounds.size() && LinkIndex < Line.m_vLinks.size(); ++LinkIndex)
			{
				const STextBoundingBox &Bounds = Line.m_vLinkBounds[LinkIndex];
				if(MousePos.x >= Bounds.m_X && MousePos.x <= Bounds.m_X + Bounds.m_W &&
					MousePos.y >= Bounds.m_Y + TextOffsetY && MousePos.y <= Bounds.m_Y + TextOffsetY + Bounds.m_H)
				{
					m_HoveredLink = Line.m_vLinks[LinkIndex];
					break;
				}
			}
		}
#endif
		RenderUClientLineExtras(Line, x, LineRenderY, LineH, MeasureFontSize, Blend * ModuleAlpha);

#if UCLIENT_HAS_BESTCLIENT
		Line.m_ReplyButtonRectValid = false;
		if(m_Mode != MODE_NONE && CanShowReplyButton(Line) && Line.m_ReplyButtonAnchorValid)
		{
			const vec2 MousePos = ChatMousePos();
			const bool HoveredLine = MousePos.x >= x && MousePos.x <= x + LineW &&
						 MousePos.y >= LineRenderY && MousePos.y <= LineRenderY + LineH;
			if(HoveredLine)
			{
				const float TextOffsetY = (LineRenderY + RealMsgPaddingY / 2.0f) - Line.m_TextYOffset;
				const float BtnSize = maximum(6.5f, MeasureFontSize * 0.34f);
				float BtnX = Line.m_ReplyButtonAnchorX + MeasureFontSize * 1.05f;
				float BtnY = Line.m_ReplyButtonAnchorY + TextOffsetY + maximum(0.0f, (MeasureFontSize - BtnSize) * 0.5f) - MeasureFontSize * 0.08f;
				const float LineRight = x + LineW - 2.0f;
				if(BtnX + BtnSize > LineRight)
					BtnX = maximum(x, LineRight - BtnSize);
				if(BtnY + BtnSize > LineRenderY + LineH)
					BtnY = maximum(LineRenderY, LineRenderY + LineH - BtnSize);
				if(BtnY < LineRenderY)
					BtnY = LineRenderY;
				Line.m_ReplyButtonRect = {BtnX, BtnY, BtnSize, BtnSize};
				Line.m_ReplyButtonRectValid = true;
				m_HoveredReplyLineIndex = ArrayIndex;

				const bool HoveredBtn = MousePos.x >= BtnX && MousePos.x <= BtnX + BtnSize &&
							MousePos.y >= BtnY && MousePos.y <= BtnY + BtnSize;
				const ColorRGBA BtnColor = HoveredBtn ? ColorRGBA(0.30f, 0.38f, 0.58f, 0.90f * Blend * ModuleAlpha) : ColorRGBA(0.14f, 0.14f, 0.14f, 0.72f * Blend * ModuleAlpha);
				CUIRect BtnRect(BtnX, BtnY, BtnSize, BtnSize);
				BtnRect.Draw(BtnColor, IGraphics::CORNER_ALL, maximum(2.0f, BtnSize * 0.24f));

				CUIRect IconRect;
				BtnRect.Margin(0.5f, &IconRect);
				const float UiScale = Ui()->Screen()->h / Height;
				Ui()->MapScreen();
				CUIRect UiIconRect = {IconRect.x * UiScale, IconRect.y * UiScale, IconRect.w * UiScale, IconRect.h * UiScale};
				TextRender()->SetFontPreset(EFontPreset::ICON_FONT);
				TextRender()->SetRenderFlags(ETextRenderFlags::TEXT_RENDER_FLAG_ONLY_ADVANCE_WIDTH |
							     ETextRenderFlags::TEXT_RENDER_FLAG_NO_X_BEARING |
							     ETextRenderFlags::TEXT_RENDER_FLAG_NO_Y_BEARING |
							     ETextRenderFlags::TEXT_RENDER_FLAG_NO_PIXEL_ALIGNMENT |
							     ETextRenderFlags::TEXT_RENDER_FLAG_NO_OVERSIZE);
				TextRender()->TextColor(0.92f, 0.92f, 0.92f, Blend * ModuleAlpha);
				Ui()->DoLabel(&UiIconRect, FontIcon::REPLY, UiIconRect.h * CUi::ms_FontmodHeight, TEXTALIGN_MC);
				TextRender()->SetRenderFlags(0);
				TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
				TextRender()->TextColor(TextRender()->DefaultTextColor());
				Graphics()->MapScreenToSize(Width, Height);
			}
		}
#endif
	}

	// bestclient
	CChatScroll::EndActions(*this, ActionFrame, ModuleAlpha);

	if(m_Mode != MODE_NONE && Ui()->IsPopupOpen(&m_TranslateSettingsPopupId))
	{
		Ui()->MapScreen();
		Ui()->RenderPopupMenus();
		Graphics()->MapScreenToSize(Width, Height);
	}

	if(m_Mode != MODE_NONE)
	{
		RenderUClientChatChrome(x, y, ScaledFontSize, Width, Height);
		const vec2 WindowSize(std::max(1.0f, (float)Graphics()->WindowWidth()), std::max(1.0f, (float)Graphics()->WindowHeight()));
		const vec2 UiToChatScale(Width / Ui()->Screen()->w, Height / Ui()->Screen()->h);
		const vec2 UiMousePos = Ui()->UpdatedMousePos() * vec2(Ui()->Screen()->w, Ui()->Screen()->h) / WindowSize;
		RenderTools()->RenderCursor(UiMousePos * UiToChatScale, 12.0f);
	}
	// bestclient
}

// bestclient
CUIRect CChat::GetHudRect(float HudWidth, float HudHeight, bool ForcePreview) const
{
	if(!ForcePreview && !HudLayout::IsEnabled(HudLayout::MODULE_CHAT))
		return {0.0f, 0.0f, 0.0f, 0.0f};

	const auto Layout = HudLayout::Get(HudLayout::MODULE_CHAT, HudWidth, HudHeight);
	const float Scale = std::clamp(Layout.m_Scale / 100.0f, 0.25f, 3.0f);
	const bool IsScoreBoardOpen = GameClient()->m_Scoreboard.IsShown() && (Graphics()->ScreenAspect() > 1.7f);
	const bool ShowLargeArea = ForcePreview || m_Show || (m_Mode != MODE_NONE && g_Config.m_ClShowChat == 1) || g_Config.m_ClShowChat == 2;
	const float VisibleHeight = IsScoreBoardOpen ? 93.0f * Scale : (ShowLargeArea ? 223.0f * Scale : 73.0f * Scale);
	float ExtraTop = 0.0f;
	float ExtraBottom = 0.0f;
	float VisibleWidth = ChatWidth();

	if(ForcePreview || m_Mode != MODE_NONE)
	{
		const float ScaledFontSize = FontSize() * (8.0f / 6.0f);
		// bestclient
		const float TranslateButtonWidth = std::max(24.0f, ScaledFontSize * 1.75f) + 4.0f;
		VisibleWidth = std::max(VisibleWidth, std::max(ChatWidth() - 190.0f * Scale, 190.0f * Scale) + TranslateButtonWidth);
		ExtraTop = ScaledFontSize;
		ExtraBottom = std::max(2.25f * ScaledFontSize, std::max(ScaledFontSize + 4.0f, 16.0f));
		// bestclient
	}

	CUIRect Rect = {Layout.m_X, Layout.m_Y - VisibleHeight - ExtraTop, VisibleWidth, VisibleHeight + ExtraTop + ExtraBottom};
	Rect.x = std::clamp(Rect.x, 0.0f, std::max(0.0f, HudWidth - Rect.w));
	Rect.y = std::clamp(Rect.y, 0.0f, std::max(0.0f, HudHeight - Rect.h));
	return Rect;
}
// bestclient

void CChat::EnsureCoherentFontSize() const
{
	// Adjust font size based on width
	if(g_Config.m_ClChatWidth / (float)g_Config.m_ClChatFontSize >= CHAT_FONTSIZE_WIDTH_RATIO)
		return;

	// We want to keep a ration between font size and font width so that we don't have a weird rendering
	g_Config.m_ClChatFontSize = g_Config.m_ClChatWidth / CHAT_FONTSIZE_WIDTH_RATIO;
}

void CChat::EnsureCoherentWidth() const
{
	// Adjust width based on font size
	if(g_Config.m_ClChatWidth / (float)g_Config.m_ClChatFontSize >= CHAT_FONTSIZE_WIDTH_RATIO)
		return;

	// We want to keep a ration between font size and font width so that we don't have a weird rendering
	g_Config.m_ClChatWidth = CHAT_FONTSIZE_WIDTH_RATIO * g_Config.m_ClChatFontSize;
}

// ----- send functions -----

void CChat::SendChat(int Team, const char *pLine)
{
	// don't send empty messages
	if(*str_utf8_skip_whitespaces(pLine) == '\0')
		return;

	// bestclient
	MaybeOfferAutoLoginFromChat(pLine);
	if(GameClient()->m_FastPractice.ConsumePracticeChatCommand(Team, pLine))
		return;
	if(GameClient()->m_UClient.ChatDoSkin(pLine))
		return;
	if(GameClient()->m_VoiceChat.TryHandleChatCommand(pLine))
		return;
	// bestclient

	m_LastChatSend = time();

	if(GameClient()->Client()->IsSixup())
	{
		protocol7::CNetMsg_Cl_Say Msg7;
		Msg7.m_Mode = Team == 1 ? protocol7::CHAT_TEAM : protocol7::CHAT_ALL;
		Msg7.m_Target = -1;
		Msg7.m_pMessage = pLine;
		Client()->SendPackMsgActive(&Msg7, MSGFLAG_VITAL, true);
		return;
	}

	// send chat message
	CNetMsg_Cl_Say Msg;
	Msg.m_Team = Team;
	Msg.m_pMessage = pLine;
	Client()->SendPackMsgActive(&Msg, MSGFLAG_VITAL);
}

void CChat::SendChatQueued(const char *pLine)
{
	if(!pLine || str_length(pLine) < 1)
		return;

	// bestclient
	char aConvertedLine[MAX_CHAT_LENGTH];
	if(CChatQoL::TryConvertWrongLayoutSlashCommand(*this, pLine, aConvertedLine, sizeof(aConvertedLine)))
		pLine = aConvertedLine;
	if(m_Mode == MODE_UCLIENT)
	{
		if(!g_Config.m_UcChat)
			return;
		AddHistoryEntry(TEAM_UCLIENT, pLine);
		const char *pPayload = pLine;
		char aPayload[MAX_CHAT_LENGTH];
		if(TryEncodePendingReply(pLine, aPayload, sizeof(aPayload)))
			pPayload = aPayload;
		if(GameClient()->m_Translate.ChatDoTranslateOutgoing(TEAM_UCLIENT, pPayload))
			return;
		GameClient()->m_ClientIndicator.SendUClientChat(pPayload);
		return;
	}

	const char *pPayload = pLine;
	char aReplyPayload[MAX_CHAT_LENGTH];
	if(TryEncodePendingReply(pLine, aReplyPayload, sizeof(aReplyPayload)))
		pPayload = aReplyPayload;
	SendTranslatedChatQueued(m_Mode == MODE_ALL ? 0 : 1, pPayload);
	// bestclient
}

// bestclient
void CChat::SendTranslatedChatQueued(int Team, const char *pLine)
{
	if(!pLine || *str_utf8_skip_whitespaces(pLine) == '\0')
		return;

	if(Team == TEAM_UCLIENT)
	{
		if(g_Config.m_UcChat)
			GameClient()->m_ClientIndicator.SendUClientChat(pLine);
		return;
	}

	const bool LocalPractice = GameClient()->m_FastPractice.ConsumePracticeChatCommand(Team, pLine);
	bool AddEntry = LocalPractice;
	if(!LocalPractice && m_LastChatSend + time_freq() < time())
	{
		SendChat(Team, pLine);
		AddEntry = true;
	}
	else if(!LocalPractice && m_PendingChatCounter < 3)
	{
		++m_PendingChatCounter;
		AddEntry = true;
	}

	if(AddEntry)
	{
		const int Length = str_length(pLine);
		CHistoryEntry *pEntry = m_History.Allocate(sizeof(CHistoryEntry) + Length);
		pEntry->m_Team = Team;
		pEntry->m_LocalPractice = LocalPractice;
		str_copy(pEntry->m_aText, pLine, Length + 1);
	}
}
// bestclient

void CChat::RenderUClientChatTargetDropDown(const CUIRect &Rect, CUi::SDropDownState &DropDownState, CScrollRegion &ScrollRegion)
{
	const auto &vRooms = GameClient()->m_UClientChatRooms.Rooms();
	std::vector<std::string> vLabels = {
		Localize("All UClient users"),
		Localize("Same server"),
	};
	vLabels.reserve(2 + vRooms.size());
	for(const auto &Room : vRooms)
	{
		char aLabel[96];
		str_format(aLabel, sizeof(aLabel), "%s (%d)", Room.m_aName, (int)Room.m_vMembers.size());
		vLabels.emplace_back(aLabel);
	}
	std::vector<const char *> vpLabels;
	vpLabels.reserve(vLabels.size());
	for(const std::string &Label : vLabels)
		vpLabels.push_back(Label.c_str());

	int CurrentSelection = 0;
	if(g_Config.m_UcChatSendRoom[0])
	{
		for(size_t i = 0; i < vRooms.size(); ++i)
			if(!str_comp(g_Config.m_UcChatSendRoom, vRooms[i].m_aId))
				CurrentSelection = 2 + (int)i;
	}
	else if(g_Config.m_UcChatSendSameServerOnly)
		CurrentSelection = 1;
	DropDownState.m_SelectionPopupContext.m_pScrollRegion = &ScrollRegion;
	CUIRect DropDownRect = Rect;
	const int NewSelection = Ui()->DoDropDown(&DropDownRect, CurrentSelection, vpLabels.data(), (int)vpLabels.size(), DropDownState);
	if(NewSelection != CurrentSelection)
	{
		if(NewSelection >= 2 && NewSelection < 2 + (int)vRooms.size())
			GameClient()->m_UClientChatRooms.SelectSendRoom(vRooms[NewSelection - 2].m_aId);
		else
		{
			GameClient()->m_UClientChatRooms.SelectSendRoom("");
			g_Config.m_UcChatSendSameServerOnly = NewSelection == 1;
			ConfigManager()->Save();
		}
	}
}


void CChat::ClearStashedUcReplySendScopePrompt()
{
	m_UcReplySendScopePromptPending = false;
	m_UcReplySendScopePromptClientId = -1;
	m_UcReplySendScopePromptSourceLineIndex = -1;
	m_aUcReplySendScopePromptName[0] = '\0';
	m_aUcReplySendScopePromptPreview[0] = '\0';
}


void CChat::ApplyStashedUcReplyAfterSendScopePrompt()
{
	if(!m_UcReplySendScopePromptPending)
		return;

	const int ClientId = m_UcReplySendScopePromptClientId;
	const int SourceLineIndex = m_UcReplySendScopePromptSourceLineIndex;
	char aName[sizeof(m_aUcReplySendScopePromptName)];
	char aPreview[sizeof(m_aUcReplySendScopePromptPreview)];
	str_copy(aName, m_aUcReplySendScopePromptName, sizeof(aName));
	str_copy(aPreview, m_aUcReplySendScopePromptPreview, sizeof(aPreview));
	ClearStashedUcReplySendScopePrompt();

	SetPendingReply(ClientId, aName, SourceLineIndex, aPreview);
	if(g_Config.m_UcChat)
		m_Mode = MODE_UCLIENT;
	m_Input.Activate(EInputPriority::CHAT);
}


void DrawRoundedMediaPreview(IGraphics *pGraphics, const IGraphics::CTextureHandle &Texture, float X, float Y, float W, float H, float Rounding, float Alpha)
{
	if(!Texture.IsValid() || W <= 0.0f || H <= 0.0f)
		return;

	const float ClampedRounding = minimum(Rounding, minimum(W, H) / 2.0f);
	pGraphics->WrapClamp();
	pGraphics->TextureSet(Texture);
	pGraphics->QuadsBegin();
	pGraphics->SetColor(1.0f, 1.0f, 1.0f, Alpha);

	auto DrawQuad = [&](float QuadX, float QuadY, float QuadW, float QuadH) {
		if(QuadW <= 0.0f || QuadH <= 0.0f)
			return;

		QuadsSetSubsetRelative(pGraphics, QuadX, QuadY, QuadW, QuadH, X, Y, W, H);
		const IGraphics::CQuadItem QuadItem(QuadX, QuadY, QuadW, QuadH);
		pGraphics->QuadsDrawTL(&QuadItem, 1);
	};

	if(ClampedRounding <= 0.0f)
	{
		DrawQuad(X, Y, W, H);
	}
	else
	{
		constexpr int NumSegments = 8;
		const float SegmentAngle = pi / 2.0f / NumSegments;
		for(int i = 0; i < NumSegments; i += 2)
		{
			const float A1 = i * SegmentAngle;
			const float A2 = (i + 1) * SegmentAngle;
			const float A3 = (i + 2) * SegmentAngle;
			const float CosA1 = std::cos(A1);
			const float CosA2 = std::cos(A2);
			const float CosA3 = std::cos(A3);
			const float SinA1 = std::sin(A1);
			const float SinA2 = std::sin(A2);
			const float SinA3 = std::sin(A3);

			const IGraphics::CFreeformItem TopLeft(
				X + ClampedRounding, Y + ClampedRounding,
				X + (1.0f - CosA1) * ClampedRounding, Y + (1.0f - SinA1) * ClampedRounding,
				X + (1.0f - CosA3) * ClampedRounding, Y + (1.0f - SinA3) * ClampedRounding,
				X + (1.0f - CosA2) * ClampedRounding, Y + (1.0f - SinA2) * ClampedRounding);
			QuadsSetSubsetFreeRelative(pGraphics,
				TopLeft.m_X0, TopLeft.m_Y0, TopLeft.m_X1, TopLeft.m_Y1, TopLeft.m_X2, TopLeft.m_Y2, TopLeft.m_X3, TopLeft.m_Y3,
				X, Y, W, H);
			pGraphics->QuadsDrawFreeform(&TopLeft, 1);

			const IGraphics::CFreeformItem TopRight(
				X + W - ClampedRounding, Y + ClampedRounding,
				X + W - ClampedRounding + CosA1 * ClampedRounding, Y + (1.0f - SinA1) * ClampedRounding,
				X + W - ClampedRounding + CosA3 * ClampedRounding, Y + (1.0f - SinA3) * ClampedRounding,
				X + W - ClampedRounding + CosA2 * ClampedRounding, Y + (1.0f - SinA2) * ClampedRounding);
			QuadsSetSubsetFreeRelative(pGraphics,
				TopRight.m_X0, TopRight.m_Y0, TopRight.m_X1, TopRight.m_Y1, TopRight.m_X2, TopRight.m_Y2, TopRight.m_X3, TopRight.m_Y3,
				X, Y, W, H);
			pGraphics->QuadsDrawFreeform(&TopRight, 1);

			const IGraphics::CFreeformItem BottomLeft(
				X + ClampedRounding, Y + H - ClampedRounding,
				X + (1.0f - CosA1) * ClampedRounding, Y + H - ClampedRounding + SinA1 * ClampedRounding,
				X + (1.0f - CosA3) * ClampedRounding, Y + H - ClampedRounding + SinA3 * ClampedRounding,
				X + (1.0f - CosA2) * ClampedRounding, Y + H - ClampedRounding + SinA2 * ClampedRounding);
			QuadsSetSubsetFreeRelative(pGraphics,
				BottomLeft.m_X0, BottomLeft.m_Y0, BottomLeft.m_X1, BottomLeft.m_Y1, BottomLeft.m_X2, BottomLeft.m_Y2, BottomLeft.m_X3, BottomLeft.m_Y3,
				X, Y, W, H);
			pGraphics->QuadsDrawFreeform(&BottomLeft, 1);

			const IGraphics::CFreeformItem BottomRight(
				X + W - ClampedRounding, Y + H - ClampedRounding,
				X + W - ClampedRounding + CosA1 * ClampedRounding, Y + H - ClampedRounding + SinA1 * ClampedRounding,
				X + W - ClampedRounding + CosA3 * ClampedRounding, Y + H - ClampedRounding + SinA3 * ClampedRounding,
				X + W - ClampedRounding + CosA2 * ClampedRounding, Y + H - ClampedRounding + SinA2 * ClampedRounding);
			QuadsSetSubsetFreeRelative(pGraphics,
				BottomRight.m_X0, BottomRight.m_Y0, BottomRight.m_X1, BottomRight.m_Y1, BottomRight.m_X2, BottomRight.m_Y2, BottomRight.m_X3, BottomRight.m_Y3,
				X, Y, W, H);
			pGraphics->QuadsDrawFreeform(&BottomRight, 1);
		}

		DrawQuad(X + ClampedRounding, Y + ClampedRounding, W - ClampedRounding * 2.0f, H - ClampedRounding * 2.0f);
		DrawQuad(X + ClampedRounding, Y, W - ClampedRounding * 2.0f, ClampedRounding);
		DrawQuad(X + ClampedRounding, Y + H - ClampedRounding, W - ClampedRounding * 2.0f, ClampedRounding);
		DrawQuad(X, Y + ClampedRounding, ClampedRounding, H - ClampedRounding * 2.0f);
		DrawQuad(X + W - ClampedRounding, Y + ClampedRounding, ClampedRounding, H - ClampedRounding * 2.0f);
	}

	pGraphics->QuadsEnd();
	pGraphics->WrapNormal();
	pGraphics->TextureClear();
}


void CChat::AddHistoryEntry(int Team, const char *pLine)
{
	if(!pLine || str_length(pLine) < 1)
		return;

	const int Length = str_length(pLine);
	CHistoryEntry *pEntry = m_History.Allocate(sizeof(CHistoryEntry) + Length);
	pEntry->m_Team = Team;
	str_copy(pEntry->m_aText, pLine, Length + 1);
}


void CChat::SendChatPayloadQueued(int Team, const char *pLine)
{
	if(!pLine || str_length(pLine) < 1)
		return;

	if(m_LastChatSend + time_freq() < time())
	{
		SendChat(Team, pLine);
	}
	else if(m_vPendingChatQueue.size() < 3)
	{
		CPendingChatEntry Entry;
		Entry.m_Team = Team;
		str_copy(Entry.m_aText, pLine, sizeof(Entry.m_aText));
		m_vPendingChatQueue.emplace_back(Entry);
	}
}


const char *CChat::FilterText(const char *pMessage, int ClientId, bool IsChat)
{
	(void)ClientId;
	(void)IsChat;
	return pMessage;
}

bool CChat::ShouldShowFriendMarker(const CLine &Line) const
{
	return Line.m_Friend && g_Config.m_ClMessageFriend;
}

void CChat::ApplyUClientIncomingLine(CLine &CurrentLine, int ClientId, int Team, const char *pLine)
{
	CurrentLine.m_UClient = Team == TEAM_UCLIENT;
	CurrentLine.m_Whisper = Team >= 2 && Team != TEAM_UCLIENT;
	if(Team == TEAM_UCLIENT)
	{
		str_copy(CurrentLine.m_aUClientRoomName, m_aPendingUClientRoomName, sizeof(CurrentLine.m_aUClientRoomName));
		str_copy(CurrentLine.m_aUClientRoomId, m_aPendingUClientRoomId, sizeof(CurrentLine.m_aUClientRoomId));
		CurrentLine.m_UClientSeq = ++m_UcSeqCounter;
		if(ClientId == CLIENT_MSG && m_aPendingUClientName[0] != '\0')
			str_copy(CurrentLine.m_aName, m_aPendingUClientName, sizeof(CurrentLine.m_aName));
	}

	CUClientChatReply::SReplyMeta Meta;
	char aDisplay[MAX_CHAT_LENGTH];
	if(CUClientChatReply::IsReplyFeatureEnabled() && CUClientChatReply::TryParseReply(pLine, Meta, aDisplay, sizeof(aDisplay)))
	{
		CurrentLine.m_HasReply = true;
		CurrentLine.m_ReplyToClientId = Meta.m_ReplyToClientId;
		CurrentLine.m_ReplyMessageIndex = Meta.m_ReplyMessageIndex;
		str_copy(CurrentLine.m_aReplyToName, Meta.m_aReplyToName, sizeof(CurrentLine.m_aReplyToName));
		str_copy(CurrentLine.m_aReplyPreview, Meta.m_aReplyPreview, sizeof(CurrentLine.m_aReplyPreview));
		str_copy(CurrentLine.m_aDisplayText, aDisplay, sizeof(CurrentLine.m_aDisplayText));
		if(CurrentLine.m_ReplyMessageIndex > 0)
			TryResolveReplyQuoteByIndex(m_CurrentLine, CurrentLine.m_aReplyToName, CurrentLine.m_ReplyMessageIndex, CurrentLine.m_aReplyQuoteText, sizeof(CurrentLine.m_aReplyQuoteText), CurrentLine.m_ReplyToClientId);
		else
			TryResolveReplyQuoteText(CurrentLine.m_ReplyToClientId, CurrentLine.m_aReplyToName, CurrentLine.m_aReplyPreview, CurrentLine.m_aReplyQuoteText, sizeof(CurrentLine.m_aReplyQuoteText), m_CurrentLine);
	}
	else
	{
		CurrentLine.m_aDisplayText[0] = '\0';
	}

	ApplySettingsLinkToLine(CurrentLine, CurrentLine.m_aDisplayText[0] != '\0' ? CurrentLine.m_aDisplayText : CurrentLine.m_aText);

	char aMapUrl[512];
	char aMapName[128];
	if(ExtractMapUrlFromText(CurrentLine.m_aText, aMapUrl, sizeof(aMapUrl), aMapName, sizeof(aMapName)))
		SetMapAttachment(CurrentLine, aMapUrl, aMapName);

	CAutomation::SChatEvent Event;
	if(Team == TEAM_UCLIENT)
		Event.m_Channel = CAutomation::EChatChannel::UCLIENT;
	else if(Team == 1)
		Event.m_Channel = CAutomation::EChatChannel::TEAM;
	else
		Event.m_Channel = CAutomation::EChatChannel::ALL;
	Event.m_ClientId = ClientId;
	Event.m_Name = CurrentLine.m_aName;
	Event.m_Text = CurrentLine.m_aText;
	if(Team == TEAM_UCLIENT)
	{
		Event.m_UClientRoomId = CurrentLine.m_aUClientRoomId;
		Event.m_UClientRoomName = CurrentLine.m_aUClientRoomName;
	}
	GameClient()->m_Automation.OnChatReceived(Event);
}

float CChat::UClientLineExtraHeight(const CLine &Line, float FontSize, float AvailWidth) const
{
	float Extra = 0.0f;
	if(Line.m_HasReply && Line.m_aReplyQuoteText[0] != '\0')
		Extra += FontSize + 2.0f;
	if(Line.m_HasSettingsLink)
		Extra += MeasureSettingsLinkHeight(Line, FontSize, AvailWidth);
	if(!Line.m_vReactions.empty())
		Extra += LayoutReactionRow(Line, FontSize, AvailWidth, 0.0f, 0.0f, nullptr);
	if(HasMapAttachment(Line))
		Extra += FontSize * 2.4f;
	return Extra;
}

void CChat::ApplyUClientLineHeights(int OffsetType, float FontSize, float AvailWidth)
{
	for(int i = 0; i < MAX_LINES; ++i)
	{
		CLine &Line = m_aLines[i];
		if(!Line.m_Initialized || Line.m_aYOffset[OffsetType] < 0.0f)
			continue;
		if(Line.m_aUClientHeightApplied[OffsetType])
			continue;
		Line.m_aYOffset[OffsetType] += UClientLineExtraHeight(Line, FontSize, AvailWidth);
		Line.m_aUClientHeightApplied[OffsetType] = true;
	}
}

void CChat::RenderUClientLineExtras(CLine &Line, float X, float LineY, float LineH, float FontSize, float Blend)
{
	float Y = LineY + LineH - UClientLineExtraHeight(Line, FontSize, ChatWidth());
	if(Line.m_HasReply && Line.m_aReplyQuoteText[0] != '\0')
	{
		char aQuote[MAX_CHAT_LENGTH + 32];
		str_format(aQuote, sizeof(aQuote), "%s: %s", Line.m_aReplyToName, Line.m_aReplyQuoteText);
		TextRender()->TextColor(color_cast<ColorRGBA>(ColorHSLA(g_Config.m_UcChatReplyQuoteColor)).WithMultipliedAlpha(Blend));
		TextRender()->Text(X + 4.0f, Y, FontSize * 0.85f, aQuote, ChatWidth() - 8.0f);
		TextRender()->TextColor(TextRender()->DefaultTextColor());
		Line.m_ReplyQuoteRect = {X, Y, ChatWidth(), FontSize + 2.0f};
		Line.m_ReplyQuoteRectValid = true;
		Y += FontSize + 2.0f;
	}
	if(Line.m_HasSettingsLink)
	{
		const float CardH = MeasureSettingsLinkHeight(Line, FontSize, ChatWidth());
		RenderSettingsLinkBubble(Line, X, Y, ChatWidth(), FontSize, Blend);
		Y += CardH;
	}
	if(HasMapAttachment(Line))
	{
		char aMap[192];
		str_format(aMap, sizeof(aMap), "Map: %s", Line.m_aMapFileName[0] ? Line.m_aMapFileName : Line.m_aMapUrl);
		TextRender()->Text(X + 4.0f, Y, FontSize * 0.85f, aMap, ChatWidth() - 8.0f);
		Line.m_MapCardRect = {X, Y, ChatWidth(), FontSize * 2.4f};
		Line.m_MapCardRectValid = true;
		const float BtnW = FontSize * 4.2f;
		const float BtnH = FontSize * 1.15f;
		Line.m_MapDownloadBtnRect = {X + ChatWidth() - BtnW - 4.0f, Y + FontSize * 1.05f, BtnW, BtnH};
		Line.m_MapDownloadBtnRectValid = m_Mode != MODE_NONE;
		if(Line.m_MapDownloadBtnRectValid)
		{
			CUIRect BtnRect(Line.m_MapDownloadBtnRect.m_X, Line.m_MapDownloadBtnRect.m_Y, Line.m_MapDownloadBtnRect.m_W, Line.m_MapDownloadBtnRect.m_H);
			BtnRect.Draw(ColorRGBA(0.16f, 0.16f, 0.16f, 0.82f * Blend), IGraphics::CORNER_ALL, 3.0f);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, Blend);
			TextRender()->Text(BtnRect.x, BtnRect.y + 1.0f, FontSize * 0.75f, Localize("Download"), BtnRect.w);
			TextRender()->TextColor(TextRender()->DefaultTextColor());
		}
		Y += FontSize * 2.4f;
	}
	if(!Line.m_vReactions.empty())
	{
		LayoutReactionRow(Line, FontSize, ChatWidth(), X, Y, &Line.m_vReactionRects);
		Line.m_ReactionRectsValid = true;
	}
	else
	{
		Line.m_vReactionRects.clear();
		Line.m_ReactionRectsValid = false;
	}
}

void CChat::RenderUClientChatChrome(float x, float y, float ScaledFontSize, float Width, float Height)
{
	if(m_Mode == MODE_NONE)
		return;
	if(m_PendingReplyActive)
		RenderReplyBanner(x, y, ScaledFontSize);
	if(GameClient()->m_Automation.IsAskInputActive())
		RenderAutomationAskBanner(x, y - ReplyBannerHeight(ScaledFontSize), ScaledFontSize, ChatWidth());

	const float Button = ScaledFontSize * 1.6f;
	CUIRect GiphyRect = {x + ChatWidth() - Button * 2.2f, y - Button - 2.0f, Button, Button};
	RenderGiphyButton(GiphyRect);
	CUIRect RoomRect = {x + ChatWidth() - Button, y - Button - 2.0f, Button, Button};
	if(m_Mode == MODE_UCLIENT)
		RenderRoomSelectButton(RoomRect);

	UpdateGiphySearch();
	UpdateGiphyPreviewCache();
	UpdateMapSizeRequests();
	UpdateMapSave();
	m_UcChatPaste.OnUpdate(this);
	(void)Width;
	(void)Height;
}

bool CChat::HandleUClientChatInput(const IInput::CEvent &Event)
{
	if(m_UcChatPaste.OnInput(this, Event))
		return true;
	if(m_Mode != MODE_NONE && m_UcChatPaste.IsPasteWarningPending() && GameClient()->m_Menus.IsActive())
		return false;

	if((Event.m_Flags & IInput::FLAG_PRESS) && Event.m_Key == KEY_MOUSE_1)
	{
		const vec2 MousePos = ChatMousePos();
#if UCLIENT_HAS_BESTCLIENT
		if(!m_HoveredLink.empty())
		{
			GameClient()->m_Menus.PopupConfirmOpenLink(
				Localize("Open link"),
				Localize("Are you sure you want to open this link?"),
				Localize("Yes"),
				Localize("Cancel"),
				m_HoveredLink.c_str(),
				true);
			return true;
		}
		if(m_HoveredReplyLineIndex >= 0 && m_HoveredReplyLineIndex < MAX_LINES)
		{
			CLine &Line = m_aLines[m_HoveredReplyLineIndex];
			if(Line.m_ReplyButtonRectValid)
			{
				const SRenderRect &Rect = Line.m_ReplyButtonRect;
				if(MousePos.x >= Rect.m_X && MousePos.x <= Rect.m_X + Rect.m_W &&
					MousePos.y >= Rect.m_Y && MousePos.y <= Rect.m_Y + Rect.m_H)
				{
					const char *pReplyName = Line.m_aName;
					if(Line.m_UClient && g_Config.m_UcChat)
					{
						if(Line.m_aUClientRoomId[0])
							GameClient()->m_UClientChatRooms.SelectSendRoom(Line.m_aUClientRoomId);
						else
						{
							GameClient()->m_UClientChatRooms.SelectSendRoom("");
							g_Config.m_UcChatSendSameServerOnly = Line.m_UClientScope == UClientPresence::CHAT_SCOPE_SAME_SERVER;
							ConfigManager()->Save();
						}
					}
					if(Line.m_UClient && g_Config.m_UcChat && !g_Config.m_UcChatSendRoom[0] &&
						g_Config.m_UcChatSendSameServerOnly && !Line.m_UClientFromCurrentServer)
					{
						StashUcReplySendScopePrompt(Line.m_ClientId, pReplyName, m_HoveredReplyLineIndex, GetLineDisplayText(Line));
						GameClient()->m_Menus.OfferDisableUcChatSendSameServerForReply();
						return true;
					}
					SetPendingReply(Line.m_ClientId, pReplyName, m_HoveredReplyLineIndex, GetLineDisplayText(Line));
					const int ReplyMode = (Line.m_UClient && g_Config.m_UcChat) ? MODE_UCLIENT : (Line.m_Team ? MODE_TEAM : MODE_ALL);
					if(m_Mode == MODE_NONE)
						EnableMode(ReplyMode == MODE_UCLIENT ? TEAM_UCLIENT : (ReplyMode == MODE_TEAM ? 1 : 0));
					else
						m_Mode = ReplyMode;
					return true;
				}
			}
		}
#endif
		for(int i = 0; i < MAX_LINES; ++i)
		{
			CLine &Line = m_aLines[i];
			if(!Line.m_Initialized)
				continue;
			if(TryHandleSettingsLinkClick(Line, MousePos, FontSize()))
				return true;
			if(Line.m_HasServerJoinLink && Line.m_aServerJoinAddress[0] != '\0' && Line.m_LineRectValid)
			{
				const SRenderRect &R = Line.m_LineRect;
				if(MousePos.x >= R.m_X && MousePos.x <= R.m_X + R.m_W &&
					MousePos.y >= R.m_Y && MousePos.y <= R.m_Y + R.m_H)
				{
					GameClient()->m_Menus.RequestUClientServerJoin(Line.m_aServerJoinAddress, Line.m_aServerJoinServerName);
					return true;
				}
			}
			if(Line.m_ReactionRectsValid)
			{
				for(size_t ReactionIndex = 0; ReactionIndex < Line.m_vReactionRects.size() && ReactionIndex < Line.m_vReactions.size(); ++ReactionIndex)
				{
					const SRenderRect &R = Line.m_vReactionRects[ReactionIndex];
					if(MousePos.x >= R.m_X && MousePos.x <= R.m_X + R.m_W &&
						MousePos.y >= R.m_Y && MousePos.y <= R.m_Y + R.m_H)
					{
						ToggleLocalReaction(i, Line.m_vReactions[ReactionIndex].m_aEmoji);
						return true;
					}
				}
			}
			if(Line.m_MapDownloadBtnRectValid)
			{
				const SRenderRect &R = Line.m_MapDownloadBtnRect;
				if(MousePos.x >= R.m_X && MousePos.x <= R.m_X + R.m_W &&
					MousePos.y >= R.m_Y && MousePos.y <= R.m_Y + R.m_H)
				{
					m_MapDownloadBtnPressLine = i;
					return true;
				}
			}
		}
		if(m_ReplyCancelButtonRectValid)
		{
			const SRenderRect &R = m_ReplyCancelButtonRect;
			if(MousePos.x >= R.m_X && MousePos.x <= R.m_X + R.m_W && MousePos.y >= R.m_Y && MousePos.y <= R.m_Y + R.m_H)
			{
				ClearPendingReply();
				return true;
			}
		}
	}
	if((Event.m_Flags & IInput::FLAG_RELEASE) && Event.m_Key == KEY_MOUSE_1 && m_MapDownloadBtnPressLine >= 0)
	{
		const int PressLine = m_MapDownloadBtnPressLine;
		m_MapDownloadBtnPressLine = -1;
		if(PressLine < MAX_LINES)
		{
			const CLine &Line = m_aLines[PressLine];
			const vec2 MousePos = ChatMousePos();
			if(Line.m_MapDownloadBtnRectValid)
			{
				const SRenderRect &R = Line.m_MapDownloadBtnRect;
				if(MousePos.x >= R.m_X && MousePos.x <= R.m_X + R.m_W &&
					MousePos.y >= R.m_Y && MousePos.y <= R.m_Y + R.m_H)
				{
					OpenMapContextMenu(PressLine);
					return true;
				}
			}
		}
	}
#if UCLIENT_HAS_BESTCLIENT
	if(m_Mode != MODE_NONE && (Event.m_Flags & IInput::FLAG_PRESS) && Event.m_Key == KEY_MOUSE_2)
	{
		const vec2 MousePos = ChatMousePos();
		for(int i = 0; i < MAX_LINES; ++i)
		{
			CLine &Line = m_aLines[i];
			if(!Line.m_Initialized || !Line.m_LineRectValid || !CanReactToLine(Line))
				continue;
			const SRenderRect &R = Line.m_LineRect;
			if(MousePos.x >= R.m_X && MousePos.x <= R.m_X + R.m_W &&
				MousePos.y >= R.m_Y && MousePos.y <= R.m_Y + R.m_H)
			{
				const vec2 WindowSize(maximum(1.0f, (float)Graphics()->WindowWidth()), maximum(1.0f, (float)Graphics()->WindowHeight()));
				const vec2 UiPos = Ui()->UpdatedMousePos() * vec2(Ui()->Screen()->w, Ui()->Screen()->h) / WindowSize;
				OpenReactionPicker(i, UiPos.x, UiPos.y);
				return true;
			}
		}
	}
#endif
	return false;
}

static constexpr int CHAT_MEDIA_MAX_GIF_FRAMES = 360;
static constexpr int CHAT_MEDIA_MAX_DIMENSION = 960;
static constexpr int64_t CHAT_MEDIA_MAX_ANIMATED_MEMORY_BYTES = 64ll * 1024 * 1024;
static constexpr int CHAT_MEDIA_MAX_VIDEO_ANIMATION_MS = 15000;
static constexpr bool CHAT_MEDIA_ANIMATE_VIDEOS = true;

class CChat::CMediaDecodeJob : public IJob
{
	EMediaKind m_MediaKind;
	IGraphics *m_pGraphics;
	std::vector<unsigned char> m_vData;
	char m_aContextName[512];
	SMediaDecodedFrames m_DecodedFrames;
	bool m_FirstFrameOnly = false;
	bool m_Success = false;

protected:
	void Run() override
	{
		if(State() == IJob::STATE_ABORTED || m_vData.empty())
			return;

		auto DecodeSingleFrameFallback = [&]() -> bool {
			CImageInfo Image;
			if(!MediaDecoder::DecodeImageToRgba(m_pGraphics, m_vData.data(), m_vData.size(), m_aContextName, Image))
				return false;

			m_DecodedFrames.Free();
			m_DecodedFrames.m_Width = (int)Image.m_Width;
			m_DecodedFrames.m_Height = (int)Image.m_Height;
			m_DecodedFrames.m_Animated = false;
			m_DecodedFrames.m_AnimationStart = time_get();

			SMediaRawFrame Frame;
			Frame.m_DurationMs = 100;
			Frame.m_Image = std::move(Image);
			m_DecodedFrames.m_vFrames.push_back(std::move(Frame));
			return !m_DecodedFrames.m_vFrames.empty();
		};

		SMediaDecodeLimits Limits;
		Limits.m_MaxDimension = CHAT_MEDIA_MAX_DIMENSION;
		Limits.m_MaxFrames = CHAT_MEDIA_MAX_GIF_FRAMES;
		Limits.m_MaxTotalBytes = CHAT_MEDIA_MAX_ANIMATED_MEMORY_BYTES;
		Limits.m_MaxAnimationDurationMs = CHAT_MEDIA_MAX_VIDEO_ANIMATION_MS;

		switch(m_MediaKind)
		{
		case EMediaKind::PHOTO:
			m_Success = MediaDecoder::DecodeStaticImageCpu(m_pGraphics, m_vData.data(), m_vData.size(), m_aContextName, m_DecodedFrames, CHAT_MEDIA_MAX_DIMENSION);
			if(!m_Success)
				m_Success = DecodeSingleFrameFallback();
			break;
		case EMediaKind::ANIMATED:
			// Progressive path: FirstFrameOnly shows a poster ASAP, then a second job decodes the full animation.
			// Full path: animate within limits; long clips fall back via m_MaxAnimationDurationMs.
			Limits.m_DecodeAllFrames = !m_FirstFrameOnly;
			m_Success = MediaDecoder::DecodeImageWithFfmpegCpu(m_pGraphics, m_vData.data(), m_vData.size(), m_aContextName, m_DecodedFrames, Limits);
			if(!m_Success && !m_FirstFrameOnly)
			{
				// Fallback for problematic GIF/animated WEBP payloads: decode single preview frame.
				Limits.m_DecodeAllFrames = false;
				m_Success = MediaDecoder::DecodeImageWithFfmpegCpu(m_pGraphics, m_vData.data(), m_vData.size(), m_aContextName, m_DecodedFrames, Limits);
			}
			if(!m_Success)
				m_Success = DecodeSingleFrameFallback();
			break;
		case EMediaKind::VIDEO:
			Limits.m_DecodeAllFrames = !m_FirstFrameOnly && CHAT_MEDIA_ANIMATE_VIDEOS;
			m_Success = MediaDecoder::DecodeImageWithFfmpegCpu(m_pGraphics, m_vData.data(), m_vData.size(), m_aContextName, m_DecodedFrames, Limits);
			if(!m_Success && !m_FirstFrameOnly)
			{
				// Fallback for videos where full animation decode fails: keep a static poster frame.
				Limits.m_DecodeAllFrames = false;
				m_Success = MediaDecoder::DecodeImageWithFfmpegCpu(m_pGraphics, m_vData.data(), m_vData.size(), m_aContextName, m_DecodedFrames, Limits);
			}
			if(!m_Success)
				m_Success = DecodeSingleFrameFallback();
			break;
		case EMediaKind::UNKNOWN:
		default:
			m_Success = false;
			break;
		}

		if(State() == IJob::STATE_ABORTED)
		{
			m_Success = false;
			m_DecodedFrames.Free();
		}
	}

public:
	CMediaDecodeJob(IGraphics *pGraphics, EMediaKind MediaKind, const unsigned char *pData, size_t DataSize, const char *pContextName, bool FirstFrameOnly = false) :
		m_MediaKind(MediaKind),
		m_pGraphics(pGraphics),
		m_FirstFrameOnly(FirstFrameOnly)
	{
		Abortable(true);
		if(pData != nullptr && DataSize > 0)
			m_vData.assign(pData, pData + DataSize);
		str_copy(m_aContextName, pContextName ? pContextName : "", sizeof(m_aContextName));
	}

	~CMediaDecodeJob() override
	{
		m_DecodedFrames.Free();
	}

	bool Success() const { return m_Success; }
	bool FirstFrameOnly() const { return m_FirstFrameOnly; }
	SMediaDecodedFrames &DecodedFrames() { return m_DecodedFrames; }
};

CChat::EMediaKind CChat::MediaKindFromUrl(const char *pUrl)
{
	if(!pUrl)
		return EMediaKind::UNKNOWN;
	const std::string Ext = ExtractUrlExtensionLower(pUrl);
	if(MediaDecoder::IsLikelyVideoExtension(Ext))
		return EMediaKind::VIDEO;
	if(MediaDecoder::IsLikelyAnimatedImageExtension(Ext))
		return EMediaKind::ANIMATED;
	if(IsLikelyImageExtension(Ext))
		return EMediaKind::PHOTO;
	return EMediaKind::UNKNOWN;
}

static bool ChatLineNameMatches(const char *pLineName, const char *pName)
{
	if(!pName || pName[0] == '\0' || !pLineName || pLineName[0] == '\0')
		return false;
	char aLineName[64];
	str_copy(aLineName, pLineName, sizeof(aLineName));
	const int NameLen = str_length(aLineName);
	if(NameLen > 0 && aLineName[NameLen - 1] == ' ')
		aLineName[NameLen - 1] = '\0';
	return str_comp_nocase(aLineName, pName) == 0;
}

static bool TryParseChatLoginCode(const char *pLine, char *pCodeOut, int CodeOutSize)
{
	if(!pLine || !pCodeOut || CodeOutSize <= 0)
		return false;
	pCodeOut[0] = '\0';

	const char *pCursor = str_utf8_skip_whitespaces(pLine);
	const char *pAfterLogin = str_startswith_nocase(pCursor, "/login");
	if(!pAfterLogin)
		return false;
	if(*pAfterLogin != ' ' && *pAfterLogin != '\t')
		return false;
	pCursor = str_utf8_skip_whitespaces(pAfterLogin);
	if(*pCursor == '\0')
		return false;

	str_copy(pCodeOut, pCursor, CodeOutSize);
	int Len = str_length(pCodeOut);
	while(Len > 0 && (pCodeOut[Len - 1] == ' ' || pCodeOut[Len - 1] == '\t' || pCodeOut[Len - 1] == '\r' || pCodeOut[Len - 1] == '\n'))
	{
		pCodeOut[Len - 1] = '\0';
		--Len;
	}
	return pCodeOut[0] != '\0';
}

bool CChat::LineNeedsNameColon(const CLine &Line)
{
	return Line.m_aName[0] != '\0' && (Line.m_ClientId >= 0 || Line.m_UClient);
}

const char *CChat::LineNameSeparator(const CLine &Line)
{
	return Line.m_ServerAnnouncement ? "" : ": ";
}

bool CChat::UClientScopeNoteText(const CLine &Line, char *pBuf, size_t BufSize)
{
	if(!Line.m_UClient || Line.m_ServerAnnouncement)
		return false;
	if(Line.m_aUClientRoomName[0] || Line.m_UClientScope < 0)
		return false;

	if(Line.m_UClientScope == UClientPresence::CHAT_SCOPE_FRIENDS)
	{
		if(Line.m_UClientMine)
			str_copy(pBuf, Localize("This message is only visible to your friends."), BufSize);
		else
			str_format(pBuf, BufSize, Localize("This message is only visible to %s's friends."), Line.m_aName);
	}
	else if(Line.m_UClientScope == UClientPresence::CHAT_SCOPE_SAME_SERVER)
	{
		str_copy(pBuf, Localize("This message is only visible to UClient users on the same server."), BufSize);
	}
	else
	{
		str_copy(pBuf, Localize("This message is visible to all UClient users."), BufSize);
	}
	return true;
}

float CChat::ScopeNoteFontSize() const
{
	return maximum(3.5f, FontSize() * 0.55f);
}

bool CChat::LineNeedsTeePadding(const CLine &Line)
{
	if(g_Config.m_ClChatOld || Line.m_aName[0] == '\0')
		return false;
	return Line.m_ClientId >= 0 || (Line.m_UClient && Line.m_pManagedTeeRenderInfo != nullptr);
}

const char *CChat::GetLineDisplayText(const CLine &Line) const
{
	return Line.m_aDisplayText[0] != '\0' ? Line.m_aDisplayText : Line.m_aText;
}

const char *CChat::GetLineReplyQuoteText(const CLine &Line) const
{
	return Line.m_aReplyQuoteText;
}

int CChat::ComputeSenderRecentIndex(int SourceLineIndex, const char *pName, int ClientId) const
{
	if(SourceLineIndex < 0 || !pName || pName[0] == '\0')
		return 0;

	// When we know the sender's client id, count messages by client id so the
	// index survives display-name spoofing (multiple players with the same name).
	// The receiver counts the same way, keeping the index consistent.
	const bool UseClientId = ClientId >= 0 && ClientId < MAX_CLIENTS;

	int Count = 0;
	for(int Step = 0; Step < MAX_LINES; ++Step)
	{
		const int Index = (m_CurrentLine - Step + MAX_LINES) % MAX_LINES;
		const CLine &Candidate = m_aLines[Index];
		if(!Candidate.m_Initialized)
			break;
		if(UseClientId)
		{
			if(Candidate.m_ClientId != ClientId)
				continue;
		}
		else if(!ChatLineNameMatches(Candidate.m_aName, pName))
			continue;
		++Count;
		if(Index == SourceLineIndex)
			return Count;
	}
	return 0;
}

bool CChat::TryResolveReplyQuoteByIndex(int ReplyLineIndex, const char *pReplyToName, int MessageIndex, char *pOut, int OutSize, int ReplyToClientId) const
{
	if(!pOut || OutSize <= 0 || ReplyLineIndex < 0 || MessageIndex <= 0 || !pReplyToName || pReplyToName[0] == '\0')
		return false;
	pOut[0] = '\0';

	// Prefer matching by the sender's client id when it was transmitted, so the
	// quote resolves to the right player even if another player uses the same
	// display name. The sender computed MessageIndex on the same basis.
	const bool UseClientId = ReplyToClientId >= 0 && ReplyToClientId < MAX_CLIENTS;

	int Count = 0;
	for(int Step = 1; Step < MAX_LINES; ++Step)
	{
		const int Index = (ReplyLineIndex - Step + MAX_LINES) % MAX_LINES;
		const CLine &Candidate = m_aLines[Index];
		if(!Candidate.m_Initialized)
			continue;
		if(UseClientId)
		{
			if(Candidate.m_ClientId != ReplyToClientId)
				continue;
		}
		else if(!ChatLineNameMatches(Candidate.m_aName, pReplyToName))
			continue;
		++Count;
		if(Count == MessageIndex)
		{
			str_copy(pOut, GetLineDisplayText(Candidate), OutSize);
			return true;
		}
	}
	return false;
}

bool CChat::TryResolveReplyQuoteText(int ReplyClientId, const char *pReplyToName, const char *pWirePreview, char *pOut, int OutSize, int SkipLineIndex) const
{
	if(!pOut || OutSize <= 0 || !pWirePreview || pWirePreview[0] == '\0')
		return false;
	pOut[0] = '\0';

	for(int i = 0; i < MAX_LINES; ++i)
	{
		const int Index = (m_CurrentLine - i + MAX_LINES) % MAX_LINES;
		if(Index == SkipLineIndex)
			continue;
		const CLine &Candidate = m_aLines[Index];
		if(!Candidate.m_Initialized)
			continue;
		if(ReplyClientId >= 0 && Candidate.m_ClientId != ReplyClientId)
			continue;
		if(pReplyToName && pReplyToName[0] != '\0' && !ChatLineNameMatches(Candidate.m_aName, pReplyToName))
			continue;

		const char *pDisplay = GetLineDisplayText(Candidate);
		if(!CUClientChatReply::TextMatchesWirePreview(pWirePreview, pDisplay))
			continue;

		str_copy(pOut, pDisplay, OutSize);
		return true;
	}
	return false;
}

void CChat::SetPendingReply(int ClientId, const char *pName, int SourceLineIndex, const char *pQuoteText)
{
	// ClientId may be < 0 for remote UClient chat lines (CLIENT_MSG).
	if(SourceLineIndex < 0 || !pName || pName[0] == '\0')
		return;
	m_PendingReplyActive = true;
	m_PendingReplyClientId = ClientId;
	m_PendingReplySourceLineIndex = SourceLineIndex;
	str_copy(m_aPendingReplyName, pName, sizeof(m_aPendingReplyName));
	str_copy(m_aPendingReplyPreview, pQuoteText ? pQuoteText : "", sizeof(m_aPendingReplyPreview));
}

void CChat::ClearPendingReply()
{
	m_PendingReplyActive = false;
	m_PendingReplyClientId = -1;
	m_PendingReplySourceLineIndex = -1;
	m_aPendingReplyName[0] = '\0';
	m_aPendingReplyPreview[0] = '\0';
	m_ReplyCancelButtonRectValid = false;
}

bool CChat::TryEncodePendingReply(const char *pLine, char *pOut, int OutSize)
{
	if(!pOut || OutSize <= 0)
		return false;
	pOut[0] = '\0';
	if(!pLine || !m_PendingReplyActive || !CUClientChatReply::IsReplyFeatureEnabled())
		return false;

	const int ReplyIndex = ComputeSenderRecentIndex(m_PendingReplySourceLineIndex, m_aPendingReplyName, m_PendingReplyClientId);
	const bool Encoded = ReplyIndex > 0 && CUClientChatReply::EncodeReply(m_aPendingReplyName, ReplyIndex, pLine, pOut, OutSize, m_PendingReplyClientId);
	if(Encoded)
	{
		m_LastOutgoingReplyTime = time();
		str_copy(m_aLastOutgoingReplyWire, pOut, sizeof(m_aLastOutgoingReplyWire));
		m_LastOutgoingReplyToClientId = m_PendingReplyClientId;
		m_LastOutgoingReplyMessageIndex = ReplyIndex;
		str_copy(m_aLastOutgoingReplyToName, m_aPendingReplyName, sizeof(m_aLastOutgoingReplyToName));
		str_copy(m_aLastOutgoingReplyPreview, m_aPendingReplyPreview, sizeof(m_aLastOutgoingReplyPreview));
	}
	ClearPendingReply();
	return Encoded;
}

void CChat::StashUcReplySendScopePrompt(int ClientId, const char *pName, int SourceLineIndex, const char *pQuoteText)
{
	m_UcReplySendScopePromptPending = true;
	m_UcReplySendScopePromptClientId = ClientId;
	m_UcReplySendScopePromptSourceLineIndex = SourceLineIndex;
	str_copy(m_aUcReplySendScopePromptName, pName ? pName : "", sizeof(m_aUcReplySendScopePromptName));
	str_copy(m_aUcReplySendScopePromptPreview, pQuoteText ? pQuoteText : "", sizeof(m_aUcReplySendScopePromptPreview));
}

bool CChat::CanShowReplyButton(const CLine &Line) const
{
	if(!CUClientChatReply::IsReplyFeatureEnabled() || m_Mode == MODE_NONE || Line.m_Whisper || Line.m_aName[0] == '\0')
		return false;
	if(Line.m_UClient)
		return g_Config.m_UcChat != 0;
	return Line.m_ClientId >= 0;
}

bool CChat::CanReactToLine(const CLine &Line) const
{
	if(!Line.m_Initialized || Line.m_aText[0] == '\0')
		return false;
	if(Line.m_UClient)
		return Line.m_UClientMessageId != UUID_ZEROED;
	return Line.m_ClientId >= 0 || Line.m_ClientId == SERVER_MSG;
}

void CChat::ApplySettingsLinkToLine(CLine &Line, const char *pSourceText)
{
	Line.m_HasSettingsLink = false;
	Line.m_SettingsLinkMissing = false;
	Line.m_SettingsLinkPageOnly = false;
	Line.m_aSettingsLinkUri[0] = '\0';
	Line.m_SettingsLinkParsed = {};
	Line.m_aSettingsLinkHeight[0] = 0.0f;
	Line.m_aSettingsLinkHeight[1] = 0.0f;
	Line.m_aSettingsLinkWidth[0] = 0.0f;
	Line.m_aSettingsLinkWidth[1] = 0.0f;
	Line.m_SettingsLinkRectValid = false;
	Line.m_SettingsShortcutRectValid = false;

#if !UCLIENT_HAS_BESTCLIENT
	// Settings cards in chat are opened with the mouse. This profile has no chat mouse.
	(void)pSourceText;
	return;
#endif

	int UriStart = -1, UriLen = 0;
	char aUri[CUClientSettingsLink::MAX_URI_LENGTH];
	if(!CUClientSettingsLink::FindUriInText(pSourceText, UriStart, UriLen, aUri, sizeof(aUri)))
		return;
	CUClientSettingsLink::SParsed Parsed;
	if(!CUClientSettingsLink::TryParse(aUri, Parsed))
		return;

	str_copy(Line.m_aSettingsLinkUri, aUri, sizeof(Line.m_aSettingsLinkUri));
	Line.m_SettingsLinkParsed = Parsed;
	Line.m_HasSettingsLink = true;

	if(Parsed.m_Kind == CUClientSettingsLink::EKind::PAGE)
	{
		Line.m_SettingsLinkPageOnly = true;
		// A tab/page link to a page or tab this client doesn't have renders red like a
		// missing setting, and gets no shortcut button (CanShowSettingsShortcut checks this).
		Line.m_SettingsLinkMissing = !CUClientSettingsLink::IsPageLinkValid(Parsed);
	}
	else if(Parsed.m_Kind == CUClientSettingsLink::EKind::VAR)
	{
		const SConfigVariable *pVar = CUClientSettingsLink::FindVariable(ConfigManager(), Parsed.m_aScriptName);
		Line.m_SettingsLinkMissing = pVar == nullptr;

		// Prefer local parent chain (gated UI) over URI; fills parents when the sender
		// omitted them but this client has already visited the settings page.
		CUClientSettingsLink::SVarLocation Loc;
		if(CUClientSettingsLink::LookupVarLocation(Parsed.m_aScriptName, Loc) && Loc.m_NumParents > 0)
		{
			Line.m_SettingsLinkParsed.m_NumParents = Loc.m_NumParents;
			for(int i = 0; i < Loc.m_NumParents; ++i)
			{
				str_copy(Line.m_SettingsLinkParsed.m_aaParents[i], Loc.m_aaParents[i], sizeof(Line.m_SettingsLinkParsed.m_aaParents[i]));
				Line.m_SettingsLinkParsed.m_aaParentLabels[i][0] = '\0';
				CUClientSettingsLink::SVarLocation ParentLoc;
				if(CUClientSettingsLink::LookupVarLocation(CUClientSettingsLink::ParentScriptName(Loc.m_aaParents[i]), ParentLoc) && ParentLoc.m_aLabel[0] != '\0')
					str_copy(Line.m_SettingsLinkParsed.m_aaParentLabels[i], ParentLoc.m_aLabel, sizeof(Line.m_SettingsLinkParsed.m_aaParentLabels[i]));
			}
		}
	}

	char aStripped[MAX_CHAT_LENGTH];
	CUClientSettingsLink::StripUriFromDisplay(pSourceText, UriStart, UriLen, aStripped, sizeof(aStripped));
	if(Line.m_aDisplayText[0] != '\0')
		str_copy(Line.m_aDisplayText, aStripped, sizeof(Line.m_aDisplayText));
	else
		str_copy(Line.m_aDisplayText, aStripped, sizeof(Line.m_aDisplayText));
}

float CChat::MeasureSettingsLinkHeight(const CLine &Line, float FontSize, float CardWidth) const
{
	if(!Line.m_HasSettingsLink)
		return 0.0f;
	return GameClient()->m_Menus.MeasureSettingsLinkInlineHeight(Line.m_SettingsLinkParsed, Line.m_SettingsLinkMissing, Line.m_SettingsLinkPageOnly, FontSize, CardWidth);
}

float CChat::MeasureSettingsLinkWidth(const CLine &Line, float FontSize) const
{
	if(!Line.m_HasSettingsLink)
		return 0.0f;
	return GameClient()->m_Menus.MeasureSettingsLinkInlineWidth(Line.m_SettingsLinkParsed, Line.m_SettingsLinkMissing, Line.m_SettingsLinkPageOnly, FontSize);
}

float CChat::SettingsCardRenderWidth(const CLine &Line, float FontSize, bool ScoreboardOpen, float AvailWidth, float RealMsgPaddingX) const
{
	// Mirror the clamp used when rendering the bubble (see RenderSettingsLinkBubble /
	// the OnRender call site) so the cached height matches the on-screen width.
	const float MaxWidth = ScoreboardOpen ? AvailWidth : maximum(AvailWidth, ChatWidth() - RealMsgPaddingX);
	return minimum(MaxWidth, maximum(MeasureSettingsLinkWidth(Line, FontSize), FontSize * 8.0f));
}

bool CChat::CanShowSettingsShortcut(const CLine &Line) const
{
	// While chat is open; the shortcut button itself stays visible (not hover-gated).
	return m_Mode != MODE_NONE && Line.m_HasSettingsLink && !Line.m_SettingsLinkMissing;
}

void CChat::RenderSettingsLinkBubble(CLine &Line, float X, float Y, float MaxWidth, float FontSize, float Blend)
{
	if(!Line.m_HasSettingsLink)
		return;

	TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
	TextRender()->SetRenderFlags(0);
	const float CardW = minimum(MaxWidth, maximum(MeasureSettingsLinkWidth(Line, FontSize), FontSize * 8.0f));
	const float CardH = MeasureSettingsLinkHeight(Line, FontSize, CardW);
	Line.m_SettingsLinkRect.m_X = X;
	Line.m_SettingsLinkRect.m_Y = Y;
	Line.m_SettingsLinkRect.m_W = CardW;
	Line.m_SettingsLinkRect.m_H = CardH;
	Line.m_SettingsLinkRectValid = true;

	CUIRect Card(X, Y, CardW, CardH);
	GameClient()->m_Menus.RenderSettingsLinkInline(Line.m_SettingsLinkParsed, Line.m_SettingsLinkMissing, Line.m_SettingsLinkPageOnly, Card, FontSize, Blend, ChatMousePos());
}

bool CChat::TryHandleSettingsLinkClick(CLine &Line, vec2 MousePos, float FontSize)
{
	if(!Line.m_SettingsLinkRectValid || !Line.m_HasSettingsLink)
		return false;
	const CUIRect Card(Line.m_SettingsLinkRect.m_X, Line.m_SettingsLinkRect.m_Y, Line.m_SettingsLinkRect.m_W, Line.m_SettingsLinkRect.m_H);
	return GameClient()->m_Menus.TryClickSettingsLinkInline(Line.m_SettingsLinkParsed, Line.m_SettingsLinkMissing, Line.m_SettingsLinkPageOnly, Card, FontSize, MousePos);
}

float CChat::ReplyBannerHeight(float ScaledFontSize) const
{
	if(!m_PendingReplyActive)
		return 0.0f;
	return ScaledFontSize * 0.72f + 4.0f;
}

void CChat::RenderReplyBanner(float x, float InputY, float ScaledFontSize)
{
	if(!m_PendingReplyActive)
		return;

	const float LabelFontSize = ScaledFontSize * 0.72f;
	const float LabelY = InputY - LabelFontSize - 3.0f;

	char aBannerText[128];
	str_format(aBannerText, sizeof(aBannerText), "Replying to %s", m_aPendingReplyName);

	TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.95f);
	CTextCursor LabelCursor;
	LabelCursor.SetPosition(vec2(x, LabelY));
	LabelCursor.m_FontSize = LabelFontSize;
	TextRender()->TextEx(&LabelCursor, aBannerText);
	TextRender()->TextColor(TextRender()->DefaultTextColor());

	// Place the cancel icon just after the rendered text advance (not TextWidth),
	// so the gap stays consistent across fonts and CJK names.
	const float CancelSize = maximum(8.0f, LabelFontSize * 0.62f);
	const float CancelGap = LabelFontSize * 0.28f;
	const float CancelX = LabelCursor.m_X + CancelGap;
	const float CancelY = LabelY + maximum(0.0f, (LabelFontSize - CancelSize) * 0.5f);

	const vec2 MousePos = ChatMousePos();
	const bool HoveredCancel = MousePos.x >= CancelX && MousePos.x <= CancelX + CancelSize &&
		MousePos.y >= CancelY && MousePos.y <= CancelY + CancelSize;

	TextRender()->SetFontPreset(EFontPreset::ICON_FONT);
	TextRender()->SetRenderFlags(ETextRenderFlags::TEXT_RENDER_FLAG_ONLY_ADVANCE_WIDTH | ETextRenderFlags::TEXT_RENDER_FLAG_NO_X_BEARING | ETextRenderFlags::TEXT_RENDER_FLAG_NO_Y_BEARING | ETextRenderFlags::TEXT_RENDER_FLAG_NO_PIXEL_ALIGNMENT | ETextRenderFlags::TEXT_RENDER_FLAG_NO_OVERSIZE);
	TextRender()->TextColor(1.0f, 1.0f, 1.0f, HoveredCancel ? 1.0f : 0.85f);
	CUIRect CancelButton(CancelX, CancelY, CancelSize, CancelSize);
	Ui()->DoLabel(&CancelButton, FontIcon::XMARK, CancelSize * CUi::ms_FontmodHeight, TEXTALIGN_MC);
	TextRender()->SetRenderFlags(0);
	TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
	TextRender()->TextColor(TextRender()->DefaultTextColor());

	m_ReplyCancelButtonRect.m_X = CancelX;
	m_ReplyCancelButtonRect.m_Y = CancelY;
	m_ReplyCancelButtonRect.m_W = CancelSize;
	m_ReplyCancelButtonRect.m_H = CancelSize;
	m_ReplyCancelButtonRectValid = true;

	if(HoveredCancel)
		Ui()->SetHotItem(&m_ReplyCancelButton);
}

float CChat::AutomationAskBannerHeight(float ScaledFontSize) const
{
	if(!GameClient()->m_Automation.IsAskInputActive())
		return 0.0f;
	const float PromptSize = ScaledFontSize * 0.85f;
	const float HintSize = ScaledFontSize * 0.58f;
	const float LineGap = 2.0f;
	const float BottomPad = 2.0f;
	const float AnchorShift = ScaledFontSize * 0.10f;
	const float ContentHeight = PromptSize + LineGap + HintSize + BottomPad;
	return maximum(0.0f, ContentHeight - AnchorShift) + 2.0f;
}

void CChat::RenderAutomationAskBanner(float x, float AnchorY, float ScaledFontSize, float LineWidth)
{
	if(!GameClient()->m_Automation.IsAskInputActive())
		return;

	const char *pPrompt = GameClient()->m_Automation.AskPrompt();
	const float PromptSize = ScaledFontSize * 0.85f;
	const float HintSize = ScaledFontSize * 0.58f;
	const float LineGap = 2.0f;
	const float AnchorShift = ScaledFontSize * 0.10f;
	const float BaseY = AnchorY + AnchorShift;
	const float HintY = BaseY - HintSize - LineGap;
	const float PromptY = HintY - PromptSize - LineGap;

	TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.95f);
	CTextCursor PromptCursor;
	PromptCursor.SetPosition(vec2(x, PromptY));
	PromptCursor.m_FontSize = PromptSize;
	PromptCursor.m_LineWidth = LineWidth;
	TextRender()->TextEx(&PromptCursor, pPrompt && pPrompt[0] ? pPrompt : "");

	CTextCursor HintCursor;
	HintCursor.SetPosition(vec2(x, HintY));
	HintCursor.m_FontSize = HintSize;
	HintCursor.m_LineWidth = LineWidth;
	TextRender()->TextColor(0.78f, 0.78f, 0.78f, 0.96f);
	TextRender()->TextEx(&HintCursor, Localize("Press Esc to cancel."));
	TextRender()->TextColor(TextRender()->DefaultTextColor());
}

void CChat::AddUClientChatLine(const char *pName, int SuggestedClientId, const char *pLine, const char *pServerAddress,
	const CUuid &MessageId, bool Mine,
	const char *pSkinName, int UseCustomColor, int ColorBody, int ColorFeet, int Scope, const char *pRoomName, const char *pRoomId)
{
	if(!g_Config.m_UcChat || !pName || !pLine || pName[0] == '\0' || pLine[0] == '\0')
		return;
	if(m_ParkedDemoPlaybackActive && !m_ReplayingParkedChat)
	{
		SParkedChatEvent Event;
		Event.m_Type = EParkedChatEventType::UCLIENT_CHAT;
		Event.m_SuggestedClientId = SuggestedClientId;
		Event.m_Name = pName;
		Event.m_Text = pLine;
		Event.m_ServerAddress = pServerAddress ? pServerAddress : "";
		Event.m_MessageId = MessageId;
		Event.m_Mine = Mine;
		Event.m_SkinName = pSkinName ? pSkinName : "";
		Event.m_UseCustomColor = UseCustomColor;
		Event.m_ColorBody = ColorBody;
		Event.m_ColorFeet = ColorFeet;
		Event.m_Scope = Scope;
		Event.m_RoomName = pRoomName ? pRoomName : "";
		Event.m_RoomId = pRoomId ? pRoomId : "";
		QueueParkedChatEvent(std::move(Event));
		return;
	}

	int ClientId = CLIENT_MSG;
	const bool SameServer = pServerAddress && pServerAddress[0] != '\0' &&
		GameClient()->m_ClientIndicator.UcPeerAppliesToCurrentServer(pServerAddress);
	if(SameServer)
	{
		if(SuggestedClientId >= 0 && SuggestedClientId < MAX_CLIENTS &&
			GameClient()->m_aClients[SuggestedClientId].m_Active &&
			str_comp(GameClient()->m_aClients[SuggestedClientId].m_aName, pName) == 0)
		{
			ClientId = SuggestedClientId;
		}
		else
		{
			for(int i = 0; i < MAX_CLIENTS; i++)
			{
				if(!GameClient()->m_aClients[i].m_Active)
					continue;
				if(str_comp(GameClient()->m_aClients[i].m_aName, pName) == 0)
				{
					ClientId = i;
					break;
				}
			}
		}
	}

	// Provide the sender's display name to AddLine so its console log prints "Name: text"
	// (remote lines use CLIENT_MSG, which would otherwise log the "— " dash prefix).
	if(ClientId == CLIENT_MSG)
	{
		const char *pFilteredName = FilterText(pName);
		str_copy(m_aPendingUClientName, pFilteredName, sizeof(m_aPendingUClientName));
	}
	str_copy(m_aPendingUClientRoomName, pRoomName ? pRoomName : "", sizeof(m_aPendingUClientRoomName));
	str_copy(m_aPendingUClientRoomId, pRoomId ? pRoomId : "", sizeof(m_aPendingUClientRoomId));

	const int PrevShowClient = g_Config.m_TcShowChatClient;
	if(ClientId == CLIENT_MSG)
		g_Config.m_TcShowChatClient = 1;
	AddLine(ClientId, TEAM_UCLIENT, pLine);
	if(ClientId == CLIENT_MSG)
		g_Config.m_TcShowChatClient = PrevShowClient;
	m_aPendingUClientName[0] = '\0';
	m_aPendingUClientRoomName[0] = '\0';
	m_aPendingUClientRoomId[0] = '\0';

	CLine &Line = m_aLines[m_CurrentLine];
	if(!Line.m_Initialized || !Line.m_UClient)
		return;

	Line.m_UClientFromCurrentServer = SameServer;
	Line.m_UClientMessageId = MessageId;
	Line.m_UClientMine = Mine;
	Line.m_UClientScope = Scope;
	str_copy(Line.m_aUClientServerAddress, pServerAddress ? pServerAddress : "", sizeof(Line.m_aUClientServerAddress));
	str_copy(Line.m_aUClientRoomName, pRoomName ? pRoomName : "", sizeof(Line.m_aUClientRoomName));
	str_copy(Line.m_aUClientRoomId, pRoomId ? pRoomId : "", sizeof(Line.m_aUClientRoomId));
	// Monotonic order used as the read high-water mark (newer lines sort later).
	Line.m_UClientSeq = ++m_UcSeqCounter;

	// Remote / unmatched senders: show the presence name instead of the client-msg dash prefix.
	if(ClientId == CLIENT_MSG)
	{
		const char *pFiltered = FilterText(pName);
		str_copy(Line.m_aName, pFiltered, sizeof(Line.m_aName));
		Line.m_CustomColor = std::nullopt;
		Line.m_pManagedTeeRenderInfo.reset();
		if(pSkinName && pSkinName[0] != '\0')
		{
			CSkinDescriptor SkinDescriptor;
			SkinDescriptor.m_Flags = CSkinDescriptor::FLAG_SIX;
			str_copy(SkinDescriptor.m_aSkinName, pSkinName, sizeof(SkinDescriptor.m_aSkinName));
			if(!CSkin::IsValidName(SkinDescriptor.m_aSkinName))
				str_copy(SkinDescriptor.m_aSkinName, "default", sizeof(SkinDescriptor.m_aSkinName));

			CTeeRenderInfo TeeRenderInfo;
			TeeRenderInfo.ApplyColors(UseCustomColor, ColorBody, ColorFeet);
			TeeRenderInfo.m_Size = 64.0f;
			Line.m_pManagedTeeRenderInfo = GameClient()->CreateManagedTeeRenderInfo(TeeRenderInfo, SkinDescriptor);
		}
		TextRender()->DeleteTextContainer(Line.m_TextContainerIndex);
		Graphics()->DeleteQuadContainer(Line.m_QuadContainerIndex);
		Line.m_aYOffset[0] = -1.0f;
		Line.m_aYOffset[1] = -1.0f;
	}

	// Same-server lines already inherit m_Friend from the snap client. Remote UClient
	// senders use CLIENT_MSG and have no snap entry — resolve friends by player name
	// so the ♥ marker matches normal chat (clan-only entries are ignored).
	if(ClientId == CLIENT_MSG && Line.m_aName[0] != '\0')
		Line.m_Friend = IsUClientFriendName(Line.m_aName) || IsUClientFriendName(pName);
}

bool CChat::IsUClientFriendName(const char *pName) const
{
	if(!pName || pName[0] == '\0')
		return false;
	IFriends *pFriends = GameClient()->Friends();
	if(!pFriends)
		return false;
	// UClient only knows the player name, so match by name and ignore clan-only entries.
	for(int i = 0; i < pFriends->NumFriends(); ++i)
	{
		const CFriendInfo *pFriend = pFriends->GetFriend(i);
		if(pFriend->m_aName[0] == '\0')
			continue;
		if(!str_comp(pFriend->m_aName, pName))
			return true;
	}
	return false;
}

void CChat::AddServerLeaveLine(const char *pLeaverName, const char *pServerAddress,
	const char *pSkinName, int UseCustomColor, int ColorBody, int ColorFeet, const char *pRoomName, const char *pRoomId)
{
	if(!g_Config.m_UcChat || !pLeaverName || pLeaverName[0] == '\0')
		return;
	if(m_ParkedDemoPlaybackActive && !m_ReplayingParkedChat)
	{
		SParkedChatEvent Event;
		Event.m_Type = EParkedChatEventType::SERVER_LEAVE;
		Event.m_Name = pLeaverName;
		Event.m_ServerAddress = pServerAddress ? pServerAddress : "";
		Event.m_SkinName = pSkinName ? pSkinName : "";
		Event.m_UseCustomColor = UseCustomColor;
		Event.m_ColorBody = ColorBody;
		Event.m_ColorFeet = ColorFeet;
		Event.m_RoomName = pRoomName ? pRoomName : "";
		Event.m_RoomId = pRoomId ? pRoomId : "";
		QueueParkedChatEvent(std::move(Event));
		return;
	}

	// Plain announcement: no server name and nothing clickable.
	char aBody[MAX_CHAT_LENGTH];
	str_format(aBody, sizeof(aBody), " %s", Localize("left the server."));
	AddUClientChatLine(pLeaverName, -1, aBody, pServerAddress, UUID_ZEROED, false,
		pSkinName, UseCustomColor, ColorBody, ColorFeet, -1, pRoomName, pRoomId);

	CLine &Line = m_aLines[m_CurrentLine];
	if(!Line.m_Initialized || !Line.m_UClient)
		return;
	Line.m_ServerAnnouncement = true;
	// Force a fresh layout so the name separator change is picked up.
	TextRender()->DeleteTextContainer(Line.m_TextContainerIndex);
	Graphics()->DeleteQuadContainer(Line.m_QuadContainerIndex);
	Line.m_aYOffset[0] = -1.0f;
	Line.m_aYOffset[1] = -1.0f;
}

void CChat::AddServerJoinLine(const char *pJoinerName, const char *pServerAddress, const char *pServerName,
	const char *pSkinName, int UseCustomColor, int ColorBody, int ColorFeet, bool Moved, const char *pRoomName, const char *pRoomId)
{
	if(!g_Config.m_UcChat || !pJoinerName || !pServerAddress || pJoinerName[0] == '\0' || pServerAddress[0] == '\0')
		return;
	if(m_ParkedDemoPlaybackActive && !m_ReplayingParkedChat)
	{
		SParkedChatEvent Event;
		Event.m_Type = EParkedChatEventType::SERVER_JOIN;
		Event.m_Name = pJoinerName;
		Event.m_ServerAddress = pServerAddress;
		Event.m_ServerName = pServerName ? pServerName : "";
		Event.m_SkinName = pSkinName ? pSkinName : "";
		Event.m_UseCustomColor = UseCustomColor;
		Event.m_ColorBody = ColorBody;
		Event.m_ColorFeet = ColorFeet;
		Event.m_Moved = Moved;
		Event.m_RoomName = pRoomName ? pRoomName : "";
		Event.m_RoomId = pRoomId ? pRoomId : "";
		QueueParkedChatEvent(std::move(Event));
		return;
	}

	const char *pName = (pServerName && pServerName[0] != '\0') ? pServerName : pServerAddress;

	// Truncate very long server names with a trailing ellipsis so the announcement stays short.
	char aServerName[128];
	const int MaxNameBytes = 40;
	if(str_length(pName) > MaxNameBytes)
	{
		char aTruncated[128];
		str_utf8_truncate(aTruncated, sizeof(aTruncated), pName, MaxNameBytes - 3);
		str_format(aServerName, sizeof(aServerName), "%s...", aTruncated);
	}
	else
	{
		str_copy(aServerName, pName, sizeof(aServerName));
	}

	// Body is " joined <ServerName>" / " moved to <ServerName>"; the leading space
	// separates the name from the announcement. Only the server-name suffix is clickable.
	char aBody[MAX_CHAT_LENGTH];
	str_format(aBody, sizeof(aBody), " %s%s", Moved ? Localize("moved to ") : Localize("joined "), aServerName);

	// Reuse the remote-UClient line path (tee/name/friend-heart/UClient color). No message id so
	// it never participates in read receipts. Not mine.
	AddUClientChatLine(pJoinerName, -1, aBody, pServerAddress, UUID_ZEROED, false,
		pSkinName, UseCustomColor, ColorBody, ColorFeet, -1, pRoomName, pRoomId);

	CLine &Line = m_aLines[m_CurrentLine];
	if(!Line.m_Initialized || !Line.m_UClient)
		return;
	Line.m_ServerAnnouncement = true;
	Line.m_HasServerJoinLink = true;
	str_copy(Line.m_aServerJoinAddress, pServerAddress, sizeof(Line.m_aServerJoinAddress));
	str_copy(Line.m_aServerJoinServerName, aServerName, sizeof(Line.m_aServerJoinServerName));
	Line.m_ServerJoinBoundsValid = false;
	// Force a fresh layout so the dedicated server-join append runs.
	TextRender()->DeleteTextContainer(Line.m_TextContainerIndex);
	Graphics()->DeleteQuadContainer(Line.m_QuadContainerIndex);
	Line.m_aYOffset[0] = -1.0f;
	Line.m_aYOffset[1] = -1.0f;
}

void CChat::SayUClient(const char *pLine, const char *pRoomId)
{
	if(!pLine || *str_utf8_skip_whitespaces(pLine) == '\0')
		return;

	if(GameClient()->m_Translate.ChatDoTranslateOutgoing(TEAM_UCLIENT, pLine))
		return;

	GameClient()->m_ClientIndicator.SendUClientChat(pLine, pRoomId);
}

void CChat::MaybeOfferAutoLoginFromChat(const char *pLine)
{
	if(!pLine || Client()->State() != IClient::STATE_ONLINE)
		return;
	char aCode[128];
	if(!TryParseChatLoginCode(pLine, aCode, sizeof(aCode)))
		return;

	CMenus &Menus = GameClient()->m_Menus;
	if(GameClient()->IsAutoLoginJapanServer())
	{
		if(g_Config.m_UcAutoLoginJapan != 0 || g_Config.m_UcAutoLoginJapanPromptShown != 0)
			return;
		Menus.OfferAutoLoginFromChat(CMenus::AUTO_LOGIN_OFFER_JAPAN, aCode);
	}
	else if(GameClient()->IsAutoLoginKogServer())
	{
		if(g_Config.m_UcAutoLoginKog != 0 || g_Config.m_UcAutoLoginKogPromptShown != 0)
			return;
		Menus.OfferAutoLoginFromChat(CMenus::AUTO_LOGIN_OFFER_KOG, aCode);
	}
}

bool CChat::LineContainsUClientAudienceMention(const char *pLine, const char *pMention)
{
	if(!pLine || !pMention || pMention[0] == '\0')
		return false;

	const int Length = str_length(pMention);
	const char *pHit = str_utf8_find_nocase(pLine, pMention);
	while(pHit)
	{
		if((pLine == pHit || pHit[-1] == ' ') &&
			(pHit[Length] == '\0' || pHit[Length] == ' ' || pHit[Length] == '.' || pHit[Length] == '!' ||
				pHit[Length] == ',' || pHit[Length] == '?' || pHit[Length] == ':' || pHit[Length] == '\n'))
		{
			return true;
		}
		pHit = str_utf8_find_nocase(pHit + 1, pMention);
	}
	return false;
}

void CChat::OpenGiphyPopup(const CUIRect &ButtonRect)
{
	if(Input()->HasComposition() || Input()->GetCandidateCount())
	{
		Input()->StopTextInput();
		Input()->StartTextInput();
	}
	m_Input.Deactivate();

	const float PopupWidth = 400.0f;
	const float PopupHeight = 360.0f;
	const float ScreenW = Ui()->Screen()->w;
	const float ScreenH = Ui()->Screen()->h;
	const float Margin = 10.0f;

	float PopupX = maximum(Margin, ButtonRect.x + ButtonRect.w - PopupWidth);
	float PopupY = maximum(Margin, ButtonRect.y - 10.0f);
	if(!m_GiphyPopupHasStoredPos)
	{
		m_GiphyPopupPos = vec2(PopupX, PopupY);
		m_GiphyPopupHasStoredPos = true;
	}
	if(m_GiphyPopupHasStoredPos)
	{
		PopupX = m_GiphyPopupPos.x;
		PopupY = m_GiphyPopupPos.y;
	}

	PopupX = std::clamp(PopupX, Margin, maximum(Margin, ScreenW - PopupWidth - Margin));
	PopupY = std::clamp(PopupY, Margin, maximum(Margin, ScreenH - PopupHeight - Margin));
	m_GiphyPopupPos = vec2(PopupX, PopupY);
	m_GiphyPopupHasStoredPos = true;
	m_GiphySearchInput.Activate(EInputPriority::CHAT);
	Ui()->SetActiveItem(&m_GiphySearchInput);

	Ui()->DoPopupMenu(&m_GiphyPopupId, PopupX, PopupY, PopupWidth, 360.0f, this, PopupGiphyBrowser, {});
}

void CChat::RenderGiphyButton(const CUIRect &ButtonRect)
{
	m_GiphyButtonRect = {ButtonRect.x, ButtonRect.y, ButtonRect.w, ButtonRect.h};
	m_GiphyButtonRectValid = true;

	const vec2 MousePos = ChatMousePos();
	const bool Hovered = MousePos.x >= ButtonRect.x && MousePos.x <= ButtonRect.x + ButtonRect.w &&
		MousePos.y >= ButtonRect.y && MousePos.y <= ButtonRect.y + ButtonRect.h;
	const bool IsOpen = Ui()->IsPopupOpen(&m_GiphyPopupId);
	const ColorRGBA ButtonColor = IsOpen ? ColorRGBA(0.61f, 0.24f, 0.31f, 0.92f) :
		(Hovered ? ColorRGBA(0.28f, 0.28f, 0.28f, 0.90f) : ColorRGBA(0.16f, 0.16f, 0.16f, 0.82f));
	const float ButtonRounding = maximum(3.0f, ButtonRect.h * 0.28f);

	ButtonRect.Draw(ButtonColor, IGraphics::CORNER_ALL, ButtonRounding);
	Ui()->DoLabel(&ButtonRect, "GIF", ButtonRect.h * 0.54f, TEXTALIGN_MC);

	if(Hovered)
		Ui()->SetHotItem(&m_GiphyButton);
	Ui()->DoToolTip(&m_GiphyButton, &ButtonRect, Localize("Search Giphy GIFs"));
}

CUi::EPopupMenuFunctionResult CChat::PopupGiphyBrowser(void *pContext, CUIRect View, bool Active)
{
	CChat *pChat = static_cast<CChat *>(pContext);
	const float Spacing = 5.0f;
	const float RowHeight = 22.0f;
	const float CellSpacing = 6.0f;
	const int Columns = 2;

	if(Active)
	{
		const float PopupWidth = 400.0f;
		const float PopupHeight = 360.0f;
		const float Margin = 10.0f;
		const float PopupPadding = 5.0f; // popup border + margin in CUi
		const vec2 MousePos(pChat->Ui()->MouseX(), pChat->Ui()->MouseY());
		const vec2 PopupTopLeft(View.x - PopupPadding, View.y - PopupPadding);
		CUIRect DragRect = View;
		DragRect.HSplitTop(16.0f, &DragRect, nullptr);

		const bool HeaderHovered = MousePos.x >= DragRect.x && MousePos.x <= DragRect.x + DragRect.w &&
			MousePos.y >= DragRect.y && MousePos.y <= DragRect.y + DragRect.h;

		if(!pChat->m_GiphyPopupDragging && pChat->Ui()->MouseButtonClicked(0) && HeaderHovered)
		{
			pChat->m_GiphyPopupDragging = true;
			pChat->m_GiphyPopupDragOffset = MousePos - PopupTopLeft;
		}

		if(pChat->m_GiphyPopupDragging)
		{
			if(!pChat->Ui()->MouseButton(0))
			{
				pChat->m_GiphyPopupDragging = false;
			}
			else
			{
				const float ScreenW = pChat->Ui()->Screen()->w;
				const float ScreenH = pChat->Ui()->Screen()->h;
				const float NewX = std::clamp(MousePos.x - pChat->m_GiphyPopupDragOffset.x, Margin, maximum(Margin, ScreenW - PopupWidth - Margin));
				const float NewY = std::clamp(MousePos.y - pChat->m_GiphyPopupDragOffset.y, Margin, maximum(Margin, ScreenH - PopupHeight - Margin));
				const vec2 NewPos(NewX, NewY);
				if(distance(NewPos, pChat->m_GiphyPopupPos) > 0.01f)
				{
					pChat->m_GiphyPopupPos = NewPos;
					pChat->m_GiphyPopupHasStoredPos = true;
					// Reopen popup at new position
					pChat->Ui()->ClosePopupMenu(&pChat->m_GiphyPopupId);
					pChat->Ui()->DoPopupMenu(&pChat->m_GiphyPopupId, NewPos.x, NewPos.y, 400.0f, 360.0f, pChat, PopupGiphyBrowser, {});
				}
			}
		}
	}

	CUIRect Row;
	View.HSplitTop(16.0f, &Row, &View);
	pChat->Ui()->DoLabel(&Row, Localize("Giphy"), 12.0f, TEXTALIGN_ML);

	View.HSplitTop(Spacing, nullptr, &View);
	View.HSplitTop(RowHeight, &Row, &View);
	CUIRect SearchEdit, SearchButton;
	Row.VSplitRight(86.0f, &SearchEdit, &SearchButton);
	SearchEdit.VSplitRight(Spacing, &SearchEdit, nullptr);
	pChat->m_GiphySearchInput.SetEmptyText(Localize("Search GIFs"));
	pChat->m_GiphySearchInput.Activate(EInputPriority::CHAT);
	pChat->Ui()->DoClearableEditBox(&pChat->m_GiphySearchInput, &SearchEdit, 12.0f);
	const bool SearchPressed = pChat->GameClient()->m_Menus.DoButton_Menu(&pChat->m_GiphySearchButton, Localize("Search"), 0, &SearchButton) ||
		(Active && pChat->Ui()->ConsumeHotkey(CUi::HOTKEY_ENTER));
	if(SearchPressed)
	{
		pChat->m_GiphyBrowser.SetQuery(pChat->m_GiphySearchInput.GetString());
		pChat->BeginGiphySearch(false);
	}

	View.HSplitTop(Spacing, nullptr, &View);
	View.HSplitTop(16.0f, &Row, &View);
	if(pChat->m_GiphySearching)
		pChat->Ui()->DoLabel(&Row, pChat->m_GiphyLoadingMore ? "Loading more..." : Localize("Searching..."), 10.0f, TEXTALIGN_ML);
	else if(!pChat->m_GiphyStatusText.empty())
		pChat->Ui()->DoLabel(&Row, pChat->m_GiphyStatusText.c_str(), 10.0f, TEXTALIGN_ML);
	else
	{
		char aStatus[128];
		str_format(aStatus, sizeof(aStatus), "%d %s", pChat->m_GiphyBrowser.GetTotalCount(), Localize("results"));
		pChat->Ui()->DoLabel(&Row, aStatus, 10.0f, TEXTALIGN_ML);
	}

	if(g_Config.m_UcChatGiphyApiKey[0] == '\0')
	{
		const char *pGuideText = "Go to developers.giphy.com/dashboard/, sign in, get an API key, and put it into uc_chat_giphy_api_key.";
		const char *pDashboardUrl = "https://developers.giphy.com/dashboard/";

		CUIRect CenterBlock;
		const float BlockHeight = 72.0f;
		View.HSplitTop(maximum(0.0f, (View.h - BlockHeight) / 2.0f), nullptr, &View);
		View.HSplitTop(BlockHeight, &CenterBlock, nullptr);

		CUIRect GuideLabel, LinkLabel;
		CenterBlock.HSplitTop(42.0f, &GuideLabel, &CenterBlock);
		CenterBlock.HSplitTop(6.0f, nullptr, &CenterBlock);
		CenterBlock.HSplitTop(18.0f, &LinkLabel, nullptr);

		pChat->Ui()->DoLabel(&GuideLabel, pGuideText, 11.0f, TEXTALIGN_MC, {.m_MaxWidth = GuideLabel.w});

		static CButtonContainer s_GiphyDashboardLinkButton;
		const bool LinkHovered = pChat->Ui()->HotItem() == &s_GiphyDashboardLinkButton;
		if(pChat->Ui()->DoButtonLogic(&s_GiphyDashboardLinkButton, 0, &LinkLabel, BUTTONFLAG_LEFT))
			pChat->Client()->ViewLink(pDashboardUrl);

		pChat->TextRender()->TextColor(LinkHovered ? 0.60f : 0.45f, LinkHovered ? 0.80f : 0.70f, 1.0f, 1.0f);
		pChat->Ui()->DoLabel(&LinkLabel, pDashboardUrl, 11.0f, TEXTALIGN_MC);
		pChat->TextRender()->TextColor(pChat->TextRender()->DefaultTextColor());

		return CUi::POPUP_KEEP_OPEN;
	}

	View.HSplitTop(Spacing, nullptr, &View);

	const auto &vResults = pChat->m_GiphyBrowser.GetResults();
	const int PlaceholderCount = pChat->m_GiphySearching ? 6 : 0;
	const size_t TotalSlots = vResults.size() + (size_t)PlaceholderCount;
	pChat->m_GiphyVisibleResultIds.clear();
	if(pChat->m_vGiphyResultButtons.size() < TotalSlots)
		pChat->m_vGiphyResultButtons.resize(TotalSlots);

	CScrollRegionParams ScrollParams;
	ScrollParams.m_ScrollbarThickness = 8.0f;
	ScrollParams.m_ScrollbarMargin = 0.0f;
	ScrollParams.m_ScrollbarNoOuterMargin = true;
        ScrollParams.m_SliderMinSize = 18.0f;
	ScrollParams.m_ScrollUnit = 18.0f;
	ScrollParams.m_ClipBgColor = ColorRGBA(0.0f, 0.0f, 0.0f, 0.0f);
	ScrollParams.m_ScrollbarBgColor = ColorRGBA(0.0f, 0.0f, 0.0f, 0.0f);
	ScrollParams.m_RailBgColor = ColorRGBA(1.0f, 1.0f, 1.0f, 0.08f);
	pChat->m_GiphyScrollRegion.Begin(&View, &ScrollParams);

	CUIRect Content = View;
	Content.y += pChat->m_GiphyScrollOffset.y;

	const float CellWidth = (View.w - CellSpacing * (Columns - 1)) / Columns;
	float aColumnHeights[Columns] = {0.0f, 0.0f};

	for(size_t Index = 0; Index < TotalSlots; ++Index)
	{
		const bool IsPlaceholder = Index >= vResults.size();
		const SGifResult *pResult = IsPlaceholder ? nullptr : &vResults[Index];

		const int Column = aColumnHeights[0] <= aColumnHeights[1] ? 0 : 1;
		float CardHeight = CellWidth * 0.85f;
		if(pResult && pResult->m_Width > 0 && pResult->m_Height > 0)
		{
			const float Aspect = std::clamp((float)pResult->m_Height / (float)pResult->m_Width, 0.55f, 1.65f);
			CardHeight = CellWidth * Aspect;
		}
		CardHeight = std::clamp(CardHeight, 72.0f, 210.0f);

		CUIRect Card = {Content.x + Column * (CellWidth + CellSpacing), Content.y + aColumnHeights[Column], CellWidth, CardHeight};
		aColumnHeights[Column] += CardHeight + CellSpacing;

		const bool Visible = pChat->m_GiphyScrollRegion.AddRect(Card);
		if(!Visible)
			continue;

		CUIRect Inner;
		Card.Margin(2.0f, &Inner);

		if(IsPlaceholder)
		{
			Inner.Draw(GiphySkeletonColor(Index), IGraphics::CORNER_ALL, 4.0f);
			continue;
		}

		const bool Clicked = pChat->GameClient()->m_Menus.DoButton_Menu(&pChat->m_vGiphyResultButtons[Index], "", 0, &Card);
		pChat->m_GiphyVisibleResultIds.insert(pResult->m_Id);

		IGraphics::CTextureHandle Texture;
		int Width = 0;
		int Height = 0;
		if(pChat->GetGiphyPreviewTexture(*pResult, Texture, Width, Height))
		{
			DrawRoundedMediaPreview(pChat->Graphics(), Texture, Inner.x, Inner.y, Inner.w, Inner.h, 4.0f, 1.0f);
		}
		else
		{
			auto It = pChat->m_GiphyPreviewCache.find(pResult->m_Id);
			if(It != pChat->m_GiphyPreviewCache.end() && It->second.m_State == EMediaState::FAILED)
			{
				Inner.Draw(ColorRGBA(0.10f, 0.10f, 0.10f, 0.70f), IGraphics::CORNER_ALL, 4.0f);
				pChat->Ui()->DoLabel(&Inner, Localize("Failed"), 10.0f, TEXTALIGN_MC);
			}
			else
			{
				size_t Seed = Index;
				for(char C : pResult->m_Id)
					Seed = Seed * 131u + (unsigned char)C;
				Inner.Draw(GiphySkeletonColor(Seed), IGraphics::CORNER_ALL, 4.0f);
			}
		}

		if(Clicked)
		{
			char aLine[MAX_CHAT_LENGTH];
			const char *pInputText = pChat->m_Input.GetString();
			if(pInputText[0] != '\0')
				str_format(aLine, sizeof(aLine), "%s %s", pInputText, pResult->m_Url.c_str());
			else
				str_copy(aLine, pResult->m_Url.c_str(), sizeof(aLine));

			if(pChat->m_Mode == MODE_UCLIENT)
			{
				pChat->AddHistoryEntry(TEAM_UCLIENT, aLine);
				if(g_Config.m_UcChat)
					pChat->GameClient()->m_ClientIndicator.SendUClientChat(aLine);
			}
			else
			{
				const int Team = pChat->m_Mode == MODE_TEAM ? 1 : 0;
				pChat->AddHistoryEntry(Team, aLine);
				if(!pChat->GameClient()->m_Translate.ChatDoTranslateOutgoing(Team, aLine))
					pChat->SendChatPayloadQueued(Team, aLine);
			}
			pChat->DisableMode();
			pChat->GameClient()->OnRelease();
			pChat->m_SavedInputPending = false;
			pChat->m_aSavedInputText[0] = '\0';
			pChat->m_pHistoryEntry = nullptr;
			pChat->m_Input.Clear();
			pChat->m_HasSelection = false;
			pChat->m_WantsSelectionCopy = false;
			
			// Properly close scroll region before closing popup
			pChat->m_GiphyScrollRegion.End();
			return CUi::POPUP_CLOSE_CURRENT;
		}
	}

	pChat->m_GiphyScrollRegion.End();

	const float ContentHeight = maximum(aColumnHeights[0], aColumnHeights[1]);
	const float ContentBottom = Content.y + ContentHeight;
	const float NearBottomThreshold = 140.0f;
	if(!pChat->m_GiphySearching && pChat->m_GiphyHasMoreResults && !vResults.empty() && ContentBottom < View.y + View.h + NearBottomThreshold)
		pChat->BeginGiphySearch(true);

	if(!pChat->m_GiphySearching && pChat->m_GiphyStatusText == "No search results")
		pChat->Ui()->DoLabel(&View, "No search results", 12.0f, TEXTALIGN_MC);

	return CUi::POPUP_KEEP_OPEN;
}

void CChat::BeginGiphySearch(bool LoadMore)
{
	if(m_pGiphyRequest)
	{
		m_pGiphyRequest->Abort();
		m_pGiphyRequest.reset();
	}

	if(!LoadMore)
	{
		m_GiphyNextPageToLoad = 0;
		m_GiphyRequestedPage = 0;
		m_GiphyHasMoreResults = false;
		m_GiphyScrollOffset = vec2(0.0f, 0.0f);
		m_GiphyScrollRegion.Reset();
		m_GiphyVisibleResultIds.clear();
	}

	if(m_GiphySearchInput.GetString()[0] == '\0')
	{
		m_GiphyBrowser.ClearResults();
		m_GiphyStatusText = Localize("Search for a GIF");
		ClearGiphyPreviewCache();
		m_GiphySearching = false;
		return;
	}

	if(g_Config.m_UcChatGiphyApiKey[0] == '\0')
	{
		m_GiphyBrowser.ClearResults();
		m_GiphyStatusText = "Set uc_chat_giphy_api_key in console";
		ClearGiphyPreviewCache();
		m_GiphySearching = false;
		return;
	}

	const int PageToLoad = LoadMore ? m_GiphyNextPageToLoad : 0;
	m_GiphyRequestedPage = maximum(0, PageToLoad);
	m_GiphyLoadingMore = LoadMore;
	m_GiphySearching = true;
	m_GiphyStatusText = m_GiphyLoadingMore ? "Loading more..." : Localize("Searching...");
	const std::string Url = m_GiphyBrowser.BuildSearchUrl(m_GiphyRequestedPage * CGiphyBrowser::RESULTS_PER_PAGE);
	std::shared_ptr<CHttpRequest> pGet = HttpGet(Url.c_str());
	pGet->Timeout(CTimeout{4000, 0, 4096, 5});
	pGet->MaxResponseSize(2 * 1024 * 1024);
	pGet->FailOnErrorStatus(false);
	pGet->LogProgress(HTTPLOG::FAILURE);
	m_pGiphyRequest = pGet;
	Http()->Run(pGet);
}

void CChat::UpdateGiphySearch()
{
	if(!m_pGiphyRequest || !m_pGiphyRequest->Done())
		return;

	std::shared_ptr<CHttpRequest> pRequest = m_pGiphyRequest;
	m_pGiphyRequest.reset();
	m_GiphySearching = false;

	if(pRequest->State() == EHttpState::DONE && pRequest->StatusCode() >= 200 && pRequest->StatusCode() < 400 && pRequest->ResultJson() != nullptr)
	{
		m_GiphyBrowser.ParseGiphyResponse(pRequest->ResultJson(), m_GiphyLoadingMore);
		if(!m_GiphyLoadingMore)
			ClearGiphyPreviewCache();

		const int LoadedCount = (int)m_GiphyBrowser.GetResults().size();
		const int TotalCount = m_GiphyBrowser.GetTotalCount();
		m_GiphyHasMoreResults = LoadedCount < TotalCount;
		m_GiphyNextPageToLoad = m_GiphyRequestedPage + 1;
		m_GiphyStatusText = m_GiphyBrowser.GetResults().empty() ? "No search results" : std::string();
	}
	else
	{
		char aBuf[128];
		const int StatusCode = pRequest->State() == EHttpState::DONE ? pRequest->StatusCode() : -1;
		str_format(aBuf, sizeof(aBuf), "%s (%d)", Localize("Giphy request failed"), StatusCode);
		m_GiphyStatusText = aBuf;
		m_GiphyHasMoreResults = false;
		m_GiphyBrowser.ClearResults();
		ClearGiphyPreviewCache();
	}

	m_GiphyLoadingMore = false;
}

void CChat::ClearGiphyPreviewCache()
{
	for(auto &[Key, Entry] : m_GiphyPreviewCache)
	{
		if(Entry.m_pRequest)
			Entry.m_pRequest->Abort();
		if(Entry.m_pDecodeJob)
			Entry.m_pDecodeJob->Abort();
		MediaDecoder::UnloadFrames(Graphics(), Entry.m_vFrames);
	}
	m_GiphyPreviewCache.clear();
}

void CChat::UpdateGiphyPreviewCache()
{
	if(!Ui()->IsPopupOpen(&m_GiphyPopupId))
		return;

	const auto &vResults = m_GiphyBrowser.GetResults();
	const auto &vVisibleIds = m_GiphyVisibleResultIds;
	for(auto It = m_GiphyPreviewCache.begin(); It != m_GiphyPreviewCache.end();)
	{
		const bool StillVisible = vVisibleIds.find(It->first) != vVisibleIds.end();
		if(StillVisible)
		{
			++It;
			continue;
		}

		if(It->second.m_pRequest)
			It->second.m_pRequest->Abort();
		if(It->second.m_pDecodeJob)
			It->second.m_pDecodeJob->Abort();
		MediaDecoder::UnloadFrames(Graphics(), It->second.m_vFrames);
		It = m_GiphyPreviewCache.erase(It);
	}

	int ActiveDownloads = 0;
	for(const auto &Result : vResults)
	{
		if(vVisibleIds.find(Result.m_Id) == vVisibleIds.end())
			continue;

		auto &Entry = m_GiphyPreviewCache[Result.m_Id];
		Entry.m_LastUsedTick = time_get();
		if(Entry.m_State == EMediaState::LOADING && Entry.m_pRequest && !Entry.m_pRequest->Done())
			ActiveDownloads++;
	}

	for(const auto &Result : vResults)
	{
		if(vVisibleIds.find(Result.m_Id) == vVisibleIds.end())
			continue;

		auto &Entry = m_GiphyPreviewCache[Result.m_Id];
		if(Entry.m_State != EMediaState::NONE || ActiveDownloads >= 2)
			continue;

		const char *pUrl = !Result.m_PreviewUrl.empty() ? Result.m_PreviewUrl.c_str() : Result.m_Url.c_str();
		if(pUrl == nullptr || pUrl[0] == '\0')
		{
			Entry.m_State = EMediaState::FAILED;
			continue;
		}

		std::shared_ptr<CHttpRequest> pGet = HttpGet(pUrl);
		pGet->Timeout(CTimeout{4000, 0, 4096, 5});
		pGet->MaxResponseSize(16 * 1024 * 1024);
		pGet->FailOnErrorStatus(false);
		pGet->LogProgress(HTTPLOG::FAILURE);
		Entry.m_pRequest = pGet;
		Entry.m_State = EMediaState::LOADING;
		Http()->Run(pGet);
		ActiveDownloads++;
	}

	for(const auto &Result : vResults)
	{
		if(vVisibleIds.find(Result.m_Id) == vVisibleIds.end())
			continue;

		auto It = m_GiphyPreviewCache.find(Result.m_Id);
		if(It == m_GiphyPreviewCache.end())
			continue;
		auto &Entry = It->second;

		if(Entry.m_State == EMediaState::LOADING && Entry.m_pRequest && Entry.m_pRequest->Done())
		{
			if(Entry.m_pRequest->State() == EHttpState::DONE && Entry.m_pRequest->StatusCode() >= 200 && Entry.m_pRequest->StatusCode() < 400)
			{
				unsigned char *pData = nullptr;
				size_t DataSize = 0;
				Entry.m_pRequest->Result(&pData, &DataSize);
				EMediaKind Kind = MediaKindFromUrl(!Result.m_PreviewUrl.empty() ? Result.m_PreviewUrl.c_str() : Result.m_Url.c_str());
				if(Kind == EMediaKind::UNKNOWN)
					Kind = EMediaKind::PHOTO;
				Entry.m_pDecodeJob = std::make_shared<CMediaDecodeJob>(Graphics(), Kind, pData, DataSize, Result.m_Id.c_str());
				Engine()->AddJob(Entry.m_pDecodeJob);
				Entry.m_State = EMediaState::DECODING;
			}
			else
				Entry.m_State = EMediaState::FAILED;
			Entry.m_pRequest.reset();
		}

		if(Entry.m_State == EMediaState::DECODING && Entry.m_pDecodeJob && Entry.m_pDecodeJob->Done())
		{
			if(Entry.m_pDecodeJob->State() == IJob::STATE_DONE && Entry.m_pDecodeJob->Success() && !Entry.m_pDecodeJob->DecodedFrames().Empty())
			{
				SMediaDecodedFrames &DecodedFrames = Entry.m_pDecodeJob->DecodedFrames();
				Entry.m_Animated = DecodedFrames.m_Animated;
				Entry.m_AnimationStart = DecodedFrames.m_AnimationStart;
				Entry.m_Width = DecodedFrames.m_Width;
				Entry.m_Height = DecodedFrames.m_Height;
				Entry.m_State = MediaDecoder::UploadFrames(Graphics(), DecodedFrames, Entry.m_vFrames, Result.m_Id.c_str()) ? EMediaState::READY : EMediaState::FAILED;
			}
			else
				Entry.m_State = EMediaState::FAILED;
			Entry.m_pDecodeJob.reset();
		}
	}
}

bool CChat::GetGiphyPreviewTexture(const SGifResult &Result, IGraphics::CTextureHandle &Texture, int &Width, int &Height) const
{
	auto It = m_GiphyPreviewCache.find(Result.m_Id);
	if(It == m_GiphyPreviewCache.end() || It->second.m_State != EMediaState::READY)
		return false;

	Width = It->second.m_Width;
	Height = It->second.m_Height;
	return MediaDecoder::GetCurrentFrameTexture(It->second.m_vFrames, It->second.m_Animated, It->second.m_AnimationStart, Texture);
}

uint64_t CChat::ComputeMessageHash(const char *pText)
{
	// FNV-1a 64-bit over the raw server-delivered message text. Both the reactor and
	// the message author compute this from the identical broadcast text, so the hash
	// lets peers agree on which message a reaction targets.
	uint64_t Hash = 1469598103934665603ull;
	for(const unsigned char *p = (const unsigned char *)pText; *p != '\0'; ++p)
	{
		Hash ^= (uint64_t)*p;
		Hash *= 1099511628211ull;
	}
	return Hash;
}

bool CChat::IsLocalClientId(int ClientId) const
{
	if(ClientId < 0)
		return false;
	for(int i = 0; i < NUM_DUMMIES; ++i)
	{
		if(GameClient()->m_aLocalIds[i] == ClientId)
			return true;
	}
	return false;
}

int CChat::FindLineForReaction(int TargetClientId, uint64_t MessageHash) const
{
	for(int i = 0; i < MAX_LINES; ++i)
	{
		const int LineIndex = ((m_CurrentLine - i) + MAX_LINES) % MAX_LINES;
		const CLine &Line = m_aLines[LineIndex];
		if(!Line.m_Initialized || Line.m_ClientId != TargetClientId)
			continue;
		if(ComputeMessageHash(Line.m_aText) == MessageHash)
			return LineIndex;
	}
	return -1;
}

void CChat::ApplyReactionToLineData(CLine &Line, const char *pEmoji, int ReactorClientId, const char *pReactorName, bool Add, const CUuid *pReactorKey)
{
	if(!pEmoji || pEmoji[0] == '\0')
		return;

	int Idx = -1;
	for(size_t i = 0; i < Line.m_vReactions.size(); ++i)
	{
		if(str_comp(Line.m_vReactions[i].m_aEmoji, pEmoji) == 0)
		{
			Idx = (int)i;
			break;
		}
	}

	// Prefer the live in-game name for same-server reactors; fall back to the name carried
	// in the reaction packet (remote reactors that aren't in our client list).
	auto ResolveReactorName = [&]() -> std::string {
		if(ReactorClientId >= 0 && ReactorClientId < MAX_CLIENTS && GameClient()->m_aClients[ReactorClientId].m_Active &&
			GameClient()->m_aClients[ReactorClientId].m_aName[0] != '\0')
			return GameClient()->m_aClients[ReactorClientId].m_aName;
		if(pReactorName && pReactorName[0] != '\0')
			return pReactorName;
		return "?";
	};

	if(Add)
	{
		if(Idx < 0)
		{
			CLine::SReaction Reaction;
			str_copy(Reaction.m_aEmoji, pEmoji);
			Line.m_vReactions.push_back(Reaction);
			Idx = (int)Line.m_vReactions.size() - 1;
		}
		auto &vIds = Line.m_vReactions[Idx].m_vReactorClientIds;
		auto &vNames = Line.m_vReactions[Idx].m_vReactorNames;
		auto &vKeys = Line.m_vReactions[Idx].m_vReactorKeys;
		bool Found = false;
		for(size_t i = 0; i < vIds.size(); ++i)
		{
			if(pReactorKey && *pReactorKey != UUID_ZEROED ?
					(i < vKeys.size() && vKeys[i] == *pReactorKey) :
					vIds[i] == ReactorClientId)
			{
				Found = true;
				break;
			}
		}
		if(!Found)
		{
			vIds.push_back(ReactorClientId);
			vNames.push_back(ResolveReactorName());
			vKeys.push_back(pReactorKey ? *pReactorKey : UUID_ZEROED);
		}
	}
	else if(Idx >= 0)
	{
		auto &vIds = Line.m_vReactions[Idx].m_vReactorClientIds;
		auto &vNames = Line.m_vReactions[Idx].m_vReactorNames;
		auto &vKeys = Line.m_vReactions[Idx].m_vReactorKeys;
		for(size_t i = 0; i < vIds.size(); ++i)
		{
			if(pReactorKey && *pReactorKey != UUID_ZEROED ?
					(i < vKeys.size() && vKeys[i] == *pReactorKey) :
					vIds[i] == ReactorClientId)
			{
				vIds.erase(vIds.begin() + i);
				if(i < vNames.size())
					vNames.erase(vNames.begin() + i);
				if(i < vKeys.size())
					vKeys.erase(vKeys.begin() + i);
				break;
			}
		}
		if(vIds.empty())
			Line.m_vReactions.erase(Line.m_vReactions.begin() + Idx);
	}

	// Force the line height/layout to be recomputed so the reaction row is (un)reserved.
	Line.m_aYOffset[0] = -1.0f;
	Line.m_aYOffset[1] = -1.0f;
}

void CChat::ToggleLocalReaction(int LineIndex, const char *pEmoji)
{
	if(LineIndex < 0 || LineIndex >= MAX_LINES)
		return;
	CLine &Line = m_aLines[LineIndex];
	if(!CanReactToLine(Line))
		return;
	const int LocalId = GameClient()->m_Snap.m_LocalClientId;
	if(LocalId < 0)
		return;

	bool Mine = false;
	for(const auto &Reaction : Line.m_vReactions)
	{
		if(str_comp(Reaction.m_aEmoji, pEmoji) != 0)
			continue;
		for(int Id : Reaction.m_vReactorClientIds)
		{
			if(Id == LocalId)
			{
				Mine = true;
				break;
			}
		}
		break;
	}

	const bool Add = !Mine;
	const char *pLocalName = (LocalId >= 0 && LocalId < MAX_CLIENTS) ? GameClient()->m_aClients[LocalId].m_aName : "";
	ApplyReactionToLineData(Line, pEmoji, LocalId, pLocalName, Add);
	if(Line.m_UClient && Line.m_UClientMessageId != UUID_ZEROED)
		GameClient()->m_ClientIndicator.SendUClientChatReaction(Line.m_UClientMessageId, Line.m_aUClientServerAddress,
			(uint8_t)Line.m_UClientScope, Line.m_aUClientRoomId, pEmoji, Add);
	else
		GameClient()->m_ClientIndicator.SendChatReaction(Line.m_ClientId, ComputeMessageHash(Line.m_aText), pEmoji, Add);
}

float CChat::LayoutReactionRow(const CLine &Line, float FontSize, float AvailWidth, float OriginX, float OriginY, std::vector<SRenderRect> *pOutRects) const
{
	if(pOutRects)
		pOutRects->clear();
	if(Line.m_vReactions.empty())
		return 0.0f;

	const float PillFont = FontSize * 0.85f;
	const float PillH = FontSize * 1.15f;
	const float PadX = FontSize * 0.34f;
	const float Gap = FontSize * 0.28f; // horizontal gap between pills
	const float RowGap = FontSize * 0.18f; // vertical gap between wrapped rows
	const float TopGap = FontSize * 0.32f; // gap above the row
	const float Space = FontSize * 0.22f; // emoji <-> count spacing
	const float Avail = maximum(PillH, AvailWidth);

	float x = 0.0f;
	int Row = 0;
	for(const CLine::SReaction &Reaction : Line.m_vReactions)
	{
		char aCount[12];
		str_format(aCount, sizeof(aCount), "%d", (int)Reaction.m_vReactorClientIds.size());
		const float EmojiW = TextRender()->TextWidth(PillFont, Reaction.m_aEmoji);
		const float CountW = TextRender()->TextWidth(PillFont, aCount);
		const float PillW = PadX + EmojiW + Space + CountW + PadX;
		if(x > 0.0f && x + PillW > Avail)
		{
			x = 0.0f;
			Row++;
		}
		if(pOutRects)
		{
			SRenderRect Rect;
			Rect.m_X = OriginX + x;
			Rect.m_Y = OriginY + TopGap + Row * (PillH + RowGap);
			Rect.m_W = PillW;
			Rect.m_H = PillH;
			pOutRects->push_back(Rect);
		}
		x += PillW + Gap;
	}
	const int Rows = Row + 1;
	return TopGap + Rows * PillH + (Rows - 1) * RowGap;
}

void CChat::OnChatReactionReceived(int TargetClientId, uint64_t MessageHash, const char *pEmoji, int ReactorClientId, const char *pReactorName, bool Add)
{
	// The server excludes the sender's own session, but our dummy is a separate session
	// on the same socket and would echo our reaction back to us. Ignore anything from a
	// local client id since we already applied it optimistically.
	if(IsLocalClientId(ReactorClientId))
		return;
	const int LineIndex = FindLineForReaction(TargetClientId, MessageHash);
	if(LineIndex < 0)
		return;
	ApplyReactionToLineData(m_aLines[LineIndex], pEmoji, ReactorClientId, pReactorName, Add);
}

void CChat::OnUClientReactionReceived(const CUuid &MessageId, const CUuid &ReactorKey, const char *pEmoji, const char *pReactorName, bool Add)
{
	if(MessageId == UUID_ZEROED || ReactorKey == UUID_ZEROED)
		return;
	for(int i = 0; i < MAX_LINES; ++i)
	{
		CLine &Line = m_aLines[((m_CurrentLine - i) + MAX_LINES) % MAX_LINES];
		if(!Line.m_Initialized || !Line.m_UClient || Line.m_UClientMessageId != MessageId)
			continue;
		ApplyReactionToLineData(Line, pEmoji, -1, pReactorName, Add, &ReactorKey);
		return;
	}
}

void CChat::OnChatReadReceived(const CUuid &ReaderKey, const char *pReaderName, const CUuid &MessageId, const char *pRoomId)
{
	if(MessageId == UUID_ZEROED)
		return;
	// One marker per (reader, room): reading room B must not clear room A's receipt.
	SReadMarker &Marker = m_UcReadMarkers[UcReadMarkerMapKey(ReaderKey, pRoomId)];
	Marker.m_MessageId = MessageId;
	Marker.m_Name = (pReaderName && pReaderName[0] != '\0') ? pReaderName : "?";
	Marker.m_RoomId = pRoomId ? pRoomId : "";
	Marker.m_Order = ++m_UcReadOrderCounter;
}

void CChat::OpenReactionPicker(int LineIndex, float X, float Y)
{
	if(LineIndex < 0 || LineIndex >= MAX_LINES)
		return;
	CLine &Line = m_aLines[LineIndex];
	if(!CanReactToLine(Line))
		return;

	m_ReactionPickerLineIndex = LineIndex;
	const int Rows = (gs_NumReactionEmojis + REACTION_PICKER_COLUMNS - 1) / REACTION_PICKER_COLUMNS;
	const float Cell = 20.0f;
	const float PopupW = REACTION_PICKER_COLUMNS * Cell + 10.0f;
	const float PopupH = Rows * Cell + 10.0f;
	Ui()->DoPopupMenu(&m_ReactionPickerPopupId, X, Y, PopupW, PopupH, this, PopupReactionPicker, {});
}

CUi::EPopupMenuFunctionResult CChat::PopupReactionPicker(void *pContext, CUIRect View, bool Active)
{
	CChat *pChat = static_cast<CChat *>(pContext);
	(void)Active;
	CMenus &Menus = pChat->GameClient()->m_Menus;
	const float Cell = 20.0f;
	pChat->m_vReactionPickerButtons.resize(gs_NumReactionEmojis);

	int i = 0;
	while(i < gs_NumReactionEmojis)
	{
		CUIRect Row;
		View.HSplitTop(Cell, &Row, &View);
		for(int c = 0; c < REACTION_PICKER_COLUMNS && i < gs_NumReactionEmojis; ++c, ++i)
		{
			CUIRect CellRect;
			Row.VSplitLeft(Cell, &CellRect, &Row);
			if(Menus.DoButton_Menu(&pChat->m_vReactionPickerButtons[i], gs_apReactionEmojis[i], 0, &CellRect))
			{
				pChat->ToggleLocalReaction(pChat->m_ReactionPickerLineIndex, gs_apReactionEmojis[i]);
				return CUi::POPUP_CLOSE_CURRENT;
			}
		}
	}
	return CUi::POPUP_KEEP_OPEN;
}

void CChat::OpenRoomSelectPopup(const CUIRect &ButtonRect)
{
	const float ChatHeight = 300.0f;
	const float ChatWidth = ChatHeight * Graphics()->ScreenAspect();
	const CUIRect *pUiScreen = Ui()->Screen();
	const float ScaleX = pUiScreen->w / ChatWidth;
	const float ScaleY = pUiScreen->h / ChatHeight;
	const float PopupWidth = 330.0f;
	const float PopupHeight = 390.0f;
	const float Margin = 6.0f;
	const float UiButtonRight = (ButtonRect.x + ButtonRect.w) * ScaleX;
	const float UiButtonTop = ButtonRect.y * ScaleY;
	const float PopupX = std::clamp(UiButtonRight - PopupWidth, Margin, pUiScreen->w - PopupWidth - Margin);
	const float PopupY = std::clamp(UiButtonTop - PopupHeight - 6.0f, Margin, pUiScreen->h - PopupHeight - Margin);
	Ui()->DoPopupMenu(&m_RoomSelectPopupId, PopupX, PopupY, PopupWidth, PopupHeight, this, PopupRoomSelect);
}

CUi::EPopupMenuFunctionResult CChat::PopupRoomSelect(void *pContext, CUIRect View, bool Active)
{
	CChat *pChat = static_cast<CChat *>(pContext);
	(void)Active;
	static int s_CurTab = 0;
	static CButtonContainer s_aTabs[2];
	CUIRect TabBar, TabButton;
	View.HSplitTop(22.0f, &TabBar, &View);
	const char *apTabNames[] = {Localize("UClient Chat"), Localize("Translation")};
	for(int Tab = 0; Tab < 2; ++Tab)
	{
		TabBar.VSplitLeft(TabBar.w / (2 - Tab), &TabButton, &TabBar);
		const int Corners = Tab == 0 ? IGraphics::CORNER_L : IGraphics::CORNER_R;
		if(pChat->GameClient()->m_Menus.DoButton_MenuTab(&s_aTabs[Tab], apTabNames[Tab], s_CurTab == Tab, &TabButton, Corners))
			s_CurTab = Tab;
	}
	View.HSplitTop(8.0f, nullptr, &View);
	if(s_CurTab == 1)
		return PopupTranslateSettings(pContext, View, Active);

	CUIRect Row, Label, DropDown;
	View.HSplitTop(20.0f, &Row, &View);
	Row.VSplitLeft(82.0f, &Label, &DropDown);
	DropDown.VSplitLeft(6.0f, nullptr, &DropDown);
	pChat->Ui()->DoLabel(&Label, Localize("Send target"), 11.0f, TEXTALIGN_ML);
	static CUi::SDropDownState s_SendTargetDropDownState;
	static CScrollRegion s_SendTargetDropDownScrollRegion;
	pChat->RenderUClientChatTargetDropDown(DropDown, s_SendTargetDropDownState, s_SendTargetDropDownScrollRegion);
	return CUi::POPUP_KEEP_OPEN;
}

void CChat::RenderRoomSelectButton(const CUIRect &ButtonRect)
{
	m_RoomButtonRect = {ButtonRect.x, ButtonRect.y, ButtonRect.w, ButtonRect.h};
	m_RoomButtonRectValid = true;
	const vec2 MousePos = ChatMousePos();
	const bool Hovered = MousePos.x >= ButtonRect.x && MousePos.x <= ButtonRect.x + ButtonRect.w &&
		MousePos.y >= ButtonRect.y && MousePos.y <= ButtonRect.y + ButtonRect.h;
	const ColorRGBA ButtonColor = Hovered ? ColorRGBA(0.28f, 0.28f, 0.28f, 0.90f) :
		ColorRGBA(0.16f, 0.16f, 0.16f, 0.82f);
	ButtonRect.Draw(ButtonColor, IGraphics::CORNER_ALL, maximum(3.0f, ButtonRect.h * 0.28f));
	CUIRect IconRect;
	ButtonRect.Margin(1.0f, &IconRect);
	TextRender()->SetFontPreset(EFontPreset::ICON_FONT);
	TextRender()->SetRenderFlags(ETextRenderFlags::TEXT_RENDER_FLAG_ONLY_ADVANCE_WIDTH | ETextRenderFlags::TEXT_RENDER_FLAG_NO_X_BEARING | ETextRenderFlags::TEXT_RENDER_FLAG_NO_Y_BEARING | ETextRenderFlags::TEXT_RENDER_FLAG_NO_PIXEL_ALIGNMENT | ETextRenderFlags::TEXT_RENDER_FLAG_NO_OVERSIZE);
	TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.95f);
	Ui()->DoLabel(&IconRect, FontIcon::GEAR, IconRect.h * CUi::ms_FontmodHeight, TEXTALIGN_MC);
	TextRender()->SetRenderFlags(0);
	TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
	TextRender()->TextColor(TextRender()->DefaultTextColor());
	if(Hovered)
		Ui()->SetHotItem(&m_RoomSelectButton);
	Ui()->DoToolTip(&m_RoomSelectButton, &ButtonRect, Localize("UClient chat settings"));
}

bool CChat::ExtractMapUrlFromText(const char *pText, char *pOutUrl, int UrlSize, char *pOutName, int NameSize)
{
	if(pOutUrl && UrlSize > 0)
		pOutUrl[0] = '\0';
	if(pOutName && NameSize > 0)
		pOutName[0] = '\0';
	if(!pText || !pOutUrl || UrlSize <= 0)
		return false;

	const char *pCur = pText;
	while(*pCur)
	{
		if(!IsUrlStart(pCur))
		{
			++pCur;
			continue;
		}

		const char *pEnd = pCur;
		while(!IsTokenEnd(*pEnd))
			++pEnd;

		std::string Url(pCur, pEnd - pCur);
		while(!Url.empty() && IsTrimmedUrlChar(Url.back()))
			Url.pop_back();

		const std::string Ext = ExtractUrlExtensionLower(Url);
		const std::string Host = ExtractUrlHostLower(Url);
		bool IsMap = Ext == "map";
		if(!IsMap && HostIsOrEndsWith(Host, "media.under1111.com"))
		{
			const size_t NamePos = Url.find("name=");
			if(NamePos != std::string::npos)
			{
				std::string NamePart = Url.substr(NamePos + 5);
				const size_t Amp = NamePart.find('&');
				if(Amp != std::string::npos)
					NamePart = NamePart.substr(0, Amp);
				const size_t Hash = NamePart.find('#');
				if(Hash != std::string::npos)
					NamePart = NamePart.substr(0, Hash);
				std::string Lower = NamePart;
				std::transform(Lower.begin(), Lower.end(), Lower.begin(), [](unsigned char c) { return (char)std::tolower(c); });
				if(Lower.size() >= 4 && Lower.compare(Lower.size() - 4, 4, ".map") == 0)
					IsMap = true;
			}
		}

		if(IsMap && (int)Url.size() < UrlSize)
		{
			str_copy(pOutUrl, Url.c_str(), UrlSize);
			if(pOutName && NameSize > 0)
			{
				MediaExtractUrlFileName(Url.c_str(), pOutName, NameSize);
				if(pOutName[0] == '\0')
					str_copy(pOutName, "map.map", NameSize);
				else if(!str_endswith(pOutName, ".map") && !str_endswith(pOutName, ".MAP"))
				{
					char aTmp[128];
					str_copy(aTmp, pOutName, sizeof(aTmp));
					str_format(pOutName, NameSize, "%s.map", aTmp);
				}
			}
			return true;
		}

		pCur = pEnd;
	}
	return false;
}

void CChat::SetMapAttachment(CLine &Line, const char *pUrl, const char *pFileName)
{
	if(!pUrl || pUrl[0] == '\0')
		return;

	str_copy(Line.m_aMapUrl, pUrl, sizeof(Line.m_aMapUrl));
	if(pFileName && pFileName[0] != '\0')
		str_copy(Line.m_aMapFileName, pFileName, sizeof(Line.m_aMapFileName));
	else
		MediaExtractUrlFileName(pUrl, Line.m_aMapFileName, sizeof(Line.m_aMapFileName));
	if(Line.m_aMapFileName[0] == '\0')
		str_copy(Line.m_aMapFileName, "map.map");

	Line.m_MapFileSize = -1;
	Line.m_aMapCardHeight[0] = 0.0f;
	Line.m_aMapCardHeight[1] = 0.0f;
	Line.m_MapCardRectValid = false;
	Line.m_MapDownloadBtnRectValid = false;
	Line.m_aYOffset[0] = -1.0f;
	Line.m_aYOffset[1] = -1.0f;

	if(Line.m_pMapSizeRequest)
	{
		Line.m_pMapSizeRequest->Abort();
		Line.m_pMapSizeRequest = nullptr;
	}

	std::shared_ptr<CHttpRequest> pHead = HttpHead(Line.m_aMapUrl);
	pHead->Timeout(CTimeout{5000, 0, 1024, 4});
	pHead->FailOnErrorStatus(false);
	pHead->LogProgress(HTTPLOG::NONE);
	pHead->MaxResponseSize(1024);
	Line.m_pMapSizeRequest = pHead;
	Http()->Run(pHead);
}

bool CChat::HasMapAttachment(const CLine &Line) const
{
	return Line.m_aMapUrl[0] != '\0';
}

void CChat::UpdateMapSizeRequests()
{
	for(auto &Line : m_aLines)
	{
		if(!Line.m_pMapSizeRequest || !Line.m_pMapSizeRequest->Done())
			continue;
		std::shared_ptr<CHttpRequest> pReq = Line.m_pMapSizeRequest;
		Line.m_pMapSizeRequest = nullptr;
		if(pReq->State() == EHttpState::DONE)
		{
			const double Size = pReq->Size();
			if(Size > 0.0)
			{
				Line.m_MapFileSize = (int64_t)Size;
				Line.m_aYOffset[0] = -1.0f;
				Line.m_aYOffset[1] = -1.0f;
			}
		}
	}
}

void CChat::OpenMapContextMenu(int LineIndex)
{
	if(LineIndex < 0 || LineIndex >= MAX_LINES)
		return;
	CLine &Line = m_aLines[LineIndex];
	if(!Line.m_Initialized || !HasMapAttachment(Line) || !Line.m_MapDownloadBtnRectValid)
		return;

	m_MapContextLineIndex = LineIndex;
	str_copy(m_aMapContextUrl, Line.m_aMapUrl, sizeof(m_aMapContextUrl));
	str_copy(m_aMapContextFileName, Line.m_aMapFileName, sizeof(m_aMapContextFileName));

	const float RowHeight = 18.0f;
	const float Spacing = 2.0f;
	const float PopupW = 140.0f;
	const float PopupH = 2 * RowHeight + Spacing + 10.0f;
	const float Gap = 4.0f;

	// Button rect is in chat screen space; popups use UI screen space.
	const float ChatH = 300.0f;
	const float ChatW = ChatH * Graphics()->ScreenAspect();
	const float ScaleX = Ui()->Screen()->w / ChatW;
	const float ScaleY = Ui()->Screen()->h / ChatH;
	const SRenderRect &Btn = Line.m_MapDownloadBtnRect;
	const float BtnX = Btn.m_X * ScaleX;
	const float BtnY = Btn.m_Y * ScaleY;
	const float BtnW = Btn.m_W * ScaleX;

	// POPUP_BORDER(1) + POPUP_MARGIN(4); SPopupMenu is private to CUi.
	constexpr float Margin = 5.0f;
	float PopupX = BtnX + BtnW + Gap;
	if(PopupX + PopupW > Ui()->Screen()->w - Margin)
		PopupX = BtnX - Gap - PopupW;
	const float PopupY = BtnY; // top edge aligned with the button

	SPopupMenuProperties Props;
	Props.m_FixedPosition = true;
	Ui()->DoPopupMenu(&m_MapContextPopupId, PopupX, PopupY, PopupW, PopupH, this, PopupMapContext, Props);
}

CUi::EPopupMenuFunctionResult CChat::PopupMapContext(void *pContext, CUIRect View, bool Active)
{
	CChat *pChat = static_cast<CChat *>(pContext);
	(void)Active;
	CMenus &Menus = pChat->GameClient()->m_Menus;
	const float RowHeight = 18.0f;
	const float Spacing = 2.0f;
	CUIRect Row;

	View.HSplitTop(RowHeight, &Row, &View);
	if(Menus.DoButton_Menu(&pChat->m_aMapContextButtons[0], Localize("Download"), 0, &Row))
	{
		if(pChat->m_aMapContextUrl[0] != '\0')
		{
			Menus.PopupConfirmOpenLink(
				Localize("Download"),
				Localize("Are you sure you want to download?"),
				Localize("Yes"),
				Localize("Cancel"),
				pChat->m_aMapContextUrl,
				false);
		}
		return CUi::POPUP_CLOSE_CURRENT;
	}

	View.HSplitTop(Spacing, nullptr, &View);
	View.HSplitTop(RowHeight, &Row, &View);
	if(Menus.DoButton_Menu(&pChat->m_aMapContextButtons[1], Localize("Add to map"), 0, &Row))
	{
		char aName[128], aClean[64];
		str_copy(aName, pChat->m_aMapContextFileName, sizeof(aName));
		MediaSanitizeAssetName(aName, aClean, sizeof(aClean));
		if(aClean[0] == '\0')
			str_copy(aClean, "shared_map");
		pChat->m_MapAddNameInput.Set(aClean);
		pChat->m_MapAddUseAsBackground = true;
		pChat->Ui()->DoPopupMenu(&pChat->m_MapAddPopupId, View.x, Row.y, 220.0f, 110.0f, pChat, PopupMapAdd, {});
		return CUi::POPUP_CLOSE_CURRENT;
	}

	return CUi::POPUP_KEEP_OPEN;
}

CUi::EPopupMenuFunctionResult CChat::PopupMapAdd(void *pContext, CUIRect View, bool Active)
{
	CChat *pChat = static_cast<CChat *>(pContext);
	(void)Active;
	CMenus &Menus = pChat->GameClient()->m_Menus;
	const float FontSize = 11.0f;
	const float Spacing = 4.0f;
	CUIRect Row;

	View.HSplitTop(14.0f, &Row, &View);
	pChat->Ui()->DoLabel(&Row, Localize("Add to map"), 12.0f, TEXTALIGN_ML);

	View.HSplitTop(Spacing, nullptr, &View);
	View.HSplitTop(20.0f, &Row, &View);
	CUIRect NameLabel, NameBox;
	Row.VSplitLeft(45.0f, &NameLabel, &NameBox);
	pChat->Ui()->DoLabel(&NameLabel, Localize("Name"), FontSize, TEXTALIGN_ML);
	pChat->m_MapAddNameInput.SetEmptyText(Localize("map name"));
	pChat->Ui()->DoClearableEditBox(&pChat->m_MapAddNameInput, &NameBox, 12.0f);

	View.HSplitTop(Spacing, nullptr, &View);
	View.HSplitTop(18.0f, &Row, &View);
	if(Menus.DoButton_CheckBox(&pChat->m_MapAddUseBgButton, Localize("Use this map as background"), pChat->m_MapAddUseAsBackground ? 1 : 0, &Row))
		pChat->m_MapAddUseAsBackground = !pChat->m_MapAddUseAsBackground;

	View.HSplitTop(Spacing, nullptr, &View);
	View.HSplitTop(20.0f, &Row, &View);
	CUIRect CancelRect, ConfirmRect;
	Row.VSplitMid(&CancelRect, &ConfirmRect, 4.0f);
	if(Menus.DoButton_Menu(&pChat->m_MapAddCancelButton, Localize("Cancel"), 0, &CancelRect))
		return CUi::POPUP_CLOSE_CURRENT;
	if(Menus.DoButton_Menu(&pChat->m_MapAddConfirmButton, Localize("Confirm"), 0, &ConfirmRect))
	{
		pChat->BeginMapAddDownload();
		return CUi::POPUP_CLOSE_CURRENT;
	}

	return CUi::POPUP_KEEP_OPEN;
}

void CChat::BeginMapAddDownload()
{
	if(m_aMapContextUrl[0] == '\0' || m_pMapSaveRequest)
		return;

	char aName[64];
	MediaSanitizeAssetName(m_MapAddNameInput.GetString(), aName, sizeof(aName));
	if(aName[0] == '\0')
	{
		Echo(Localize("Please enter a valid name."));
		return;
	}

	str_copy(m_aMapSaveName, aName, sizeof(m_aMapSaveName));
	m_MapSaveApplyBackground = m_MapAddUseAsBackground;

	const int64_t MaxBytes = g_Config.m_UcMapShareMaxBytes > 0 ? g_Config.m_UcMapShareMaxBytes : (32 * 1024 * 1024);
	std::shared_ptr<CHttpRequest> pGet = HttpGet(m_aMapContextUrl);
	pGet->Timeout(CTimeout{15000, 0, 4096, 16});
	pGet->MaxResponseSize(MaxBytes);
	pGet->FailOnErrorStatus(true);
	pGet->LogProgress(HTTPLOG::NONE);
	m_pMapSaveRequest = pGet;
	Http()->Run(pGet);
	Echo(Localize("Downloading map..."));
}

void CChat::UpdateMapSave()
{
	if(!m_pMapSaveRequest || !m_pMapSaveRequest->Done())
		return;

	std::shared_ptr<CHttpRequest> pRequest = m_pMapSaveRequest;
	m_pMapSaveRequest = nullptr;

	if(pRequest->State() != EHttpState::DONE)
	{
		Echo(Localize("Failed to download the map."));
		return;
	}

	unsigned char *pResult = nullptr;
	size_t ResultSize = 0;
	pRequest->Result(&pResult, &ResultSize);
	if(pResult == nullptr || ResultSize == 0)
	{
		Echo(Localize("Failed to download the map."));
		return;
	}

	Storage()->CreateFolder("maps", IStorage::TYPE_SAVE);
	char aPath[192];
	str_format(aPath, sizeof(aPath), "maps/%s.map", m_aMapSaveName);

	IOHANDLE File = Storage()->OpenFile(aPath, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
	{
		Echo(Localize("Failed to save the map."));
		return;
	}
	io_write(File, pResult, ResultSize);
	io_close(File);

	if(m_MapSaveApplyBackground)
	{
		str_copy(g_Config.m_ClBackgroundEntities, m_aMapSaveName, sizeof(g_Config.m_ClBackgroundEntities));
		g_Config.m_ClOverlayEntities = 100;
		GameClient()->m_Background.LoadBackground();
		Echo(Localize("Map saved and set as background."));
	}
	else
	{
		Echo(Localize("Map saved."));
	}
}

void CChat::ForwardDiscordServerChat(int ClientId, int Team, const char *pText)
{
	if(!pText || pText[0] == '\0' || Client()->State() == IClient::STATE_DEMOPLAYBACK)
		return;

	const char *pSystem = "chat/all";
	char aName[128] = "";
	bool Colon = true;
	if(ClientId < 0)
	{
		pSystem = "chat/server";
		str_copy(aName, "*** ", sizeof(aName));
		Colon = false;
	}
	else if(ClientId < MAX_CLIENTS)
	{
		const char *pAuthor = GameClient()->m_aClients[ClientId].m_aName;
		if(Team == TEAM_WHISPER_SEND)
		{
			pSystem = "chat/whisper";
			str_format(aName, sizeof(aName), "→ %s", pAuthor);
		}
		else if(Team == TEAM_WHISPER_RECV)
		{
			pSystem = "chat/whisper";
			str_format(aName, sizeof(aName), "← %s", pAuthor);
		}
		else if(Team == 1)
		{
			pSystem = "chat/team";
			str_copy(aName, pAuthor, sizeof(aName));
		}
		else
			str_copy(aName, pAuthor, sizeof(aName));
	}
	else
		return;

	char aBody[1024];
	if(Colon)
		str_format(aBody, sizeof(aBody), "%s: %s", aName, pText);
	else
		str_format(aBody, sizeof(aBody), "%s%s", aName, pText);
	char aTimestamp[64];
	str_timestamp_format(aTimestamp, sizeof(aTimestamp), TimestampFormat::SPACE);
	char aLine[1280];
	str_format(aLine, sizeof(aLine), "%s I %s: %s", aTimestamp, pSystem, aBody);
	GameClient()->m_DiscordBridge.SubmitServerLine(aLine);
}

bool CChat::IsReadingChat() const
{
	// WindowActive() lives on IEngineGraphics (the game-facing IGraphics doesn't expose it).
	IEngineGraphics *pEngineGraphics = Kernel()->RequestInterface<IEngineGraphics>();
	if(!pEngineGraphics || !pEngineGraphics->WindowActive())
		return false;

	// The editor takes over the whole screen.
	if(g_Config.m_ClEditor)
		return false;

	// Of the ESC-menu tabs only "Game" leaves the chat visible; the rest (settings, demos,
	// clans, server info, ...) draw a full-height panel over it. The chat still renders
	// underneath, so nothing here can be assumed to have been seen.
	if(GameClient()->m_Menus.IsActive() && !GameClient()->m_Menus.IsIngameGamePage())
		return false;

	// Being flagged AFK by the server means nobody has touched the controls in a while, so a
	// focused window alone proves nothing: the player may have walked away from a lit screen.
	const int LocalId = GameClient()->m_aLocalIds[g_Config.m_ClDummy];
	const bool Afk = LocalId >= 0 && LocalId < MAX_CLIENTS && GameClient()->m_aClients[LocalId].m_Afk;
	if(!Afk)
		return true;

	// Pulling the chat up by hand still counts. +show_chat deliberately sends no input, so it
	// never clears the server-side AFK flag even though the player is clearly at the keyboard.
	return m_Show || m_Mode != MODE_NONE;
}

