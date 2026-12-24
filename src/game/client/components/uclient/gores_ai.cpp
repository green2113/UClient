#if defined(CONF_UCLIENT_DEV_BUILD)
#include "gores_ai.h"

#include <base/hash.h>
#include <base/io.h>
#include <base/log.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/map.h>
#include <engine/shared/config.h>
#include <engine/storage.h>

#include <game/client/gameclient.h>
#include <game/client/prediction/entities/character.h>
#include <game/client/uclient_base.h>
#include <game/collision.h>
#include <game/gamecore.h>
#include <game/layers.h>
#include <game/map/render_map.h>
#include <game/mapbugs.h>
#include <game/mapitems.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <queue>
#include <span>
#include <utility>
#include <vector>

class CGoresAI::CRun
{
public:
	enum
	{
		REALTIME = 1,
		PLAN,
		HYBRID,
		SPEEDRUN,
		DRAG_NEAR = 5,
		DRAG_ID = 6,
	};
	CRun(CGameWorld &World, int ClientId, int Mode, IStorage *pStorage, SHA256_DIGEST MapHash, IMap *pMap, int RoundStartTick, bool Replan = false, bool Started = false, int DragTarget = -1) :
		m_Server(World), m_pCollision(World.Collision()), m_ClientId(ClientId), m_Mode(Mode),
		m_pMap(pMap), m_RoundStartTick(RoundStartTick), m_DragTarget(DragTarget), m_Started(Started), m_pStorage(pStorage), m_MapHash(MapHash), m_Replan(Replan) {}
	bool Started() const { return m_Started; }
	bool Dragging() const { return m_DragTarget >= 0; }
	int DragTarget() const { return m_DragTarget; }
	bool LocalRaceFinished() const { return m_LocalRaceFinished; }
	bool TargetRaceFinished() const { return m_TargetRaceFinished; }
	void MarkRaceFinish(int ClientId)
	{
		if(ClientId == m_ClientId)
			m_LocalRaceFinished = true;
		if(ClientId == m_DragTarget)
			m_TargetRaceFinished = true;
	}
	bool BuildRoute();
	const char *Decide(int Tick, CNetObj_PlayerInput &Input, const CNetObj_PlayerInput *pPending, const CNetObj_DDNetCharacter *pSnapshot = nullptr);
	void StoreInput(CNetObj_PlayerInput &Input);
#if defined(CONF_HEADLESS_CLIENT)
	static void TestMap(IStorage *pStorage, const char *pPath, int Mode, int DelayAfter = 0, int SpawnNumber = 0, bool Replan = false, int Push = 0, int DragTarget = -1);
#endif

	CGameWorld &m_Server;
	const CCollision *m_pCollision;
	int m_ClientId;
	const int m_Mode;
	int m_LastTick = -1;
	CNetObj_PlayerInput m_Input{};
	int m_Decisions = 0;
	int64_t m_TotalTime = 0;
	int64_t m_MaxTime = 0;
	vec2 m_LastServerPos{};

private:
	struct CTileInfo
	{
		bool m_Blocked;
		bool m_Freeze;
		bool m_Death;
		bool m_Start;
		bool m_Finish;
		bool m_Unfreeze = false;
		unsigned char m_TeleIn = 0;
		unsigned char m_TeleOut = 0;
		unsigned char m_Restrictions = 0;
		int m_ToStart = -1;
		int m_ToFinish = -1;
	};
	std::vector<CTileInfo> m_vTileStorage;
	std::span<CTileInfo> m_vTiles; // The join simulation borrows the planner's route.
	bool m_HasTeleports = false;
	bool m_AllowFreezePass = false;
	IMap *m_pMap = nullptr;
	int m_RoundStartTick = 0;
	int m_DragTarget = -1;
	bool m_LocalRaceFinished = false;
	bool m_TargetRaceFinished = false;
	bool m_TargetCrossedFinish = false;
	struct CQuadHazard
	{
		int m_Tile = 0;
		bool m_Animated = false;
		int m_PosEnv = -1;
		int m_PosEnvOffset = 0;
		vec2 m_aLocal[5]{};
	};
	struct CLaserHazard
	{
		vec2 m_Pos{};
		float m_Rotation = 0.0f;
		float m_AngularSpeed = 0.0f;
		int m_Length = 0;
		int m_Speed = 0;
		int m_CurveLength = 0;
	};
	std::vector<CQuadHazard> m_vQuads;
	std::vector<CLaserHazard> m_vLasers;
	mutable int m_HazardTick = -1;
	mutable std::vector<std::array<vec2, 5>> m_vHazardQuadPoints;
	mutable std::vector<vec2> m_vHazardLaserEnds;
	int m_LastServerTick = -1;
	bool m_Started = false;
	bool m_TargetingFinish = false;
	float m_BestDistance = std::numeric_limits<float>::infinity();
	int m_ProgressTick = -1;
	vec2 m_BestPos{};
	CGameWorld m_Root;
	CGameWorld m_Branch;
	CGameWorld m_Trial;
	struct CFrame
	{
		CNetObj_PlayerInput m_Action;
		vec2 m_Pos;
	};
	struct CRaceCost
	{
		int m_Ticks = 0;
		float m_Distance = 0;

		void Advance(vec2 From, vec2 To, bool CrossedStart)
		{
			if(CrossedStart)
				*this = {};
			else
			{
				++m_Ticks;
				m_Distance += distance(From, To);
			}
		}
		bool operator<(const CRaceCost &Other) const
		{
			return m_Ticks != Other.m_Ticks ? m_Ticks < Other.m_Ticks : m_Distance < Other.m_Distance;
		}
	};
	struct CPath
	{
		CGameWorld m_World;
		std::vector<CFrame> m_vFrames;
		CRaceCost m_Cost;
		bool m_Started = false;
		float m_Score = 0;
		float m_AirJumpCost = 0;
	};
	std::vector<std::unique_ptr<CPath>> m_vPaths;
	std::vector<std::unique_ptr<CPath>> m_vNext;
	std::unique_ptr<CPath> m_pBestPrefix;
	std::vector<CFrame> m_vPlan;
	std::vector<CFrame> m_vFastest;
	CRaceCost m_FastestCost;
	bool m_Optimizing = false;
	bool m_LayerFinished = false;
	// -1: partial path, 0: finish, positive: numbered teleport entrance.
	int m_PlanGoal = -1;
	vec2 m_PlanOrigin{};
	bool m_PlanStarted = false;
	bool m_AdjustingOrigin = false;
	int m_WaitTick = -1;
	int m_PlayTick = -1;
	int m_RetryTick = -1;
	int m_RecoveryTick = -1;
	int m_RejoinIndex = 0;
	const char *m_pReplanReason = "no active plan";
	static constexpr int PATH_STEP = 6;
	static constexpr int FLIGHT_TICKS = 60;
	static constexpr int EXIT_TICKS = 2 * PATH_STEP;
	static constexpr int MAX_BACKTRACKS = 30;
	static constexpr int MAX_PLAN_TICKS = 300 * SERVER_TICK_SPEED;
	// Never persist fire counters, player flags or weapon selections.
	struct CStoredFrame
	{
		int m_X, m_Y, m_Direction, m_Jump, m_Hook, m_TargetX, m_TargetY;
	};
	IStorage *m_pStorage;
	SHA256_DIGEST m_MapHash;
	bool m_Replan;
	char m_aCachePath[192]{};
	std::vector<CFrame> m_vCached;
	bool m_ExactSpawn = false;
	int m_CacheStart = -1;
	int m_CacheAttempts = 0;
	bool m_CacheStarted = false;
	std::unique_ptr<CRun> m_pJoin;
	std::vector<CFrame> m_vReplay;
	void LoadPlan(const CNetObj_PlayerInput &Input);
	void SavePlan() const;
	bool ReplayPlan(CPath &Path, const CNetObj_PlayerInput &Input, int64_t Deadline);
	void TryReturnToOrigin(const CNetObj_PlayerInput &Input);
	void ResetSearch();
	int m_Backtracks = 0;
	size_t m_ReplayUntil = 0;
	vec2 m_Obstacle{};
	int m_FlightDir = 0;
	bool LiveCorrections() const { return m_Mode == HYBRID || m_Mode == SPEEDRUN || Dragging(); }
	void HoldTargetInput(CGameWorld &World) const;
	bool TargetFinished(CGameWorld &World) const;
	bool Walkable(int Index) const;
	bool CanMove(int From, int To) const;
	float Remaining(vec2 Pos, bool Started) const;
	float PartnerRemaining(vec2 Pos, bool Started) const;
	float ClearanceCost(vec2 Pos, vec2 Vel) const;
	float ControlCost(const CNetObj_PlayerInput &Previous, const CNetObj_PlayerInput &Action) const;
	int FindTeleport(vec2 From, vec2 To, int Ticks, vec2 &Entrance, vec2 &Exit) const;
	const char *Trace(vec2 From, vec2 To, bool &Started, bool &Finished, bool Observed) const;
	void LoadHazards();
	void EvalQuad(const CQuadHazard &Quad, int GameTick, vec2 *pPoints) const;
	vec2 LaserEnd(const CLaserHazard &Laser, int GameTick) const;
	const char *HazardAt(vec2 Pos, int GameTick) const;
	bool Step(CGameWorld &World, const CNetObj_PlayerInput &Action, bool &Started, bool &Finished, bool Segment = false, bool KeepPartner = true) const;
	void Copy(CGameWorld &World, CGameWorld &Source) const;
	std::vector<CNetObj_PlayerInput> Actions(CGameWorld &World, const CNetObj_PlayerInput &Input, float AngleOffset) const;
	float AirJumpCost(CGameWorld &Source, const CCharacterCore &End, float PreviousCost) const;
	void BeginPlan(CGameWorld &World, bool Started);
	bool Backtrack();
	bool TryFlight(CGameWorld &Source, const CNetObj_PlayerInput &Input, std::vector<CFrame> &vFlight, int64_t Deadline, const vec2 *pPlannedEnd = nullptr);
	float LaunchBonus(const CNetObj_PlayerInput &Action, bool Started);
	void RankSpeedrunPaths();
	bool ExpandPath(CPath &Path, const CNetObj_PlayerInput &Input, int64_t Deadline);
	void KeepPrefix(std::unique_ptr<CPath> &pPath);
	const char *AdvancePlan(const CNetObj_PlayerInput &Input, int64_t Deadline);
	bool CommitNextStep();
	bool TrackPlan(int Index, bool Started, CNetObj_PlayerInput &Input, int64_t Deadline);
	bool HybridInput(int Tick, bool Started, CNetObj_PlayerInput &Input, int64_t Deadline);
	bool DragInput(bool Started, CNetObj_PlayerInput &Input, int64_t Deadline);
	const char *PlanOrPlay(int Tick, CNetObj_PlayerInput &Input, int64_t Deadline);
};

void CGoresAI::CRun::LoadHazards()
{
	m_vQuads.clear();
	m_vLasers.clear();
	if(!m_pMap)
		return;

	auto AddLaser = [&](vec2 Pos, int Index, auto EntityAt) {
		if(Index < ENTITY_LASER_FAST_CCW || Index > ENTITY_LASER_FAST_CW)
			return;
		int Ind = Index - ENTITY_LASER_STOP;
		int SideMul = 0;
		if(Ind < 0)
		{
			Ind = -Ind;
			SideMul = 1;
		}
		else if(Ind > 0)
			SideMul = -1;
		float AngularSpeed = 0.0f;
		if(Ind == 1)
			AngularSpeed = pi / 360;
		else if(Ind == 2)
			AngularSpeed = pi / 180;
		else if(Ind == 3)
			AngularSpeed = pi / 90;
		AngularSpeed *= SideMul;
		const int aDx[] = {0, 1, 1, 1, 0, -1, -1, -1};
		const int aDy[] = {1, 1, 0, -1, -1, -1, 0, 1};
		const int TileX = (int)(Pos.x / 32.0f);
		const int TileY = (int)(Pos.y / 32.0f);
		for(int Side = 0; Side < 8; ++Side)
		{
			int LengthIndex = 0;
			int LengthDist = 0;
			for(int Dist = 1; Dist <= 8; ++Dist)
			{
				const int Candidate = EntityAt(TileX + Dist * aDx[Side], TileY + Dist * aDy[Side]);
				if(Candidate >= ENTITY_LASER_SHORT && Candidate <= ENTITY_LASER_LONG)
				{
					LengthIndex = Candidate;
					LengthDist = Dist;
					break;
				}
			}
			if(!LengthIndex)
				continue;
			CLaserHazard Laser;
			Laser.m_Pos = Pos;
			Laser.m_Rotation = pi / 4 * Side;
			Laser.m_AngularSpeed = AngularSpeed;
			Laser.m_Length = 32 * 3 + 32 * (LengthIndex - ENTITY_LASER_SHORT) * 3;
			Laser.m_CurveLength = Laser.m_Length;
			const int CurveIndex = EntityAt(TileX + (LengthDist + 1) * aDx[Side], TileY + (LengthDist + 1) * aDy[Side]);
			if(CurveIndex >= ENTITY_LASER_C_SLOW && CurveIndex <= ENTITY_LASER_C_FAST)
			{
				Laser.m_Speed = 1 + (CurveIndex - ENTITY_LASER_C_SLOW) * 2;
				Laser.m_CurveLength = Laser.m_Length;
			}
			else if(CurveIndex >= ENTITY_LASER_O_SLOW && CurveIndex <= ENTITY_LASER_O_FAST)
			{
				Laser.m_Speed = 1 + (CurveIndex - ENTITY_LASER_O_SLOW) * 2;
				Laser.m_CurveLength = 0;
			}
			m_vLasers.push_back(Laser);
		}
	};

	int GroupsStart, LayersStart, GroupsNum, LayersNum;
	m_pMap->GetType(MAPITEMTYPE_GROUP, &GroupsStart, &GroupsNum);
	m_pMap->GetType(MAPITEMTYPE_LAYER, &LayersStart, &LayersNum);
	for(int GroupIndex = 0; GroupIndex < GroupsNum; ++GroupIndex)
	{
		const auto *pGroup = static_cast<CMapItemGroup *>(m_pMap->GetItem(GroupsStart + GroupIndex));
		if(!pGroup)
			continue;
		for(int LayerIndex = 0; LayerIndex < pGroup->m_NumLayers; ++LayerIndex)
		{
			const auto *pLayer = static_cast<CMapItemLayer *>(m_pMap->GetItem(LayersStart + pGroup->m_StartLayer + LayerIndex));
			if(!pLayer)
				continue;
			if(pLayer->m_Type == LAYERTYPE_QUADS)
			{
				const auto *pQuadsLayer = reinterpret_cast<const CMapItemLayerQuads *>(pLayer);
				char aName[30];
				if(!IntsToStr(pQuadsLayer->m_aName, std::size(pQuadsLayer->m_aName), aName, sizeof(aName)))
					continue;
				int Tile = 0;
				if(!str_comp(aName, "QFr"))
					Tile = TILE_FREEZE;
				else if(!str_comp(aName, "QUnFr"))
					Tile = TILE_UNFREEZE;
				else if(!str_comp(aName, "QDeath"))
					Tile = TILE_DEATH;
				else
					continue;
				const auto *pQuads = static_cast<const CQuad *>(m_pMap->GetDataSwapped(pQuadsLayer->m_Data));
				if(!pQuads)
					continue;
				for(int QuadIndex = 0; QuadIndex < pQuadsLayer->m_NumQuads; ++QuadIndex)
				{
					CQuadHazard Quad;
					Quad.m_Tile = Tile;
					Quad.m_PosEnv = pQuads[QuadIndex].m_PosEnv;
					Quad.m_PosEnvOffset = pQuads[QuadIndex].m_PosEnvOffset;
					Quad.m_Animated = Quad.m_PosEnv >= 0;
					for(int Point = 0; Point < 5; ++Point)
						Quad.m_aLocal[Point] = vec2(fx2f(pQuads[QuadIndex].m_aPoints[Point].x), fx2f(pQuads[QuadIndex].m_aPoints[Point].y));
					std::swap(Quad.m_aLocal[2], Quad.m_aLocal[3]);
					m_vQuads.push_back(Quad);
				}
			}
			else if(pLayer->m_Type == LAYERTYPE_TILES)
			{
				const auto *pTilemap = reinterpret_cast<const CMapItemLayerTilemap *>(pLayer);
				const auto *pTiles = static_cast<const CTile *>(m_pMap->GetDataSwapped(pTilemap->m_Data));
				if(!pTiles || pTilemap->m_Width <= 0 || pTilemap->m_Height <= 0)
					continue;
				auto EntityAt = [&](int x, int y) {
					if(x < 0 || y < 0 || x >= pTilemap->m_Width || y >= pTilemap->m_Height)
						return 0;
					const int TileIndex = pTiles[y * pTilemap->m_Width + x].m_Index;
					return TileIndex >= ENTITY_OFFSET ? TileIndex - ENTITY_OFFSET : 0;
				};
				for(int y = 0; y < pTilemap->m_Height; ++y)
					for(int x = 0; x < pTilemap->m_Width; ++x)
						AddLaser(vec2(x * 32.0f + 16.0f, y * 32.0f + 16.0f), EntityAt(x, y), EntityAt);
			}
		}
	}

	if(const CSwitchTile *pSwitch = m_pCollision->SwitchLayer())
	{
		const int Width = m_pCollision->GetWidth();
		const int Height = m_pCollision->GetHeight();
		auto EntityAt = [&](int x, int y) {
			if(x < 0 || y < 0 || x >= Width || y >= Height)
				return 0;
			const int Type = pSwitch[y * Width + x].m_Type;
			return Type >= ENTITY_OFFSET ? Type - ENTITY_OFFSET : 0;
		};
		for(int y = 0; y < Height; ++y)
			for(int x = 0; x < Width; ++x)
				AddLaser(m_pCollision->GetPos(y * Width + x), EntityAt(x, y), EntityAt);
	}

	if(!m_vQuads.empty() || !m_vLasers.empty())
		log_info("gores_ai", "Hazards: %d quads, %d lasers", (int)m_vQuads.size(), (int)m_vLasers.size());
}

void CGoresAI::CRun::EvalQuad(const CQuadHazard &Quad, int GameTick, vec2 *pPoints) const
{
	vec2 Offset(0.0f, 0.0f);
	float Angle = 0.0f;
	if(Quad.m_Animated && m_pMap)
	{
		int EnvelopeStart, EnvelopeNum;
		m_pMap->GetType(MAPITEMTYPE_ENVELOPE, &EnvelopeStart, &EnvelopeNum);
		if(Quad.m_PosEnv >= 0 && Quad.m_PosEnv < EnvelopeNum)
		{
			const auto *pItem = static_cast<CMapItemEnvelope *>(m_pMap->GetItem(EnvelopeStart + Quad.m_PosEnv));
			if(pItem && pItem->m_NumPoints > 0)
			{
				CMapBasedEnvelopePointAccess EnvelopePoints(m_pMap);
				EnvelopePoints.SetPointsRange(pItem->m_StartPoint, pItem->m_NumPoints);
				if(EnvelopePoints.NumPoints() > 0)
				{
					const double Time = (double)(GameTick - m_RoundStartTick + 1) / (double)SERVER_TICK_SPEED + Quad.m_PosEnvOffset / 1000.0;
					ColorRGBA Result(0.0f, 0.0f, 0.0f, 0.0f);
					CRenderMap::RenderEvalEnvelope(&EnvelopePoints, std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::duration<double>(Time)), Result, 3);
					Offset = vec2(Result.r, Result.g);
					Angle = Result.b / 360.0f * pi * 2.0f;
				}
			}
		}
	}
	for(int i = 0; i < 5; ++i)
		pPoints[i] = Offset + Quad.m_aLocal[i];
	if(Angle != 0.0f)
	{
		for(int i = 0; i < 4; ++i)
		{
			const vec2 Relative = pPoints[i] - pPoints[4];
			pPoints[i] = vec2(Relative.x * std::cos(Angle) - Relative.y * std::sin(Angle), Relative.x * std::sin(Angle) + Relative.y * std::cos(Angle)) + pPoints[4];
		}
	}
}

vec2 CGoresAI::CRun::LaserEnd(const CLaserHazard &Laser, int GameTick) const
{
	const int Interval = std::max(1, (int)((float)SERVER_TICK_SPEED * 0.15f));
	const float TickLen = (float)SERVER_TICK_SPEED * 0.15f;
	int Steps = 1;
	if(GameTick > m_RoundStartTick)
		Steps += GameTick / Interval - m_RoundStartTick / Interval;
	float Rotation = Laser.m_Rotation + Laser.m_AngularSpeed * TickLen * Steps;
	Rotation = std::fmod(Rotation, pi * 2.0f);
	if(Rotation < 0.0f)
		Rotation += pi * 2.0f;
	float Curve = (float)Laser.m_CurveLength;
	float LengthL = 0.0f;
	int Speed = Laser.m_Speed;
	for(int Step = 0; Step < Steps && Speed != 0; ++Step)
	{
		if((Curve >= Laser.m_Length && Speed > 0) || (Curve <= 0 && Speed < 0))
			Speed = -Speed;
		Curve += Speed * TickLen + LengthL;
		LengthL = 0.0f;
		if(Curve > Laser.m_Length)
		{
			LengthL = Curve - Laser.m_Length;
			Curve = (float)Laser.m_Length;
		}
		else if(Curve < 0.0f)
		{
			LengthL = Curve;
			Curve = 0.0f;
		}
	}
	const vec2 Direction = vec2(std::sin(Rotation), std::cos(Rotation));
	const vec2 Next = Laser.m_Pos + normalize(Direction) * Curve;
	vec2 To = Next;
	m_pCollision->IntersectNoLaser(Laser.m_Pos, Next, &To, nullptr);
	return To;
}

const char *CGoresAI::CRun::HazardAt(vec2 Pos, int GameTick) const
{
	auto Inside = [](vec2 P, vec2 T0, vec2 T1, vec2 T2, vec2 T3) {
		auto Left = [](vec2 A, vec2 B, vec2 Point) {
			return (B.x - A.x) * (Point.y - A.y) - (B.y - A.y) * (Point.x - A.x) >= 0.0f;
		};
		return Left(T0, T1, P) && Left(T1, T3, P) && Left(T3, T2, P) && Left(T2, T0, P);
	};
	const float Radius = CCharacterCore::PhysicalSize() / 2.0f;
	const vec2 aProbe[] = {Pos, Pos + vec2(Radius, 0), Pos + vec2(-Radius, 0), Pos + vec2(0, Radius), Pos + vec2(0, -Radius)};
	if(m_HazardTick != GameTick)
	{
		m_HazardTick = GameTick;
		m_vHazardQuadPoints.resize(m_vQuads.size());
		for(size_t i = 0; i < m_vQuads.size(); ++i)
			EvalQuad(m_vQuads[i], GameTick, m_vHazardQuadPoints[i].data());
		m_vHazardLaserEnds.resize(m_vLasers.size());
		for(size_t i = 0; i < m_vLasers.size(); ++i)
			m_vHazardLaserEnds[i] = LaserEnd(m_vLasers[i], GameTick);
	}
	for(size_t QuadIndex = 0; QuadIndex < m_vQuads.size(); ++QuadIndex)
	{
		const CQuadHazard &Quad = m_vQuads[QuadIndex];
		if(Quad.m_Tile == TILE_UNFREEZE)
			continue;
		const auto &aPoints = m_vHazardQuadPoints[QuadIndex];
		for(vec2 Probe : aProbe)
		{
			if(!Inside(Probe, aPoints[0], aPoints[1], aPoints[3], aPoints[2]))
				continue;
			return Quad.m_Tile == TILE_DEATH ? "Death quad" : "Freeze quad";
		}
	}
	for(size_t LaserIndex = 0; LaserIndex < m_vLasers.size(); ++LaserIndex)
	{
		const CLaserHazard &Laser = m_vLasers[LaserIndex];
		const vec2 To = m_vHazardLaserEnds[LaserIndex];
		const vec2 Delta = To - Laser.m_Pos;
		const float LenSq = dot(Delta, Delta);
		float T = 0.0f;
		if(LenSq > 0.0f)
			T = std::clamp(dot(Pos - Laser.m_Pos, Delta) / LenSq, 0.0f, 1.0f);
		if(distance(Pos, Laser.m_Pos + Delta * T) <= Radius)
			return "Freeze laser";
	}
	return nullptr;
}

bool CGoresAI::CRun::BuildRoute()
{
	LoadHazards();
	const int Width = m_pCollision->GetWidth();
	const int Height = m_pCollision->GetHeight();
	if(Width <= 0 || Height <= 0 || Width > 4 * 1024 * 1024 / Height)
		return false;
	std::array<std::vector<int>, 256> avEntrances;
	m_vTileStorage.resize(Width * Height);
	m_vTiles = m_vTileStorage;
	for(int i = 0; i < Width * Height; ++i)
	{
		const int Game = m_pCollision->GetTileIndex(i);
		const int Front = m_pCollision->GetFrontTileIndex(i);
		auto Has = [Game, Front](int Tile) { return Game == Tile || Front == Tile; };
		const bool Freeze = Has(TILE_FREEZE);
		const bool DeepOrLive = Has(TILE_DFREEZE) || Has(TILE_LFREEZE);
		const bool Blocked = Has(TILE_SOLID) || Has(TILE_NOHOOK) || Has(TILE_DEATH) || DeepOrLive ||
			m_pCollision->IsCheckTeleport(i) || m_pCollision->IsCheckEvilTeleport(i) || m_pCollision->GetSwitchType(i);
		m_vTiles[i] = {Blocked, Freeze && !Blocked, Has(TILE_DEATH), Has(TILE_START), Has(TILE_FINISH),
			(Has(TILE_UNFREEZE) || Has(TILE_DUNFREEZE) || Has(TILE_LUNFREEZE)) && !Blocked};
		if(!Blocked)
			m_vTiles[i].m_Restrictions = m_pCollision->GetMoveRestrictions(m_pCollision->GetPos(i));
		const int Number = std::max(m_pCollision->IsTeleport(i), m_pCollision->IsEvilTeleport(i));
		if(Number && !m_vTiles[i].m_Blocked)
			avEntrances[Number].push_back(i);
	}
	for(int Number = 1; Number < (int)avEntrances.size(); ++Number)
	{
		if(avEntrances[Number].empty())
			continue;
		const auto &vExits = m_Server.Collision()->TeleOuts(Number - 1);
		if(vExits.empty())
			continue; // The server ignores an entrance without an exit.
		m_HasTeleports = true;
		for(int i : avEntrances[Number])
			m_vTiles[i].m_TeleIn = Number;
		for(vec2 Exit : vExits)
			m_vTiles[m_pCollision->GetPureMapIndex(Exit)].m_TeleOut = Number;
	}

	// Four neighbours prevent diagonal shortcuts through touching corners.
	// Flood the finish first so an isolated start cannot attract the player.
	auto Flood = [&]() {
		for(auto &Tile : m_vTiles)
			Tile.m_ToStart = Tile.m_ToFinish = -1;
		for(bool Finish : {true, false})
		{
			std::priority_queue<std::pair<int, int>, std::vector<std::pair<int, int>>, std::greater<>> Queue;
			std::array<bool, 256> aLinked{};
			auto Cost = Finish ? &CTileInfo::m_ToFinish : &CTileInfo::m_ToStart;
			for(int i = 0; i < Width * Height; ++i)
			{
				auto &Tile = m_vTiles[i];
				if(Walkable(i) && (Finish ? Tile.m_Finish : Tile.m_Start && Tile.m_ToFinish >= 0))
				{
					Tile.*Cost = 0;
					Queue.push({0, i});
				}
			}
			while(!Queue.empty())
			{
				const auto [CurrentCost, i] = Queue.top();
				Queue.pop();
				if(CurrentCost != m_vTiles[i].*Cost)
					continue;
				auto Visit = [&](int j, bool ViaTeleport = false) {
					// Reverse search: a tee can walk INTO an entrance, never out
					// of it into a neighbouring tile instead of teleporting.
					if(!ViaTeleport && (m_vTiles[j].m_TeleIn || !CanMove(j, i)))
						return;
					if(!Walkable(j))
						return;
					// Freeze is passable only when needed, and costs more than air
					// so the route prefers corridors over cutting through freeze walls.
					const int NextCost = CurrentCost + (m_vTiles[j].m_Freeze ? 12 : 1);
					if(m_vTiles[j].*Cost < 0 || NextCost < m_vTiles[j].*Cost)
					{
						m_vTiles[j].*Cost = NextCost;
						Queue.push({NextCost, j});
					}
				};
				const int Number = m_vTiles[i].m_TeleOut;
				if(Number && !aLinked[Number])
				{
					// The first reachable exit has minimum cost. The server
					// chooses the actual exit, so only plan up to the entrance.
					aLinked[Number] = true;
					for(int Entrance : avEntrances[Number])
						Visit(Entrance, true);
				}
				if(i % Width > 0)
					Visit(i - 1);
				if(i % Width + 1 < Width)
					Visit(i + 1);
				if(i >= Width)
					Visit(i - Width);
				if(i + Width < Width * Height)
					Visit(i + Width);
			}
		}
	};
	m_AllowFreezePass = false;
	Flood();
	const bool StartReachesFinish = std::any_of(m_vTiles.begin(), m_vTiles.end(), [](const CTileInfo &Tile) {
		return Tile.m_Start && Tile.m_ToFinish >= 0;
	});
	if(!StartReachesFinish)
	{
		// Some Gores maps require sliding through freeze and leaving on unfreeze.
		m_AllowFreezePass = true;
		Flood();
		log_info("gores_ai", "No freeze-free route; allowing freeze pass");
	}
	const auto *pChar = m_Server.GetCharacterById(m_ClientId);
	if(!pChar)
		return false;
	m_LastServerPos = pChar->Core()->m_Pos;
	m_LastServerTick = m_Server.GameTick();
	return std::isfinite(Remaining(m_LastServerPos, m_Started));
}

void CGoresAI::CRun::LoadPlan(const CNetObj_PlayerInput &Input)
{
	if(Dragging())
		return;
	// Plan and hybrid share inputs. Speedrun must not skip its second pass
	// just because a regular plan exists for the same spawn.
	char aMap[SHA256_MAXSTRSIZE], aTune[SHA256_MAXSTRSIZE], aPrefix[160];
	sha256_str(m_MapHash, aMap, sizeof(aMap));
	sha256_str(sha256(m_Server.GlobalTuning(), sizeof(CTuningParams)), aTune, sizeof(aTune));
	str_format(aPrefix, sizeof(aPrefix), "%s_%s_%s_%d_%d_", m_Mode == SPEEDRUN ? "s2" : "v1", aMap, aTune, g_Config.m_SvFreezeDelay, m_Started);
	str_format(m_aCachePath, sizeof(m_aCachePath), "uclient/gores/%s%d_%d.plan", aPrefix, round_to_int(m_PlanOrigin.x), round_to_int(m_PlanOrigin.y));
	if(m_Replan)
		return;

	IOHANDLE File = m_pStorage->OpenFile(m_aCachePath, IOFLAG_READ, IStorage::TYPE_SAVE);
	m_ExactSpawn = File != nullptr;
	if(!File)
	{
		struct CSearch
		{
			const char *m_pPrefix;
			char m_aPath[192];
		} Search{aPrefix, {}};
		m_pStorage->ListDirectory(IStorage::TYPE_SAVE, "uclient/gores", [](const char *pName, int IsDir, int, void *pUser) {
			auto &Match = *static_cast<CSearch *>(pUser);
			if(IsDir || !str_startswith(pName, Match.m_pPrefix) || !str_endswith(pName, ".plan"))
				return 0;
			str_format(Match.m_aPath, sizeof(Match.m_aPath), "uclient/gores/%s", pName);
			return 1;
		}, &Search);
		if(!Search.m_aPath[0])
			return;
		File = m_pStorage->OpenFile(Search.m_aPath, IOFLAG_READ, IStorage::TYPE_SAVE);
		if(!File)
			return;
	}
	std::vector<CStoredFrame> vFrames;
	const int64_t Size = io_length(File);
	if(Size > 0 && Size <= (int64_t)sizeof(CStoredFrame) * MAX_PLAN_TICKS && Size % sizeof(CStoredFrame) == 0)
	{
		vFrames.resize(Size / sizeof(CStoredFrame));
		if(io_read(File, vFrames.data(), (unsigned)Size) != Size)
			vFrames.clear();
	}
	io_close(File);
	m_vCached.reserve(vFrames.size());
	for(const auto &Frame : vFrames)
	{
		if(Frame.m_X < 0 || Frame.m_X >= m_pCollision->GetWidth() * 32 || Frame.m_Y < 0 || Frame.m_Y >= m_pCollision->GetHeight() * 32 ||
			Frame.m_Direction < -1 || Frame.m_Direction > 1 || Frame.m_Jump < 0 || Frame.m_Jump > 1 || Frame.m_Hook < 0 || Frame.m_Hook > 1 ||
			Frame.m_TargetX < -1000 || Frame.m_TargetX > 1000 || Frame.m_TargetY < -1000 || Frame.m_TargetY > 1000)
		{
			m_vCached.clear();
			break;
		}
		auto Action = Input;
		Action.m_Direction = Frame.m_Direction;
		Action.m_Jump = Frame.m_Jump;
		Action.m_Hook = Frame.m_Hook;
		Action.m_TargetX = Frame.m_TargetX;
		Action.m_TargetY = Frame.m_TargetY;
		m_vCached.push_back({Action, vec2(Frame.m_X, Frame.m_Y)});
	}
	if(m_vCached.empty())
		log_info("gores_ai", "Invalid plan cache; planning again");
}

void CGoresAI::CRun::SavePlan() const
{
	if(Dragging())
		return;
	std::vector<CStoredFrame> vFrames;
	vFrames.reserve(m_vPlan.size());
	for(const auto &Frame : m_vPlan)
	{
		const auto &Action = Frame.m_Action;
		vFrames.push_back({round_to_int(Frame.m_Pos.x), round_to_int(Frame.m_Pos.y), Action.m_Direction,
			Action.m_Jump, Action.m_Hook, Action.m_TargetX, Action.m_TargetY});
	}
	m_pStorage->CreateFolder("uclient", IStorage::TYPE_SAVE);
	m_pStorage->CreateFolder("uclient/gores", IStorage::TYPE_SAVE);
	char aTemp[208];
	str_format(aTemp, sizeof(aTemp), "%s.tmp", m_aCachePath);
	IOHANDLE File = m_pStorage->OpenFile(aTemp, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(File)
	{
		const unsigned Size = (unsigned)(vFrames.size() * sizeof(CStoredFrame));
		const bool Written = io_write(File, vFrames.data(), Size) == Size;
		if(io_close(File) == 0 && Written && m_pStorage->RenameFile(aTemp, m_aCachePath, IStorage::TYPE_SAVE))
		{
			log_info("gores_ai", "Saved plan (%d inputs)", (int)vFrames.size());
			return;
		}
		m_pStorage->RemoveFile(aTemp, IStorage::TYPE_SAVE);
	}
	log_warn("gores_ai", "Could not save plan");
}

bool CGoresAI::CRun::ReplayPlan(CPath &Path, const CNetObj_PlayerInput &Input, int64_t Deadline)
{
	// A different spawn needs a new approach. Try splicing the cached tail
	// onto a nearby search node moving in the same direction.
	if(m_CacheStart < 0)
	{
		if(m_ExactSpawn)
			m_CacheStart = 0;
		else
		{
			if(Path.m_vFrames.size() > 10 * SERVER_TICK_SPEED)
				return false;
			const auto &Core = *Path.m_World.GetCharacterById(m_ClientId)->Core();
			float Best = 8.0f;
			for(int i = 2; i < std::min((int)m_vCached.size(), 10 * SERVER_TICK_SPEED); ++i)
			{
				const vec2 Pos = m_vCached[i - 1].m_Pos;
				const float Error = distance(Core.m_Pos, Pos) + 3 * distance(Core.m_Vel, Pos - m_vCached[i - 2].m_Pos);
				if(Error < Best && Path.m_vFrames.size() + m_vCached.size() - i <= MAX_PLAN_TICKS)
				{
					m_CacheStart = i;
					Best = Error;
				}
			}
			if(m_CacheStart < 0)
				return false;
		}
		Copy(m_Branch, Path.m_World);
		m_CacheStarted = Path.m_Started;
		if(!m_ExactSpawn)
		{
			// Run the normal hybrid controller on a private world. Record the
			// corrections so even plan-only playback can repeat this approach.
			m_pJoin = std::make_unique<CRun>(m_Branch, m_ClientId, HYBRID, m_pStorage, m_MapHash, m_pMap, m_RoundStartTick, false, Path.m_Started, m_DragTarget);
			m_pJoin->m_vTiles = m_vTiles;
			m_pJoin->m_HasTeleports = m_HasTeleports;
			m_pJoin->m_AllowFreezePass = m_AllowFreezePass;
			m_pJoin->m_vQuads = m_vQuads;
			m_pJoin->m_vLasers = m_vLasers;
			m_pJoin->m_vPlan = m_vCached;
			m_pJoin->m_PlanGoal = m_vTiles[m_pCollision->GetPureMapIndex(m_vCached.back().m_Pos)].m_TeleIn;
			m_pJoin->m_PlayTick = m_Branch.GameTick() + 1 - m_CacheStart;
			m_pJoin->m_LastServerTick = m_Branch.GameTick();
			m_pJoin->m_LastServerPos = m_Branch.GetCharacterById(m_ClientId)->Core()->m_Pos;
		}
	}
	// Replay in the current prediction world, across ticks if necessary.
	// Accept only a full crossing of the finish or a valid teleport entrance.
	while(true)
	{
		if(time_get_impl() >= Deadline)
			return false;
		const int Tick = m_Branch.GameTick() + 1;
		const int Index = m_pJoin ? Tick - m_pJoin->m_PlayTick : (int)m_vReplay.size();
		if(Index < 0 || Index >= (int)m_vCached.size() || Path.m_vFrames.size() + m_vReplay.size() >= MAX_PLAN_TICKS)
			break;
		auto Action = m_vCached[Index].m_Action;
		if(m_pJoin)
		{
			if(m_pJoin->m_PlayTick < 0)
				break;
			Action = Input;
			const char *pError = m_pJoin->Decide(Tick, Action, nullptr);
			if(pError || m_pJoin->m_PlanGoal < 0)
				break;
			m_pJoin->StoreInput(Action);
		}
		bool Goal = false;
		if(!Step(m_Branch, Action, m_CacheStarted, Goal, true))
			break;
		const vec2 Pos = m_Branch.GetCharacterById(m_ClientId)->Core()->m_Pos;
		if(distance(Pos, m_vCached[Index].m_Pos) > 64.0f)
			break;
		m_vReplay.push_back({Action, Pos});
		if(Goal)
		{
			m_vPlan = Path.m_vFrames;
			m_vPlan.insert(m_vPlan.end(), m_vReplay.begin(), m_vReplay.end());
			m_PlanGoal = m_vTiles[m_pCollision->GetPureMapIndex(Pos)].m_TeleIn;
			log_info("gores_ai", "Loaded plan: %d new inputs, %d cached inputs", (int)Path.m_vFrames.size(), (int)m_vReplay.size());
			return true;
		}
	}
	m_pJoin.reset();
	if(m_ExactSpawn || ++m_CacheAttempts >= 8)
	{
		m_vCached.clear();
		log_info("gores_ai", "Cached trajectory changed; planning again");
	}
	m_CacheStart = -1;
	m_vReplay.clear();
	return false;
}

bool CGoresAI::CRun::Walkable(int Index) const
{
	const auto &Tile = m_vTiles[Index];
	return !Tile.m_Blocked && (m_AllowFreezePass || !Tile.m_Freeze);
}

bool CGoresAI::CRun::CanMove(int From, int To) const
{
	const int Width = m_pCollision->GetWidth();
	const bool Horizontal = From / Width == To / Width;
	const int Direction = Horizontal ? (From < To ? CANTMOVE_RIGHT : CANTMOVE_LEFT) : (From < To ? CANTMOVE_DOWN : CANTMOVE_UP);
	return !(m_vTiles[From].m_Restrictions & Direction);
}

float CGoresAI::CRun::Remaining(vec2 Pos, bool Started) const
{
	const int i = m_pCollision->GetPureMapIndex(Pos);
	const int Width = m_pCollision->GetWidth();
	auto Cost = Started ? &CTileInfo::m_ToFinish : &CTileInfo::m_ToStart;
	const int Steps = m_vTiles[i].*Cost;
	if(Steps < 0)
		return std::numeric_limits<float>::infinity();
	if(Steps == 0)
		return 0;
	if(m_vTiles[i].m_TeleIn)
		return Steps * 32.0f;
	// Include sub-tile progress so braking and short hook pulls are visible.
	float Best = Steps * 32.0f;
	for(int j : {i - 1, i + 1, i - Width, i + Width})
	{
		if(j >= 0 && j < (int)m_vTiles.size() && m_vTiles[j].*Cost >= 0 &&
			std::abs(i % Width - j % Width) <= 1 && CanMove(i, j))
			Best = std::min(Best, m_vTiles[j].*Cost * 32.0f + distance(Pos, m_pCollision->GetPos(j)));
	}
	return Best;
}

float CGoresAI::CRun::PartnerRemaining(vec2 Pos, bool Started) const
{
	const float Direct = Remaining(Pos, Started);
	if(std::isfinite(Direct))
		return Direct;
	// Freeze is allowed for the partner, but freeze tiles are outside the
	// walking route. Measure from the nearest reachable tile instead.
	const int Width = m_pCollision->GetWidth();
	const int Height = m_pCollision->GetHeight();
	const int Index = m_pCollision->GetPureMapIndex(Pos);
	if(Index < 0 || Index >= (int)m_vTiles.size())
		return Direct;
	auto Cost = Started ? &CTileInfo::m_ToFinish : &CTileInfo::m_ToStart;
	float Best = std::numeric_limits<float>::infinity();
	const int Col = Index % Width;
	const int Row = Index / Width;
	for(int y = std::max(0, Row - 6); y <= std::min(Height - 1, Row + 6); ++y)
	{
		for(int x = std::max(0, Col - 6); x <= std::min(Width - 1, Col + 6); ++x)
		{
			const int Next = y * Width + x;
			if(m_vTiles[Next].*Cost < 0)
				continue;
			Best = std::min(Best, m_vTiles[Next].*Cost * 32.0f + distance(Pos, m_pCollision->GetPos(Next)));
		}
	}
	return Best;
}

float CGoresAI::CRun::ClearanceCost(vec2 Pos, vec2 Vel) const
{
	if(m_Mode == REALTIME)
		return 0.0f;
	const int Width = m_pCollision->GetWidth();
	const int Index = m_pCollision->GetPureMapIndex(Pos);
	const vec2 Offset = Pos - m_pCollision->GetPos(Index);
	auto Axis = [&](int Col, int Size, int Stride, float Delta, float Speed) {
		auto Gap = [&](int Dir) {
			for(int n = 1; n <= 3 && Col + Dir * n >= 0 && Col + Dir * n < Size; ++n)
			{
				const auto &Tile = m_vTiles[Index + Dir * n * Stride];
				if(Tile.m_Freeze || Tile.m_Death)
					return n * 32.0f - 16.0f - Dir * Delta;
				if(Tile.m_Blocked)
					break;
			}
			return 128.0f;
		};
		const float Low = Gap(-1);
		const float High = Gap(1);
		// Start braking before the edge, but don't penalize parallel motion.
		const float Approach = std::min(64.0f, std::abs(Speed) * 4.0f);
		float Cost = std::max(0.0f, 12.0f + Approach - (Speed < 0 ? Low : High));
		if(Low + High <= 96.0f)
			Cost += 0.25f * std::max(0.0f, std::abs(High - Low) - 12.0f);
		return Cost;
	};
	return Axis(Index % Width, Width, 1, Offset.x, Vel.x) +
		Axis(Index / Width, m_pCollision->GetHeight(), Width, Offset.y, Vel.y);
}

float CGoresAI::CRun::ControlCost(const CNetObj_PlayerInput &Previous, const CNetObj_PlayerInput &Action) const
{
	if(m_Mode == REALTIME)
		return 0.0f;
	float Cost = Previous.m_Direction * Action.m_Direction < 0 ? 4.0f : 0.0f;
	if(Previous.m_Hook != Action.m_Hook)
		Cost += 3.0f;
	return Cost;
}

int CGoresAI::CRun::FindTeleport(vec2 From, vec2 To, int Ticks, vec2 &Entrance, vec2 &Exit) const
{
	if(!m_HasTeleports || Ticks <= 0 || From == To)
		return 0;

	// Snapshots can skip both the entrance and the exact exit centre. Match
	// a nearby pair by number, not just a large displacement on the map.
	const int Width = m_pCollision->GetWidth();
	const int Height = m_pCollision->GetHeight();
	const int Radius = std::clamp(Ticks, 1, 8);
	const int Start = m_pCollision->GetPureMapIndex(From);
	const int End = m_pCollision->GetPureMapIndex(To);
	auto Nearby = [&](int Center, auto Visit) {
		for(int y = std::max(0, Center / Width - Radius); y <= std::min(Height - 1, Center / Width + Radius); ++y)
			for(int x = std::max(0, Center % Width - Radius); x <= std::min(Width - 1, Center % Width + Radius); ++x)
				Visit(y * Width + x);
	};
	std::array<int, 256> aIn{};
	Nearby(Start, [&](int i) {
		const int Number = m_vTiles[i].m_TeleIn;
		if(Number && (!aIn[Number] || distance(From, m_pCollision->GetPos(i)) < distance(From, m_pCollision->GetPos(aIn[Number] - 1))))
			aIn[Number] = i + 1;
	});
	int Found = 0;
	float Best = distance(From, To);
	Nearby(End, [&](int i) {
		const int Number = m_vTiles[i].m_TeleOut;
		if(!Number || !aIn[Number])
			return;
		const vec2 In = m_pCollision->GetPos(aIn[Number] - 1);
		const vec2 Out = m_pCollision->GetPos(i);
		const float Travel = distance(From, In) + distance(Out, To);
		if(Travel < Best)
		{
			Best = Travel;
			Found = Number;
			Entrance = In;
			Exit = Out;
		}
	});
	return Found;
}

const char *CGoresAI::CRun::Trace(vec2 From, vec2 To, bool &Started, bool &Finished, bool Observed) const
{
	if(To.x < 0 || To.y < 0 || To.x >= m_pCollision->GetWidth() * 32 || To.y >= m_pCollision->GetHeight() * 32)
		return "Outside map bounds";
	auto Visit = [&](int Index, bool Endpoint) -> const char * {
		const auto &Tile = m_vTiles[Index];
		Started |= Tile.m_Start;
		Finished |= Started && Tile.m_Finish;
		// A line between snapshots is not the path taken by the hook swing.
		// Only the server can confirm a freeze. Still reject future crossings.
		if(Tile.m_Freeze && !m_AllowFreezePass)
		{
			if(Observed || (!Endpoint && Index == m_pCollision->GetPureMapIndex(From)))
				return nullptr;
			return "Predicted freeze tile";
		}
		if(Tile.m_Death)
			return "Death tile";
		return Tile.m_Blocked ? "Blocked or unsupported tile" : nullptr;
	};
	for(int Index : m_pCollision->GetMapIndices(From, To))
		if(const char *pError = Visit(Index, false))
			return pError;
	if(const char *pError = Visit(m_pCollision->GetPureMapIndex(To), true))
		return pError;
	const float Offset = CCharacterCore::PhysicalSize() / 3.0f;
	for(float x : {-Offset, Offset})
		for(float y : {-Offset, Offset})
		{
			const auto &Tile = m_vTiles[m_pCollision->GetPureMapIndex(To + vec2(x, y))];
			if(Tile.m_Death)
				return "Character edge on death tile";
			Started |= Tile.m_Start;
			Finished |= Started && Tile.m_Finish;
		}
	return nullptr;
}

void CGoresAI::CRun::Copy(CGameWorld &World, CGameWorld &Source) const
{
	World.CopyWorldClean(&Source);
	World.m_pFastPractice = nullptr;
	World.m_LocalClientId = m_ClientId;
	World.m_WorldConfig.m_PredictEvents = false;
	World.m_WorldConfig.m_PredictFreeze = 1;
	World.m_WorldConfig.m_PredictTiles = true;
	World.m_WorldConfig.m_PredictDDRace = true;
}

void CGoresAI::CRun::HoldTargetInput(CGameWorld &World) const
{
	if(!Dragging())
		return;
	auto *pTarget = World.GetCharacterById(m_DragTarget);
	if(!pTarget)
		return;
	// The other player's next input is unknown. Keep the last seen input for
	// this short prediction, then resync from the snapshot on the next tick.
	pTarget->OnDirectInput(pTarget->LatestInput());
}

bool CGoresAI::CRun::TargetFinished(CGameWorld &World) const
{
	if(!Dragging() || m_TargetRaceFinished || m_TargetCrossedFinish)
		return true;
	auto *pTarget = World.GetCharacterById(m_DragTarget);
	if(!pTarget)
		return false;
	const int Index = m_pCollision->GetPureMapIndex(pTarget->Core()->m_Pos);
	return Index >= 0 && Index < (int)m_vTiles.size() && m_vTiles[Index].m_Finish;
}

bool CGoresAI::CRun::Step(CGameWorld &World, const CNetObj_PlayerInput &Action, bool &Started, bool &Finished, bool Segment, bool KeepPartner) const
{
	auto *pChar = World.GetCharacterById(m_ClientId);
	const vec2 From = pChar->Core()->m_Pos;
	vec2 PartnerFrom = From;
	if(Dragging())
	{
		if(auto *pTarget = World.GetCharacterById(m_DragTarget))
			PartnerFrom = pTarget->Core()->m_Pos;
	}
	pChar->OnDirectInput(&Action);
	HoldTargetInput(World);
	++World.m_GameTick;
	pChar->OnPredictedInput(&Action);
	if(Dragging())
	{
		if(auto *pTarget = World.GetCharacterById(m_DragTarget))
			pTarget->OnPredictedInput(pTarget->LatestInput());
	}
	World.Tick();
	pChar = World.GetCharacterById(m_ClientId);
	if(!pChar || pChar->Core()->m_DeepFrozen || pChar->Core()->m_LiveFrozen)
		return false;
	if(pChar->m_FreezeTime > 0 && !m_AllowFreezePass)
		return false;
	// Client prediction does not apply DDRace teleporters. The spawn shaft on
	// this map leaves only through an evil teleporter, so simulate that here.
	bool Teleported = false;
	const int MapIndex = m_pCollision->GetPureMapIndex(pChar->Core()->m_Pos);
	const int TeleNumber = std::max(m_pCollision->IsTeleport(MapIndex), m_pCollision->IsEvilTeleport(MapIndex));
	if(TeleNumber)
	{
		const auto &vExits = const_cast<CCollision *>(m_pCollision)->TeleOuts(TeleNumber - 1);
		if(!vExits.empty())
		{
			CCharacterCore Core = pChar->GetCore();
			Core.m_Pos = vExits.front();
			if(m_pCollision->IsEvilTeleport(MapIndex))
				Core.m_Vel = vec2(0, 0);
			pChar->SetCore(Core);
			pChar->ResetHook();
			Teleported = true;
		}
	}
	// Tick sets m_PrevPos after teleportation, before deferred movement.
	// Never trace the artificial straight line between separate rooms.
	const vec2 To = pChar->Core()->m_Pos;
	if(Trace(Teleported ? To : pChar->m_PrevPos, To, Started, Finished, false))
		return false;
	if(HazardAt(To, World.GameTick()))
		return false;
	if(Dragging())
	{
		auto *pTarget = World.GetCharacterById(m_DragTarget);
		if(!pTarget)
			return false;
		const int PartnerMap = m_pCollision->GetPureMapIndex(pTarget->Core()->m_Pos);
		const int PartnerTele = std::max(m_pCollision->IsTeleport(PartnerMap), m_pCollision->IsEvilTeleport(PartnerMap));
		bool PartnerTeleported = false;
		if(PartnerTele)
		{
			const auto &vExits = const_cast<CCollision *>(m_pCollision)->TeleOuts(PartnerTele - 1);
			if(!vExits.empty())
			{
				CCharacterCore Core = pTarget->GetCore();
				Core.m_Pos = vExits.front();
				if(m_pCollision->IsEvilTeleport(PartnerMap))
					Core.m_Vel = vec2(0, 0);
				pTarget->SetCore(Core);
				pTarget->ResetHook();
				PartnerTeleported = true;
			}
		}
		if(KeepPartner)
		{
			const int TargetIndex = m_pCollision->GetPureMapIndex(pTarget->Core()->m_Pos);
			if(TargetIndex < 0 || TargetIndex >= (int)m_vTiles.size() || m_vTiles[TargetIndex].m_Death)
				return false;
			if(const char *pHazard = HazardAt(pTarget->Core()->m_Pos, World.GameTick()))
			{
				if(str_comp(pHazard, "Death quad") == 0)
					return false;
			}
			// Freeze is fine. A teleport that sends the partner backward is not.
			if(PartnerTeleported && PartnerRemaining(pTarget->Core()->m_Pos, Started) > PartnerRemaining(PartnerFrom, Started) + 32.0f)
				return false;
		}
	}
	// Stopping on freeze leaves the tee frozen in place until the timer
	// expires, then the same tile freezes it again.
	if(m_AllowFreezePass && pChar->m_FreezeTime > 0 && pChar->IsGrounded() &&
		m_vTiles[m_pCollision->GetPureMapIndex(To)].m_Freeze && length(pChar->Core()->m_Vel) < 1.5f)
		return false;
	if(Segment && m_HasTeleports)
	{
		const auto &Tile = m_vTiles[m_pCollision->GetPureMapIndex(To)];
		if(Tile.m_TeleIn)
		{
			const auto Cost = Started ? &CTileInfo::m_ToFinish : &CTileInfo::m_ToStart;
			const auto &Before = m_vTiles[m_pCollision->GetPureMapIndex(From)];
			// Do not reward reset portals leading back towards spawn.
			if(Tile.*Cost < 0 || Tile.*Cost >= Before.*Cost)
				return false;
			Finished = true;
		}
	}
	return true;
}

std::vector<CNetObj_PlayerInput> CGoresAI::CRun::Actions(CGameWorld &World, const CNetObj_PlayerInput &Input, float AngleOffset) const
{
	auto *pChar = World.GetCharacterById(m_ClientId);
	const auto &Core = *pChar->Core();
	if(pChar->m_FreezeTime > 0 && !m_AllowFreezePass)
	{
		// Freeze ignores direction, jump and hook until an unfreeze tile.
		CNetObj_PlayerInput Action = Input;
		Action.m_Direction = Action.m_Jump = Action.m_Hook = 0;
		return {Action};
	}
	const bool CanJump = !(Core.m_Jumped & 1) && (pChar->IsGrounded() || !(Core.m_Jumped & 2));
	std::vector<CNetObj_PlayerInput> vActions;
	auto Add = [&](vec2 Aim) {
		CNetObj_PlayerInput Action = Input;
		if(Aim != vec2(0, 0))
		{
			Action.m_Hook = 1;
			Action.m_TargetX = round_to_int(Aim.x * 1000);
			Action.m_TargetY = round_to_int(Aim.y * 1000);
		}
		for(int Move : {-1, 1, 0})
			for(int Jump = 0; Jump <= (CanJump ? 1 : 0); ++Jump)
			{
				Action.m_Direction = Move;
				Action.m_Jump = Jump;
				vActions.push_back(Action);
			}
	};
	Add(vec2(0, 0)); // release
	if(Core.m_HookState == HOOK_GRABBED || Core.m_HookState == HOOK_FLYING)
		Add(Core.m_HookDir);
	else if(Core.m_HookState == HOOK_IDLE)
	{
		const float Reach = Core.m_Tuning.m_HookLength;
		auto TryHook = [&](float Ray) {
			const vec2 Aim = direction((Ray + AngleOffset) * pi / 8.0f);
			int Tele = 0;
			if(m_pCollision->IntersectLineTeleHook(Core.m_Pos, Core.m_Pos + Aim * Reach, nullptr, nullptr, &Tele) == TILE_SOLID)
				Add(Aim);
		};
		for(int i = 0; i < 16; ++i)
			TryHook(i);
		if(m_Optimizing)
		{
			// Shallow ceiling pulls build horizontal speed without climbing as far.
			for(float Ray : {8.5f, 9.5f, 14.5f, 15.5f})
				TryHook(Ray);
		}
	}
	if(Dragging() && m_PlayTick >= 0)
	{
		if(auto *pTarget = World.GetCharacterById(m_DragTarget))
		{
			const vec2 Aim = pTarget->Core()->m_Pos - Core.m_Pos;
			if(length(Aim) > 1.0f && length(Aim) <= Core.m_Tuning.m_HookLength)
				Add(Aim);
		}
	}
	return vActions;
}

float CGoresAI::CRun::AirJumpCost(CGameWorld &Source, const CCharacterCore &End, float PreviousCost) const
{
	// Landing or refilling jumps clears the exhausted bit. Otherwise keep the
	// cost across search stages so an early jump doesn't look free later.
	if(!(End.m_Jumped & 2))
		return 0.0f;
	auto *pChar = Source.GetCharacterById(m_ClientId);
	const auto &Start = *pChar->Core();
	if((Start.m_Jumped & 2) || pChar->IsGrounded())
		return PreviousCost;

	// In hybrid mode a descent alone isn't a reason to spend the last jump.
	// A verified crossing bypasses this heuristic entirely.
	const float FallSpeed = std::clamp(Start.m_Vel.y, 0.0f, 8.0f);
	return (m_Mode == REALTIME ? 0.0f : 48.0f) + 96.0f * (1.0f - FallSpeed / 8.0f);
}

void CGoresAI::CRun::TryReturnToOrigin(const CNetObj_PlayerInput &Input)
{
	// A short shove along a platform rarely needs a new hook trajectory.
	// Test the walk back, then validate the combined inputs with ReplayPlan.
	auto *pChar = m_Server.GetCharacterById(m_ClientId);
	const vec2 Pos = pChar->Core()->m_Pos;
	if(!pChar->IsGrounded() || Pos.y != m_PlanOrigin.y || m_PlanStarted != m_Started ||
		std::abs(Pos.x - m_PlanOrigin.x) > 256.0f)
		return;
	std::vector<CFrame> vWalk;
	// Quantized movement can overshoot by a pixel. Try coasting earlier
	// or later before falling back to the full join search.
	for(float Brake : {1.0f, 0.5f, 1.5f, 2.0f})
	{
		Copy(m_Trial, m_Server);
		vWalk.clear();
		bool Started = m_Started;
		bool Goal = false;
		auto Action = Input;
		for(int i = 0; i < SERVER_TICK_SPEED; ++i)
		{
			auto *pTee = m_Trial.GetCharacterById(m_ClientId);
			const auto &Core = *pTee->Core();
			if(!pTee->IsGrounded() || pTee->m_FreezeTime > 0)
				break;
			if(Core.m_Pos == m_PlanOrigin && length(Core.m_Vel) < 0.01f)
			{
				m_vCached.insert(m_vCached.begin(), vWalk.begin(), vWalk.end());
				m_ExactSpawn = true;
				log_info("gores_ai", "Returning to plan origin in %d inputs", (int)vWalk.size());
				return;
			}
			const float Dx = m_PlanOrigin.x - Core.m_Pos.x;
			const bool Coast = std::abs(Dx) <= Brake * std::abs(Core.m_Vel.x);
			Action.m_Direction = Coast ? 0 : Dx > 0 ? 1 : -1;
			if(!Step(m_Trial, Action, Started, Goal, true) || Goal || Started != m_Started)
				break;
			vWalk.push_back({Action, m_Trial.GetCharacterById(m_ClientId)->Core()->m_Pos});
		}
	}
}

void CGoresAI::CRun::ResetSearch()
{
	m_vPaths.clear();
	m_vNext.clear();
	m_vFastest.clear();
	m_Optimizing = false;
	m_LayerFinished = false;
	m_pBestPrefix.reset();
	m_ReplayUntil = 0;
	m_Backtracks = 0;
	m_FlightDir = 0;
	m_pJoin.reset();
	m_vReplay.clear();
	m_vCached.clear();
	m_ExactSpawn = false;
	m_CacheStart = -1;
	m_CacheAttempts = 0;
	m_PlanGoal = -1;
}

void CGoresAI::CRun::BeginPlan(CGameWorld &World, bool Started)
{
	m_PlanGoal = -1;
	m_PlanOrigin = World.GetCharacterById(m_ClientId)->Core()->m_Pos;
	m_PlanStarted = Started;
	if(m_Mode != REALTIME && m_PlayTick < 0 && &World != &m_Root)
		Copy(m_Root, World); // Stable replay origin while the server keeps ticking.
	auto pPath = std::make_unique<CPath>();
	Copy(pPath->m_World, World);
	pPath->m_Started = Started;
	m_vPaths.push_back(std::move(pPath));
}

bool CGoresAI::CRun::Backtrack()
{
	// Only rewind speculative inputs. Never try to undo a move sent to the server.
	if(m_Mode == REALTIME || m_PlayTick >= 0 || !m_pBestPrefix || m_Backtracks >= MAX_BACKTRACKS)
		return false;
	const auto &vFrames = m_pBestPrefix->m_vFrames;
	const int Seconds = 1 + m_Backtracks++ % 3;
	const size_t Rewind = (Seconds * SERVER_TICK_SPEED + PATH_STEP - 1) / PATH_STEP * PATH_STEP;
	m_ReplayUntil = vFrames.size() > Rewind ? vFrames.size() - Rewind : 0;
	m_Obstacle = vFrames.back().m_Pos;
	const vec2 Approach = vFrames[vFrames.size() > 2 * PATH_STEP ? vFrames.size() - 2 * PATH_STEP : 0].m_Pos;
	const float Dx = m_Obstacle.x - Approach.x;
	m_FlightDir = Dx > 8.0f ? 1 : Dx < -8.0f ? -1 : 0;

	auto pPath = std::make_unique<CPath>();
	Copy(pPath->m_World, m_Root);
	pPath->m_Started = m_PlanStarted;
	pPath->m_vFrames.reserve(m_ReplayUntil);
	m_vPaths.push_back(std::move(pPath));
	log_info("gores_ai", "Hybrid: backtrack %d/%d, retrying %d ticks before (%.0f, %.0f)",
		m_Backtracks, MAX_BACKTRACKS, (int)(vFrames.size() - m_ReplayUntil), m_Obstacle.x, m_Obstacle.y);
	return true;
}

bool CGoresAI::CRun::TryFlight(CGameWorld &Source, const CNetObj_PlayerInput &Input, std::vector<CFrame> &vFlight, int64_t Deadline, const vec2 *pPlannedEnd)
{
	auto *pChar = Source.GetCharacterById(m_ClientId);
	const auto &Core = *pChar->Core();
	if(m_AllowFreezePass || pChar->IsGrounded() || Core.m_Vel.y < 0 || std::abs(Core.m_Vel.x) < 4.0f)
		return false;

	// Find the top of the freeze shelf, in either direction.
	const int Dir = Core.m_Vel.x > 0 ? 1 : -1;
	const int Width = m_pCollision->GetWidth();
	const int Height = m_pCollision->GetHeight();
	const int Index = m_pCollision->GetPureMapIndex(Core.m_Pos);
	const int X = Index % Width;
	int Row = Index / Width + 1;
	for(; Row < Height && Row <= Index / Width + 16; ++Row)
	{
		if(m_vTiles[Row * Width + X].m_Blocked)
			break;
	}
	if(Row >= Height || Row > Index / Width + 16)
		return false;
	auto Freeze = [&](int Col, int Y) { return Col >= 0 && Col < Width && m_vTiles[Y * Width + Col].m_Freeze; };
	if(!Freeze(X, Row))
		return false;
	int Edge = X;
	const float Speed = std::max(std::abs(Core.m_Vel.x), (float)Core.m_Tuning.m_HookDragSpeed);
	const int MaxSpan = (int)(Speed * FLIGHT_TICKS / 32.0f) + 1;
	while(Freeze(Edge, Row) && std::abs(Edge - X) <= MaxSpan)
		Edge += Dir;
	if(Edge < 0 || Edge >= Width || m_vTiles[Row * Width + Edge].m_Blocked)
		return false;
	int Back = X;
	while(std::abs(Edge - Back) < 6 && Freeze(Back - Dir, Row))
		Back -= Dir;
	if(std::abs(Edge - Back) < 6)
		return false;
	const vec2 FarSide = m_pCollision->GetPos(Row * Width + Edge);
	// Compare at the edge, not the airborne endpoint: the extra height
	// gained by a late jump can temporarily increase the route distance.
	if(Remaining(FarSide, true) >= Remaining(Core.m_Pos, true))
		return false;

	// Follow the outer contour down the face of the shelf. Lower steps can
	// extend past the top edge, but a distant floor need not be crossed.
	std::array<float, FLIGHT_TICKS> aTargetX;
	aTargetX[0] = FarSide.x + Dir * 48.0f;
	int Depth = 1;
	int Lip = Edge - Dir;
	for(; Depth < FLIGHT_TICKS && Row + Depth < Height; ++Depth)
	{
		const int Y = Row + Depth;
		if(!Freeze(Lip, Y) && !Freeze(Lip + Dir, Y))
		{
			if(!Freeze(Lip - Dir, Y))
				break;
			Lip -= Dir;
		}
		while(Freeze(Lip + Dir, Y) && std::abs(Lip - X) <= MaxSpan)
			Lip += Dir;
		const float Target = Lip * 32.0f + 16.0f + Dir * 80.0f;
		aTargetX[Depth] = Dir * std::max(Dir * aTargetX[Depth - 1], Dir * Target);
	}
	auto Cleared = [&](vec2 Pos) {
		const int Below = std::clamp((int)(Pos.y / 32.0f) - Row + 3, 0, Depth - 1);
		return (Pos.x - aTargetX[Below]) * Dir >= 0;
	};
	if(pPlannedEnd && Cleared(*pPlannedEnd))
		return false;

	// Crossing the lip is not enough. Keep the actual safe exit inputs and
	// their final world, trying braking as well as carrying the speed through.
	auto CheckExit = [&]() {
		const size_t Count = vFlight.size();
		for(int Move : {Dir, 0, -Dir})
		{
			if(time_get_impl() >= Deadline)
				break;
			Copy(m_Branch, m_Trial);
			vFlight.resize(Count);
			auto Action = Input;
			Action.m_Direction = Move;
			Action.m_Hook = Action.m_Jump = 0;
			bool Started = true;
			bool Goal = false;
			for(int i = 0; i < EXIT_TICKS; ++i)
			{
				if(!Step(m_Branch, Action, Started, Goal, true) || Goal)
					break;
				vFlight.push_back({Action, m_Branch.GetCharacterById(m_ClientId)->Core()->m_Pos});
			}
			if(vFlight.size() == Count + EXIT_TICKS && Cleared(vFlight.back().m_Pos) && std::isfinite(Remaining(vFlight.back().m_Pos, true)))
			{
				Copy(m_Trial, m_Branch);
				return true;
			}
		}
		vFlight.resize(Count);
		return false;
	};

	auto Try = [&](int JumpTick, int HookTick, float Slope) {
		Copy(m_Trial, Source);
		vFlight.clear();
		bool Started = true;
		bool Goal = false;
		auto Action = Input;
		Action.m_Direction = Dir;
		Action.m_TargetX = Dir * 1000;
		Action.m_TargetY = round_to_int(Slope * 1000.0f);
		for(int i = 0; i < FLIGHT_TICKS; ++i)
		{
			if(i % PATH_STEP == 0 && time_get_impl() >= Deadline)
				return false;
			Action.m_Jump = i == JumpTick;
			Action.m_Hook = HookTick >= 0 && i >= HookTick && i < HookTick + EXIT_TICKS;
			if(!Step(m_Trial, Action, Started, Goal, true) || Goal)
				return false; // Leave finish and teleport handling to the normal planner.
			const vec2 Pos = m_Trial.GetCharacterById(m_ClientId)->Core()->m_Pos;
			vFlight.push_back({Action, Pos});
			if(Cleared(Pos))
				return CheckExit();
		}
		return false;
	};
	if(Try(-1, -1, 0.0f))
		return true;
	const int LastSafe = (int)vFlight.size();
	const bool CanJump = !(Core.m_Jumped & 2);
	if(CanJump)
	{
		for(int Delay : {3, 1, 0, 6, 12})
			if(LastSafe >= Delay && Try(LastSafe - Delay, -1, 0.0f))
				return true;
	}
	// Give the hook time to fly and pull before the predicted collision.
	// This remains available even after the air jump was spent.
	const int HookTick = std::max(0, LastSafe - EXIT_TICKS);
	for(float Slope : {-0.5f, 0.0f, -1.0f, 0.5f})
	{
		if(time_get_impl() >= Deadline)
			break;
		if(Try(-1, HookTick, Slope) || (CanJump && Try(std::max(0, LastSafe - 3), HookTick, Slope)))
			return true;
	}
	return false;
}

float CGoresAI::CRun::LaunchBonus(const CNetObj_PlayerInput &Action, bool Started)
{
	if(!m_FlightDir)
		return 0.0f;
	const auto &Core = *m_Trial.GetCharacterById(m_ClientId)->Core();
	const float Ahead = (Core.m_Pos.x - m_Obstacle.x) * m_FlightDir;
	const float Reach = std::max(32.0f, (float)Core.m_Tuning.m_HookLength);
	if(Ahead < -2 * Reach || Ahead > Reach || std::abs(Core.m_Pos.y - m_Obstacle.y) > 2 * Reach)
		return 0.0f;

	// A shorter route to the lip can be a dead end. Value horizontal speed
	// and upward momentum before launch, then fade the bias past the obstacle.
	const float Fade = std::clamp(1.0f - Ahead / Reach, 0.0f, 1.0f);
	const float Forward = std::clamp(Core.m_Vel.x * m_FlightDir, -10.0f, 20.0f);
	const float Lift = std::clamp(-Core.m_Vel.y, 0.0f, 16.0f);
	const bool FavorLift = m_Backtracks % 3 == 2;
	float Bonus = (FavorLift ? 8.0f : 14.0f) * Forward + (FavorLift ? 12.0f : 5.0f) * Lift;
	// Only one coast candidate per node. Verify the release with actual map
	// physics; never commit the probe's inputs or assume an unobstructed arc.
	if(!Action.m_Hook && !Action.m_Jump && Action.m_Direction == m_FlightDir && Forward >= (float)Core.m_Tuning.m_AirControlSpeed)
	{
		Copy(m_Branch, m_Trial);
		bool Goal = false;
		bool Crossed = Started;
		const float Before = Remaining(Core.m_Pos, Started);
		for(int i = PATH_STEP; i < FLIGHT_TICKS; ++i)
		{
			if(!Step(m_Branch, Action, Crossed, Goal, true))
				break;
			const vec2 Pos = m_Branch.GetCharacterById(m_ClientId)->Core()->m_Pos;
			if(Goal || Crossed != Started || Before - Remaining(Pos, Started) >= Reach)
			{
				Bonus += Reach * 0.5f;
				break;
			}
		}
	}
	return Fade * Bonus;
}

void CGoresAI::CRun::RankSpeedrunPaths()
{
	// Probe only the shortlist. A fast entry into a corner is useful if we can
	// carry the speed out of it. These extra inputs are never committed.
	constexpr int Horizon = 3 * PATH_STEP;
	for(auto &pPath : m_vNext)
	{
		const auto &Frame = pPath->m_vFrames.back();
		const float Before = Remaining(Frame.m_Pos, pPath->m_Started);
		float Best = 0.0f;
		for(int Hook = 0; Hook <= Frame.m_Action.m_Hook; ++Hook)
		{
			Copy(m_Branch, pPath->m_World);
			auto Action = Frame.m_Action;
			Action.m_Hook = Hook;
			Action.m_Jump = 0;
			bool Started = pPath->m_Started;
			bool Goal = false;
			for(int i = 1; i <= Horizon; ++i)
			{
				if(!Step(m_Branch, Action, Started, Goal, true))
					break;
				if(Goal || Started != pPath->m_Started)
				{
					Best = std::max(Best, Before + (Horizon - i) * 10.0f);
					break;
				}
				if(i % PATH_STEP == 0)
				{
					const auto &Core = *m_Branch.GetCharacterById(m_ClientId)->Core();
					Best = std::max(Best, Before - Remaining(Core.m_Pos, Started));
				}
			}
		}
		pPath->m_Score += 0.45f * std::min(Best, 320.0f);
	}
	std::stable_sort(m_vNext.begin(), m_vNext.end(), [](const auto &a, const auto &b) { return a->m_Score > b->m_Score; });
	m_vNext.resize(32);
}

bool CGoresAI::CRun::ExpandPath(CPath &Path, const CNetObj_PlayerInput &Input, int64_t Deadline)
{
	const bool Compare = m_Mode == SPEEDRUN && m_PlayTick < 0;
	const bool Racing = m_Optimizing || (m_Mode == SPEEDRUN && m_PlayTick >= 0);
	const auto &Start = *Path.m_World.GetCharacterById(m_ClientId)->Core();
	const vec2 Origin = Start.m_Pos;
	const float Before = Racing ? Remaining(Origin, Path.m_Started) : 0.0f;
	// Keep different landing heights and hook states, not just variations
	// of the fastest trajectory.
	const size_t Width = m_Mode == REALTIME ? 12 : m_Optimizing ? 48 : 32;
	// Try angles between the original rays when extending a stalled prefix.
	const float AngleOffset = m_Backtracks ? (m_Backtracks * 4 % (MAX_BACKTRACKS + 1)) / (float)(MAX_BACKTRACKS + 1) :
		!m_vPlan.empty() && Path.m_vFrames.size() == m_vPlan.size() ? 0.5f : 0.0f;
	for(const auto &Action : Actions(Path.m_World, Input, AngleOffset))
	{
		if(time_get_impl() >= Deadline)
			break;
		Copy(m_Trial, Path.m_World);
		bool Started = Path.m_Started;
		bool Finished = false;
		std::array<CFrame, PATH_STEP> aFrames;
		int Count = 0;
		bool Safe = true;
		float PeakRisk = 0;
		CRaceCost Cost = Path.m_Cost;
		while(Count < PATH_STEP && !Finished)
		{
			const bool WasStarted = Started;
			Safe = Step(m_Trial, Action, Started, Finished, true);
			if(!Safe)
				break;
			const auto &State = *m_Trial.GetCharacterById(m_ClientId)->Core();
			if(Compare)
				Cost.Advance(Count ? aFrames[Count - 1].m_Pos : Origin, State.m_Pos, Started && !WasStarted);
			aFrames[Count++] = {Action, State.m_Pos};
			if(m_Mode != REALTIME)
				PeakRisk = std::max(PeakRisk, ClearanceCost(State.m_Pos, State.m_Vel));
		}
		if(!Safe)
			continue;
		if(Finished && (!Dragging() || m_PlayTick < 0 || TargetFinished(m_Trial)))
		{
			const int Goal = m_vTiles[m_pCollision->GetPureMapIndex(aFrames[Count - 1].m_Pos)].m_TeleIn;
			if(Compare && !m_vFastest.empty())
			{
				// Compare like segments only. A different portal is not a faster finish.
				const int BestGoal = m_vTiles[m_pCollision->GetPureMapIndex(m_vFastest.back().m_Pos)].m_TeleIn;
				if(Goal && Goal != BestGoal)
					continue;
				if(Goal == BestGoal && !(Cost < m_FastestCost))
				{
					m_LayerFinished = true;
					continue;
				}
			}
			auto &vResult = Compare ? m_vFastest : m_vPlan;
			vResult = Path.m_vFrames;
			vResult.insert(vResult.end(), aFrames.begin(), aFrames.begin() + Count);
			if(Compare)
			{
				m_LayerFinished = true;
				m_FastestCost = Cost;
				continue; // Evaluate every action and node in this depth before choosing.
			}
			m_PlanGoal = Goal;
			return true;
		}
		if(m_LayerFinished || (m_Optimizing && Started && Cost.m_Ticks >= m_FastestCost.m_Ticks))
			continue;
		const auto &Core = *m_Trial.GetCharacterById(m_ClientId)->Core();
		const float JumpCost = AirJumpCost(Path.m_World, Core, Path.m_AirJumpCost);
		const auto &Previous = Path.m_vFrames.empty() ? m_Input : Path.m_vFrames.back().m_Action;
		// A swing can clip a freeze edge between otherwise clear block endpoints.
		const float Risk = ClearanceCost(Core.m_Pos, Core.m_Vel);
		const float Left = Remaining(Core.m_Pos, Started);
		const float Clearance = std::max(Risk, 0.5f * PeakRisk);
		float Score = (Started ? 0.0f : -32.0f * m_vTiles.size()) - Left;
		if(Racing)
		{
			// Reward speed gained towards the goal (including hook pulls), not
			// merely having the hook out. Step still rejects unsafe crossings.
			const float Progress = Started == Path.m_Started ? std::clamp(Before - Left, -96.0f, 96.0f) : 0.0f;
			const float Gain = length(Core.m_Vel) - length(Start.m_Vel);
			const float Braking = std::max(0.0f, -Start.m_Vel.x * Action.m_Direction);
			const float Reversal = Previous.m_Direction * Action.m_Direction < 0 ? 10.0f : 0.0f;
			Score += 0.5f * Progress + 2.0f * std::min(Gain, std::max(0.0f, Progress)) - 1.5f * Braking - Reversal;
			Score -= 0.2f * JumpCost + 0.25f * Clearance + 0.025f * Cost.m_Distance;
		}
		else
			Score = Score - JumpCost + LaunchBonus(Action, Started) - Clearance - ControlCost(Previous, Action);
		if(Dragging())
		{
			if(auto *pTarget = m_Trial.GetCharacterById(m_DragTarget))
			{
				Score -= PartnerRemaining(pTarget->Core()->m_Pos, Started);
				if(m_Trial.GetCharacterById(m_ClientId)->Core()->HookedPlayer() == m_DragTarget)
					Score += 24.0f;
			}
			else
				Score -= 10000.0f;
		}
		if(!std::isfinite(Score))
			continue;
		auto Slot = std::find_if(m_vNext.begin(), m_vNext.end(), [&](const auto &pOther) {
			const auto &Other = *pOther->m_World.GetCharacterById(m_ClientId)->Core();
			if(m_Mode != REALTIME && ((Other.m_Jumped ^ Core.m_Jumped) & 2))
				return false; // Keep a branch with an air jump in reserve.
			return Started == pOther->m_Started && Other.m_HookState == Core.m_HookState &&
				distance(Other.m_Pos, Core.m_Pos) < 16 && distance(Other.m_Vel, Core.m_Vel) < 4;
		});
		bool ReserveJump = false;
		if(Slot == m_vNext.end())
		{
			if(m_vNext.size() < Width)
			{
				m_vNext.push_back(std::make_unique<CPath>());
				Slot = m_vNext.end() - 1;
			}
			else
			{
				// Reserve up to four of the 32 slots for tees that can still
				// jump. Distinct states alone don't protect them from eviction.
				auto HasJump = [&](const auto &pPath) { return !(pPath->m_World.GetCharacterById(m_ClientId)->Core()->m_Jumped & 2); };
				const int Available = m_Mode != REALTIME ? (int)std::count_if(m_vNext.begin(), m_vNext.end(), HasJump) : 0;
				ReserveJump = m_Mode != REALTIME && !(Core.m_Jumped & 2) && Available < 4;
				const bool Protect = ReserveJump || (m_Mode != REALTIME && (Core.m_Jumped & 2) && Available <= 4);
				Slot = std::min_element(m_vNext.begin(), m_vNext.end(), [&](const auto &a, const auto &b) {
					if(Protect && HasJump(a) != HasJump(b))
						return !HasJump(a);
					return a->m_Score < b->m_Score;
				});
			}
		}
		CPath &Next = **Slot;
		if(!ReserveJump && !Next.m_vFrames.empty() && Next.m_Score >= Score)
			continue;
		Copy(Next.m_World, m_Trial);
		Next.m_Score = Score;
		Next.m_Cost = Cost;
		Next.m_AirJumpCost = JumpCost;
		Next.m_Started = Started;
		Next.m_vFrames = Path.m_vFrames;
		Next.m_vFrames.insert(Next.m_vFrames.end(), aFrames.begin(), aFrames.end());
	}
	return false;
}

void CGoresAI::CRun::KeepPrefix(std::unique_ptr<CPath> &pPath)
{
	// Rank by actual route progress, independent of the current retry's bonuses.
	// Take ownership only when the search would otherwise discard this world.
	if(pPath->m_vFrames.empty())
		return;
	if(!m_pBestPrefix || (pPath->m_Started && !m_pBestPrefix->m_Started) ||
		(pPath->m_Started == m_pBestPrefix->m_Started &&
			Remaining(pPath->m_vFrames.back().m_Pos, pPath->m_Started) < Remaining(m_pBestPrefix->m_vFrames.back().m_Pos, m_pBestPrefix->m_Started)))
		m_pBestPrefix = std::move(pPath);
}

const char *CGoresAI::CRun::AdvancePlan(const CNetObj_PlayerInput &Input, int64_t Deadline)
{
	const size_t MaxTicks = MAX_PLAN_TICKS;
	if(m_vPlan.size() >= MaxTicks)
		return "Route duration limit reached";
	while(time_get_impl() < Deadline)
	{
		if(m_ReplayUntil)
		{
			// Reconstruct the hook, velocity and jump state within the normal
			// per-tick budget instead of teleporting a stationary tee backwards.
			auto &Path = *m_vPaths.back();
			const auto &Frame = m_pBestPrefix->m_vFrames[Path.m_vFrames.size()];
			const bool WasStarted = Path.m_Started;
			bool Goal = false;
			if(!Step(Path.m_World, Frame.m_Action, Path.m_Started, Goal, true) || Goal)
			{
				m_ReplayUntil = 0;
				return "Could not reconstruct launch state";
			}
			if(m_Mode == SPEEDRUN)
				Path.m_Cost.Advance(Path.m_vFrames.empty() ? m_PlanOrigin : Path.m_vFrames.back().m_Pos, Frame.m_Pos, Path.m_Started && !WasStarted);
			Path.m_vFrames.push_back(Frame);
			if(Path.m_vFrames.size() == m_ReplayUntil)
				m_ReplayUntil = 0;
			continue;
		}
		auto &Path = *m_vPaths.back();
		if(!m_vCached.empty())
		{
			if(ReplayPlan(Path, Input, Deadline))
			{
				m_pBestPrefix.reset();
				m_vPaths.clear();
				m_vNext.clear();
				break;
			}
			if(m_CacheStart >= 0)
				return nullptr;
		}
		if(m_Mode != REALTIME && !m_Optimizing && m_PlayTick < 0 && Path.m_Started && Path.m_vFrames.size() + FLIGHT_TICKS + EXIT_TICKS < MaxTicks)
		{
			std::vector<CFrame> vFlight;
			// As with ExpandPath, finish one bounded node before yielding.
			// Cutting off its candidates mid-flight makes the route depend on CPU load.
			if(TryFlight(Path.m_World, Input, vFlight, Deadline))
			{
				// Retain the exact jump tick, not just a score for a hypothetical flight.
				if(m_Mode == SPEEDRUN)
				{
					vec2 From = Path.m_World.GetCharacterById(m_ClientId)->Core()->m_Pos;
					for(const auto &Frame : vFlight)
					{
						Path.m_Cost.Advance(From, Frame.m_Pos, false);
						From = Frame.m_Pos;
					}
				}
				Copy(Path.m_World, m_Trial);
				Path.m_vFrames.insert(Path.m_vFrames.end(), vFlight.begin(), vFlight.end());
				Path.m_AirJumpCost = 0;
			}
		}
		if(ExpandPath(Path, Input, Deadline))
		{
			m_pBestPrefix.reset();
			m_vPaths.clear();
			m_vNext.clear();
			break;
		}
		if(m_Mode != REALTIME && m_PlayTick < 0)
			KeepPrefix(m_vPaths.back());
		m_vPaths.pop_back();
		if(m_vPaths.empty())
		{
			if(m_LayerFinished)
			{
				if(m_Optimizing)
					break;
				// Keep the verified hybrid result as a ceiling. Search again from
				// the same snapshot with equal-duration layers and no flight skips.
				log_info("gores_ai", "Speedrun baseline: %d ticks, %.1f units", m_FastestCost.m_Ticks, m_FastestCost.m_Distance);
				m_Optimizing = true;
				m_LayerFinished = false;
				m_vNext.clear();
				m_pBestPrefix.reset();
				m_vCached.clear();
				m_Backtracks = m_FlightDir = 0;
				BeginPlan(m_Root, m_PlanStarted);
				continue;
			}
			if(m_vNext.empty())
			{
				if((!m_Optimizing || m_Backtracks < 4) && Backtrack())
					continue;
				return "No surviving paths";
			}
			if(m_vNext.front()->m_vFrames.size() >= MaxTicks)
				return "Route duration limit reached";
			if(m_Optimizing && m_vNext.size() > 32)
				RankSpeedrunPaths();
			m_vPaths.swap(m_vNext);
		}
	}
	return nullptr;
}

bool CGoresAI::CRun::CommitNextStep()
{
	// While moving we cannot wait for the whole search. Commit one constant
	// input block and keep only branches that share it, including a partial layer.
	const size_t Offset = m_vPlan.size();
	const CPath *pBest = nullptr;
	for(const auto *pLayer : {&m_vPaths, &m_vNext})
		for(const auto &pPath : *pLayer)
			if(pPath->m_vFrames.size() > Offset && (!pBest || pPath->m_Score > pBest->m_Score))
				pBest = pPath.get();
	if(!pBest)
		return false;
	const auto First = pBest->m_vFrames.begin() + Offset;
	m_vPlan.insert(m_vPlan.end(), First, First + PATH_STEP);
	for(auto *pLayer : {&m_vPaths, &m_vNext})
	{
		std::erase_if(*pLayer, [&](const auto &pPath) {
			return pPath->m_vFrames.size() <= Offset ||
				mem_comp(&pPath->m_vFrames[Offset].m_Action, &m_vPlan[Offset].m_Action, sizeof(CNetObj_PlayerInput)) != 0;
		});
	}
	if(m_vPaths.empty())
		m_vPaths.swap(m_vNext);
	return true;
}

bool CGoresAI::CRun::TrackPlan(int Index, bool Started, CNetObj_PlayerInput &Input, int64_t Deadline)
{
	// m_Root includes the inputs sent since the last snapshot. Frame i stores
	// the position AFTER input i, so compare against i-1 before choosing i.
	auto *pChar = m_Root.GetCharacterById(m_ClientId);
	const auto &Core = *pChar->Core();
	const bool CanRepair = LiveCorrections() && m_PlanGoal >= 0;
	const int Original = Index;
	auto Expected = [&](int i) { return i == 0 ? m_PlanOrigin : m_vPlan[i - 1].m_Pos; };
	// A fast swing can be several tiles off by clock time but still on the
	// correct arc. Match both position and direction before retiming it.
	if(CanRepair && (m_RecoveryTick >= 0 || distance(Core.m_Pos, Expected(Index)) > 12.0f))
	{
		const int First = std::max(0, Original - 8 - (m_RecoveryTick < 0 ? 0 : m_LastTick - m_RecoveryTick));
		const int Last = std::min((int)m_vPlan.size() - 1, Original + 12);
		float BestMatch = std::numeric_limits<float>::infinity();
		for(int i = First; i <= Last; ++i)
		{
			const vec2 Velocity = m_vPlan[i].m_Pos - Expected(i);
			const float Match = distance(Core.m_Pos, Expected(i)) + 1.5f * distance(Core.m_Vel, Velocity) + std::abs(i - Original);
			if(Match < BestMatch)
			{
				BestMatch = Match;
				Index = i;
			}
		}
	}
	m_RejoinIndex = Index;
	if(distance(Core.m_Pos, Expected(Index)) > (CanRepair ? 96.0f : 32.0f))
	{
		m_pReplanReason = "position outside tracking range";
		return false;
	}

	const bool Gliding = LiveCorrections() && !pChar->IsGrounded() &&
		std::abs(Core.m_Vel.x) >= (float)Core.m_Tuning.m_AirControlSpeed;
	const int Horizon = CanRepair || Gliding ? FLIGHT_TICKS : PATH_STEP;
	const int End = std::min(Index + Horizon, (int)m_vPlan.size());
	const auto &Planned = m_vPlan[Index].m_Action;
	float BestError = std::numeric_limits<float>::infinity();
	auto Best = Planned;
	std::array<CFrame, PATH_STEP> aPatch;
	int PatchSize = 0;
	int UnsafeAfter = -1;
	bool CheckingPlan = true;
	auto Try = [&](const CNetObj_PlayerInput &Action, int Hold) {
		Copy(m_Trial, m_Root);
		bool Crossed = Started;
		bool Goal = false;
		float Error = 0;
		float Risk = 0;
		float LastError = 0;
		float Warning = 0;
		float TailError = 0;
		int Samples = 0;
		vec2 Previous = Core.m_Pos;
		std::array<CFrame, PATH_STEP> aFrames;
		const int Count = std::min(Hold, End - Index);
		for(int i = Index; i < End; ++i)
		{
			// A directional patch must not delay a planned hook release or jump.
			auto Next = i == Index ? Action : m_vPlan[i].m_Action;
			if(i - Index < Count)
				Next.m_Direction = Action.m_Direction;
			if(!Step(m_Trial, Next, Crossed, Goal))
			{
				if(CheckingPlan)
					UnsafeAfter = i - Index + 1;
				// A distant miss on a long glide is a warning, not a reason
				// to drop controls that are still safe in the near term.
				if(CanRepair && i - Index >= PATH_STEP)
				{
					Warning = 12.0f + 24.0f * PATH_STEP / (i - Index);
					break;
				}
				return;
			}
			const auto &Trial = *m_Trial.GetCharacterById(m_ClientId)->Core();
			if(i - Index < Count)
				aFrames[i - Index] = {Next, Trial.m_Pos};
			if(Goal)
			{
				Best = Action;
				BestError = 0;
				PatchSize = 0;
				return;
			}
			// Steer by near-term position and motion. Use the end of the
			// rollout to distinguish a real recovery from a brief overlap.
			const float Offset = distance(Trial.m_Pos, m_vPlan[i].m_Pos);
			if(i >= End - PATH_STEP)
				TailError = std::max(TailError, Offset);
			if(!CanRepair || i - Index < 2 * PATH_STEP)
			{
				LastError = Offset;
				Error += LastError;
				if(CanRepair)
					Error += 2.0f * distance(Trial.m_Pos - Previous, m_vPlan[i].m_Pos - Expected(i));
				Previous = Trial.m_Pos;
				++Samples;
			}
			if(i - Index < (CanRepair ? PATH_STEP : 2 * PATH_STEP))
				Risk = std::max(Risk, ClearanceCost(Trial.m_Pos, Trial.m_Vel));
		}
		Error = Error / Samples + Warning;
		if(CanRepair && LastError > 64.0f)
			return;
		// Clearance is a preference when planning or recovering. Do not
		// steer away from a verified, accurately reproduced trajectory just
		// because it passes close to a freeze tile.
		if(CanRepair && CheckingPlan && UnsafeAfter < 0 && TailError <= 4.0f && LastError <= 12.0f)
		{
			BestError = 0;
			return;
		}
		if(LiveCorrections())
		{
			if(CanRepair && Warning == 0)
				Error += 0.5f * std::min(TailError, 32.0f);
			Error += (CanRepair ? 0.12f : 0.5f) * Risk;
			if(Action.m_Direction != Planned.m_Direction || Action.m_Hook != Planned.m_Hook || Action.m_Jump != Planned.m_Jump)
				Error += CanRepair ? 0.5f * ControlCost(m_Input, Action) + 0.5f : ControlCost(m_Input, Action) + 1.5f;
			if(Gliding && Action.m_Direction * Core.m_Vel.x < 0 && Action.m_Direction != Planned.m_Direction)
				Error += CanRepair ? 2.0f : 6.0f;
			if(Action.m_Hook != Planned.m_Hook || Action.m_Jump != Planned.m_Jump)
				Error += 4.0f;
		}
		if(Error < BestError)
		{
			BestError = Error;
			Best = Action;
			PatchSize = CanRepair && Hold > 1 ? Count : 0;
			std::copy_n(aFrames.begin(), PatchSize, aPatch.begin());
		}
	};
	Try(Planned, 1);
	CheckingPlan = false;
	const float Tolerance = CanRepair ? 3.0f : (LiveCorrections() ? (Gliding ? 7.0f : 4.0f) : 2.0f);
	if(CanRepair && BestError > Tolerance)
	{
		// Try gentle braking and steering first. Test each short bridge against
		// the untouched route after it, not just the next free tile.
		for(int Hold : {1, 3, PATH_STEP})
		{
			for(int Direction : {0, -1, 1})
			{
				if(Direction == Planned.m_Direction || time_get_impl() >= Deadline)
					continue;
				auto Steering = Planned;
				Steering.m_Direction = Direction;
				Try(Steering, Hold);
			}
			if(BestError <= Tolerance)
				break;
		}
	}
	if(BestError > Tolerance)
	{
		for(const auto &Action : Actions(m_Root, Input, 0))
		{
			if(time_get_impl() >= Deadline || BestError == 0)
				break;
			Try(Action, 1);
		}
	}
	if(!std::isfinite(BestError) || (!CanRepair && BestError > 32.0f))
	{
		m_pReplanReason = UnsafeAfter > 0 ? "unsafe predicted movement" : "cannot converge on planned trajectory";
		if(CanRepair && m_RecoveryTick < 0 && UnsafeAfter > 0)
			log_info("gores_ai", "Hybrid: unsafe planned input in %d ticks", UnsafeAfter);
		return false;
	}
	if(CanRepair)
	{
		m_PlayTick += Original - Index;
		std::copy_n(aPatch.begin(), PatchSize, m_vPlan.begin() + Index);
		if(m_RecoveryTick >= 0)
			log_info("gores_ai", "Hybrid: rejoined original plan at input %d after %d ticks", Index, m_LastTick - m_RecoveryTick);
		m_RecoveryTick = -1;
	}
	Best.m_PlayerFlags = Input.m_PlayerFlags;
	Input = Best;
	return true;
}

bool CGoresAI::CRun::DragInput(bool Started, CNetObj_PlayerInput &Input, int64_t Deadline)
{
	auto *pSelf = m_Root.GetCharacterById(m_ClientId);
	auto *pTarget = m_Root.GetCharacterById(m_DragTarget);
	if(!pSelf || !pTarget)
		return false;

	const float StartSelf = Remaining(pSelf->Core()->m_Pos, Started);
	const float StartPartner = PartnerRemaining(pTarget->Core()->m_Pos, Started);
	const float HookReach = pSelf->Core()->m_Tuning.m_HookLength;
	const bool PartnerBehind = StartPartner > StartSelf + 32.0f;
	CNetObj_PlayerInput Best = Input;
	float BestScore = -std::numeric_limits<float>::infinity();

	const int64_t SearchDeadline = Deadline - time_freq() / 500;
	for(const auto &Action : Actions(m_Root, Input, 0.0f))
	{
		if(time_get_impl() >= SearchDeadline)
			break;
		Copy(m_Trial, m_Root);
		bool Crossed = Started;
		bool Goal = false;
		bool Safe = true;
		for(int n = 0; n < 10 && Safe && !Goal; ++n)
			Safe = Step(m_Trial, Action, Crossed, Goal, true);
		if(!Safe)
			continue;
		auto *pEnd = m_Trial.GetCharacterById(m_ClientId);
		auto *pPartner = m_Trial.GetCharacterById(m_DragTarget);
		if(!pEnd || !pPartner)
			continue;
		const vec2 ScoredEnd = pEnd->Core()->m_Pos;
		const vec2 ScoredPartner = pPartner->Core()->m_Pos;
		const bool ScoredCrossed = Crossed;
		const bool ScoredHooked = pEnd->Core()->HookedPlayer() == m_DragTarget;
		// A release can drop the partner after this short window. Keep looking
		// until they land, and reject the action if that landing is freeze.
		for(int n = 0; n < 40 && Safe && !Goal; ++n)
		{
			if(pEnd->IsGrounded() && pPartner->IsGrounded())
				break;
			Safe = Step(m_Trial, Action, Crossed, Goal, true);
			pEnd = m_Trial.GetCharacterById(m_ClientId);
			pPartner = m_Trial.GetCharacterById(m_DragTarget);
			if(!pEnd || !pPartner)
				Safe = false;
		}
		if(!Safe)
			continue;
		auto LandsOnFreeze = [&](vec2 Pos, bool Grounded) {
			if(Grounded || m_AllowFreezePass)
				return false;
			for(int Down = 0; Down <= 192; Down += 16)
			{
				const int Index = m_pCollision->GetPureMapIndex(Pos + vec2(0, (float)Down));
				if(Index < 0 || Index >= (int)m_vTiles.size())
					return false;
				if(m_vTiles[Index].m_Freeze)
					return true;
				if(m_vTiles[Index].m_Blocked)
					return false;
			}
			return false;
		};
		const bool Hooked = pEnd->Core()->m_HookState == HOOK_GRABBED;
		if(!Hooked && LandsOnFreeze(pEnd->Core()->m_Pos, pEnd->IsGrounded()))
			continue;

		const vec2 End = ScoredEnd;
		const float Gap = distance(End, ScoredPartner);
		const float PartnerLeft = PartnerRemaining(ScoredPartner, ScoredCrossed);
		const float SelfLeft = Remaining(End, ScoredCrossed);
		float Score = -2.0f * PartnerLeft - 0.4f * SelfLeft;
		if(PartnerBehind)
			Score -= Gap * 0.8f;
		if(ScoredHooked)
			Score += PartnerBehind || pTarget->m_FreezeTime > 0 ? 120.0f : 40.0f;
		if(PartnerLeft + 4.0f < StartPartner)
			Score += 80.0f;
		if(Gap > HookReach)
			Score -= 200.0f + Gap;
		// Crossing the start line switches Remaining from the start tile to
		// the finish. Without this bonus the search refuses to leave spawn.
		if(ScoredCrossed && !Started)
			Score += 32.0f * m_vTiles.size();
		// Do not abandon a partner who is still behind and reachable.
		if(PartnerBehind && Gap < HookReach && !ScoredHooked &&
			PartnerLeft >= StartPartner - 1.0f && Gap > distance(pSelf->Core()->m_Pos, pTarget->Core()->m_Pos) + 24.0f)
			Score -= 300.0f;
		if(Score > BestScore)
		{
			BestScore = Score;
			Best = Action;
		}
	}
	if(!std::isfinite(BestScore))
	{
		// No scored pull kept both tees safe. First keep the partner off
		// freeze as well; only if that is impossible, save the tee alone.
		for(int Pass = 0; Pass < 2 && !std::isfinite(BestScore); ++Pass)
		{
			const bool KeepPartner = Pass == 0;
			auto vFallback = Actions(m_Root, Input, 0.0f);
			CNetObj_PlayerInput Hold = Input;
			Hold.m_Direction = Hold.m_Jump = Hold.m_Hook = 0;
			vFallback.insert(vFallback.begin(), Hold);
			for(const auto &Action : vFallback)
			{
				// Always judge a short hold, even if the scored search used the tick budget.
				Copy(m_Trial, m_Root);
				bool Crossed = Started;
				bool Goal = false;
				bool Safe = true;
				for(int n = 0; n < 8 && Safe; ++n)
					Safe = Step(m_Trial, Action, Crossed, Goal, true, KeepPartner);
				if(!Safe)
					continue;
				auto *pEnd = m_Trial.GetCharacterById(m_ClientId);
				if(!pEnd)
					continue;
				const bool Hooked = pEnd->Core()->m_HookState == HOOK_GRABBED;
				if(!Hooked && !pEnd->IsGrounded() && !m_AllowFreezePass)
				{
					bool FreezeBelow = false;
					for(int Down = 0; Down <= 192 && !FreezeBelow; Down += 16)
					{
						const int Index = m_pCollision->GetPureMapIndex(pEnd->Core()->m_Pos + vec2(0, (float)Down));
						if(Index < 0 || Index >= (int)m_vTiles.size() || m_vTiles[Index].m_Blocked)
							break;
						FreezeBelow = m_vTiles[Index].m_Freeze;
					}
					if(FreezeBelow)
						continue;
				}
				const float Score = -Remaining(pEnd->Core()->m_Pos, Crossed);
				if(Score > BestScore)
				{
					BestScore = Score;
					Best = Action;
				}
			}
		}
	}
	if(!std::isfinite(BestScore))
		return false;
	Best.m_PlayerFlags = Input.m_PlayerFlags;
	Input = Best;
	return true;
}

bool CGoresAI::CRun::HybridInput(int Tick, bool Started, CNetObj_PlayerInput &Input, int64_t Deadline)
{
	if(m_Root.GameTick() != Tick - 1)
		return false;
	if(LiveCorrections() && Started && m_PlanGoal < 0)
	{
		const int Index = Tick - m_PlayTick;
		const vec2 *pEnd = Index >= 0 && Index < (int)m_vPlan.size() ? &m_vPlan.back().m_Pos : nullptr;
		std::vector<CFrame> vFlight;
		if(TryFlight(m_Root, Input, vFlight, Deadline - time_freq() / 1000, pEnd))
		{
			m_vPaths.clear();
			m_vNext.clear();
			m_vPlan = std::move(vFlight);
			m_PlayTick = Tick;
			m_RetryTick = -1;
			BeginPlan(m_Trial, true);
			m_PlanOrigin = m_Root.GetCharacterById(m_ClientId)->Core()->m_Pos;
			m_vPaths.back()->m_vFrames = m_vPlan;
			Input = m_vPlan.front().m_Action;
			return true;
		}
	}
	if(Tick < m_RetryTick)
		return false;
	auto Recover = [&]() {
		if(!LiveCorrections() || m_PlanGoal < 0)
			return false;
		if(m_RecoveryTick < 0)
		{
			m_RecoveryTick = Tick;
			log_info("gores_ai", "Hybrid: repairing at (%.1f, %.1f), input %d: %s",
				m_LastServerPos.x, m_LastServerPos.y, m_RejoinIndex, m_pReplanReason);
		}
		if(Tick - m_RecoveryTick < SERVER_TICK_SPEED)
			return true; // Use live steering without deleting the remaining plan.
		m_pReplanReason = "could not rejoin within one second";
		return false;
	};
	if(!m_vPlan.empty() && m_vPaths.empty())
	{
		const int Index = Tick - m_PlayTick;
		// A failed extension doesn't invalidate the already verified inputs.
		const int FollowUntil = (int)m_vPlan.size() - (m_Mode == PLAN && m_PlanGoal < 0 ? 2 * PATH_STEP : 0);
		if(Index >= 0 && Index < FollowUntil)
		{
			if(TrackPlan(Index, Started, Input, Deadline))
				return true;
			if(Recover())
				return false;
		}
		else if(m_PlanGoal >= 0 && Index >= (int)m_vPlan.size() && m_Server.GameTick() < m_PlayTick + (int)m_vPlan.size())
			return true; // The finish or teleport input is still in flight.
		else
			m_pReplanReason = m_PlanGoal < 0 ? "safe prefix exhausted" : "goal not confirmed";
		m_RecoveryTick = -1;
		m_vPlan.clear();
	}
	if(m_vPaths.empty())
	{
		log_info("gores_ai", "Replanning from (%.1f, %.1f) while moving: %s", m_LastServerPos.x, m_LastServerPos.y, m_pReplanReason);
		m_PlayTick = Tick;
		BeginPlan(m_Root, Started);
	}
	const int Index = Tick - m_PlayTick;
	// Leave part of the moving search budget for evaluating corrections.
	const char *pError = AdvancePlan(Input, Deadline - time_freq() / 2000);
	if(pError)
	{
		m_vPaths.clear();
		m_vNext.clear();
	}
	while(Index >= (int)m_vPlan.size() && !m_vPaths.empty())
		if(!CommitNextStep())
			break;
	if(Index >= 0 && Index < (int)m_vPlan.size())
	{
		if(TrackPlan(Index, Started, Input, Deadline))
		{
			if(m_PlanGoal > 0)
				log_info("gores_ai", "Plan to teleport %d ready (%d inputs)", m_PlanGoal, (int)m_vPlan.size());
			else if(m_PlanGoal == 0)
				log_info("gores_ai", "New finish plan ready (%d inputs)", (int)m_vPlan.size());
			return true;
		}
		if(Recover())
			return false;
	}
	else
		m_pReplanReason = pError ? pError : "search fell behind playback";

	// The search died out or fell behind. Keep steering in real time and
	// restart from a fresh prediction instead of replaying a stale prefix.
	m_vPaths.clear();
	m_vNext.clear();
	m_vPlan.clear();
	m_PlanGoal = -1;
	m_RecoveryTick = -1;
	m_RetryTick = Tick + PATH_STEP;
	return false;
}

const char *CGoresAI::CRun::PlanOrPlay(int Tick, CNetObj_PlayerInput &Input, int64_t Deadline)
{
	const auto &Core = *m_Server.GetCharacterById(m_ClientId)->Core();
	if(m_PlayTick < 0)
	{
		// The server keeps ticking during planning. Start only from a settled
		// character and send neutral input until the initial search ends.
		if(m_WaitTick < 0)
			m_WaitTick = Tick;
		const int WaitSeconds = m_Mode == REALTIME ? 15 : 60;
		const bool TimedOut = Tick - m_WaitTick >= WaitSeconds * SERVER_TICK_SPEED;
		if(TimedOut && (!LiveCorrections() || m_vPaths.empty()))
			return "Precomputation timed out";
		const bool Settled = length(Core.m_Vel) <= 0.1f && Core.m_HookState == HOOK_IDLE;
		const bool DragReady = Dragging() && Tick - m_WaitTick >= SERVER_TICK_SPEED / 2 && Core.m_HookState == HOOK_IDLE;
		if(m_vPaths.empty())
		{
			if(m_Server.GameTick() < m_WaitTick || (!Settled && !DragReady))
				return nullptr;
			if(m_AdjustingOrigin && !m_vCached.empty())
				TryReturnToOrigin(Input);
			BeginPlan(m_Server, m_Started);
			if(!m_AdjustingOrigin)
				LoadPlan(Input);
		}
		const char *pError = TimedOut ? "Precomputation timed out" : AdvancePlan(Input, Deadline);
		if(!m_vFastest.empty() && (pError || m_vPaths.empty()))
		{
			m_vPlan.swap(m_vFastest);
			ResetSearch();
			m_PlanGoal = m_vTiles[m_pCollision->GetPureMapIndex(m_vPlan.back().m_Pos)].m_TeleIn;
			log_info("gores_ai", "Speedrun selected: %d ticks, %.1f units", m_FastestCost.m_Ticks, m_FastestCost.m_Distance);
			pError = nullptr;
		}
		if(!pError && m_vPlan.empty())
			return nullptr;
		if(!pError && !m_AdjustingOrigin && m_PlanGoal >= 0 && !(m_ExactSpawn && m_CacheStart == 0))
			SavePlan();

		// The search ran from a snapshot. A push must neither interrupt it nor
		// cause its first input to be sent from a different position.
		if((!Settled && !Dragging()) || Core.m_Pos != m_PlanOrigin || m_Started != m_PlanStarted)
		{
			// Reuse the alternate-spawn join search, even if writing the cache
			// failed. Its normal beam search continues if no splice is safe.
			const bool Complete = !pError && m_PlanGoal >= 0;
			ResetSearch();
			if(Complete)
				m_vCached.swap(m_vPlan);
			m_vPlan.clear();
			m_WaitTick = -1;
			m_AdjustingOrigin = true;
			log_info("gores_ai", "Moved while planning; %s from current position", m_vCached.empty() ? "replanning" : "joining completed plan");
			return nullptr;
		}
		if(pError)
		{
			if(!LiveCorrections())
				return pError;
			m_ReplayUntil = 0;
			// Include both layers if the deadline interrupted an expansion.
			for(auto *pLayer : {&m_vPaths, &m_vNext})
			{
				for(auto &pPath : *pLayer)
					KeepPrefix(pPath);
				pLayer->clear();
			}
			if(!m_pBestPrefix)
				return pError;
			m_vPlan = m_pBestPrefix->m_vFrames;
			m_vPaths.push_back(std::move(m_pBestPrefix));
			log_info("gores_ai", "Hybrid: %s; following %d safe inputs and extending the route", pError, (int)m_vPlan.size());
		}
		m_vCached.clear();
		m_vReplay.clear();
		m_pJoin.reset();
		m_PlayTick = Tick;
		if(m_PlanGoal > 0)
			log_info("gores_ai", "Plan to teleport %d ready: %d inputs", m_PlanGoal, (int)m_vPlan.size());
		else if(m_PlanGoal == 0)
			log_info("gores_ai", "Plan ready: %d inputs, %d ticks waiting", (int)m_vPlan.size(), Tick - m_WaitTick);
	}

	// Compare like-for-like ticks, not the latest sent input with a delayed
	// snapshot. Playback never searches for a replacement action.
	const int Observed = m_Server.GameTick() - m_PlayTick;
	const int Count = (int)m_vPlan.size();
	if(Observed >= 0 && Observed < Count && distance(Core.m_Pos, m_vPlan[Observed].m_Pos) > 32.0f)
		return "Left the planned trajectory";
	const int Index = Tick - m_PlayTick;
	if(Index < 0 || Index >= Count + 2 * SERVER_TICK_SPEED)
		return m_PlanGoal > 0 ? "Server did not confirm teleport" : "Plan ended without server finish confirmation";
	if(Index < Count)
	{
		const int Flags = Input.m_PlayerFlags;
		Input = m_vPlan[Index].m_Action;
		Input.m_PlayerFlags = Flags;
	}
	return nullptr;
}

const char *CGoresAI::CRun::Decide(int Tick, CNetObj_PlayerInput &Input, const CNetObj_PlayerInput *pPending, const CNetObj_DDNetCharacter *pSnapshot)
{
	const int64_t Deadline = time_get_impl() + time_freq() / (Dragging() ? 160 : 250); // drag needs both tees
	const auto *pServerChar = m_Server.GetCharacterById(m_ClientId);
	if(!pServerChar)
		return "Missing server character";

	const auto &Core = *pServerChar->Core();
	vec2 Previous = m_LastServerPos;
	const int ElapsedTicks = m_Server.GameTick() - m_LastServerTick;
	m_LastServerTick = m_Server.GameTick();
	m_LastServerPos = Core.m_Pos;
	if(Tick <= m_Server.GameTick() || Tick - m_Server.GameTick() > SERVER_TICK_SPEED)
		return "Input tick out of sync";
	m_LastTick = Tick;
	if(pSnapshot ? pSnapshot->m_FreezeEnd == -1 : Core.m_DeepFrozen)
		return "Deep freeze";
	if(pSnapshot ? (pSnapshot->m_Flags & CHARACTERFLAG_MOVEMENTS_DISABLED) != 0 : Core.m_LiveFrozen)
		return "Live freeze";
	if(!m_AllowFreezePass && (pSnapshot ? pSnapshot->m_FreezeEnd > m_Server.GameTick() : pServerChar->m_FreezeTime > 0))
		return "Character frozen";
	bool Finished = false;
	vec2 Entrance, Exit;
	if(const int Number = FindTeleport(Previous, m_LastServerPos, ElapsedTicks, Entrance, Exit))
	{
		if(const char *pError = Trace(Previous, Entrance, m_Started, Finished, true))
			return pError;
		Previous = Exit;
		m_ProgressTick = -1;
		ResetSearch();
		m_vPlan.clear();
		m_PlayTick = Tick;
		m_RetryTick = -1;
		m_RecoveryTick = -1;
		m_pReplanReason = "teleport arrival";
		log_info("gores_ai", "Teleport %d: arrived at (%.0f, %.0f), planning next segment", Number, Exit.x, Exit.y);
	}
	if(const char *pError = Trace(Previous, m_LastServerPos, m_Started, Finished, true))
		return pError;
	if(Dragging())
	{
		auto *pTarget = m_Server.GetCharacterById(m_DragTarget);
		if(!pTarget)
			return "Drag target missing";
		if(TargetFinished(m_Server))
			m_TargetCrossedFinish = true;
	}
	Input.m_Direction = Input.m_Jump = Input.m_Hook = 0;
	Input.m_WantedWeapon = Input.m_NextWeapon = Input.m_PrevWeapon = 0;
	Input.m_TargetX = 0;
	Input.m_TargetY = -1000;
	Input.m_PlayerFlags &= ~PLAYERFLAG_INPUT_MANUAL;
	Input.m_PlayerFlags |= PLAYERFLAG_INPUT_ABSOLUTE;
	if(!Dragging() && ((m_Mode != REALTIME && m_PlayTick < 0) || (m_Mode == PLAN && m_PlanGoal >= 0)))
		return PlanOrPlay(Tick, Input, Deadline);
	if(Dragging() && m_PlayTick < 0)
		return PlanOrPlay(Tick, Input, Deadline);

	// SnapInput runs before OnPredict. Reconstruct the state just before this
	// input, without the extra fast-input ticks used for rendering.
	Copy(m_Root, m_Server);
	bool Started = m_Started;
	while(m_Root.GameTick() < Tick - 1)
	{
		if(!Step(m_Root, *pPending++, Started, Finished))
		{
			// Discard the entire speculative state, including crossed race lines.
			Copy(m_Root, m_Server);
			Started = m_Started;
			Finished = false;
			break;
		}
	}

	// Reserve time for real-time steering if the moving search fails.
	// A normal teleport preserves velocity. Even in plan mode, steer while
	// computing the next segment, then resume exact playback once ready.
	const bool PairFinished = Finished && (!Dragging() || m_TargetCrossedFinish || m_TargetRaceFinished);
	if(!Dragging() && m_Mode != REALTIME && (PairFinished || HybridInput(Tick, Started, Input, Deadline - time_freq() / 500)))
	{
		m_ProgressTick = -1;
		return nullptr;
	}
	const vec2 Origin = m_Root.GetCharacterById(m_ClientId)->Core()->m_Pos;
	const float Current = Remaining(Origin, Started);
	if(!std::isfinite(Current) && !m_vTiles[m_pCollision->GetPureMapIndex(Origin)].m_Freeze)
		return "Route disconnected";
	float DragCurrent = Current;
	if(Dragging())
	{
		if(auto *pTarget = m_Root.GetCharacterById(m_DragTarget))
			DragCurrent += PartnerRemaining(pTarget->Core()->m_Pos, Started);
	}
	if(m_ProgressTick < 0 || DragCurrent + 8.0f < m_BestDistance || Started != m_TargetingFinish)
	{
		m_TargetingFinish = Started;
		m_BestDistance = DragCurrent;
		m_BestPos = Origin;
		m_ProgressTick = Tick;
	}
	const int Stalled = Tick - m_ProgressTick;
	if(Stalled > (Dragging() ? 8 : 4) * SERVER_TICK_SPEED)
		return "No progress after trying alternative hooks";
	if(Finished && (!Dragging() || m_TargetCrossedFinish || m_TargetRaceFinished))
		return nullptr; // Wait for the server's RaceFinish, not a simulated win.
	if(Dragging() && m_PlayTick >= 0)
	{
		if(DragInput(Started, Input, Deadline))
			return nullptr;
		return "No safe drag action";
	}

	// Keep the most promising first actions, then try changing direction,
	// releasing or reattaching the hook and jumping again from those states.
	struct CChoice
	{
		CNetObj_PlayerInput m_First{};
		float m_Score = -std::numeric_limits<float>::infinity();
		float m_AirJumpCost = 0;
	};
	std::array<CChoice, 3> aBeam{};
	CChoice Best;
	CNetObj_PlayerInput Fallback = Input;
	int SafeTicks = 0;
	const bool Escape = Stalled > SERVER_TICK_SPEED / 2;
	const int Duration = Dragging() ? 14 : 8;
	auto Expand = [&](CGameWorld &Source, bool FromStart, const CChoice *pParent) {
		for(const auto &Action : Actions(Source, Input, Escape ? (Stalled % 7) / 7.0f : 0.0f))
		{
			if(time_get_impl() >= Deadline)
				return;
			Copy(m_Trial, Source);
			bool Crossed = FromStart;
			bool Goal = false;
			bool Safe = true;
			for(int n = 0; n < Duration && Safe && !Goal; ++n)
				Safe = Step(m_Trial, Action, Crossed, Goal, true);
			if(!Safe)
				continue;
			if(Dragging())
			{
				// Releasing now can drop the partner after the short horizon.
				// Look ahead only while they are still falling unhooked.
				bool RollCrossed = Crossed;
				bool RollGoal = Goal;
				for(int n = 0; n < 16 && Safe && !RollGoal; ++n)
				{
					auto *pSelf = m_Trial.GetCharacterById(m_ClientId);
					auto *pTarget = m_Trial.GetCharacterById(m_DragTarget);
					if(!pSelf || !pTarget || pTarget->IsGrounded() || pSelf->Core()->HookedPlayer() == m_DragTarget)
						break;
					Safe = Step(m_Trial, Action, RollCrossed, RollGoal, true);
				}
				if(!Safe)
					continue;
			}
			if(!pParent)
			{
				SafeTicks = Duration;
				Fallback = Action;
			}
			auto *pEnd = m_Trial.GetCharacterById(m_ClientId);
			const vec2 End = pEnd->Core()->m_Pos;
			const float JumpCost = AirJumpCost(Source, *pEnd->Core(), pParent ? pParent->m_AirJumpCost : 0.0f);
			float Score = -Remaining(End, Crossed) - JumpCost - ClearanceCost(End, pEnd->Core()->m_Vel) -
				ControlCost(pParent ? pParent->m_First : m_Input, Action);
			if(m_RecoveryTick >= 0)
			{
				const int Target = std::min(m_RejoinIndex + (pParent ? 2 : 1) * Duration - 1, (int)m_vPlan.size() - 1);
				Score -= 1.5f * distance(End, m_vPlan[Target].m_Pos);
			}
			if(Crossed && !Started)
				Score += 32.0f * m_vTiles.size();
			if(Dragging())
			{
				if(auto *pTarget = m_Trial.GetCharacterById(m_DragTarget))
				{
					const float Gap = distance(End, pTarget->Core()->m_Pos);
					const float HookReach = pEnd->Core()->m_Tuning.m_HookLength;
					const float PartnerLeft = PartnerRemaining(pTarget->Core()->m_Pos, Crossed);
					// Partner progress is the drag objective. Stay close enough
					// to hook, and keep the mutual pull inside the simulation.
					Score = -0.35f * Remaining(End, Crossed) - 2.0f * PartnerLeft - JumpCost;
					if(Gap > HookReach)
						Score -= Gap;
					if(pEnd->Core()->HookedPlayer() == m_DragTarget)
						Score += 50.0f;
				}
				else
					Score -= 10000.0f;
			}
			if(Goal && (!Dragging() || TargetFinished(m_Trial)))
				Score = 1e10f - (m_Trial.GameTick() - Tick) * 2048.0f;
			else
			{
				if(pEnd->IsGrounded() || pEnd->Core()->m_HookState == HOOK_GRABBED)
					Score += 3.0f;
				if(Escape)
					Score += 1.5f * distance(m_BestPos, End);
			}
			CChoice Choice{pParent ? pParent->m_First : Action, Score, JumpCost};
			if(!pParent)
			{
				for(auto &Slot : aBeam)
					if(Choice.m_Score > Slot.m_Score)
						std::swap(Choice, Slot);
			}
			else if(Score > Best.m_Score)
				Best = Choice;
		}
	};

	Expand(m_Root, Started, nullptr);
	if(!std::isfinite(aBeam[0].m_Score))
	{
		Input = Fallback; // Longest safe prefix, or neutral if none survived.
		return nullptr;
	}
	for(const auto &Choice : aBeam)
	{
		if(!std::isfinite(Choice.m_Score) || time_get_impl() >= Deadline)
			break;
		Copy(m_Branch, m_Root);
		bool Crossed = Started;
		bool Goal = false;
		bool Safe = true;
		for(int n = 0; n < Duration && Safe && !Goal; ++n)
			Safe = Step(m_Branch, Choice.m_First, Crossed, Goal, true);
		if(!Safe)
			continue;
		if(Goal)
		{
			Best = Choice;
			break;
		}
		Expand(m_Branch, Crossed, &Choice);
	}
	Input = std::isfinite(Best.m_Score) ? Best.m_First : aBeam[0].m_First;
	return nullptr;
}

void CGoresAI::CRun::StoreInput(CNetObj_PlayerInput &Input)
{
	// Releasing a hook doesn't require looking straight up. Keep the last
	// aim until the next hook, without changing the actual launch direction.
	if(LiveCorrections() && !Input.m_Hook && (m_Input.m_TargetX || m_Input.m_TargetY))
	{
		Input.m_TargetX = m_Input.m_TargetX;
		Input.m_TargetY = m_Input.m_TargetY;
	}
	m_Input = Input;
}

#if defined(CONF_HEADLESS_CLIENT)
void CGoresAI::CRun::TestMap(IStorage *pStorage, const char *pPath, int Mode, int DelayAfter, int SpawnNumber, bool Replan, int Push, int DragTarget)
{
	auto pMap = CreateMap();
	if(!pMap->Load(pStorage, pPath, IStorage::TYPE_ALL))
	{
		log_error("gores_test", "Map load failed");
		return;
	}
	CLayers Layers;
	Layers.Init(pMap.get(), false, true);
	if(!Layers.GameLayer())
	{
		log_error("gores_test", "No game layer");
		return;
	}
	CCollision Collision;
	Collision.Init(&Layers);
	const int Size = Collision.GetWidth() * Collision.GetHeight();
	int Spawn = 0;
	for(; Spawn < Size; ++Spawn)
		if((Collision.GetTileIndex(Spawn) == ENTITY_OFFSET + ENTITY_SPAWN ||
			   Collision.GetFrontTileIndex(Spawn) == ENTITY_OFFSET + ENTITY_SPAWN) && SpawnNumber-- == 0)
			break;
	if(Spawn == Size)
	{
		log_error("gores_test", "No spawn");
		return;
	}
	CMapBugs Bugs;
	CTuningParams Tuning;
	CGameWorld World;
	World.Init(&Collision, &Tuning, &Bugs);
	World.m_WorldConfig = {};
	World.m_WorldConfig.m_IsDDRace = true;
	World.m_WorldConfig.m_PredictDDRace = true;
	World.m_WorldConfig.m_PredictTiles = true;
	World.m_WorldConfig.m_PredictFreeze = 1;
	World.m_GameTick = SERVER_TICK_SPEED * 2;
	CNetObj_Character Tee{};
	Tee.m_X = (int)Collision.GetPos(Spawn).x;
	Tee.m_Y = (int)Collision.GetPos(Spawn).y;
	Tee.m_HookedPlayer = -1;
	Tee.m_Weapon = WEAPON_GUN;
	World.NetObjBegin(CTeamsCore(), 0);
	World.NetCharAdd(0, &Tee, nullptr, 0, true);
	if(DragTarget > 0)
	{
		CNetObj_Character Partner = Tee;
		Partner.m_X += 48;
		World.NetCharAdd(DragTarget, &Partner, nullptr, 0, false);
	}
	World.NetObjEnd();
	CRun Run(World, 0, Mode, pStorage, pMap->Sha256(), pMap.get(), 0, Replan, false, DragTarget);
	if(!Run.BuildRoute())
	{
		log_info("gores_test", "No safe route");
		return;
	}

	bool Started = false;
	bool Finished = false;
	bool Hooked = false;
	CRaceCost Race;
	// Simulate a snapshot two ticks behind the next input. Only commit the
	// oldest action, so planning must replay both unconfirmed inputs.
	std::array<CNetObj_PlayerInput, 2> aPending{};
	for(auto &Pending : aPending)
		Pending.m_TargetY = -1;
	int64_t Total = 0, Peak = 0;
	int Waiting = 0;
	int Changes = 0;
	int Reversals = 0;
	int BrakingTicks = 0;
	int HookChanges = 0;
	int Corrections = 0;
	const bool TestPush = Push != 0;
	CNetObj_PlayerInput Applied = aPending[0];
	for(int i = 1; i <= 360 * SERVER_TICK_SPEED; ++i)
	{
		if(Push && Run.m_PlayTick < 0 && !Run.m_vPaths.empty())
		{
			World.GetCharacterById(0)->AddVelocity(vec2(Push, 0));
			log_info("gores_ai", "Simulated push during planning at tick %d", i);
			Push = 0;
		}
		CNetObj_PlayerInput Input{};
		const int Tick = World.GameTick() + 1 + (int)aPending.size();
		const int Index = Tick - Run.m_PlayTick;
		const bool Tracking = Run.m_PlayTick >= 0 && Index >= 0 && Index < (int)Run.m_vPlan.size();
		const auto Planned = Tracking ? Run.m_vPlan[Index].m_Action : CNetObj_PlayerInput{};
		const int64_t Begin = time_get_impl();
		const char *pError = Run.Decide(Tick, Input, aPending.data());
		if(Mode != REALTIME && Run.m_PlayTick < 0)
		{
			if(Input.m_Direction || Input.m_Hook || Input.m_Jump)
			{
				log_error("gores_test", "Moved before the plan was ready");
				return;
			}
			++Waiting;
		}
		const int64_t Elapsed = time_get_impl() - Begin;
		Peak = std::max(Peak, Elapsed);
		Total += Elapsed;
		Changes += Run.m_Input.m_Direction != Input.m_Direction;
		Reversals += Run.m_Input.m_Direction * Input.m_Direction < 0;
		HookChanges += Run.m_Input.m_Hook != Input.m_Hook;
		if(Tracking)
			Corrections += Planned.m_Direction != Input.m_Direction || Planned.m_Hook != Input.m_Hook || Planned.m_Jump != Input.m_Jump;
		Run.StoreInput(Input);
		// Repeat the last server input for one tick at an actual button change.
		if(DelayAfter > 0 && i - Waiting >= DelayAfter &&
			(Applied.m_Direction != aPending[0].m_Direction || Applied.m_Hook != aPending[0].m_Hook || Applied.m_Jump != aPending[0].m_Jump))
		{
			log_info("gores_ai", "Simulated late input at tick %d: direction %d -> %d, hook %d -> %d, jump %d -> %d",
				i - Waiting, Applied.m_Direction, aPending[0].m_Direction, Applied.m_Hook, aPending[0].m_Hook, Applied.m_Jump, aPending[0].m_Jump);
			DelayAfter = 0;
		}
		else
			Applied = aPending[0];
		const bool WasStarted = Started;
		if(Started && Applied.m_Direction * World.GetCharacterById(0)->Core()->m_Vel.x < 0)
			++BrakingTicks;
		if(pError || !Run.Step(World, Applied, Started, Finished))
		{
			log_error("gores_test", "Tick %d at (%.0f, %.0f): %s; changes %d, reversals %d, hook changes %d, corrections %d",
				i - Waiting, Run.m_LastServerPos.x, Run.m_LastServerPos.y, pError ? pError : "unsafe movement", Changes, Reversals, HookChanges, Corrections);
			return;
		}
		aPending[0] = aPending[1];
		aPending[1] = Input;
		Race.Advance(World.GetCharacterById(0)->m_PrevPos, World.GetCharacterById(0)->Core()->m_Pos, Started && !WasStarted);
		Hooked |= World.GetCharacterById(0)->Core()->m_HookState == HOOK_GRABBED;
		if(Finished && (Hooked || Mode == SPEEDRUN) && (!Run.Dragging() || Run.TargetFinished(World)))
		{
			if(TestPush && !Run.m_AdjustingOrigin)
			{
				log_error("gores_test", "Push recovery was not exercised");
				return;
			}
			if(DelayAfter > 0)
			{
				log_error("gores_test", "Finished before the requested late input");
				return;
			}
			const double Ms = 1000.0 / time_freq();
			log_info("gores_test", "Simulated finish: %d ticks, wait %d ticks, race %d ticks, %.1f units, changes %d, reversals %d, braking ticks %d, hook changes %d, corrections %d, avg %.2f ms, max %.2f ms",
				i - Waiting, Waiting, Race.m_Ticks, Race.m_Distance, Changes, Reversals, BrakingTicks, HookChanges, Corrections, Total * Ms / i, Peak * Ms);
			if(Run.Dragging())
			{
				auto *pTarget = World.GetCharacterById(Run.DragTarget());
				log_info("gores_test", "Drag partner at (%.0f, %.0f)", pTarget ? pTarget->Core()->m_Pos.x : -1.0f, pTarget ? pTarget->Core()->m_Pos.y : -1.0f);
			}
			return;
		}
	}
	log_error("gores_test", "No finish with a successful hook");
}
#endif

CGoresAI::CGoresAI() = default;
CGoresAI::~CGoresAI() = default;

static bool PracticePlaying(const CGameClient *pGame)
{
#if UCLIENT_HAS_BESTCLIENT
	return pGame->m_FastPractice.Playing();
#else
	(void)pGame;
	return false;
#endif
}

static CGameWorld &PlayWorld(CGameClient *pGame)
{
#if UCLIENT_HAS_BESTCLIENT
	if(pGame->m_FastPractice.Playing())
		return pGame->m_FastPractice.PracticeWorld();
#endif
	return pGame->m_GameWorld;
}

static int PlayClientId(const CGameClient *pGame)
{
#if UCLIENT_HAS_BESTCLIENT
	if(pGame->m_FastPractice.Playing())
		return pGame->m_FastPractice.ControlledPracticeId();
#endif
	return pGame->m_Snap.m_LocalClientId;
}

bool CGoresAI::CanPlay() const
{
	const auto &Snap = GameClient()->m_Snap;
	const bool Practice = PracticePlaying(GameClient());
	return Client()->State() == IClient::STATE_ONLINE && !Snap.m_SpecInfo.m_Active &&
		Snap.m_pGameInfoObj && !(Snap.m_pGameInfoObj->m_GameStateFlags & GAMESTATEFLAG_PAUSED) &&
#if UCLIENT_HAS_BESTCLIENT
		(Practice || !GameClient()->m_FastPractice.Enabled()) &&
#endif
		(Practice || Snap.m_pLocalCharacter) &&
		!GameClient()->m_Menus.IsActive() && !GameClient()->m_Chat.IsActive() && !GameClient()->m_DrawMode.IsActive();
}

void CGoresAI::OnConsoleInit()
{
	Console()->Register("uc_gores_ai", "i[mode] ?i[client id]", CFGFLAG_CLIENT, ConGoresAI, this, "Gores AI: 0 stop, 1 real-time, 2 plan before moving, 3 hybrid, 4 speedrun, 5 drag nearest player, 6 drag client id");
	Console()->Register("uc_gores_replan", "", CFGFLAG_CLIENT, [](IConsole::IResult *, void *pUserData) {
		auto *pSelf = static_cast<CGoresAI *>(pUserData);
		const int Mode = pSelf->Active() && pSelf->m_pRun->m_Mode != CRun::REALTIME ? pSelf->m_pRun->m_Mode : CRun::HYBRID;
		pSelf->Start(Mode, true);
	}, this, "Recalculate the current Gores plan without loading the cache (defaults to hybrid)");
#if defined(CONF_HEADLESS_CLIENT)
	Console()->Register("uc_gores_test_push", "i[mode] i[horizontal impulse] r[map path]", CFGFLAG_CLIENT, [](IConsole::IResult *pResult, void *pUserData) {
		auto *pSelf = static_cast<CGoresAI *>(pUserData);
		const int Mode = pResult->GetInteger(0);
		if(pSelf->Client()->State() == IClient::STATE_OFFLINE && Mode >= CRun::PLAN && Mode <= CRun::SPEEDRUN)
			CRun::TestMap(pSelf->Storage(), pResult->GetString(2), Mode, 0, 0, true, std::clamp(pResult->GetInteger(1), -100, 100));
	}, this, "Simulate a push during Gores precomputation");
	Console()->Register("uc_gores_test", "r[map path]", CFGFLAG_CLIENT, [](IConsole::IResult *pResult, void *pUserData) {
		auto *pSelf = static_cast<CGoresAI *>(pUserData);
		if(pSelf->Client()->State() == IClient::STATE_OFFLINE)
			CRun::TestMap(pSelf->Storage(), pResult->GetString(0), CRun::REALTIME);
	}, this, "Test Gores movement in an isolated prediction world");
	Console()->Register("uc_gores_test_plan", "r[map path]", CFGFLAG_CLIENT, [](IConsole::IResult *pResult, void *pUserData) {
		auto *pSelf = static_cast<CGoresAI *>(pUserData);
		if(pSelf->Client()->State() == IClient::STATE_OFFLINE)
			CRun::TestMap(pSelf->Storage(), pResult->GetString(0), CRun::PLAN);
	}, this, "Test precomputed Gores movement in an isolated prediction world");
	Console()->Register("uc_gores_test_drag", "s[map path]", CFGFLAG_CLIENT, [](IConsole::IResult *pResult, void *pUserData) {
		auto *pSelf = static_cast<CGoresAI *>(pUserData);
		if(pSelf->Client()->State() == IClient::STATE_OFFLINE)
			CRun::TestMap(pSelf->Storage(), pResult->GetString(0), CRun::HYBRID, 0, 0, false, 0, 1);
	}, this, "Test dragging a second tee through a Gores map");
	Console()->Register("uc_gores_test_hybrid", "s[map path] ?i[delay after tick] ?i[spawn index] ?i[replan] ?i[speedrun]", CFGFLAG_CLIENT, [](IConsole::IResult *pResult, void *pUserData) {
		auto *pSelf = static_cast<CGoresAI *>(pUserData);
		const int Mode = pResult->NumArguments() > 4 && pResult->GetInteger(4) ? CRun::SPEEDRUN : CRun::HYBRID;
		if(pSelf->Client()->State() == IClient::STATE_OFFLINE)
			CRun::TestMap(pSelf->Storage(), pResult->GetString(0), Mode, pResult->NumArguments() > 1 ? pResult->GetInteger(1) : 0,
				pResult->NumArguments() > 2 ? pResult->GetInteger(2) : 0, pResult->NumArguments() > 3 && pResult->GetInteger(3));
	}, this, "Test hybrid Gores movement in an isolated prediction world");
#endif
}

void CGoresAI::ConGoresAI(IConsole::IResult *pResult, void *pUserData)
{
	auto *pSelf = static_cast<CGoresAI *>(pUserData);
	const int Mode = pResult->GetInteger(0);
	if(Mode == 0)
	{
		pSelf->Stop("Stopped");
		return;
	}
	if(Mode < CRun::REALTIME || Mode > CRun::DRAG_ID)
	{
		pSelf->Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "gores_ai", "Use 0 to stop, 1 for real-time, 2 to plan first, 3 for hybrid, 4 for speedrun, 5 to drag the nearest player, or 6 <client id> to drag one player");
		return;
	}
	if(Mode == CRun::DRAG_ID && pResult->NumArguments() < 2)
	{
		pSelf->Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "gores_ai", "Use uc_gores_ai 6 <client id>");
		return;
	}
	if(pSelf->Active())
	{
		pSelf->Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "gores_ai", "Stop with uc_gores_ai 0 before switching modes");
		return;
	}
	pSelf->Start(Mode, false, Mode == CRun::DRAG_ID ? pResult->GetInteger(1) : -1);
}

void CGoresAI::Start(int Mode, bool Replan, int DragTarget)
{
	auto *pGame = GameClient();
	CGameWorld &World = PlayWorld(pGame);
	const int LocalId = PlayClientId(pGame);
	if(!CanPlay() || LocalId < 0 || !World.GetCharacterById(LocalId))
	{
		Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "gores_ai", "Join the game with menus and chat closed");
		return;
	}
	if(Replan && Active())
	{
		DragTarget = m_pRun->DragTarget();
		if(m_DragNearest)
			Mode = CRun::DRAG_NEAR;
		else if(DragTarget >= 0)
			Mode = CRun::DRAG_ID;
	}
	else if(Mode == CRun::DRAG_NEAR || Mode == CRun::DRAG_ID)
	{
		m_DragNearest = Mode == CRun::DRAG_NEAR;
		if(PracticePlaying(pGame))
		{
#if UCLIENT_HAS_BESTCLIENT
			const int Partner = pGame->m_FastPractice.PartnerPracticeId();
			if(Mode == CRun::DRAG_NEAR)
				DragTarget = Partner;
			else if(DragTarget != Partner)
				DragTarget = -1;
#endif
		}
		else if(Mode == CRun::DRAG_NEAR)
		{
			float Best = 1e9f;
			DragTarget = -1;
			const vec2 LocalPos = World.GetCharacterById(LocalId)->Core()->m_Pos;
			for(int i = 0; i < MAX_CLIENTS; ++i)
			{
				if(i == LocalId || !pGame->m_Snap.m_aCharacters[i].m_Active)
					continue;
				const auto &Char = pGame->m_Snap.m_aCharacters[i].m_Cur;
				const float Dist = distance(LocalPos, vec2((float)Char.m_X, (float)Char.m_Y));
				if(Dist < Best)
				{
					Best = Dist;
					DragTarget = i;
				}
			}
		}
		if(DragTarget < 0 || DragTarget >= MAX_CLIENTS || DragTarget == LocalId || !World.GetCharacterById(DragTarget))
		{
			Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "gores_ai", "No drag target");
			return;
		}
		m_DragTarget = DragTarget;
	}
	else
	{
		m_DragNearest = false;
		m_DragTarget = -1;
		DragTarget = -1;
	}
	const int RunMode = (Mode == CRun::DRAG_NEAR || Mode == CRun::DRAG_ID) ? CRun::HYBRID : Mode;
	const bool Started = Replan && Active() && !m_WaitingForSpawn && m_pRun->Started();
	const int RoundStartTick = pGame->m_Snap.m_pGameInfoObj ? pGame->m_Snap.m_pGameInfoObj->m_RoundStartTick : 0;
	auto pRun = std::make_unique<CRun>(World, LocalId, RunMode, Storage(), pGame->Map()->Sha256(), pGame->Map(), RoundStartTick, Replan, Started, DragTarget);
	if(!pRun->BuildRoute())
	{
		if(Active())
			Stop("No safe route through start and finish");
		else
			Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "gores_ai", "No safe route through start and finish");
		return;
	}
	auto &Controls = pGame->m_Controls;
	Controls.m_aLastData[0].m_Hook = 0;
	Controls.ResetInput(0);
	m_WaitingForSpawn = false;
	m_PracticeRun = PracticePlaying(pGame);
	m_pRun = std::move(pRun);
	Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "gores_ai", Replan ? "Recalculating without cached inputs" :
		Mode == CRun::SPEEDRUN ? "Speedrun: optimizing race time, then distance" :
		Mode == CRun::HYBRID ? "Hybrid: planning with live corrections" :
		Mode == CRun::PLAN ? "Planning before moving" :
		DragTarget >= 0 ? "Dragging player to the finish" : "Started");
}

void CGoresAI::Stop(const char *pReason)
{
	if(!Active())
		return;
	char aBuf[256];
	const double Ms = 1000.0 / time_freq();
	const vec2 Pos = m_pRun->m_LastServerPos;
	str_format(aBuf, sizeof(aBuf), "%s at pos=(%.1f, %.1f), tile=(%d, %d) (%d decisions, avg %.2f ms, max %.2f ms)",
		pReason, Pos.x, Pos.y, round_to_int(Pos.x) / 32, round_to_int(Pos.y) / 32, m_pRun->m_Decisions,
		Ms * m_pRun->m_TotalTime / std::max(1, m_pRun->m_Decisions), Ms * m_pRun->m_MaxTime);
	m_pRun.reset();
	m_WaitingForSpawn = false;
	m_PracticeRun = false;
	auto &Controls = GameClient()->m_Controls;
	const int Flags = Controls.m_aInputData[0].m_PlayerFlags;
	Controls.m_aLastData[0].m_Hook = 0;
	Controls.ResetInput(0);
	Controls.m_aInputData[0].m_PlayerFlags = Flags;
	Controls.m_aFastInput[0] = Controls.m_aInputData[0];
	Controls.m_LastSendTime = 0;
	Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "gores_ai", aBuf);
}

void CGoresAI::OnReset()
{
	Stop("Session reset");
}

void CGoresAI::OnMessage(int MsgType, void *pRawMsg)
{
	if(!Active() || MsgType != NETMSGTYPE_SV_RACEFINISH)
		return;
	const auto *pMsg = static_cast<const CNetMsg_Sv_RaceFinish *>(pRawMsg);
	m_pRun->MarkRaceFinish(pMsg->m_ClientId);
	if(m_pRun->LocalRaceFinished() && (!m_pRun->Dragging() || m_pRun->TargetRaceFinished()))
		Stop("Server confirmed finish");
}

bool CGoresAI::SnapInput(CNetObj_PlayerInput &Input)
{
	auto *pGame = GameClient();
	const bool Practice = PracticePlaying(pGame);
	CGameWorld &World = PlayWorld(pGame);
	const int LocalId = PlayClientId(pGame);
	if(!CanPlay() || m_PracticeRun != Practice || LocalId != m_pRun->m_ClientId)
	{
		Stop("Play interrupted");
		return false;
	}
	auto *pPlayChar = World.GetCharacterById(LocalId);
	if(!pPlayChar)
	{
		// Release the previous run's controls and wait for the new character.
		m_WaitingForSpawn = true;
		const int Flags = Input.m_PlayerFlags;
		Input = {};
		Input.m_PlayerFlags = Flags;
		Input.m_Fire = pGame->m_Controls.m_aLastData[0].m_Fire;
		Input.m_TargetY = -1;
		return true;
	}
	if(Practice && m_pRun->m_Decisions > 0 && distance(pPlayChar->Core()->m_Pos, m_pRun->m_LastServerPos) > 128.0f)
	{
		Start(m_DragNearest ? CRun::DRAG_NEAR : m_DragTarget >= 0 ? CRun::DRAG_ID : m_pRun->m_Mode, false, m_DragTarget);
		if(!Active())
			return false;
	}
	if(m_WaitingForSpawn)
	{
		Start(m_DragNearest ? CRun::DRAG_NEAR : m_DragTarget >= 0 ? CRun::DRAG_ID : m_pRun->m_Mode, false, m_DragTarget);
		if(!Active())
			return false;
	}
#if UCLIENT_HAS_BESTCLIENT
	if(Practice)
	{
		CFastPractice::SLocalRaceState Race;
		if(pGame->m_FastPractice.GetRaceState(LocalId, Race) && Race.m_Finished &&
			(!m_pRun->Dragging() || (pGame->m_FastPractice.GetRaceState(m_pRun->DragTarget(), Race) && Race.m_Finished)))
		{
			Stop("Practice finish");
			return false;
		}
	}
#endif
	const int Tick = Client()->PredGameTick(0);
	if(Tick != m_pRun->m_LastTick)
	{
		const int64_t Begin = time_get_impl();
		Input.m_Fire = pGame->m_Controls.m_aLastData[0].m_Fire;
		std::array<CNetObj_PlayerInput, SERVER_TICK_SPEED> aPending{};
		const int First = m_pRun->m_Server.GameTick() + 1;
		for(int i = First; i < Tick && i - First < SERVER_TICK_SPEED; ++i)
		{
#if UCLIENT_HAS_BESTCLIENT
			if(Practice)
			{
				aPending[i - First] = pGame->m_FastPractice.StoredInput(i, g_Config.m_ClDummy);
				continue;
			}
#endif
			if(const int *pSent = Client()->GetInput(i))
				mem_copy(&aPending[i - First], pSent, sizeof(CNetObj_PlayerInput));
			else
				aPending[i - First].m_TargetY = -1;
		}
		const CNetObj_DDNetCharacter *pSnapshot = nullptr;
		if(!Practice)
		{
			const auto &Character = pGame->m_Snap.m_aCharacters[m_pRun->m_ClientId];
			if(Character.m_HasExtendedData)
				pSnapshot = &Character.m_ExtendedData;
		}
		const char *pError = m_pRun->Decide(Tick, Input, aPending.data(), pSnapshot);
		const int64_t Elapsed = time_get_impl() - Begin;
		m_pRun->m_TotalTime += Elapsed;
		m_pRun->m_MaxTime = std::max(m_pRun->m_MaxTime, Elapsed);
		m_pRun->m_Decisions++;
		if(pError)
		{
			Stop(pError);
			return false;
		}
		m_pRun->StoreInput(Input);
	}
	Input = m_pRun->m_Input;
	return true;
}
#endif // CONF_UCLIENT_DEV_BUILD
