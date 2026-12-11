#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_BOT_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_BOT_H

#include <base/process.h>
#include <base/vmath.h>

#include <vector>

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
		MODE_SPAR,
		MODE_BERSERK,
		MODE_FLY,
		NUM_MODES
	};

	int Sizeof() const override { return sizeof(*this); }
	void OnConsoleInit() override;
	void OnMessage(int MsgType, void *pRawMsg) override;
	void OnReset() override;
	void OnMapLoad() override;
	void OnRender() override;

	// Called from CGameClient::OnSnapInput for the dummy. Returns true if the bot wrote the input.
	bool ControlDummy(CNetObj_PlayerInput &Input);

	void SetMode(EMode Mode);
	EMode Mode() const { return m_Mode; }
	const char *ModeName() const;
	bool ExecuteCommand(const char *pCommand);
	bool Ready() const;

	// per-map profiles and key binds (used by the settings tab)
	const char *CurrentMapName() const;
	bool SaveProfile() const;
	bool DeleteProfile() const;
	bool LoadProfile() const;
	void BindDefaultKeys() const;

	// several bots: separate client processes that join the same server and help you
	bool Standalone() const;
	bool LaunchBots(int Count);
	void KillBots();
	int NumBots(); // running bot processes (finished ones are removed from the list)
	const char *BotName() const;

private:
	struct SWant
	{
		int m_Dir = 0;
		bool m_Jump = false;
		bool m_Hook = false;
		int m_Weapon = -1; // weapon to hold, -1 = keep current
		bool m_Fire = false;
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
	int64_t m_HookStart = 0;
	int64_t m_GrenadeCooldown = 0;
	int m_FireCount = 0;
	int64_t m_HookCooldown = 0;
	vec2 m_HookAim = vec2(0.0f, -100.0f);
	vec2 m_IdleAim = vec2(100.0f, 0.0f);

	// path finding
	std::vector<vec2> m_Path;
	size_t m_PathIndex = 0;
	vec2 m_PathGoal = vec2(0.0f, 0.0f);
	int64_t m_PathTime = 0;

	// stuck detection
	vec2 m_StuckRefPos = vec2(0.0f, 0.0f);
	int64_t m_StuckRefTime = 0;
	int m_StuckLevel = 0;
	int64_t m_UnstuckUntil = 0;
	int m_UnstuckDir = 1;

	// flight / throw
	bool m_FlyThrow = false;
	int64_t m_NextStrafe = 0;
	int64_t m_DodgeUntil = 0;
	bool m_DangerBlocked = false; // the last step was blocked by freeze / death ahead
	int64_t m_WeaponReqStart[NUM_WEAPONS] = {};
	int64_t m_WeaponFailUntil[NUM_WEAPONS] = {};
	int m_WeaponReqThisTick = -1;
	char m_aDebug[320] = "";
	bool m_PathJump = false; // the next waypoint is across a gap / freeze strip: jump instead of stopping

	// liveliness
	int64_t m_NextChatter = 0;
	bool m_OwnerWasAlive = false;

	// standalone bots
	std::vector<PROCESS> m_vBots;
	mutable int64_t m_LastChatSend = 0;

	static void ConBot(IConsole::IResult *pResult, void *pUserData);

	int OwnerId() const;
	int TuneIndex() const;
	vec2 Formation() const;
	int DummyId() const;
	bool IsFrozen(int ClientId) const;
	bool IsDangerous(vec2 Pos) const;
	bool IsFreezeTile(vec2 Pos) const;
	bool NearFreeze(vec2 Pos) const;
	int FindSafeDirection(vec2 Pos) const;
	bool LineClear(vec2 From, vec2 To) const;
	void Say(const char *pText) const;

	void ReleaseAll(CNetObj_PlayerInput &Input);
	bool HasWeapon(int ClientId, int Weapon);
	void UseWeapon(SWant &Want, int ClientId, int Weapon, vec2 Aim);
	int FindFreezeDirection(vec2 Pos) const;
	bool FreezeBetween(vec2 A, vec2 B) const;
	float HookReach() const;
	bool DangerBelow(vec2 Pos, float MaxDist) const;
	bool FindHookAnchor(vec2 Pos, vec2 Toward, bool Escape, vec2 &Anchor) const;
	void Navigate(SWant &Want, int DummyCid, vec2 Target, float StopDist, bool AllowHook = true);
	void GoTo(SWant &Want, int DummyCid, vec2 Target, float StopDist);
	bool PlanPath(vec2 From, vec2 To, std::vector<vec2> &Out) const;
	void Apply(CNetObj_PlayerInput &Input, const SWant &Want);
};

#endif
