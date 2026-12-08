#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_BOT_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_BOT_H

#include <base/vmath.h>

#include <engine/console.h>

#include <generated/protocol.h>

#include <game/client/component.h>

class CCharacterCore;

// Dummy helper ("Bot" tab in TClient settings).
// Controls YOUR OWN dummy: come to you, follow you, pull you out of freeze.
// Commands are accepted only from the local main player (chat, console or the Bot tab).
class CBot : public CComponent
{
public:
	enum EMode
	{
		MODE_IDLE = 0,
		MODE_COME,
		MODE_FOLLOW,
		MODE_RESCUE,
		MODE_STAY,
		NUM_MODES
	};

	int Sizeof() const override { return sizeof(*this); }
	void OnConsoleInit() override;
	void OnMessage(int MsgType, void *pRawMsg) override;
	void OnReset() override;
	void OnMapLoad() override;

	// Called from CGameClient::OnSnapInput for the dummy. Returns true if the bot wrote the input.
	bool ControlDummy(CNetObj_PlayerInput &Input);

	void SetMode(EMode Mode);
	EMode Mode() const { return m_Mode; }
	const char *ModeName() const;
	bool ExecuteCommand(const char *pCommand);
	bool Ready() const;

private:
	struct SWant
	{
		int m_Dir = 0;
		bool m_Jump = false;
		bool m_Hook = false;
		vec2 m_Aim = vec2(100.0f, 0.0f);
	};

	EMode m_Mode = MODE_IDLE;
	int64_t m_ModeStart = 0;
	int64_t m_OutOfFreezeSince = 0;
	int64_t m_RescueCooldown = 0;
	int64_t m_OwnerFrozenSince = 0;
	int64_t m_NextIdleAction = 0;
	int64_t m_GlanceUntil = 0;
	bool m_IdleHop = false;
	bool m_WasActive = false;
	bool m_PrevJump = false;
	vec2 m_IdleAim = vec2(100.0f, 0.0f);

	static void ConBot(IConsole::IResult *pResult, void *pUserData);

	int OwnerId() const;
	int DummyId() const;
	bool IsFrozen(int ClientId) const;
	bool IsDangerous(vec2 Pos) const;
	bool IsFreezeTile(vec2 Pos) const;
	bool NearFreeze(vec2 Pos) const;
	int FindSafeDirection(vec2 Pos) const;
	bool LineClear(vec2 From, vec2 To) const;
	void Say(const char *pText) const;

	void ReleaseAll(CNetObj_PlayerInput &Input);
	void Navigate(SWant &Want, int DummyId, vec2 Target, float StopDist) const;
	void Apply(CNetObj_PlayerInput &Input, const SWant &Want);
};

#endif
