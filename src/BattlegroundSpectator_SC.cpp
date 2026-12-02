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
#include "Opcodes.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SpectatorCommon.h"
#include "WorldPacket.h"
#include "WorldSession.h"

class BattlegroundSpectator_Map : public AllMapScript
{
public:
    BattlegroundSpectator_Map() : AllMapScript("BattlegroundSpectator_Map", {
        ALLMAPHOOK_ON_PLAYER_LEAVE_ALL,
        ALLMAPHOOK_ON_CREATE_MAP
    }) { }

    void OnPlayerLeaveAll(Map* /*map*/, Player* player) override
    {
        // Not while only travelling: leaving the source map must not cancel the trip
        if (sBattlegroundSpectator->IsSpectating(player))
            sBattlegroundSpectator->Deactivate(player);
    }

    void OnCreateMap(Map* map) override
    {
        sBattlegroundSpectator->CreateMatchData(map);
    }
};

class BattlegroundSpectator_BG : public BGScript
{
public:
    BattlegroundSpectator_BG() : BGScript("BattlegroundSpectator_BG", {
        ALLBATTLEGROUNDHOOK_ON_BATTLEGROUND_START
    }) { }

    void OnBattlegroundStart(Battleground* bg) override
    {
        sBattlegroundSpectator->StartMatch(bg);
    }
};

class BattlegroundSpectator_Player : public PlayerScript
{
public:
    BattlegroundSpectator_Player() : PlayerScript("BattlegroundSpectator_Player", {
        PLAYERHOOK_ON_SEND_INITIAL_PACKETS_BEFORE_ADD_TO_MAP,
        PLAYERHOOK_ON_UPDATE,
        PLAYERHOOK_ON_BEFORE_LOGOUT,
        PLAYERHOOK_ON_UPDATE_ZONE,
        PLAYERHOOK_NOT_VISIBLE_GLOBALLY_FOR,
        PLAYERHOOK_ON_SET_SERVER_SIDE_VISIBILITY,
        PLAYERHOOK_ON_SET_SERVER_SIDE_VISIBILITY_DETECT
    }) { }

    void OnPlayerSendInitialPacketsBeforeAddToMap(Player* player, WorldPacket& /*data*/) override
    {
        sBattlegroundSpectator->OnBeforeEnterMap(player);
    }

    void OnPlayerUpdate(Player* player, uint32 /*p_time*/) override
    {
        sBattlegroundSpectator->Update(player);
    }

    void OnPlayerBeforeLogout(Player* player) override
    {
        sBattlegroundSpectator->Logout(player);
    }

    // On arrival this runs after the core's own SetIsSpectator(false) and initial world states
    void OnPlayerUpdateZone(Player* player, uint32 /*newZone*/, uint32 /*newArea*/) override
    {
        if (!sBattlegroundSpectator->IsSpectating(player))
            return;

        sBattlegroundSpectator->ApplySpectatorState(player);
        sBattlegroundSpectator->SendWorldStates(player);
    }

    // Returning false means "visible". Keeps spectators online for their friends, except GMs who chose to be hidden.
    [[nodiscard]] bool OnPlayerNotVisibleGloballyFor(Player* player, Player const* /*u*/) override
    {
        return !(player->IsSpectator() && player->isGMVisible() && sBattlegroundSpectator->IsSpectating(player));
    }

    // No account reaches SEC_CONSOLE, so not even a GM participant sees the spectator
    void OnPlayerSetServerSideVisibility(Player* player, ServerSideVisibilityType& type, AccountTypes& sec) override
    {
        if (type == SERVERSIDE_VISIBILITY_GM && sBattlegroundSpectator->IsSpectating(player))
            sec = SEC_CONSOLE;
    }

    // GM detection would also reveal stealthed units to a GM spectator
    void OnPlayerSetServerSideVisibilityDetect(Player* player, ServerSideVisibilityType& type,
        AccountTypes& sec) override
    {
        if (type == SERVERSIDE_VISIBILITY_GM && sBattlegroundSpectator->IsSpectating(player))
            sec = SEC_PLAYER;
    }
};

// With no damage, a fall below the map kills the spectator through Player::KillPlayer instead of Unit::Kill, which
// would cost their team a reinforcement in Alterac Valley and Isle of Conquest
class BattlegroundSpectator_Unit : public UnitScript
{
public:
    BattlegroundSpectator_Unit() : UnitScript("BattlegroundSpectator_Unit", true, { UNITHOOK_ON_DAMAGE }) { }

    void OnDamage(Unit* /*attacker*/, Unit* victim, uint32& damage) override
    {
        Player* player = victim->ToPlayer();
        if (player && player->IsSpectator() && sBattlegroundSpectator->IsSpectating(player))
            damage = 0;
    }
};

static Player* GetSpectator(WorldSession* session)
{
    Player* player = session ? session->GetPlayer() : nullptr;
    return player && sBattlegroundSpectator->IsSpectating(player) ? player : nullptr;
}

class BattlegroundSpectator_Server : public ServerScript
{
public:
    BattlegroundSpectator_Server() : ServerScript("BattlegroundSpectator_Server", {
        SERVERHOOK_CAN_PACKET_RECEIVE,
        SERVERHOOK_ON_PACKET_SENT
    }) { }

    [[nodiscard]] bool CanPacketReceive(WorldSession* session, WorldPacket const& packet) override
    {
        uint16 const opcode = packet.GetOpcode();
        if (IsSpectatorInteractionOpcode(opcode))
            return !GetSpectator(session);

        // The core would record desertion
        if (opcode == CMSG_LEAVE_BATTLEFIELD)
        {
            Player* player = GetSpectator(session);
            if (!player)
                return true;

            sBattlegroundSpectator->Leave(player);
            return false;
        }

        if (IsSpectatorMovementOpcode(opcode))
        {
            Player* player = GetSpectator(session);
            return !player || !sBattlegroundSpectator->RescueFromUnderMap(player, packet);
        }

        return true;
    }

    // Not CanPacketSend, which does not run for a participant without a socket
    void OnPacketSent(WorldSession* session, WorldPacket const& packet) override
    {
        if (packet.GetOpcode() != SMSG_UPDATE_WORLD_STATE)
            return;

        if (Player* player = session->GetPlayer())
            sBattlegroundSpectator->RelayWorldState(player, packet);
    }
};

void AddSC_BattlegroundSpectator()
{
    new BattlegroundSpectator_Map();
    new BattlegroundSpectator_BG();
    new BattlegroundSpectator_Player();
    new BattlegroundSpectator_Unit();
    new BattlegroundSpectator_Server();
}
