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
#include <initializer_list>
#include <cmath>
#include <cstdlib>


void CBot::OnConsoleInit()
{
	Console()->Register("tc_bot_cmd", "r[command]", CFGFLAG_CLIENT, ConBot, this, "Control the dummy helper bot: come, follow, stay, free, spar, berserk, stop");
}

void CBot::ConBot(IConsole::IResult *pResult, void *pUserData)
{
	CBot *pSelf = static_cast<CBot *>(pUserData);
	if(!pSelf->ExecuteCommand(pResult->GetString(0)))
		pSelf->Say("Не понял команду. Напиши help.");
}

void CBot::OnReset()
{
	m_Mode = MODE_IDLE;
	m_PrevJump = false;
	m_WasActive = false;
	m_HookCooldown = 0;
	m_GrenadeCooldown = 0;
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
	case MODE_SPAR: return "Sparring with you";
	case MODE_BERSERK: return "Berserk training with you";
	default: return "Idle (autonomous)";
	}
}

void CBot::Say(const char *pText) const
{
	// never print before the game is running (e.g. while config files are executed at startup)
	if(Client()->State() != IClient::STATE_ONLINE)
		return;
	char aBuf[256];
	str_format(aBuf, sizeof(aBuf), "[%s] %s", g_Config.m_TcBotName, pText);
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

	const auto Is = [&](std::initializer_list<const char *> Names) {
		for(const char *pName : Names)
		{
			if(str_comp_nocase(aCmd, pName) == 0)
				return true;
		}
		return false;
	};

	if(Is({"come", "сюда", "подойди", "ко мне"}))
	{
		SetMode(MODE_COME);
		Say("Иду к тебе!");
	}
	else if(Is({"follow", "за мной", "следуй", "иди за мной"}))
	{
		SetMode(MODE_FOLLOW);
		Say("Иду за тобой.");
	}
	else if(Is({"stay", "стой", "стоять", "жди"}))
	{
		SetMode(MODE_STAY);
		Say("Стою на месте.");
	}
	else if(Is({"free", "unfreeze", "rescue", "вытащи", "освободи", "помоги"}))
	{
		m_RescueCooldown = 0;
		SetMode(MODE_RESCUE);
		Say("Сейчас вытащу тебя!");
	}
	else if(Is({"spar", "спарринг", "бой"}))
	{
		SetMode(MODE_SPAR);
		Say("Давай потренируемся! Я буду бить только тебя.");
	}
	else if(Is({"berserk", "берсерк", "злой"}))
	{
		SetMode(MODE_BERSERK);
		Say("РРРАААА! Берегись, я иду на тебя! (Это тренировка: бью только тебя.)");
	}
	else if(Is({"stop", "cancel", "отмена", "хватит"}))
	{
		SetMode(MODE_IDLE);
		Say("Ладно, отменяю задачу.");
	}
	else if(Is({"help", "помощь"}))
	{
		Say("Команды: сюда, за мной, стой, вытащи, спарринг, берсерк, отмена.");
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
	const auto &Data = GameClient()->m_aClients[ClientId];
	if(Data.m_FreezeEnd != 0 || Data.m_Predicted.m_FreezeEnd != 0)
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

// -1 / +1: side where freeze is closest to Pos (within 10 tiles, stops at walls). 0 = none.
int CBot::FindFreezeDirection(vec2 Pos) const
{
	bool Blocked[2] = {false, false};
	for(int Step = 1; Step <= 10; Step++)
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
			if(NearFreeze(Probe))
				return (int)Dir;
		}
	}
	return 0;
}

bool CBot::HasWeapon(int ClientId, int Weapon) const
{
	if(Weapon == WEAPON_HAMMER)
		return true;
	const auto &Character = GameClient()->m_Snap.m_aCharacters[ClientId];
	if(!Character.m_HasExtendedData)
		return Character.m_Cur.m_Weapon == Weapon && Character.m_Cur.m_AmmoCount != 0;
	const int Flags = Character.m_ExtendedData.m_Flags;
	switch(Weapon)
	{
	case WEAPON_GUN: return (Flags & CHARACTERFLAG_WEAPON_GUN) != 0;
	case WEAPON_SHOTGUN: return (Flags & CHARACTERFLAG_WEAPON_SHOTGUN) != 0;
	case WEAPON_GRENADE: return (Flags & CHARACTERFLAG_WEAPON_GRENADE) != 0;
	case WEAPON_LASER: return (Flags & CHARACTERFLAG_WEAPON_LASER) != 0;
	default: return false;
	}
}

// Select the weapon; shoot only once it is really in the hand and has ammo.
void CBot::UseWeapon(SWant &Want, int ClientId, int Weapon, vec2 Aim) const
{
	const CNetObj_Character &Cur = GameClient()->m_Snap.m_aCharacters[ClientId].m_Cur;
	Want.m_Weapon = Weapon;
	Want.m_Aim = Aim;
	Want.m_Fire = Cur.m_Weapon == Weapon && Cur.m_AmmoCount != 0;
}

void CBot::ReleaseAll(CNetObj_PlayerInput &Input)
{
	Input.m_Direction = 0;
	Input.m_Jump = 0;
	Input.m_Hook = 0;
	if((m_FireCount & 1) != 0)
		m_FireCount++;
	Input.m_Fire = m_FireCount & INPUT_STATE_MASK;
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
	// shooting is pulsed (press / release every tick) so every weapon fires as soon as it is reloaded
	if(Want.m_Fire)
		m_FireCount++;
	else if((m_FireCount & 1) != 0)
		m_FireCount++;
	Input.m_Fire = m_FireCount & INPUT_STATE_MASK;
	Input.m_WantedWeapon = Want.m_Weapon >= 0 ? Want.m_Weapon + 1 : 0;
	Input.m_TargetX = (int)Want.m_Aim.x;
	Input.m_TargetY = (int)Want.m_Aim.y;
	if(Input.m_TargetX == 0 && Input.m_TargetY == 0)
		Input.m_TargetX = 1;
}

float CBot::HookReach() const
{
	return GameClient()->m_aTuning[!g_Config.m_ClDummy].m_HookLength - 12.0f;
}

// true if there is freeze / death below Pos (before any floor) within MaxDist
bool CBot::DangerBelow(vec2 Pos, float MaxDist) const
{
	for(float Y = 16.0f; Y <= MaxDist; Y += 16.0f)
	{
		const vec2 Probe = Pos + vec2(0.0f, Y);
		if(Collision()->CheckPoint(Probe))
			return false;
		if(IsDangerous(Probe))
			return true;
	}
	return false;
}

// Fan-search for a hookable wall / ceiling point on the way to Toward.
// Escape: look for an anchor above us (to get out of a fall into freeze / death).
bool CBot::FindHookAnchor(vec2 Pos, vec2 Toward, bool Escape, vec2 &Anchor) const
{
	const float Reach = HookReach();
	const float ToLen = length(Toward);
	const vec2 Tn = ToLen > 1.0f ? Toward / ToLen : vec2(0.0f, -1.0f);
	const vec2 Base = Escape ? vec2(0.0f, -1.0f) : normalize(Tn + vec2(0.0f, -0.9f));
	const float BaseAngle = std::atan2(Base.y, Base.x);

	float BestScore = -1.0e9f;
	bool Found = false;
	for(int Off = -96; Off <= 96; Off += 12)
	{
		const float Angle = BaseAngle + (float)Off * (pi / 180.0f);
		const vec2 Dir(std::cos(Angle), std::sin(Angle));
		vec2 Hit;
		// only plain solid tiles can be hooked (not nohook, death, freeze)
		if(Collision()->IntersectLine(Pos, Pos + Dir * Reach, &Hit, nullptr) != TILE_SOLID)
			continue;
		const vec2 Rel = Hit - Pos;
		const float Dist = length(Rel);
		if(Dist < 56.0f)
			continue;

		float Score;
		if(Escape)
		{
			if(Rel.y > -32.0f)
				continue;
			Score = -std::abs((float)Off) * 0.5f + Dist * 0.05f;
		}
		else
		{
			const float Along = dot(Rel / Dist, Tn);
			if(Along < 0.15f)
				continue;
			Score = Along * 100.0f + std::min(Dist, 300.0f) * 0.1f - std::abs((float)Off) * 0.2f;
		}
		if(Score > BestScore)
		{
			BestScore = Score;
			Anchor = Hit;
			Found = true;
		}
	}
	return Found;
}

// Reactive steering (no path finding): walk, jump over walls and gaps, swing with the hook
// to cover distance and to climb, never walk into freeze / death tiles on the ground.
void CBot::Navigate(SWant &Want, int DummyCid, vec2 Target, float StopDist)
{
	const auto &Me = GameClient()->m_aClients[DummyCid];
	const vec2 Pos = Me.m_RenderPos;
	const vec2 Vel = Me.m_Predicted.m_Vel;
	const float Dx = Target.x - Pos.x;
	const float Dy = Target.y - Pos.y;
	const bool Grounded = Collision()->IsOnGround(Pos, CCharacterCore::PhysicalSize());
	const int64_t Now = time_get();
	const int64_t Freq = time_freq();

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

	// target is above: jump / air jump (the hook below does the real climbing)
	if(Dy < -50.0f && std::abs(Dx) < 200.0f)
	{
		if(Grounded)
			Want.m_Jump = true;
		else if(Vel.y > 0.5f && !(Me.m_Predicted.m_Jumped & 2))
			Want.m_Jump = true;
	}

	// ---- hook: swing to the target, climb, or save yourself from a fall into freeze / death ----
	const CNetObj_Character &Cur = GameClient()->m_Snap.m_aCharacters[DummyCid].m_Cur;
	const float Dist = length(Target - Pos);
	const vec2 Tn = Dist > 1.0f ? (Target - Pos) / Dist : vec2(0.0f, -1.0f);
	const bool Escape = !Grounded && Vel.y > 2.0f && DangerBelow(Pos, 224.0f);
	const bool WantTravel = Dist > StopDist + 150.0f || Dy < -70.0f;

	if(Now >= m_HookCooldown)
	{
		if(Cur.m_HookState == HOOK_GRABBED)
		{
			const vec2 Anchor((float)Cur.m_HookX, (float)Cur.m_HookY);
			const vec2 Rel = Anchor - Pos;
			const bool Passed = !Escape && dot(Rel, Tn) < 16.0f; // anchor is behind us now
			const bool Timeout = Now - m_HookStart > 2 * Freq;
			const bool KeepHooking = (WantTravel || Escape) && !Passed && !Timeout && Cur.m_HookedPlayer < 0;
			if(KeepHooking)
			{
				Want.m_Hook = true;
				Want.m_Aim = Rel;
				if(!Escape && std::abs(Dx) > StopDist)
					Want.m_Dir = Dx > 0.0f ? 1 : -1; // pump speed while swinging
			}
			else
			{
				m_HookCooldown = Now + Freq / 6;
			}
		}
		else if(Cur.m_HookState == HOOK_FLYING)
		{
			Want.m_Hook = true;
			Want.m_Aim = m_HookAim;
		}
		else if((Cur.m_HookState == HOOK_IDLE || Cur.m_HookState == HOOK_RETRACTED) && (WantTravel || Escape))
		{
			vec2 Anchor;
			if(FindHookAnchor(Pos, Target - Pos, Escape, Anchor))
			{
				m_HookAim = Anchor - Pos;
				m_HookStart = Now;
				Want.m_Hook = true;
				Want.m_Aim = m_HookAim;
			}
		}
	}

	// no hook anchor to climb with: grenade jump (blast under our feet)
	if(g_Config.m_TcBotWeapons && Grounded && Dy < -110.0f && !Want.m_Hook && Cur.m_HookState == HOOK_IDLE &&
		Now >= m_GrenadeCooldown && HasWeapon(DummyCid, WEAPON_GRENADE))
	{
		UseWeapon(Want, DummyCid, WEAPON_GRENADE, vec2(Tn.x * 40.0f, 100.0f));
		Want.m_Jump = true;
		if(Want.m_Fire)
			m_GrenadeCooldown = Now + Freq * 6 / 5;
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
	if(!m_WasActive)
		m_FireCount = Input.m_Fire;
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
		Say("Ты завис! Бегу на помощь!");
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
			Say("Я тут.");
		}
		else if(Now - m_ModeStart > 30 * Freq)
		{
			SetMode(MODE_IDLE);
			Say("Не могу до тебя добраться, сдаюсь.");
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

	case MODE_BERSERK:
	{
		// PvP training: the ONLY target is the owner (the player who started this mode)
		if(Now - m_ModeStart > 120 * Freq)
		{
			SetMode(MODE_STAY);
			Say("Фух, устал. Хорошая тренировка!");
			break;
		}
		if(OwnerFrozen)
		{
			// fair play: wait until you can move again
			Navigate(Want, Dummy, DummyPos, 8.0f);
			Want.m_Aim = OwnerPos - DummyPos;
			break;
		}
		const int FreezeDir = FindFreezeDirection(OwnerPos);
		Navigate(Want, Dummy, OwnerPos - vec2(FreezeDir * 44.0f, 0.0f), OwnerDist > 90.0f ? 20.0f : 12.0f);
		if(g_Config.m_TcBotWeapons && LineClear(DummyPos, OwnerPos))
		{
			vec2 Aim = OwnerPos - DummyPos;
			if(OwnerDist < 70.0f)
				UseWeapon(Want, Dummy, WEAPON_HAMMER, Aim);
			else if(OwnerDist <= 380.0f && HasWeapon(Dummy, WEAPON_SHOTGUN))
				UseWeapon(Want, Dummy, WEAPON_SHOTGUN, Aim); // pulls you into hammer range
			else if(OwnerDist >= 120.0f && OwnerDist <= 350.0f && HasWeapon(Dummy, WEAPON_GRENADE))
			{
				Aim.y -= OwnerDist * 0.08f; // grenade drops
				UseWeapon(Want, Dummy, WEAPON_GRENADE, Aim);
			}
			else if(OwnerDist <= 450.0f && HasWeapon(Dummy, WEAPON_GUN))
				UseWeapon(Want, Dummy, WEAPON_GUN, Aim);
		}
		else if(!g_Config.m_TcBotWeapons && OwnerDist < 70.0f && LineClear(DummyPos, OwnerPos))
		{
			UseWeapon(Want, Dummy, WEAPON_HAMMER, OwnerPos - DummyPos);
		}

		// hook the owner: drags you into hammer range (hook + hammer combo)
		if(OwnerDist > 40.0f && OwnerDist < HookReach() && LineClear(DummyPos, OwnerPos))
		{
			const CNetObj_Character &DummyCur = GameClient()->m_Snap.m_aCharacters[Dummy].m_Cur;
			// let go of a wall first, otherwise the hook never switches to the owner
			Want.m_Hook = !(DummyCur.m_HookState == HOOK_GRABBED && DummyCur.m_HookedPlayer != Owner);
			Want.m_Aim = OwnerPos - DummyPos; // the hook and the weapon share one aim
		}
		break;
	}

	case MODE_SPAR:
	{
		// only ever the owner (the player who started the sparring) is the target
		if(Now - m_ModeStart > 90 * Freq)
		{
			SetMode(MODE_STAY);
			Say("Хватит на сегодня.");
			break;
		}
		// stand on the side opposite to the nearest freeze, so the hit pushes you towards it
		const int FreezeDir = FindFreezeDirection(OwnerPos);
		Navigate(Want, Dummy, OwnerPos - vec2(FreezeDir * 44.0f, 0.0f), 12.0f);
		if(OwnerDist < 70.0f && LineClear(DummyPos, OwnerPos))
			UseWeapon(Want, Dummy, WEAPON_HAMMER, OwnerPos - DummyPos);
		break;
	}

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
				Say("Готово!");
				break;
			}
		}
		else
			m_OutOfFreezeSince = 0;

		if(Now - m_ModeStart > 25 * Freq)
		{
			m_RescueCooldown = Now + 10 * Freq;
			SetMode(MODE_IDLE);
			Say("Не получается тебя вытащить, сдаюсь.");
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
			const CNetObj_Character &DummyCur = GameClient()->m_Snap.m_aCharacters[Dummy].m_Cur;
			// let go of any wall first, otherwise the hook never switches to the owner
			Want.m_Hook = !(DummyCur.m_HookState == HOOK_GRABBED && DummyCur.m_HookedPlayer != Owner);
			Want.m_Dir = SafeDir;
			// the shotgun pulls the target towards the shooter
			if(g_Config.m_TcBotWeapons && OwnerDist < 380.0f && HasWeapon(Dummy, WEAPON_SHOTGUN))
				UseWeapon(Want, Dummy, WEAPON_SHOTGUN, OwnerPos - DummyPos);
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
