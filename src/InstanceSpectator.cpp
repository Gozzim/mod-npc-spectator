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

#include "InstanceSpectator.h"
#include "AccountMgr.h"
#include "AreaDefines.h"
#include "ArenaSpectatorNPC.h"
#include "Chat.h"
#include "Config.h"
#include "DBCStores.h"
#include "GameTime.h"
#include "Group.h"
#include "InstanceSaveMgr.h"
#include "InstanceScript.h"
#include "Map.h"
#include "MapMgr.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptedGossip.h"
#include "SpectatorCommon.h"
#include "StringFormat.h"
#include "WorldSession.h"
#include <algorithm>
#include <map>
#include <string>

static std::string const StateKey = "mod-npc-spectator.instance.state";
static std::string const RunKey = "mod-npc-spectator.instance.run";

static constexpr Seconds EntryResetMargin = 5min;
static constexpr Seconds LeaveResetMargin = 1min;
static constexpr Seconds FinishedLeaveDelay = 10s;
static constexpr Seconds EmptyLeaveDelay = 5min;

static char const* const MessageFinished = "This run has finished.";
static char const* const MessageUnavailable = "This run is no longer available.";
static char const* const MessageBossFight = "A boss fight is in progress. Try again later.";
static char const* const MessageResetsSoon = "This instance resets soon. Try again after the reset.";
static char const* const MessageAboutToReset = "This instance is about to reset.";
static char const* const MessageFinishedNotice = "The final boss has been defeated. You will leave in 10 seconds.";
static char const* const MessageEmptyNotice =
    "No players are left in this run. You will leave in 5 minutes unless one returns.";

static InstanceMap* FindInstanceMap(Player const* player)
{
    Map* map = player->FindMap();
    return map && map->IsDungeon() ? map->ToInstanceMap() : nullptr;
}

// Same lookup as Map::UpdateEncounterState
static DungeonEncounterList const* GetEncounters(Map const* map)
{
    uint32 const mapId = map->GetId();
    if ((mapId == MAP_ICECROWN_CITADEL || mapId == MAP_THE_RUBY_SANCTUM) && map->IsHeroic())
        return sObjectMgr->GetDungeonEncounterList(mapId,
            map->Is25ManRaid() ? RAID_DIFFICULTY_25MAN_NORMAL : RAID_DIFFICULTY_10MAN_NORMAL);

    Difficulty const difficulty = map->GetDifficulty();
    return sObjectMgr->GetDungeonEncounterList(mapId,
        IsSharedDifficultyMap(mapId) ? Difficulty(difficulty % 2) : difficulty);
}

static uint32 GetCompletedEncounters(InstanceMap* map)
{
    InstanceScript const* script = map->GetInstanceScript();
    return script ? script->GetCompletedEncounterMask() : 0;
}

static bool IsKilled(DungeonEncounter const* encounter, uint32 completedEncounters)
{
    return completedEncounters & (1 << encounter->dbcEntry->encounterIndex);
}

static bool IsGroupLeader(Player const* player)
{
    Group const* group = player->GetGroup();
    return group && group->IsLeader(player->GetGUID());
}

// The leader of a participant's group if they take part too, else the first living participant, else a dead one
static Player* ChooseArrivalTarget(std::vector<Player*> const& participants)
{
    Player* livingTarget = nullptr;
    Player* deadTarget = nullptr;
    for (Player* target : participants)
    {
        if (target->IsBeingTeleported())
            continue;

        if (!target->IsAlive())
        {
            if (!deadTarget)
                deadTarget = target;

            continue;
        }

        if (IsGroupLeader(target))
            return target;

        if (!livingTarget)
            livingTarget = target;
    }

    return livingTarget ? livingTarget : deadTarget;
}

// True when the next scheduled reset of the instance is closer than the margin
static bool IsResetDue(InstanceSave const* save, Seconds margin)
{
    time_t const reset = sInstanceSaveMgr->GetResetTimeFor(save->GetMapId(), save->GetDifficulty());
    return reset && (GameTime::GetGameTime() + margin).count() >= reset;
}

static uint32 GetElapsedMinutes(InstanceMap const* map)
{
    InstanceSpectatorRun const* run = map->CustomData.Get<InstanceSpectatorRun>(RunKey);
    Seconds const now = GameTime::GetGameTime();
    if (!run || run->CreatedAt > now)
        return 0;

    return uint32(std::chrono::duration_cast<Minutes>(now - run->CreatedAt).count());
}

static uint32 GetRunsAction(uint32 mapId, uint32 page)
{
    return (mapId << 16) | page;
}

InstanceSpectator* InstanceSpectator::instance()
{
    static InstanceSpectator instance;
    return &instance;
}

void InstanceSpectator::LoadConfig()
{
    _dungeonEnabled = sConfigMgr->GetOption<bool>("NpcArenaSpectator.Dungeon.Enable", false);
    _raidEnabled = sConfigMgr->GetOption<bool>("NpcArenaSpectator.Raid.Enable", false);
}

InstanceSpectatorKind InstanceSpectator::GetKind(MapEntry const* entry)
{
    return entry->IsRaid() ? INSTANCE_SPECTATOR_RAID : INSTANCE_SPECTATOR_DUNGEON;
}

InstanceSpectatorKind InstanceSpectator::GetKind(Map const* map)
{
    return map->IsRaid() ? INSTANCE_SPECTATOR_RAID : INSTANCE_SPECTATOR_DUNGEON;
}

char const* InstanceSpectator::GetKindName(InstanceSpectatorKind kind)
{
    return kind == INSTANCE_SPECTATOR_RAID ? "Raid" : "Dungeon";
}

char const* InstanceSpectator::GetKindIcon(InstanceSpectatorKind kind)
{
    return kind == INSTANCE_SPECTATOR_RAID ? "Achievement_Dungeon_GloryoftheRaider" :
        "Achievement_Dungeon_UtgardeKeep_Normal";
}

void InstanceSpectator::CreateRunData(Map* map)
{
    if (map->IsDungeon())
        map->CustomData.GetDefault<InstanceSpectatorRun>(RunKey)->CreatedAt = GameTime::GetGameTime();
}

bool InstanceSpectator::IsParticipant(Player const* player) const
{
    return !player->IsGameMaster() && !IsSpectating(player);
}

std::vector<Player*> InstanceSpectator::GetParticipants(InstanceMap* map) const
{
    std::vector<Player*> participants;
    map->DoForAllPlayers([this, &participants](Player* player)
    {
        if (IsParticipant(player))
            participants.push_back(player);
    });

    return participants;
}

bool InstanceSpectator::IsRunFinished(InstanceMap* map) const
{
    DungeonEncounterList const* encounters = GetEncounters(map);
    if (!encounters)
        return false;

    // Some maps mark one final boss per wing, so all of them must be dead
    uint32 const completedEncounters = GetCompletedEncounters(map);
    bool hasFinalEncounter = false;
    for (DungeonEncounter const* encounter : *encounters)
    {
        if (!encounter->lastEncounterDungeon)
            continue;

        if (!IsKilled(encounter, completedEncounters))
            return false;

        hasFinalEncounter = true;
    }

    return hasFinalEncounter;
}

Optional<std::pair<uint32, uint32>> InstanceSpectator::GetBossProgress(InstanceMap* map) const
{
    DungeonEncounterList const* encounters = GetEncounters(map);
    if (!encounters || encounters->empty())
        return {};

    uint32 const completedEncounters = GetCompletedEncounters(map);
    uint32 const killed = uint32(std::count_if(encounters->begin(), encounters->end(),
        [completedEncounters](DungeonEncounter const* encounter)
        {
            return IsKilled(encounter, completedEncounters);
        }));

    return std::make_pair(killed, uint32(encounters->size()));
}

bool InstanceSpectator::IsRunning(InstanceMap* map) const
{
    return !GetParticipants(map).empty() && !IsRunFinished(map);
}

std::vector<InstanceMap*> InstanceSpectator::GetRuns(InstanceSpectatorKind kind, uint32 mapId) const
{
    std::vector<InstanceMap*> runs;
    sMapMgr->DoForAllMaps([this, kind, mapId, &runs](Map* map)
    {
        if (!map->IsDungeon() || GetKind(map) != kind || (mapId && map->GetId() != mapId))
            return;

        InstanceMap* instance = map->ToInstanceMap();
        if (IsRunning(instance))
            runs.push_back(instance);
    });

    std::sort(runs.begin(), runs.end(), [](InstanceMap const* left, InstanceMap const* right)
    {
        if (left->GetId() != right->GetId())
            return left->GetId() < right->GetId();

        return left->GetInstanceId() < right->GetInstanceId();
    });

    return runs;
}

void InstanceSpectator::RefreshRunCounts()
{
    _dungeonRunCount = uint32(GetRuns(INSTANCE_SPECTATOR_DUNGEON).size());
    _raidRunCount = uint32(GetRuns(INSTANCE_SPECTATOR_RAID).size());
}

uint32 InstanceSpectator::GetRunCount(InstanceSpectatorKind kind) const
{
    return kind == INSTANCE_SPECTATOR_RAID ? _raidRunCount.load() : _dungeonRunCount.load();
}

bool InstanceSpectator::IsSpectating(Player const* player) const
{
    InstanceSpectatorState const* state = player->CustomData.Get<InstanceSpectatorState>(StateKey);
    return state && state->Active;
}

void InstanceSpectator::OnBeforeEnterMap(Player* player)
{
    InstanceSpectatorState* state = player->CustomData.Get<InstanceSpectatorState>(StateKey);
    if (!state || !state->InstanceId)
        return;

    // The core already used the difficulty to pick the instance
    RestoreDifficulty(player, state);

    Map* map = player->GetMap();
    if (!map->IsDungeon() || map->GetInstanceId() != state->InstanceId)
        Deactivate(player); // the trip ended on another map
    else if (!state->Active) // already active when reconnecting to a character that is still in the world
        Activate(player);
}

void InstanceSpectator::ApplySpectatorState(Player* player)
{
    if (!player->IsSpectator())
        player->SetIsSpectator(true);

    // Every scale change restores the combat reach, including the one caused by the spectator model
    player->SetFloatValue(UNIT_FIELD_COMBATREACH, 0.0f);

    // Also after a GM spectator's ".gm off", so that a spectator never takes a slot of the instance
    if (!player->IsGameMaster())
        EnableGameMaster(player, player->CustomData.GetDefault<InstanceSpectatorState>(StateKey));
}

void InstanceSpectator::Deactivate(Player* player)
{
    InstanceSpectatorState* state = player->CustomData.Get<InstanceSpectatorState>(StateKey);
    if (!state)
        return;

    // Reset first, so that the visibility hooks no longer override the values RevealSpectator sets
    bool const wasActive = state->Active;
    state->InstanceId = 0;
    state->Active = false;
    state->FinishedLeaveAt.reset();
    state->EmptyLeaveAt.reset();
    state->ResetRequested = false;

    if (wasActive)
        RevealSpectator(player);

    RestoreDifficulty(player, state);

    // A boss kill can have made the bind permanent after the last update
    if (state->PermRevertPending)
        RevertPermanentBind(player, state);

    RestoreBind(player, state);
    RestoreGameMaster(player, state);
}

void InstanceSpectator::Leave(Player* player)
{
    if (player->IsBeingTeleportedFar())
        return;

    // While still in the world: SetGameMaster(false) updates the area through the current map
    if (InstanceSpectatorState* state = player->CustomData.Get<InstanceSpectatorState>(StateKey))
        RestoreGameMaster(player, state);

    player->TeleportToEntryPoint();
}

void InstanceSpectator::Logout(Player* player)
{
    if (IsSpectating(player))
        Leave(player);
}

void InstanceSpectator::Update(Player* player)
{
    if (!IsSpectating(player) || player->IsBeingTeleportedFar())
        return;

    InstanceSpectatorState* state = player->CustomData.Get<InstanceSpectatorState>(StateKey);
    InstanceMap* map = FindInstanceMap(player);

    // A disconnected character can stay in the world
    if (!map || map->GetInstanceId() != state->InstanceId || !player->IsAlive() ||
        player->GetSession()->IsSocketClosed())
    {
        // Nothing resurrects a player on their way out of a dungeon
        if (!player->IsAlive())
        {
            player->ResurrectPlayer(1.0f);
            player->SpawnCorpseBones();
        }

        Leave(player);
        return;
    }

    if (state->PermRevertPending)
        RevertPermanentBind(player, state);

    // The reset refused because of the spectator works on the leader's next attempt
    if (state->ResetRequested)
    {
        Leave(player);
        return;
    }

    // The reset could otherwise delete the run's save while the spectator's bind points at it
    InstanceSave const* save = sInstanceSaveMgr->GetInstanceSave(map->GetInstanceId());
    if (save && IsResetDue(save, LeaveResetMargin))
    {
        ChatHandler(player->GetSession()).SendSysMessage(MessageAboutToReset);
        Leave(player);
        return;
    }

    Seconds const now = GameTime::GetGameTime();
    if (IsRunFinished(map))
    {
        if (!state->FinishedLeaveAt)
        {
            state->FinishedLeaveAt = now + FinishedLeaveDelay;
            ChatHandler(player->GetSession()).SendSysMessage(MessageFinishedNotice);
        }

        if (now >= *state->FinishedLeaveAt)
        {
            Leave(player);
            return;
        }
    }

    // A full release after a wipe moves every participant out for a while
    if (GetParticipants(map).empty())
    {
        if (!state->EmptyLeaveAt)
        {
            state->EmptyLeaveAt = now + EmptyLeaveDelay;
            ChatHandler(player->GetSession()).SendSysMessage(MessageEmptyNotice);
        }

        if (now >= *state->EmptyLeaveAt)
        {
            Leave(player);
            return;
        }
    }
    else
        state->EmptyLeaveAt.reset();

    ApplySpectatorState(player);
}

void InstanceSpectator::OnArrival(Player* player)
{
    if (IsSpectating(player))
    {
        ApplySpectatorState(player);
        return;
    }

    InstanceSpectatorState* state = player->CustomData.Get<InstanceSpectatorState>(StateKey);
    if (state && state->RestoreGameMasterOnArrival)
        RestoreGameMaster(player, state);
}

void InstanceSpectator::OnLogin(Player* player)
{
    // GM mode is saved with the character, so a player account can only be in it here after a crash while spectating
    if (!AccountMgr::IsPlayerAccount(player->GetSession()->GetSecurity()) || !player->IsGameMaster())
        return;

    player->SetGameMaster(false);

    if (player->GetMap()->IsDungeon())
        player->TeleportToEntryPoint();
}

void InstanceSpectator::OnBindToInstance(Player* player, uint32 mapId, bool permanent)
{
    if (!permanent)
        return;

    // Binds are not changed here: this runs inside InstanceSaveMgr::PlayerBindToInstance and the core's loop
    InstanceSpectatorState* state = player->CustomData.Get<InstanceSpectatorState>(StateKey);
    if (state && state->InstanceId && mapId == state->RunMapId)
        state->PermRevertPending = true;
}

void InstanceSpectator::OnResetFailed(Player* player)
{
    // Leaving here would change the map's player list while InstanceMap::Reset iterates it
    if (IsSpectating(player))
        player->CustomData.GetDefault<InstanceSpectatorState>(StateKey)->ResetRequested = true;
}

// Same behaviour as ArenaSpectator::HandleSpectatorWatchCommand
void InstanceSpectator::Watch(Player* player, Player* target)
{
    if (!IsSpectating(player))
        return;

    if (!target || target == player || !target->IsAlive() || !target->IsInWorld() || target->IsBeingTeleported() ||
        target->FindMap() != player->FindMap() || !IsParticipant(target))
        return;

    SwitchSpectatorView(player, target);
}

bool InstanceSpectator::TrySpectate(Player* player, Player* target)
{
    if (IsSpectating(player))
    {
        Watch(player, target);
        return true;
    }

    if (player->IsSpectator() || !target)
        return false;

    Map* map = target->FindMap();
    if (!map || !map->IsDungeon() || !IsEnabled(GetKind(map)) || !IsParticipant(target))
        return false;

    StartSpectating(player, map->ToInstanceMap(), target);
    return true;
}

void InstanceSpectator::SpectateRun(Player* player, uint32 instanceId)
{
    InstanceSave const* save = sInstanceSaveMgr->GetInstanceSave(instanceId);
    Map* map = save ? sMapMgr->FindMap(save->GetMapId(), instanceId) : nullptr;
    if (!map || !map->IsDungeon() || !IsEnabled(GetKind(map)))
    {
        ChatHandler(player->GetSession()).SendSysMessage(MessageUnavailable);
        return;
    }

    StartSpectating(player, map->ToInstanceMap(), nullptr);
}

bool InstanceSpectator::RescueFromUnderMap(Player* player, WorldPacket const& packet)
{
    if (!IsMovingBelowMap(player, packet))
        return false;

    InstanceMap* map = FindInstanceMap(player);
    if (!map)
        return false;

    // Without participants, Update sends the spectator back
    std::vector<Player*> const participants = GetParticipants(map);
    if (participants.empty())
        return false;

    auto const living = std::find_if(participants.begin(), participants.end(), [](Player const* participant)
    {
        return participant->IsAlive();
    });

    Position destination = (living != participants.end() ? *living : participants.front())->GetPosition();
    player->NearTeleportTo(destination);
    return true;
}

void InstanceSpectator::ShowMaps(Player* player, InstanceSpectatorKind kind)
{
    AddGossipItemFor(player, 11, "< Main Menu >", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_MAIN_MENU);
    AddGossipItemFor(player, 4, "Refresh", NPC_SPECTATOR_SENDER_PVE_MAPS, kind);

    std::map<uint32, std::vector<InstanceMap const*>> runsByMap;
    for (InstanceMap const* map : GetRuns(kind))
        runsByMap[map->GetId()].push_back(map);

    for (auto const& [mapId, runs] : runsByMap)
        AddGossipItemFor(player, GOSSIP_ICON_BATTLE,
            Acore::StringFormat("|TInterface\\icons\\{}:30:30:-20:0|t {} (|cffff0000{}|r in progress)",
                GetKindIcon(kind), runs.front()->GetMapName(), runs.size()),
            NPC_SPECTATOR_SENDER_PVE_RUNS, GetRunsAction(mapId, 0));
}

void InstanceSpectator::ShowRuns(Player* player, uint32 mapId, uint32 page)
{
    AddGossipItemFor(player, 11, "< Main Menu >", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_MAIN_MENU);
    AddGossipItemFor(player, 4, "Refresh", NPC_SPECTATOR_SENDER_PVE_RUNS, GetRunsAction(mapId, 0));

    MapEntry const* entry = sMapStore.LookupEntry(mapId);
    if (!entry)
        return;

    std::vector<InstanceMap*> const runs = GetRuns(GetKind(entry), mapId);
    if (runs.empty())
        return;

    uint32 const pageSize = ArenaSpectatorNPC::GamesOnPage;
    uint32 const runCount = uint32(runs.size());

    // Runs may have ended since the previous page was shown
    page = std::min(page, (runCount - 1) / pageSize);

    uint32 const end = std::min(runCount, (page + 1) * pageSize);
    for (uint32 i = page * pageSize; i < end; ++i)
    {
        InstanceMap* map = runs[i];
        std::vector<Player*> const participants = GetParticipants(map);
        auto const leader = std::find_if(participants.begin(), participants.end(), IsGroupLeader);
        Player const* named = leader != participants.end() ? *leader : participants.front();

        std::string bosses;
        if (Optional<std::pair<uint32, uint32>> const progress = GetBossProgress(map))
            bosses = Acore::StringFormat(" - {}/{} bosses", progress->first, progress->second);

        AddGossipItemFor(player, GOSSIP_ICON_BATTLE,
            Acore::StringFormat("[{} {}] {} {}/{}{} - {} min", map->GetMaxPlayers(),
                map->IsHeroic() ? "Heroic" : "Normal", named->GetName(), participants.size(), map->GetMaxPlayers(),
                bosses, GetElapsedMinutes(map)),
            NPC_SPECTATOR_SENDER_PVE_SPECTATE, map->GetInstanceId());
    }

    if (page > 0)
        AddGossipItemFor(player, 7, "<- Back", NPC_SPECTATOR_SENDER_PVE_RUNS, GetRunsAction(mapId, page - 1));

    if (end < runCount)
        AddGossipItemFor(player, 7, "Next ->", NPC_SPECTATOR_SENDER_PVE_RUNS, GetRunsAction(mapId, page + 1));
}

void InstanceSpectator::Activate(Player* player)
{
    // Set first, so that the visibility hooks override the values HideSpectator sets
    player->CustomData.GetDefault<InstanceSpectatorState>(StateKey)->Active = true;
    HideSpectator(player);
}

void InstanceSpectator::StartSpectating(Player* player, InstanceMap* map, Player* target)
{
    ChatHandler handler(player->GetSession());

    if (player->IsClass(CLASS_DEATH_KNIGHT, CLASS_CONTEXT_TELEPORT) && player->GetMapId() == MAP_EBON_HOLD)
    {
        handler.SendSysMessage("Death Knights can't spectate before finishing questline.");
        return;
    }

    if (IsRunFinished(map))
    {
        handler.SendSysMessage(MessageFinished);
        return;
    }

    InstanceSave* save = sInstanceSaveMgr->GetInstanceSave(map->GetInstanceId());
    if (!save)
    {
        handler.SendSysMessage(MessageUnavailable);
        return;
    }

    if (IsResetDue(save, EntryResetMargin))
    {
        handler.SendSysMessage(MessageResetsSoon);
        return;
    }

    // Same test as InstanceMap::CannotEnter, which GM mode skips
    InstanceScript const* script = map->GetInstanceScript();
    if ((map->IsRaid() || map->GetId() == MAP_HALLS_OF_REFLECTION) && script && script->IsEncounterInProgress())
    {
        handler.SendSysMessage(MessageBossFight);
        return;
    }

    if (!target)
        target = ChooseArrivalTarget(GetParticipants(map));
    else if (!IsParticipant(target) || target->FindMap() != map || target->IsBeingTeleported())
        target = nullptr;

    if (!target)
    {
        handler.SendSysMessage(MessageUnavailable);
        return;
    }

    std::vector<std::string> const errors = GetSpectatorRestrictions(player);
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

    InstanceSpectatorState* state = player->CustomData.GetDefault<InstanceSpectatorState>(StateKey);

    // A restore left from an earlier trip must not be taken for GM mode of the player's own
    if (state->RestoreGameMasterOnArrival)
        RestoreGameMaster(player, state);

    state->InstanceId = map->GetInstanceId();
    state->RunInstanceId = map->GetInstanceId();
    state->Active = false;
    state->GameMasterApplied = false;
    state->WasGameMaster = false;
    state->RestoreGameMasterOnArrival = false;

    // The core picks the instance by the player's own difficulty
    bool const isRaid = map->IsRaid();
    state->SavedDifficulty = player->GetDifficulty(isRaid);
    state->SavedDifficultyIsRaid = isRaid;
    if (isRaid)
        player->SetRaidDifficulty(map->GetDifficulty());
    else
        player->SetDungeonDifficulty(map->GetDifficulty());

    SetUpBind(player, save, state);
    player->SetEntryPoint();
    EnableGameMaster(player, state);

    // GM mode and this flag skip MapMgr::PlayerCannotEnter and the slot checks of InstanceMap::CannotEnter
    if (!player->TeleportTo(mapId, destination.GetPositionX(), destination.GetPositionY(),
        destination.GetPositionZ() + 0.25f, destination.GetOrientation(), TELE_TO_GM_MODE))
    {
        RestoreGameMaster(player, state);
        RestoreDifficulty(player, state);
        RestoreBind(player, state);
        state->InstanceId = 0;
    }
}

void InstanceSpectator::EnableGameMaster(Player* player, InstanceSpectatorState* state)
{
    if (player->IsGameMaster())
    {
        // Only before GM mode was applied here: the player was already in it
        if (!state->GameMasterApplied)
            state->WasGameMaster = true;

        return;
    }

    uint32 const phaseMask = player->GetPhaseMask();
    uint32 const faction = player->GetFaction();

    player->SetGameMaster(true);

    // Keeps only the GM state that stops the core counting and refusing the player: participants must not see a
    // GM, and the spectator sees the normal phase
    player->SetPhaseMask(phaseMask, true);
    player->RemovePlayerFlag(PLAYER_FLAGS_GM);
    player->RemoveUnitFlag2(UNIT_FLAG2_ALLOW_CHEAT_SPELLS);

    if (player->GetFaction() != faction)
        player->SetFaction(faction);

    state->GameMasterApplied = true;
}

void InstanceSpectator::RestoreGameMaster(Player* player, InstanceSpectatorState* state)
{
    if (!state->GameMasterApplied || state->WasGameMaster)
        return;

    // Out of the world, SetGameMaster(false) would update the area through the old map's instance script
    if (!player->IsInWorld())
    {
        state->RestoreGameMasterOnArrival = true;
        return;
    }

    if (player->IsGameMaster())
        player->SetGameMaster(false);

    state->GameMasterApplied = false;
    state->RestoreGameMasterOnArrival = false;
}

void InstanceSpectator::RestoreDifficulty(Player* player, InstanceSpectatorState* state)
{
    if (!state->SavedDifficulty)
        return;

    if (state->SavedDifficultyIsRaid)
        player->SetRaidDifficulty(*state->SavedDifficulty);
    else
        player->SetDungeonDifficulty(*state->SavedDifficulty);

    state->SavedDifficulty.reset();
}

// The core picks the instance from binds only, so the spectator's bind points at the run until they leave
void InstanceSpectator::SetUpBind(Player* player, InstanceSave* runSave, InstanceSpectatorState* state)
{
    ObjectGuid const guid = player->GetGUID();
    state->BindChange = INSTANCE_SPECTATOR_BIND_NONE;
    state->RunMapId = runSave->GetMapId();
    state->RunDifficulty = runSave->GetDifficulty();
    state->OriginalInstanceId = 0;
    state->OriginalPerm = false;
    state->OriginalExtended = false;
    state->PermRevertPending = false;

    InstancePlayerBind* bind = sInstanceSaveMgr->PlayerGetBoundInstance(guid, state->RunMapId, state->RunDifficulty);
    if (!bind)
    {
        // Without a player, the core skips the COMPLETE_RAID criteria
        sInstanceSaveMgr->PlayerBindToInstance(guid, runSave, false, nullptr);
        state->BindChange = INSTANCE_SPECTATOR_BIND_CREATED;
        return;
    }

    state->OriginalPerm = bind->perm;
    if (bind->save == runSave)
        return;

    // In memory only: the guid stays in the original save's player list, so that save is never deleted
    state->BindChange = INSTANCE_SPECTATOR_BIND_REDIRECTED;
    state->OriginalInstanceId = bind->save->GetInstanceId();
    state->OriginalExtended = bind->extended;
    bind->save = runSave;
    bind->extended = false;
}

void InstanceSpectator::RestoreBind(Player* player, InstanceSpectatorState* state)
{
    InstanceSpectatorBindChange const change = state->BindChange;
    state->BindChange = INSTANCE_SPECTATOR_BIND_NONE;
    if (change == INSTANCE_SPECTATOR_BIND_NONE)
        return;

    // Pointers are only compared against a live save: the bind's save may have been deleted
    ObjectGuid const guid = player->GetGUID();
    InstanceSave* runSave = sInstanceSaveMgr->GetInstanceSave(state->RunInstanceId);
    InstancePlayerBind* bind = sInstanceSaveMgr->PlayerGetBoundInstance(guid, state->RunMapId, state->RunDifficulty);
    bool const pointsAtRun = runSave && bind && bind->save == runSave;

    if (change == INSTANCE_SPECTATOR_BIND_CREATED)
    {
        if (pointsAtRun)
            sInstanceSaveMgr->PlayerUnbindInstance(guid, state->RunMapId, state->RunDifficulty, true, player);

        return;
    }

    InstanceSave* original = sInstanceSaveMgr->GetInstanceSave(state->OriginalInstanceId);
    if (pointsAtRun)
    {
        if (original)
        {
            bind->save = original;
            bind->perm = state->OriginalPerm;
            bind->extended = state->OriginalExtended;
        }
        else
            sInstanceSaveMgr->PlayerUnbindInstance(guid, state->RunMapId, state->RunDifficulty, false, nullptr);
    }
    // The bind was removed or changed, e.g. by a GM: the original save must no longer list the player
    else if (original)
        original->RemovePlayer(guid, sInstanceSaveMgr);
}

// InstanceMap::PermBindAllPlayers binds every player on the map when a boss with an instance bind dies
void InstanceSpectator::RevertPermanentBind(Player* player, InstanceSpectatorState* state)
{
    state->PermRevertPending = false;

    ObjectGuid const guid = player->GetGUID();
    InstanceSave* runSave = sInstanceSaveMgr->GetInstanceSave(state->RunInstanceId);
    InstancePlayerBind* bind = sInstanceSaveMgr->PlayerGetBoundInstance(guid, state->RunMapId, state->RunDifficulty);
    if (!runSave || !bind || bind->save != runSave || !bind->perm || state->OriginalPerm)
        return;

    // The database never had the redirected bind, so the core's update changed no row
    if (state->BindChange == INSTANCE_SPECTATOR_BIND_REDIRECTED)
    {
        bind->perm = false;
        return;
    }

    // A permanent bind can only become temporary again by unbinding
    sInstanceSaveMgr->PlayerUnbindInstance(guid, state->RunMapId, state->RunDifficulty, true, player);
    sInstanceSaveMgr->PlayerBindToInstance(guid, runSave, false, nullptr);
}
