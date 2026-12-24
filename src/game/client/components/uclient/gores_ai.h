#ifndef GAME_CLIENT_COMPONENTS_UCLIENT_GORES_AI_H
#define GAME_CLIENT_COMPONENTS_UCLIENT_GORES_AI_H

#include <engine/console.h>
#include <generated/protocol.h>
#include <game/client/component.h>

#include <memory>

class CGoresAI : public CComponent
{
	class CRun;
	std::unique_ptr<CRun> m_pRun;
	bool m_WaitingForSpawn = false;
	static void ConGoresAI(IConsole::IResult *pResult, void *pUserData);
	bool CanPlay() const;
	void Start(int Mode, bool Replan, int DragTarget = -1);
	int m_DragTarget = -1;
	bool m_DragNearest = false;
	bool m_PracticeRun = false;
	void Stop(const char *pReason);

public:
	CGoresAI();
	~CGoresAI() override;
	int Sizeof() const override { return sizeof(*this); }
	void OnConsoleInit() override;
	void OnReset() override;
	void OnMessage(int MsgType, void *pRawMsg) override;
	bool Active() const { return m_pRun != nullptr; }
	bool SnapInput(CNetObj_PlayerInput &Input);
};

#endif
