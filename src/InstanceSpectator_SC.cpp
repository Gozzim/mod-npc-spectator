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
#include "Opcodes.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SpectatorCommon.h"
#include "WorldPacket.h"
#include "WorldSession.h"

class InstanceSpectator_Map : public AllMapScript
{
public:
    InstanceSpectator_Map() : AllMapScript("InstanceSpectator_Map", {
        ALLMAPHOOK_ON_PLAYER_LEAVE_ALL,
        ALLMAPHOOK_ON_CREATE_MAP
    }) { }

    void OnPlayerLeaveAll(Map* /*map*/, Player* player) override
    {
        // Not while only travelling: leaving the source map must not cancel the trip
        if (sInstanceSpectator->IsSpectating(player))
            sInstanceSpectator->Deactivate(player);
    }

    void OnCreateMap(Map* map) override
    {
        sInstanceSpectator->CreateRunData(map);
    }
};

class InstanceSpectator_World : public WorldScript
{
public:
    InstanceSpectator_World() : WorldScript("InstanceSpectator_World", { WORLDHOOK_ON_UPDATE }) { }

    // Runs after the maps are updated, so it may iterate them. The NPC menu can open on a map thread and only reads
    // the counts cached here.
    void OnUpdate(uint32 diff) override
    {
        _refreshTimer += diff;
        if (_refreshTimer < IN_MILLISECONDS)
            return;

        _refreshTimer = 0;
        sInstanceSpectator->RefreshRunCounts();
    }

private:
    uint32 _refreshTimer = 0;
};

class InstanceSpectator_Player : public PlayerScript
{
public:
    InstanceSpectator_Player() : PlayerScript("InstanceSpectator_Player", {
        PLAYERHOOK_ON_SEND_INITIAL_PACKETS_BEFORE_ADD_TO_MAP,
        PLAYERHOOK_ON_UPDATE,
        PLAYERHOOK_ON_BEFORE_LOGOUT,
        PLAYERHOOK_ON_UPDATE_ZONE,
        PLAYERHOOK_ON_LOGIN,
        PLAYERHOOK_NOT_VISIBLE_GLOBALLY_FOR,
        PLAYERHOOK_ON_SET_SERVER_SIDE_VISIBILITY,
        PLAYERHOOK_ON_SET_SERVER_SIDE_VISIBILITY_DETECT,
        PLAYERHOOK_ON_GIVE_EXP,
        PLAYERHOOK_ON_REPUTATION_CHANGE,
        PLAYERHOOK_CAN_AREA_EXPLORE_AND_OUTDOOR,
        PLAYERHOOK_ON_BIND_TO_INSTANCE
    }) { }

    void OnPlayerSendInitialPacketsBeforeAddToMap(Player* player, WorldPacket& /*data*/) override
    {
        sInstanceSpectator->OnBeforeEnterMap(player);
    }

    void OnPlayerUpdate(Player* player, uint32 /*p_time*/) override
    {
        sInstanceSpectator->Update(player);
    }

    void OnPlayerBeforeLogout(Player* player) override
    {
        sInstanceSpectator->Logout(player);
    }

    // On arrival this runs after the core's own SetIsSpectator(false)
    void OnPlayerUpdateZone(Player* player, uint32 /*newZone*/, uint32 /*newArea*/) override
    {
        sInstanceSpectator->OnArrival(player);
    }

    void OnPlayerLogin(Player* player) override
    {
        sInstanceSpectator->OnLogin(player);
    }

    // Returning false means "visible". Keeps spectators online for their friends, except GMs who chose to be hidden.
    [[nodiscard]] bool OnPlayerNotVisibleGloballyFor(Player* player, Player const* /*u*/) override
    {
        return !(player->IsSpectator() && player->isGMVisible() && sInstanceSpectator->IsSpectating(player));
    }

    // No account reaches SEC_CONSOLE, so not even a GM participant sees the spectator
    void OnPlayerSetServerSideVisibility(Player* player, ServerSideVisibilityType& type, AccountTypes& sec) override
    {
        if (type == SERVERSIDE_VISIBILITY_GM && sInstanceSpectator->IsSpectating(player))
            sec = SEC_CONSOLE;
    }

    // GM detection would also reveal stealthed units to the spectator, who is in GM mode
    void OnPlayerSetServerSideVisibilityDetect(Player* player, ServerSideVisibilityType& type,
        AccountTypes& sec) override
    {
        if (type == SERVERSIDE_VISIBILITY_GM && sInstanceSpectator->IsSpectating(player))
            sec = SEC_PLAYER;
    }

    void OnPlayerGiveXP(Player* player, uint32& amount, Unit* /*victim*/, uint8 /*xpSource*/) override
    {
        if (sInstanceSpectator->IsSpectating(player))
            amount = 0;
    }

    [[nodiscard]] bool OnPlayerReputationChange(Player* player, uint32 /*factionID*/, int32& /*standing*/,
        bool /*incremental*/) override
    {
        return !sInstanceSpectator->IsSpectating(player);
    }

    // Exploration XP and area discovery
    [[nodiscard]] bool OnPlayerCanAreaExploreAndOutdoor(Player* player) override
    {
        return !sInstanceSpectator->IsSpectating(player);
    }

    void OnPlayerBindToInstance(Player* player, Difficulty /*difficulty*/, uint32 mapId, bool permanent) override
    {
        sInstanceSpectator->OnBindToInstance(player, mapId, permanent);
    }
};

class InstanceSpectator_Unit : public UnitScript
{
public:
    InstanceSpectator_Unit() : UnitScript("InstanceSpectator_Unit", true, { UNITHOOK_ON_DAMAGE }) { }

    void OnDamage(Unit* /*attacker*/, Unit* victim, uint32& damage) override
    {
        Player* player = victim->ToPlayer();
        if (player && player->IsSpectator() && sInstanceSpectator->IsSpectating(player))
            damage = 0;
    }
};

static Player* GetSpectator(WorldSession* session)
{
    Player* player = session ? session->GetPlayer() : nullptr;
    return player && sInstanceSpectator->IsSpectating(player) ? player : nullptr;
}

static bool IsInstanceSettingOpcode(uint16 opcode)
{
    switch (opcode)
    {
        // The spectator's bind and difficulty are restored on leaving, so they must not change in between
        case CMSG_RESET_INSTANCES:
        case MSG_SET_DUNGEON_DIFFICULTY:
        case MSG_SET_RAID_DIFFICULTY:
        case CMSG_SET_SAVED_INSTANCE_EXTEND:
        // An LFG group of the spectator on the run's map could take the participants' dungeon completion
        case CMSG_LFG_JOIN:
            return true;
        default:
            return false;
    }
}

class InstanceSpectator_Server : public ServerScript
{
public:
    InstanceSpectator_Server() : ServerScript("InstanceSpectator_Server", {
        SERVERHOOK_CAN_PACKET_RECEIVE,
        SERVERHOOK_ON_PACKET_SENT
    }) { }

    [[nodiscard]] bool CanPacketReceive(WorldSession* session, WorldPacket const& packet) override
    {
        uint16 const opcode = packet.GetOpcode();
        if (IsSpectatorInteractionOpcode(opcode) || IsInstanceSettingOpcode(opcode))
            return !GetSpectator(session);

        // Dungeons have no leave button, but the client can still send this
        if (opcode == CMSG_LEAVE_BATTLEFIELD)
        {
            Player* player = GetSpectator(session);
            if (!player)
                return true;

            sInstanceSpectator->Leave(player);
            return false;
        }

        if (IsSpectatorMovementOpcode(opcode))
        {
            Player* player = GetSpectator(session);
            return !player || !sInstanceSpectator->RescueFromUnderMap(player, packet);
        }

        return true;
    }

    // Sent to everyone inside when a reset is refused because players are inside
    void OnPacketSent(WorldSession* session, WorldPacket const& packet) override
    {
        if (packet.GetOpcode() != SMSG_RESET_FAILED_NOTIFY)
            return;

        if (Player* player = session->GetPlayer())
            sInstanceSpectator->OnResetFailed(player);
    }
};

void AddSC_InstanceSpectator()
{
    new InstanceSpectator_Map();
    new InstanceSpectator_World();
    new InstanceSpectator_Player();
    new InstanceSpectator_Unit();
    new InstanceSpectator_Server();
}
