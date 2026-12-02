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

#ifndef _InstanceSpectator_H_
#define _InstanceSpectator_H_

#include "DataMap.h"
#include "DBCEnums.h"
#include "Define.h"
#include "Duration.h"
#include "Optional.h"
#include <atomic>
#include <utility>
#include <vector>

class InstanceMap;
class InstanceSave;
class Map;
class Player;
class WorldPacket;
struct MapEntry;

enum InstanceSpectatorKind : uint8
{
    INSTANCE_SPECTATOR_DUNGEON = 0,
    INSTANCE_SPECTATOR_RAID    = 1
};

// Continues NpcSpectatorSenders (BattlegroundSpectator.h)
enum InstanceSpectatorSenders
{
    NPC_SPECTATOR_SENDER_PVE_MAPS = 103,
    NPC_SPECTATOR_SENDER_PVE_RUNS,
    NPC_SPECTATOR_SENDER_PVE_SPECTATE
};

// How the spectator's bind for the run's map and difficulty was changed to reach the run
enum InstanceSpectatorBindChange : uint8
{
    INSTANCE_SPECTATOR_BIND_NONE,
    INSTANCE_SPECTATOR_BIND_CREATED,
    INSTANCE_SPECTATOR_BIND_REDIRECTED
};

// Kept in each dungeon map's CustomData, created before the first player enters.
struct InstanceSpectatorRun : public DataMap::Base
{
    Seconds CreatedAt = 0s;
};

// Kept in the player's CustomData. An InstanceId that is not Active yet means the player is travelling there.
// Only reset, never erased: other map threads may look it up.
struct InstanceSpectatorState : public DataMap::Base
{
    uint32 InstanceId = 0;
    bool Active = false;
    uint32 RunInstanceId = 0; // still set after InstanceId is reset, for the bind restore

    // Internal GM mode
    bool GameMasterApplied = false;
    bool WasGameMaster = false;
    bool RestoreGameMasterOnArrival = false;

    // The player's own difficulty, changed so that the core picks the run's instance
    Optional<Difficulty> SavedDifficulty;
    bool SavedDifficultyIsRaid = false;

    // The player's bind for the run's map and difficulty, changed in memory only
    InstanceSpectatorBindChange BindChange = INSTANCE_SPECTATOR_BIND_NONE;
    uint32 RunMapId = 0;
    Difficulty RunDifficulty = REGULAR_DIFFICULTY;
    uint32 OriginalInstanceId = 0;
    bool OriginalPerm = false;
    bool OriginalExtended = false;
    bool PermRevertPending = false;

    // Run end
    Optional<Seconds> FinishedLeaveAt;
    Optional<Seconds> EmptyLeaveAt;
    bool ResetRequested = false;
};

class InstanceSpectator
{
public:
    static InstanceSpectator* instance();

    void LoadConfig();
    bool IsEnabled(InstanceSpectatorKind kind) const
    {
        return kind == INSTANCE_SPECTATOR_RAID ? _raidEnabled : _dungeonEnabled;
    }
    bool IsAnyEnabled() const { return _dungeonEnabled || _raidEnabled; }

    static InstanceSpectatorKind GetKind(MapEntry const* entry);
    static InstanceSpectatorKind GetKind(Map const* map);
    static char const* GetKindName(InstanceSpectatorKind kind);
    static char const* GetKindIcon(InstanceSpectatorKind kind);

    void CreateRunData(Map* map);

    bool IsParticipant(Player const* player) const;
    std::vector<Player*> GetParticipants(InstanceMap* map) const;
    bool IsRunFinished(InstanceMap* map) const;
    // Killed and total bosses, nothing when the map has no encounter list
    Optional<std::pair<uint32, uint32>> GetBossProgress(InstanceMap* map) const;
    bool IsRunning(InstanceMap* map) const;
    // Iterates every map: only from the world thread
    std::vector<InstanceMap*> GetRuns(InstanceSpectatorKind kind, uint32 mapId = 0) const;
    void RefreshRunCounts();
    uint32 GetRunCount(InstanceSpectatorKind kind) const;

    bool IsSpectating(Player const* player) const;
    void OnBeforeEnterMap(Player* player);
    void ApplySpectatorState(Player* player);
    void Deactivate(Player* player);
    void Leave(Player* player);
    void Logout(Player* player);
    void Update(Player* player);
    void OnArrival(Player* player);
    void OnLogin(Player* player);
    void OnBindToInstance(Player* player, uint32 mapId, bool permanent);
    void OnResetFailed(Player* player);

    void Watch(Player* player, Player* target);
    // Returns false when the request is not for this module and another handler must take it.
    bool TrySpectate(Player* player, Player* target);
    void SpectateRun(Player* player, uint32 instanceId);

    // Returns true when the player was moved, so the packet must be dropped.
    bool RescueFromUnderMap(Player* player, WorldPacket const& packet);

    // Both only add the gossip items: the caller sends the menu.
    void ShowMaps(Player* player, InstanceSpectatorKind kind);
    void ShowRuns(Player* player, uint32 mapId, uint32 page);

private:
    void Activate(Player* player);
    void StartSpectating(Player* player, InstanceMap* map, Player* target);

    void EnableGameMaster(Player* player, InstanceSpectatorState* state);
    void RestoreGameMaster(Player* player, InstanceSpectatorState* state);
    void RestoreDifficulty(Player* player, InstanceSpectatorState* state);

    void SetUpBind(Player* player, InstanceSave* runSave, InstanceSpectatorState* state);
    void RestoreBind(Player* player, InstanceSpectatorState* state);
    void RevertPermanentBind(Player* player, InstanceSpectatorState* state);

    bool _dungeonEnabled = false;
    bool _raidEnabled = false;
    std::atomic<uint32> _dungeonRunCount = 0;
    std::atomic<uint32> _raidRunCount = 0;
};

#define sInstanceSpectator InstanceSpectator::instance()

#endif
