#include "bot.h"

#include <base/io.h>
#include <base/time.h>
#include <base/vmath.h>

#include <engine/client.h>
#include <engine/map.h>
#include <engine/shared/config.h>
#include <engine/storage.h>

#include <game/client/components/chat.h>
#include <game/client/gameclient.h>
#include <game/collision.h>
#include <game/gamecore.h>
#include <game/mapitems.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <initializer_list>
#include <queue>
#include <string>
#include <unordered_map>
#include <vector>
#include <cmath>
#include <cstdlib>


static const char *Pick(std::initializer_list<const char *> List)
{
	return *(List.begin() + rand() % (int)List.size());
}

void CBot::OnConsoleInit()
{
	Console()->Register("tc_bot_cmd", "r[command]", CFGFLAG_CLIENT, ConBot, this, "Control the dummy helper bot: come, follow, stay, free, spar, berserk, fly, throw, stop");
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
	m_Path.clear();
	m_PathTime = 0;
	m_StuckLevel = 0;
	m_UnstuckUntil = 0;
	m_FlyThrow = false;
	m_OwnerFrozenSince = 0;
}

void CBot::OnMapLoad()
{
	OnReset();
	LoadProfile(); // settings saved for this map, if any
}

bool CBot::Standalone() const
{
	return g_Config.m_TcBotStandalone != 0;
}

// the player the bot helps: you (main tee) with a dummy bot, or the player with the configured name for a standalone bot
int CBot::OwnerId() const
{
	if(!Standalone())
		return GameClient()->m_aLocalIds[g_Config.m_ClDummy];
	if(g_Config.m_TcBotOwner[0] == '\0')
		return -1;
	const int Self = GameClient()->m_aLocalIds[g_Config.m_ClDummy];
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i != Self && GameClient()->m_aClients[i].m_Active && str_comp(GameClient()->m_aClients[i].m_aName, g_Config.m_TcBotOwner) == 0)
			return i;
	}
	return -1;
}

// the tee that the bot controls
int CBot::DummyId() const
{
	return Standalone() ? GameClient()->m_aLocalIds[g_Config.m_ClDummy] : GameClient()->m_aLocalIds[!g_Config.m_ClDummy];
}

int CBot::TuneIndex() const
{
	return Standalone() ? g_Config.m_ClDummy : !g_Config.m_ClDummy;
}

// standalone bots stand next to each other instead of on the same pixel
vec2 CBot::Formation() const
{
	return Standalone() ? vec2((g_Config.m_TcBotIndex - 2) * 56.0f, 0.0f) : vec2(0.0f, 0.0f);
}

const char *CBot::BotName() const
{
	static const char *s_apNames[] = {"Бублик", "Пончик", "Рогалик"};
	return Standalone() ? s_apNames[std::clamp(g_Config.m_TcBotIndex, 1, 3) - 1] : g_Config.m_TcBotName;
}

bool CBot::Ready() const
{
	if(Client()->State() != IClient::STATE_ONLINE || (!Standalone() && !Client()->DummyConnected()))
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
	case MODE_FLY: return "Flying with you";
	default: return "Idle (autonomous)";
	}
}

void CBot::Say(const char *pText) const
{
	// never print before the game is running (e.g. while config files are executed at startup)
	if(Client()->State() != IClient::STATE_ONLINE)
		return;
	char aBuf[256];
	if(Standalone())
	{
		const int64_t Now = time_get();
		if(Now - m_LastChatSend < time_freq() * 3 / 2)
			return; // do not flood the chat
		m_LastChatSend = Now;
		str_format(aBuf, sizeof(aBuf), "[%s] %s", BotName(), pText);
		GameClient()->m_Chat.SendChat(0, aBuf);
		return;
	}
	str_format(aBuf, sizeof(aBuf), "[%s] %s", BotName(), pText);
	GameClient()->m_Chat.Echo(aBuf);
}

void CBot::SetMode(EMode Mode)
{
	m_Mode = Mode;
	m_ModeStart = time_get();
	m_OutOfFreezeSince = 0;
	m_FlyThrow = false;
	m_StuckLevel = 0;
	m_Path.clear();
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
	else if(Is({"fly", "лети", "полёт", "полет"}))
	{
		SetMode(MODE_FLY);
		Say("Полетели! Хукни меня и держись, лечу туда, куда целишься.");
	}
	else if(Is({"throw", "бросок", "брось"}))
	{
		SetMode(MODE_FLY);
		m_FlyThrow = true;
		Say("Целься, куда бросать! Хукаю и кидаю.");
	}
	else if(Is({"stop", "cancel", "отмена", "хватит"}))
	{
		SetMode(MODE_IDLE);
		Say("Ладно, отменяю задачу.");
	}
	else if(Is({"help", "помощь"}))
	{
		Say("Команды: сюда, за мной, стой, вытащи, спарринг, берсерк, лети, бросок, отмена.");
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

	const char *pCommand = pMsg->m_pMessage + PrefixLen;
	if(Standalone())
	{
		while(*pCommand == ' ')
			pCommand++;
		// "!2 come": only bot number 2 listens, "!all come" / "!come": everybody
		if(pCommand[0] >= '1' && pCommand[0] <= '3' && pCommand[1] == ' ')
		{
			if(pCommand[0] - '0' != g_Config.m_TcBotIndex)
				return;
			pCommand += 2;
		}
		else if(str_startswith(pCommand, "all "))
		{
			pCommand += 4;
		}
	}
	ExecuteCommand(pCommand);
}

// ---- path finding over the tile map -------------------------------------------------
// Nodes are "standing cells" (empty tile with solid floor below, no freeze / death in it).
// Edges: walk, walk off a ledge and fall, jump up 1-4 tiles, jump over a gap of 1-3 tiles.
// The hook is not planned (it is used opportunistically while following the route).
bool CBot::PlanPath(vec2 From, vec2 To, std::vector<vec2> &Out) const
{
	const int W = Collision()->GetWidth();
	const int H = Collision()->GetHeight();
	if(W <= 0 || H <= 0)
		return false;

	const auto Solid = [&](int x, int y) {
		if(x < 0 || y < 0 || x >= W || y >= H)
			return true;
		return Collision()->CheckPoint(x * 32.0f + 16.0f, y * 32.0f + 16.0f);
	};
	const auto Bad = [&](int x, int y) {
		return IsDangerous(vec2(x * 32.0f + 16.0f, y * 32.0f + 16.0f));
	};
	const auto Stand = [&](int x, int y) {
		return !Solid(x, y) && Solid(x, y + 1) && !Bad(x, y);
	};

	int SX = (int)(From.x / 32.0f);
	int SY = (int)(From.y / 32.0f);
	if(!Stand(SX, SY))
	{
		bool Found = false;
		for(int d = 1; d <= 3 && !Found; d++)
		{
			if(Stand(SX, SY + d))
			{
				SY += d;
				Found = true;
			}
		}
		if(!Found)
			return false;
	}

	int GX = (int)(To.x / 32.0f);
	int GY = (int)(To.y / 32.0f);
	{
		bool Found = false;
		for(int dy = 0; dy <= 12 && !Found; dy++)
		{
			for(int dx = 0; dx <= 3 && !Found; dx++)
			{
				for(int Sgn = -1; Sgn <= 1 && !Found; Sgn += 2)
				{
					if(Stand(GX + Sgn * dx, GY + dy))
					{
						GX += Sgn * dx;
						GY += dy;
						Found = true;
					}
				}
			}
		}
		if(!Found)
			return false;
	}

	struct SEntry
	{
		float m_F;
		int m_Key;
		bool operator>(const SEntry &Other) const { return m_F > Other.m_F; }
	};
	const auto Key = [&](int x, int y) { return y * W + x; };
	const auto Heur = [&](int x, int y) { return std::sqrt((float)((x - GX) * (x - GX) + (y - GY) * (y - GY))); };

	std::priority_queue<SEntry, std::vector<SEntry>, std::greater<SEntry>> Open;
	std::unordered_map<int, float> G;
	std::unordered_map<int, int> Parent;
	const int StartKey = Key(SX, SY);
	const int GoalKey = Key(GX, GY);
	G[StartKey] = 0.0f;
	Open.push({Heur(SX, SY), StartKey});

	int Expanded = 0;
	bool Reached = false;
	while(!Open.empty() && Expanded < 6000)
	{
		const SEntry Top = Open.top();
		Open.pop();
		if(Top.m_Key == GoalKey)
		{
			Reached = true;
			break;
		}
		const int x = Top.m_Key % W;
		const int y = Top.m_Key / W;
		const float GCur = G[Top.m_Key];
		if(Top.m_F > GCur + Heur(x, y) + 0.001f)
			continue; // outdated queue entry
		Expanded++;

		const auto Relax = [&](int nx, int ny, float Cost) {
			const int NKey = Key(nx, ny);
			const float NG = GCur + Cost;
			const auto It = G.find(NKey);
			if(It == G.end() || NG < It->second)
			{
				G[NKey] = NG;
				Parent[NKey] = Top.m_Key;
				Open.push({NG + Heur(nx, ny), NKey});
			}
		};

		// walk and fall
		for(int s = -1; s <= 1; s += 2)
		{
			const int nx = x + s;
			if(Stand(nx, y))
			{
				Relax(nx, y, 1.0f);
				continue;
			}
			if(Solid(nx, y) || Bad(nx, y))
				continue;
			int Land = -1;
			for(int yy = y + 1; yy < y + 24 && yy < H; yy++)
			{
				if(Solid(nx, yy))
				{
					Land = yy - 1;
					break;
				}
				if(Bad(nx, yy))
					break;
			}
			if(Land > y && Stand(nx, Land))
				Relax(nx, Land, 2.0f + (Land - y) * 0.5f);
		}

		// jump up
		for(int h = 1; h <= 4; h++)
		{
			if(Solid(x, y - h) || Bad(x, y - h))
				break;
			for(int dx = -2; dx <= 2; dx++)
			{
				const int nx = x + dx;
				const int ny = y - h;
				if(!Stand(nx, ny))
					continue;
				if(std::abs(dx) == 2 && (Solid(x + (dx > 0 ? 1 : -1), ny) || Bad(x + (dx > 0 ? 1 : -1), ny)))
					continue;
				Relax(nx, ny, 2.0f + h + (h >= 4 ? 2.0f : 0.0f) + std::abs(dx) * 0.5f); // 4 tiles needs a perfect jump
			}
		}

		// jump over a gap (landing on the same level or lower)
		for(int s = -1; s <= 1; s += 2)
		{
			for(int Dist = 2; Dist <= 4; Dist++)
			{
				bool Clear = true;
				for(int k = 1; k <= Dist && Clear; k++)
				{
					if(Solid(x + s * k, y) || Solid(x + s * k, y - 1) || Bad(x + s * k, y - 1))
						Clear = false; // (freeze / death on the floor row can be jumped over)
				}
				if(!Clear)
					break;
				const int nx = x + s * Dist;
				for(int dy = 0; dy <= 3; dy++)
				{
					const int ny = y + dy;
					if(Solid(nx, ny))
						break;
					if(Stand(nx, ny))
					{
						Relax(nx, ny, Dist * 1.5f + dy * 0.5f);
						break;
					}
				}
			}
		}
	}
	if(!Reached)
		return false;

	Out.clear();
	int Cur = GoalKey;
	int Guard = 0;
	while(Cur != StartKey && Guard++ < 4000)
	{
		Out.emplace_back((Cur % W) * 32.0f + 16.0f, (Cur / W) * 32.0f + 18.0f);
		const auto It = Parent.find(Cur);
		if(It == Parent.end())
			return false;
		Cur = It->second;
	}
	std::reverse(Out.begin(), Out.end());
	return !Out.empty();
}

// Like Navigate, but plans a route over the map when the target is far away.
void CBot::GoTo(SWant &Want, int DummyCid, vec2 Target, float StopDist)
{
	const vec2 Pos = GameClient()->m_aClients[DummyCid].m_RenderPos;
	if(!g_Config.m_TcBotPath || distance(Pos, Target) < 160.0f)
	{
		m_Path.clear();
		Navigate(Want, DummyCid, Target, StopDist);
		return;
	}

	const int64_t Now = time_get();
	const int64_t Freq = time_freq();
	const bool Grounded = Collision()->IsOnGround(Pos, CCharacterCore::PhysicalSize());
	const bool GoalMoved = distance(m_PathGoal, Target) > 64.0f;
	if(Grounded && (m_PathTime == 0 || Now - m_PathTime > 2 * Freq || (GoalMoved && Now - m_PathTime > Freq / 2) || (m_Path.empty() && Now - m_PathTime > Freq / 2)))
	{
		if(PlanPath(Pos, Target, m_Path))
			m_PathIndex = 0;
		else
			m_Path.clear();
		m_PathGoal = Target;
		m_PathTime = Now;
	}

	while(m_PathIndex < m_Path.size() && std::abs(Pos.x - m_Path[m_PathIndex].x) < 20.0f && std::abs(Pos.y - m_Path[m_PathIndex].y) < 28.0f)
		m_PathIndex++;
	if(m_PathIndex < m_Path.size())
	{
		const vec2 Waypoint = m_Path[m_PathIndex];
		m_PathJump = std::abs(Waypoint.x - Pos.x) > 56.0f && std::abs(Waypoint.y - Pos.y) < 40.0f;
		const bool AllowHook = m_StuckLevel >= 1 || Waypoint.y - Pos.y < -150.0f; // hook only for big climbs or when stuck
		Navigate(Want, DummyCid, Waypoint, 6.0f, AllowHook);
		m_PathJump = false;
	}
	else
	{
		Navigate(Want, DummyCid, Target, StopDist); // no route (or finished): plain steering
	}
}

// ---- per-map profiles and key binds --------------------------------------------------
static const char *PROFILE_FILE = "bot_profiles.txt";

const char *CBot::CurrentMapName() const
{
	IMap *pMap = GameClient()->Map();
	if(!pMap || !pMap->IsLoaded())
		return "";
	return pMap->BaseName();
}

static std::vector<std::string> ReadProfileLines(IStorage *pStorage, const char *pMapPrefix)
{
	std::vector<std::string> vLines;
	IOHANDLE File = pStorage->OpenFile(PROFILE_FILE, IOFLAG_READ, IStorage::TYPE_SAVE);
	if(!File)
		return vLines;
	char *pAll = io_read_all_str(File);
	io_close(File);
	if(!pAll)
		return vLines;
	std::string All(pAll);
	free(pAll);
	size_t Start = 0;
	while(Start < All.size())
	{
		size_t End = All.find('\n', Start);
		if(End == std::string::npos)
			End = All.size();
		std::string Line = All.substr(Start, End - Start);
		while(!Line.empty() && (Line.back() == '\r' || Line.back() == ' '))
			Line.pop_back();
		if(!Line.empty() && (pMapPrefix == nullptr || Line.compare(0, str_length(pMapPrefix), pMapPrefix) != 0))
			vLines.push_back(Line);
		Start = End + 1;
	}
	return vLines;
}

static bool WriteProfileLines(IStorage *pStorage, const std::vector<std::string> &vLines)
{
	IOHANDLE File = pStorage->OpenFile(PROFILE_FILE, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return false;
	bool Ok = true;
	for(const std::string &Line : vLines)
	{
		if(!io_write(File, Line.c_str(), (unsigned)Line.size()) || !io_write_newline(File))
			Ok = false;
	}
	return io_close(File) == 0 && Ok;
}

bool CBot::SaveProfile() const
{
	const char *pMap = CurrentMapName();
	if(pMap[0] == '\0')
		return false;
	char aPrefix[256];
	str_format(aPrefix, sizeof(aPrefix), "%s\t", pMap);
	std::vector<std::string> vLines = ReadProfileLines(Storage(), aPrefix);
	char aLine[512];
	str_format(aLine, sizeof(aLine), "%s%d %d %d %d %d %d %d %d %d", aPrefix, g_Config.m_TcBotAuto, g_Config.m_TcBotAutoFollow, g_Config.m_TcBotAutoRescue,
		g_Config.m_TcBotIdleFun, g_Config.m_TcBotWeapons, g_Config.m_TcBotFollowDistance, g_Config.m_TcBotChatter, g_Config.m_TcBotPath, g_Config.m_TcBotUnfreeze);
	vLines.emplace_back(aLine);
	return WriteProfileLines(Storage(), vLines);
}

bool CBot::DeleteProfile() const
{
	const char *pMap = CurrentMapName();
	if(pMap[0] == '\0')
		return false;
	char aPrefix[256];
	str_format(aPrefix, sizeof(aPrefix), "%s\t", pMap);
	return WriteProfileLines(Storage(), ReadProfileLines(Storage(), aPrefix));
}

bool CBot::LoadProfile() const
{
	const char *pMap = CurrentMapName();
	if(pMap[0] == '\0')
		return false;
	char aPrefix[256];
	str_format(aPrefix, sizeof(aPrefix), "%s\t", pMap);
	IOHANDLE File = Storage()->OpenFile(PROFILE_FILE, IOFLAG_READ, IStorage::TYPE_SAVE);
	if(!File)
		return false;
	char *pAll = io_read_all_str(File);
	io_close(File);
	if(!pAll)
		return false;
	bool Loaded = false;
	const std::string All(pAll);
	free(pAll);
	size_t Start = 0;
	while(Start < All.size() && !Loaded)
	{
		size_t End = All.find('\n', Start);
		if(End == std::string::npos)
			End = All.size();
		const std::string Line = All.substr(Start, End - Start);
		Start = End + 1;
		if(Line.compare(0, str_length(aPrefix), aPrefix) != 0)
			continue;
		int V[9];
		if(sscanf(Line.c_str() + str_length(aPrefix), "%d %d %d %d %d %d %d %d %d", &V[0], &V[1], &V[2], &V[3], &V[4], &V[5], &V[6], &V[7], &V[8]) != 9)
			continue;
		const auto Flag = [](int Value) { return Value != 0 ? 1 : 0; };
		g_Config.m_TcBotAuto = Flag(V[0]);
		g_Config.m_TcBotAutoFollow = Flag(V[1]);
		g_Config.m_TcBotAutoRescue = Flag(V[2]);
		g_Config.m_TcBotIdleFun = Flag(V[3]);
		g_Config.m_TcBotWeapons = Flag(V[4]);
		g_Config.m_TcBotFollowDistance = std::clamp(V[5], 64, 600);
		g_Config.m_TcBotChatter = Flag(V[6]);
		g_Config.m_TcBotPath = Flag(V[7]);
		g_Config.m_TcBotUnfreeze = Flag(V[8]);
		Loaded = true;
	}
	return Loaded;
}

void CBot::BindDefaultKeys() const
{
	static const char *s_apBinds[][2] = {{"f5", "come"}, {"f6", "follow"}, {"f7", "stay"}, {"f8", "free"}, {"f9", "stop"}};
	for(const auto &Bind : s_apBinds)
	{
		char aBuf[128];
		str_format(aBuf, sizeof(aBuf), "bind %s \"tc_bot_cmd %s\"", Bind[0], Bind[1]);
		Console()->ExecuteLine(aBuf, IConsole::CLIENT_ID_UNSPECIFIED);
	}
}

// ---- several bots: separate client processes ----------------------------------------
static void AppendQuoted(char *pDst, int DstSize, const char *pSrc)
{
	char aEscaped[128];
	int j = 0;
	for(int i = 0; pSrc[i] != '\0' && j < (int)sizeof(aEscaped) - 3; i++)
	{
		if(pSrc[i] == '"' || pSrc[i] == '\\')
			aEscaped[j++] = '\\';
		aEscaped[j++] = pSrc[i];
	}
	aEscaped[j] = '\0';
	str_append(pDst, "\"", DstSize);
	str_append(pDst, aEscaped, DstSize);
	str_append(pDst, "\"", DstSize);
}

bool CBot::LaunchBots(int Count)
{
	if(Standalone() || Client()->State() != IClient::STATE_ONLINE)
		return false;
	const int Owner = GameClient()->m_aLocalIds[g_Config.m_ClDummy];
	if(Owner < 0)
		return false;
	Count = std::clamp(Count, 1, 3);

	// servers allow 4 players per IP by default: you (+ your dummy) + bots
	NumBots();
	const int FreeSlots = 4 - (1 + (Client()->DummyConnected() ? 1 : 0)) - (int)m_vBots.size();
	if(FreeSlots <= 0)
	{
		Say("Нет свободных мест: на сервере обычно можно 4 игрока с одного IP.");
		return false;
	}
	if(Count > FreeSlots)
	{
		Count = FreeSlots;
		Say("Лимит 4 игрока с одного IP (ты и дамми тоже считаются), запускаю меньше ботов.");
	}

	char aExe[IO_MAX_PATH_LENGTH];
	Storage()->GetBinaryPath(PLAT_CLIENT_EXEC, aExe, sizeof(aExe));

	char aAddr[128];
	net_addr_str(&Client()->ServerAddress(), aAddr, sizeof(aAddr), true);

	static const char *s_apNicks[] = {"Bublik", "Ponchik", "Rogalik"};
	const int FirstIndex = (int)m_vBots.size() + 1;
	for(int Index = FirstIndex; Index < FirstIndex + Count && Index <= 3; Index++)
	{
		char aOwnerCmd[160] = "tc_bot_owner ";
		AppendQuoted(aOwnerCmd, sizeof(aOwnerCmd), GameClient()->m_aClients[Owner].m_aName);
		char aNameCmd[64];
		str_format(aNameCmd, sizeof(aNameCmd), "player_name \"%s\"", s_apNicks[Index - 1]);
		char aIndexCmd[64];
		str_format(aIndexCmd, sizeof(aIndexCmd), "tc_bot_index %d", Index);
		char aPasswordCmd[300] = "password ";
		AppendQuoted(aPasswordCmd, sizeof(aPasswordCmd), g_Config.m_Password);
		char aConnectCmd[200];
		str_format(aConnectCmd, sizeof(aConnectCmd), "connect %s", aAddr);

		// small, quiet windows; nothing of this is saved (see client.cpp)
		const char *apArgs[] = {
			"tc_bot_standalone 1", aOwnerCmd, aIndexCmd, "tc_bot 1", aNameCmd, aPasswordCmd,
			"snd_enable 0", "gfx_fullscreen 0", "gfx_borderless 0", "cl_showfps 1", aConnectCmd};
		const PROCESS Process = process_execute(aExe, EShellExecuteWindowState::BACKGROUND, apArgs, sizeof(apArgs) / sizeof(apArgs[0]));
		if(Process != INVALID_PROCESS)
			m_vBots.push_back(Process);
	}
	return !m_vBots.empty();
}

int CBot::NumBots()
{
	m_vBots.erase(std::remove_if(m_vBots.begin(), m_vBots.end(), [](PROCESS Process) { return !process_is_alive(Process); }), m_vBots.end());
	return (int)m_vBots.size();
}

void CBot::KillBots()
{
	for(PROCESS Process : m_vBots)
		process_kill(Process);
	m_vBots.clear();
}

// ---- liveliness ------------------------------------------------------------------
void CBot::OnRender()
{
	if(g_Config.m_TcBotDebug && g_Config.m_TcBot && Client()->State() == IClient::STATE_ONLINE && m_aDebug[0] != '\0')
	{
		const float Height = 300.0f;
		Graphics()->MapScreen({0.0f, 0.0f, Height * Graphics()->ScreenAspect(), Height});
		TextRender()->TextColor(1.0f, 1.0f, 0.4f, 1.0f);
		TextRender()->Text(5.0f, 40.0f, 5.0f, m_aDebug);
		TextRender()->TextColor(TextRender()->DefaultTextColor());
	}
	if(!g_Config.m_TcBot || !g_Config.m_TcBotChatter || Standalone() || Client()->State() != IClient::STATE_ONLINE || !Client()->DummyConnected())
	{
		m_OwnerWasAlive = false;
		return;
	}
	const int Owner = OwnerId();
	if(Owner < 0)
		return;

	const bool OwnerAlive = GameClient()->m_Snap.m_aCharacters[Owner].m_Active;
	if(m_OwnerWasAlive && !OwnerAlive && !GameClient()->m_SuppressEvents)
		Say(Pick({"Ой! Ты умер. Держись, я рядом!", "Не расстраивайся, в следующий раз получится.", "Эх, не повезло. Возрождайся, я подожду."}));
	m_OwnerWasAlive = OwnerAlive;

	const int64_t Now = time_get();
	const int64_t Freq = time_freq();
	if(m_NextChatter == 0)
		m_NextChatter = Now + 60 * Freq;
	if(Now > m_NextChatter)
	{
		m_NextChatter = Now + (90 + rand() % 120) * Freq;
		if(Ready() && (m_Mode == MODE_IDLE || m_Mode == MODE_STAY || m_Mode == MODE_FOLLOW))
			Say(Pick({"Скучно... Может, куда-нибудь сходим?", "Я тут, если что, зови.", "Классная карта!", "Хорошо идём.", "Не забудь про меня, я умею хукать!"}));
	}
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

// -1 / +1: side where freeze is closest to Pos (also pits below you). 0 = none / right below.
// The hammer pushes sideways and up (never down), so the horizontal side is what matters.
int CBot::FindFreezeDirection(vec2 Pos) const
{
	float BestCost = 1.0e9f;
	int BestSide = 0;
	for(int Dy = -1; Dy <= 8; Dy++)
	{
		for(int Dx = -10; Dx <= 10; Dx++)
		{
			const vec2 Probe = Pos + vec2(Dx * 32.0f, Dy * 32.0f);
			if(Collision()->CheckPoint(Probe) || !NearFreeze(Probe))
				continue;
			const float Cost = std::abs((float)Dx) + (Dy > 0 ? Dy * 0.7f : 0.0f);
			if(Cost < BestCost && LineClear(Pos, Probe))
			{
				BestCost = Cost;
				BestSide = Dx < 0 ? -1 : (Dx > 0 ? 1 : 0);
			}
		}
	}
	return BestSide;
}

// is there freeze on the straight line between A and B? (then a pull drags the target through it)
bool CBot::FreezeBetween(vec2 A, vec2 B) const
{
	const float Length = distance(A, B);
	for(float t = 16.0f; t < Length - 8.0f; t += 12.0f)
	{
		if(IsFreezeTile(A + (B - A) * (t / Length)))
			return true;
	}
	return false;
}

bool CBot::HasWeapon(int ClientId, int Weapon)
{
	if(Weapon == WEAPON_HAMMER)
		return true;
	if(Weapon < 0 || Weapon >= NUM_WEAPONS || time_get() < m_WeaponFailUntil[Weapon])
		return false; // recently tried and could not select it
	const auto &Character = GameClient()->m_Snap.m_aCharacters[ClientId];
	if(!Character.m_HasExtendedData)
		return true; // unknown on this server: try it, UseWeapon notices if the switch fails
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
// (the ammo in the snapshot is 0 for weapons with unlimited ammo, so it must not be checked)
void CBot::UseWeapon(SWant &Want, int ClientId, int Weapon, vec2 Aim)
{
	const CNetObj_Character &Cur = GameClient()->m_Snap.m_aCharacters[ClientId].m_Cur;
	Want.m_Weapon = Weapon;
	Want.m_Aim = Aim;
	Want.m_Fire = Cur.m_Weapon == Weapon;
	m_WeaponReqThisTick = Weapon;

	if(Weapon < 0 || Weapon >= NUM_WEAPONS)
		return;
	const int64_t Now = time_get();
	if(Cur.m_Weapon == Weapon)
	{
		m_WeaponReqStart[Weapon] = 0;
	}
	else if(Weapon != WEAPON_HAMMER)
	{
		// asked for it, but it does not show up: we do not own this weapon, stop trying for a while
		if(m_WeaponReqStart[Weapon] == 0)
			m_WeaponReqStart[Weapon] = Now;
		else if(Now - m_WeaponReqStart[Weapon] > time_freq() * 8 / 10)
		{
			m_WeaponFailUntil[Weapon] = Now + 8 * time_freq();
			m_WeaponReqStart[Weapon] = 0;
		}
	}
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
	return GameClient()->m_aTuning[TuneIndex()].m_HookLength - 12.0f;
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
void CBot::Navigate(SWant &Want, int DummyCid, vec2 Target, float StopDist, bool AllowHook)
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

		if(DangerAhead && Grounded && (m_PathJump || m_StuckLevel >= 1))
		{
			Want.m_Jump = true; // the route says (or we are stuck): jump over the freeze strip here
		}
		else if(DangerAhead && Grounded)
		{
			Dir = 0; // do not walk into freeze / death
			m_DangerBlocked = true;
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
	const bool WantTravel = AllowHook && (Dist > StopDist + 150.0f || Dy < -70.0f);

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
		OwnerFrozen && Now - m_OwnerFrozenSince > Freq / 2 + (Standalone() ? (g_Config.m_TcBotIndex - 1) * 2 * Freq : 0) && Now > m_RescueCooldown && NearFreeze(OwnerPos))
	{
		SetMode(MODE_RESCUE);
		Say("Ты завис! Бегу на помощь!");
	}

	// forget weapon requests that were not repeated last tick
	for(int Weapon = 0; Weapon < NUM_WEAPONS; Weapon++)
	{
		if(Weapon != m_WeaponReqThisTick)
			m_WeaponReqStart[Weapon] = 0;
	}
	m_WeaponReqThisTick = -1;
	m_DangerBlocked = false;

	SWant Want;
	Want.m_Aim = OwnerPos - DummyPos;

	switch(m_Mode)
	{
	case MODE_COME:
		GoTo(Want, Dummy, OwnerPos + Formation(), 48.0f);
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
			GoTo(Want, Dummy, OwnerPos + Formation(), g_Config.m_TcBotFollowDistance * 0.5f);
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
		// ---- positioning: get to the side opposite to the nearest freeze, so that hits push you into it ----
		const int FreezeDir = FindFreezeDirection(OwnerPos);
		GoTo(Want, Dummy, OwnerPos - vec2(FreezeDir * 44.0f, 0.0f), OwnerDist > 90.0f ? 20.0f : 12.0f);

		const bool LOS = LineClear(DummyPos, OwnerPos);
		const CTuningParams &Tune = GameClient()->m_aTuning[TuneIndex()];
		const vec2 OwnerVel = GameClient()->m_aClients[Owner].m_Predicted.m_Vel; // px per tick

		// aim at where you WILL be (lead) and compensate the drop of the projectile
		const auto LeadAim = [&](float ProjectileSpeed, float Curvature) {
			const float Ticks = OwnerDist / std::max(1.0f, ProjectileSpeed / 50.0f);
			vec2 Aim = OwnerPos + OwnerVel * Ticks - DummyPos;
			const float Length = length(Aim);
			Aim.y -= Curvature / 10000.0f * Length * Length;
			return Aim;
		};

		// How real DDNet block players fight (see the DDNet wiki):
		//  - the hammer unfreezes, pushes sideways + up (never down): hit from the side opposite to the freeze
		//  - the grenade explosion pushes away from the blast: from the same side it throws you towards the freeze
		//  - the shotgun and the hook PULL the target towards you: only useful when freeze lies between us
		//    (then the target is dragged through it); otherwise they would pull you away from the freeze
		//  - a hook on a tee lasts ~1.25 s and is weak against a tee that stands on the ground
		const bool Drag = LOS && FreezeBetween(DummyPos, OwnerPos);
		if(g_Config.m_TcBotWeapons)
		{
			if(LOS)
			{
				if(OwnerDist < 70.0f)
					UseWeapon(Want, Dummy, WEAPON_HAMMER, OwnerPos - DummyPos);
				else if(Drag && OwnerDist <= 400.0f && HasWeapon(Dummy, WEAPON_SHOTGUN))
					UseWeapon(Want, Dummy, WEAPON_SHOTGUN, LeadAim(Tune.m_ShotgunSpeed, Tune.m_ShotgunCurvature));
				else if(OwnerDist >= 90.0f && OwnerDist <= 480.0f && HasWeapon(Dummy, WEAPON_GRENADE))
					UseWeapon(Want, Dummy, WEAPON_GRENADE, LeadAim(Tune.m_GrenadeSpeed, Tune.m_GrenadeCurvature));
			}
		}
		else if(OwnerDist < 70.0f && LOS)
		{
			UseWeapon(Want, Dummy, WEAPON_HAMMER, OwnerPos - DummyPos);
		}

		// ---- hook: to drag you through freeze, or to close a big gap (not to pull you away from the freeze) ----
		const CNetObj_Character &DummyCur = GameClient()->m_Snap.m_aCharacters[Dummy].m_Cur;
		const bool HookedOwner = DummyCur.m_HookState == HOOK_GRABBED && DummyCur.m_HookedPlayer == Owner;
		const bool WantHook = LOS && OwnerDist > 40.0f && OwnerDist < HookReach() && (Drag || OwnerDist > (HookedOwner ? 110.0f : 170.0f));
		if(WantHook)
		{
			// let go of a wall first, otherwise the hook never switches to the owner
			Want.m_Hook = !(DummyCur.m_HookState == HOOK_GRABBED && DummyCur.m_HookedPlayer != Owner);
			// the aim only matters at the moment the hook is thrown; afterwards the weapon aim (with lead) is kept
			if(DummyCur.m_HookState == HOOK_IDLE || DummyCur.m_HookState == HOOK_RETRACTED)
				Want.m_Aim = OwnerPos - DummyPos;
			if(Drag)
				Want.m_Dir = 0; // stay put and let the hook drag you across
		}

		// ---- evasion: jump when you aim at the bot, and hop around while fighting at range ----
		const float OwnerAngle = GameClient()->m_Snap.m_aCharacters[Owner].m_Cur.m_Angle / 256.0f;
		const float AngleToBot = std::atan2(DummyPos.y - OwnerPos.y, DummyPos.x - OwnerPos.x);
		const bool AimedAt = std::abs(std::remainder(AngleToBot - OwnerAngle, 2.0f * pi)) < 0.2f && OwnerDist > 90.0f && OwnerDist < 650.0f;
		if(AimedAt && Now > m_DodgeUntil)
		{
			m_DodgeUntil = Now + Freq * 2 / 5;
			Want.m_Jump = true;
		}
		else if(OwnerDist > 100.0f && OwnerDist < 350.0f && Now > m_NextStrafe)
		{
			m_NextStrafe = Now + (5 + rand() % 8) * Freq / 10;
			Want.m_Jump = true;
		}
		break;
	}

	case MODE_FLY:
	{
		// "fly with the bot": the bot flies / runs to where you aim and drags you along on its hook
		const float OwnerAngle = GameClient()->m_Snap.m_aCharacters[Owner].m_Cur.m_Angle / 256.0f;
		const vec2 AimDir(std::cos(OwnerAngle), std::sin(OwnerAngle));
		const bool Throw = m_FlyThrow;
		if(Now - m_ModeStart > (Throw ? 3 : 120) * Freq)
		{
			SetMode(g_Config.m_TcBotAuto && g_Config.m_TcBotAutoFollow ? MODE_FOLLOW : MODE_STAY);
			Say(Throw ? "Бросил! Лети!" : "Приземляемся.");
			break;
		}
		Navigate(Want, Dummy, OwnerPos + AimDir * 500.0f, 40.0f);
		// throw: pull for two seconds, then let go so that you keep the speed
		const bool LetGo = Throw && Now - m_ModeStart > 2 * Freq;
		if(!LetGo && OwnerDist > 40.0f && OwnerDist < HookReach() && LineClear(DummyPos, OwnerPos))
		{
			const CNetObj_Character &DummyCur = GameClient()->m_Snap.m_aCharacters[Dummy].m_Cur;
			Want.m_Hook = !(DummyCur.m_HookState == HOOK_GRABBED && DummyCur.m_HookedPlayer != Owner);
			Want.m_Aim = OwnerPos - DummyPos;
			Want.m_Dir = AimDir.x > 0.2f ? 1 : (AimDir.x < -0.2f ? -1 : 0);
		}
		else if(LetGo)
		{
			Want.m_Hook = false;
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
		const EMode NextMode = g_Config.m_TcBotAuto && g_Config.m_TcBotAutoFollow ? MODE_FOLLOW : MODE_STAY;
		if(!OwnerFrozen)
		{
			SetMode(NextMode);
			Say(Pick({"Готово!", "Вытащил! С тебя печенька.", "Всё, ты свободен!"}));
			break;
		}
		if(!InFreeze)
		{
			// he is out of the freeze zone but still frozen
			if(m_OutOfFreezeSince == 0)
				m_OutOfFreezeSince = Now;
			if(!g_Config.m_TcBotUnfreeze || Now - m_OutOfFreezeSince > 5 * Freq)
			{
				SetMode(NextMode);
				Say(g_Config.m_TcBotUnfreeze ? "Дальше он оттает сам." : "Готово!");
				break;
			}
			if(Now - m_OutOfFreezeSince < Freq / 4)
				break; // let go of the hook first (empty input for a moment)
			// unfreeze: laser if we have one, otherwise the hammer
			const bool LOS = LineClear(DummyPos, OwnerPos);
			if(g_Config.m_TcBotWeapons && LOS && OwnerDist < 450.0f && HasWeapon(Dummy, WEAPON_LASER))
			{
				UseWeapon(Want, Dummy, WEAPON_LASER, OwnerPos - DummyPos);
			}
			else
			{
				// stand on the freeze side, so that a hammer hit pushes him away from the freeze
				const int FreezeDir = FindFreezeDirection(OwnerPos);
				Navigate(Want, Dummy, OwnerPos + vec2(FreezeDir * 40.0f, 0.0f), 12.0f);
				if(OwnerDist < 70.0f && LOS)
					UseWeapon(Want, Dummy, WEAPON_HAMMER, OwnerPos - DummyPos);
			}
			break;
		}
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
			GoTo(Want, Dummy, Stand, 30.0f);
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
			GoTo(Want, Dummy, OwnerPos + Formation(), g_Config.m_TcBotFollowDistance * 0.5f);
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

	// ---- stuck detection: wants to move, but the position does not change ----
	if(Now - m_StuckRefTime > 3 * Freq / 2)
	{
		const bool Trying = (Want.m_Dir != 0 && !Want.m_Hook) || m_DangerBlocked;
		const float Moved = distance(DummyPos, m_StuckRefPos);
		if(Trying && Moved < 20.0f && m_Mode != MODE_STAY)
		{
			m_StuckLevel++;
			m_Path.clear();
			m_PathTime = 0; // plan a new route
			m_UnstuckUntil = Now + Freq * 7 / 10;
			const int Heading = Want.m_Dir != 0 ? Want.m_Dir : (OwnerPos.x > DummyPos.x ? 1 : -1);
			m_UnstuckDir = (m_StuckLevel % 2) ? -Heading : Heading; // try the other way first
			if(m_StuckLevel >= 6)
			{
				// give up the current task, but keep working (autonomous mode goes on)
				m_StuckLevel = 0;
				if(m_Mode != MODE_IDLE)
					SetMode(MODE_IDLE);
				Say("Застрял, не могу пройти. Подойди ближе или помоги!");
			}
		}
		else if(Moved > 60.0f || !Trying)
		{
			m_StuckLevel = 0;
		}
		m_StuckRefPos = DummyPos;
		m_StuckRefTime = Now;
	}
	if(Now < m_UnstuckUntil)
	{
		Want.m_Dir = m_UnstuckDir;
		Want.m_Jump = true;
		if(m_StuckLevel >= 2 && Now >= m_HookCooldown)
		{
			vec2 Anchor;
			if(FindHookAnchor(DummyPos, vec2((float)m_UnstuckDir, -1.0f), false, Anchor))
			{
				Want.m_Hook = true;
				Want.m_Aim = Anchor - DummyPos;
			}
		}
	}

	if(g_Config.m_TcBotDebug)
	{
		const CNetObj_Character &DummyCur = GameClient()->m_Snap.m_aCharacters[Dummy].m_Cur;
		str_format(m_aDebug, sizeof(m_aDebug), "mode %s | dist %.0f | route %d/%d | stuck %d | danger %d | hookstate %d | weapon %d (want %d fire %d) | dir %d jump %d hook %d",
			ModeName(), OwnerDist, (int)m_PathIndex, (int)m_Path.size(), m_StuckLevel, m_DangerBlocked ? 1 : 0, DummyCur.m_HookState, DummyCur.m_Weapon,
			Want.m_Weapon, Want.m_Fire ? 1 : 0, Want.m_Dir, Want.m_Jump ? 1 : 0, Want.m_Hook ? 1 : 0);
	}

	Apply(Input, Want);
	return true;
}
