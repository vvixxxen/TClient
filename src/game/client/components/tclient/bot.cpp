#include "bot.h"

#include <base/time.h>
#include <base/vmath.h>

#include <engine/client.h>
#include <engine/shared/config.h>

#include <game/client/components/chat.h>
#include <game/client/gameclient.h>
#include <game/collision.h>
#include <game/gamecore.h>
#include <game/mapitems.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

static constexpr float HOOK_REACH = 370.0f;

void CBot::OnConsoleInit()
{
	Console()->Register("tc_bot", "r[command]", CFGFLAG_CLIENT, ConBot, this, "Control the dummy helper bot: come, follow, stay, free, stop");
}

void CBot::ConBot(IConsole::IResult *pResult, void *pUserData)
{
	CBot *pSelf = static_cast<CBot *>(pUserData);
	if(!pSelf->ExecuteCommand(pResult->GetString(0)))
		pSelf->Say("Unknown command. Use: come, follow, stay, free, stop");
}

void CBot::OnReset()
{
	m_Mode = MODE_IDLE;
	m_PrevJump = false;
	m_WasActive = false;
	m_RescueCooldown = 0;
	m_OwnerFrozenSince = 0;
}

void CBot::OnMapLoad()
{
	OnReset();
}

int CBot::OwnerId() const
{
	return GameClient()->m_aLocalIds[g_Config.m_ClDummy];
}

int CBot::DummyId() const
{
	return GameClient()->m_aLocalIds[!g_Config.m_ClDummy];
}

bool CBot::Ready() const
{
	if(Client()->State() != IClient::STATE_ONLINE || !Client()->DummyConnected())
		return false;
	const int Owner = OwnerId();
	const int Dummy = DummyId();
	if(Owner < 0 || Dummy < 0 || Owner == Dummy)
		return false;
	if(!GameClient()->m_Snap.m_aCharacters[Owner].m_Active || !GameClient()->m_Snap.m_aCharacters[Dummy].m_Active)
		return false;
	return true;
}

const char *CBot::ModeName() const
{
	switch(m_Mode)
	{
	case MODE_COME: return "Coming to you";
	case MODE_FOLLOW: return "Following you";
	case MODE_RESCUE: return "Pulling you out of freeze";
	case MODE_STAY: return "Staying";
	default: return "Idle (autonomous)";
	}
}

void CBot::Say(const char *pText) const
{
	char aBuf[256];
	str_format(aBuf, sizeof(aBuf), "[Bot] %s", pText);
	GameClient()->m_Chat.Echo(aBuf);
}

void CBot::SetMode(EMode Mode)
{
	m_Mode = Mode;
	m_ModeStart = time_get();
	m_OutOfFreezeSince = 0;
}

bool CBot::ExecuteCommand(const char *pCommand)
{
	while(*pCommand == ' ')
		pCommand++;
	char aCmd[64];
	str_copy(aCmd, pCommand, sizeof(aCmd));
	str_utf8_trim_right(aCmd);

	const auto Is = [&](const char *p1, const char *p2 = nullptr, const char *p3 = nullptr) {
		return str_comp_nocase(aCmd, p1) == 0 || (p2 && str_comp_nocase(aCmd, p2) == 0) || (p3 && str_comp_nocase(aCmd, p3) == 0);
	};

	if(Is("come", "сюда", "подойди"))
	{
		SetMode(MODE_COME);
		Say("Coming to you.");
	}
	else if(Is("follow", "за мной", "следуй"))
	{
		SetMode(MODE_FOLLOW);
		Say("Following you.");
	}
	else if(Is("stay", "стой", "стоять"))
	{
		SetMode(MODE_STAY);
		Say("Staying here.");
	}
	else if(Is("free", "unfreeze", "rescue"))
	{
		m_RescueCooldown = 0;
		SetMode(MODE_RESCUE);
		Say("Trying to pull you out.");
	}
	else if(Is("вытащи", "освободи"))
	{
		m_RescueCooldown = 0;
		SetMode(MODE_RESCUE);
		Say("Trying to pull you out.");
	}
	else if(Is("stop", "cancel", "отмена"))
	{
		SetMode(MODE_IDLE);
		Say("Task cancelled.");
	}
	else if(Is("help", "помощь"))
	{
		Say("Commands: come, follow, stay, free, stop");
	}
	else
	{
		return false;
	}
	return true;
}

void CBot::OnMessage(int MsgType, void *pRawMsg)
{
	if(MsgType != NETMSGTYPE_SV_CHAT)
		return;
	if(!g_Config.m_TcBot || !g_Config.m_TcBotChat)
		return;
	if(GameClient()->m_SuppressEvents || Client()->State() != IClient::STATE_ONLINE)
		return;

	const CNetMsg_Sv_Chat *pMsg = static_cast<const CNetMsg_Sv_Chat *>(pRawMsg);
	// Only the local main player is the owner. Nobody else can command the bot.
	if(pMsg->m_ClientId < 0 || pMsg->m_ClientId != OwnerId())
		return;

	const char *pPrefix = g_Config.m_TcBotPrefix;
	const int PrefixLen = str_length(pPrefix);
	if(PrefixLen == 0 || !str_startswith(pMsg->m_pMessage, pPrefix))
		return;

	ExecuteCommand(pMsg->m_pMessage + PrefixLen);
}

bool CBot::IsFrozen(int ClientId) const
{
	const auto &Client = GameClient()->m_aClients[ClientId];
	if(Client.m_FreezeEnd != 0 || Client.m_Predicted.m_FreezeEnd != 0)
		return true;
	const auto &Character = GameClient()->m_Snap.m_aCharacters[ClientId];
	return Character.m_HasExtendedData && Character.m_ExtendedData.m_FreezeEnd != 0;
}

bool CBot::IsFreezeTile(vec2 Pos) const
{
	const int Index = Collision()->GetPureMapIndex(Pos);
	const int Tile = Collision()->GetTileIndex(Index);
	const int Front = Collision()->GetFrontTileIndex(Index);
	return Tile == TILE_FREEZE || Tile == TILE_DFREEZE || Front == TILE_FREEZE || Front == TILE_DFREEZE;
}

bool CBot::IsDangerous(vec2 Pos) const
{
	if(IsFreezeTile(Pos))
		return true;
	const int Index = Collision()->GetPureMapIndex(Pos);
	return Collision()->GetTileIndex(Index) == TILE_DEATH || Collision()->GetFrontTileIndex(Index) == TILE_DEATH;
}

bool CBot::NearFreeze(vec2 Pos) const
{
	return IsFreezeTile(Pos) ||
	       IsFreezeTile(Pos + vec2(14.0f, 0.0f)) || IsFreezeTile(Pos + vec2(-14.0f, 0.0f)) ||
	       IsFreezeTile(Pos + vec2(0.0f, 14.0f)) || IsFreezeTile(Pos + vec2(0.0f, -14.0f));
}

bool CBot::LineClear(vec2 From, vec2 To) const
{
	return Collision()->IntersectLine(From, To, nullptr, nullptr) == 0;
}

// Returns -1 / +1: the horizontal direction to the closest tile without freeze. 0 = not found.
int CBot::FindSafeDirection(vec2 Pos) const
{
	bool Blocked[2] = {false, false};
	for(int Step = 1; Step <= 14; Step++)
	{
		for(int Side = 0; Side < 2; Side++)
		{
			if(Blocked[Side])
				continue;
			const float Dir = Side == 0 ? -1.0f : 1.0f;
			const vec2 Probe = Pos + vec2(Dir * Step * 32.0f, 0.0f);
			if(Collision()->CheckPoint(Probe))
			{
				Blocked[Side] = true;
				continue;
			}
			if(!NearFreeze(Probe) && !IsDangerous(Probe))
				return (int)Dir;
		}
	}
	return 0;
}

void CBot::ReleaseAll(CNetObj_PlayerInput &Input)
{
	Input.m_Direction = 0;
	Input.m_Jump = 0;
	Input.m_Hook = 0;
	if((Input.m_Fire & 1) != 0)
		Input.m_Fire++;
	Input.m_Fire &= INPUT_STATE_MASK;
	m_PrevJump = false;
}

void CBot::Apply(CNetObj_PlayerInput &Input, const SWant &Want)
{
	Input.m_PlayerFlags = PLAYERFLAG_PLAYING;
	Input.m_Direction = Want.m_Dir;
	// The jump has to be pulsed, otherwise the air jump is used immediately.
	Input.m_Jump = (Want.m_Jump && !m_PrevJump) ? 1 : 0;
	m_PrevJump = Input.m_Jump != 0;
	Input.m_Hook = Want.m_Hook ? 1 : 0;
	if((Input.m_Fire & 1) != 0)
		Input.m_Fire++;
	Input.m_Fire &= INPUT_STATE_MASK;
	Input.m_WantedWeapon = 0;
	Input.m_TargetX = (int)Want.m_Aim.x;
	Input.m_TargetY = (int)Want.m_Aim.y;
	if(Input.m_TargetX == 0 && Input.m_TargetY == 0)
		Input.m_TargetX = 1;
}

// Simple reactive steering (no path finding): walk, jump over walls and gaps,
// use the hook to get up, never walk into freeze / death tiles on the ground.
void CBot::Navigate(SWant &Want, int DummyId, vec2 Target, float StopDist) const
{
	const auto &Me = GameClient()->m_aClients[DummyId];
	const vec2 Pos = Me.m_RenderPos;
	const vec2 Vel = Me.m_Predicted.m_Vel;
	const float Dx = Target.x - Pos.x;
	const float Dy = Target.y - Pos.y;
	const bool Grounded = Collision()->IsOnGround(Pos, CCharacterCore::PhysicalSize());

	Want.m_Aim = Target - Pos;

	int Dir = 0;
	if(std::abs(Dx) > StopDist)
		Dir = Dx > 0.0f ? 1 : -1;
	else if(Grounded && std::abs(Vel.x) > 3.0f)
		Dir = Vel.x > 0.0f ? -1 : 1; // brake

	if(Dir != 0)
	{
		const float AheadX = Pos.x + Dir * 34.0f;
		const bool WallFoot = Collision()->CheckPoint(AheadX, Pos.y + 10.0f);
		const bool Gap = Grounded && !Collision()->CheckPoint(Pos.x + Dir * 30.0f, Pos.y + 30.0f) && !Collision()->CheckPoint(Pos.x + Dir * 60.0f, Pos.y + 30.0f);
		const float DangerX = AheadX + Dir * 8.0f;
		const bool DangerAhead = IsDangerous(vec2(DangerX, Pos.y)) || IsDangerous(vec2(DangerX, Pos.y + 16.0f)) || IsDangerous(vec2(DangerX, Pos.y - 12.0f));

		if(DangerAhead && Grounded)
		{
			Dir = 0; // do not walk into freeze / death
		}
		else
		{
			if(Grounded && (WallFoot || (Gap && Dy < 80.0f)))
				Want.m_Jump = true;
			if(!Grounded && WallFoot && !(Me.m_Predicted.m_Jumped & 2) && Vel.y > -1.0f)
				Want.m_Jump = true;
		}
	}
	Want.m_Dir = Dir;

	// target is above: jump, air jump, and use the hook if there is a ceiling to grab
	if(Dy < -50.0f && std::abs(Dx) < 200.0f)
	{
		if(Grounded)
			Want.m_Jump = true;
		else if(Vel.y > 0.5f && !(Me.m_Predicted.m_Jumped & 2))
			Want.m_Jump = true;
	}
	if(Dy < -90.0f && length(Target - Pos) < 350.0f)
	{
		const vec2 Dirv = normalize(Target - Pos);
		vec2 Hit;
		if(Collision()->IntersectLine(Pos, Pos + Dirv * HOOK_REACH, &Hit, nullptr) && distance(Pos, Hit) > 60.0f)
		{
			Want.m_Hook = true;
			Want.m_Aim = Hit - Pos;
		}
	}
}

bool CBot::ControlDummy(CNetObj_PlayerInput &Input)
{
	const bool Enabled = g_Config.m_TcBot && Ready();
	const bool Active = Enabled && (m_Mode != MODE_IDLE || g_Config.m_TcBotAuto);
	if(!Active)
	{
		if(m_WasActive)
		{
			ReleaseAll(Input);
			m_WasActive = false;
			return true; // send the release once
		}
		return false;
	}
	m_WasActive = true;

	const int Owner = OwnerId();
	const int Dummy = DummyId();
	const int64_t Now = time_get();
	const int64_t Freq = time_freq();

	// a frozen dummy can't do anything
	if(IsFrozen(Dummy))
	{
		ReleaseAll(Input);
		Input.m_PlayerFlags = PLAYERFLAG_PLAYING;
		return true;
	}

	const vec2 OwnerPos = GameClient()->m_aClients[Owner].m_RenderPos;
	const vec2 DummyPos = GameClient()->m_aClients[Dummy].m_RenderPos;
	const float OwnerDist = distance(OwnerPos, DummyPos);
	const bool OwnerFrozen = IsFrozen(Owner);

	if(OwnerFrozen)
	{
		if(m_OwnerFrozenSince == 0)
			m_OwnerFrozenSince = Now;
	}
	else
		m_OwnerFrozenSince = 0;

	// autonomous: notice that the owner is stuck in freeze
	if(g_Config.m_TcBotAuto && g_Config.m_TcBotAutoRescue && (m_Mode == MODE_IDLE || m_Mode == MODE_FOLLOW || m_Mode == MODE_STAY) &&
		OwnerFrozen && Now - m_OwnerFrozenSince > Freq / 2 && Now > m_RescueCooldown && NearFreeze(OwnerPos))
	{
		SetMode(MODE_RESCUE);
		Say("You are frozen, coming to help.");
	}

	SWant Want;
	Want.m_Aim = OwnerPos - DummyPos;

	switch(m_Mode)
	{
	case MODE_COME:
		Navigate(Want, Dummy, OwnerPos, 48.0f);
		if(OwnerDist < 90.0f)
		{
			SetMode(MODE_STAY);
			Say("I'm here.");
		}
		else if(Now - m_ModeStart > 30 * Freq)
		{
			SetMode(MODE_IDLE);
			Say("Can't reach you, giving up.");
		}
		break;

	case MODE_FOLLOW:
		if(OwnerDist > g_Config.m_TcBotFollowDistance)
			Navigate(Want, Dummy, OwnerPos, g_Config.m_TcBotFollowDistance * 0.5f);
		else
			Navigate(Want, Dummy, DummyPos, 8.0f);
		break;

	case MODE_STAY:
		Navigate(Want, Dummy, DummyPos, 8.0f);
		Want.m_Aim = OwnerPos - DummyPos;
		break;

	case MODE_RESCUE:
	{
		const bool InFreeze = NearFreeze(OwnerPos);
		if(!OwnerFrozen || !InFreeze)
		{
			if(m_OutOfFreezeSince == 0)
				m_OutOfFreezeSince = Now;
			if(!OwnerFrozen || Now - m_OutOfFreezeSince > Freq / 2)
			{
				SetMode(g_Config.m_TcBotAuto && g_Config.m_TcBotAutoFollow ? MODE_FOLLOW : MODE_STAY);
				Say("Done.");
				break;
			}
		}
		else
			m_OutOfFreezeSince = 0;

		if(Now - m_ModeStart > 25 * Freq)
		{
			m_RescueCooldown = Now + 10 * Freq;
			SetMode(MODE_IDLE);
			Say("Can't pull you out, giving up.");
			break;
		}

		const int SafeDir = FindSafeDirection(OwnerPos);
		const vec2 Stand = OwnerPos + vec2(SafeDir * 90.0f, 0.0f);
		const bool CanHook = OwnerDist < 280.0f && LineClear(DummyPos, OwnerPos);
		if(!CanHook)
		{
			Navigate(Want, Dummy, Stand, 30.0f);
		}
		else
		{
			// hook the owner and walk to the safe side: the hook drags him out
			Want.m_Aim = OwnerPos - DummyPos;
			Want.m_Hook = true;
			Want.m_Dir = SafeDir;
			if(SafeDir != 0)
			{
				const bool Grounded = Collision()->IsOnGround(DummyPos, CCharacterCore::PhysicalSize());
				const float AheadX = DummyPos.x + SafeDir * 34.0f;
				if(Grounded && Collision()->CheckPoint(AheadX, DummyPos.y + 10.0f))
					Want.m_Jump = true;
				if(Grounded && (IsDangerous(vec2(AheadX + SafeDir * 8.0f, DummyPos.y)) || IsDangerous(vec2(AheadX + SafeDir * 8.0f, DummyPos.y + 16.0f))))
					Want.m_Dir = 0;
			}
			else
			{
				Want.m_Jump = Collision()->IsOnGround(DummyPos, CCharacterCore::PhysicalSize());
			}
		}
		break;
	}

	case MODE_IDLE:
	default:
		if(g_Config.m_TcBotAutoFollow && OwnerDist > g_Config.m_TcBotFollowDistance)
			Navigate(Want, Dummy, OwnerPos, g_Config.m_TcBotFollowDistance * 0.5f);
		else
		{
			Navigate(Want, Dummy, DummyPos, 8.0f);
			if(g_Config.m_TcBotIdleFun)
			{
				if(Now > m_NextIdleAction)
				{
					m_NextIdleAction = Now + (3 + rand() % 7) * Freq;
					const int Action = rand() % 3;
					if(Action == 0)
					{
						const float Angle = (float)(rand() % 628) / 100.0f;
						m_IdleAim = vec2(std::cos(Angle), std::sin(Angle)) * 120.0f;
						m_GlanceUntil = Now + 2 * Freq;
					}
					else if(Action == 1)
						m_IdleHop = true;
				}
				if(Now < m_GlanceUntil)
					Want.m_Aim = m_IdleAim;
				if(m_IdleHop)
				{
					Want.m_Jump = true;
					m_IdleHop = false;
				}
			}
		}
		break;
	}

	Apply(Input, Want);
	return true;
}
