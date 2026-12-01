/*
 *  Module for AzerothCore edited by Gozzim (https://github.com/Gozzim)
 *  Original code:
 *      https://github.com/Flameshot/TrinityCore/tree/Arena-Spectator
 *      Committed by Flameshot (https://github.com/Flameshot)
 *      Copyright (C) 2008-2012 TrinityCore <http://www.trinitycore.org/>
 *      Copyright (C) 2006-2009 ScriptDev2 <https://scriptdev2.svn.sourceforge.net/>
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
*/

#include "BattlegroundSpectator.h"
#include "AreaDefines.h"
#include "ArenaSpectator.h"
#include "ArenaSpectatorNPC.h"
#include "Battleground.h"
#include "BattlegroundMgr.h"
#include "Chat.h"
#include "Config.h"
#include "DBCStores.h"
#include "LFGMgr.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "ScriptedGossip.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "StringFormat.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "WorldStateDefines.h"
#include <algorithm>
#include <array>
#include <string>

// Negative auras that do not stop a player from spectating, as in ArenaSpectator.cpp
enum BattlegroundSpectatorExemptAuras
{
    SPECTATOR_EXEMPT_AURA_RESURRECTION_SICKNESS = 15007,
    SPECTATOR_EXEMPT_AURA_TRICKED_OR_TREATED    = 24755,
    SPECTATOR_EXEMPT_AURA_FORBEARANCE           = 25771,
    SPECTATOR_EXEMPT_AURA_BG_DESERTER           = 26013,
    SPECTATOR_EXEMPT_AURA_EXHAUSTION            = 57723,
    SPECTATOR_EXEMPT_AURA_SATED                 = 57724
};

struct SupportedBattleground
{
    BattlegroundTypeId TypeId;
    char const* Icon;
};

// In menu order
static constexpr std::array<SupportedBattleground, 6> SupportedBattlegrounds =
{{
    { BATTLEGROUND_WS, "Achievement_BG_winWSG" },
    { BATTLEGROUND_AB, "Achievement_BG_winAB" },
    { BATTLEGROUND_AV, "Achievement_BG_winAV" },
    { BATTLEGROUND_EY, "Achievement_BG_winEOS" },
    { BATTLEGROUND_SA, "Achievement_BG_winSOA" },
    { BATTLEGROUND_IC, "INV_BannerPVP_03" }
}};

static std::string const StateKey = "mod-npc-spectator.battleground.state";
static std::string const MatchKey = "mod-npc-spectator.battleground.match";

static constexpr int32 DetectionPenalty = -1000000;

static Battleground* FindBattleground(Player const* player)
{
    Map* map = player->FindMap();
    if (!map || !map->IsBattleground())
        return nullptr;

    return map->ToBattlegroundMap()->GetBG();
}

static BattlegroundSpectatorMatch* FindMatchData(Map const* map)
{
    return map ? map->CustomData.Get<BattlegroundSpectatorMatch>(MatchKey) : nullptr;
}

// Added rather than set, because auras also add to these values. The core sets the drunk value, which would discard
// the penalty and make removing it wrong.
static void AddToDetection(Player* player, int32 value)
{
    for (uint8 i = 0; i < TOTAL_STEALTH_TYPES; ++i)
        player->m_stealthDetect.AddValue(StealthType(i), value);

    for (uint8 i = 0; i < TOTAL_INVISIBILITY_TYPES; ++i)
        if (i != INVISIBILITY_DRUNK)
            player->m_invisibilityDetect.AddValue(InvisibilityType(i), value);
}

static void ClearBattlegroundId(Player* player)
{
    player->SetBattlegroundId(0, BATTLEGROUND_TYPE_NONE, PLAYER_MAX_BATTLEGROUND_QUEUES, false, false, TEAM_NEUTRAL);
}

static bool IsAvailableForArrival(Battleground const* bg, Player const* target)
{
    return bg->FindBgMap() && target->FindMap() == bg->FindBgMap() && !target->IsBeingTeleported();
}

static Player* ChooseArrivalTarget(Battleground const* bg)
{
    Player* deadTarget = nullptr;
    for (auto const& itr : bg->GetPlayers())
    {
        Player* target = ObjectAccessor::FindPlayer(itr.first);
        if (!target || !IsAvailableForArrival(bg, target))
            continue;

        if (target->IsAlive())
            return target;

        if (!deadTarget)
            deadTarget = target;
    }

    return deadTarget;
}

// Same checks, order and messages as ArenaSpectator::HandleSpectatorSpectateCommand
static std::vector<std::string> GetPersonalRestrictions(Player* player)
{
    std::vector<std::string> errors;

    if (player->IsBeingTeleported() || !player->IsInWorld())
        errors.push_back("Can't use while being teleported.");

    if (!player->FindMap() || player->FindMap()->Instanceable())
        errors.push_back("Can't use while in instance, bg or arena.");

    if (player->GetVehicle())
        errors.push_back("Can't be on a vehicle.");

    if (player->IsInCombat())
        errors.push_back("Can't be in combat.");

    if (player->IsUsingLfg())
        errors.push_back("Can't spectate while using LFG system.");

    if (player->InBattlegroundQueue())
        errors.push_back("Can't be queued for arena or bg.");

    if (player->GetGroup())
        errors.push_back("Can't be in a group.");

    if (player->HasUnitState(UNIT_STATE_ISOLATED))
        errors.push_back("Can't be isolated.");

    if (player->m_mover != player)
        errors.push_back("You must control yourself.");

    if (player->IsInFlight())
        errors.push_back("Can't be in flight.");

    if (player->IsMounted())
        errors.push_back("Dismount before spectating.");

    if (!player->IsAlive())
        errors.push_back("Must be alive.");

    if (!player->m_Controlled.empty())
        errors.push_back("Can't be controlling creatures.");

    for (auto const& itr : *player->GetVisibleAuras())
    {
        Aura* aura = itr.second->GetBase();
        if (!aura || itr.second->IsPositive() || aura->IsPermanent() || aura->GetDuration() >= HOUR * IN_MILLISECONDS)
            continue;

        switch (aura->GetSpellInfo()->Id)
        {
            case lfg::LFG_SPELL_DUNGEON_DESERTER:
            case lfg::LFG_SPELL_DUNGEON_COOLDOWN:
            case SPECTATOR_EXEMPT_AURA_BG_DESERTER:
            case SPECTATOR_EXEMPT_AURA_SATED:
            case SPECTATOR_EXEMPT_AURA_EXHAUSTION:
            case SPECTATOR_EXEMPT_AURA_FORBEARANCE:
            case SPECTATOR_EXEMPT_AURA_RESURRECTION_SICKNESS:
            case SPECTATOR_EXEMPT_AURA_TRICKED_OR_TREATED:
                continue;
            default:
                break;
        }

        errors.push_back("Can't have negative auras.");
        break;
    }

    return errors;
}

// False for states that are not part of the match score: the personal EY capture bar, Wintergrasp and BG holidays
static bool IsSharedScoreState(int32 variable)
{
    switch (variable)
    {
        case WORLD_STATE_BATTLEGROUND_EY_PROGRESS_BAR_SHOW:
        case WORLD_STATE_BATTLEGROUND_EY_PROGRESS_BAR_STATUS:
        case WORLD_STATE_BATTLEGROUND_EY_PROGRESS_BAR_PERCENT_GREY:
        case WORLD_STATE_BATTLEFIELD_WG_ATTACKER:
        case WORLD_STATE_BATTLEFIELD_WG_DEFENDER:
        case WORLD_STATE_BATTLEFIELD_WG_ACTIVE:
        case WORLD_STATE_BATTLEFIELD_WG_SHOW:
        case WORLD_STATE_BATTLEFIELD_WG_CONTROL:
        case WORLD_STATE_BATTLEFIELD_WG_ICON_ACTIVE:
        case WORLD_STATE_BATTLEFIELD_WG_CLOCK:
        case WORLD_STATE_BATTLEFIELD_WG_CLOCK_TEXTS:
            return false;
        default:
            break;
    }

    for (BattlemasterListEntry const* entry : sBattlemasterListStore)
        if (entry->HolidayWorldStateId && entry->HolidayWorldStateId == uint32(variable))
            return false;

    return true;
}

static uint32 GetElapsedMinutes(Battleground const* bg)
{
    BattlegroundSpectatorMatch const* match = FindMatchData(bg->FindBgMap());

    // Another module can move the battleground clock back
    if (!match || !match->StartTime || *match->StartTime > bg->GetStartTime())
        return 0;

    return (bg->GetStartTime() - *match->StartTime) / (MINUTE * IN_MILLISECONDS);
}

static uint32 GetMatchesAction(uint32 typeId, uint32 page)
{
    return (typeId << 16) | page;
}

BattlegroundSpectator* BattlegroundSpectator::instance()
{
    static BattlegroundSpectator instance;
    return &instance;
}

void BattlegroundSpectator::LoadConfig()
{
    _enabled = sConfigMgr->GetOption<bool>("NpcArenaSpectator.Battleground.Enable", false);
}

void BattlegroundSpectator::CreateMatchData(Map* map)
{
    if (map->IsBattleground())
        map->CustomData.GetDefault<BattlegroundSpectatorMatch>(MatchKey);
}

void BattlegroundSpectator::StartMatch(Battleground* bg)
{
    if (BattlegroundSpectatorMatch* match = FindMatchData(bg->FindBgMap()))
        match->StartTime = bg->GetStartTime();
}

bool BattlegroundSpectator::IsMatchRunning(Battleground const* bg) const
{
    switch (bg->GetStatus())
    {
        case STATUS_IN_PROGRESS:
            return true;
        case STATUS_WAIT_JOIN:
        {
            // Strand of the Ancients returns to this status between its two rounds
            BattlegroundSpectatorMatch const* match = FindMatchData(bg->FindBgMap());
            return match && match->StartTime;
        }
        default:
            return false;
    }
}

std::vector<Battleground const*> BattlegroundSpectator::GetMatches(BattlegroundTypeId typeId) const
{
    std::vector<Battleground const*> matches;
    for (Battleground const* bg : sBattlegroundMgr->GetActiveBattlegrounds())
    {
        if (!bg->isBattleground() || !IsMatchRunning(bg))
            continue;

        // The real type groups random battlegrounds with the directly queued ones
        BattlegroundTypeId const realTypeId = bg->GetBgTypeID(true);
        if (typeId != BATTLEGROUND_TYPE_NONE && realTypeId != typeId)
            continue;

        auto const isRealType = [realTypeId](SupportedBattleground const& supported)
        {
            return supported.TypeId == realTypeId;
        };

        if (std::any_of(SupportedBattlegrounds.begin(), SupportedBattlegrounds.end(), isRealType))
            matches.push_back(bg);
    }

    // The manager stores random and directly queued battlegrounds apart, so its order would not keep pages stable
    std::sort(matches.begin(), matches.end(), [](Battleground const* left, Battleground const* right)
    {
        return left->GetInstanceID() < right->GetInstanceID();
    });

    return matches;
}

bool BattlegroundSpectator::IsSpectating(Player const* player) const
{
    BattlegroundSpectatorState const* state = player->CustomData.Get<BattlegroundSpectatorState>(StateKey);
    return state && state->Active;
}

void BattlegroundSpectator::OnBeforeEnterMap(Player* player)
{
    BattlegroundSpectatorState const* state = player->CustomData.Get<BattlegroundSpectatorState>(StateKey);
    if (!state || !state->InstanceId)
        return;

    Map* map = player->GetMap();
    if (!map->IsBattleground() || map->GetInstanceId() != state->InstanceId)
        Deactivate(player); // the trip ended on another map
    else if (!state->Active) // already active when reconnecting to a character that is still in the world
        Activate(player);
}

void BattlegroundSpectator::ApplySpectatorState(Player* player)
{
    if (!player->IsSpectator())
        player->SetIsSpectator(true);

    // Every scale change restores the combat reach, including the one caused by the spectator model
    player->SetFloatValue(UNIT_FIELD_COMBATREACH, 0.0f);
}

void BattlegroundSpectator::Deactivate(Player* player)
{
    BattlegroundSpectatorState* state = player->CustomData.Get<BattlegroundSpectatorState>(StateKey);
    if (!state)
        return;

    // Reset first, so that the visibility hooks no longer override the values set below
    bool const wasActive = state->Active;
    state->InstanceId = 0;
    state->Active = false;

    if (!wasActive)
        return;

    // The player may have changed their GM modes while spectating, so use the current ones
    AccountTypes const security = player->GetSession()->GetSecurity();
    player->SetServerSideVisibility(SERVERSIDE_VISIBILITY_GM, player->isGMVisible() ? SEC_PLAYER : security);
    player->SetServerSideVisibilityDetect(SERVERSIDE_VISIBILITY_GM, player->IsGameMaster() ? security : SEC_PLAYER);

    AddToDetection(player, -DetectionPenalty);

    // Restores the combat reach. SetIsSpectator(false) is left to the core, which calls it on arrival: calling it
    // here could briefly lift the restrictions.
    player->SetObjectScale(player->GetObjectScale());
}

void BattlegroundSpectator::Leave(Player* player)
{
    if (player->IsBeingTeleportedFar())
        return;

    // Not Player::LeaveBattleground, which records desertion without checking participation
    player->TeleportToEntryPoint();
}

void BattlegroundSpectator::Logout(Player* player)
{
    if (!IsSpectating(player))
        return;

    Leave(player);

    // Without an id, the core's LeaveBattleground call does nothing, even if the teleport was blocked
    ClearBattlegroundId(player);
}

void BattlegroundSpectator::Update(Player* player)
{
    if (!IsSpectating(player) || player->IsBeingTeleportedFar())
        return;

    // A battleground without participants can be deleted without reaching STATUS_WAIT_LEAVE, and a disconnected
    // character can stay in the world
    Battleground* bg = FindBattleground(player);
    if (!bg || bg->GetStatus() == STATUS_WAIT_LEAVE || !player->IsAlive() || player->GetSession()->IsSocketClosed())
    {
        // The core only resurrects players on their way out while the battleground exists
        if (!bg && !player->IsAlive())
        {
            player->ResurrectPlayer(1.0f);
            player->SpawnCorpseBones();
        }

        Leave(player);
        return;
    }

    ApplySpectatorState(player);
}

// Same behaviour as ArenaSpectator::HandleSpectatorWatchCommand
void BattlegroundSpectator::Watch(Player* player, Player* target)
{
    if (!IsSpectating(player))
        return;

    Battleground* bg = FindBattleground(player);
    if (!bg || !IsMatchRunning(bg))
        return;

    if (!target || target == player || !target->IsAlive() || !target->IsInWorld() || target->IsSpectator() ||
        target->IsBeingTeleported() || target->FindMap() != player->FindMap() ||
        !bg->IsPlayerInBattleground(target->GetGUID()))
        return;

    if (WorldObject* viewpoint = player->GetViewpoint())
        if (Unit* watched = viewpoint->ToUnit())
        {
            ObjectGuid const watchedGuid = watched->GetGUID();
            watched->RemoveAurasByType(SPELL_AURA_BIND_SIGHT, player->GetGUID());
            player->RemoveAurasDueToSpell(SPECTATOR_SPELL_BINDSIGHT, player->GetGUID(), (1 << EFFECT_1));

            // Watching the same participant again returns to the spectator's own view
            if (watchedGuid == target->GetGUID())
                return;
        }

    if (player->GetGuidValue(PLAYER_FARSIGHT) || player->m_seer != player)
        return;

    if (player->HaveAtClient(target))
        player->CastSpell(target, SPECTATOR_SPELL_BINDSIGHT, true);
}

bool BattlegroundSpectator::TrySpectate(Player* player, Player* target)
{
    if (IsSpectating(player))
    {
        Watch(player, target);
        return true;
    }

    if (!_enabled || player->IsSpectator() || !target)
        return false;

    Battleground* bg = FindBattleground(target);
    if (!bg || !bg->IsPlayerInBattleground(target->GetGUID()))
        return false;

    StartSpectating(player, bg, target);
    return true;
}

void BattlegroundSpectator::SpectateMatch(Player* player, uint32 instanceId)
{
    if (!_enabled)
        return;

    Battleground* bg = sBattlegroundMgr->GetBattleground(instanceId, BATTLEGROUND_TYPE_NONE);
    if (!bg || !bg->isBattleground())
    {
        ChatHandler(player->GetSession()).SendSysMessage("This battleground is no longer available.");
        return;
    }

    StartSpectating(player, bg, nullptr);
}

bool BattlegroundSpectator::RescueFromUnderMap(Player* player, WorldPacket const& packet)
{
    if (player->IsBeingTeleported())
        return false;

    // A copy, because the core still needs the original's read position
    WorldPacket data(packet);

    ObjectGuid guid;
    data >> guid.ReadAsPacked();
    if (guid != player->GetGUID())
        return false;

    MovementInfo movementInfo;
    movementInfo.guid = guid;
    player->GetSession()->ReadMovementInfo(data, &movementInfo);

    Position const& position = movementInfo.pos;
    if (!position.IsPositionValid())
        return false;

    // The test after which WorldSession::HandleMoverRelocation kills the player
    if (position.GetPositionZ() >= player->GetMap()->GetMinHeight(position.GetPositionX(), position.GetPositionY()))
        return false;

    Battleground* bg = FindBattleground(player);
    if (!bg)
        return false;

    Position startPosition = *bg->GetTeamStartPosition(player->GetBgTeamId());
    player->NearTeleportTo(startPosition);
    return true;
}

void BattlegroundSpectator::RelayWorldState(Player* receiver, WorldPacket const& packet)
{
    // Keep this check first: Wintergrasp can send its updates from another map's thread, where reading this
    // battleground's containers could be a data race
    int32 const variable = packet.read<int32>(0);
    if (!IsSharedScoreState(variable))
        return;

    Battleground* bg = FindBattleground(receiver);
    if (!bg)
        return;

    Map* map = receiver->GetMap();
    BattlegroundSpectatorMatch* match = FindMatchData(map);
    if (!match)
        return;

    // Every participant gets each update, so following the first one handles it once
    Battleground::BattlegroundPlayerMap const& participants = bg->GetPlayers();
    if (participants.empty() || participants.begin()->first != receiver->GetGUID())
        return;

    match->WorldStates[variable] = packet.read<int32>(4);

    // Unchanged values are sent too: they repair the display if the core sends its initial data again
    map->DoForAllPlayers([this, &packet](Player* player)
    {
        if (IsSpectating(player))
            player->SendDirectMessage(&packet);
    });
}

void BattlegroundSpectator::SendWorldStates(Player* player)
{
    BattlegroundSpectatorMatch const* match = FindMatchData(player->FindMap());
    if (!match)
        return;

    // A copy, because each packet sent goes through the hook that writes to the original
    std::unordered_map<int32, int32> const worldStates = match->WorldStates;
    for (auto const& [variable, value] : worldStates)
        player->SendUpdateWorldState(variable, value);
}

void BattlegroundSpectator::ShowTypes(Player* player)
{
    AddGossipItemFor(player, 11, "< Main Menu >", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_MAIN_MENU);
    AddGossipItemFor(player, 4, "Refresh", NPC_SPECTATOR_SENDER_BG_TYPES, 0);

    for (SupportedBattleground const& supported : SupportedBattlegrounds)
    {
        std::vector<Battleground const*> const matches = GetMatches(supported.TypeId);
        if (matches.empty())
            continue;

        AddGossipItemFor(player, GOSSIP_ICON_BATTLE,
            Acore::StringFormat("|TInterface\\icons\\{}:30:30:-20:0|t {} (|cffff0000{}|r in progress)",
                supported.Icon, matches.front()->GetName(), matches.size()),
            NPC_SPECTATOR_SENDER_BG_MATCHES, GetMatchesAction(supported.TypeId, 0));
    }
}

void BattlegroundSpectator::ShowMatches(Player* player, uint32 typeId, uint32 page)
{
    AddGossipItemFor(player, 11, "< Main Menu >", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_MAIN_MENU);
    AddGossipItemFor(player, 4, "Refresh", NPC_SPECTATOR_SENDER_BG_MATCHES, GetMatchesAction(typeId, 0));

    std::vector<Battleground const*> const matches = GetMatches(BattlegroundTypeId(typeId));
    if (matches.empty())
        return;

    uint32 const pageSize = ArenaSpectatorNPC::GamesOnPage;
    uint32 const matchCount = uint32(matches.size());

    // Matches may have ended since the previous page was shown
    page = std::min(page, (matchCount - 1) / pageSize);

    uint32 const end = std::min(matchCount, (page + 1) * pageSize);
    for (uint32 i = page * pageSize; i < end; ++i)
    {
        Battleground const* bg = matches[i];
        AddGossipItemFor(player, GOSSIP_ICON_BATTLE,
            Acore::StringFormat("[{}-{}] Horde {} vs Alliance {} - {} min",
                std::min<uint32>(bg->GetMinLevel(), DEFAULT_MAX_LEVEL),
                std::min<uint32>(bg->GetMaxLevel(), DEFAULT_MAX_LEVEL),
                bg->GetPlayersCountByTeam(TEAM_HORDE), bg->GetPlayersCountByTeam(TEAM_ALLIANCE),
                GetElapsedMinutes(bg)),
            NPC_SPECTATOR_SENDER_BG_SPECTATE, bg->GetInstanceID());
    }

    if (page > 0)
        AddGossipItemFor(player, 7, "<- Back", NPC_SPECTATOR_SENDER_BG_MATCHES, GetMatchesAction(typeId, page - 1));

    if (end < matchCount)
        AddGossipItemFor(player, 7, "Next ->", NPC_SPECTATOR_SENDER_BG_MATCHES, GetMatchesAction(typeId, page + 1));
}

void BattlegroundSpectator::Activate(Player* player)
{
    // Set first, so that the visibility hooks override the values set below
    player->CustomData.GetDefault<BattlegroundSpectatorState>(StateKey)->Active = true;

    player->SetServerSideVisibility(SERVERSIDE_VISIBILITY_GM, SEC_PLAYER);
    player->SetServerSideVisibilityDetect(SERVERSIDE_VISIBILITY_GM, SEC_PLAYER);

    AddToDetection(player, DetectionPenalty);

    // Stealthed units closer than the combat reach are visible whatever the detection values are
    player->SetFloatValue(UNIT_FIELD_COMBATREACH, 0.0f);
}

void BattlegroundSpectator::StartSpectating(Player* player, Battleground* bg, Player* target)
{
    ChatHandler handler(player->GetSession());

    if (player->IsClass(CLASS_DEATH_KNIGHT, CLASS_CONTEXT_TELEPORT) && player->GetMapId() == MAP_EBON_HOLD)
    {
        handler.SendSysMessage("Death Knights can't spectate before finishing questline.");
        return;
    }

    if (bg->GetStatus() == STATUS_WAIT_LEAVE)
    {
        handler.SendSysMessage("This battleground has finished.");
        return;
    }

    if (!IsMatchRunning(bg))
    {
        handler.SendSysMessage("This battleground is not in progress yet.");
        return;
    }

    if (!target)
        target = ChooseArrivalTarget(bg);
    else if (!IsAvailableForArrival(bg, target))
        target = nullptr;

    if (!target)
    {
        handler.SendSysMessage("This battleground is no longer available.");
        return;
    }

    std::vector<std::string> const errors = GetPersonalRestrictions(player);
    if (!errors.empty())
    {
        handler.SendSysMessage("To spectate, please fix the following:");
        for (std::string const& error : errors)
            handler.PSendSysMessage("- {}", error);

        return;
    }

    // Two units with the same type of invisibility can detect each other
    player->RemoveAurasByType(SPELL_AURA_MOD_INVISIBILITY);

    uint32 const mapId = target->GetMapId();
    Position const destination = target->GetPosition();

    BattlegroundSpectatorState* state = player->CustomData.GetDefault<BattlegroundSpectatorState>(StateKey);
    state->InstanceId = bg->GetInstanceID();
    state->Active = false;

    // Not invited, so the core never makes the player a participant. GetBgTypeID() without the real type, because the
    // manager stores random battlegrounds under BATTLEGROUND_RB.
    player->SetBattlegroundId(bg->GetInstanceID(), bg->GetBgTypeID(), PLAYER_MAX_BATTLEGROUND_QUEUES, false, false,
        TEAM_NEUTRAL);
    player->SetEntryPoint();

    if (!player->TeleportTo(mapId, destination.GetPositionX(), destination.GetPositionY(),
        destination.GetPositionZ() + 0.25f, destination.GetOrientation(), TELE_TO_GM_MODE))
    {
        Deactivate(player);
        ClearBattlegroundId(player);
    }
}
