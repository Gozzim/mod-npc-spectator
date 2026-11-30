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

#ifndef _BattlegroundSpectator_H_
#define _BattlegroundSpectator_H_

#include "DataMap.h"
#include "Define.h"
#include "Optional.h"
#include "SharedDefines.h"
#include <unordered_map>
#include <vector>

class Battleground;
class Map;
class Player;
class WorldPacket;

enum NpcSpectatorSenders
{
    NPC_SPECTATOR_SENDER_BG_TYPES = 100,
    NPC_SPECTATOR_SENDER_BG_MATCHES,
    NPC_SPECTATOR_SENDER_BG_SPECTATE
};

// Kept in the player's CustomData. An InstanceId that is not Active yet means the player is travelling there.
// Only reset, never erased: other map threads may look it up.
struct BattlegroundSpectatorState : public DataMap::Base
{
    uint32 InstanceId = 0;
    bool Active = false;
};

// Kept in the battleground map's CustomData, created before the first player enters.
struct BattlegroundSpectatorMatch : public DataMap::Base
{
    Optional<uint32> StartTime;
    std::unordered_map<int32, int32> WorldStates;
};

class BattlegroundSpectator
{
public:
    static BattlegroundSpectator* instance();

    void LoadConfig();
    bool IsEnabled() const { return _enabled; }

    void CreateMatchData(Map* map);
    void StartMatch(Battleground* bg);
    bool IsMatchRunning(Battleground const* bg) const;
    std::vector<Battleground const*> GetMatches(BattlegroundTypeId typeId = BATTLEGROUND_TYPE_NONE) const;

    bool IsSpectating(Player const* player) const;
    void OnBeforeEnterMap(Player* player);
    void ApplySpectatorState(Player* player);
    void Deactivate(Player* player);
    void Leave(Player* player);
    void Logout(Player* player);
    void Update(Player* player);

    void Watch(Player* player, Player* target);
    // Returns false when the request is not for this module and the arena code must handle it.
    bool TrySpectate(Player* player, Player* target);
    void SpectateMatch(Player* player, uint32 instanceId);

    // Returns true when the player was moved, so the packet must be dropped.
    bool RescueFromUnderMap(Player* player, WorldPacket const& packet);

    void RelayWorldState(Player* receiver, WorldPacket const& packet);
    void SendWorldStates(Player* player);

    // Both only add the gossip items: the caller sends the menu.
    void ShowTypes(Player* player);
    void ShowMatches(Player* player, uint32 typeId, uint32 page);

private:
    void Activate(Player* player);
    void StartSpectating(Player* player, Battleground* bg, Player* target);

    bool _enabled = false;
};

#define sBattlegroundSpectator BattlegroundSpectator::instance()

#endif
